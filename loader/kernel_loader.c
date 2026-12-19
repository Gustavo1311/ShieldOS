/* Shield OS - the loader of the kernel: see kernel_loader.h */
#include "kernel_loader.h"
#include "shield/crypto.h"
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <zlib.h>

#define MAX_GZ (64u << 20)
#define MAX_SO (256u << 20)

static int read_all(const char *path, char **out, size_t *n, size_t max) {
    FILE *f = fopen(path, "rb");
    size_t cap = 1 << 16, len = 0, r;
    char *b;
    if (!f) return -1;
    b = (char *)malloc(cap + 1);
    while (b && (r = fread(b + len, 1, cap - len, f)) > 0) {
        len += r;
        if (len > max) break;
        if (len == cap) {
            char *nb = (char *)realloc(b, cap * 2 + 1);
            if (!nb) {
                free(b);
                b = NULL;
                break;
            }
            b = nb;
            cap *= 2;
        }
    }
    fclose(f);
    if (!b || len > max) {
        free(b);
        return -1;
    }
    b[len] = 0;
    *out = b;
    *n = len;
    return 0;
}

static void hex(const uint8_t *h, size_t n, char *out) {
    size_t i;
    for (i = 0; i < n; i++) snprintf(out + 2 * i, 3, "%02x", h[i]);
}

static int unhex(const char *s, uint8_t *out, size_t n) {
    size_t i;
    for (i = 0; i < n; i++) {
        unsigned v;
        if (sscanf(s + 2 * i, "%2x", &v) != 1) return 0;
        out[i] = (uint8_t)v;
    }
    return 1;
}

static void paths(const char *rootfs, const char *arch, char *gz, char *sig, size_t n) {
    snprintf(gz, n, "%s/usr/lib/native/shieldkernel-%s.so.gz", rootfs, arch);
    snprintf(sig, n, "%s/usr/lib/native/shieldkernel-%s.sig", rootfs, arch);
}

/* the file holds this id (the marks of starting and of failing): how many times, at least 1; or 0 */
static int holds(const char *path, const char *id) {
    char buf[80] = {0};
    FILE *f = fopen(path, "r");
    int r = 0;
    if (!f) return 0;
    if (fgets(buf, sizeof buf, f) && strncmp(buf, id, 64) == 0) {
        r = buf[64] == ' ' ? atoi(buf + 65) : 1;
        if (r < 1) r = 1;
    }
    fclose(f);
    return r;
}

static void put_n(const char *path, const char *id, int times) {
    FILE *f = fopen(path, "w");
    if (!f) return;
    fprintf(f, "%s %d\n", id, times);
    fflush(f);
    fsync(fileno(f));
    fclose(f);
}

static void put(const char *path, const char *id) { put_n(path, id, 1); }

static void mark(const char *data, const char *name, char *out, size_t n) { snprintf(out, n, "%s/%s", data, name); }

static int gunzip(const char *in, size_t n, char **out, size_t *out_len) {
    z_stream z;
    size_t cap = n * 3 + 4096;
    char *b = (char *)malloc(cap);
    int r;
    if (!b) return -1;
    memset(&z, 0, sizeof z);
    if (inflateInit2(&z, 16 + MAX_WBITS) != Z_OK) {
        free(b);
        return -1;
    }
    z.next_in = (Bytef *)in;
    z.avail_in = (uInt)n;
    for (;;) {
        z.next_out = (Bytef *)b + z.total_out;
        z.avail_out = (uInt)(cap - z.total_out);
        r = inflate(&z, Z_NO_FLUSH);
        if (r == Z_STREAM_END) break;
        if (r != Z_OK && r != Z_BUF_ERROR) break;
        if (z.avail_out == 0) {
            char *nb;
            if (cap * 2 > MAX_SO) break;
            nb = (char *)realloc(b, cap * 2);
            if (!nb) break;
            b = nb;
            cap *= 2;
        } else if (r == Z_BUF_ERROR) break;
    }
    inflateEnd(&z);
    if (r != Z_STREAM_END) {
        free(b);
        return -1;
    }
    *out = b;
    *out_len = z.total_out;
    return 0;
}

int kl_pick(const char *rootfs, const char *data, const char *arch, const char *key, kl_kernel *k, const char **why) {
    char gzp[1024], sigp[1024], starting[1024], bad[1024], tag[64];
    char *gz = NULL, *sig = NULL;
    size_t gzn = 0, sign = 0;
    uint8_t msg[64], pk[32], sg[64], h[32];
    int ok;
    memset(k, 0, sizeof *k);
    paths(rootfs, arch, gzp, sigp, sizeof gzp);
    mark(data, "kernel.starting", starting, sizeof starting);
    mark(data, "kernel.bad", bad, sizeof bad);
    if (read_all(gzp, &gz, &gzn, MAX_GZ) < 0) {
        *why = KL_MISSING;
        return 0;
    }
    snprintf(tag, sizeof tag, "native:shieldkernel:%s", arch);
    sha256(tag, strlen(tag), msg);
    sha256(gz, gzn, msg + 32);
    hex(msg + 32, 32, k->id);
    ok = read_all(sigp, &sig, &sign, 4096) == 0 && sign >= 128 && key && strlen(key) >= 64 && unhex(key, pk, 32) && unhex(sig, sg, 64) &&
         ed25519_verify(sg, msg, 64, pk) == 0;
    free(sig);
    if (!ok) {
        free(gz);
        *why = KL_SIGNATURE;
        return 0;
    }
    if (holds(bad, k->id)) {
        free(gz);
        *why = KL_FAILED;
        return 0;
    }
    /* it was starting when the app stopped, twice in a row (once may be Android closing the app): never again */
    if (holds(starting, k->id) >= 2) {
        put(bad, k->id);
        unlink(starting);
        free(gz);
        *why = KL_FAILED;
        return 0;
    }
    ok = gunzip(gz, gzn, &k->so, &k->so_len) == 0;
    free(gz);
    if (!ok) {
        *why = KL_BROKEN;
        return 0;
    }
    sha256(k->so, k->so_len, h);
    hex(h, 32, k->so_sha);
    put_n(starting, k->id, holds(starting, k->id) + 1);
    *why = "";
    return 1;
}

void kl_started(const char *data) {
    char starting[1024];
    mark(data, "kernel.starting", starting, sizeof starting);
    unlink(starting);
}

void kl_reject(const char *data, const char *id) {
    char starting[1024], bad[1024];
    mark(data, "kernel.starting", starting, sizeof starting);
    mark(data, "kernel.bad", bad, sizeof bad);
    unlink(starting);
    if (id && *id) put(bad, id);
}

int kl_changed(const char *rootfs, const char *arch, const char *id) {
    char gzp[1024], sigp[1024], tag[64], now[65];
    char *gz = NULL;
    size_t gzn = 0;
    uint8_t msg[64];
    paths(rootfs, arch, gzp, sigp, sizeof gzp);
    if (read_all(gzp, &gz, &gzn, MAX_GZ) < 0) return 0;
    snprintf(tag, sizeof tag, "native:shieldkernel:%s", arch);
    sha256(tag, strlen(tag), msg);
    sha256(gz, gzn, msg + 32);
    free(gz);
    hex(msg + 32, 32, now);
    return !id || strcmp(now, id) != 0;
}
