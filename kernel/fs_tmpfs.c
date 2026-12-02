/*
 * Shield OS - tmpfs: sistema de arquivos em RAM (/tmp, /run, cofres abertos).
 * Nada vai para o disco e todo conteudo e zerado antes de liberar a memoria.
 */
#include "kinternal.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

typedef struct tnode {
    char name[256];
    int type;
    uint32_t mode, uid, gid;
    char *data;
    size_t size, cap;
    int64_t mtime;
    int open_refs;
    int detached;
    struct tnode *parent, *child, *next;
} tnode_t;

typedef struct {
    tnode_t *root;
    pthread_mutex_t lock;
    uint64_t used, limit;
    int dead;
} tmpfs_t;

static tnode_t *node_new(const char *name, int type, uint32_t mode, uint32_t uid, uint32_t gid) {
    tnode_t *n = (tnode_t *)calloc(1, sizeof *n);
    snprintf(n->name, sizeof n->name, "%s", name);
    n->type = type;
    n->mode = mode & 07777;
    n->uid = uid;
    n->gid = gid;
    n->mtime = (int64_t)time(NULL);
    return n;
}

static void node_free_data(tmpfs_t *t, tnode_t *n) {
    if (n->data) {
        secure_zero(n->data, n->cap);
        free(n->data);
    }
    if (t->used >= n->cap) t->used -= n->cap;
    else t->used = 0;
    n->data = NULL;
    n->size = n->cap = 0;
}

static void node_free_tree(tmpfs_t *t, tnode_t *n) {
    tnode_t *c = n->child, *nx;
    while (c) {
        nx = c->next;
        node_free_tree(t, c);
        c = nx;
    }
    node_free_data(t, n);
    free(n);
}

void *tmpfs_new(uint64_t limit, uint32_t uid, uint32_t gid, uint32_t mode) {
    tmpfs_t *t = (tmpfs_t *)calloc(1, sizeof *t);
    t->root = node_new("/", KT_DIR, mode, uid, gid);
    t->limit = limit;
    pthread_mutex_init(&t->lock, NULL);
    return t;
}

static tnode_t *child(tnode_t *dir, const char *name) {
    tnode_t *c;
    for (c = dir->child; c; c = c->next)
        if (strcmp(c->name, name) == 0) return c;
    return NULL;
}

static tnode_t *walk(tmpfs_t *t, const char *rel) {
    char tmp[KPATH], *save = NULL, *tok;
    tnode_t *n = t->root;
    snprintf(tmp, sizeof tmp, "%s", rel);
    for (tok = strtok_r(tmp, "/", &save); tok && n; tok = strtok_r(NULL, "/", &save)) {
        if (n->type != KT_DIR) return NULL;
        n = child(n, tok);
    }
    return n;
}

static tnode_t *walk_parent(tmpfs_t *t, const char *rel, char *name) {
    char tmp[KPATH], *slash;
    snprintf(tmp, sizeof tmp, "%s", rel);
    slash = strrchr(tmp, '/');
    if (!slash) return NULL;
    snprintf(name, 256, "%s", slash + 1);
    if (slash == tmp) return t->root;
    *slash = 0;
    return walk(t, tmp);
}

static void link_child(tnode_t *dir, tnode_t *n) {
    n->parent = dir;
    n->next = dir->child;
    dir->child = n;
}

static void unlink_child(tnode_t *n) {
    tnode_t **pp;
    if (!n->parent) return;
    for (pp = &n->parent->child; *pp; pp = &(*pp)->next) {
        if (*pp == n) {
            *pp = n->next;
            break;
        }
    }
    n->parent = NULL;
    n->next = NULL;
}

static int t_open(mount_t *m, const char *rel, int flags, uint32_t mode, kfile_t *f) {
    tmpfs_t *t = (tmpfs_t *)m->priv;
    tnode_t *n;
    pthread_mutex_lock(&t->lock);
    n = walk(t, rel);
    if (!n) {
        char name[256];
        tnode_t *dir;
        if (!(flags & K_O_CREAT)) { pthread_mutex_unlock(&t->lock); return -ENOENT; }
        dir = walk_parent(t, rel, name);
        if (!dir || dir->type != KT_DIR) { pthread_mutex_unlock(&t->lock); return -ENOENT; }
        n = node_new(name, KT_REG, mode, 0, 0);
        link_child(dir, n);
    } else if (n->type == KT_DIR) {
        pthread_mutex_unlock(&t->lock);
        return -EISDIR;
    }
    if (flags & K_O_TRUNC) node_free_data(t, n);
    n->open_refs++;
    f->priv = n;
    f->pos = 0;
    pthread_mutex_unlock(&t->lock);
    return 0;
}

static ssize_t t_read(kfile_t *f, void *buf, size_t len) {
    tmpfs_t *t = (tmpfs_t *)f->mnt->priv;
    tnode_t *n = (tnode_t *)f->priv;
    size_t avail;
    pthread_mutex_lock(&t->lock);
    if (t->dead) { pthread_mutex_unlock(&t->lock); return -EIO; }
    if (f->pos >= (int64_t)n->size) { pthread_mutex_unlock(&t->lock); return 0; }
    avail = n->size - (size_t)f->pos;
    if (len > avail) len = avail;
    memcpy(buf, n->data + f->pos, len);
    f->pos += (int64_t)len;
    pthread_mutex_unlock(&t->lock);
    return (ssize_t)len;
}

static int grow(tmpfs_t *t, tnode_t *n, size_t need) {
    size_t ncap;
    char *nd;
    if (need <= n->cap) return 0;
    ncap = n->cap ? n->cap : 256;
    while (ncap < need) ncap *= 2;
    if (t->limit && t->used - n->cap + ncap > t->limit) return -ENOSPC;
    nd = (char *)calloc(1, ncap);
    if (!nd) return -ENOMEM;
    if (n->data) {
        memcpy(nd, n->data, n->size);
        secure_zero(n->data, n->cap);
        free(n->data);
    }
    t->used = t->used - n->cap + ncap;
    n->data = nd;
    n->cap = ncap;
    return 0;
}

static ssize_t t_write(kfile_t *f, const void *buf, size_t len) {
    tmpfs_t *t = (tmpfs_t *)f->mnt->priv;
    tnode_t *n = (tnode_t *)f->priv;
    int r;
    pthread_mutex_lock(&t->lock);
    if (t->dead) { pthread_mutex_unlock(&t->lock); return -EIO; }
    if (f->flags & K_O_APPEND) f->pos = (int64_t)n->size;
    r = grow(t, n, (size_t)f->pos + len);
    if (r < 0) { pthread_mutex_unlock(&t->lock); return r; }
    if ((size_t)f->pos > n->size) memset(n->data + n->size, 0, (size_t)f->pos - n->size);
    memcpy(n->data + f->pos, buf, len);
    f->pos += (int64_t)len;
    if ((size_t)f->pos > n->size) n->size = (size_t)f->pos;
    n->mtime = (int64_t)time(NULL);
    pthread_mutex_unlock(&t->lock);
    return (ssize_t)len;
}

static int t_close(kfile_t *f) {
    tmpfs_t *t = (tmpfs_t *)f->mnt->priv;
    tnode_t *n = (tnode_t *)f->priv;
    if (!n) return 0;
    pthread_mutex_lock(&t->lock);
    if (t->dead) { pthread_mutex_unlock(&t->lock); f->priv = NULL; return 0; }
    n->open_refs--;
    if (n->detached && n->open_refs <= 0) node_free_tree(t, n);
    pthread_mutex_unlock(&t->lock);
    f->priv = NULL;
    return 0;
}

static int64_t t_lseek(kfile_t *f, int64_t off, int whence) {
    tmpfs_t *t = (tmpfs_t *)f->mnt->priv;
    tnode_t *n = (tnode_t *)f->priv;
    int64_t base = 0;
    pthread_mutex_lock(&t->lock);
    if (t->dead) { pthread_mutex_unlock(&t->lock); return -EIO; }
    if (whence == K_SEEK_CUR) base = f->pos;
    else if (whence == K_SEEK_END) base = (int64_t)n->size;
    pthread_mutex_unlock(&t->lock);
    if (base + off < 0) return -EINVAL;
    f->pos = base + off;
    return f->pos;
}

static int t_stat(mount_t *m, const char *rel, kstat_t *st) {
    tmpfs_t *t = (tmpfs_t *)m->priv;
    tnode_t *n;
    pthread_mutex_lock(&t->lock);
    n = walk(t, rel);
    if (!n) { pthread_mutex_unlock(&t->lock); return -ENOENT; }
    memset(st, 0, sizeof *st);
    st->type = n->type;
    st->mode = n->mode;
    st->uid = n->uid;
    st->gid = n->gid;
    st->size = n->type == KT_DIR ? 4096 : n->size;
    st->mtime = n->mtime;
    pthread_mutex_unlock(&t->lock);
    return 0;
}

static int t_readdir(mount_t *m, const char *rel, readdir_cb cb, void *ctx) {
    tmpfs_t *t = (tmpfs_t *)m->priv;
    tnode_t *n, *c;
    char (*names)[256] = NULL;
    int *types = NULL, cnt = 0, i;
    pthread_mutex_lock(&t->lock);
    n = walk(t, rel);
    if (!n) { pthread_mutex_unlock(&t->lock); return -ENOENT; }
    if (n->type != KT_DIR) { pthread_mutex_unlock(&t->lock); return -ENOTDIR; }
    for (c = n->child; c; c = c->next) cnt++;
    names = calloc((size_t)cnt + 1, 256);
    types = calloc((size_t)cnt + 1, sizeof(int));
    i = 0;
    for (c = n->child; c; c = c->next, i++) {
        snprintf(names[i], 256, "%s", c->name);
        types[i] = c->type;
    }
    pthread_mutex_unlock(&t->lock);
    for (i = 0; i < cnt; i++)
        if (cb(ctx, names[i], types[i])) break;
    free(names);
    free(types);
    return 0;
}

static int t_mkdir(mount_t *m, const char *rel, uint32_t mode, uint32_t uid, uint32_t gid) {
    tmpfs_t *t = (tmpfs_t *)m->priv;
    char name[256];
    tnode_t *dir;
    pthread_mutex_lock(&t->lock);
    if (walk(t, rel)) { pthread_mutex_unlock(&t->lock); return -EEXIST; }
    dir = walk_parent(t, rel, name);
    if (!dir || dir->type != KT_DIR) { pthread_mutex_unlock(&t->lock); return -ENOENT; }
    link_child(dir, node_new(name, KT_DIR, mode, uid, gid));
    pthread_mutex_unlock(&t->lock);
    return 0;
}

static int t_remove(mount_t *m, const char *rel, int want_dir) {
    tmpfs_t *t = (tmpfs_t *)m->priv;
    tnode_t *n;
    pthread_mutex_lock(&t->lock);
    n = walk(t, rel);
    if (!n || n == t->root) { pthread_mutex_unlock(&t->lock); return n ? -EBUSY : -ENOENT; }
    if (want_dir && n->type != KT_DIR) { pthread_mutex_unlock(&t->lock); return -ENOTDIR; }
    if (!want_dir && n->type == KT_DIR) { pthread_mutex_unlock(&t->lock); return -EISDIR; }
    if (want_dir && n->child) { pthread_mutex_unlock(&t->lock); return -ENOTEMPTY; }
    unlink_child(n);
    if (n->open_refs > 0) n->detached = 1;
    else node_free_tree(t, n);
    pthread_mutex_unlock(&t->lock);
    return 0;
}

static int t_unlink(mount_t *m, const char *rel) { return t_remove(m, rel, 0); }
static int t_rmdir(mount_t *m, const char *rel) { return t_remove(m, rel, 1); }

static int t_rename(mount_t *m, const char *from, const char *to) {
    tmpfs_t *t = (tmpfs_t *)m->priv;
    tnode_t *n, *dir, *old, *p;
    char name[256];
    pthread_mutex_lock(&t->lock);
    n = walk(t, from);
    dir = walk_parent(t, to, name);
    if (!n || !dir || dir->type != KT_DIR) { pthread_mutex_unlock(&t->lock); return -ENOENT; }
    for (p = dir; p; p = p->parent)
        if (p == n) { pthread_mutex_unlock(&t->lock); return -EINVAL; }
    old = child(dir, name);
    if (old && old != n) {
        if (old->type == KT_DIR && old->child) { pthread_mutex_unlock(&t->lock); return -ENOTEMPTY; }
        unlink_child(old);
        if (old->open_refs > 0) old->detached = 1;
        else node_free_tree(t, old);
    }
    unlink_child(n);
    snprintf(n->name, sizeof n->name, "%s", name);
    link_child(dir, n);
    pthread_mutex_unlock(&t->lock);
    return 0;
}

static int t_truncate(mount_t *m, const char *rel, uint64_t len) {
    tmpfs_t *t = (tmpfs_t *)m->priv;
    tnode_t *n;
    int r = 0;
    pthread_mutex_lock(&t->lock);
    n = walk(t, rel);
    if (!n) r = -ENOENT;
    else if (n->type == KT_DIR) r = -EISDIR;
    else if (len == 0) node_free_data(t, n);
    else if (len > n->size) {
        r = grow(t, n, (size_t)len);
        if (r == 0) {
            memset(n->data + n->size, 0, (size_t)len - n->size);
            n->size = (size_t)len;
        }
    } else {
        memset(n->data + len, 0, n->size - (size_t)len);
        n->size = (size_t)len;
    }
    pthread_mutex_unlock(&t->lock);
    return r;
}

static int t_setattr(mount_t *m, const char *rel, int64_t uid, int64_t gid, int64_t mode) {
    tmpfs_t *t = (tmpfs_t *)m->priv;
    tnode_t *n;
    pthread_mutex_lock(&t->lock);
    n = walk(t, rel);
    if (!n) { pthread_mutex_unlock(&t->lock); return -ENOENT; }
    if (uid >= 0) n->uid = (uint32_t)uid;
    if (gid >= 0) n->gid = (uint32_t)gid;
    if (mode >= 0) n->mode = (uint32_t)mode & 07777;
    pthread_mutex_unlock(&t->lock);
    return 0;
}

static int t_usage(mount_t *m, uint64_t *total, uint64_t *used) {
    tmpfs_t *t = (tmpfs_t *)m->priv;
    *total = t->limit;
    *used = t->used;
    return 0;
}

static void t_unmount(mount_t *m) {
    tmpfs_t *t = (tmpfs_t *)m->priv;
    pthread_mutex_lock(&t->lock);
    node_free_tree(t, t->root);
    t->root = NULL;
    t->dead = 1;
    pthread_mutex_unlock(&t->lock);
    /* o struct tmpfs_t fica alocado: arquivos ainda abertos podem referencia-lo */
}

const fs_ops_t tmpfs_ops = {
    .open = t_open, .read = t_read, .write = t_write, .close = t_close, .lseek = t_lseek,
    .stat = t_stat, .readdir = t_readdir, .mkdir = t_mkdir, .unlink = t_unlink, .rmdir = t_rmdir,
    .rename = t_rename, .truncate = t_truncate, .setattr = t_setattr, .usage = t_usage,
    .unmount = t_unmount,
};
