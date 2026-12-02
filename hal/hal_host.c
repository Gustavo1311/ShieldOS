/*
 * Shield OS - HAL para a versao host (terminal Linux), usada em testes.
 * Os sensores nao existem aqui; bateria e lida do /sys do hospedeiro se houver.
 */
#include "shield/hal.h"
#include "shield/kernel.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <sys/stat.h>
#include <sys/utsname.h>

extern char g_host_data_dir[];
extern int g_host_raw_tty;

void hal_console_output(const char *data, size_t n) {
    size_t i, start = 0;
    if (!g_host_raw_tty) {
        ssize_t r = write(1, data, n);
        (void)r;
        return;
    }
    /* terminal em modo cru: converte \n em \r\n */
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

/* no host o "Keystore" e um arquivo 0600 fora do rootfs */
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
