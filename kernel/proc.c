/*
 * Shield OS - process management.
 * Each process runs in its own POSIX thread, with PID, credentials,
 * current directory, environment, descriptor table and signals.
 */
#include "kinternal.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static kproc_t procs[MAX_PROCS];
static pthread_mutex_t plock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t pcond = PTHREAD_COND_INITIALIZER;
static int next_pid = 1;
static __thread kproc_t *t_cur = NULL;
static kproc_t kernel_proc;

void kernel_on_init_exit(int code);

void proc_init(void) {
    memset(procs, 0, sizeof procs);
    memset(&kernel_proc, 0, sizeof kernel_proc);
    kernel_proc.used = 1;
    kernel_proc.pid = 0;
    kernel_proc.state = 'R';
    strcpy(kernel_proc.cwd, "/");
    strcpy(kernel_proc.name, "kernel");
    kernel_proc.umask = 022;
    kernel_proc.groups[0] = 0;
    kernel_proc.ngroups = 1;
}

kproc_t *proc_current(void) { return t_cur; }
kproc_t *proc_self(void) { return t_cur ? t_cur : &kernel_proc; }

static kproc_t *find_locked(int pid) {
    int i;
    for (i = 0; i < MAX_PROCS; i++)
        if (procs[i].used && procs[i].pid == pid) return &procs[i];
    return NULL;
}

static void free_slot(kproc_t *p) {
    memset(p, 0, sizeof *p);
}

/* ---------- environment ---------- */

static int env_find(kproc_t *p, const char *name) {
    size_t l = strlen(name);
    int i;
    for (i = 0; i < MAX_ENV; i++)
        if (p->env[i] && strncmp(p->env[i], name, l) == 0 && p->env[i][l] == '=') return i;
    return -1;
}

const char *env_get(kproc_t *p, const char *name) {
    int i = env_find(p, name);
    return i >= 0 ? strchr(p->env[i], '=') + 1 : NULL;
}

int env_set(kproc_t *p, const char *name, const char *value) {
    int i = env_find(p, name);
    size_t l;
    char *s;
    if (!name[0] || strchr(name, '=')) return -EINVAL;
    l = strlen(name) + strlen(value) + 2;
    s = (char *)malloc(l);
    snprintf(s, l, "%s=%s", name, value);
    if (i < 0) {
        for (i = 0; i < MAX_ENV; i++)
            if (!p->env[i]) break;
        if (i == MAX_ENV) { free(s); return -ENOMEM; }
    } else {
        free(p->env[i]);
    }
    p->env[i] = s;
    return 0;
}

int env_unset(kproc_t *p, const char *name) {
    int i = env_find(p, name);
    if (i >= 0) {
        free(p->env[i]);
        p->env[i] = NULL;
    }
    return 0;
}

/* ---------- descriptors ---------- */

int fd_install(kproc_t *p, kfile_t *f) {
    int i;
    for (i = 0; i < MAX_FDS; i++) {
        if (!p->fds[i]) {
            p->fds[i] = f;
            return i;
        }
    }
    return -EMFILE;
}

kfile_t *fd_get(kproc_t *p, int fd) {
    if (fd < 0 || fd >= MAX_FDS) return NULL;
    return p->fds[fd];
}

/* ---------- creation ---------- */

static void *proc_thread(void *arg) {
    kproc_t *p = (kproc_t *)arg;
    int rc;
    int i;
    t_cur = p;
    rc = p->entry(p->argc, p->argv);
    if (p->killed) rc = 128 + K_SIGKILL;

    /* ends: closes descriptors and frees memory */
    for (i = 0; i < MAX_FDS; i++) {
        if (p->fds[i]) {
            kfile_unref(p->fds[i]);
            p->fds[i] = NULL;
        }
    }
    for (i = 0; i < MAX_ENV; i++) {
        free(p->env[i]);
        p->env[i] = NULL;
    }
    for (i = 0; i < p->argc; i++) free(p->argv[i]);
    free(p->argv);
    p->argv = NULL;

    pthread_mutex_lock(&plock);
    {
        int pid = p->pid, j, parent_alive;
        kproc_t *parent = p->ppid > 0 ? find_locked(p->ppid) : NULL;
        parent_alive = parent && parent->state != 'Z';
        /* orphan children are adopted by init */
        for (j = 0; j < MAX_PROCS; j++) {
            if (procs[j].used && procs[j].ppid == pid) {
                if (procs[j].state == 'Z') free_slot(&procs[j]);
                else {
                    procs[j].ppid = 1;
                    procs[j].reaped_by_init = 1;
                }
            }
        }
        p->exit_code = rc;
        p->state = 'Z';
        t_cur = NULL;
        if (pid == 1) {
            free_slot(p);
            pthread_cond_broadcast(&pcond);
            pthread_mutex_unlock(&plock);
            kernel_on_init_exit(rc);
            return NULL;
        }
        if (!parent_alive || p->reaped_by_init) free_slot(p);
        pthread_cond_broadcast(&pcond);
    }
    pthread_mutex_unlock(&plock);
    return NULL;
}

int proc_spawn(kproc_t *parent, const spawn_opts_t *o, prog_main_t entry, int argc, char **argv,
               const char *label) {
    kproc_t *p = NULL;
    int i, pid, tries;
    pthread_t th;
    pthread_attr_t attr;
    size_t cl = 0;
    int hidden = 0;

    pthread_mutex_lock(&plock);
    for (i = 0; i < MAX_PROCS; i++) {
        if (!procs[i].used) {
            p = &procs[i];
            break;
        }
    }
    if (!p) {
        pthread_mutex_unlock(&plock);
        return -EAGAIN;
    }
    for (tries = 0; tries < 100000; tries++) {
        pid = next_pid++;
        if (next_pid > 32767) next_pid = 2;
        if (!find_locked(pid)) break;
    }
    memset(p, 0, sizeof *p);
    p->used = 1;
    p->pid = pid;
    p->state = 'R';
    pthread_mutex_unlock(&plock);

    p->ppid = parent ? parent->pid : 0;
    p->start_time = (int64_t)time(NULL);
    p->entry = entry;
    if (parent) {
        p->uid = parent->uid;
        p->gid = parent->gid;
        memcpy(p->groups, parent->groups, sizeof p->groups);
        p->ngroups = parent->ngroups;
        snprintf(p->cwd, sizeof p->cwd, "%s", parent->cwd);
        p->umask = parent->umask;
        p->tty = parent->tty;
        p->caller = parent->uid;
        p->confined = parent->confined;
        for (i = 0; i < MAX_ENV; i++)
            if (parent->env[i]) p->env[i] = strdup(parent->env[i]);
        p->auth_uid = 0;
    } else {
        strcpy(p->cwd, "/");
        p->umask = 022;
        p->groups[0] = 0;
        p->ngroups = 1;
        env_set(p, "PATH", "/bin:/sbin:/usr/bin:/usr/sbin");
        env_set(p, "HOME", "/root");
        env_set(p, "USER", "root");
        env_set(p, "TERM", "xterm-256color");
    }
    if (o && o->uid >= 0 && (uint32_t)o->uid != p->uid) {
        kpasswd_t pw;
        p->uid = (uint32_t)o->uid;
        if (user_by_uid(p->uid, &pw) == 0) {
            p->gid = pw.gid;
            p->ngroups = user_groups(pw.name, pw.gid, p->groups, MAX_GROUPS);
            env_set(p, "HOME", pw.home);
            env_set(p, "USER", pw.name);
            env_set(p, "LOGNAME", pw.name);
            env_set(p, "SHELL", pw.shell);
        } else {
            p->gid = p->uid;
            p->groups[0] = p->gid;
            p->ngroups = 1;
        }
    }
    if (o && o->path) snprintf(p->exe, sizeof p->exe, "%s", o->path);
    /* a confined program does not borrow the permissions of other packages */
    if (label && *label && !(p->confined && parent->pkg[0])) snprintf(p->pkg, sizeof p->pkg, "%s", label);
    else if (parent) snprintf(p->pkg, sizeof p->pkg, "%s", parent->pkg);

    /* only stdin/stdout/stderr are inherited */
    for (i = 0; i < 3; i++) {
        int src = i;
        kfile_t *f;
        if (o) {
            if (i == 0 && o->fd_in >= 0) src = o->fd_in;
            if (i == 1 && o->fd_out >= 0) src = o->fd_out;
            if (i == 2 && o->fd_err >= 0) src = o->fd_err;
        }
        f = parent ? fd_get(parent, src) : NULL;
        if (f) {
            kfile_ref(f);
            p->fds[i] = f;
        }
    }
    if (!p->fds[0] && !parent) {
        /* root process: connects to the console */
        for (i = 0; i < 3; i++) p->fds[i] = kfile_new(KF_CONSOLE);
        p->fds[0]->flags = K_O_RDWR;
        p->fds[1]->flags = K_O_RDWR;
        p->fds[2]->flags = K_O_RDWR;
    }

    if (!o || o->pgid == 0) p->pgid = pid;
    else if (o->pgid > 0) p->pgid = o->pgid;
    else p->pgid = parent ? parent->pgid : pid;

    p->argc = argc;
    p->argv = (char **)calloc((size_t)argc + 1, sizeof(char *));
    for (i = 0; i < argc; i++) {
        p->argv[i] = strdup(argv[i]);
        if (!hidden && cl < sizeof p->cmdline - 2) {
            const char *h = strstr(argv[i], "hdownload"); /* "ps" does not show what is being downloaded */
            cl += (size_t)snprintf(p->cmdline + cl, sizeof p->cmdline - cl, "%s%.*s", i ? " " : "", h ? (int)(h - argv[i]) + 9 : (int)strlen(argv[i]), argv[i]);
            hidden = h != NULL;
        }
    }
    {
        const char *base = strrchr(argv[0], '/');
        snprintf(p->name, sizeof p->name, "%s", base ? base + 1 : argv[0]);
    }

    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    /* scripts of web pages recurse deep: 8 MB (only reserved: pages come when touched); 32 bits, 2 MB */
    pthread_attr_setstacksize(&attr, sizeof(void *) == 8 ? 8 * 1024 * 1024 : 2 * 1024 * 1024);
    if (pthread_create(&th, &attr, proc_thread, p) != 0) {
        pthread_attr_destroy(&attr);
        for (i = 0; i < MAX_FDS; i++)
            if (p->fds[i]) kfile_unref(p->fds[i]);
        for (i = 0; i < MAX_ENV; i++) free(p->env[i]);
        for (i = 0; i < argc; i++) free(p->argv[i]);
        free(p->argv);
        pthread_mutex_lock(&plock);
        free_slot(p);
        pthread_mutex_unlock(&plock);
        return -EAGAIN;
    }
    pthread_attr_destroy(&attr);
    return pid;
}

int proc_wait(int pid, int *status, int nohang) {
    kproc_t *self = proc_self();
    pthread_mutex_lock(&plock);
    for (;;) {
        int i, found = 0;
        for (i = 0; i < MAX_PROCS; i++) {
            kproc_t *c = &procs[i];
            if (!c->used || c->ppid != self->pid || c == self) continue;
            if (pid > 0 && c->pid != pid) continue;
            found = 1;
            if (c->state == 'Z') {
                int r = c->pid;
                if (status) *status = c->exit_code;
                free_slot(c);
                pthread_mutex_unlock(&plock);
                return r;
            }
        }
        if (!found) {
            pthread_mutex_unlock(&plock);
            return -ECHILD;
        }
        if (nohang) {
            pthread_mutex_unlock(&plock);
            return 0;
        }
        if (proc_interrupted()) {
            pthread_mutex_unlock(&plock);
            return -EINTR;
        }
        {
            struct timespec ts;
            clock_gettime(CLOCK_REALTIME, &ts);
            ts.tv_nsec += 200 * 1000000L;
            if (ts.tv_nsec >= 1000000000L) {
                ts.tv_sec++;
                ts.tv_nsec -= 1000000000L;
            }
            pthread_cond_timedwait(&pcond, &plock, &ts);
        }
    }
}

int proc_kill(int pid, int sig, int force) {
    kproc_t *self = proc_self(), *t;
    if (sig < 1 || sig > 31) return -EINVAL;
    pthread_mutex_lock(&plock);
    t = find_locked(pid);
    if (!t || t->state == 'Z') {
        pthread_mutex_unlock(&plock);
        return -ESRCH;
    }
    if (!force) {
        if (self->uid != 0 && self->uid != t->uid) {
            pthread_mutex_unlock(&plock);
            return -EPERM;
        }
        if (pid == 1 || t->adopted) {
            pthread_mutex_unlock(&plock);
            return -EPERM;
        }
    }
    t->pending |= 1u << sig;
    if (sig == K_SIGKILL) t->killed = 1;
    pthread_cond_broadcast(&pcond);
    pthread_mutex_unlock(&plock);
    console_wake();
    return 0;
}

int proc_kill_group(int pgid, int sig) {
    int i, n = 0;
    if (pgid <= 0) return 0;
    pthread_mutex_lock(&plock);
    for (i = 0; i < MAX_PROCS; i++) {
        if (procs[i].used && procs[i].state != 'Z' && procs[i].pgid == pgid) {
            procs[i].pending |= 1u << sig;
            if (sig == K_SIGKILL) procs[i].killed = 1;
            n++;
        }
    }
    pthread_cond_broadcast(&pcond);
    pthread_mutex_unlock(&plock);
    console_wake();
    return n;
}

void proc_kill_all(int sig) {
    int i;
    pthread_mutex_lock(&plock);
    for (i = 0; i < MAX_PROCS; i++) {
        if (procs[i].used && procs[i].state != 'Z') {
            procs[i].pending |= 1u << sig;
            procs[i].ignored = 0;
            if (sig == K_SIGKILL) procs[i].killed = 1;
        }
    }
    pthread_cond_broadcast(&pcond);
    pthread_mutex_unlock(&plock);
    console_wake();
}

int proc_interrupted(void) {
    kproc_t *p = t_cur;
    if (!p) return 0;
    if (p->killed) return 1;
    return (p->pending & ~p->ignored) != 0;
}

static void fill_info(kproc_t *p, proc_info_t *o) {
    memset(o, 0, sizeof *o);
    o->pid = p->pid;
    o->ppid = p->ppid;
    o->pgid = p->pgid;
    o->uid = p->uid;
    o->state = p->state;
    o->start = p->start_time;
    snprintf(o->name, sizeof o->name, "%s", p->name);
    snprintf(o->cmdline, sizeof o->cmdline, "%s", p->cmdline);
    snprintf(o->pkg, sizeof o->pkg, "%s", p->pkg);
}

int proc_list(proc_info_t *out, int max) {
    int i, n = 0;
    pthread_mutex_lock(&plock);
    for (i = 0; i < MAX_PROCS && n < max; i++)
        if (procs[i].used) fill_info(&procs[i], &out[n++]);
    pthread_mutex_unlock(&plock);
    /* sorts by pid */
    for (i = 1; i < n; i++) {
        proc_info_t k = out[i];
        int j = i - 1;
        while (j >= 0 && out[j].pid > k.pid) {
            out[j + 1] = out[j];
            j--;
        }
        out[j + 1] = k;
    }
    return n;
}

int proc_get_info(int pid, proc_info_t *out) {
    kproc_t *p;
    pthread_mutex_lock(&plock);
    p = find_locked(pid);
    if (p) fill_info(p, out);
    pthread_mutex_unlock(&plock);
    return p ? 0 : -ESRCH;
}

int proc_exists(int pid) {
    int r;
    pthread_mutex_lock(&plock);
    r = find_locked(pid) != NULL;
    pthread_mutex_unlock(&plock);
    return r;
}

int proc_count(void) {
    int i, n = 0;
    pthread_mutex_lock(&plock);
    for (i = 0; i < MAX_PROCS; i++)
        if (procs[i].used && !procs[i].adopted && procs[i].state != 'Z') n++;
    pthread_mutex_unlock(&plock);
    return n;
}

/* registers the current thread as a kernel process with root credentials */
kproc_t *proc_adopt(const char *name) {
    kproc_t *p = NULL;
    int i;
    pthread_mutex_lock(&plock);
    for (i = 0; i < MAX_PROCS; i++) {
        if (!procs[i].used) {
            p = &procs[i];
            break;
        }
    }
    if (p) {
        memset(p, 0, sizeof *p);
        p->used = 1;
        p->pid = next_pid++;
        p->adopted = 1;
        p->ppid = 0;
        p->pgid = p->pid;
        p->state = 'R';
        p->umask = 022;
        p->groups[0] = 0;
        p->ngroups = 1;
        strcpy(p->cwd, "/");
        snprintf(p->name, sizeof p->name, "%s", name);
        snprintf(p->cmdline, sizeof p->cmdline, "[%s]", name);
        p->start_time = (int64_t)time(NULL);
    }
    pthread_mutex_unlock(&plock);
    if (p) {
        env_set(p, "PATH", "/bin:/sbin:/usr/bin:/usr/sbin");
        env_set(p, "HOME", "/root");
        env_set(p, "USER", "root");
        t_cur = p;
    }
    return p;
}

void proc_release(kproc_t *p) {
    int i;
    if (!p) return;
    for (i = 0; i < MAX_FDS; i++)
        if (p->fds[i]) kfile_unref(p->fds[i]);
    for (i = 0; i < MAX_ENV; i++) free(p->env[i]);
    pthread_mutex_lock(&plock);
    free_slot(p);
    pthread_cond_broadcast(&pcond);
    pthread_mutex_unlock(&plock);
    if (t_cur == p) t_cur = NULL;
}

void proc_set_current(kproc_t *p) { t_cur = p; }

/* registers the current thread as a process of a regular user (graphical session) */
kproc_t *proc_adopt_user(const char *name, uint32_t uid) {
    kpasswd_t pw;
    kproc_t *p;
    if (user_by_uid(uid, &pw) < 0) return NULL;
    p = proc_adopt(name);
    if (!p) return NULL;
    env_set(p, "HOME", pw.home);
    env_set(p, "USER", pw.name);
    env_set(p, "LOGNAME", pw.name);
    env_set(p, "SHELL", pw.shell);
    env_set(p, "TERM", "xterm-256color");
    snprintf(p->cwd, sizeof p->cwd, "%s", pw.home);
    p->umask = 077;
    p->ngroups = user_groups(pw.name, pw.gid, p->groups, MAX_GROUPS);
    p->gid = pw.gid;
    p->uid = uid;
    return p;
}
