/*
 * Shield OS - implementation of the system calls.
 * The permission rules live here: owner/group/others (rwx), directory
 * traversal, sticky bit, protected paths, user switching (sudo/su)
 * and package capability labels.
 */
#include "kinternal.h"
#include "shield/session.h"
#include "shield/own_hash.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <pthread.h>
#include <time.h>
#include <sys/stat.h>
#include <sys/socket.h>
#include <poll.h>
#include <errno.h>

/* ---------- permission helpers ---------- */

static int in_groups(kproc_t *p, uint32_t gid) {
    int i;
    if (p->gid == gid) return 1;
    for (i = 0; i < p->ngroups; i++)
        if (p->groups[i] == gid) return 1;
    return 0;
}

static int may(kproc_t *p, const kstat_t *st, int want) {
    uint32_t bits;
    if (p->uid == 0) {
        if ((want & 1) && st->type != KT_DIR && !(st->mode & 0111)) return 0;
        return 1;
    }
    if (p->uid == st->uid) bits = (st->mode >> 6) & 7;
    else if (in_groups(p, st->gid)) bits = (st->mode >> 3) & 7;
    else bits = st->mode & 7;
    return ((int)bits & want) == want;
}

static int resolve(const char *path, char *abs) {
    if (!path) return -EFAULT;
    return vfs_normalize(proc_self()->cwd, path, abs);
}

/* what programs made by other people never see, even with permission for files */
static int private_path(const char *abs) {
    static const char *names[] = {"/.spi", "/.vault"};
    const char *rel, *s;
    mount_t *m = vfs_lookup(abs, &rel);
    size_t i;
    if (m && strcmp(m->source, "vault") == 0) return 1;
    for (i = 0; i < 2; i++)
        for (s = abs; (s = strstr(s, names[i])) != NULL; s++) {
            char end = s[strlen(names[i])];
            if (!end || end == '/') return 1;
        }
    return 0;
}

/* paths no process may touch directly */
static int check_hard(const char *abs) {
    if (proc_self()->confined && private_path(abs)) return -EACCES;
    if (strcmp(abs, "/var/lib/meta.db") == 0 || strncmp(abs, "/var/lib/meta.db.", 17) == 0) return -EACCES;
    return 0;
}

/* files only the kernel writes (audit log) */
static int append_only(const char *abs) {
    return strcmp(abs, "/var/log/audit.log") == 0 || strcmp(abs, "/var/log/boot.log") == 0;
}

/* package programs cannot change what the person's shell runs when it opens:
 * those commands would run later without the restrictions of the package */
static int startup_denied(kproc_t *p, const char *abs) {
    size_t l = strlen(abs);
    return (p->pkg[0] || p->confined) && l > 6 && strcmp(abs + l - 6, "/.shrc") == 0;
}

static int traverse(kproc_t *p, const char *abs) {
    char tmp[KPATH];
    size_t i, l = strlen(abs);
    kstat_t st;
    if (vfs_stat("/", &st) == 0 && !may(p, &st, 1)) return -EACCES;
    for (i = 1; i < l; i++) {
        if (abs[i] == '/') {
            int r;
            memcpy(tmp, abs, i);
            tmp[i] = 0;
            r = vfs_stat(tmp, &st);
            if (r < 0) return r;
            if (st.type != KT_DIR) return -ENOTDIR;
            if (!may(p, &st, 1)) return -EACCES;
        }
    }
    return 0;
}

static void parent_of(const char *abs, char *out) {
    char *s;
    snprintf(out, KPATH, "%s", abs);
    s = strrchr(out, '/');
    if (!s || s == out) strcpy(out, "/");
    else *s = 0;
}

/* permission to create/remove entries in the parent directory (includes sticky bit) */
static int check_parent_write(kproc_t *p, const char *abs, const kstat_t *target) {
    char par[KPATH];
    kstat_t pst;
    int r;
    parent_of(abs, par);
    r = vfs_stat(par, &pst);
    if (r < 0) return r;
    if (pst.type != KT_DIR) return -ENOTDIR;
    if (!may(p, &pst, 3)) return -EACCES;
    if (target && (pst.mode & 01000) && p->uid != 0 && p->uid != pst.uid && p->uid != target->uid) return -EACCES;
    return 0;
}

static int is_mountpoint(const char *abs) {
    const char *rel;
    mount_t *m = vfs_lookup(abs, &rel);
    return m && strcmp(m->path, abs) == 0;
}

static int user_in_wheel(uint32_t uid) {
    kpasswd_t pw;
    if (user_by_uid(uid, &pw) < 0) return 0;
    return user_in_group(pw.name, "wheel");
}

/* sudo authentication cache (per user) */
static struct { uint32_t uid; int64_t t; } sudo_cache[32];
static pthread_mutex_t sudo_lock = PTHREAD_MUTEX_INITIALIZER;

static void sudo_cache_set(uint32_t uid) {
    int i, slot = 0;
    pthread_mutex_lock(&sudo_lock);
    for (i = 0; i < 32; i++) {
        if (sudo_cache[i].uid == uid || sudo_cache[i].t == 0) { slot = i; break; }
    }
    sudo_cache[slot].uid = uid;
    sudo_cache[slot].t = mono_ms();
    pthread_mutex_unlock(&sudo_lock);
}

static int sudo_cache_valid(uint32_t uid) {
    int i, ok = 0;
    if (g_kernel.auth_timeout <= 0) return 0;
    pthread_mutex_lock(&sudo_lock);
    for (i = 0; i < 32; i++)
        if (sudo_cache[i].t && sudo_cache[i].uid == uid && mono_ms() - sudo_cache[i].t <= (int64_t)g_kernel.auth_timeout * 1000) ok = 1;
    pthread_mutex_unlock(&sudo_lock);
    return ok;
}

/* ---------- files ---------- */

int sys_open(const char *path, int flags, uint32_t mode) {
    kproc_t *p = proc_self();
    char abs[KPATH];
    kstat_t st;
    int r, exists, acc = flags & K_O_ACCMODE;
    const char *rel;
    mount_t *m;
    kfile_t *f;

    if ((r = resolve(path, abs)) < 0) return r;
    if ((r = check_hard(abs)) < 0) return r;
    if ((acc != K_O_RDONLY || (flags & (K_O_CREAT | K_O_TRUNC))) && startup_denied(p, abs)) return -EACCES;
    if ((r = traverse(p, abs)) < 0) return r;
    r = vfs_stat(abs, &st);
    exists = r == 0;
    if (exists) {
        int want = 0;
        if ((flags & K_O_CREAT) && (flags & K_O_EXCL)) return -EEXIST;
        if (st.type == KT_DIR) return -EISDIR;
        if (acc == K_O_RDONLY || acc == K_O_RDWR) want |= 4;
        if (acc == K_O_WRONLY || acc == K_O_RDWR || (flags & K_O_TRUNC)) want |= 2;
        if (!may(p, &st, want)) return -EACCES;
        if ((want & 2) && append_only(abs)) return -EACCES;
    } else {
        if (r != -ENOENT) return r;
        if (!(flags & K_O_CREAT)) return -ENOENT;
        if ((r = check_parent_write(p, abs, NULL)) < 0) return r;
    }
    m = vfs_lookup(abs, &rel);
    if (!m) return -ENOENT;
    if ((m->flags & MNT_RDONLY) && (acc != K_O_RDONLY || (flags & (K_O_CREAT | K_O_TRUNC)))) return -EROFS;
    f = kfile_new(KF_FILE);
    f->mnt = m;
    f->flags = flags;
    snprintf(f->path, sizeof f->path, "%s", abs);
    r = m->ops->open(m, rel, flags, mode, f);
    if (r < 0) {
        f->mnt = NULL;
        kfile_unref(f);
        return r;
    }
    if (!exists && m->ops->setattr) m->ops->setattr(m, rel, p->uid, p->gid, (int64_t)(mode & ~p->umask & 0777));
    r = fd_install(p, f);
    if (r < 0) kfile_unref(f);
    return r;
}

ssize_t sys_read(int fd, void *buf, size_t n) {
    kproc_t *p = proc_self();
    kfile_t *f = fd_get(p, fd);
    if (!f) return -EBADF;
    if (f->kind != KF_CONSOLE && (f->flags & K_O_ACCMODE) == K_O_WRONLY) return -EBADF;
    switch (f->kind) {
    case KF_FILE:
        if (proc_interrupted()) return -EINTR;
        return f->mnt->ops->read(f, buf, n);
    case KF_PIPE:
        if (f->pipe_write) return -EBADF;
        return pipe_read(f, buf, n);
    case KF_CONSOLE:
        return console_read(f->tty, buf, n);
    }
    return -EBADF;
}

ssize_t sys_write(int fd, const void *buf, size_t n) {
    kproc_t *p = proc_self();
    kfile_t *f = fd_get(p, fd);
    if (!f) return -EBADF;
    if (proc_interrupted()) return -EINTR;
    if (f->kind != KF_CONSOLE && (f->flags & K_O_ACCMODE) == K_O_RDONLY) return -EBADF;
    switch (f->kind) {
    case KF_FILE:
        return f->mnt->ops->write(f, buf, n);
    case KF_PIPE:
        if (!f->pipe_write) return -EBADF;
        return pipe_write(f, buf, n);
    case KF_CONSOLE:
        return console_write(f->tty, buf, n);
    }
    return -EBADF;
}

int sys_close(int fd) {
    kproc_t *p = proc_self();
    kfile_t *f = fd_get(p, fd);
    if (!f) return -EBADF;
    p->fds[fd] = NULL;
    kfile_unref(f);
    return 0;
}

int sys_dup(int fd) {
    kproc_t *p = proc_self();
    kfile_t *f = fd_get(p, fd);
    int r;
    if (!f) return -EBADF;
    kfile_ref(f);
    r = fd_install(p, f);
    if (r < 0) kfile_unref(f);
    return r;
}

int sys_dup2(int oldfd, int newfd) {
    kproc_t *p = proc_self();
    kfile_t *f = fd_get(p, oldfd);
    if (!f) return -EBADF;
    if (newfd < 0 || newfd >= MAX_FDS) return -EBADF;
    if (oldfd == newfd) return newfd;
    kfile_ref(f);
    if (p->fds[newfd]) kfile_unref(p->fds[newfd]);
    p->fds[newfd] = f;
    return newfd;
}

int sys_pipe(int fds[2]) {
    kproc_t *p = proc_self();
    kfile_t *r, *w;
    int a, b;
    if (pipe_create(&r, &w) < 0) return -ENOMEM;
    a = fd_install(p, r);
    if (a < 0) {
        kfile_unref(r);
        kfile_unref(w);
        return a;
    }
    b = fd_install(p, w);
    if (b < 0) {
        sys_close(a);
        kfile_unref(w);
        return b;
    }
    fds[0] = a;
    fds[1] = b;
    return 0;
}

int64_t sys_lseek(int fd, int64_t off, int whence) {
    kfile_t *f = fd_get(proc_self(), fd);
    if (!f) return -EBADF;
    if (f->kind != KF_FILE) return -ESPIPE;
    if (f->mnt->ops->lseek) return f->mnt->ops->lseek(f, off, whence);
    if (f->buf) {
        int64_t base = whence == K_SEEK_CUR ? f->pos : whence == K_SEEK_END ? (int64_t)f->buflen : 0;
        if (base + off < 0) return -EINVAL;
        f->pos = base + off;
        return f->pos;
    }
    return -ESPIPE;
}

int sys_stat(const char *path, kstat_t *st) {
    char abs[KPATH];
    int r;
    if ((r = resolve(path, abs)) < 0) return r;
    if ((r = check_hard(abs)) < 0) return r;
    if ((r = traverse(proc_self(), abs)) < 0) return r;
    return vfs_stat(abs, st);
}

typedef struct {
    kdirent_t *list;
    int n, cap;
    const char *dir;
} dcol_t;

static int dir_cb(void *ctx, const char *name, int type) {
    dcol_t *c = (dcol_t *)ctx;
    if (strcmp(c->dir, "/var/lib") == 0 && strncmp(name, "meta.db", 7) == 0) return 0;
    if (c->n == c->cap) {
        c->cap = c->cap ? c->cap * 2 : 32;
        c->list = (kdirent_t *)realloc(c->list, sizeof(kdirent_t) * (size_t)c->cap);
    }
    snprintf(c->list[c->n].name, sizeof c->list[c->n].name, "%s", name);
    c->list[c->n].type = type;
    c->n++;
    return 0;
}

int sys_readdir(const char *path, kdirent_t **list, int *count) {
    kproc_t *p = proc_self();
    char abs[KPATH];
    kstat_t st;
    const char *rel;
    mount_t *m;
    dcol_t c;
    int r;
    if ((r = resolve(path, abs)) < 0) return r;
    if ((r = check_hard(abs)) < 0) return r;
    if ((r = traverse(p, abs)) < 0) return r;
    if ((r = vfs_stat(abs, &st)) < 0) return r;
    if (st.type != KT_DIR) return -ENOTDIR;
    if (!may(p, &st, 4)) return -EACCES;
    m = vfs_lookup(abs, &rel);
    memset(&c, 0, sizeof c);
    c.dir = abs;
    r = m->ops->readdir(m, rel, dir_cb, &c);
    if (r < 0) {
        free(c.list);
        return r;
    }
    *list = c.list;
    *count = c.n;
    return 0;
}

void sys_freedir(kdirent_t *list) { free(list); }

int sys_mkdir(const char *path, uint32_t mode) {
    kproc_t *p = proc_self();
    char abs[KPATH];
    kstat_t st;
    const char *rel;
    mount_t *m;
    int r;
    if ((r = resolve(path, abs)) < 0) return r;
    if ((r = check_hard(abs)) < 0) return r;
    if ((r = traverse(p, abs)) < 0) return r;
    if (vfs_stat(abs, &st) == 0) return -EEXIST;
    if ((r = check_parent_write(p, abs, NULL)) < 0) return r;
    m = vfs_lookup(abs, &rel);
    if (m->flags & MNT_RDONLY) return -EROFS;
    return m->ops->mkdir(m, rel, mode & ~p->umask & 07777, p->uid, p->gid);
}

int sys_rmdir(const char *path) {
    kproc_t *p = proc_self();
    char abs[KPATH];
    kstat_t st;
    const char *rel;
    mount_t *m;
    int r;
    if ((r = resolve(path, abs)) < 0) return r;
    if ((r = check_hard(abs)) < 0) return r;
    if ((r = traverse(p, abs)) < 0) return r;
    if ((r = vfs_stat(abs, &st)) < 0) return r;
    if (st.type != KT_DIR) return -ENOTDIR;
    if (strcmp(abs, "/") == 0 || is_mountpoint(abs)) return -EBUSY;
    if ((r = check_parent_write(p, abs, &st)) < 0) return r;
    m = vfs_lookup(abs, &rel);
    return m->ops->rmdir(m, rel);
}

int sys_unlink(const char *path) {
    kproc_t *p = proc_self();
    char abs[KPATH];
    kstat_t st;
    const char *rel;
    mount_t *m;
    int r;
    if ((r = resolve(path, abs)) < 0) return r;
    if ((r = check_hard(abs)) < 0) return r;
    if (append_only(abs)) return -EACCES;
    if ((r = traverse(p, abs)) < 0) return r;
    if ((r = vfs_stat(abs, &st)) < 0) return r;
    if (st.type == KT_DIR) return -EISDIR;
    if ((r = check_parent_write(p, abs, &st)) < 0) return r;
    m = vfs_lookup(abs, &rel);
    return m->ops->unlink(m, rel);
}

int sys_rename(const char *from, const char *to) {
    kproc_t *p = proc_self();
    char a[KPATH], b[KPATH];
    kstat_t sa, sb;
    const char *ra, *rb;
    mount_t *ma, *mb;
    int r;
    size_t la;
    if ((r = resolve(from, a)) < 0) return r;
    if ((r = resolve(to, b)) < 0) return r;
    if (check_hard(a) < 0 || check_hard(b) < 0 || append_only(a) || append_only(b) || startup_denied(p, b)) return -EACCES;
    if ((r = traverse(p, a)) < 0) return r;
    if ((r = traverse(p, b)) < 0) return r;
    if ((r = vfs_stat(a, &sa)) < 0) return r;
    if (strcmp(a, b) == 0) return 0;
    if (is_mountpoint(a) || is_mountpoint(b)) return -EBUSY;
    la = strlen(a);
    if (strncmp(b, a, la) == 0 && b[la] == '/') return -EINVAL;
    ma = vfs_lookup(a, &ra);
    mb = vfs_lookup(b, &rb);
    if (ma != mb) return -EXDEV;
    if ((r = check_parent_write(p, a, &sa)) < 0) return r;
    if (vfs_stat(b, &sb) == 0) {
        if (sb.type == KT_DIR && sa.type != KT_DIR) return -EISDIR;
        if ((r = check_parent_write(p, b, &sb)) < 0) return r;
    } else if ((r = check_parent_write(p, b, NULL)) < 0) {
        return r;
    }
    return ma->ops->rename(ma, ra, rb);
}

int sys_truncate(const char *path, uint64_t len) {
    kproc_t *p = proc_self();
    char abs[KPATH];
    kstat_t st;
    const char *rel;
    mount_t *m;
    int r;
    if ((r = resolve(path, abs)) < 0) return r;
    if ((r = check_hard(abs)) < 0 || append_only(abs)) return -EACCES;
    if ((r = traverse(p, abs)) < 0) return r;
    if ((r = vfs_stat(abs, &st)) < 0) return r;
    if (!may(p, &st, 2)) return -EACCES;
    m = vfs_lookup(abs, &rel);
    return m->ops->truncate(m, rel, len);
}

int sys_chmod(const char *path, uint32_t mode) {
    kproc_t *p = proc_self();
    char abs[KPATH];
    kstat_t st;
    const char *rel;
    mount_t *m;
    int r;
    if ((r = resolve(path, abs)) < 0) return r;
    if ((r = check_hard(abs)) < 0) return r;
    if ((r = traverse(p, abs)) < 0) return r;
    if ((r = vfs_stat(abs, &st)) < 0) return r;
    if (p->uid != 0 && p->uid != st.uid) return -EPERM;
    m = vfs_lookup(abs, &rel);
    return m->ops->setattr(m, rel, -1, -1, mode & 07777);
}

int sys_chown(const char *path, int uid, int gid) {
    kproc_t *p = proc_self();
    char abs[KPATH];
    kstat_t st;
    const char *rel;
    mount_t *m;
    int r;
    if ((r = resolve(path, abs)) < 0) return r;
    if ((r = check_hard(abs)) < 0) return r;
    if ((r = traverse(p, abs)) < 0) return r;
    if ((r = vfs_stat(abs, &st)) < 0) return r;
    if (p->uid != 0) {
        /* a regular owner can only switch to a group they belong to */
        if (p->uid != st.uid || (uid >= 0 && (uint32_t)uid != st.uid) || (gid >= 0 && !in_groups(p, (uint32_t)gid)))
            return -EPERM;
    }
    m = vfs_lookup(abs, &rel);
    return m->ops->setattr(m, rel, uid, gid, -1);
}

int sys_access(const char *path, int want) {
    kproc_t *p = proc_self();
    char abs[KPATH];
    kstat_t st;
    int r;
    if ((r = resolve(path, abs)) < 0) return r;
    if ((r = check_hard(abs)) < 0) return r;
    if ((r = traverse(p, abs)) < 0) return r;
    if ((r = vfs_stat(abs, &st)) < 0) return r;
    return may(p, &st, want) ? 0 : -EACCES;
}

int sys_chdir(const char *path) {
    kproc_t *p = proc_self();
    char abs[KPATH];
    kstat_t st;
    int r;
    if ((r = resolve(path, abs)) < 0) return r;
    if ((r = traverse(p, abs)) < 0) return r;
    if ((r = vfs_stat(abs, &st)) < 0) return r;
    if (st.type != KT_DIR) return -ENOTDIR;
    if (!may(p, &st, 1)) return -EACCES;
    snprintf(p->cwd, sizeof p->cwd, "%s", abs);
    return 0;
}

int sys_getcwd(char *buf, size_t n) {
    snprintf(buf, n, "%s", proc_self()->cwd);
    return 0;
}

int sys_realpath(const char *path, char *out, size_t n) {
    char abs[KPATH];
    int r = resolve(path, abs);
    if (r < 0) return r;
    snprintf(out, n, "%s", abs);
    return 0;
}

int sys_ioctl(int fd, int req, void *arg) {
    kfile_t *f = fd_get(proc_self(), fd);
    if (!f) return -EBADF;
    if (f->kind == KF_CONSOLE) return console_ioctl(f->tty, req, arg);
    if (req == K_IOC_ISATTY) return 0;
    return -ENOTTY;
}

int sys_umask(int mask) {
    kproc_t *p = proc_self();
    int old = (int)p->umask;
    if (mask >= 0) p->umask = (uint32_t)mask & 0777;
    return old;
}

/* ---------- mounting ---------- */

int sys_mount(const char *fstype, const char *target, const char *source) {
    kproc_t *p = proc_self();
    char abs[KPATH];
    kstat_t st;
    int r;
    void *priv;
    if (!fstype || strcmp(fstype, "tmpfs") != 0) return -ENODEV;
    if ((r = resolve(target, abs)) < 0) return r;
    if ((r = traverse(p, abs)) < 0) return r;
    if ((r = vfs_stat(abs, &st)) < 0) return r;
    if (st.type != KT_DIR) return -ENOTDIR;
    if (is_mountpoint(abs)) return -EBUSY;
    if (p->uid != 0) {
        /* regular user: only on their own directory inside /home */
        if (st.uid != p->uid || strncmp(abs, "/home/", 6) != 0) return -EPERM;
    }
    priv = tmpfs_new(g_kernel.tmpfs_max, p->uid, p->gid, p->uid == 0 ? 0755 : 0700);
    if (!vfs_mount(abs, "tmpfs", source ? source : "tmpfs", &tmpfs_ops, priv, 0, p->uid)) return -EBUSY;
    audit_log("mount", "type=tmpfs target=%s", abs);
    return 0;
}

/* ---------- virtual disks ---------- */

/* the folder of the data of a partition: only inside /var/lib/disks, in the root */
static int part_folder(const char *backing, char *abs, mount_t **root, const char **rel) {
    kstat_t st;
    int r;
    if ((r = resolve(backing, abs)) < 0) return r;
    if (strncmp(abs, "/var/lib/disks/", 15) != 0 || strstr(abs, "/..")) return -EINVAL;
    if ((r = vfs_stat(abs, &st)) < 0) return r;
    if (st.type != KT_DIR) return -ENOTDIR;
    *root = vfs_lookup(abs, rel);
    if (!*root || (*root)->ops != &rootfs_ops) return -EINVAL;
    return 0;
}

int sys_mount_part(const char *target, const char *dev, const char *backing, uint64_t size, int fat) {
    kproc_t *p = proc_self();
    char abs[KPATH], data[KPATH];
    mount_info_t mi[64];
    mount_t *root;
    const char *rel;
    kstat_t st;
    void *priv;
    int r, n, i;
    if (p->uid != 0) return -EPERM;
    if (!dev || strncmp(dev, "/dev/", 5) != 0 || size == 0) return -EINVAL;
    if ((r = part_folder(backing, data, &root, &rel)) < 0) return r;
    if ((r = resolve(target, abs)) < 0) return r;
    if ((r = vfs_stat(abs, &st)) < 0) return r;
    if (st.type != KT_DIR) return -ENOTDIR;
    if (is_mountpoint(abs)) return -EBUSY;
    if (strncmp(abs, data, strlen(data)) == 0) return -EINVAL;  /* inside itself */
    n = vfs_mounts(mi, 64);
    for (i = 0; i < n; i++)
        if (strcmp(mi[i].source, dev) == 0) return -EBUSY;  /* already mounted somewhere else */
    priv = partfs_new(root, rel, size, fat, 0);
    if (!priv) return -ENOMEM;
    if (!vfs_mount(abs, fat ? "vfat" : "ext4", dev, &partfs_ops, priv, 0, 0)) {
        free(priv);
        return -EBUSY;
    }
    audit_log("mount", "type=%s source=%s target=%s", fat ? "vfat" : "ext4", dev, abs);
    return 0;
}

int sys_part_format(const char *backing) {
    char data[KPATH];
    mount_info_t mi[64];
    mount_t *root;
    const char *rel;
    int r, n, i;
    if (proc_self()->uid != 0) return -EPERM;
    if ((r = part_folder(backing, data, &root, &rel)) < 0) return r;
    n = vfs_mounts(mi, 64);
    for (i = 0; i < n; i++) {
        const char *mrel;
        mount_t *m = vfs_lookup(mi[i].path, &mrel);
        if (m && strcmp(m->path, mi[i].path) == 0 && m->ops == &partfs_ops && partfs_holds(m, rel)) return -EBUSY;  /* mounted */
    }
    r = partfs_wipe(root, rel);
    if (r == 0) audit_log("mkfs", "data=%s", data);
    return r;
}

/* ---------- local mail ----------
 * Delivers a message to /var/mail/<to> (mbox), which only its owner reads. The kernel writes the envelope line
 * itself ("From <who sent> <date>"), so nobody can pretend to be someone else, and escapes the lines of the
 * body that would look like the start of another message.
 */
#define MAIL_MAX (10 * 1024 * 1024)
#define MAILBOX_MAX (200LL * 1024 * 1024)
static pthread_mutex_t mail_lock = PTHREAD_MUTEX_INITIALIZER;

int sys_mail_send(const char *to, const char *data, size_t len) {
    kproc_t *p = proc_self();
    kpasswd_t dest, me;
    char rel[KPATH], hp[KPATH * 2], head[512], when[64];
    struct stat st;
    size_t i, start;
    time_t now = time(NULL);
    struct tm tm;
    FILE *f;
    const char *c;
    int created;
    if (!to || !data) return -EINVAL;
    for (c = to; *c; c++)
        if (!((*c >= 'a' && *c <= 'z') || (*c >= '0' && *c <= '9') || *c == '_' || *c == '-' || *c == '.')) return -EINVAL;
    if (!*to || strlen(to) > 32) return -EINVAL;
    if (len > MAIL_MAX) return -EFBIG;
    if (user_by_name(to, &dest) < 0 || dest.uid == 0) return -ENOENT;
    if (user_by_uid(p->uid, &me) < 0) snprintf(me.name, sizeof me.name, "uid%u", p->uid);
    snprintf(rel, sizeof rel, "/var/mail/%s", to);
    snprintf(hp, sizeof hp, "%s%s", g_kernel.root, rel);
    pthread_mutex_lock(&mail_lock);
    created = stat(hp, &st) != 0;
    if (!created && (long long)st.st_size + (long long)len > MAILBOX_MAX) {
        pthread_mutex_unlock(&mail_lock);
        return -ENOSPC;
    }
    f = fopen(hp, "ab");
    if (!f) {
        int e = -errno;
        pthread_mutex_unlock(&mail_lock);
        return e;
    }
    gmtime_r(&now, &tm);
    strftime(when, sizeof when, "%a %b %e %H:%M:%S %Y", &tm);
    snprintf(head, sizeof head, "From %s@shield %s\n", me.name, when);
    fputs(head, f);
    for (i = 0, start = 0; i <= len; i++) {
        if (i == len || data[i] == '\n') {
            const char *line = data + start;
            size_t n = i - start, k = 0;
            while (k < n && line[k] == '>') k++;
            if (n - k >= 5 && memcmp(line + k, "From ", 5) == 0) fputc('>', f);
            fwrite(line, 1, n, f);
            if (i < len || n > 0) fputc('\n', f);
            start = i + 1;
        }
    }
    fputc('\n', f);
    fclose(f);
    if (created) perm_set(rel, dest.uid, dest.gid, 0600);
    pthread_mutex_unlock(&mail_lock);
    audit_log("mail", "from=%s to=%s bytes=%zu", me.name, to, len);
    return 0;
}

int sys_blkdevs(const char *list) {
    if (proc_self()->uid != 0) return -EPERM;
    return devfs_set_blk(list ? list : "");
}

/* ---------- real drives ----------
 * Pen drives and HDs plugged in by USB, spoken to directly by the USB driver of the HAL (mass storage, SCSI
 * commands): the Android storage is not used, so the partition table and the formats are really written. */
static int raw_name(const char *n) {
    return n && n[0] == 's' && n[1] == 'd' && n[2] >= 'a' && n[2] <= 'z' && n[3] == 0;
}

int sys_rawdisk_list(char *buf, size_t n) {
    if (!buf || n == 0) return -EINVAL;
    buf[0] = 0;
    return hal_raw_list(buf, n) < 0 ? -EIO : 0;
}

int sys_rawdisk_open(const char *name, uint64_t *sectors, uint32_t *ssize) {
    int r;
    if (proc_self()->uid != 0) return -EPERM;
    if (!raw_name(name) || !sectors || !ssize) return -EINVAL;
    r = hal_raw_open(name, sectors, ssize);
    if (r == 0 && *ssize != 512) {  /* the tools count in 512-byte sectors */
        hal_raw_close(name);
        return -EOPNOTSUPP;
    }
    return r;
}

/* a FAT of this drive is mounted */
static int raw_mounted(const char *name) {
    mount_info_t mi[64];
    int n = vfs_mounts(mi, 64), i;
    size_t l = strlen(name);
    for (i = 0; i < n; i++)
        if (!strncmp(mi[i].source, "/dev/", 5) && !strncmp(mi[i].source + 5, name, l) && !strcmp(mi[i].fstype, "vfat")) {
            const char *rel;
            mount_t *m = vfs_lookup(mi[i].path, &rel);
            if (m && m->ops == &fatfs_ops) return 1;
        }
    return 0;
}

int sys_rawdisk_io(const char *name, int write, uint64_t lba, uint32_t count, void *buf) {
    if (proc_self()->uid != 0) return -EPERM;
    if (!raw_name(name) || !buf || count == 0 || count > 2048) return -EINVAL;
    if (write && raw_mounted(name)) return -EBUSY;  /* the kernel's own FAT driver is using it */
    return hal_raw_io(name, write, lba, count, buf);
}

int sys_mount_fat(const char *target, const char *source, const char *drive, uint64_t start, uint64_t sectors, uint32_t uid) {
    char abs[KPATH];
    mount_info_t mi[64];
    kstat_t st;
    kpasswd_t pw;
    uint64_t total = 0;
    uint32_t ssize = 0;
    void *priv;
    int r, n, i;
    if (proc_self()->uid != 0) return -EPERM;
    if (!raw_name(drive) || !source || strncmp(source, "/dev/", 5) != 0 || strncmp(source + 5, drive, strlen(drive)) != 0) return -EINVAL;
    if ((r = resolve(target, abs)) < 0) return r;
    if ((r = vfs_stat(abs, &st)) < 0) return r;
    if (st.type != KT_DIR) return -ENOTDIR;
    if (is_mountpoint(abs)) return -EBUSY;
    n = vfs_mounts(mi, 64);
    for (i = 0; i < n; i++)
        if (strcmp(mi[i].source, source) == 0) return -EBUSY;  /* already mounted somewhere else */
    if ((r = hal_raw_open(drive, &total, &ssize)) < 0) return r;
    if (ssize != 512 || sectors == 0 || start + sectors > total) return -EINVAL;
    if (user_by_uid(uid, &pw) < 0) return -EINVAL;
    priv = fatfs_new(drive, start, sectors, uid, pw.gid, &r);
    if (!priv) return r;
    if (!vfs_mount(abs, "vfat", source, &fatfs_ops, priv, 0, uid)) {
        free(priv);
        return -EBUSY;
    }
    audit_log("mount", "type=vfat source=%s target=%s uid=%u", source, abs, uid);
    return 0;
}

int sys_rawdisk_close(const char *name) {
    int r;
    if (proc_self()->uid != 0) return -EPERM;
    if (!raw_name(name)) return -EINVAL;
    if (raw_mounted(name)) return -EBUSY;  /* umount first */
    r = hal_raw_close(name);
    if (r == 0) audit_log("disk.eject", "dev=%s", name);
    return r;
}

int sys_umount(const char *target) {
    kproc_t *p = proc_self();
    char abs[KPATH];
    const char *rel;
    mount_t *m;
    int r;
    if ((r = resolve(target, abs)) < 0) return r;
    if ((r = check_hard(abs)) < 0) return r;
    m = vfs_lookup(abs, &rel);
    if (!m || strcmp(m->path, abs) != 0) return -EINVAL;
    if (m->flags & MNT_VIRTUAL || strcmp(abs, "/") == 0) return -EBUSY;
    if (p->uid != 0 && m->owner_uid != p->uid) return -EPERM;
    if (m->ops == &partfs_ops && partfs_busy(m)) return -EBUSY;  /* files still open */
    if (m->ops == &fatfs_ops && fatfs_busy(m)) return -EBUSY;
    r = vfs_umount(abs, 0);
    if (r == 0) audit_log("umount", "target=%s", abs);
    return r;
}

int sys_getmounts(mount_info_t *out, int max) { return vfs_mounts(out, max); }

/* ---------- processes ---------- */

int kexec_spawn(kproc_t *parent, const spawn_opts_t *o) {
    kproc_t *self = parent ? parent : proc_self();
    char abs[KPATH], label[64];
    kstat_t st;
    char *data = NULL;
    size_t len = 0;
    prog_main_t entry = NULL;
    char **argv = o->argv;
    int argc = o->argc, r, i, script = 0, helper = 0;
    char **nargv = NULL;

    if (!o->path || !o->argv || o->argc < 1) return -EINVAL;
    if ((r = vfs_normalize(self->cwd, o->path, abs)) < 0) return r;
    if ((r = check_hard(abs)) < 0) return r;
    if ((r = traverse(self, abs)) < 0) return r;
    if ((r = vfs_stat(abs, &st)) < 0) return r;
    if (st.type != KT_REG) return -EACCES;
    if (!may(self, &st, 1)) return -EACCES;
    if (st.size > 4 * 1024 * 1024) return -ENOEXEC;
    if ((r = vfs_read_all(abs, &data, &len)) < 0) return r;

    if (strncmp(data, "#!native ", 9) == 0) {
        char name[64];
        size_t k = 0;
        const char *s = data + 9;
        while (*s && *s != '\n' && *s != '\r' && *s != ' ' && k < sizeof name - 1) name[k++] = *s++;
        name[k] = 0;
        entry = g_kernel.resolver ? g_kernel.resolver(name) : NULL;
    } else if (strncmp(data, "#!shield-native ", 16) == 0) {
        r = native_program(data + 16, &entry);
        if (r < 0) {
            free(data);
            return r;
        }
    } else {
        if (!may(self, &st, 4)) {
            free(data);
            return -EACCES;
        }
        entry = g_kernel.resolver ? g_kernel.resolver("sh") : NULL;
        script = 1;
    }
    free(data);
    if (!entry) return -ENOEXEC;

    if (script) {
        nargv = (char **)calloc((size_t)argc + 2, sizeof(char *));
        nargv[0] = (char *)"sh";
        nargv[1] = abs;
        for (i = 1; i < argc; i++) nargv[i + 1] = argv[i];
        argv = nargv;
        argc = argc + 1;
    }

    /* user switching: free for root; others must have authenticated */
    if (o->uid >= 0 && (uint32_t)o->uid != self->uid) {
        if (self->confined) {
            audit_log("setuid.deny", "target_uid=%d cmd=%s reason=confined", o->uid, abs);
            free(nargv);
            return -EPERM;
        }
        if (self->uid != 0) {
            int64_t now = mono_ms();
            int recent = self->auth_time && now - self->auth_time <= (int64_t)(g_kernel.auth_timeout > 0 ? g_kernel.auth_timeout : 60) * 1000;
            int ok = recent && self->auth_uid == (uint32_t)o->uid;
            if (!ok && o->uid == 0 && user_in_wheel(self->uid) &&
                (sudo_cache_valid(self->uid) || (recent && self->auth_uid == self->uid)))
                ok = 1;
            if (!ok) {
                audit_log("setuid.deny", "target_uid=%d cmd=%s", o->uid, abs);
                free(nargv);
                return -EPERM;
            }
        }
        audit_log("setuid", "from=%u to=%d cmd=%s", self->uid, o->uid, abs);
    }
    /* the only program anyone starts as root: it installs packages that cannot affect the system
     * and decides by the user the kernel reports in sys_caller() */
    helper = self->uid != 0 && !self->confined && strcmp(abs, "/sbin/spi-user") == 0 && st.uid == 0 && !(st.mode & 022) && !script;

    label[0] = 0;
    r = security_pkg_owner(abs, label, sizeof label);
    if (r == -EKEYREJECTED) {
        audit_log("exec.reject", "file=%s reason=modified", abs);
        free(nargv);
        return r;
    }
    if (r < 0) label[0] = 0;
    {
        spawn_opts_t real = *o;
        real.path = abs;
        if (helper) real.uid = 0;
        r = proc_spawn(parent, &real, entry, argc, argv, label[0] ? label : NULL);
    }
    free(nargv);
    return r;
}

int sys_spawn(const spawn_opts_t *o) {
    kproc_t *p = proc_current();
    return kexec_spawn(p, o);
}

int sys_waitpid(int pid, int *status, int nohang) { return proc_wait(pid, status, nohang); }
int sys_kill(int pid, int sig) { return proc_kill(pid, sig, 0); }
int sys_getpid(void) { return proc_self()->pid; }
int sys_getppid(void) { return proc_self()->ppid; }
uint32_t sys_getuid(void) { return proc_self()->uid; }
uint32_t sys_caller(void) { return proc_self()->caller; }
uint32_t sys_getgid(void) { return proc_self()->gid; }
int sys_getpgid(void) { return proc_self()->pgid; }

int sys_getgroups(uint32_t *out, int max) {
    kproc_t *p = proc_self();
    int i, n = p->ngroups < max ? p->ngroups : max;
    for (i = 0; i < n; i++) out[i] = p->groups[i];
    return n;
}

int sys_tcsetpgrp(int pgid) {
    console_set_fg(proc_self()->tty, pgid);
    return 0;
}

int sys_tcgetpgrp(void) { return console_get_fg(proc_self()->tty); }

int sys_signal_ignore(int sig, int ignore) {
    kproc_t *p = proc_self();
    if (sig < 1 || sig > 31 || sig == K_SIGKILL) return -EINVAL;
    if (ignore) p->ignored |= 1u << sig;
    else p->ignored &= ~(1u << sig);
    p->pending &= ~(1u << sig);
    return 0;
}

int sys_interrupted(void) { return proc_interrupted(); }
int sys_proclist(proc_info_t *out, int max) { return proc_list(out, max); }

void sys_sleep_ms(int ms) {
    while (ms > 0 && !proc_interrupted()) {
        int s = ms < 50 ? ms : 50;
        usleep((useconds_t)s * 1000);
        ms -= s;
    }
}

/* ---------- environment ---------- */

const char *sys_getenv(const char *name) { return env_get(proc_self(), name); }
int sys_setenv(const char *name, const char *value) { return env_set(proc_self(), name, value); }
int sys_unsetenv(const char *name) { return env_unset(proc_self(), name); }

int sys_environ(char ***out) {
    kproc_t *p = proc_self();
    int i, n = 0;
    char **e = (char **)calloc(MAX_ENV + 1, sizeof(char *));
    for (i = 0; i < MAX_ENV; i++)
        if (p->env[i]) e[n++] = strdup(p->env[i]);
    *out = e;
    return n;
}

void sys_freeenv(char **env) {
    int i;
    if (!env) return;
    for (i = 0; env[i]; i++) free(env[i]);
    free(env);
}

/* ---------- users and security ---------- */

int sys_getpwnam(const char *name, kpasswd_t *out) { return user_by_name(name, out); }
int sys_getpwuid(uint32_t uid, kpasswd_t *out) { return user_by_uid(uid, out); }

int sys_auth(const char *user, const char *password) {
    kproc_t *p = proc_self();
    kpasswd_t pw;
    if (!user || !password) return -EINVAL;
    if (user_by_name(user, &pw) < 0 || user_verify(user, password) < 0) {
        audit_log("auth.fail", "user=%s", user);
        usleep(1500000); /* delay against brute force */
        return -EACCES;
    }
    p->auth_uid = pw.uid;
    p->auth_time = mono_ms();
    if (pw.uid == p->uid) sudo_cache_set(pw.uid);
    audit_log("auth.ok", "user=%s", user);
    return 0;
}

int sys_auth_valid(uint32_t uid) {
    kproc_t *p = proc_self();
    if (uid != p->uid) return 0;
    return sudo_cache_valid(uid);
}

int sys_passwd(const char *user, const char *oldpw, const char *newpw) {
    kproc_t *p = proc_self();
    kpasswd_t pw;
    int r;
    if (!user || !newpw || strlen(newpw) < 4) return -EINVAL;
    if (user_by_name(user, &pw) < 0) return -ENOENT;
    if (p->uid != 0) {
        if (pw.uid != p->uid) return -EPERM;
        if (!oldpw || user_verify(user, oldpw) < 0) {
            audit_log("passwd.fail", "user=%s", user);
            usleep(1500000);
            return -EACCES;
        }
    }
    r = user_set_password(user, newpw);
    if (r == 0) audit_log("passwd", "user=%s", user);
    return r;
}

/* the password hash of the account that calls (Shield Backup, "Conta"): never of another one */
int sys_own_hash(char *out, size_t n) {
    kpasswd_t pw;
    if (user_by_uid(proc_self()->uid, &pw) < 0) return -ENOENT;
    return user_get_hash(pw.name, out, n);
}

/* puts back the password hash of the account that calls, from its own backup */
int sys_set_own_hash(const char *hash) {
    kpasswd_t pw;
    int r;
    if (user_by_uid(proc_self()->uid, &pw) < 0) return -ENOENT;
    r = user_set_hash(pw.name, hash);
    audit_log(r == 0 ? "passwd.restore" : "passwd.restore.fail", "user=%s", pw.name);
    return r;
}

int sys_useradd(const char *name, const char *password, int wheel) {
    int r;
    if (proc_self()->uid != 0) return -EPERM;
    if (!password || strlen(password) < 4) return -EINVAL;
    r = user_add(name, password, wheel);
    if (r >= 0) audit_log("useradd", "user=%s uid=%d wheel=%d", name, r, wheel);
    return r;
}

/* creates the folders of the account in /data when they are missing (systems from before /data) */
int sys_user_data(const char *name) {
    if (proc_self()->uid != 0) return -EPERM;
    return name ? user_data_dirs(name) : -EINVAL;
}

int sys_userdel(const char *name) {
    int r;
    if (proc_self()->uid != 0) return -EPERM;
    r = user_del(name);
    if (r == 0) audit_log("userdel", "user=%s", name);
    return r;
}

int sys_in_group(const char *group) {
    kpasswd_t pw;
    if (user_by_uid(proc_self()->uid, &pw) < 0) return 0;
    return user_in_group(pw.name, group);
}

int sys_audit(const char *event, const char *detail) {
    char ev[80];
    if (!event) return -EINVAL;
    snprintf(ev, sizeof ev, "%s%s", proc_self()->uid == 0 ? "" : "user.", event);
    audit_log(ev, "%s", detail ? detail : "");
    return 0;
}

int sys_device_key(uint8_t out[32]) { return proc_self()->confined ? -EACCES : security_device_key(proc_self()->uid, out); }

int sys_keyring_set(const char *name, const void *data, size_t len) {
    if (proc_self()->confined) return -EACCES;
    return keyring_set(proc_self()->uid, name, data, len);
}

int sys_keyring_get(int uid, const char *name, void *out, size_t max) {
    if (proc_self()->confined) return -EACCES;
    kproc_t *p = proc_self();
    if (uid < 0) uid = (int)p->uid;
    if ((uint32_t)uid != p->uid && p->uid != 0) return -EPERM;
    return keyring_get((uint32_t)uid, name, out, max);
}

int sys_keyring_clear(const char *name) { return proc_self()->confined ? -EACCES : keyring_clear(proc_self()->uid, name); }

int sys_keyring_clear_uid(int uid, const char *name) {
    kproc_t *p = proc_self();
    if (p->confined) return -EACCES;
    if (uid < 0) uid = (int)p->uid;
    if ((uint32_t)uid != p->uid && p->uid != 0) return -EPERM;
    return keyring_clear((uint32_t)uid, name);
}

/* bytes downloaded by each package ("system" for the Terminal and the system, "updates" for packages), for the
 * Network app. Only the kernel writes the file; an administrator may delete it to start again. */
#define NET_USAGE "/var/lib/net-usage"
static pthread_mutex_t usage_lock = PTHREAD_MUTEX_INITIALIZER;

void net_count(const char *who, long long bytes) {
    char *data = NULL, *ln, *save = NULL, out[8192];
    size_t len, o = 0;
    int found = 0;
    if (bytes <= 0) return;
    if (!who || !*who) who = "system";
    pthread_mutex_lock(&usage_lock);
    if (host_read_file(NET_USAGE, &data, &len) == 0) {
        for (ln = strtok_r(data, "\n", &save); ln; ln = strtok_r(NULL, "\n", &save)) {
            char name[64];
            long long n;
            if (sscanf(ln, "%63s %lld", name, &n) != 2) continue;
            if (strcmp(name, who) == 0) {
                n += bytes;
                found = 1;
            }
            if (o < sizeof out - 100) o += (size_t)snprintf(out + o, sizeof out - o, "%s %lld\n", name, n);
        }
        free(data);
    }
    if (!found && o < sizeof out - 100) o += (size_t)snprintf(out + o, sizeof out - o, "%s %lld\n", who, bytes);
    if (host_write_file(NET_USAGE, out, o, 0) == 0) perm_set(NET_USAGE, 0, 0, 0644);
    pthread_mutex_unlock(&usage_lock);
}

int sys_net_fetch(const char *url, char **out, size_t *len) {
    int r;
    if (!url) return -EINVAL;
    r = security_net_check(url);
    if (r < 0) return r;
    r = hal_net_fetch(url, out, len);
    if (r >= 0 && len) net_count(proc_self()->pkg, (long long)*len);
    return r;
}

int sys_download_check(const char *url, int tor) { return url ? security_download_check(url, tor) : -EINVAL; }

int sys_tor_start(const char *lib, size_t n, int (*step)(long done, long total)) {
    kproc_t *p = proc_self();
    if (!security_privacy_on("net") || (p->pkg[0] && !security_pkg_has_perm(p->pkg, "net"))) return -EACCES;
    return hal_tor_start(lib, n, step);
}

void sys_tor_stop(void) { hal_tor_stop(); }

/* one line of the Tor configuration a program may set; nothing that opens a port, writes files or runs programs */
static int tor_line_ok(const char *l, size_t n, int *bridges) {
    char line[256];
    if (n == 0) return 1;
    if (n >= sizeof line) return 0;
    memcpy(line, l, n);
    line[n] = 0;
    for (size_t i = 0; i < n; i++) {
        char c = line[i];
        if (!(isalnum((unsigned char)c) || c == ' ' || c == '.' || c == ':' || c == '[' || c == ']' || c == '{' || c == '}' || c == ',')) return 0;
    }
    if (!strcmp(line, "UseBridges 0") || !strcmp(line, "UseBridges 1") || !strcmp(line, "StrictNodes 0") || !strcmp(line, "StrictNodes 1")) return 1;
    if (!strncmp(line, "ExitNodes ", 10)) {  /* {cc} or {cc},{cc}... */
        const char *p = line + 10;
        for (;;) {
            if (p[0] != '{' || !isalpha((unsigned char)p[1]) || !isalpha((unsigned char)p[2]) || p[3] != '}') return 0;
            p += 4;
            if (!*p) return 1;
            if (*p++ != ',') return 0;
        }
    }
    if (!strncmp(line, "Bridge ", 7)) {  /* address:port [40 hex]: plain bridges, no pluggable transports */
        if (++*bridges > 12) return 0;
        char *addr = line + 7, *sp = strchr(addr, ' '), *fp = sp ? sp + 1 : NULL;
        if (sp) *sp = 0;
        char *colon = strrchr(addr, ':');
        if (!colon || colon == addr) return 0;
        long port = strtol(colon + 1, NULL, 10);
        if (port < 1 || port > 65535 || strspn(colon + 1, "0123456789") != strlen(colon + 1)) return 0;
        *colon = 0;
        if (addr[0] == '[') {
            size_t al = strlen(addr);
            if (al < 4 || addr[al - 1] != ']' || strspn(addr + 1, "0123456789abcdefABCDEF:") != al - 2) return 0;
        } else {
            int dots = 0;
            for (char *q = addr; *q; q++) {
                if (*q == '.') dots++;
                else if (!isdigit((unsigned char)*q)) return 0;
            }
            if (dots != 3) return 0;
        }
        if (fp && (strlen(fp) != 40 || strspn(fp, "0123456789abcdefABCDEF") != 40)) return 0;
        return 1;
    }
    return 0;
}

int sys_tor_config(const char *text) {
    kproc_t *p = proc_self();
    if (!text) return -EINVAL;
    if (!security_privacy_on("net") || (p->pkg[0] && !security_pkg_has_perm(p->pkg, "net"))) return -EACCES;
    size_t len = strlen(text);
    if (len > 4096) return -E2BIG;
    int bridges = 0;
    for (const char *l = text; *l;) {
        const char *e = strchr(l, '\n');
        size_t n = e ? (size_t)(e - l) : strlen(l);
        if (!tor_line_ok(l, n, &bridges)) return -EINVAL;
        l += n + (e ? 1 : 0);
    }
    int r = hal_tor_config(text);
    if (r == 0) audit_log("tor.config", "bytes=%zu bridges=%d", len, bridges);
    return r;
}

/* the HAL keeps the file (Android closes it at the end), so the size comes from the progress */
static __thread int (*t_dl_step)(long done, long total);
static __thread long t_dl_done;

static int dl_step(long done, long total) {
    if (done > t_dl_done) t_dl_done = done;
    return t_dl_step ? t_dl_step(done, total) : 1;
}

int sys_download(const char *url, int fd, int tor, int (*step)(long done, long total), char *reply, size_t n) {
    int h, r;
    if (!url) return -EINVAL;
    if ((r = security_download_check(url, tor > 0)) < 0) return r;
    if ((h = ksession_host_fd(fd)) < 0) return h;
    t_dl_step = step;
    t_dl_done = 0;
    r = hal_download(url, h, tor, dl_step, reply, n);
    t_dl_step = NULL;
    if (r == 0 && reply && strcmp(reply, "ok") == 0) net_count(proc_self()->pkg, (long long)t_dl_done);
    return r;
}

/* ---------- browser connections ---------- */

#define MAX_CONNS 256
#define CONNS_PER_PROC 48
static struct {
    int used, pid, fd;
    long long bytes;
    char pkg[64];
} conns[MAX_CONNS];
static pthread_mutex_t conns_lock = PTHREAD_MUTEX_INITIALIZER;

static void conn_free(int i) {
    close(conns[i].fd);
    net_count(conns[i].pkg, conns[i].bytes);
    conns[i].used = 0;
}

int sys_conn_open(const char *host, int port, int tls, int tor, const char *isolation) {
    kproc_t *p = proc_self();
    int r, fd = -1, i, slot = -1, mine = 0;
    char iso[256];
    if (!host || port <= 0 || port > 65535 || tor < 0 || tor > 65535) return -EINVAL;
    if ((r = security_conn_check(host, tls, tor > 0)) < 0) return r;
    /* the isolation key carries the process, so two programs never share a Tor circuit */
    snprintf(iso, sizeof iso, "%d:%s", p->pid, isolation ? isolation : "");
    pthread_mutex_lock(&conns_lock);
    for (i = 0; i < MAX_CONNS; i++) {
        if (conns[i].used && !proc_exists(conns[i].pid)) conn_free(i); /* left open by a program that ended */
        if (conns[i].used && conns[i].pid == p->pid) mine++;
        if (!conns[i].used && slot < 0) slot = i;
    }
    if (slot >= 0) conns[slot].used = 2; /* reserved */
    pthread_mutex_unlock(&conns_lock);
    if (slot < 0 || mine >= CONNS_PER_PROC) {
        if (slot >= 0) conns[slot].used = 0;
        return -EMFILE;
    }
    r = hal_conn_open(host, port, tls, tor, iso, &fd);
    pthread_mutex_lock(&conns_lock);
    if (r < 0) conns[slot].used = 0;
    else {
        conns[slot].used = 1;
        conns[slot].pid = p->pid;
        conns[slot].fd = fd;
        conns[slot].bytes = 0;
        snprintf(conns[slot].pkg, sizeof conns[slot].pkg, "%s", p->pkg);
        r = slot;
    }
    pthread_mutex_unlock(&conns_lock);
    return r;
}

static int conn_fd(int h) {
    int fd = -EBADF;
    if (h < 0 || h >= MAX_CONNS) return -EBADF;
    pthread_mutex_lock(&conns_lock);
    if (conns[h].used == 1 && conns[h].pid == proc_self()->pid) fd = conns[h].fd;
    pthread_mutex_unlock(&conns_lock);
    return fd;
}

int sys_conn_read(int h, void *buf, size_t n, int timeout_ms) {
    kproc_t *p = proc_self();
    int fd = conn_fd(h), waited = 0;
    ssize_t r;
    if (fd < 0) return fd;
    if (!buf) return -EINVAL;
    if (n > (1 << 20)) n = 1 << 20;
    /* waits in slices, so a program that is killed does not stay stuck on a slow site */
    for (;;) {
        struct pollfd pf = {fd, POLLIN, 0};
        int slice = timeout_ms < 0 ? 250 : (timeout_ms - waited < 250 ? timeout_ms - waited : 250);
        int pr = poll(&pf, 1, slice > 0 ? slice : 0);
        if (pr < 0 && errno != EINTR) return -errno;
        if (pr > 0) break;
        if (p->killed || p->pending) return -EINTR;
        waited += slice;
        if (timeout_ms >= 0 && waited >= timeout_ms) return -ETIMEDOUT;
    }
    r = read(fd, buf, n);
    if (r < 0) return -errno;
    pthread_mutex_lock(&conns_lock);
    if (conns[h].used == 1) conns[h].bytes += r;
    pthread_mutex_unlock(&conns_lock);
    return (int)r;
}

int sys_conn_write(int h, const void *buf, size_t n) {
    int fd = conn_fd(h);
    size_t done = 0;
    if (fd < 0) return fd;
    if (!buf) return -EINVAL;
    while (done < n) {
        ssize_t w = send(fd, (const char *)buf + done, n - done, MSG_NOSIGNAL);
        if (w < 0) {
            if (errno == EINTR) continue;
            return -errno;
        }
        done += (size_t)w;
    }
    return (int)done;
}

int sys_conn_close(int h) {
    int r = -EBADF;
    if (h < 0 || h >= MAX_CONNS) return -EBADF;
    pthread_mutex_lock(&conns_lock);
    if (conns[h].used == 1 && conns[h].pid == proc_self()->pid) {
        conn_free(h);
        r = 0;
    }
    pthread_mutex_unlock(&conns_lock);
    return r;
}

int sys_pkg_fetch(const char *name, int build, void (*progress)(long done, long total), char **out, size_t *len) {
    const char *c;
    int r;
    if (proc_self()->uid != 0) return -EPERM;
    if (!name || !*name || strlen(name) > 63) return -EINVAL;
    for (c = name; *c; c++)
        if (!(*c >= 'a' && *c <= 'z') && !(*c >= '0' && *c <= '9') && *c != '-') return -EINVAL;
    if ((r = security_official_check()) < 0) return r;
    audit_log("pkg.fetch", "name=%s build=%d", name, build);
    r = hal_pkg_fetch(name, build, progress, out, len);
    if (r >= 0 && len) net_count("updates", (long long)*len);
    return r;
}

int sys_tool_run(const char *dex, size_t n, const char *req, size_t rn, char **out, size_t *len) {
    return hal_tool_run(dex, n, req, rn, out, len);
}

int sys_java_start(const char *code, size_t n, int *sock) { return hal_java_start(code, n, sock); }
void sys_java_stop(int id) { hal_java_stop(id); }

int sys_app_key(char hex[65]) { return hal_app_key(hex); }

int sys_open_window(const char *path) {
    if (!g_kernel.gui) return -ENODEV;
    return hal_open_window(path);
}

int sys_exe(char *path, size_t n, char *pkg, size_t pn) {
    kproc_t *p = proc_self();
    snprintf(path, n, "%s", p->exe);
    snprintf(pkg, pn, "%s", p->pkg);
    return 0;
}

int sys_getrandom(void *buf, size_t n) {
    csprng_bytes(buf, n);
    return (int)n;
}

void sys_confine(void) { proc_self()->confined = 1; }

int sys_allowed(const char *permission) {
    kproc_t *p = proc_self();
    return !p->pkg[0] || security_pkg_has_perm(p->pkg, permission);
}

/* ---------- system ---------- */

int sys_reboot(int mode) {
    if (proc_self()->uid != 0) return -EPERM;
    kernel_shutdown(mode);
    return 0;
}

int sys_sync(void) {
    perm_flush();
    return 0;
}

int64_t sys_uptime(void) { return mono_ms() - g_kernel.boot_mono_ms; }

int sys_uname(char *buf, size_t n) {
#if defined(__aarch64__)
    const char *arch = "aarch64";
#elif defined(__arm__)
    const char *arch = "armv7l";
#elif defined(__x86_64__)
    const char *arch = "x86_64";
#elif defined(__i386__)
    const char *arch = "i686";
#else
    const char *arch = "unknown";
#endif
    snprintf(buf, n, "%s %s %s %s %s", SHIELD_OS_NAME, g_kernel.hostname, SHIELD_OS_VERSION, SHIELD_KERNEL_NAME, arch);
    return 0;
}
