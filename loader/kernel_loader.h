/*
 * Shield OS - the loader of the kernel (kernel_abi.h), the part of it that does not need Android.
 * The app runs it before the kernel exists: it picks the kernel of the package shield-kernel when that one
 * is signed with the key of the APK and did not fail before, and tells why it did not otherwise.
 * Tested on the computer (host/tests/test_kernel_loader.c).
 */
#ifndef SHIELD_KERNEL_LOADER_H
#define SHIELD_KERNEL_LOADER_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* why the copy of the APK is used */
#define KL_MISSING "ausente"        /* the package is not installed (first start: spi installs it) */
#define KL_SIGNATURE "assinatura"   /* not signed with the key of the APK */
#define KL_BROKEN "danificado"      /* could not be unpacked */
#define KL_FAILED "falhou"          /* it did not finish starting last time: not tried again until another one comes */
#define KL_UNFIT "incompativel"     /* it does not fit the table of this app, or the system could not load it */

typedef struct {
    char *so;          /* the library, unpacked: free() it */
    size_t so_len;
    char so_sha[65];   /* hex SHA-256 of so */
    char id[65];       /* hex SHA-256 of the signed file: what is remembered when it fails */
} kl_kernel;

/* 1: the kernel of the package is in *k, and it is marked as starting; 0: use the copy of the APK, *why
 * (one of KL_*) says why. arch: arm, arm64 or x64; key: hex of the key of the APK */
int kl_pick(const char *rootfs, const char *data, const char *arch, const char *key, kl_kernel *k, const char **why);
/* the kernel started: it is good */
void kl_started(const char *data);
/* the kernel of id could not be used: the copy of the APK until another one is installed */
void kl_reject(const char *data, const char *id);
/* 1 when the package installed now is not the kernel running (id; empty for the copy of the APK) */
int kl_changed(const char *rootfs, const char *arch, const char *id);

#ifdef __cplusplus
}
#endif
#endif
