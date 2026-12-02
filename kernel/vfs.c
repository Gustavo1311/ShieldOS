/*
 * Shield OS - sistema de arquivos virtual (VFS).
 * Normaliza caminhos (impossivel sair da raiz com ".."), mantem a tabela de
 * montagem e despacha operacoes para o backend certo.
 */
#include "kinternal.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

static mount_t mounts[MAX_MOUNTS];
static pthread_mutex_t mlock = PTHREAD_MUTEX_INITIALIZER;

void vfs_init(void) {
    memset(mounts, 0, sizeof mounts);
}

/* junta cwd + path e resolve ".", ".." e barras repetidas. Resultado sempre absoluto. */
int vfs_normalize(const char *cwd, const char *path, char *out) {
    char tmp[KPATH * 2];
    char *parts[256];
    int np = 0, i;
    char *save = NULL, *tok;
    size_t len;

    if (!path || !*path) return -ENOENT;
    if (path[0] == '/') snprintf(tmp, sizeof tmp, "%s", path);
    else snprintf(tmp, sizeof tmp, "%s/%s", cwd && *cwd ? cwd : "/", path);
    if (strlen(tmp) >= KPATH) return -ENAMETOOLONG;

    for (tok = strtok_r(tmp, "/", &save); tok; tok = strtok_r(NULL, "/", &save)) {
        if (strcmp(tok, ".") == 0 || !*tok) continue;
        if (strcmp(tok, "..") == 0) {
            if (np > 0) np--;
            continue;
        }
        if (strlen(tok) > 255) return -ENAMETOOLONG;
        if (np >= 256) return -ENAMETOOLONG;
        parts[np++] = tok;
    }
    out[0] = 0;
    len = 0;
    if (np == 0) {
        strcpy(out, "/");
        return 0;
    }
    for (i = 0; i < np; i++) {
        size_t pl = strlen(parts[i]);
        if (len + pl + 2 >= KPATH) return -ENAMETOOLONG;
        out[len++] = '/';
        memcpy(out + len, parts[i], pl);
        len += pl;
    }
    out[len] = 0;
    return 0;
}

mount_t *vfs_mount(const char *path, const char *fstype, const char *source, const fs_ops_t *ops,
                   void *priv, int flags, uint32_t owner) {
    int i;
    mount_t *m = NULL;
    pthread_mutex_lock(&mlock);
    for (i = 0; i < MAX_MOUNTS; i++) {
        if (mounts[i].used && strcmp(mounts[i].path, path) == 0) {
            pthread_mutex_unlock(&mlock);
            return NULL;
        }
    }
    for (i = 0; i < MAX_MOUNTS; i++) {
        if (!mounts[i].used) {
            m = &mounts[i];
            break;
        }
    }
    if (m) {
        memset(m, 0, sizeof *m);
        m->used = 1;
        snprintf(m->path, sizeof m->path, "%s", path);
        snprintf(m->fstype, sizeof m->fstype, "%s", fstype);
        snprintf(m->source, sizeof m->source, "%s", source ? source : fstype);
        m->ops = ops;
        m->priv = priv;
        m->flags = flags;
        m->owner_uid = owner;
    }
    pthread_mutex_unlock(&mlock);
    if (m) klog("vfs: montado %s em %s", fstype, path);
    return m;
}

int vfs_umount(const char *path, int force) {
    int i;
    (void)force;
    pthread_mutex_lock(&mlock);
    for (i = 0; i < MAX_MOUNTS; i++) {
        if (mounts[i].used && strcmp(mounts[i].path, path) == 0) {
            if (strcmp(path, "/") == 0) {
                pthread_mutex_unlock(&mlock);
                return -EBUSY;
            }
            if (mounts[i].ops->unmount) mounts[i].ops->unmount(&mounts[i]);
            mounts[i].used = 0;
            pthread_mutex_unlock(&mlock);
            klog("vfs: desmontado %s", path);
            return 0;
        }
    }
    pthread_mutex_unlock(&mlock);
    return -EINVAL;
}

void vfs_unmount_all(void) {
    int i;
    pthread_mutex_lock(&mlock);
    for (i = 0; i < MAX_MOUNTS; i++) {
        if (mounts[i].used && strcmp(mounts[i].path, "/") != 0) {
            if (mounts[i].ops->unmount) mounts[i].ops->unmount(&mounts[i]);
            mounts[i].used = 0;
        }
    }
    pthread_mutex_unlock(&mlock);
}

/* encontra a montagem de maior prefixo; rel recebe o resto do caminho ("/" no minimo) */
mount_t *vfs_lookup(const char *abs, const char **rel) {
    int i;
    size_t best = 0;
    mount_t *m = NULL;
    pthread_mutex_lock(&mlock);
    for (i = 0; i < MAX_MOUNTS; i++) {
        size_t l;
        if (!mounts[i].used) continue;
        l = strlen(mounts[i].path);
        if (strcmp(mounts[i].path, "/") == 0) {
            if (!m) { m = &mounts[i]; best = 1; }
            continue;
        }
        if (strncmp(abs, mounts[i].path, l) == 0 && (abs[l] == 0 || abs[l] == '/') && l > best) {
            best = l;
            m = &mounts[i];
        }
    }
    pthread_mutex_unlock(&mlock);
    if (m && rel) {
        if (strcmp(m->path, "/") == 0) *rel = abs;
        else *rel = abs[best] ? abs + best : "/";
    }
    return m;
}

int vfs_stat(const char *abs, kstat_t *st) {
    const char *rel;
    mount_t *m = vfs_lookup(abs, &rel);
    if (!m) return -ENOENT;
    return m->ops->stat(m, rel, st);
}

int vfs_mounts(mount_info_t *out, int max) {
    int i, n = 0;
    pthread_mutex_lock(&mlock);
    for (i = 0; i < MAX_MOUNTS && n < max; i++) {
        if (!mounts[i].used) continue;
        memset(&out[n], 0, sizeof out[n]);
        snprintf(out[n].path, sizeof out[n].path, "%s", mounts[i].path);
        snprintf(out[n].fstype, sizeof out[n].fstype, "%s", mounts[i].fstype);
        snprintf(out[n].source, sizeof out[n].source, "%s", mounts[i].source);
        out[n].flags = mounts[i].flags;
        if (mounts[i].ops->usage) mounts[i].ops->usage(&mounts[i], &out[n].total, &out[n].used);
        n++;
    }
    pthread_mutex_unlock(&mlock);
    return n;
}

kfile_t *kfile_new(int kind) {
    kfile_t *f = (kfile_t *)calloc(1, sizeof *f);
    if (!f) return NULL;
    f->kind = kind;
    f->refs = 1;
    f->hfd = -1;
    pthread_mutex_init(&f->lock, NULL);
    return f;
}

void kfile_ref(kfile_t *f) {
    pthread_mutex_lock(&f->lock);
    f->refs++;
    pthread_mutex_unlock(&f->lock);
}

void kfile_unref(kfile_t *f) {
    int r;
    if (!f) return;
    pthread_mutex_lock(&f->lock);
    r = --f->refs;
    pthread_mutex_unlock(&f->lock);
    if (r > 0) return;
    if (f->kind == KF_FILE && f->mnt && f->mnt->ops->close) f->mnt->ops->close(f);
    if (f->kind == KF_PIPE) pipe_close(f);
    if (f->buf) {
        secure_zero(f->buf, f->buflen);
        free(f->buf);
    }
    pthread_mutex_destroy(&f->lock);
    free(f);
}

/* leitura completa de um arquivo pelo nucleo, sem checagem de permissao */
int vfs_read_all(const char *abs, char **out, size_t *len) {
    const char *rel;
    mount_t *m = vfs_lookup(abs, &rel);
    kfile_t *f;
    size_t cap = 4096, n = 0;
    char *buf;
    int r;
    if (!m) return -ENOENT;
    f = kfile_new(KF_FILE);
    f->mnt = m;
    snprintf(f->path, sizeof f->path, "%s", abs);
    f->flags = K_O_RDONLY;
    r = m->ops->open(m, rel, K_O_RDONLY, 0, f);
    if (r < 0) {
        f->mnt = NULL;
        kfile_unref(f);
        return r;
    }
    buf = (char *)malloc(cap + 1);
    for (;;) {
        ssize_t got;
        if (n == cap) {
            cap *= 2;
            if (cap > 16 * 1024 * 1024) break;
            buf = (char *)realloc(buf, cap + 1);
        }
        got = m->ops->read(f, buf + n, cap - n);
        if (got <= 0) break;
        n += (size_t)got;
    }
    buf[n] = 0;
    kfile_unref(f);
    *out = buf;
    *len = n;
    return 0;
}

/* helpers para arquivos virtuais (conteudo gerado na abertura) */
int vbuf_set(kfile_t *f, const char *data, size_t len) {
    f->buf = (char *)malloc(len + 1);
    if (!f->buf) return -ENOMEM;
    memcpy(f->buf, data, len);
    f->buf[len] = 0;
    f->buflen = len;
    f->pos = 0;
    return 0;
}

ssize_t vbuf_read(kfile_t *f, void *buf, size_t n) {
    size_t avail;
    if (!f->buf || f->pos >= (int64_t)f->buflen) return 0;
    avail = f->buflen - (size_t)f->pos;
    if (n > avail) n = avail;
    memcpy(buf, f->buf + f->pos, n);
    f->pos += (int64_t)n;
    return (ssize_t)n;
}
