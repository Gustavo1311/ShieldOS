/*
 * Shield OS - devfs (/dev) and sysfs (/sys).
 * Each entry is a virtual node tied to a kernel or HAL function.
 * Sensitive devices require a "capability" (location, sensors, vibrator, camera, microphone)
 * and go through the privacy switches.
 */
#include "kinternal.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>

typedef struct vent {
    const char *path;
    int type;
    uint32_t mode;
    int (*gen)(kfile_t *f);                               /* content generated when opened */
    ssize_t (*sread)(kfile_t *f, void *buf, size_t n);    /* continuous reading */
    ssize_t (*swrite)(kfile_t *f, const void *buf, size_t n);
    const char *cap;
    int console;
} vent_t;

/* ---------- generators ---------- */

static int setf(kfile_t *f, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static int setf(kfile_t *f, const char *fmt, ...) {
    char buf[4096];
    va_list ap;
    int n;
    va_start(ap, fmt);
    n = vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (n < 0) n = 0;
    if (n >= (int)sizeof buf) n = (int)sizeof buf - 1;
    return vbuf_set(f, buf, (size_t)n);
}

static ssize_t null_read(kfile_t *f, void *b, size_t n) { (void)f; (void)b; (void)n; return 0; }
static ssize_t null_write(kfile_t *f, const void *b, size_t n) { (void)f; (void)b; return (ssize_t)n; }
static ssize_t zero_read(kfile_t *f, void *b, size_t n) {
    (void)f;
    if (proc_interrupted()) return -EINTR;
    memset(b, 0, n);
    return (ssize_t)n;
}
static ssize_t random_read(kfile_t *f, void *b, size_t n) {
    (void)f;
    if (proc_interrupted()) return -EINTR;
    if (n > 65536) n = 65536;
    csprng_bytes(b, n);
    return (ssize_t)n;
}

static ssize_t vibrator_write(kfile_t *f, const void *b, size_t n) {
    char tmp[32];
    int ms;
    size_t c = n < sizeof tmp - 1 ? n : sizeof tmp - 1;
    (void)f;
    memcpy(tmp, b, c);
    tmp[c] = 0;
    ms = atoi(tmp);
    if (ms <= 0) ms = 200;
    if (ms > 5000) ms = 5000;
    if (hal_vibrate(ms) < 0) return -ENODEV;
    return (ssize_t)n;
}

static int gen_location(kfile_t *f) {
    double lat, lon, acc;
    if (hal_location(&lat, &lon, &acc) < 0) return -ENODEV;
    return setf(f, "%.6f %.6f %.1f\n", lat, lon, acc);
}

static int gen_sensor(kfile_t *f, int type, const char *unit) {
    float v[3];
    if (hal_sensor(type, v) < 0) return -ENODEV;
    if (type == HAL_SENSOR_LIGHT) return setf(f, "%.2f %s\n", v[0], unit);
    return setf(f, "%.4f %.4f %.4f %s\n", v[0], v[1], v[2], unit);
}
static int gen_accel(kfile_t *f) { return gen_sensor(f, HAL_SENSOR_ACCEL, "m/s2"); }
static int gen_gyro(kfile_t *f) { return gen_sensor(f, HAL_SENSOR_GYRO, "rad/s"); }
static int gen_light(kfile_t *f) { return gen_sensor(f, HAL_SENSOR_LIGHT, "lux"); }
static int gen_magnetic(kfile_t *f) { return gen_sensor(f, HAL_SENSOR_MAGNETIC, "uT"); }

static int gen_bat_capacity(kfile_t *f) {
    int level, ch;
    float t;
    if (hal_battery(&level, &ch, &t) < 0) return -ENODEV;
    return setf(f, "%d\n", level);
}
static int gen_bat_status(kfile_t *f) {
    int level, ch;
    float t;
    if (hal_battery(&level, &ch, &t) < 0) return -ENODEV;
    return setf(f, "%s\n", ch ? "Charging" : (level >= 100 ? "Full" : "Discharging"));
}
static int gen_bat_temp(kfile_t *f) {
    int level, ch;
    float t;
    if (hal_battery(&level, &ch, &t) < 0) return -ENODEV;
    return setf(f, "%.1f\n", t);
}
static int gen_model(kfile_t *f) {
    char buf[2048];
    if (hal_device_info(buf, sizeof buf) < 0) snprintf(buf, sizeof buf, "desconhecido\n");
    return vbuf_set(f, buf, strlen(buf));
}
static int gen_usb(kfile_t *f) {
    char buf[4096];
    if (hal_usb_devices(buf, sizeof buf) < 0) buf[0] = 0;
    return vbuf_set(f, buf, strlen(buf));
}
static int gen_kversion(kfile_t *f) {
    return setf(f, "%s %s (%s)\n", SHIELD_KERNEL_NAME, SHIELD_OS_VERSION, SHIELD_CODENAME);
}
static int gen_hostname(kfile_t *f) { return setf(f, "%s\n", g_kernel.hostname); }
static int gen_security(kfile_t *f) {
    return setf(f,
                "path_jail=on\nperm_db=on\naudit=on\nfirewall=on\npackage_signatures=ed25519\n"
                "vault=chacha20-poly1305\npassword_hash=pbkdf2-sha256:%u\nauth_timeout=%d\n",
                g_kernel.pbkdf2_iterations, g_kernel.auth_timeout);
}
static int gen_privacy(kfile_t *f) {
    static const char *keys[] = {"location", "camera", "microphone", "sensors", "net", "vibrator"};
    char buf[256];
    size_t i, n = 0;
    for (i = 0; i < sizeof keys / sizeof *keys; i++)
        n += (size_t)snprintf(buf + n, sizeof buf - n, "%s=%s\n", keys[i], security_privacy_on(keys[i]) ? "on" : "off");
    return vbuf_set(f, buf, n);
}

static const vent_t dev_table[] = {
    {"/null", KT_CHR, 0666, NULL, null_read, null_write, NULL, 0},
    {"/zero", KT_CHR, 0666, NULL, zero_read, null_write, NULL, 0},
    {"/random", KT_CHR, 0444, NULL, random_read, NULL, NULL, 0},
    {"/urandom", KT_CHR, 0444, NULL, random_read, NULL, NULL, 0},
    {"/tty", KT_CHR, 0666, NULL, NULL, NULL, NULL, 1},
    {"/console", KT_CHR, 0620, NULL, NULL, NULL, NULL, 1},
    {"/vibrator", KT_CHR, 0222, NULL, NULL, vibrator_write, "vibrator", 0},
    {"/location", KT_CHR, 0444, gen_location, NULL, NULL, "location", 0},
    /* image and sound come from Android; opening here checks the switches and records the use */
    {"/camera", KT_CHR, 0444, NULL, null_read, NULL, "camera", 0},
    {"/microphone", KT_CHR, 0444, NULL, null_read, NULL, "microphone", 0},
    {"/sensors/accel", KT_CHR, 0444, gen_accel, NULL, NULL, "sensors", 0},
    {"/sensors/gyro", KT_CHR, 0444, gen_gyro, NULL, NULL, "sensors", 0},
    {"/sensors/light", KT_CHR, 0444, gen_light, NULL, NULL, "sensors", 0},
    {"/sensors/magnetic", KT_CHR, 0444, gen_magnetic, NULL, NULL, "sensors", 0},
    {NULL, 0, 0, NULL, NULL, NULL, NULL, 0},
};

static const vent_t sys_table[] = {
    {"/class/power_supply/battery/capacity", KT_REG, 0444, gen_bat_capacity, NULL, NULL, NULL, 0},
    {"/class/power_supply/battery/status", KT_REG, 0444, gen_bat_status, NULL, NULL, NULL, 0},
    {"/class/power_supply/battery/temp", KT_REG, 0444, gen_bat_temp, NULL, NULL, NULL, 0},
    {"/devices/model", KT_REG, 0444, gen_model, NULL, NULL, NULL, 0},
    {"/bus/usb/devices", KT_REG, 0444, gen_usb, NULL, NULL, NULL, 0},
    {"/kernel/version", KT_REG, 0444, gen_kversion, NULL, NULL, NULL, 0},
    {"/kernel/hostname", KT_REG, 0444, gen_hostname, NULL, NULL, NULL, 0},
    {"/kernel/security", KT_REG, 0444, gen_security, NULL, NULL, NULL, 0},
    {"/kernel/privacy", KT_REG, 0444, gen_privacy, NULL, NULL, NULL, 0},
    {NULL, 0, 0, NULL, NULL, NULL, NULL, 0},
};

/* ---------- block devices of the virtual disks ----------
 * The list comes from the disk tool (sys_blkdevs) after every change and at boot. They exist so that lsblk,
 * mount and ls see /dev/vda, /dev/vda1...; the data is reached by mounting, never by reading the device.
 */
#define MAX_BLK 64
static char blk_names[MAX_BLK][24];
static int nblk;
static pthread_mutex_t blk_lock = PTHREAD_MUTEX_INITIALIZER;

static ssize_t blk_read(kfile_t *f, void *buf, size_t n) { (void)f; (void)buf; (void)n; return 0; }
static const vent_t blk_vent = {"/blk", KT_BLK, 0660, NULL, blk_read, NULL, NULL, 0};

int devfs_set_blk(const char *list) {
    int n = 0;
    const char *p = list;
    pthread_mutex_lock(&blk_lock);
    while (*p && n < MAX_BLK) {
        const char *end = p;
        size_t l = 0;
        while (*end && *end != '\n') end++;
        while (p + l < end && p[l] != ' ' && p[l] != '\t') l++;
        if (l > 0 && l < sizeof blk_names[0] && !memchr(p, '/', l)) {
            memcpy(blk_names[n], p, l);
            blk_names[n][l] = 0;
            n++;
        }
        p = *end ? end + 1 : end;
    }
    nblk = n;
    pthread_mutex_unlock(&blk_lock);
    return 0;
}

static int is_blk(const vent_t *tab, const char *rel) {
    int i, found = 0;
    if (tab != dev_table || rel[0] != '/') return 0;
    pthread_mutex_lock(&blk_lock);
    for (i = 0; i < nblk; i++)
        if (strcmp(blk_names[i], rel + 1) == 0) found = 1;
    pthread_mutex_unlock(&blk_lock);
    return found;
}

/* ---------- generic operations ---------- */

static const vent_t *vfind(const vent_t *tab, const char *rel) {
    int i;
    for (i = 0; tab[i].path; i++)
        if (strcmp(tab[i].path, rel) == 0) return &tab[i];
    return NULL;
}

static int is_vdir(const vent_t *tab, const char *rel) {
    size_t l = strlen(rel);
    int i;
    if (strcmp(rel, "/") == 0) return 1;
    for (i = 0; tab[i].path; i++)
        if (strncmp(tab[i].path, rel, l) == 0 && tab[i].path[l] == '/') return 1;
    return 0;
}

static int v_open(mount_t *m, const char *rel, int flags, uint32_t mode, kfile_t *f) {
    const vent_t *tab = (const vent_t *)m->priv;
    const vent_t *e = vfind(tab, rel);
    int r;
    (void)mode;
    if (!e && is_blk(tab, rel)) {
        if (proc_self()->uid != 0) return -EACCES;
        f->dev = &blk_vent;
        return 0;
    }
    if (!e) return is_vdir(tab, rel) ? -EISDIR : (flags & K_O_CREAT ? -EACCES : -ENOENT);
    if (e->cap) {
        r = security_check_cap(e->cap);
        if (r < 0) return r;
    }
    if (e->console) {
        f->kind = KF_CONSOLE;
        f->tty = proc_self()->tty;
        return 0;
    }
    f->dev = e;
    if (e->gen && (flags & K_O_ACCMODE) != K_O_WRONLY) {
        r = e->gen(f);
        if (r < 0) return r;
    }
    return 0;
}

static ssize_t v_read(kfile_t *f, void *buf, size_t n) {
    const vent_t *e = (const vent_t *)f->dev;
    if (!e) return -EBADF;
    if (e->sread) return e->sread(f, buf, n);
    if (e->gen) return vbuf_read(f, buf, n);
    return -EINVAL;
}

static ssize_t v_write(kfile_t *f, const void *buf, size_t n) {
    const vent_t *e = (const vent_t *)f->dev;
    if (!e || !e->swrite) return -EACCES;
    return e->swrite(f, buf, n);
}

static int v_close(kfile_t *f) { (void)f; return 0; }

static int v_stat(mount_t *m, const char *rel, kstat_t *st) {
    const vent_t *tab = (const vent_t *)m->priv;
    const vent_t *e = vfind(tab, rel);
    memset(st, 0, sizeof *st);
    st->mtime = (int64_t)time(NULL);
    if (e) {
        st->type = e->type;
        st->mode = e->mode;
        return 0;
    }
    if (is_blk(tab, rel)) {
        st->type = KT_BLK;
        st->mode = 0660;
        return 0;
    }
    if (is_vdir(tab, rel)) {
        st->type = KT_DIR;
        st->mode = 0755;
        st->size = 4096;
        return 0;
    }
    return -ENOENT;
}

static int v_readdir(mount_t *m, const char *rel, readdir_cb cb, void *ctx) {
    const vent_t *tab = (const vent_t *)m->priv;
    char seen[64][64];
    int nseen = 0, i, j;
    size_t l = strcmp(rel, "/") == 0 ? 0 : strlen(rel);
    if (!is_vdir(tab, rel)) return -ENOTDIR;
    for (i = 0; tab[i].path; i++) {
        const char *p = tab[i].path, *rest, *slash;
        char name[64];
        int type, dup = 0;
        if (l && (strncmp(p, rel, l) != 0 || p[l] != '/')) continue;
        rest = p + l + 1;
        slash = strchr(rest, '/');
        if (slash) {
            size_t nl = (size_t)(slash - rest);
            if (nl >= sizeof name) nl = sizeof name - 1;
            memcpy(name, rest, nl);
            name[nl] = 0;
            type = KT_DIR;
        } else {
            snprintf(name, sizeof name, "%s", rest);
            type = tab[i].type;
        }
        for (j = 0; j < nseen; j++)
            if (strcmp(seen[j], name) == 0) dup = 1;
        if (dup || nseen >= 64) continue;
        snprintf(seen[nseen++], 64, "%s", name);
        if (cb(ctx, name, type)) return 0;
    }
    if (tab == dev_table && l == 0) {
        char names[MAX_BLK][24];
        int k;
        pthread_mutex_lock(&blk_lock);
        k = nblk;
        memcpy(names, blk_names, sizeof names);
        pthread_mutex_unlock(&blk_lock);
        for (i = 0; i < k; i++)
            if (cb(ctx, names[i], KT_BLK)) break;
    }
    return 0;
}

static int v_eperm(void) { return -EPERM; }
static int v_mkdir(mount_t *m, const char *r, uint32_t mo, uint32_t u, uint32_t g) { (void)m; (void)r; (void)mo; (void)u; (void)g; return v_eperm(); }
static int v_unlink(mount_t *m, const char *r) { (void)m; (void)r; return v_eperm(); }
static int v_rename(mount_t *m, const char *a, const char *b) { (void)m; (void)a; (void)b; return v_eperm(); }
static int v_truncate(mount_t *m, const char *r, uint64_t l) { (void)m; (void)r; (void)l; return 0; }
static int v_setattr(mount_t *m, const char *r, int64_t u, int64_t g, int64_t mo) { (void)m; (void)r; (void)u; (void)g; (void)mo; return v_eperm(); }

const fs_ops_t devfs_ops = {
    .open = v_open, .read = v_read, .write = v_write, .close = v_close,
    .stat = v_stat, .readdir = v_readdir, .mkdir = v_mkdir, .unlink = v_unlink, .rmdir = v_unlink,
    .rename = v_rename, .truncate = v_truncate, .setattr = v_setattr,
};
const fs_ops_t sysfs_ops = {
    .open = v_open, .read = v_read, .write = v_write, .close = v_close,
    .stat = v_stat, .readdir = v_readdir, .mkdir = v_mkdir, .unlink = v_unlink, .rmdir = v_unlink,
    .rename = v_rename, .truncate = v_truncate, .setattr = v_setattr,
};

const void *devfs_table(void) { return dev_table; }
const void *sysfs_table(void) { return sys_table; }
