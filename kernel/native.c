/*
 * Shield OS - programs delivered in packages as libraries ("#!shield-native library program").
 *
 * The library is usr/lib/native/<library>-<arch>.so.gz with a .sig next to it: Ed25519 of
 * sha256("native:<library>:<arch>") + sha256(file), by the key stored in the APK (the same one of the apps
 * with a window). Not even root can make the system load other code: it runs inside the app, outside
 * the permissions of the kernel, so only the signed program gets there. The program then talks to the
 * system only through the table of abi.h.
 */
#include "kinternal.h"
#include "shield/crypto.h"
#include "shield/hal.h"
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <zlib.h>

#define NATIVE_MAX (96u << 20)  /* unpacked library */

static const char *native_arch(void) {
#if defined(__aarch64__)
    return "arm64";
#elif defined(__arm__)
    return "arm";
#else
    return "x64";
#endif
}

static int valid_name(const char *s, size_t n) {
    size_t i;
    if (n == 0 || n > 40) return 0;
    for (i = 0; i < n; i++)
        if (!((s[i] >= 'a' && s[i] <= 'z') || (s[i] >= '0' && s[i] <= '9') || s[i] == '-' || s[i] == '_')) return 0;
    return 1;
}

static int unhex(const char *h, uint8_t *out, size_t n) {
    size_t i;
    for (i = 0; i < n; i++) {
        unsigned v;
        if (sscanf(h + 2 * i, "%2x", &v) != 1) return 0;
        out[i] = (uint8_t)v;
    }
    return 1;
}

static int gunzip(const char *in, size_t n, char **out, size_t *len) {
    z_stream z;
    size_t cap = n * 3 + 4096, used = 0;
    char *buf = (char *)malloc(cap);
    int r;
    if (!buf) return -ENOMEM;
    memset(&z, 0, sizeof z);
    if (inflateInit2(&z, 16 + MAX_WBITS) != Z_OK) {
        free(buf);
        return -ENOMEM;
    }
    z.next_in = (Bytef *)in;
    z.avail_in = (uInt)n;
    do {
        if (used == cap) {
            char *more;
            if (cap >= NATIVE_MAX) {
                r = Z_MEM_ERROR;
                break;
            }
            cap = cap * 2 > NATIVE_MAX ? NATIVE_MAX : cap * 2;
            more = (char *)realloc(buf, cap);
            if (!more) {
                r = Z_MEM_ERROR;
                break;
            }
            buf = more;
        }
        z.next_out = (Bytef *)buf + used;
        z.avail_out = (uInt)(cap - used);
        r = inflate(&z, Z_NO_FLUSH);
        used = cap - z.avail_out;
    } while (r == Z_OK);
    inflateEnd(&z);
    if (r != Z_STREAM_END) {
        free(buf);
        return -ENOEXEC;
    }
    *out = buf;
    *len = used;
    return 0;
}

/* libraries already loaded: a new version of the package has another hash and loads again */
typedef struct native_lib {
    char name[48];
    uint8_t hash[32];
    void *sym;
    struct native_lib *next;
} native_lib;
static native_lib *g_libs;
static pthread_mutex_t g_libs_lock = PTHREAD_MUTEX_INITIALIZER;

int native_program(const char *spec, prog_main_t *entry) {
    char lib[48], prog[48], path[KPATH], tag[128], key[65], hex[65];
    const char *s = spec, *e;
    char *gz = NULL, *sig = NULL, *so = NULL;
    size_t gzn = 0, sign = 0, son = 0, i;
    uint8_t pk[32], sg[64], msg[64];
    native_lib *l;
    void *sym = NULL;
    int r;

    /* "library program" or just "library" */
    for (e = s; *e && *e != ' ' && *e != '\n' && *e != '\r'; e++) {}
    if (!valid_name(s, (size_t)(e - s))) return -ENOEXEC;
    snprintf(lib, sizeof lib, "%.*s", (int)(e - s), s);
    snprintf(prog, sizeof prog, "%s", lib);
    if (*e == ' ') {
        s = e + 1;
        for (e = s; *e && *e != ' ' && *e != '\n' && *e != '\r'; e++) {}
        if (!valid_name(s, (size_t)(e - s))) return -ENOEXEC;
        snprintf(prog, sizeof prog, "%.*s", (int)(e - s), s);
    }
    if (!g_kernel.binder) return -ENOEXEC;

    snprintf(path, sizeof path, "/usr/lib/native/%s-%s.so.gz", lib, native_arch());
    if ((r = vfs_read_all(path, &gz, &gzn)) < 0) return r == -ENOENT ? -ENOEXEC : r;
    snprintf(path, sizeof path, "/usr/lib/native/%s-%s.sig", lib, native_arch());
    if ((r = vfs_read_all(path, &sig, &sign)) < 0) {
        free(gz);
        return -EKEYREJECTED;
    }
    snprintf(tag, sizeof tag, "native:%s:%s", lib, native_arch());
    sha256(tag, strlen(tag), msg);
    sha256(gz, gzn, msg + 32);
    r = sign >= 128 && hal_app_key(key) == 0 && unhex(key, pk, 32) && unhex(sig, sg, 64) && ed25519_verify(sg, msg, 64, pk) == 0;
    free(sig);
    if (!r) {
        free(gz);
        audit_log("native.reject", "lib=%s reason=signature", lib);
        return -EKEYREJECTED;
    }

    pthread_mutex_lock(&g_libs_lock);
    for (l = g_libs; l; l = l->next)
        if (strcmp(l->name, lib) == 0 && memcmp(l->hash, msg + 32, 32) == 0) sym = l->sym;
    pthread_mutex_unlock(&g_libs_lock);
    if (!sym) {
        r = gunzip(gz, gzn, &so, &son);
        if (r == 0) {
            uint8_t h[32];
            sha256(so, son, h);
            for (i = 0; i < 32; i++) snprintf(hex + 2 * i, 3, "%02x", h[i]);
            r = hal_native_load(lib, hex, so, son, &sym);
            free(so);
        }
        if (r < 0 || !sym) {
            free(gz);
            audit_log("native.fail", "lib=%s err=%d", lib, r);
            return r < 0 ? r : -ENOEXEC;
        }
        l = (native_lib *)calloc(1, sizeof *l);
        if (l) {
            snprintf(l->name, sizeof l->name, "%s", lib);
            memcpy(l->hash, msg + 32, 32);
            l->sym = sym;
            pthread_mutex_lock(&g_libs_lock);
            l->next = g_libs;
            g_libs = l;
            pthread_mutex_unlock(&g_libs_lock);
        }
    }
    free(gz);
    *entry = g_kernel.binder(sym, prog);
    return *entry ? 0 : -ENOEXEC;
}
