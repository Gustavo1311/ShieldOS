/*
 * Shield OS - console (TTY) with line discipline.
 * The frontend (TerminalView on Android, terminal on the host) delivers raw bytes;
 * the kernel does the echo, line editing (backspace, Ctrl+U), Ctrl+C (SIGINT to
 * the foreground group) and Ctrl+D (end of file).
 */
#include "kinternal.h"
#include "shield/crypto.h"
#include <string.h>
#include <stdlib.h>

#define IQ_SIZE 65536

/* each tab of the Terminal has its own console */
typedef struct {
    char iq[IQ_SIZE];             /* raw input queue */
    size_t iq_len;
    char line[4096];              /* line being edited (canonical mode) */
    size_t line_len;
    char ready[8192];             /* complete lines ready to be read */
    size_t ready_len;
    int no_echo, raw_mode, cols, rows, esc_state;
    int fg;                       /* foreground process group */
} ktty_t;

static ktty_t ttys[KTTYS];
static int hung_up = 0;
static pthread_mutex_t clock_ = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t ccond = PTHREAD_COND_INITIALIZER;
static pthread_mutex_t out_lock = PTHREAD_MUTEX_INITIALIZER;

static void reset_locked(ktty_t *t) {
    t->iq_len = t->line_len = t->ready_len = 0;
    t->no_echo = t->raw_mode = t->esc_state = t->fg = 0;
    secure_zero(t->iq, sizeof t->iq);
    secure_zero(t->line, sizeof t->line);
    secure_zero(t->ready, sizeof t->ready);
}

void console_reset(int n) {
    pthread_mutex_lock(&clock_);
    reset_locked(&ttys[n]);
    pthread_mutex_unlock(&clock_);
}

void console_init(void) {
    int i;
    for (i = 0; i < KTTYS; i++) console_reset(i);
}

int console_get_fg(int n) { return ttys[n].fg; }
void console_set_fg(int n, int pgid) { ttys[n].fg = pgid; }

void console_wake(void) {
    pthread_mutex_lock(&clock_);
    pthread_cond_broadcast(&ccond);
    pthread_mutex_unlock(&clock_);
}

ssize_t console_write(int tty, const void *buf, size_t n) {
    pthread_mutex_lock(&out_lock);
    hal_console_output(tty, (const char *)buf, n);
    pthread_mutex_unlock(&out_lock);
    return (ssize_t)n;
}

static void echo(ktty_t *t, const char *s, size_t n) {
    if (!t->no_echo) console_write((int)(t - ttys), s, n);
}

void console_input(const char *data, size_t n) { tty_input(0, data, n); }
void console_set_size(int c, int r) { tty_set_size(0, c, r); }

void tty_input(int tty, const char *data, size_t n) {
    ktty_t *t;
    size_t i;
    int sigint = 0;
    if (tty < 0 || tty >= KTTYS) return;
    t = &ttys[tty];
    pthread_mutex_lock(&clock_);
    for (i = 0; i < n; i++) {
        char c = data[i];
        if (c == 0x03) {
            sigint = 1;
            t->iq_len = 0;
            if (!t->raw_mode) {
                t->line_len = 0;
                continue;
            }
        }
        if (t->iq_len < IQ_SIZE) t->iq[t->iq_len++] = c;
    }
    pthread_cond_broadcast(&ccond);
    pthread_mutex_unlock(&clock_);
    if (sigint) {
        int fg = t->fg;
        if (!t->raw_mode) console_write(tty, "^C\n", 3);
        if (fg > 0) proc_kill_group(fg, K_SIGINT);
    }
}

void console_hangup(void) {
    pthread_mutex_lock(&clock_);
    hung_up = 1;
    pthread_cond_broadcast(&ccond);
    pthread_mutex_unlock(&clock_);
}

void tty_set_size(int tty, int c, int r) {
    if (tty < 0 || tty >= KTTYS) return;
    if (c > 0) ttys[tty].cols = c;
    if (r > 0) ttys[tty].rows = r;
}

static void wait_input(void) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_nsec += 100 * 1000000L;
    if (ts.tv_nsec >= 1000000000L) {
        ts.tv_sec++;
        ts.tv_nsec -= 1000000000L;
    }
    pthread_cond_timedwait(&ccond, &clock_, &ts);
}

static char iq_pop(ktty_t *t) {
    char c = t->iq[0];
    memmove(t->iq, t->iq + 1, --t->iq_len);
    return c;
}

static ssize_t take_ready(ktty_t *t, void *buf, size_t n) {
    size_t take = t->ready_len < n ? t->ready_len : n;
    memcpy(buf, t->ready, take);
    memmove(t->ready, t->ready + take, t->ready_len - take);
    t->ready_len -= take;
    return (ssize_t)take;
}

static void push_ready(ktty_t *t, const char *s, size_t n) {
    if (t->ready_len + n > sizeof t->ready) n = sizeof t->ready - t->ready_len;
    memcpy(t->ready + t->ready_len, s, n);
    t->ready_len += n;
}

static void erase_char(ktty_t *t) {
    do { t->line_len--; } while (t->line_len > 0 && ((unsigned char)t->line[t->line_len] & 0xc0) == 0x80);
}

/* applies the line discipline; returns 1 if a line became ready, 2 at end of file */
static int process_canonical(ktty_t *t) {
    while (t->iq_len > 0) {
        char c = iq_pop(t);
        if (t->esc_state) {
            /* swallows ESC [ ... final sequences (arrows etc.) */
            if (t->esc_state == 1) t->esc_state = (c == '[' || c == 'O') ? 2 : 0;
            else if (c >= 0x40 && c <= 0x7e) t->esc_state = 0;
            continue;
        }
        if (c == 0x1b) { t->esc_state = 1; continue; }
        if (c == '\r' || c == '\n') {
            if (c == '\r' && t->iq_len > 0 && t->iq[0] == '\n') iq_pop(t);
            if (t->line_len < sizeof t->line) t->line[t->line_len++] = '\n';
            push_ready(t, t->line, t->line_len);
            t->line_len = 0;
            pthread_mutex_unlock(&clock_);
            echo(t, "\n", 1);
            pthread_mutex_lock(&clock_);
            return 1;
        }
        if (c == 0x7f || c == 0x08) {
            if (t->line_len > 0) {
                erase_char(t);
                pthread_mutex_unlock(&clock_);
                echo(t, "\b \b", 3);
                pthread_mutex_lock(&clock_);
            }
            continue;
        }
        if (c == 0x15) {
            while (t->line_len > 0) {
                erase_char(t);
                pthread_mutex_unlock(&clock_);
                echo(t, "\b \b", 3);
                pthread_mutex_lock(&clock_);
            }
            continue;
        }
        if (c == 0x04) {
            if (t->line_len == 0) return 2;
            push_ready(t, t->line, t->line_len);
            t->line_len = 0;
            return 1;
        }
        if ((unsigned char)c < 0x20 && c != '\t') continue;
        if (t->line_len < sizeof t->line - 2) {
            t->line[t->line_len++] = c;
            pthread_mutex_unlock(&clock_);
            echo(t, &c, 1);
            pthread_mutex_lock(&clock_);
        }
    }
    return 0;
}

ssize_t console_read(int tty, void *buf, size_t n) {
    ktty_t *t = &ttys[tty];
    pthread_mutex_lock(&clock_);
    for (;;) {
        if (proc_interrupted()) {
            pthread_mutex_unlock(&clock_);
            return -EINTR;
        }
        if (t->ready_len > 0) {
            ssize_t r = take_ready(t, buf, n);
            pthread_mutex_unlock(&clock_);
            return r;
        }
        if (t->raw_mode) {
            if (t->iq_len > 0) {
                size_t take = t->iq_len < n ? t->iq_len : n;
                memcpy(buf, t->iq, take);
                memmove(t->iq, t->iq + take, t->iq_len - take);
                t->iq_len -= take;
                pthread_mutex_unlock(&clock_);
                return (ssize_t)take;
            }
        } else {
            int r = process_canonical(t);
            if (r == 1) continue;
            if (r == 2) {
                pthread_mutex_unlock(&clock_);
                return 0;
            }
        }
        if (hung_up || g_kernel.power_state) {
            pthread_mutex_unlock(&clock_);
            return 0;
        }
        wait_input();
    }
}

int console_ioctl(int tty, int req, void *arg) {
    ktty_t *t = &ttys[tty];
    switch (req) {
    case K_IOC_ECHO:
        t->no_echo = arg ? !*(int *)arg : 0;
        return 0;
    case K_IOC_RAW:
        pthread_mutex_lock(&clock_);
        t->raw_mode = arg ? *(int *)arg : 0;
        if (t->raw_mode && (t->line_len > 0 || t->ready_len > 0)) {
            /* gives what was pending (ready lines + line being edited) back to the raw queue */
            size_t extra = t->ready_len + t->line_len;
            if (t->iq_len + extra <= IQ_SIZE) {
                memmove(t->iq + extra, t->iq, t->iq_len);
                memcpy(t->iq, t->ready, t->ready_len);
                memcpy(t->iq + t->ready_len, t->line, t->line_len);
                t->iq_len += extra;
            }
            t->ready_len = 0;
            t->line_len = 0;
        }
        pthread_mutex_unlock(&clock_);
        return 0;
    case K_IOC_WINSZ:
        if (arg) {
            ((int *)arg)[0] = t->cols ? t->cols : 80;
            ((int *)arg)[1] = t->rows ? t->rows : 24;
        }
        return 0;
    case K_IOC_ISATTY:
        return 1;
    }
    return -EINVAL;
}
