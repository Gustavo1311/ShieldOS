/* Shield OS - log do nucleo (dmesg) com buffer circular. */
#include "kinternal.h"
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#define KLOG_SIZE 65536

static char ring[KLOG_SIZE];
static size_t ring_len = 0;
static pthread_mutex_t klock = PTHREAD_MUTEX_INITIALIZER;

int64_t mono_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

void klog(const char *fmt, ...) {
    char line[512];
    int n;
    va_list ap;
    int64_t t = mono_ms() - g_kernel.boot_mono_ms;
    n = snprintf(line, sizeof line, "[%5lld.%03lld] ", (long long)(t / 1000), (long long)(t % 1000));
    va_start(ap, fmt);
    n += vsnprintf(line + n, sizeof line - (size_t)n - 2, fmt, ap);
    va_end(ap);
    if (n > (int)sizeof line - 2) n = (int)sizeof line - 2;
    line[n++] = '\n';
    line[n] = 0;

    pthread_mutex_lock(&klock);
    if (ring_len + (size_t)n > KLOG_SIZE) {
        size_t drop = ring_len + (size_t)n - KLOG_SIZE + 4096;
        if (drop > ring_len) drop = ring_len;
        memmove(ring, ring + drop, ring_len - drop);
        ring_len -= drop;
    }
    memcpy(ring + ring_len, line, (size_t)n);
    ring_len += (size_t)n;
    pthread_mutex_unlock(&klock);

    if (g_kernel.root[0]) host_write_file("/var/log/boot.log", line, (size_t)n, 1);
}

size_t klog_dump(char *buf, size_t n) {
    size_t take;
    pthread_mutex_lock(&klock);
    take = ring_len < n ? ring_len : n;
    memcpy(buf, ring + (ring_len - take), take);
    pthread_mutex_unlock(&klock);
    return take;
}
