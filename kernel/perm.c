/*
 * Shield OS - permission metadata database (owner, group, mode) of the rootfs.
 * Android does not allow a real chown inside the app, so the kernel keeps
 * uid/gid/mode in /var/lib/meta.db. Lines: "<octal mode> <uid> <gid> <path>".
 */
#include "kinternal.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define PBUCKETS 4096

typedef struct pent {
    char *path;
    uint32_t uid, gid, mode;
    struct pent *next;
} pent_t;

static pent_t *tab[PBUCKETS];
static pthread_mutex_t plock = PTHREAD_MUTEX_INITIALIZER;
static int dirty = 0;
static char dbpath[KPATH];

static unsigned hash(const char *s) {
    unsigned h = 2166136261u;
    while (*s) { h ^= (unsigned char)*s++; h *= 16777619u; }
    return h % PBUCKETS;
}

static pent_t *find(const char *path) {
    pent_t *e;
    for (e = tab[hash(path)]; e; e = e->next)
        if (strcmp(e->path, path) == 0) return e;
    return NULL;
}

static void put(const char *path, uint32_t uid, uint32_t gid, uint32_t mode) {
    pent_t *e = find(path);
    if (!e) {
        unsigned h = hash(path);
        e = (pent_t *)calloc(1, sizeof *e);
        e->path = strdup(path);
        e->next = tab[h];
        tab[h] = e;
    }
    e->uid = uid;
    e->gid = gid;
    e->mode = mode & 07777;
}

static void del(const char *path) {
    unsigned h = hash(path);
    pent_t **pp = &tab[h], *e;
    while ((e = *pp)) {
        if (strcmp(e->path, path) == 0) {
            *pp = e->next;
            free(e->path);
            free(e);
            return;
        }
        pp = &e->next;
    }
}

int perm_init(const char *root) {
    FILE *f;
    char line[KPATH + 64];
    snprintf(dbpath, sizeof dbpath, "%s/var/lib/meta.db", root);
    f = fopen(dbpath, "r");
    if (!f) return -ENOENT;
    pthread_mutex_lock(&plock);
    while (fgets(line, sizeof line, f)) {
        unsigned mode, uid, gid;
        int off = 0;
        char *nl = strchr(line, '\n');
        if (nl) *nl = 0;
        if (line[0] == '#' || !line[0]) continue;
        if (sscanf(line, "%o %u %u %n", &mode, &uid, &gid, &off) >= 3 && off > 0 && line[off] == '/')
            put(line + off, uid, gid, mode);
    }
    pthread_mutex_unlock(&plock);
    fclose(f);
    return 0;
}

int perm_get(const char *path, uint32_t *uid, uint32_t *gid, uint32_t *mode) {
    pent_t *e;
    int r = -1;
    pthread_mutex_lock(&plock);
    e = find(path);
    if (e) {
        *uid = e->uid;
        *gid = e->gid;
        *mode = e->mode;
        r = 0;
    }
    pthread_mutex_unlock(&plock);
    return r;
}

void perm_set(const char *path, uint32_t uid, uint32_t gid, uint32_t mode) {
    pthread_mutex_lock(&plock);
    put(path, uid, gid, mode);
    dirty = 1;
    pthread_mutex_unlock(&plock);
}

void perm_remove(const char *path) {
    pthread_mutex_lock(&plock);
    del(path);
    dirty = 1;
    pthread_mutex_unlock(&plock);
}

/* removes an entry and everything under it */
void perm_drop(const char *prefix) {
    size_t fl = strlen(prefix);
    int i;
    pent_t *e;
    pthread_mutex_lock(&plock);
    for (i = 0; i < PBUCKETS; i++) {
        pent_t **pp = &tab[i];
        while ((e = *pp)) {
            if (strcmp(e->path, prefix) == 0 || (strncmp(e->path, prefix, fl) == 0 && e->path[fl] == '/')) {
                *pp = e->next;
                free(e->path);
                free(e);
            } else {
                pp = &e->next;
            }
        }
    }
    dirty = 1;
    pthread_mutex_unlock(&plock);
}

void perm_rename(const char *from, const char *to) {
    size_t fl = strlen(from);
    int i;
    pent_t *moved = NULL, *e, *next;
    pthread_mutex_lock(&plock);
    /* collects the entry and all its children */
    for (i = 0; i < PBUCKETS; i++) {
        pent_t **pp = &tab[i];
        while ((e = *pp)) {
            if (strcmp(e->path, from) == 0 || (strncmp(e->path, from, fl) == 0 && e->path[fl] == '/')) {
                *pp = e->next;
                e->next = moved;
                moved = e;
            } else {
                pp = &e->next;
            }
        }
    }
    for (e = moved; e; e = next) {
        char np[KPATH];
        next = e->next;
        snprintf(np, sizeof np, "%s%s", to, e->path + fl);
        put(np, e->uid, e->gid, e->mode);
        free(e->path);
        free(e);
    }
    dirty = 1;
    pthread_mutex_unlock(&plock);
}

void perm_flush(void) {
    char tmp[KPATH + 8];
    FILE *f;
    int i;
    pthread_mutex_lock(&plock);
    if (!dirty || !dbpath[0]) {
        pthread_mutex_unlock(&plock);
        return;
    }
    snprintf(tmp, sizeof tmp, "%s.new", dbpath);
    f = fopen(tmp, "w");
    if (f) {
        fprintf(f, "# Shield OS - metadados de permissao (gerado pelo nucleo, nao editar)\n");
        for (i = 0; i < PBUCKETS; i++) {
            pent_t *e;
            for (e = tab[i]; e; e = e->next)
                fprintf(f, "%04o %u %u %s\n", e->mode, e->uid, e->gid, e->path);
        }
        fflush(f);
        fsync(fileno(f));
        fclose(f);
        rename(tmp, dbpath);
        dirty = 0;
    }
    pthread_mutex_unlock(&plock);
}
