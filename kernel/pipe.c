/* Shield OS - pipes between processes (circular buffer with blocking). */
#include "kinternal.h"
#include <stdlib.h>
#include <string.h>

#define PIPE_SIZE 65536

struct kpipe {
    char buf[PIPE_SIZE];
    size_t head, len;
    int readers, writers;
    pthread_mutex_t lock;
    pthread_cond_t cond;
};

int pipe_create(kfile_t **r, kfile_t **w) {
    kpipe_t *p = (kpipe_t *)calloc(1, sizeof *p);
    if (!p) return -ENOMEM;
    pthread_mutex_init(&p->lock, NULL);
    pthread_cond_init(&p->cond, NULL);
    p->readers = 1;
    p->writers = 1;
    *r = kfile_new(KF_PIPE);
    *w = kfile_new(KF_PIPE);
    (*r)->pipe = p;
    (*r)->flags = K_O_RDONLY;
    (*w)->pipe = p;
    (*w)->pipe_write = 1;
    (*w)->flags = K_O_WRONLY;
    return 0;
}

static void timed_wait(kpipe_t *p) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_nsec += 100 * 1000000L;
    if (ts.tv_nsec >= 1000000000L) {
        ts.tv_sec++;
        ts.tv_nsec -= 1000000000L;
    }
    pthread_cond_timedwait(&p->cond, &p->lock, &ts);
}

ssize_t pipe_read(kfile_t *f, void *buf, size_t n) {
    kpipe_t *p = f->pipe;
    size_t got = 0;
    pthread_mutex_lock(&p->lock);
    while (p->len == 0) {
        if (p->writers == 0) {
            pthread_mutex_unlock(&p->lock);
            return 0;
        }
        if (proc_interrupted()) {
            pthread_mutex_unlock(&p->lock);
            return -EINTR;
        }
        timed_wait(p);
    }
    while (got < n && p->len > 0) {
        size_t chunk = PIPE_SIZE - p->head;
        if (chunk > p->len) chunk = p->len;
        if (chunk > n - got) chunk = n - got;
        memcpy((char *)buf + got, p->buf + p->head, chunk);
        p->head = (p->head + chunk) % PIPE_SIZE;
        p->len -= chunk;
        got += chunk;
    }
    pthread_cond_broadcast(&p->cond);
    pthread_mutex_unlock(&p->lock);
    return (ssize_t)got;
}

ssize_t pipe_write(kfile_t *f, const void *buf, size_t n) {
    kpipe_t *p = f->pipe;
    size_t done = 0;
    pthread_mutex_lock(&p->lock);
    while (done < n) {
        size_t tail, chunk;
        if (p->readers == 0) {
            pthread_mutex_unlock(&p->lock);
            return done ? (ssize_t)done : -EPIPE;
        }
        if (p->len == PIPE_SIZE) {
            if (proc_interrupted()) {
                pthread_mutex_unlock(&p->lock);
                return done ? (ssize_t)done : -EINTR;
            }
            timed_wait(p);
            continue;
        }
        tail = (p->head + p->len) % PIPE_SIZE;
        chunk = PIPE_SIZE - p->len;
        if (chunk > PIPE_SIZE - tail) chunk = PIPE_SIZE - tail;
        if (chunk > n - done) chunk = n - done;
        memcpy(p->buf + tail, (const char *)buf + done, chunk);
        p->len += chunk;
        done += chunk;
        pthread_cond_broadcast(&p->cond);
    }
    pthread_mutex_unlock(&p->lock);
    return (ssize_t)done;
}

void pipe_close(kfile_t *f) {
    kpipe_t *p = f->pipe;
    int last;
    if (!p) return;
    pthread_mutex_lock(&p->lock);
    if (f->pipe_write) p->writers--;
    else p->readers--;
    last = p->readers == 0 && p->writers == 0;
    pthread_cond_broadcast(&p->cond);
    pthread_mutex_unlock(&p->lock);
    f->pipe = NULL;
    if (last) {
        pthread_mutex_destroy(&p->lock);
        pthread_cond_destroy(&p->cond);
        secure_zero(p->buf, sizeof p->buf);
        free(p);
    }
}
