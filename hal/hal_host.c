/*
 * Shield OS - HAL for the host version (Linux terminal), used in tests.
 * There are no sensors here; the battery is read from /sys of the host if there is one.
 */
#include <dlfcn.h>
#include "shield/hal.h"
#include "shield/kernel.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <signal.h>
#include <sys/socket.h>
#include <netdb.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <sys/wait.h>

extern char g_host_data_dir[];
extern int g_host_raw_tty;

void hal_console_output(int tty, const char *data, size_t n) {
    size_t i, start = 0;
    if (!g_host_raw_tty) {
        ssize_t r = write(1, data, n);
        (void)r;
        return;
    }
    /* raw terminal: turns \n into \r\n */
    for (i = 0; i < n; i++) {
        if (data[i] == '\n') {
            ssize_t r = write(1, data + start, i - start);
            r = write(1, "\r\n", 2);
            (void)r;
            start = i + 1;
        }
    }
    if (start < n) {
        ssize_t r = write(1, data + start, n - start);
        (void)r;
    }
}

static int read_int(const char *path, int *out) {
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    if (fscanf(f, "%d", out) != 1) {
        fclose(f);
        return -1;
    }
    fclose(f);
    return 0;
}

int hal_battery(int *level, int *charging, float *temp_c) {
    int cap = 100, t = 250;
    char st[32] = "Full";
    FILE *f;
    read_int("/sys/class/power_supply/battery/capacity", &cap);
    read_int("/sys/class/power_supply/battery/temp", &t);
    f = fopen("/sys/class/power_supply/battery/status", "r");
    if (f) {
        if (!fgets(st, sizeof st, f)) st[0] = 0;
        fclose(f);
    }
    *level = cap;
    *charging = strncmp(st, "Charging", 8) == 0;
    *temp_c = (float)t / 10.0f;
    return 0;
}

int hal_sensor(int type, float v[3]) {
    (void)type;
    (void)v;
    return -ENODEV;
}

int hal_location(double *lat, double *lon, double *acc) {
    (void)lat; (void)lon; (void)acc;
    return -ENODEV;
}

int hal_vibrate(int ms) {
    (void)ms;
    return 0;
}

int hal_device_info(char *buf, size_t n) {
    struct utsname u;
    if (uname(&u) != 0) return -1;
    snprintf(buf, n, "model=host-%s\nmanufacturer=generic\nplatform=%s %s\nabi=%s\n", u.machine, u.sysname, u.release, u.machine);
    return 0;
}

int hal_usb_devices(char *buf, size_t n) {
    /* fixed devices, so the tests see something */
    snprintf(buf, n, "046d:c52b\tkeyboard\tLogitech\tUSB Receiver\n0781:5583\tstorage\tSanDisk\tUltra Fit\n");
    return 0;
}

int hal_random(uint8_t *buf, size_t n) {
    int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    ssize_t r;
    if (fd < 0) return -1;
    r = read(fd, buf, n);
    close(fd);
    return r == (ssize_t)n ? 0 : -1;
}

int hal_net_fetch(const char *url, char **out, size_t *len) {
    (void)url; (void)out; (void)len;
    return -ENOSYS;
}

static int slurp(const char *path, char **out, size_t *len) {
    FILE *f = fopen(path, "rb");
    long n;
    if (!f) return -ENOENT;
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    rewind(f);
    *out = (char *)malloc((size_t)n + 1);
    *len = fread(*out, 1, (size_t)n, f);
    (*out)[*len] = 0;
    fclose(f);
    return 0;
}

static int spill(const char *path, const char *data, size_t n) {
    FILE *f = fopen(path, "wb");
    if (!f) return -EIO;
    fwrite(data, 1, n, f);
    return fclose(f) ? -EIO : 0;
}

/* on the host the "release page" is a folder */
int hal_pkg_fetch(const char *name, int build, void (*progress)(long done, long total), char **out, size_t *len) {
    char path[4200];
    int r;
    snprintf(path, sizeof path, "%s/packages/%s.%s", g_host_data_dir, name, build ? "spi" : "idx");
    r = slurp(path, out, len);
    if (r == 0 && progress) {
        progress((long)*len / 2, (long)*len);
        progress((long)*len, (long)*len);
    }
    return r;
}

int hal_app_key(char hex[65]) {
    char path[4200], *d;
    size_t n;
    int r;
    snprintf(path, sizeof path, "%s/appkey", g_host_data_dir);
    if ((r = slurp(path, &d, &n)) < 0) return r;
    snprintf(hex, 65, "%.64s", d);
    free(d);
    return 0;
}

/* on the host the library is written next to the data and opened by the dynamic loader */
int hal_native_load(const char *name, const char *sha, const void *data, size_t n, void **sym) {
    char path[4200], part[4300];
    FILE *f;
    void *h;
    (void)name;
    snprintf(path, sizeof path, "%s/native-%s.so", g_host_data_dir, sha);
    if (access(path, R_OK) != 0) {
        snprintf(part, sizeof part, "%s.part", path);
        if (!(f = fopen(part, "wb"))) return -errno;
        if (fwrite(data, 1, n, f) != n) {
            fclose(f);
            return -EIO;
        }
        fclose(f);
        if (rename(part, path) != 0) return -errno;
    }
    h = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (!h) {
        fprintf(stderr, "hal: %s\n", dlerror());
        return -ENOEXEC;
    }
    *sym = dlsym(h, "shield_program");
    return *sym ? 0 : -ENOEXEC;
}

/* on the host a site is a folder in <data>/net; a file that starts with "redirect " sends to another address */
int hal_tor_start(const char *lib, size_t n, int (*step)(long done, long total)) {
    (void)lib;
    (void)n;
    return step(100, 100) ? 9050 : -EINTR;
}

void hal_tor_stop(void) {}

/* on the host the torrc is a file of the test folder, so the tests can see what Tor would read */
int hal_tor_config(const char *text) {
    char path[600];
    snprintf(path, sizeof path, "%s/torrc", g_host_data_dir);
    FILE *f = fopen(path, "w");
    if (!f) return -errno;
    fputs(text, f);
    return fclose(f) == 0 ? 0 : -EIO;
}

/* on the host: plain TCP, for the tests against a local server (no TLS, no Tor) */
int hal_conn_open(const char *host, int port, int tls, int socks, const char *isolation, int *fd) {
    struct addrinfo hints, *res = NULL, *a;
    char ps[16];
    int s = -1, r;
    (void)socks;
    (void)isolation;
    if (tls) return -EPROTONOSUPPORT;
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    snprintf(ps, sizeof ps, "%d", port);
    if ((r = getaddrinfo(host, ps, &hints, &res)) != 0) return -ENOENT;
    for (a = res; a; a = a->ai_next) {
        s = socket(a->ai_family, a->ai_socktype | SOCK_CLOEXEC, a->ai_protocol);
        if (s < 0) continue;
        if (connect(s, a->ai_addr, a->ai_addrlen) == 0) break;
        close(s);
        s = -1;
    }
    freeaddrinfo(res);
    if (s < 0) return -ECONNREFUSED;
    *fd = s;
    return 0;
}

int hal_download(const char *url, int fd, int tor, int (*step)(long done, long total), char *reply, size_t n) {
    char path[4400], *d;
    size_t len;
    (void)tor;
    snprintf(path, sizeof path, "%s/net/%s", g_host_data_dir, strstr(url, "://") + 3);
    if (slurp(path, &d, &len) < 0) snprintf(reply, n, "http 404");
    else {
        if (len > 9 && memcmp(d, "redirect ", 9) == 0) snprintf(reply, n, "%.*s", (int)len, d);
        else if (!step((long)len / 2, (long)len)) snprintf(reply, n, "cancelled");
        else if (pwrite(fd, d, len, 0) != (ssize_t)len || ftruncate(fd, (off_t)len) != 0) snprintf(reply, n, "disk");
        else {
            step((long)len, (long)len);
            snprintf(reply, n, "ok");
        }
        free(d);
    }
    close(fd);
    return 0;
}

/* on the host tools are .jar files run by the installed Java */
int hal_tool_run(const char *dex, size_t n, const char *req, size_t rn, char **out, size_t *len) {
    char jar[4200], in[4200], res[4200], cmd[16000];
    snprintf(jar, sizeof jar, "%s/tool.jar", g_host_data_dir);
    snprintf(in, sizeof in, "%s/tool.in", g_host_data_dir);
    snprintf(res, sizeof res, "%s/tool.out", g_host_data_dir);
    if (spill(jar, dex, n) < 0 || spill(in, req, rn) < 0) return -EIO;
    snprintf(cmd, sizeof cmd, "java -cp '%s' Main < '%s' > '%s'", jar, in, res);
    if (system(cmd) != 0) return -EIO;
    return slurp(res, out, len);
}

/* on the host a program is a .jar run by the installed Java, connected in the same way */
int hal_java_start(const char *code, size_t n, int *sock) {
    static int next = 0;
    char jar[4200];
    int s[2], pid;
    snprintf(jar, sizeof jar, "%s/program-%d.jar", g_host_data_dir, __sync_fetch_and_add(&next, 1));
    if (spill(jar, code, n) < 0 || socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, s) < 0) return -EIO;
    pid = fork();
    if (pid == 0) {
        dup2(s[1], 0);
        dup2(s[1], 1);
        execlp("java", "java", "-XX:TieredStopAtLevel=1", "-cp", jar, "shield.Start", (char *)NULL);
        _exit(127);
    }
    close(s[1]);
    if (pid < 0) {
        close(s[0]);
        return -EAGAIN;
    }
    *sock = s[0];
    return pid;
}

void hal_java_stop(int id) {
    kill(id, SIGKILL);
    waitpid(id, NULL, 0);
}

int hal_open_window(const char *path) {
    (void)path;
    return -ENODEV;
}

/* on the host the "Keystore" is a 0600 file outside the rootfs */
int hal_device_secret(uint8_t out[32]) {
    char path[4096];
    int fd;
    snprintf(path, sizeof path, "%s/device.secret", g_host_data_dir);
    fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd >= 0) {
        ssize_t r = read(fd, out, 32);
        close(fd);
        if (r == 32) return 0;
    }
    if (hal_random(out, 32) < 0) return -1;
    fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) return -1;
    if (write(fd, out, 32) != 32) {
        close(fd);
        return -1;
    }
    close(fd);
    return 0;
}

void hal_power_event(int state) {
    (void)state;
}

/* real drives: the host has none; a file <data>/usb-sda.img plays a pen drive in the tests */
static int raw_open_now;

static int raw_image(char *path, size_t n, struct stat *st) {
    snprintf(path, n, "%s/usb-sda.img", g_host_data_dir);
    return stat(path, st) == 0 && S_ISREG(st->st_mode) ? 0 : -1;
}

int hal_raw_list(char *buf, size_t n) {
    char path[4096];
    struct stat st;
    if (raw_image(path, sizeof path, &st) < 0) {
        raw_open_now = 0;
        if (n) buf[0] = 0;
        return 0;
    }
    if (raw_open_now) snprintf(buf, n, "sda\t0781:5583\tSanDisk Ultra Fit\t%llu\t512\t1\n", (unsigned long long)(st.st_size / 512));
    else snprintf(buf, n, "sda\t0781:5583\tSanDisk Ultra Fit\t0\t0\t0\n");
    return 0;
}

int hal_raw_open(const char *name, uint64_t *sectors, uint32_t *ssize) {
    char path[4096];
    struct stat st;
    if (strcmp(name, "sda") != 0 || raw_image(path, sizeof path, &st) < 0) return -ENODEV;
    raw_open_now = 1;
    *sectors = (uint64_t)st.st_size / 512;
    *ssize = 512;
    return 0;
}

int hal_raw_io(const char *name, int write_, uint64_t lba, uint32_t count, void *buf) {
    char path[4096];
    struct stat st;
    ssize_t r;
    int fd;
    if (strcmp(name, "sda") != 0 || !raw_open_now || raw_image(path, sizeof path, &st) < 0) return -ENODEV;
    if ((lba + count) * 512 > (uint64_t)st.st_size) return -EINVAL;
    fd = open(path, (write_ ? O_RDWR : O_RDONLY) | O_CLOEXEC);
    if (fd < 0) return -errno;
    r = write_ ? pwrite(fd, buf, (size_t)count * 512, (off_t)(lba * 512)) : pread(fd, buf, (size_t)count * 512, (off_t)(lba * 512));
    close(fd);
    return r == (ssize_t)count * 512 ? 0 : -EIO;
}

int hal_raw_close(const char *name) {
    if (strcmp(name, "sda") != 0) return -ENODEV;
    raw_open_now = 0;
    return 0;
}
