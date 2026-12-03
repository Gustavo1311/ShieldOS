/* Shield OS - identidade da sessao grafica (ver shield/session.h). */
#include "kinternal.h"
#include "shield/session.h"

static __thread kproc_t *session;
static __thread kproc_t *root_proc;

void kernel_set_gui(int on) { g_kernel.gui = on; }
int sys_gui_mode(void) { return g_kernel.gui; }

int ksession_open(uint32_t uid) {
    if (session) return -EBUSY;
    if (uid == 0) return -EPERM; /* a interface nunca roda como root */
    session = proc_adopt_user("sessao-grafica", uid);
    return session ? 0 : -EAGAIN;
}

void ksession_close(void) {
    if (!session) return;
    proc_set_current(session);
    proc_release(session);
    session = NULL;
}

int ksession_active(void) { return session != NULL && proc_current() == session; }

void *ksession_root_begin(void) {
    kproc_t *saved = proc_current();
    root_proc = proc_adopt("login-grafico");
    return saved;
}

void ksession_root_end(void *saved) {
    proc_release(root_proc);
    root_proc = NULL;
    proc_set_current((kproc_t *)saved);
}
