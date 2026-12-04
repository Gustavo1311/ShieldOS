/*
 * Shield OS - graphical session.
 * A frontend thread (Java) gets the identity of the authenticated user; without
 * that, outside threads would be treated as the kernel itself (root).
 */
#ifndef SHIELD_SESSION_H
#define SHIELD_SESSION_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* turns on graphical mode (call before kernel_boot) */
void kernel_set_gui(int on);
int sys_gui_mode(void);

/* these apply to the calling thread */
int ksession_open(uint32_t uid);
void ksession_close(void);
int ksession_active(void);
/* chooses the console of the next programs; fresh: forgets what was typed there */
int ksession_tty(int tty, int fresh);
/* short section with root credentials for login and creation of the first account */
void *ksession_root_begin(void);
void ksession_root_end(void *saved);
/* Android descriptor for a file already opened with sys_open (permissions were checked there).
   Arquivos que so existem na memoria (cofre, /tmp) saem como copia tambem na memoria, so para leitura. */
int ksession_host_fd(int fd);

#ifdef __cplusplus
}
#endif
#endif
