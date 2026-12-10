/*
 * Shield OS - kernel API used by the "frontends" (Android app and host version).
 */
#ifndef SHIELD_KERNEL_H
#define SHIELD_KERNEL_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SHIELD_OS_NAME     "Shield OS"
#define SHIELD_OS_VERSION  "1.0.0"
#define SHIELD_KERNEL_NAME "shieldk"
#define SHIELD_CODENAME    "Aegis"

typedef int (*prog_main_t)(int argc, char **argv);
typedef prog_main_t (*prog_resolver_t)(const char *name);
/* a program delivered in a package: from the symbol of its library to the program "name" */
typedef prog_main_t (*prog_binder_t)(void *symbol, const char *name);

/* the userland registers how to find native programs ("#!native name") */
void kernel_set_program_resolver(prog_resolver_t r);
/* and the programs of packages ("#!shield-native library program"): see abi.h */
void kernel_set_program_binder(prog_binder_t b);
/* called as root before shutdown (e.g. to lock vaults) */
void kernel_set_shutdown_hook(void (*hook)(void));

/* starts the kernel; rootfs_dir = tree extracted from the zip, data_dir = private data */
int kernel_boot(const char *rootfs_dir, const char *data_dir);
/* blocks until the system shuts down; returns K_POWER_HALT or K_POWER_REBOOT */
int kernel_wait(void);
/* shutdown request from outside (e.g. app closed) */
void kernel_shutdown(int mode);

/* terminal: each tab is a console; the plain functions use the first one */
#define KTTYS 8
void tty_input(int tty, const char *data, size_t n);
void tty_set_size(int tty, int cols, int rows);
void console_input(const char *data, size_t n);
void console_set_size(int cols, int rows);
void console_hangup(void);

/* implemented by the userland */
void userland_init(void);

#ifdef __cplusplus
}
#endif
#endif
