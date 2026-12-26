/*
 * Shield OS - user database: /etc/passwd, /etc/group and /etc/shadow.
 * Passwords stored as $pbkdf2-sha256$<iterations>$<salt>$<hash>.
 */
#include "kinternal.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <sys/stat.h>
#include <unistd.h>

static pthread_mutex_t ulock = PTHREAD_MUTEX_INITIALIZER;

static int split(char *s, char sep, char **out, int max) {
    int n = 0;
    out[n++] = s;
    while (*s && n < max) {
        if (*s == sep) {
            *s = 0;
            out[n++] = s + 1;
        }
        s++;
    }
    return n;
}

/* goes through the lines of a rootfs file calling cb; cb returns 1 to stop */
static int each_line(const char *file, int (*cb)(char *line, void *ctx), void *ctx) {
    char *data, *save = NULL, *ln;
    size_t len;
    if (host_read_file(file, &data, &len) < 0) return -ENOENT;
    for (ln = strtok_r(data, "\n", &save); ln; ln = strtok_r(NULL, "\n", &save)) {
        if (!*ln || *ln == '#') continue;
        if (cb(ln, ctx)) break;
    }
    secure_zero(data, len);
    free(data);
    return 0;
}

typedef struct {
    const char *name;
    int64_t uid;
    kpasswd_t *out;
    int found;
} pwq_t;

static int pw_cb(char *line, void *ctx) {
    pwq_t *q = (pwq_t *)ctx;
    char *f[7];
    if (split(line, ':', f, 7) < 7) return 0;
    if ((q->name && strcmp(f[0], q->name) == 0) || (q->uid >= 0 && (int64_t)strtoul(f[2], NULL, 10) == q->uid)) {
        memset(q->out, 0, sizeof *q->out);
        snprintf(q->out->name, sizeof q->out->name, "%s", f[0]);
        q->out->uid = (uint32_t)strtoul(f[2], NULL, 10);
        q->out->gid = (uint32_t)strtoul(f[3], NULL, 10);
        snprintf(q->out->gecos, sizeof q->out->gecos, "%s", f[4]);
        snprintf(q->out->home, sizeof q->out->home, "%s", f[5]);
        snprintf(q->out->shell, sizeof q->out->shell, "%s", f[6]);
        q->found = 1;
        return 1;
    }
    return 0;
}

int user_by_name(const char *name, kpasswd_t *out) {
    pwq_t q = {name, -1, out, 0};
    pthread_mutex_lock(&ulock);
    each_line("/etc/passwd", pw_cb, &q);
    pthread_mutex_unlock(&ulock);
    return q.found ? 0 : -ENOENT;
}

int user_by_uid(uint32_t uid, kpasswd_t *out) {
    pwq_t q = {NULL, uid, out, 0};
    pthread_mutex_lock(&ulock);
    each_line("/etc/passwd", pw_cb, &q);
    pthread_mutex_unlock(&ulock);
    return q.found ? 0 : -ENOENT;
}

typedef struct {
    const char *user;
    const char *group;
    uint32_t primary;
    uint32_t *out;
    int max, n;
    int member;
} grq_t;

static int has_member(char *list, const char *user) {
    char *save = NULL, *m;
    char tmp[1024];
    snprintf(tmp, sizeof tmp, "%s", list);
    for (m = strtok_r(tmp, ",", &save); m; m = strtok_r(NULL, ",", &save))
        if (strcmp(m, user) == 0) return 1;
    return 0;
}

static int gr_cb(char *line, void *ctx) {
    grq_t *q = (grq_t *)ctx;
    char *f[4];
    uint32_t gid;
    if (split(line, ':', f, 4) < 4) return 0;
    gid = (uint32_t)strtoul(f[2], NULL, 10);
    if (q->group) {
        if (strcmp(f[0], q->group) == 0) {
            q->member = gid == q->primary || has_member(f[3], q->user);
            return 1;
        }
        return 0;
    }
    if (gid != q->primary && has_member(f[3], q->user) && q->n < q->max) q->out[q->n++] = gid;
    return 0;
}

int user_groups(const char *name, uint32_t primary, uint32_t *out, int max) {
    grq_t q = {name, NULL, primary, out, max, 0, 0};
    out[q.n++] = primary;
    pthread_mutex_lock(&ulock);
    each_line("/etc/group", gr_cb, &q);
    pthread_mutex_unlock(&ulock);
    return q.n;
}

int user_in_group(const char *name, const char *group) {
    kpasswd_t pw;
    grq_t q;
    if (user_by_name(name, &pw) < 0) return 0;
    memset(&q, 0, sizeof q);
    q.user = name;
    q.group = group;
    q.primary = pw.gid;
    pthread_mutex_lock(&ulock);
    each_line("/etc/group", gr_cb, &q);
    pthread_mutex_unlock(&ulock);
    return q.member;
}

static void tohex(const uint8_t *b, size_t n, char *out) {
    static const char *hx = "0123456789abcdef";
    size_t i;
    for (i = 0; i < n; i++) {
        out[2 * i] = hx[b[i] >> 4];
        out[2 * i + 1] = hx[b[i] & 15];
    }
    out[2 * n] = 0;
}

static int fromhex(const char *s, uint8_t *out, size_t max) {
    size_t n = 0;
    while (s[0] && s[1] && n < max) {
        unsigned v;
        if (sscanf(s, "%2x", &v) != 1) return -1;
        out[n++] = (uint8_t)v;
        s += 2;
    }
    return (int)n;
}

typedef struct {
    const char *name;
    char hash[256];
    int found;
} shq_t;

static int sh_cb(char *line, void *ctx) {
    shq_t *q = (shq_t *)ctx;
    char *f[3];
    if (split(line, ':', f, 3) < 2) return 0;
    if (strcmp(f[0], q->name) == 0) {
        snprintf(q->hash, sizeof q->hash, "%s", f[1]);
        q->found = 1;
        return 1;
    }
    return 0;
}

int user_verify(const char *name, const char *password) {
    shq_t q;
    uint8_t salt[32], want[32], got[32];
    char *parts[5], tmp[256];
    int ok = 0, slen;
    uint32_t iters;
    memset(&q, 0, sizeof q);
    q.name = name;
    pthread_mutex_lock(&ulock);
    each_line("/etc/shadow", sh_cb, &q);
    pthread_mutex_unlock(&ulock);
    if (!q.found || q.hash[0] != '$') {
        /* missing or locked account: spends the same time so no information leaks */
        pbkdf2_sha256((const uint8_t *)password, strlen(password), (const uint8_t *)"shield", 6,
                      g_kernel.pbkdf2_iterations, got, 32);
        secure_zero(&q, sizeof q);
        return -EACCES;
    }
    snprintf(tmp, sizeof tmp, "%s", q.hash + 1);
    if (split(tmp, '$', parts, 4) == 4 && strcmp(parts[0], "pbkdf2-sha256") == 0) {
        iters = (uint32_t)strtoul(parts[1], NULL, 10);
        slen = fromhex(parts[2], salt, sizeof salt);
        if (iters > 0 && slen > 0 && fromhex(parts[3], want, 32) == 32) {
            pbkdf2_sha256((const uint8_t *)password, strlen(password), salt, (size_t)slen, iters, got, 32);
            ok = ct_equal(got, want, 32);
        }
    }
    secure_zero(got, sizeof got);
    secure_zero(want, sizeof want);
    secure_zero(&q, sizeof q);
    secure_zero(tmp, sizeof tmp);
    return ok ? 0 : -EACCES;
}

static void make_hash(const char *password, char *out, size_t n) {
    uint8_t salt[16], h[32];
    char sh[33], hh[65];
    csprng_bytes(salt, sizeof salt);
    pbkdf2_sha256((const uint8_t *)password, strlen(password), salt, sizeof salt, g_kernel.pbkdf2_iterations, h, 32);
    tohex(salt, 16, sh);
    tohex(h, 32, hh);
    snprintf(out, n, "$pbkdf2-sha256$%u$%s$%s", g_kernel.pbkdf2_iterations, sh, hh);
    secure_zero(h, sizeof h);
}

/* rewrites a file line by line; fn returns the new line (or NULL to remove it) */
typedef const char *(*line_fn)(const char *line, void *ctx, char *buf, size_t n);

static int rewrite(const char *file, line_fn fn, void *ctx, const char *append) {
    char *data, *save = NULL, *ln, *out;
    size_t len, cap, olen = 0;
    if (host_read_file(file, &data, &len) < 0) {
        data = strdup("");
        len = 0;
    }
    cap = len + 4096 + (append ? strlen(append) : 0);
    out = (char *)malloc(cap);
    for (ln = strtok_r(data, "\n", &save); ln; ln = strtok_r(NULL, "\n", &save)) {
        char buf[2048];
        const char *nl = fn ? fn(ln, ctx, buf, sizeof buf) : ln;
        if (!nl) continue;
        if (olen + strlen(nl) + 2 >= cap) {
            cap = cap * 2 + strlen(nl);
            out = (char *)realloc(out, cap);
        }
        olen += (size_t)snprintf(out + olen, cap - olen, "%s\n", nl);
    }
    if (append) olen += (size_t)snprintf(out + olen, cap - olen, "%s\n", append);
    host_write_file(file, out, olen, 0);
    secure_zero(data, len);
    secure_zero(out, olen);
    free(data);
    free(out);
    return 0;
}

typedef struct {
    const char *name;
    const char *hash;
    int done;
} setpw_t;

static const char *setpw_fn(const char *line, void *ctx, char *buf, size_t n) {
    setpw_t *s = (setpw_t *)ctx;
    size_t l = strlen(s->name);
    if (strncmp(line, s->name, l) == 0 && line[l] == ':') {
        const char *rest = strchr(line + l + 1, ':');
        snprintf(buf, n, "%s:%s%s", s->name, s->hash, rest ? rest : ":");
        s->done = 1;
        return buf;
    }
    return line;
}

int user_set_password(const char *name, const char *password) {
    char hash[256], extra[512];
    setpw_t s;
    kpasswd_t pw;
    if (user_by_name(name, &pw) < 0) return -ENOENT;
    make_hash(password, hash, sizeof hash);
    s.name = name;
    s.hash = hash;
    s.done = 0;
    pthread_mutex_lock(&ulock);
    rewrite("/etc/shadow", setpw_fn, &s, NULL);
    if (!s.done) {
        snprintf(extra, sizeof extra, "%s:%s:", name, hash);
        rewrite("/etc/shadow", NULL, NULL, extra);
    }
    pthread_mutex_unlock(&ulock);
    secure_zero(hash, sizeof hash);
    return 0;
}

/* the hash of an account in /etc/shadow (Shield Backup keeps it in "Conta"); 0, or -ENOENT */
int user_get_hash(const char *name, char *out, size_t n) {
    shq_t q;
    int r = -ENOENT;
    if (!name || !out || n == 0) return -EINVAL;
    memset(&q, 0, sizeof q);
    q.name = name;
    pthread_mutex_lock(&ulock);
    each_line("/etc/shadow", sh_cb, &q);
    pthread_mutex_unlock(&ulock);
    if (q.found && q.hash[0] == '$') {
        if (strlen(q.hash) >= n) r = -ERANGE;
        else {
            snprintf(out, n, "%s", q.hash);
            r = 0;
        }
    }
    secure_zero(&q, sizeof q);
    return r;
}

/* the form of a password hash made by this system: $pbkdf2-sha256$<iterations>$<salt hex>$<hash hex> */
static int hash_form_ok(const char *h) {
    char tmp[256], *parts[5];
    size_t i;
    int k;
    if (!h || strlen(h) >= sizeof tmp || h[0] != '$') return 0;
    snprintf(tmp, sizeof tmp, "%s", h + 1);
    if (split(tmp, '$', parts, 4) != 4 || strcmp(parts[0], "pbkdf2-sha256") != 0) return 0;
    if (!parts[1][0] || strtoul(parts[1], NULL, 10) == 0) return 0;
    for (i = 0; parts[1][i]; i++)
        if (!isdigit((unsigned char)parts[1][i])) return 0;
    for (k = 2; k < 4; k++) {
        if (!parts[k][0]) return 0;
        for (i = 0; parts[k][i]; i++)
            if (!isxdigit((unsigned char)parts[k][i])) return 0;
    }
    return 1;
}

/* puts back a hash kept in a backup (the password of then); only the form made by this system */
int user_set_hash(const char *name, const char *hash) {
    setpw_t s;
    kpasswd_t pw;
    if (!name || !hash_form_ok(hash)) return -EINVAL;
    if (user_by_name(name, &pw) < 0) return -ENOENT;
    s.name = name;
    s.hash = hash;
    s.done = 0;
    pthread_mutex_lock(&ulock);
    rewrite("/etc/shadow", setpw_fn, &s, NULL);
    pthread_mutex_unlock(&ulock);
    return s.done ? 0 : -ENOENT;
}

static int valid_username(const char *n) {
    size_t i, l = strlen(n);
    if (l < 1 || l > 31) return 0;
    if (!(islower((unsigned char)n[0]) || n[0] == '_')) return 0;
    for (i = 0; i < l; i++)
        if (!(islower((unsigned char)n[i]) || isdigit((unsigned char)n[i]) || n[i] == '_' || n[i] == '-')) return 0;
    return 1;
}

typedef struct {
    uint32_t max;
} maxuid_t;

static int maxuid_cb(char *line, void *ctx) {
    maxuid_t *m = (maxuid_t *)ctx;
    char *f[7];
    uint32_t uid;
    if (split(line, ':', f, 7) < 3) return 0;
    uid = (uint32_t)strtoul(f[2], NULL, 10);
    if (uid >= 1000 && uid < 60000 && uid > m->max) m->max = uid;
    return 0;
}

typedef struct {
    const char *group;
    const char *user;
} addmem_t;

static const char *addmem_fn(const char *line, void *ctx, char *buf, size_t n) {
    addmem_t *a = (addmem_t *)ctx;
    size_t l = strlen(a->group);
    if (strncmp(line, a->group, l) == 0 && line[l] == ':') {
        size_t ll = strlen(line);
        snprintf(buf, n, "%s%s%s", line, (ll > 0 && line[ll - 1] == ':') ? "" : ",", a->user);
        return buf;
    }
    return line;
}

static void copy_skel(const char *home, uint32_t uid) {
    static const char *skel[] = {".shrc", "README.txt", NULL};
    int i;
    for (i = 0; skel[i]; i++) {
        char src[KPATH], dst[KPATH], *data;
        size_t len;
        snprintf(src, sizeof src, "/etc/skel/%s", skel[i]);
        if (host_read_file(src, &data, &len) < 0) continue;
        snprintf(dst, sizeof dst, "%s/%s", home, skel[i]);
        host_write_file(dst, data, len, 0);
        perm_set(dst, uid, uid, 0644);
        free(data);
    }
}

/* highest number ever used by a deleted account: a new account cannot inherit its files */
#define LAST_UID "/etc/shield/last_uid"

static uint32_t last_uid(void) {
    char *data;
    size_t len;
    uint32_t v;
    if (host_read_file(LAST_UID, &data, &len) < 0) return 0;
    v = (uint32_t)strtoul(data, NULL, 10);
    free(data);
    return v < 60000 ? v : 0;
}

/* /data/System/<name> and /data/user/<name>: data of the apps of the system and of the ones the person installed.
 * The folders above can be crossed but not listed, so nobody sees who has an account. */
static void data_dir(const char *path, uint32_t uid, uint32_t mode) {
    char hp[KPATH * 2];
    snprintf(hp, sizeof hp, "%s%s", g_kernel.root, path);
    if (mkdir(hp, 0700) == 0) perm_set(path, uid, uid, mode);
}

int user_data_dirs(const char *name) {
    kpasswd_t pw;
    char p[KPATH];
    if (!valid_username(name) || user_by_name(name, &pw) < 0) return -ENOENT;
    data_dir("/data", 0, 0711);
    data_dir("/data/System", 0, 0711);
    data_dir("/data/user", 0, 0711);
    snprintf(p, sizeof p, "/data/System/%s", name);
    data_dir(p, pw.uid, 0700);
    snprintf(p, sizeof p, "/data/user/%s", name);
    data_dir(p, pw.uid, 0700);
    perm_flush();
    return 0;
}

int user_add(const char *name, const char *password, int wheel) {
    kpasswd_t pw;
    maxuid_t m = {999};
    char line[1024], home[KPATH], hp[KPATH * 2];
    uint32_t uid;
    addmem_t a;
    if (!valid_username(name)) return -EINVAL;
    if (user_by_name(name, &pw) == 0) return -EEXIST;
    pthread_mutex_lock(&ulock);
    each_line("/etc/passwd", maxuid_cb, &m);
    uid = last_uid();
    uid = (uid > m.max ? uid : m.max) + 1;
    snprintf(home, sizeof home, "/home/%s", name);
    snprintf(line, sizeof line, "%s:x:%u:%u:%s:%s:/bin/sh", name, uid, uid, name, home);
    rewrite("/etc/passwd", NULL, NULL, line);
    snprintf(line, sizeof line, "%s:x:%u:", name, uid);
    rewrite("/etc/group", NULL, NULL, line);
    a.user = name;
    a.group = "users";
    rewrite("/etc/group", addmem_fn, &a, NULL);
    if (wheel) {
        a.group = "wheel";
        rewrite("/etc/group", addmem_fn, &a, NULL);
    }
    pthread_mutex_unlock(&ulock);
    user_set_password(name, password);

    snprintf(hp, sizeof hp, "%s%s", g_kernel.root, home);
    mkdir(hp, 0700);
    perm_set(home, uid, uid, 0700);
    copy_skel(home, uid);
    perm_flush();
    user_data_dirs(name);
    return (int)uid;
}

typedef struct {
    const char *name;
    int others;
} del_t;

static const char *del_fn(const char *line, void *ctx, char *buf, size_t n) {
    del_t *d = (del_t *)ctx;
    size_t l = strlen(d->name);
    if (strncmp(line, d->name, l) == 0 && line[l] == ':') return NULL;
    return line;
}

static const char *delmem_fn(const char *line, void *ctx, char *buf, size_t n) {
    del_t *d = (del_t *)ctx;
    char tmp[2048], *f[4], *save = NULL, *m;
    size_t o;
    snprintf(tmp, sizeof tmp, "%s", line);
    if (split(tmp, ':', f, 4) < 4) return line;
    o = (size_t)snprintf(buf, n, "%s:%s:%s:", f[0], f[1], f[2]);
    for (m = strtok_r(f[3], ",", &save); m; m = strtok_r(NULL, ",", &save)) {
        if (strcmp(m, d->name) == 0) continue;
        o += (size_t)snprintf(buf + o, n - o, "%s%s", buf[o - 1] == ':' ? "" : ",", m);
    }
    return buf;
}

static int other_admin_cb(char *line, void *ctx) {
    del_t *d = (del_t *)ctx;
    char *f[4], *save = NULL, *m;
    if (split(line, ':', f, 4) < 4 || strcmp(f[0], "wheel") != 0) return 0;
    for (m = strtok_r(f[3], ",", &save); m; m = strtok_r(NULL, ",", &save))
        if (strcmp(m, d->name) != 0) d->others++;
    return 1;
}

int user_del(const char *name) {
    kpasswd_t pw;
    del_t d = {name, 0};
    char num[16];
    if (user_by_name(name, &pw) < 0) return -ENOENT;
    if (pw.uid == 0) return -EPERM;
    if (user_in_group(name, "wheel")) {
        pthread_mutex_lock(&ulock);
        each_line("/etc/group", other_admin_cb, &d);
        pthread_mutex_unlock(&ulock);
        if (!d.others) return -EBUSY; /* without an administrator nobody else could change the system */
    }
    pthread_mutex_lock(&ulock);
    if (pw.uid > last_uid()) {
        snprintf(num, sizeof num, "%u\n", pw.uid);
        host_write_file(LAST_UID, num, strlen(num), 0);
        perm_set(LAST_UID, 0, 0, 0644);
    }
    rewrite("/etc/passwd", del_fn, &d, NULL);
    rewrite("/etc/shadow", del_fn, &d, NULL);
    rewrite("/etc/group", del_fn, &d, NULL);
    rewrite("/etc/group", delmem_fn, &d, NULL);
    pthread_mutex_unlock(&ulock);
    return 0;
}
