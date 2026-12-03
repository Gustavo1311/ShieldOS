/*
 * Shield OS - sessao grafica.
 * Uma thread do frontend (Java) ganha a identidade do usuario autenticado; sem
 * isso, threads externas seriam tratadas como o proprio nucleo (root).
 */
#ifndef SHIELD_SESSION_H
#define SHIELD_SESSION_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* liga o modo grafico (chamar antes de kernel_boot) */
void kernel_set_gui(int on);
int sys_gui_mode(void);

/* valem para a thread que chama */
int ksession_open(uint32_t uid);
void ksession_close(void);
int ksession_active(void);
/* trecho curto com credenciais de root para login e criacao da primeira conta */
void *ksession_root_begin(void);
void ksession_root_end(void *saved);
/* descritor do Android para um arquivo ja aberto com sys_open (as permissoes foram conferidas la).
   Arquivos que so existem na memoria (cofre, /tmp) saem como copia tambem na memoria, so para leitura. */
int ksession_host_fd(int fd);

#ifdef __cplusplus
}
#endif
#endif
