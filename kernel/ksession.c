/* Shield OS - identity of the graphical session (see shield/session.h). */
#include "kinternal.h"
#include "shield/session.h"
#include <fcntl.h>
#include <unistd.h>
#include <sys/syscall.h>

static __thread kproc_t *session;
static __thread kproc_t *root_proc;

void kernel_set_gui(int on) { g_kernel.gui = on; }
int sys_gui_mode(void) { return g_kernel.gui; }

int ksession_open(uint32_t uid) {
    if (session) return -EBUSY;
    if (uid == 0) return -EPERM; /* the interface never runs as root */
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

int ksession_tty(int tty, int fresh) {
    if (!ksession_active() || tty < 0 || tty >= KTTYS) return -EINVAL;
    session->tty = tty;
    if (fresh) console_reset(tty);
    return 0;
}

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

int ksession_host_fd(int fd) {
    kproc_t *p = proc_self();
    kfile_t *f = fd_get(p, fd);
    char buf[16384];
    ssize_t n;
    int h;
    if (!f || f->kind != KF_FILE || !f->mnt) return -EBADF;
    if (f->mnt->ops == &rootfs_ops) {
        h = fcntl((int)f->hfd, F_DUPFD_CLOEXEC, 0);
        return h < 0 ? -errno : h;
    }
    if (f->mnt->ops != &tmpfs_ops || (f->flags & K_O_ACCMODE) != K_O_RDONLY) return -EXDEV;
    h = (int)syscall(SYS_memfd_create, "shield", 1u /* MFD_CLOEXEC */);
    if (h < 0) return -errno;
    while ((n = f->mnt->ops->read(f, buf, sizeof buf)) > 0) {
        ssize_t w = 0, k;
        while (w < n && (k = write(h, buf + w, (size_t)(n - w))) > 0) w += k;
        if (w < n) { n = -ENOSPC; break; }
    }
    secure_zero(buf, sizeof buf);
    if (n < 0) {
        close(h);
        return (int)n;
    }
    lseek(h, 0, SEEK_SET);
    return h;
}
