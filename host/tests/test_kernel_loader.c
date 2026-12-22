/* Shield OS - the loader of the kernel (loader/kernel_loader.h) and the door of the kernel library
 * (kernel/entry/kernel_entry.cpp): signature, the copy of the APK when the package cannot be used, and the
 * tables of kernel_abi.h. Usage: test_kernel_loader <shieldkernel library> <work folder> */
#include "kernel_loader.h"
#include "shield/crypto.h"
#include "shield/kernel_abi.h"
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <zlib.h>

static int failed;
#define CHECK(c, what)                                \
    do {                                              \
        if (c) printf("ok     %s\n", what);           \
        else {                                        \
            printf("FAILED %s\n", what);              \
            failed = 1;                               \
        }                                             \
    } while (0)

static char *slurp(const char *p, size_t *n) {
    FILE *f = fopen(p, "rb");
    char *b;
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    *n = (size_t)ftell(f);
    fseek(f, 0, SEEK_SET);
    b = malloc(*n + 1);
    if (fread(b, 1, *n, f) != *n) *n = 0;
    fclose(f);
    return b;
}

static void spit(const char *p, const void *d, size_t n) {
    FILE *f = fopen(p, "wb");
    fwrite(d, 1, n, f);
    fclose(f);
}

static void hex(const uint8_t *h, size_t n, char *out) {
    for (size_t i = 0; i < n; i++) sprintf(out + 2 * i, "%02x", h[i]);
}

int main(int argc, char **argv) {
    char root[600], data[600], dir[700], gzp[800], sigp[800], key[65], sighex[129], cmd[2000];
    uint8_t pk[32], sk[64], seed[32], msg[64], sig[64];
    size_t son = 0;
    const char *why = "";
    kl_kernel k;
    if (argc < 3) return 2;
    snprintf(root, sizeof root, "%s/rootfs", argv[2]);
    snprintf(data, sizeof data, "%s/data", argv[2]);
    snprintf(dir, sizeof dir, "%s/usr/lib/native", root);
    snprintf(cmd, sizeof cmd, "rm -rf '%s' && mkdir -p '%s' '%s'", argv[2], dir, data);
    if (system(cmd)) return 2;
    snprintf(gzp, sizeof gzp, "%s/shieldkernel-x64.so.gz", dir);
    snprintf(sigp, sizeof sigp, "%s/shieldkernel-x64.sig", dir);
    for (int i = 0; i < 32; i++) seed[i] = (uint8_t)(i * 7 + 1);
    ed25519_keypair(pk, sk, seed);
    hex(pk, 32, key);

    CHECK(kl_pick(root, data, "x64", key, &k, &why) == 0 && strcmp(why, KL_MISSING) == 0, "no package: the copy of the APK, and why");

    /* the package as mkrootfs makes it: gzip of the library, signed with tag native:shieldkernel:<arch> */
    char *so = slurp(argv[1], &son);
    CHECK(so && son > 1000, "the kernel library was built");
    gzFile g = gzopen(gzp, "wb9");
    gzwrite(g, so, (unsigned)son);
    gzclose(g);
    size_t gzn;
    char *gz = slurp(gzp, &gzn);
    sha256("native:shieldkernel:x64", strlen("native:shieldkernel:x64"), msg);
    sha256(gz, gzn, msg + 32);
    ed25519_sign(sig, msg, 64, sk);
    hex(sig, 64, sighex);
    spit(sigp, sighex, 128);

    char other[65];
    uint8_t opk[32], osk[64];
    seed[0] ^= 0xff;
    ed25519_keypair(opk, osk, seed);
    hex(opk, 32, other);
    CHECK(kl_pick(root, data, "x64", other, &k, &why) == 0 && strcmp(why, KL_SIGNATURE) == 0, "signed with another key: refused");
    CHECK(kl_pick(root, data, "arm64", key, &k, &why) == 0 && strcmp(why, KL_MISSING) == 0, "another processor: not this file");

    int got = kl_pick(root, data, "x64", key, &k, &why);
    CHECK(got == 1 && k.so_len == son && memcmp(k.so, so, son) == 0, "signed with the key of the APK: the library, unpacked");
    char lib[800];
    snprintf(lib, sizeof lib, "%s/%s.so", argv[2], k.so_sha);
    spit(lib, k.so, k.so_len);
    free(k.so);
    void *h = dlopen(lib, RTLD_NOW | RTLD_LOCAL);
    shield_kernel_fn fn = h ? (shield_kernel_fn)dlsym(h, SHIELD_KERNEL_SYMBOL) : NULL;
    CHECK(fn != NULL, "the library shows shield_kernel");
    CHECK(h && dlsym(h, "kernel_boot") == NULL && dlsym(h, "hal_battery") == NULL, "and nothing else of the kernel");
    ShieldHalV1 hal;
    memset(&hal, 0, sizeof hal);
    hal.abi = SHIELD_KERNEL_ABI + 1;
    hal.size = sizeof hal;
    CHECK(fn && fn(&hal) == NULL, "a HAL of another ABI: refused");
    hal.abi = SHIELD_KERNEL_ABI;
    hal.size = SHIELD_HAL_MIN_SIZE - sizeof(void *);
    CHECK(fn && fn(&hal) == NULL, "a HAL with fewer entries than the first one: refused");
    hal.size = sizeof hal;
    const ShieldKernelV1 *kt = fn ? fn(&hal) : NULL;
    CHECK(kt && kt->abi == SHIELD_KERNEL_ABI && kt->size >= SHIELD_KERNEL_MIN_SIZE && kt->boot && kt->session && kt->release,
          "the table of the kernel");
    CHECK(kt && strcmp(kt->version(), "abi1") == 0, "its version, the same in every build");

    /* starting: marked until it finishes; twice unfinished, never again (until another one comes) */
    CHECK(!kl_changed(root, "x64", k.id) && kl_changed(root, "x64", NULL), "kl_changed: the same kernel, or the copy of the APK");
    kl_started(data);
    CHECK(kl_pick(root, data, "x64", key, &k, &why) == 1, "started fine: used again");
    free(k.so);
    /* Shield Boot > Núcleo de reserva: picked, then the copy of the APK chosen instead (kl_started, as nativePrepare
       does): the package was not tried, so it is neither marked as failed nor left half started */
    kl_started(data);
    CHECK(kl_pick(root, data, "x64", key, &k, &why) == 1, "the reserve chosen in the menu: the package is used again next time");
    free(k.so);
    kl_started(data);
    CHECK(kl_pick(root, data, "x64", key, &k, &why) == 1, "and again");
    free(k.so);
    CHECK(kl_pick(root, data, "x64", key, &k, &why) == 1, "one start that did not finish (Android closed the app): tried again");
    free(k.so);
    CHECK(kl_pick(root, data, "x64", key, &k, &why) == 0 && strcmp(why, KL_FAILED) == 0, "two in a row: the copy of the APK");
    CHECK(kl_pick(root, data, "x64", key, &k, &why) == 0 && strcmp(why, KL_FAILED) == 0, "and it stays so");

    /* another kernel installed: tried */
    g = gzopen(gzp, "wb1");
    gzwrite(g, so, (unsigned)son);
    gzclose(g);
    free(gz);
    gz = slurp(gzp, &gzn);
    sha256(gz, gzn, msg + 32);
    ed25519_sign(sig, msg, 64, sk);
    hex(sig, 64, sighex);
    spit(sigp, sighex, 128);
    char old_id[65];
    memcpy(old_id, k.id, 65);
    CHECK(kl_changed(root, "x64", old_id), "a new package is seen as new");
    CHECK(kl_pick(root, data, "x64", key, &k, &why) == 1, "and tried");
    kl_reject(data, k.id);
    free(k.so);
    CHECK(kl_pick(root, data, "x64", key, &k, &why) == 0 && strcmp(why, KL_FAILED) == 0, "rejected by the app (does not fit): not again");

    /* a damaged file with a good signature */
    spit(gzp, "not gzip at all", 15);
    sha256("not gzip at all", 15, msg + 32);
    ed25519_sign(sig, msg, 64, sk);
    hex(sig, 64, sighex);
    spit(sigp, sighex, 128);
    CHECK(kl_pick(root, data, "x64", key, &k, &why) == 0 && strcmp(why, KL_BROKEN) == 0, "signed but damaged: refused");
    free(so);
    free(gz);
    return failed;
}
