/* Shield OS - procfs (/proc): informacoes do nucleo e dos processos, geradas na hora. */
#include "kinternal.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

static const char *pfiles[] = {"version", "uptime", "meminfo", "cpuinfo", "mounts", "dmesg", "loadavg", "self", NULL};

static int parse_pid(const char *s, const char **rest) {
    int pid = 0;
    if (strncmp(s, "self", 4) == 0 && (s[4] == 0 || s[4] == '/')) {
        *rest = s + 4;
        return proc_self()->pid;
    }
    if (!isdigit((unsigned char)*s)) return -1;
    while (isdigit((unsigned char)*s)) pid = pid * 10 + (*s++ - '0');
    if (*s && *s != '/') return -1;
    *rest = s;
    return pid;
}

static int host_file(const char *path, char *buf, size_t n) {
    FILE *f = fopen(path, "r");
    size_t r;
    if (!f) return -1;
    r = fread(buf, 1, n - 1, f);
    buf[r] = 0;
    fclose(f);
    return (int)r;
}

static int gen(kfile_t *f, const char *rel) {
    char *buf = (char *)malloc(65536);
    size_t n = 0, cap = 65536;
    int r = 0;
    const char *rest;
    int pid;
    buf[0] = 0;
    if (strcmp(rel, "/version") == 0) {
        n = (size_t)snprintf(buf, cap, "%s version %s (%s) - %s %s\n", SHIELD_KERNEL_NAME, SHIELD_OS_VERSION,
                             SHIELD_CODENAME, SHIELD_OS_NAME, "userspace kernel, Android HAL");
    } else if (strcmp(rel, "/uptime") == 0) {
        int64_t up = mono_ms() - g_kernel.boot_mono_ms;
        n = (size_t)snprintf(buf, cap, "%lld.%02lld\n", (long long)(up / 1000), (long long)(up % 1000 / 10));
    } else if (strcmp(rel, "/meminfo") == 0) {
        if (host_file("/proc/meminfo", buf, cap) < 0) n = (size_t)snprintf(buf, cap, "MemTotal: 0 kB\n");
        else n = strlen(buf);
    } else if (strcmp(rel, "/loadavg") == 0) {
        if (host_file("/proc/loadavg", buf, cap) < 0) n = (size_t)snprintf(buf, cap, "0.00 0.00 0.00\n");
        else n = strlen(buf);
        n += (size_t)snprintf(buf + n, cap - n, "processos_shield: %d\n", proc_count());
    } else if (strcmp(rel, "/cpuinfo") == 0) {
        char info[2048];
        n = (size_t)snprintf(buf, cap, "# dispositivo\n");
        if (hal_device_info(info, sizeof info) == 0) n += (size_t)snprintf(buf + n, cap - n, "%s", info);
        n += (size_t)snprintf(buf + n, cap - n, "\n# processador\n");
        if (host_file("/proc/cpuinfo", buf + n, cap - n) > 0) n = strlen(buf);
    } else if (strcmp(rel, "/mounts") == 0) {
        mount_info_t mi[MAX_MOUNTS];
        int i, cnt = vfs_mounts(mi, MAX_MOUNTS);
        for (i = 0; i < cnt; i++)
            n += (size_t)snprintf(buf + n, cap - n, "%s %s %s %s\n", mi[i].source, mi[i].path, mi[i].fstype,
                                  mi[i].flags & MNT_RDONLY ? "ro" : "rw");
    } else if (strcmp(rel, "/dmesg") == 0) {
        n = klog_dump(buf, cap - 1);
        buf[n] = 0;
    } else if ((pid = parse_pid(rel + 1, &rest)) > 0) {
        proc_info_t pi;
        if (proc_get_info(pid, &pi) < 0) r = -ENOENT;
        else if (strcmp(rest, "/status") == 0) {
            n = (size_t)snprintf(buf, cap, "Name:\t%s\nState:\t%c\nPid:\t%d\nPPid:\t%d\nPgid:\t%d\nUid:\t%u\nPkg:\t%s\n",
                                 pi.name, pi.state, pi.pid, pi.ppid, pi.pgid, pi.uid, pi.pkg[0] ? pi.pkg : "-");
        } else if (strcmp(rest, "/cmdline") == 0) {
            n = (size_t)snprintf(buf, cap, "%s\n", pi.cmdline);
        } else r = -ENOENT;
    } else {
        r = -ENOENT;
    }
    if (r == 0) r = vbuf_set(f, buf, n);
    free(buf);
    return r;
}

static int p_open(mount_t *m, const char *rel, int flags, uint32_t mode, kfile_t *f) {
    (void)m; (void)mode;
    if ((flags & K_O_ACCMODE) != K_O_RDONLY) return -EACCES;
    return gen(f, rel);
}

static ssize_t p_read(kfile_t *f, void *buf, size_t n) { return vbuf_read(f, buf, n); }
static ssize_t p_write(kfile_t *f, const void *buf, size_t n) { (void)f; (void)buf; (void)n; return -EACCES; }
static int p_close(kfile_t *f) { (void)f; return 0; }

static int p_stat(mount_t *m, const char *rel, kstat_t *st) {
    const char *rest;
    int pid, i;
    (void)m;
    memset(st, 0, sizeof *st);
    st->mtime = (int64_t)time(NULL);
    st->mode = 0444;
    st->type = KT_REG;
    if (strcmp(rel, "/") == 0) { st->type = KT_DIR; st->mode = 0555; return 0; }
    for (i = 0; pfiles[i]; i++) {
        if (strcmp(rel + 1, pfiles[i]) == 0 && strcmp(pfiles[i], "self") != 0) return 0;
    }
    pid = parse_pid(rel + 1, &rest);
    if (pid > 0 && proc_exists(pid)) {
        proc_info_t pi;
        proc_get_info(pid, &pi);
        st->uid = pi.uid;
        if (!*rest) { st->type = KT_DIR; st->mode = 0555; return 0; }
        if (strcmp(rest, "/status") == 0 || strcmp(rest, "/cmdline") == 0) return 0;
    }
    return -ENOENT;
}

static int p_readdir(mount_t *m, const char *rel, readdir_cb cb, void *ctx) {
    (void)m;
    if (strcmp(rel, "/") == 0) {
        proc_info_t pl[MAX_PROCS];
        int i, cnt;
        for (i = 0; pfiles[i]; i++)
            if (cb(ctx, pfiles[i], strcmp(pfiles[i], "self") == 0 ? KT_DIR : KT_REG)) return 0;
        cnt = proc_list(pl, MAX_PROCS);
        for (i = 0; i < cnt; i++) {
            char name[16];
            snprintf(name, sizeof name, "%d", pl[i].pid);
            if (cb(ctx, name, KT_DIR)) return 0;
        }
        return 0;
    }
    {
        const char *rest;
        int pid = parse_pid(rel + 1, &rest);
        if (pid > 0 && !*rest && proc_exists(pid)) {
            if (cb(ctx, "status", KT_REG)) return 0;
            cb(ctx, "cmdline", KT_REG);
            return 0;
        }
    }
    return -ENOTDIR;
}

static int p_eperm(void) { return -EPERM; }
static int p_mkdir(mount_t *m, const char *r, uint32_t mo, uint32_t u, uint32_t g) { (void)m; (void)r; (void)mo; (void)u; (void)g; return p_eperm(); }
static int p_unlink(mount_t *m, const char *r) { (void)m; (void)r; return p_eperm(); }
static int p_rename(mount_t *m, const char *a, const char *b) { (void)m; (void)a; (void)b; return p_eperm(); }
static int p_truncate(mount_t *m, const char *r, uint64_t l) { (void)m; (void)r; (void)l; return p_eperm(); }
static int p_setattr(mount_t *m, const char *r, int64_t u, int64_t g, int64_t mo) { (void)m; (void)r; (void)u; (void)g; (void)mo; return p_eperm(); }

const fs_ops_t procfs_ops = {
    .open = p_open, .read = p_read, .write = p_write, .close = p_close,
    .stat = p_stat, .readdir = p_readdir, .mkdir = p_mkdir, .unlink = p_unlink, .rmdir = p_unlink,
    .rename = p_rename, .truncate = p_truncate, .setattr = p_setattr,
};
