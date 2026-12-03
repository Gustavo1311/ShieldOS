/*
 * Shield OS - "rootfs" backend: the tree extracted from the zip, kept in the private
 * area of the app. Every path goes through a jail (realpath) that prevents
 * escaping from the root directory, even with symbolic links.
 */
#include "kinternal.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <dirent.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <limits.h>

typedef struct {
    char root[KPATH];
    size_t rootlen;
} rootfs_t;

void *rootfs_new(const char *host_root) {
    rootfs_t *r = (rootfs_t *)calloc(1, sizeof *r);
    char real[PATH_MAX];
    if (!realpath(host_root, real)) snprintf(real, sizeof real, "%s", host_root);
    snprintf(r->root, sizeof r->root, "%s", real);
    r->rootlen = strlen(r->root);
    return r;
}

static int inside(rootfs_t *r, const char *real) {
    return strncmp(real, r->root, r->rootlen) == 0 && (real[r->rootlen] == 0 || real[r->rootlen] == '/');
}

/* builds the host path and confirms it is inside the jail */
static int host_path(mount_t *m, const char *rel, char *out) {
    rootfs_t *r = (rootfs_t *)m->priv;
    char real[PATH_MAX];
    if (snprintf(out, KPATH * 2, "%s%s", r->root, strcmp(rel, "/") == 0 ? "" : rel) >= KPATH * 2)
        return -ENAMETOOLONG;
    if (realpath(out, real)) {
        if (!inside(r, real)) return -EACCES;
    } else {
        /* does not exist: checks the parent directory */
        char parent[KPATH * 2];
        char *slash;
        snprintf(parent, sizeof parent, "%s", out);
        slash = strrchr(parent, '/');
        if (slash && slash != parent) *slash = 0;
        if (realpath(parent, real) && !inside(r, real)) return -EACCES;
    }
    return 0;
}

static int map_flags(int f) {
    int h = 0;
    switch (f & K_O_ACCMODE) {
    case K_O_WRONLY: h = O_WRONLY; break;
    case K_O_RDWR: h = O_RDWR; break;
    default: h = O_RDONLY;
    }
    if (f & K_O_CREAT) h |= O_CREAT;
    if (f & K_O_EXCL) h |= O_EXCL;
    if (f & K_O_TRUNC) h |= O_TRUNC;
    if (f & K_O_APPEND) h |= O_APPEND;
    return h | O_CLOEXEC | O_NOFOLLOW;
}

static int r_open(mount_t *m, const char *rel, int flags, uint32_t mode, kfile_t *f) {
    char hp[KPATH * 2];
    struct stat st;
    int fd, r = host_path(m, rel, hp);
    (void)mode;
    if (r < 0) return r;
    if (stat(hp, &st) == 0 && S_ISDIR(st.st_mode)) return -EISDIR;
    fd = open(hp, map_flags(flags), 0600);
    if (fd < 0) return -errno;
    f->hfd = fd;
    return 0;
}

static ssize_t r_read(kfile_t *f, void *buf, size_t n) {
    ssize_t r = read((int)f->hfd, buf, n);
    return r < 0 ? -errno : r;
}

static ssize_t r_write(kfile_t *f, const void *buf, size_t n) {
    ssize_t r = write((int)f->hfd, buf, n);
    return r < 0 ? -errno : r;
}

static int r_close(kfile_t *f) {
    if (f->hfd >= 0) close((int)f->hfd);
    f->hfd = -1;
    return 0;
}

static int64_t r_lseek(kfile_t *f, int64_t off, int whence) {
    int w = whence == K_SEEK_CUR ? SEEK_CUR : whence == K_SEEK_END ? SEEK_END : SEEK_SET;
    off_t r = lseek((int)f->hfd, (off_t)off, w);
    return r < 0 ? -errno : (int64_t)r;
}

static int r_stat(mount_t *m, const char *rel, kstat_t *ks) {
    char hp[KPATH * 2];
    struct stat st;
    uint32_t uid, gid, mode;
    int r = host_path(m, rel, hp);
    if (r < 0) return r;
    if (stat(hp, &st) != 0) return -errno;
    memset(ks, 0, sizeof *ks);
    ks->type = S_ISDIR(st.st_mode) ? KT_DIR : KT_REG;
    ks->size = S_ISDIR(st.st_mode) ? 4096 : (uint64_t)st.st_size;
    ks->mtime = (int64_t)st.st_mtime;
    if (perm_get(rel, &uid, &gid, &mode) == 0) {
        ks->uid = uid;
        ks->gid = gid;
        ks->mode = mode;
    } else {
        ks->uid = 0;
        ks->gid = 0;
        ks->mode = ks->type == KT_DIR ? 0755 : 0644;
    }
    return 0;
}

static int r_readdir(mount_t *m, const char *rel, readdir_cb cb, void *ctx) {
    char hp[KPATH * 2];
    DIR *d;
    struct dirent *e;
    int r = host_path(m, rel, hp);
    if (r < 0) return r;
    d = opendir(hp);
    if (!d) return -errno;
    while ((e = readdir(d))) {
        int type = KT_REG;
        if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0) continue;
        if (e->d_type == DT_DIR) type = KT_DIR;
        else if (e->d_type == DT_UNKNOWN || e->d_type == DT_LNK) {
            char full[KPATH * 3];
            struct stat st;
            snprintf(full, sizeof full, "%s/%s", hp, e->d_name);
            if (stat(full, &st) == 0 && S_ISDIR(st.st_mode)) type = KT_DIR;
        }
        if (cb(ctx, e->d_name, type)) break;
    }
    closedir(d);
    return 0;
}

static int r_mkdir(mount_t *m, const char *rel, uint32_t mode, uint32_t uid, uint32_t gid) {
    char hp[KPATH * 2];
    int r = host_path(m, rel, hp);
    if (r < 0) return r;
    if (mkdir(hp, 0700) != 0) return -errno;
    perm_set(rel, uid, gid, mode);
    return 0;
}

static int r_unlink(mount_t *m, const char *rel) {
    char hp[KPATH * 2];
    int r = host_path(m, rel, hp);
    if (r < 0) return r;
    if (unlink(hp) != 0) return -errno;
    perm_remove(rel);
    return 0;
}

static int r_rmdir(mount_t *m, const char *rel) {
    char hp[KPATH * 2];
    int r = host_path(m, rel, hp);
    if (r < 0) return r;
    if (rmdir(hp) != 0) return -errno;
    perm_remove(rel);
    return 0;
}

static int r_rename(mount_t *m, const char *from, const char *to) {
    char a[KPATH * 2], b[KPATH * 2];
    int r = host_path(m, from, a);
    if (r < 0) return r;
    r = host_path(m, to, b);
    if (r < 0) return r;
    if (rename(a, b) != 0) return -errno;
    perm_remove(to);
    perm_rename(from, to);
    return 0;
}

static int r_truncate(mount_t *m, const char *rel, uint64_t len) {
    char hp[KPATH * 2];
    int r = host_path(m, rel, hp);
    if (r < 0) return r;
    if (truncate(hp, (off_t)len) != 0) return -errno;
    return 0;
}

static int r_setattr(mount_t *m, const char *rel, int64_t uid, int64_t gid, int64_t mode) {
    kstat_t st;
    int r = r_stat(m, rel, &st);
    if (r < 0) return r;
    perm_set(rel, uid >= 0 ? (uint32_t)uid : st.uid, gid >= 0 ? (uint32_t)gid : st.gid,
             mode >= 0 ? (uint32_t)mode : st.mode);
    return 0;
}

static int r_usage(mount_t *m, uint64_t *total, uint64_t *used) {
    rootfs_t *r = (rootfs_t *)m->priv;
    struct statvfs sv;
    if (statvfs(r->root, &sv) != 0) return -errno;
    *total = (uint64_t)sv.f_blocks * sv.f_frsize;
    *used = *total - (uint64_t)sv.f_bavail * sv.f_frsize;
    return 0;
}

const fs_ops_t rootfs_ops = {
    .open = r_open, .read = r_read, .write = r_write, .close = r_close, .lseek = r_lseek,
    .stat = r_stat, .readdir = r_readdir, .mkdir = r_mkdir, .unlink = r_unlink, .rmdir = r_rmdir,
    .rename = r_rename, .truncate = r_truncate, .setattr = r_setattr, .usage = r_usage,
};
