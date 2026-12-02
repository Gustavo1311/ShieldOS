/*
 * Shield OS - API do nucleo usada pelos "frontends" (app Android e versao host).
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

/* o userland registra como achar programas nativos ("#!native nome") */
void kernel_set_program_resolver(prog_resolver_t r);
/* chamado como root antes do desligamento (ex.: trancar cofres) */
void kernel_set_shutdown_hook(void (*hook)(void));

/* inicia o nucleo; rootfs_dir = arvore extraida do zip, data_dir = dados privados */
int kernel_boot(const char *rootfs_dir, const char *data_dir);
/* bloqueia ate o sistema desligar; retorna K_POWER_HALT ou K_POWER_REBOOT */
int kernel_wait(void);
/* pedido de desligamento vindo de fora (ex.: app fechado) */
void kernel_shutdown(int mode);

/* terminal */
void console_input(const char *data, size_t n);
void console_set_size(int cols, int rows);
void console_hangup(void);

/* implementado pelo userland */
void userland_init(void);

#ifdef __cplusplus
}
#endif
#endif
