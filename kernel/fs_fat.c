/*
 * Shield OS - FAT32 and FAT16 of the real drives (pen drives, HDs), read and written by Shield OS itself.
 *
 * The sectors come from the USB driver of the HAL (hal_raw_io); Android's storage is not used. Long names
 * (VFAT) are read and written, the two copies of the FAT are kept equal, and a write-back cache of sectors
 * is written to the drive when a file is closed and when the partition is unmounted.
 * FAT has no owner or permissions: everything belongs to the account given at mount time.
 */
#include "kinternal.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define SEC 512
#define NCACHE 256
#define RUN_MAX 256          /* sectors per direct transfer (128 KiB) */
#define FAT_EOC32 0x0FFFFFF8u
#define FAT_EOC16 0xFFF8u

typedef struct {
    uint64_t lba;
    int valid, dirty;
    uint32_t age;
    uint8_t data[SEC];
} csec_t;

/* a file open: shared by all its handles */
typedef struct ofile {
    uint64_t ent_lba;        /* where its short entry is */
    uint32_t ent_off;
    uint32_t clus, size;
    uint32_t last_idx, last_clus;  /* last cluster looked up in the chain */
    int refs, dirty;
    struct ofile *next;
} ofile_t;

typedef struct {
    char dev[8];
    uint64_t base, sectors;
    int fat32;
    uint32_t spc, rsvd, nfats, fatsz, root_ent, root_lba, data_lba, clusters, root_clus, fsinfo;
    uint32_t free_count, next_free;   /* free_count 0xFFFFFFFF: unknown */
    uint32_t uid, gid;
    int dead, err;
    uint32_t tick;
    ofile_t *files;
    csec_t *cache;
    pthread_mutex_t lock;
} fat_t;

/* an entry found in a folder */
typedef struct {
    int dir, root;
    uint32_t clus, size;
    uint16_t wtime, wdate;
    uint8_t attr;
    uint32_t parent;          /* first cluster of the folder that has it (0: FAT16 root) */
    uint32_t first, last;     /* indexes of its entries (long name ... short) in that folder */
    uint64_t ent_lba;
    uint32_t ent_off;
    char name[256];
} fnode_t;

/* ---------- sectors ---------- */

static int dev_rw(fat_t *t, int w, uint64_t lba, uint32_t n, void *buf) {
    int r;
    if (t->err) return -EIO;
    if (lba + n > t->sectors) return -EIO;
    r = hal_raw_io(t->dev, w, t->base + lba, n, buf);
    if (r < 0) {
        t->err = 1;  /* the drive left or broke: everything else fails, nothing is half written on purpose */
        return -EIO;
    }
    return 0;
}

static int flush_one(fat_t *t, csec_t *c) {
    if (!c->valid || !c->dirty) return 0;
    if (dev_rw(t, 1, c->lba, 1, c->data) < 0) return -EIO;
    c->dirty = 0;
    return 0;
}

static int flush_all(fat_t *t) {
    int i, r = 0;
    for (i = 0; i < NCACHE; i++)
        if (flush_one(t, &t->cache[i]) < 0) r = -EIO;
    return r;
}

/* a sector through the cache, or NULL */
static uint8_t *sec_get(fat_t *t, uint64_t lba, int fill) {
    int i, pick = 0;
    csec_t *c;
    for (i = 0; i < NCACHE; i++) {
        c = &t->cache[i];
        if (c->valid && c->lba == lba) {
            c->age = ++t->tick;
            return c->data;
        }
        if (!c->valid) pick = i;
        else if (t->cache[pick].valid && c->age < t->cache[pick].age) pick = i;
    }
    c = &t->cache[pick];
    if (flush_one(t, c) < 0) return NULL;
    c->valid = 0;
    if (fill) {
        if (dev_rw(t, 0, lba, 1, c->data) < 0) return NULL;
    } else memset(c->data, 0, SEC);
    c->lba = lba;
    c->valid = 1;
    c->dirty = 0;
    c->age = ++t->tick;
    return c->data;
}

/* marks the cached sector that holds "p" (anywhere inside it) as changed */
static void sec_dirty(fat_t *t, const uint8_t *p) {
    int i;
    for (i = 0; i < NCACHE; i++) {
        csec_t *c = &t->cache[i];
        if (p >= c->data && p < c->data + SEC) {
            c->dirty = 1;
            return;
        }
    }
}

/* many sectors at once, bypassing the cache but seeing what it holds */
static int data_read(fat_t *t, uint64_t lba, uint32_t n, uint8_t *buf) {
    int i;
    if (dev_rw(t, 0, lba, n, buf) < 0) return -EIO;
    for (i = 0; i < NCACHE; i++) {
        csec_t *c = &t->cache[i];
        if (c->valid && c->dirty && c->lba >= lba && c->lba < lba + n) memcpy(buf + (c->lba - lba) * SEC, c->data, SEC);
    }
    return 0;
}

static int data_write(fat_t *t, uint64_t lba, uint32_t n, const uint8_t *buf) {
    int i;
    if (dev_rw(t, 1, lba, n, (void *)buf) < 0) return -EIO;
    for (i = 0; i < NCACHE; i++) {
        csec_t *c = &t->cache[i];
        if (c->valid && c->lba >= lba && c->lba < lba + n) {
            memcpy(c->data, buf + (c->lba - lba) * SEC, SEC);
            c->dirty = 0;
        }
    }
    return 0;
}

static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static void wr16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v, p[1] = (uint8_t)(v >> 8); }
static void wr32(uint8_t *p, uint32_t v) { wr16(p, v), wr16(p + 2, v >> 16); }

/* ---------- the FAT ---------- */

static uint64_t clus_lba(fat_t *t, uint32_t c) { return t->data_lba + (uint64_t)(c - 2) * t->spc; }
static uint32_t clus_bytes(fat_t *t) { return t->spc * SEC; }
static int is_eoc(fat_t *t, uint32_t v) { return t->fat32 ? v >= FAT_EOC32 : v >= FAT_EOC16; }
static uint32_t eoc(fat_t *t) { return t->fat32 ? 0x0FFFFFFFu : 0xFFFFu; }

static int fat_get(fat_t *t, uint32_t c, uint32_t *v) {
    uint32_t off = c * (t->fat32 ? 4 : 2);
    uint8_t *s = sec_get(t, t->rsvd + off / SEC, 1);
    if (!s) return -EIO;
    *v = t->fat32 ? rd32(s + off % SEC) & 0x0FFFFFFFu : rd16(s + off % SEC);
    return 0;
}

static int fat_set(fat_t *t, uint32_t c, uint32_t v) {
    uint32_t off = c * (t->fat32 ? 4 : 2), i;
    for (i = 0; i < t->nfats; i++) {  /* every copy */
        uint8_t *s = sec_get(t, t->rsvd + i * t->fatsz + off / SEC, 1);
        if (!s) return -EIO;
        if (t->fat32) wr32(s + off % SEC, (rd32(s + off % SEC) & 0xF0000000u) | (v & 0x0FFFFFFFu));
        else wr16(s + off % SEC, v);
        sec_dirty(t, s);
    }
    return 0;
}

/* a free cluster, marked as the end of a chain (and linked after "prev" when it is not 0) */
static int clus_alloc(fat_t *t, uint32_t prev, uint32_t *out) {
    uint32_t n = t->clusters, i, c = t->next_free, v;
    if (t->free_count == 0) return -ENOSPC;
    if (prev >= 2 && prev + 1 < n + 2) c = prev + 1;  /* right after the previous one: files stay in one piece */
    for (i = 0; i < n; i++, c++) {
        if (c < 2 || c >= n + 2) c = 2;
        if (fat_get(t, c, &v) < 0) return -EIO;
        if (v == 0) {
            if (fat_set(t, c, eoc(t)) < 0) return -EIO;
            if (prev >= 2 && fat_set(t, prev, c) < 0) return -EIO;
            if (t->free_count != 0xFFFFFFFFu) t->free_count--;
            t->next_free = c + 1;
            *out = c;
            return 0;
        }
    }
    t->free_count = 0;
    return -ENOSPC;
}

static int chain_free(fat_t *t, uint32_t c) {
    uint32_t v, guard = 0;
    while (c >= 2 && c < t->clusters + 2 && guard++ <= t->clusters) {
        if (fat_get(t, c, &v) < 0) return -EIO;
        if (fat_set(t, c, 0) < 0) return -EIO;
        if (t->free_count != 0xFFFFFFFFu) t->free_count++;
        if (is_eoc(t, v) || v < 2) break;
        c = v;
    }
    return 0;
}

static int clus_zero(fat_t *t, uint32_t c) {
    uint8_t *z = calloc(t->spc, SEC);
    int r;
    if (!z) return -ENOMEM;
    r = data_write(t, clus_lba(t, c), t->spc, z);
    free(z);
    return r;
}

/* ---------- folders ---------- */

/* position of entry "i" of a folder; extend: grows the folder with a new cluster when it ends */
static int ent_loc(fat_t *t, uint32_t dir, uint32_t i, int extend, uint64_t *lba, uint32_t *off) {
    uint32_t per = clus_bytes(t) / 32, k, c = dir, v;
    if (dir == 0 && !t->fat32) {  /* FAT16 root: fixed size */
        if (i >= t->root_ent) return -ENOSPC;
        *lba = t->root_lba + i * 32 / SEC;
        *off = i * 32 % SEC;
        return 0;
    }
    if (dir == 0) c = t->root_clus;
    for (k = 0; k < i / per; k++) {
        if (fat_get(t, c, &v) < 0) return -EIO;
        if (is_eoc(t, v) || v < 2) {
            if (!extend) return -ENOENT;
            if (clus_alloc(t, c, &v) < 0) return -ENOSPC;
            if (clus_zero(t, v) < 0) return -EIO;
        }
        c = v;
    }
    *lba = clus_lba(t, c) + (i % per) * 32 / SEC;
    *off = (i % per) * 32 % SEC;
    return 0;
}

static uint8_t *ent_get(fat_t *t, uint32_t dir, uint32_t i, int extend, uint64_t *lba, uint32_t *off) {
    uint64_t l;
    uint32_t o;
    uint8_t *s;
    if (ent_loc(t, dir, i, extend, &l, &o) < 0) return NULL;
    s = sec_get(t, l, 1);
    if (!s) return NULL;
    if (lba) *lba = l, *off = o;
    return s + o;
}

static uint8_t lfn_sum(const uint8_t *n) {
    uint8_t s = 0;
    int i;
    for (i = 0; i < 11; i++) s = (uint8_t)(((s & 1) << 7) + (s >> 1) + n[i]);
    return s;
}

static void utf8_put(char *out, size_t *k, size_t cap, uint32_t c) {
    if (c < 0x80) {
        if (*k + 1 < cap) out[(*k)++] = (char)c;
    } else if (c < 0x800) {
        if (*k + 2 < cap) out[(*k)++] = (char)(0xC0 | c >> 6), out[(*k)++] = (char)(0x80 | (c & 0x3F));
    } else if (*k + 3 < cap) {
        out[(*k)++] = (char)(0xE0 | c >> 12), out[(*k)++] = (char)(0x80 | ((c >> 6) & 0x3F)), out[(*k)++] = (char)(0x80 | (c & 0x3F));
    }
    out[*k] = 0;
}

/* UTF-8 to UTF-16 (BMP); -1 if invalid */
static int to_utf16(const char *s, uint16_t *out, int cap) {
    int n = 0;
    const unsigned char *p = (const unsigned char *)s;
    while (*p) {
        uint32_t c;
        if (*p < 0x80) c = *p++;
        else if ((*p & 0xE0) == 0xC0 && (p[1] & 0xC0) == 0x80) c = (uint32_t)(*p & 0x1F) << 6 | (p[1] & 0x3F), p += 2;
        else if ((*p & 0xF0) == 0xE0 && (p[1] & 0xC0) == 0x80 && (p[2] & 0xC0) == 0x80)
            c = (uint32_t)(*p & 0x0F) << 12 | (uint32_t)(p[1] & 0x3F) << 6 | (p[2] & 0x3F), p += 3;
        else return -1;
        if (n >= cap) return -1;
        out[n++] = (uint16_t)c;
    }
    return n;
}

static void short_name(const uint8_t *e, char *out) {
    int i, k = 0;
    int lbase = e[12] & 0x08, lext = e[12] & 0x10;
    for (i = 0; i < 8 && e[i] != ' '; i++) out[k++] = (char)(lbase && e[i] >= 'A' && e[i] <= 'Z' ? e[i] + 32 : e[i]);
    if (k && out[0] == 0x05) out[0] = (char)0xE5;
    if (e[8] != ' ') {
        out[k++] = '.';
        for (i = 8; i < 11 && e[i] != ' '; i++) out[k++] = (char)(lext && e[i] >= 'A' && e[i] <= 'Z' ? e[i] + 32 : e[i]);
    }
    out[k] = 0;
}

static int same_name(const char *a, const char *b) {
    for (; *a && *b; a++, b++) {
        unsigned char x = (unsigned char)*a, y = (unsigned char)*b;
        if (x >= 'A' && x <= 'Z') x += 32;
        if (y >= 'A' && y <= 'Z') y += 32;
        if (x != y) return 0;
    }
    return *a == *b;
}

/* visits each entry of a folder: cb returns 1 to stop. Entries come with their long name. */
typedef int (*visit_cb)(fat_t *t, fnode_t *n, void *ctx);

static int dir_visit(fat_t *t, uint32_t dir, visit_cb cb, void *ctx) {
    uint16_t lfn[260];
    int have = 0, expect = 0;
    uint8_t sum = 0;
    uint32_t i, first = 0;
    for (i = 0;; i++) {
        uint64_t lba;
        uint32_t off;
        uint8_t *e = ent_get(t, dir, i, 0, &lba, &off);
        if (!e) return t->err ? -EIO : 0;  /* end of the chain (or of the FAT16 root) */
        if (e[0] == 0) return 0;
        if (e[0] == 0xE5) {
            have = 0;
            continue;
        }
        if (e[11] == 0x0F) {  /* a piece of a long name */
            int seq = e[0] & 0x1F, k;
            static const int pos[13] = {1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30};
            if (e[0] & 0x40) {
                memset(lfn, 0, sizeof lfn);
                expect = seq;
                sum = e[13];
                have = 1;
                first = i;
            } else if (!have || seq != expect - 1 || e[13] != sum) {
                have = 0;
                continue;
            } else expect = seq;
            if (seq < 1 || seq > 20) {
                have = 0;
                continue;
            }
            for (k = 0; k < 13; k++) lfn[(seq - 1) * 13 + k] = rd16(e + pos[k]);
            continue;
        }
        if (e[11] & 0x08) {  /* volume label */
            have = 0;
            continue;
        }
        {
            fnode_t n;
            memset(&n, 0, sizeof n);
            if (have && expect == 1 && lfn_sum(e) == sum) {
                size_t k = 0;
                int j;
                for (j = 0; j < 255 && lfn[j] && lfn[j] != 0xFFFF; j++) utf8_put(n.name, &k, sizeof n.name, lfn[j]);
                n.first = first;
            } else {
                short_name(e, n.name);
                n.first = i;
            }
            have = 0;
            if (!strcmp(n.name, ".") || !strcmp(n.name, "..")) continue;
            n.last = i;
            n.parent = dir;
            n.attr = e[11];
            n.dir = (e[11] & 0x10) != 0;
            n.clus = (t->fat32 ? (uint32_t)rd16(e + 20) << 16 : 0) | rd16(e + 26);
            n.size = rd32(e + 28);
            n.wtime = rd16(e + 22);
            n.wdate = rd16(e + 24);
            n.ent_lba = lba;
            n.ent_off = off;
            if (cb(t, &n, ctx)) return 1;
        }
    }
}

typedef struct {
    const char *want;
    fnode_t *out;
} find_ctx;

static int find_cb(fat_t *t, fnode_t *n, void *ctx) {
    find_ctx *f = (find_ctx *)ctx;
    (void)t;
    if (!same_name(n->name, f->want)) return 0;
    *f->out = *n;
    return 1;
}

static void root_node(fat_t *t, fnode_t *n) {
    memset(n, 0, sizeof *n);
    n->dir = n->root = 1;
    n->clus = 0;  /* folders refer to the root as 0, also in FAT32 */
    (void)t;
}

/* the entry of a path ("/a/b") */
static int lookup(fat_t *t, const char *rel, fnode_t *out) {
    char tmp[KPATH], *save = NULL, *tok;
    fnode_t cur;
    root_node(t, &cur);
    snprintf(tmp, sizeof tmp, "%s", rel);
    for (tok = strtok_r(tmp, "/", &save); tok; tok = strtok_r(NULL, "/", &save)) {
        find_ctx f = {tok, out};
        int r;
        if (!cur.dir) return -ENOTDIR;
        r = dir_visit(t, cur.clus, find_cb, &f);
        if (r < 0) return r;
        if (r == 0) return -ENOENT;
        cur = *out;
    }
    *out = cur;
    return 0;
}

/* the folder of a path and the last name */
static int lookup_parent(fat_t *t, const char *rel, fnode_t *dir, char *name) {
    char tmp[KPATH], *slash;
    int r;
    snprintf(tmp, sizeof tmp, "%s", rel);
    while (strlen(tmp) > 1 && tmp[strlen(tmp) - 1] == '/') tmp[strlen(tmp) - 1] = 0;
    slash = strrchr(tmp, '/');
    if (!slash || !slash[1]) return -EINVAL;
    snprintf(name, 256, "%s", slash + 1);
    *slash = 0;
    r = lookup(t, tmp[0] ? tmp : "/", dir);
    if (r < 0) return r;
    return dir->dir ? 0 : -ENOTDIR;
}

static void now_fat(uint16_t *tm, uint16_t *dt) {
    time_t s = time(NULL);
    struct tm l;
    localtime_r(&s, &l);
    if (l.tm_year < 80) l.tm_year = 80;
    *tm = (uint16_t)(l.tm_hour << 11 | l.tm_min << 5 | l.tm_sec / 2);
    *dt = (uint16_t)((l.tm_year - 80) << 9 | (l.tm_mon + 1) << 5 | l.tm_mday);
}

static int64_t fat_time(uint16_t tm, uint16_t dt) {
    struct tm l;
    if (dt == 0) return 0;
    memset(&l, 0, sizeof l);
    l.tm_year = (dt >> 9) + 80;
    l.tm_mon = ((dt >> 5) & 15) - 1;
    l.tm_mday = dt & 31;
    l.tm_hour = tm >> 11;
    l.tm_min = (tm >> 5) & 63;
    l.tm_sec = (tm & 31) * 2;
    l.tm_isdst = -1;
    return (int64_t)mktime(&l);
}

static int valid_name(const char *n) {
    const unsigned char *p;
    if (!*n || !strcmp(n, ".") || !strcmp(n, "..") || strlen(n) > 255) return 0;
    for (p = (const unsigned char *)n; *p; p++)
        if (*p < 0x20 || strchr("\\/:*?\"<>|", *p)) return 0;
    return 1;
}

typedef struct {
    const uint8_t *name;
    int found;
} short_ctx;

/* compares the 11 bytes of the short entry that the visit just passed */
static int short_cb(fat_t *t, fnode_t *n, void *ctx) {
    short_ctx *s = (short_ctx *)ctx;
    uint8_t *e = ent_get(t, n->parent, n->last, 0, NULL, NULL);
    if (e && !memcmp(e, s->name, 11)) {
        s->found = 1;
        return 1;
    }
    return 0;
}

/* the 8.3 name: the name itself when it already is one (in capitals), else BASE~N.EXT */
/* *nt: the case flags of byte 12 for names like "foto.jpg" (all small letters), which need no long name */
static int make_short(fat_t *t, uint32_t dir, const char *name, uint8_t out[11], int *needs_lfn, uint8_t *nt) {
    const char *dot = strrchr(name, '.');
    char base[256], ext[8];
    int bl = 0, el = 0, i, plain = 1, bu = 0, blo = 0, eu = 0, elo = 0;
    const char *p;
    memset(out, ' ', 11);
    if (dot == name) dot = NULL;  /* ".bashrc": all base */
    for (p = name; *p && p != dot && bl < 250; p++) {
        unsigned char c = (unsigned char)*p;
        if (c == ' ' || c == '.') {
            plain = 0;
            continue;
        }
        if (c >= 'a' && c <= 'z') c -= 32, blo = 1;
        else if (c >= 'A' && c <= 'Z') bu = 1;
        else if (c >= 0x80 || strchr("+,;=[]", c)) c = '_', plain = 0;
        base[bl++] = (char)c;
    }
    if (dot)
        for (p = dot + 1; *p && el < 3; p++) {
            unsigned char c = (unsigned char)*p;
            if (c == ' ' || c == '.') {
                plain = 0;
                continue;
            }
            if (c >= 'a' && c <= 'z') c -= 32, elo = 1;
            else if (c >= 'A' && c <= 'Z') eu = 1;
            else if (c >= 0x80 || strchr("+,;=[]", c)) c = '_', plain = 0;
            ext[el++] = (char)c;
        }
    if (dot && strlen(dot + 1) > 3) plain = 0;
    if (bl == 0) base[bl++] = '_', plain = 0;
    if (bl > 8) plain = 0;
    if ((bu && blo) || (eu && elo)) plain = 0;  /* "Foto.jpg": mixed case needs the long name */
    *nt = 0;
    if (plain) {
        if (blo) *nt |= 0x08;
        if (elo) *nt |= 0x10;
        memcpy(out, base, (size_t)bl);
        memcpy(out + 8, ext, (size_t)el);
        short_ctx s = {out, 0};
        if (dir_visit(t, dir, short_cb, &s) < 0) return -EIO;
        if (!s.found) {
            *needs_lfn = 0;
            return 0;
        }
    }
    *needs_lfn = 1;
    *nt = 0;
    for (i = 1; i < 1000000; i++) {
        char tail[10];
        int tl = snprintf(tail, sizeof tail, "~%d", i), keep = bl < 8 - tl ? bl : 8 - tl;
        short_ctx s = {out, 0};
        memset(out, ' ', 11);
        memcpy(out, base, (size_t)keep);
        memcpy(out + keep, tail, (size_t)tl);
        memcpy(out + 8, ext, (size_t)el);
        if (dir_visit(t, dir, short_cb, &s) < 0) return -EIO;
        if (!s.found) return 0;
    }
    return -EEXIST;
}

/* writes a new entry (with its long name) in a folder; the short entry goes to *out */
static int dir_add(fat_t *t, fnode_t *dir, const char *name, uint8_t attr, uint32_t clus, uint32_t size, uint16_t tm, uint16_t dt, fnode_t *out) {
    uint16_t u16[260];
    uint8_t sn[11];
    int n16, needs, nent, k, r;
    uint8_t nt;
    uint32_t i, run = 0, start = 0;
    if (!valid_name(name)) return -EINVAL;
    n16 = to_utf16(name, u16, 255);
    if (n16 <= 0) return -EINVAL;
    if ((r = make_short(t, dir->clus, name, sn, &needs, &nt)) < 0) return r;
    nent = needs ? 1 + (n16 + 12) / 13 : 1;
    /* a run of free entries */
    for (i = 0;; i++) {
        uint8_t *e = ent_get(t, dir->clus, i, 1, NULL, NULL);
        if (!e) return t->err ? -EIO : -ENOSPC;
        if (e[0] == 0 || e[0] == 0xE5) {
            if (run++ == 0) start = i;
            if ((int)run == nent) break;
        } else run = 0;
    }
    /* the long name, last piece first */
    for (k = 0; k < nent - 1; k++) {
        int seq = nent - 1 - k, j;
        static const int pos[13] = {1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30};
        uint8_t *e = ent_get(t, dir->clus, start + (uint32_t)k, 1, NULL, NULL);
        if (!e) return -EIO;
        memset(e, 0, 32);
        e[0] = (uint8_t)(seq | (k == 0 ? 0x40 : 0));
        e[11] = 0x0F;
        e[13] = lfn_sum(sn);
        for (j = 0; j < 13; j++) {
            int at = (seq - 1) * 13 + j;
            uint16_t c = at < n16 ? u16[at] : at == n16 ? 0 : 0xFFFF;
            wr16(e + pos[j], c);
        }
        sec_dirty(t, e);
    }
    {
        uint64_t lba;
        uint32_t off;
        uint8_t *e = ent_get(t, dir->clus, start + (uint32_t)nent - 1, 1, &lba, &off);
        if (!e) return -EIO;
        memset(e, 0, 32);
        memcpy(e, sn, 11);
        if (e[0] == 0xE5) e[0] = 0x05;
        e[11] = attr;
        e[12] = nt;
        wr16(e + 14, tm);
        wr16(e + 16, dt);
        wr16(e + 18, dt);
        wr16(e + 20, t->fat32 ? clus >> 16 : 0);
        wr16(e + 22, tm);
        wr16(e + 24, dt);
        wr16(e + 26, clus & 0xFFFF);
        wr32(e + 28, size);
        sec_dirty(t, e);
        if (out) {
            memset(out, 0, sizeof *out);
            out->dir = (attr & 0x10) != 0;
            out->attr = attr;
            out->clus = clus;
            out->size = size;
            out->parent = dir->clus;
            out->first = start;
            out->last = start + (uint32_t)nent - 1;
            out->ent_lba = lba;
            out->ent_off = off;
            snprintf(out->name, sizeof out->name, "%s", name);
        }
    }
    return 0;
}

/* marks the entries of a node as deleted */
static int dir_del(fat_t *t, fnode_t *n) {
    uint32_t i;
    for (i = n->first; i <= n->last; i++) {
        uint8_t *e = ent_get(t, n->parent, i, 0, NULL, NULL);
        if (!e) return -EIO;
        e[0] = 0xE5;
        sec_dirty(t, e);
    }
    return 0;
}

/* the short entry of a node: cluster, size, time */
static int ent_update(fat_t *t, uint64_t lba, uint32_t off, uint32_t clus, uint32_t size, int touch) {
    uint8_t *s = sec_get(t, lba, 1), *e;
    if (!s) return -EIO;
    e = s + off;
    wr16(e + 20, t->fat32 ? clus >> 16 : 0);
    wr16(e + 26, clus & 0xFFFF);
    if (!(e[11] & 0x10)) wr32(e + 28, size);
    if (touch) {
        uint16_t tm, dt;
        now_fat(&tm, &dt);
        wr16(e + 22, tm);
        wr16(e + 24, dt);
        wr16(e + 18, dt);
        e[11] |= 0x20;  /* archive */
    }
    sec_dirty(t, s);
    return 0;
}

/* ---------- open files ---------- */

static ofile_t *ofile_find(fat_t *t, uint64_t lba, uint32_t off) {
    ofile_t *o;
    for (o = t->files; o; o = o->next)
        if (o->ent_lba == lba && o->ent_off == off) return o;
    return NULL;
}

/* cluster number "idx" of a file, allocating up to it when "grow" */
static int file_clus(fat_t *t, ofile_t *o, uint32_t idx, int grow, uint32_t *out) {
    uint32_t c, k, v;
    if (o->clus == 0) {
        if (!grow) return -EIO;
        if (clus_alloc(t, 0, &o->clus) < 0) return -ENOSPC;
        o->dirty = 1;
        o->last_idx = 0, o->last_clus = o->clus;
    }
    if (o->last_clus && o->last_idx <= idx) c = o->last_clus, k = o->last_idx;
    else c = o->clus, k = 0;
    for (; k < idx; k++) {
        if (fat_get(t, c, &v) < 0) return -EIO;
        if (is_eoc(t, v) || v < 2) {
            if (!grow) return -EIO;
            if (clus_alloc(t, c, &v) < 0) return -ENOSPC;
        }
        c = v;
    }
    o->last_idx = idx;
    o->last_clus = c;
    *out = c;
    return 0;
}

/* how many clusters after c follow it on the drive (c, c+1, ...), up to "max" */
static uint32_t contiguous(fat_t *t, uint32_t c, uint32_t max) {
    uint32_t n = 1, v;
    while (n < max) {
        if (fat_get(t, c + n - 1, &v) < 0 || v != c + n) break;
        n++;
    }
    return n;
}

static int free_from(fat_t *t, ofile_t *o, uint32_t keep) {
    uint32_t last, v;
    if (o->clus == 0) return 0;
    if (keep == 0) {
        int r = chain_free(t, o->clus);
        o->clus = 0;
        o->last_idx = o->last_clus = 0;
        return r;
    }
    if (file_clus(t, o, keep - 1, 0, &last) < 0) return -EIO;
    if (fat_get(t, last, &v) < 0) return -EIO;
    if (!is_eoc(t, v) && v >= 2 && chain_free(t, v) < 0) return -EIO;
    o->last_idx = o->last_clus = 0;
    return fat_set(t, last, eoc(t));
}

static ssize_t file_io(fat_t *t, ofile_t *o, int64_t pos, uint8_t *buf, size_t len, int w) {
    uint32_t cb = clus_bytes(t);
    size_t done = 0;
    while (done < len) {
        uint32_t idx = (uint32_t)((pos + (int64_t)done) / cb), coff = (uint32_t)((pos + (int64_t)done) % cb), c, n;
        size_t want = len - done;
        uint64_t lba;
        if (file_clus(t, o, idx, w, &c) < 0) return done ? (ssize_t)done : (w ? -ENOSPC : -EIO);
        if (coff % SEC == 0 && want >= SEC) {
            /* whole sectors straight to the drive, across the clusters that follow each other */
            uint32_t maxc = (uint32_t)((coff + want) / cb) + 1, run, secs, avail;
            if (w) {  /* the clusters it will need, so that they can be contiguous */
                uint32_t k, tmp;
                for (k = 1; k < maxc && (uint64_t)(idx + k) * cb < (uint64_t)pos + len; k++)
                    if (file_clus(t, o, idx + k, 1, &tmp) < 0) break;
                o->last_idx = idx, o->last_clus = c;
            }
            run = contiguous(t, c, maxc);
            avail = run * t->spc - coff / SEC;
            secs = (uint32_t)(want / SEC);
            if (secs > avail) secs = avail;
            if (secs > RUN_MAX) secs = RUN_MAX;
            lba = clus_lba(t, c) + coff / SEC;
            if ((w ? data_write(t, lba, secs, buf + done) : data_read(t, lba, secs, buf + done)) < 0) return done ? (ssize_t)done : -EIO;
            done += (size_t)secs * SEC;
            continue;
        }
        {  /* a piece of a sector, through the cache */
            uint8_t *s;
            n = SEC - coff % SEC;
            if (n > want) n = (uint32_t)want;
            lba = clus_lba(t, c) + coff / SEC;
            s = sec_get(t, lba, 1);
            if (!s) return done ? (ssize_t)done : -EIO;
            if (w) {
                memcpy(s + coff % SEC, buf + done, n);
                sec_dirty(t, s);
            } else memcpy(buf + done, s + coff % SEC, n);
            done += n;
        }
    }
    return (ssize_t)done;
}

/* writes zeros from "from" to "to" (growing a file) */
static int zero_fill(fat_t *t, ofile_t *o, uint32_t from, uint32_t to) {
    static const uint8_t z[4096];
    while (from < to) {
        size_t n = to - from > sizeof z ? sizeof z : to - from;
        ssize_t r = file_io(t, o, from, (uint8_t *)z, n, 1);
        if (r <= 0) return r < 0 ? (int)r : -EIO;
        from += (uint32_t)r;
    }
    return 0;
}

static int ofile_sync(fat_t *t, ofile_t *o) {
    int r = 0;
    if (o->dirty) {
        r = ent_update(t, o->ent_lba, o->ent_off, o->clus, o->size, 1);
        o->dirty = 0;
    }
    return r;
}

/* ---------- operations ---------- */

#define LOCK(t) pthread_mutex_lock(&(t)->lock)
#define UNLOCK(t) pthread_mutex_unlock(&(t)->lock)
#define GONE(t) ((t)->dead || (t)->err)

static int f_open(mount_t *m, const char *rel, int flags, uint32_t mode, kfile_t *f) {
    fat_t *t = (fat_t *)m->priv;
    fnode_t n;
    ofile_t *o;
    int r;
    (void)mode;
    LOCK(t);
    if (GONE(t)) {
        UNLOCK(t);
        return -EIO;
    }
    r = lookup(t, rel, &n);
    if (r == -ENOENT && (flags & K_O_CREAT)) {
        fnode_t dir;
        char name[256];
        uint16_t tm, dt;
        if ((r = lookup_parent(t, rel, &dir, name)) == 0) {
            now_fat(&tm, &dt);
            r = dir_add(t, &dir, name, 0x20, 0, 0, tm, dt, &n);
        }
        if (r == 0) r = flush_all(t);
    } else if (r == 0 && (flags & K_O_CREAT) && (flags & K_O_EXCL)) r = -EEXIST;
    if (r == 0 && (n.dir || n.root)) r = -EISDIR;
    if (r < 0) {
        UNLOCK(t);
        return r;
    }
    o = ofile_find(t, n.ent_lba, n.ent_off);
    if (!o) {
        o = (ofile_t *)calloc(1, sizeof *o);
        if (!o) {
            UNLOCK(t);
            return -ENOMEM;
        }
        o->ent_lba = n.ent_lba;
        o->ent_off = n.ent_off;
        o->clus = n.clus;
        o->size = n.size;
        o->next = t->files;
        t->files = o;
    }
    o->refs++;
    if ((flags & K_O_TRUNC) && (flags & K_O_ACCMODE) != K_O_RDONLY && (o->size || o->clus)) {
        free_from(t, o, 0);
        o->size = 0;
        o->dirty = 1;
    }
    f->priv = o;
    f->pos = 0;
    UNLOCK(t);
    return 0;
}

static ssize_t f_read(kfile_t *f, void *buf, size_t len) {
    fat_t *t = (fat_t *)f->mnt->priv;
    ofile_t *o = (ofile_t *)f->priv;
    ssize_t r;
    LOCK(t);
    if (GONE(t)) {
        UNLOCK(t);
        return -EIO;
    }
    if (f->pos >= (int64_t)o->size) {
        UNLOCK(t);
        return 0;
    }
    if (len > o->size - (uint64_t)f->pos) len = (size_t)(o->size - (uint64_t)f->pos);
    r = file_io(t, o, f->pos, (uint8_t *)buf, len, 0);
    if (r > 0) f->pos += r;
    UNLOCK(t);
    return r;
}

static ssize_t f_write(kfile_t *f, const void *buf, size_t len) {
    fat_t *t = (fat_t *)f->mnt->priv;
    ofile_t *o = (ofile_t *)f->priv;
    ssize_t r;
    LOCK(t);
    if (GONE(t)) {
        UNLOCK(t);
        return -EIO;
    }
    if (f->flags & K_O_APPEND) f->pos = o->size;
    if ((uint64_t)f->pos + len > 0xFFFFFFFFull) {  /* FAT: at most 4 GiB - 1 per file */
        UNLOCK(t);
        return -EFBIG;
    }
    if ((uint64_t)f->pos > o->size) {
        int z = zero_fill(t, o, o->size, (uint32_t)f->pos);
        if (z < 0) {
            UNLOCK(t);
            return z;
        }
        o->size = (uint32_t)f->pos;
    }
    r = file_io(t, o, f->pos, (uint8_t *)buf, len, 1);
    if (r > 0) {
        f->pos += r;
        if ((uint64_t)f->pos > o->size) o->size = (uint32_t)f->pos;
        o->dirty = 1;
    }
    UNLOCK(t);
    return r;
}

static int f_close(kfile_t *f) {
    fat_t *t = (fat_t *)f->mnt->priv;
    ofile_t *o = (ofile_t *)f->priv, **pp;
    int r = 0;
    if (!o) return 0;
    LOCK(t);
    if (!t->dead) {
        r = ofile_sync(t, o);
        if (flush_all(t) < 0) r = -EIO;
    }
    if (--o->refs <= 0)
        for (pp = &t->files; *pp; pp = &(*pp)->next)
            if (*pp == o) {
                *pp = o->next;
                free(o);
                break;
            }
    UNLOCK(t);
    f->priv = NULL;
    return r;
}

static int64_t f_lseek(kfile_t *f, int64_t off, int whence) {
    fat_t *t = (fat_t *)f->mnt->priv;
    ofile_t *o = (ofile_t *)f->priv;
    int64_t base = 0;
    LOCK(t);
    if (whence == K_SEEK_CUR) base = f->pos;
    else if (whence == K_SEEK_END) base = o->size;
    UNLOCK(t);
    if (base + off < 0) return -EINVAL;
    f->pos = base + off;
    return f->pos;
}

static int f_stat(mount_t *m, const char *rel, kstat_t *st) {
    fat_t *t = (fat_t *)m->priv;
    fnode_t n;
    ofile_t *o;
    int r;
    LOCK(t);
    r = GONE(t) ? -EIO : lookup(t, rel, &n);
    if (r == 0) {
        memset(st, 0, sizeof *st);
        st->type = n.dir ? KT_DIR : KT_REG;
        st->mode = n.dir ? 0755 : 0644;
        st->uid = t->uid;
        st->gid = t->gid;
        st->size = n.dir ? 4096 : n.size;
        if (!n.dir && (o = ofile_find(t, n.ent_lba, n.ent_off))) st->size = o->size;  /* still being written */
        st->mtime = n.root ? 0 : fat_time(n.wtime, n.wdate);
    }
    UNLOCK(t);
    return r;
}

typedef struct {
    char (*names)[256];
    int *types;
    int n, cap;
} list_ctx;

static int list_cb(fat_t *t, fnode_t *n, void *ctx) {
    list_ctx *l = (list_ctx *)ctx;
    (void)t;
    if (l->n == l->cap) {
        int cap = l->cap ? l->cap * 2 : 32;
        void *a = realloc(l->names, (size_t)cap * 256), *b;
        if (!a) return 1;
        l->names = a;
        b = realloc(l->types, (size_t)cap * sizeof(int));
        if (!b) return 1;
        l->types = b;
        l->cap = cap;
    }
    snprintf(l->names[l->n], 256, "%s", n->name);
    l->types[l->n++] = n->dir ? KT_DIR : KT_REG;
    return 0;
}

static int f_readdir(mount_t *m, const char *rel, readdir_cb cb, void *ctx) {
    fat_t *t = (fat_t *)m->priv;
    fnode_t n;
    list_ctx l = {NULL, NULL, 0, 0};
    int r, i;
    LOCK(t);
    r = GONE(t) ? -EIO : lookup(t, rel, &n);
    if (r == 0 && !n.dir) r = -ENOTDIR;
    if (r == 0 && dir_visit(t, n.clus, list_cb, &l) < 0) r = -EIO;
    UNLOCK(t);
    if (r == 0)
        for (i = 0; i < l.n; i++)
            if (cb(ctx, l.names[i], l.types[i])) break;
    free(l.names);
    free(l.types);
    return r;
}

/* a new folder with "." and ".." */
static int f_mkdir(mount_t *m, const char *rel, uint32_t mode, uint32_t uid, uint32_t gid) {
    fat_t *t = (fat_t *)m->priv;
    fnode_t dir, n;
    char name[256];
    uint32_t c;
    uint16_t tm, dt;
    int r;
    (void)mode, (void)uid, (void)gid;
    LOCK(t);
    r = GONE(t) ? -EIO : lookup_parent(t, rel, &dir, name);
    if (r == 0) {
        find_ctx f = {name, &n};
        int e = dir_visit(t, dir.clus, find_cb, &f);
        if (e < 0) r = -EIO;
        else if (e == 1) r = -EEXIST;
    }
    if (r == 0) r = clus_alloc(t, 0, &c);
    if (r == 0) {
        r = clus_zero(t, c);
        now_fat(&tm, &dt);
        if (r == 0) {
            uint8_t *s = sec_get(t, clus_lba(t, c), 1);
            if (!s) r = -EIO;
            else {
                int k;
                for (k = 0; k < 2; k++) {
                    uint8_t *e = s + 32 * k;
                    uint32_t to = k == 0 ? c : dir.clus;
                    memset(e, ' ', 11);
                    e[0] = '.';
                    if (k == 1) e[1] = '.';
                    e[11] = 0x10;
                    wr16(e + 14, tm), wr16(e + 16, dt), wr16(e + 18, dt), wr16(e + 22, tm), wr16(e + 24, dt);
                    wr16(e + 20, t->fat32 ? to >> 16 : 0);
                    wr16(e + 26, to & 0xFFFF);
                }
                sec_dirty(t, s);
            }
        }
        if (r == 0) r = dir_add(t, &dir, name, 0x10, c, 0, tm, dt, NULL);
        if (r < 0) chain_free(t, c);
    }
    if (flush_all(t) < 0 && r == 0) r = -EIO;
    UNLOCK(t);
    return r;
}

typedef struct {
    int count;
} empty_ctx;

static int empty_cb(fat_t *t, fnode_t *n, void *ctx) {
    (void)t, (void)n;
    ((empty_ctx *)ctx)->count++;
    return 1;
}

static int f_remove(mount_t *m, const char *rel, int want_dir) {
    fat_t *t = (fat_t *)m->priv;
    fnode_t n;
    int r;
    LOCK(t);
    r = GONE(t) ? -EIO : lookup(t, rel, &n);
    if (r == 0 && n.root) r = -EBUSY;
    if (r == 0 && want_dir && !n.dir) r = -ENOTDIR;
    if (r == 0 && !want_dir && n.dir) r = -EISDIR;
    if (r == 0 && !n.dir && ofile_find(t, n.ent_lba, n.ent_off)) r = -EBUSY;  /* still open */
    if (r == 0 && n.dir) {
        empty_ctx e = {0};
        if (dir_visit(t, n.clus, empty_cb, &e) < 0) r = -EIO;
        else if (e.count) r = -ENOTEMPTY;
    }
    if (r == 0) r = dir_del(t, &n);
    if (r == 0 && n.clus >= 2) r = chain_free(t, n.clus);
    if (flush_all(t) < 0 && r == 0) r = -EIO;
    UNLOCK(t);
    return r;
}

static int f_unlink(mount_t *m, const char *rel) { return f_remove(m, rel, 0); }
static int f_rmdir(mount_t *m, const char *rel) { return f_remove(m, rel, 1); }

static int f_rename(mount_t *m, const char *from, const char *to) {
    fat_t *t = (fat_t *)m->priv;
    fnode_t a, dir, b, added;
    char name[256];
    uint8_t attr;
    uint16_t tm, dt;
    int r;
    size_t fl = strlen(from);
    if (!strncmp(to, from, fl) && to[fl] == '/') return -EINVAL;  /* a folder into itself */
    LOCK(t);
    r = GONE(t) ? -EIO : lookup(t, from, &a);
    if (r == 0 && a.root) r = -EBUSY;
    if (r == 0) r = lookup_parent(t, to, &dir, name);
    if (r == 0) {
        int e = lookup(t, to, &b);
        if (e == 0 && b.ent_lba == a.ent_lba && b.ent_off == a.ent_off) {
            /* the same entry: only the case changes ("foto.JPG" -> "foto.jpg") */
        } else if (e == 0) {  /* replaces what is there, like rename(2) */
            if (b.dir != a.dir) r = b.dir ? -EISDIR : -ENOTDIR;
            else if (b.dir) {
                empty_ctx c = {0};
                if (dir_visit(t, b.clus, empty_cb, &c) < 0) r = -EIO;
                else if (c.count) r = -ENOTEMPTY;
            } else if (ofile_find(t, b.ent_lba, b.ent_off)) r = -EBUSY;
            if (r == 0) r = dir_del(t, &b);
            if (r == 0 && b.clus >= 2) r = chain_free(t, b.clus);
        } else if (e != -ENOENT) r = e;
    }
    if (r == 0) {
        uint8_t *e = ent_get(t, a.parent, a.last, 0, NULL, NULL);
        if (!e) r = -EIO;
        else {
            attr = e[11];
            tm = rd16(e + 22);
            dt = rd16(e + 24);
            r = dir_del(t, &a);
            /* "dir" may have been read before the deletion: it is a folder, its entries do not move */
            if (r == 0) r = dir_add(t, &dir, name, attr, a.clus, a.size, tm, dt, &added);
            if (r == 0 && !a.dir) {  /* open handles follow the file to its new entry */
                ofile_t *o = ofile_find(t, a.ent_lba, a.ent_off);
                if (o) o->ent_lba = added.ent_lba, o->ent_off = added.ent_off;
            }
            if (r == 0 && a.dir && a.parent != dir.clus && a.clus >= 2) {  /* ".." of the moved folder */
                uint8_t *s = sec_get(t, clus_lba(t, a.clus), 1);
                if (!s) r = -EIO;
                else {
                    wr16(s + 32 + 20, t->fat32 ? dir.clus >> 16 : 0);
                    wr16(s + 32 + 26, dir.clus & 0xFFFF);
                    sec_dirty(t, s);
                }
            }
        }
    }
    if (flush_all(t) < 0 && r == 0) r = -EIO;
    UNLOCK(t);
    return r;
}

static int f_truncate(mount_t *m, const char *rel, uint64_t len) {
    fat_t *t = (fat_t *)m->priv;
    fnode_t n;
    ofile_t tmp, *o;
    int r;
    if (len > 0xFFFFFFFFull) return -EFBIG;
    LOCK(t);
    r = GONE(t) ? -EIO : lookup(t, rel, &n);
    if (r == 0 && n.dir) r = -EISDIR;
    if (r == 0) {
        o = ofile_find(t, n.ent_lba, n.ent_off);
        if (!o) {
            memset(&tmp, 0, sizeof tmp);
            tmp.ent_lba = n.ent_lba, tmp.ent_off = n.ent_off, tmp.clus = n.clus, tmp.size = n.size;
            o = &tmp;
        }
        if (len < o->size) {
            uint32_t cb = clus_bytes(t);
            r = free_from(t, o, (uint32_t)((len + cb - 1) / cb));
        } else if (len > o->size) r = zero_fill(t, o, o->size, (uint32_t)len);
        if (r == 0) {
            o->size = (uint32_t)len;
            o->dirty = 1;
            r = ofile_sync(t, o);
        }
    }
    if (flush_all(t) < 0 && r == 0) r = -EIO;
    UNLOCK(t);
    return r;
}

static int f_setattr(mount_t *m, const char *rel, int64_t uid, int64_t gid, int64_t mode) {
    (void)m, (void)rel, (void)uid, (void)gid, (void)mode;
    return 0;  /* FAT keeps no owner or permissions (like vfat on Linux) */
}

static int count_free(fat_t *t) {
    uint32_t per = t->fat32 ? SEC / 4 : SEC / 2, total = t->clusters + 2, s, k, n = 0;
    uint32_t secs = (total + per - 1) / per;
    uint8_t *buf = malloc((size_t)RUN_MAX * SEC);
    if (!buf) return -ENOMEM;
    for (s = 0; s < secs; s += RUN_MAX) {
        uint32_t cnt = secs - s < RUN_MAX ? secs - s : RUN_MAX;
        if (data_read(t, t->rsvd + s, cnt, buf) < 0) {
            free(buf);
            return -EIO;
        }
        for (k = 0; k < cnt * per; k++) {
            uint32_t c = s * per + k;
            if (c < 2 || c >= total) continue;
            if ((t->fat32 ? rd32(buf + k * 4) & 0x0FFFFFFFu : rd16(buf + k * 2)) == 0) n++;
        }
    }
    free(buf);
    t->free_count = n;
    return 0;
}

static int f_usage(mount_t *m, uint64_t *total, uint64_t *used) {
    fat_t *t = (fat_t *)m->priv;
    int r = 0;
    LOCK(t);
    if (GONE(t)) r = -EIO;
    else if (t->free_count == 0xFFFFFFFFu || t->free_count > t->clusters) r = count_free(t);
    if (r == 0) {
        *total = (uint64_t)t->clusters * clus_bytes(t);
        *used = (uint64_t)(t->clusters - t->free_count) * clus_bytes(t);
    }
    UNLOCK(t);
    return r;
}

static void f_unmount(mount_t *m) {
    fat_t *t = (fat_t *)m->priv;
    LOCK(t);
    if (!t->err) {
        if (t->fat32 && t->fsinfo) {  /* free space for the next system that reads it */
            uint8_t *s = sec_get(t, t->fsinfo, 1);
            if (s && rd32(s) == 0x41615252) {
                wr32(s + 488, t->free_count);
                wr32(s + 492, t->next_free);
                sec_dirty(t, s);
            }
        }
        flush_all(t);
    }
    t->dead = 1;
    free(t->cache);
    t->cache = NULL;
    UNLOCK(t);
    /* the fat_t stays: nothing is open (umount refuses), but a late caller would find it dead */
}

int fatfs_busy(mount_t *m) {
    fat_t *t = (fat_t *)m->priv;
    int busy;
    LOCK(t);
    busy = t->files != NULL;
    UNLOCK(t);
    return busy;
}

const fs_ops_t fatfs_ops = {
    .open = f_open, .read = f_read, .write = f_write, .close = f_close, .lseek = f_lseek,
    .stat = f_stat, .readdir = f_readdir, .mkdir = f_mkdir, .unlink = f_unlink, .rmdir = f_rmdir,
    .rename = f_rename, .truncate = f_truncate, .setattr = f_setattr, .usage = f_usage,
    .unmount = f_unmount,
};

/* reads the boot sector: NULL with *err if it is not a FAT this driver handles */
void *fatfs_new(const char *dev, uint64_t base, uint64_t sectors, uint32_t uid, uint32_t gid, int *err) {
    uint8_t b[SEC];
    fat_t *t;
    uint32_t total, root_secs, data_secs;
    *err = -EINVAL;
    if (strlen(dev) >= 8 || sectors < 64) return NULL;
    if (hal_raw_io(dev, 0, base, 1, b) < 0) {
        *err = -EIO;
        return NULL;
    }
    if (b[510] != 0x55 || b[511] != 0xAA || rd16(b + 11) != SEC || !b[13] || (b[13] & (b[13] - 1)) || !rd16(b + 14) || !b[16]) return NULL;
    t = (fat_t *)calloc(1, sizeof *t);
    if (!t) {
        *err = -ENOMEM;
        return NULL;
    }
    snprintf(t->dev, sizeof t->dev, "%s", dev);
    t->base = base;
    t->sectors = sectors;
    t->spc = b[13];
    t->rsvd = rd16(b + 14);
    t->nfats = b[16];
    t->root_ent = rd16(b + 17);
    total = rd16(b + 19) ? rd16(b + 19) : rd32(b + 32);
    t->fatsz = rd16(b + 22) ? rd16(b + 22) : rd32(b + 36);
    root_secs = (t->root_ent * 32 + SEC - 1) / SEC;
    t->root_lba = t->rsvd + t->nfats * t->fatsz;
    t->data_lba = t->root_lba + root_secs;
    if (!t->fatsz || total > sectors || total <= t->data_lba) {
        free(t);
        return NULL;
    }
    data_secs = total - t->data_lba;
    t->clusters = data_secs / t->spc;
    if (t->clusters < 4085) {  /* FAT12: not handled */
        free(t);
        *err = -EOPNOTSUPP;
        return NULL;
    }
    t->fat32 = t->clusters >= 65525;
    t->free_count = 0xFFFFFFFFu;
    t->next_free = 2;
    if (t->fat32) {
        t->root_clus = rd32(b + 44);
        t->fsinfo = rd16(b + 48);
        if (t->root_clus < 2 || t->root_clus >= t->clusters + 2) {
            free(t);
            return NULL;
        }
        if (t->fsinfo && t->fsinfo < t->rsvd) {
            uint8_t s[SEC];
            if (hal_raw_io(dev, 0, base + t->fsinfo, 1, s) == 0 && rd32(s) == 0x41615252 && rd32(s + 484) == 0x61417272) {
                uint32_t fc = rd32(s + 488), nf = rd32(s + 492);
                if (fc <= t->clusters) t->free_count = fc;
                if (nf >= 2 && nf < t->clusters + 2) t->next_free = nf;
            }
        }
    }
    t->uid = uid;
    t->gid = gid;
    t->cache = (csec_t *)calloc(NCACHE, sizeof(csec_t));
    if (!t->cache) {
        free(t);
        *err = -ENOMEM;
        return NULL;
    }
    pthread_mutex_init(&t->lock, NULL);
    *err = 0;
    return t;
}
