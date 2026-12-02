/*
 * Shield OS - console (TTY) com disciplina de linha.
 * O frontend (TerminalView no Android, terminal no host) entrega bytes crus;
 * o nucleo faz eco, edicao de linha (backspace, Ctrl+U), Ctrl+C (SIGINT para
 * o grupo em primeiro plano) e Ctrl+D (fim de arquivo).
 */
#include "kinternal.h"
#include <string.h>
#include <stdlib.h>

#define IQ_SIZE 65536

static char iq[IQ_SIZE];          /* fila de entrada crua */
static size_t iq_len = 0;
static char line[4096];           /* linha em edicao (modo canonico) */
static size_t line_len = 0;
static char ready[8192];          /* linhas completas prontas para leitura */
static size_t ready_len = 0;
static int echo_on = 1, raw_mode = 0, hung_up = 0;
static int cols = 80, rows = 24;
static int esc_state = 0;
static pthread_mutex_t clock_ = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t ccond = PTHREAD_COND_INITIALIZER;
static pthread_mutex_t out_lock = PTHREAD_MUTEX_INITIALIZER;

void console_init(void) {
    iq_len = 0;
    line_len = 0;
    ready_len = 0;
    echo_on = 1;
    raw_mode = 0;
}

void console_wake(void) {
    pthread_mutex_lock(&clock_);
    pthread_cond_broadcast(&ccond);
    pthread_mutex_unlock(&clock_);
}

ssize_t console_write(const void *buf, size_t n) {
    pthread_mutex_lock(&out_lock);
    hal_console_output((const char *)buf, n);
    pthread_mutex_unlock(&out_lock);
    return (ssize_t)n;
}

static void echo(const char *s, size_t n) {
    if (echo_on) console_write(s, n);
}

void console_input(const char *data, size_t n) {
    size_t i;
    int sigint = 0;
    pthread_mutex_lock(&clock_);
    for (i = 0; i < n; i++) {
        char c = data[i];
        if (c == 0x03) {
            sigint = 1;
            iq_len = 0;
            if (!raw_mode) {
                line_len = 0;
                continue;
            }
        }
        if (iq_len < IQ_SIZE) iq[iq_len++] = c;
    }
    pthread_cond_broadcast(&ccond);
    pthread_mutex_unlock(&clock_);
    if (sigint) {
        int fg = proc_get_fg();
        if (!raw_mode) console_write("^C\n", 3);
        if (fg > 0) proc_kill_group(fg, K_SIGINT);
    }
}

void console_hangup(void) {
    pthread_mutex_lock(&clock_);
    hung_up = 1;
    pthread_cond_broadcast(&ccond);
    pthread_mutex_unlock(&clock_);
}

void console_set_size(int c, int r) {
    if (c > 0) cols = c;
    if (r > 0) rows = r;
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

static char iq_pop(void) {
    char c = iq[0];
    memmove(iq, iq + 1, --iq_len);
    return c;
}

static ssize_t take_ready(void *buf, size_t n) {
    size_t take = ready_len < n ? ready_len : n;
    memcpy(buf, ready, take);
    memmove(ready, ready + take, ready_len - take);
    ready_len -= take;
    return (ssize_t)take;
}

static void push_ready(const char *s, size_t n) {
    if (ready_len + n > sizeof ready) n = sizeof ready - ready_len;
    memcpy(ready + ready_len, s, n);
    ready_len += n;
}

static void erase_char(void) {
    do { line_len--; } while (line_len > 0 && ((unsigned char)line[line_len] & 0xc0) == 0x80);
}

/* aplica a disciplina de linha; retorna 1 se uma linha ficou pronta, 2 se fim de arquivo */
static int process_canonical(void) {
    while (iq_len > 0) {
        char c = iq_pop();
        if (esc_state) {
            /* engole sequencias ESC [ ... final (setas etc.) */
            if (esc_state == 1) esc_state = (c == '[' || c == 'O') ? 2 : 0;
            else if (c >= 0x40 && c <= 0x7e) esc_state = 0;
            continue;
        }
        if (c == 0x1b) { esc_state = 1; continue; }
        if (c == '\r' || c == '\n') {
            if (c == '\r' && iq_len > 0 && iq[0] == '\n') iq_pop();
            if (line_len < sizeof line) line[line_len++] = '\n';
            push_ready(line, line_len);
            line_len = 0;
            pthread_mutex_unlock(&clock_);
            echo("\n", 1);
            pthread_mutex_lock(&clock_);
            return 1;
        }
        if (c == 0x7f || c == 0x08) {
            if (line_len > 0) {
                erase_char();
                pthread_mutex_unlock(&clock_);
                echo("\b \b", 3);
                pthread_mutex_lock(&clock_);
            }
            continue;
        }
        if (c == 0x15) {
            while (line_len > 0) {
                erase_char();
                pthread_mutex_unlock(&clock_);
                echo("\b \b", 3);
                pthread_mutex_lock(&clock_);
            }
            continue;
        }
        if (c == 0x04) {
            if (line_len == 0) return 2;
            push_ready(line, line_len);
            line_len = 0;
            return 1;
        }
        if ((unsigned char)c < 0x20 && c != '\t') continue;
        if (line_len < sizeof line - 2) {
            line[line_len++] = c;
            pthread_mutex_unlock(&clock_);
            echo(&c, 1);
            pthread_mutex_lock(&clock_);
        }
    }
    return 0;
}

ssize_t console_read(void *buf, size_t n) {
    pthread_mutex_lock(&clock_);
    for (;;) {
        if (proc_interrupted()) {
            pthread_mutex_unlock(&clock_);
            return -EINTR;
        }
        if (ready_len > 0) {
            ssize_t r = take_ready(buf, n);
            pthread_mutex_unlock(&clock_);
            return r;
        }
        if (raw_mode) {
            if (iq_len > 0) {
                size_t take = iq_len < n ? iq_len : n;
                memcpy(buf, iq, take);
                memmove(iq, iq + take, iq_len - take);
                iq_len -= take;
                pthread_mutex_unlock(&clock_);
                return (ssize_t)take;
            }
        } else {
            int r = process_canonical();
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

int console_ioctl(int req, void *arg) {
    switch (req) {
    case K_IOC_ECHO:
        echo_on = arg ? *(int *)arg : 1;
        return 0;
    case K_IOC_RAW:
        pthread_mutex_lock(&clock_);
        raw_mode = arg ? *(int *)arg : 0;
        if (raw_mode && (line_len > 0 || ready_len > 0)) {
            /* devolve o que estava pendente (linhas prontas + linha em edicao) para a fila crua */
            size_t extra = ready_len + line_len;
            if (iq_len + extra <= IQ_SIZE) {
                memmove(iq + extra, iq, iq_len);
                memcpy(iq, ready, ready_len);
                memcpy(iq + ready_len, line, line_len);
                iq_len += extra;
            }
            ready_len = 0;
            line_len = 0;
        }
        pthread_mutex_unlock(&clock_);
        return 0;
    case K_IOC_WINSZ:
        if (arg) {
            ((int *)arg)[0] = cols;
            ((int *)arg)[1] = rows;
        }
        return 0;
    case K_IOC_ISATTY:
        return 1;
    }
    return -EINVAL;
}
