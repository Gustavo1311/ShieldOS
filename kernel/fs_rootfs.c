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
    /* key of the owners and modes in meta.db: "" for the system, the place of the data for a partition */
    char prefix[KPATH];
} rootfs_t;

/* "prefix + rel": the name of a file in the permission database */
static const char *pkey(mount_t *m, const char *rel, char *buf) {
    rootfs_t *r = (rootfs_t *)m->priv;
    if (!r->prefix[0]) return rel;
    snprintf(buf, KPATH * 2, "%s%s", r->prefix, strcmp(rel, "/") == 0 ? "" : rel);
    return buf;
}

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
    char key[KPATH * 2];
    if (perm_get(pkey(m, rel, key), &uid, &gid, &mode) == 0) {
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
    char key[KPATH * 2];
    if (mkdir(hp, 0700) != 0) return -errno;
    perm_set(pkey(m, rel, key), uid, gid, mode);
    return 0;
}

static int r_unlink(mount_t *m, const char *rel) {
    char hp[KPATH * 2];
    int r = host_path(m, rel, hp);
    if (r < 0) return r;
    char key[KPATH * 2];
    if (unlink(hp) != 0) return -errno;
    perm_remove(pkey(m, rel, key));
    return 0;
}

static int r_rmdir(mount_t *m, const char *rel) {
    char hp[KPATH * 2];
    int r = host_path(m, rel, hp);
    if (r < 0) return r;
    char key[KPATH * 2];
    if (rmdir(hp) != 0) return -errno;
    perm_remove(pkey(m, rel, key));
    return 0;
}

static int r_rename(mount_t *m, const char *from, const char *to) {
    char a[KPATH * 2], b[KPATH * 2];
    int r = host_path(m, from, a);
    if (r < 0) return r;
    r = host_path(m, to, b);
    if (r < 0) return r;
    char ka[KPATH * 2], kb[KPATH * 2];
    if (rename(a, b) != 0) return -errno;
    perm_remove(pkey(m, to, kb));
    perm_rename(pkey(m, from, ka), pkey(m, to, kb));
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
    char key[KPATH * 2];
    if (r < 0) return r;
    perm_set(pkey(m, rel, key), uid >= 0 ? (uint32_t)uid : st.uid, gid >= 0 ? (uint32_t)gid : st.gid,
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

/* ---------- partitions of the virtual disks ----------
 * A partition keeps its files in a folder of the system (/var/lib/disks/<disk>/p<N>), with the same jail as
 * the root, and a size it never goes past: writes beyond it fail with ENOSPC, like a full disk. The owners and
 * modes are kept in meta.db under the name of that folder. In "vfat" there are no Unix permissions (everything
 * belongs to who mounted it) and no file goes past 4 GiB, like the real FAT32.
 */
typedef struct {
    rootfs_t base;       /* first: the functions of the root work on it */
    uint64_t quota, used;
    int fat, open;
    uint32_t owner;
    pthread_mutex_t lock;
} partfs_t;

#define FAT_MAX 4294967295ULL

static uint64_t du(const char *dir) {
    uint64_t sum = 0;
    DIR *d = opendir(dir);
    struct dirent *e;
    if (!d) return 0;
    while ((e = readdir(d))) {
        char full[PATH_MAX];
        struct stat st;
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        snprintf(full, sizeof full, "%s/%s", dir, e->d_name);
        if (lstat(full, &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) sum += du(full);
        else if (S_ISREG(st.st_mode)) sum += (uint64_t)st.st_size;
    }
    closedir(d);
    return sum;
}

/* removes everything inside dir (and dir itself when self) */
static int wipe(const char *dir, int self) {
    DIR *d = opendir(dir);
    struct dirent *e;
    int r = 0;
    if (!d) return -errno;
    while ((e = readdir(d))) {
        char full[PATH_MAX];
        struct stat st;
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        snprintf(full, sizeof full, "%s/%s", dir, e->d_name);
        if (lstat(full, &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) {
            if (wipe(full, 1) < 0) r = -EIO;
        } else if (unlink(full) != 0) r = -errno;
    }
    closedir(d);
    if (self && rmdir(dir) != 0) r = -errno;
    return r;
}

void *partfs_new(mount_t *root, const char *rel, uint64_t quota, int fat, uint32_t owner) {
    char hp[KPATH * 2];
    partfs_t *p;
    if (host_path(root, rel, hp) < 0) return NULL;
    p = (partfs_t *)calloc(1, sizeof *p);
    if (!p) return NULL;
    {
        char real[PATH_MAX];
        if (!realpath(hp, real)) snprintf(real, sizeof real, "%s", hp);
        snprintf(p->base.root, sizeof p->base.root, "%s", real);
    }
    p->base.rootlen = strlen(p->base.root);
    /* the names of the files of the partition are kept apart from those of the folder that holds them */
    snprintf(p->base.prefix, sizeof p->base.prefix, "%s/.part", rel);
    p->quota = quota;
    p->fat = fat;
    p->owner = owner;
    p->used = du(p->base.root);
    pthread_mutex_init(&p->lock, NULL);
    return p;
}

/* whether this mounted partition keeps its files in the folder rel */
int partfs_holds(mount_t *m, const char *rel) {
    partfs_t *p = (partfs_t *)m->priv;
    size_t l = strlen(rel);
    return p && strncmp(p->base.prefix, rel, l) == 0 && strcmp(p->base.prefix + l, "/.part") == 0;
}

int partfs_busy(mount_t *m) {
    partfs_t *p = (partfs_t *)m->priv;
    int n;
    pthread_mutex_lock(&p->lock);
    n = p->open;
    pthread_mutex_unlock(&p->lock);
    return n > 0;
}

/* size of a file of the partition, or 0 */
static uint64_t fsize(mount_t *m, const char *rel) {
    char hp[KPATH * 2];
    struct stat st;
    if (host_path(m, rel, hp) < 0 || stat(hp, &st) != 0 || !S_ISREG(st.st_mode)) return 0;
    return (uint64_t)st.st_size;
}

static void account(partfs_t *p, int64_t delta) {
    pthread_mutex_lock(&p->lock);
    if (delta < 0 && (uint64_t)(-delta) > p->used) p->used = 0;
    else p->used = (uint64_t)((int64_t)p->used + delta);
    pthread_mutex_unlock(&p->lock);
}

static int p_open(mount_t *m, const char *rel, int flags, uint32_t mode, kfile_t *f) {
    partfs_t *p = (partfs_t *)m->priv;
    uint64_t before = (flags & K_O_TRUNC) ? fsize(m, rel) : 0;
    int r = r_open(m, rel, flags, mode, f);
    if (r < 0) return r;
    if (before) account(p, -(int64_t)before);
    pthread_mutex_lock(&p->lock);
    p->open++;
    pthread_mutex_unlock(&p->lock);
    return 0;
}

static ssize_t p_write(kfile_t *f, const void *buf, size_t n) {
    partfs_t *p = (partfs_t *)f->mnt->priv;
    struct stat st;
    off_t at;
    uint64_t end, grow = 0;
    ssize_t r;
    if (fstat((int)f->hfd, &st) != 0) return -errno;
    at = (f->flags & K_O_APPEND) ? st.st_size : lseek((int)f->hfd, 0, SEEK_CUR);
    if (at < 0) return -errno;
    end = (uint64_t)at + n;
    if (p->fat && end > FAT_MAX) {
        if ((uint64_t)at >= FAT_MAX) return -EFBIG;
        n = (size_t)(FAT_MAX - (uint64_t)at);
        end = FAT_MAX;
    }
    pthread_mutex_lock(&p->lock);
    if (end > (uint64_t)st.st_size) grow = end - (uint64_t)st.st_size;
    if (grow > 0 && p->used + grow > p->quota) {
        uint64_t room = p->quota > p->used ? p->quota - p->used : 0;
        if (room == 0 || end - grow + room <= (uint64_t)at) {
            pthread_mutex_unlock(&p->lock);
            return -ENOSPC;
        }
        n = (size_t)(end - grow + room - (uint64_t)at);  /* what still fits */
        grow = room;
    }
    p->used += grow;  /* reserved before writing, so two writers cannot pass the size together */
    pthread_mutex_unlock(&p->lock);
    r = write((int)f->hfd, buf, n);
    if (r < 0 || (size_t)r < n) {
        uint64_t wrote = r < 0 ? 0 : (uint64_t)r, real = (uint64_t)at + wrote, got = real > (uint64_t)st.st_size ? real - (uint64_t)st.st_size : 0;
        account(p, (int64_t)got - (int64_t)grow);
    }
    return r < 0 ? -errno : r;
}

static int p_close(kfile_t *f) {
    partfs_t *p = (partfs_t *)f->mnt->priv;
    pthread_mutex_lock(&p->lock);
    if (p->open > 0) p->open--;
    pthread_mutex_unlock(&p->lock);
    return r_close(f);
}

static int p_stat(mount_t *m, const char *rel, kstat_t *ks) {
    partfs_t *p = (partfs_t *)m->priv;
    int r = r_stat(m, rel, ks);
    if (r == 0 && p->fat) {  /* FAT keeps no owners: everything is of who mounted it */
        ks->uid = p->owner;
        ks->gid = p->owner;
        ks->mode = ks->type == KT_DIR ? 0777 : 0666;
    } else if (r == 0 && strcmp(rel, "/") == 0) {
        uint32_t uid, gid, mode;
        char key[KPATH * 2];
        if (perm_get(pkey(m, rel, key), &uid, &gid, &mode) != 0) ks->mode = 0755;  /* new partition: root's, open to read */
    }
    return r;
}

static int p_unlink(mount_t *m, const char *rel) {
    uint64_t size = fsize(m, rel);
    int r = r_unlink(m, rel);
    if (r == 0) account((partfs_t *)m->priv, -(int64_t)size);
    return r;
}

static int p_rename(mount_t *m, const char *from, const char *to) {
    uint64_t gone = fsize(m, to);
    int r = r_rename(m, from, to);
    if (r == 0 && gone) account((partfs_t *)m->priv, -(int64_t)gone);
    return r;
}

static int p_truncate(mount_t *m, const char *rel, uint64_t len) {
    partfs_t *p = (partfs_t *)m->priv;
    uint64_t now = fsize(m, rel);
    int r;
    if (p->fat && len > FAT_MAX) return -EFBIG;
    if (len > now) {
        pthread_mutex_lock(&p->lock);
        if (p->used + (len - now) > p->quota) {
            pthread_mutex_unlock(&p->lock);
            return -ENOSPC;
        }
        p->used += len - now;
        pthread_mutex_unlock(&p->lock);
    }
    r = r_truncate(m, rel, len);
    if (r < 0 && len > now) account(p, -(int64_t)(len - now));
    else if (r == 0 && len < now) account(p, -(int64_t)(now - len));
    return r;
}

static int p_setattr(mount_t *m, const char *rel, int64_t uid, int64_t gid, int64_t mode) {
    if (((partfs_t *)m->priv)->fat) return 0;  /* ignored, as in Linux on FAT */
    return r_setattr(m, rel, uid, gid, mode);
}

static int p_usage(mount_t *m, uint64_t *total, uint64_t *used) {
    partfs_t *p = (partfs_t *)m->priv;
    pthread_mutex_lock(&p->lock);
    *total = p->quota;
    *used = p->used > p->quota ? p->quota : p->used;
    pthread_mutex_unlock(&p->lock);
    return 0;
}

static void p_unmount(mount_t *m) {
    partfs_t *p = (partfs_t *)m->priv;
    pthread_mutex_destroy(&p->lock);
    free(p);
    m->priv = NULL;
}

const fs_ops_t partfs_ops = {
    .open = p_open, .read = r_read, .write = p_write, .close = p_close, .lseek = r_lseek,
    .stat = p_stat, .readdir = r_readdir, .mkdir = r_mkdir, .unlink = p_unlink, .rmdir = r_rmdir,
    .rename = p_rename, .truncate = p_truncate, .setattr = p_setattr, .usage = p_usage, .unmount = p_unmount,
};

/* Erases the files of a partition that is not mounted (mkfs): the folder stays, empty, and its owners leave meta.db. */
int partfs_wipe(mount_t *root, const char *rel) {
    char hp[KPATH * 2], key[KPATH * 2];
    int r = host_path(root, rel, hp);
    if (r < 0) return r;
    r = wipe(hp, 0);
    snprintf(key, sizeof key, "%s/.part", rel);
    perm_drop(key);
    return r;
}
