/* Shield OS - internal kernel structures (not exposed to the userland). */
#ifndef SHIELD_KINTERNAL_H
#define SHIELD_KINTERNAL_H

#include <pthread.h>
#include <time.h>
#include <stdint.h>
#include "shield/syscall.h"
#include "shield/kernel.h"
#include "shield/hal.h"
#include "shield/crypto.h"

#define KPATH SHIELD_PATH_MAX
#define MAX_PROCS 128
#define MAX_FDS 32
#define MAX_MOUNTS 32
#define MAX_ENV 128
#define MAX_GROUPS 16

typedef struct mount mount_t;
typedef struct kfile kfile_t;
typedef struct kpipe kpipe_t;

typedef int (*readdir_cb)(void *ctx, const char *name, int type);

typedef struct fs_ops {
    int (*open)(mount_t *m, const char *rel, int flags, uint32_t mode, kfile_t *f);
    ssize_t (*read)(kfile_t *f, void *buf, size_t n);
    ssize_t (*write)(kfile_t *f, const void *buf, size_t n);
    int (*close)(kfile_t *f);
    int64_t (*lseek)(kfile_t *f, int64_t off, int whence);
    int (*stat)(mount_t *m, const char *rel, kstat_t *st);
    int (*readdir)(mount_t *m, const char *rel, readdir_cb cb, void *ctx);
    int (*mkdir)(mount_t *m, const char *rel, uint32_t mode, uint32_t uid, uint32_t gid);
    int (*unlink)(mount_t *m, const char *rel);
    int (*rmdir)(mount_t *m, const char *rel);
    int (*rename)(mount_t *m, const char *from, const char *to);
    int (*truncate)(mount_t *m, const char *rel, uint64_t len);
    int (*setattr)(mount_t *m, const char *rel, int64_t uid, int64_t gid, int64_t mode);
    int (*usage)(mount_t *m, uint64_t *total, uint64_t *used);
    void (*unmount)(mount_t *m);
} fs_ops_t;

#define MNT_RDONLY  1
#define MNT_VIRTUAL 2

struct mount {
    int used;
    char path[KPATH];
    char fstype[16];
    char source[64];
    int flags;
    uint32_t owner_uid;
    const fs_ops_t *ops;
    void *priv;
};

enum { KF_FILE = 1, KF_PIPE, KF_CONSOLE };

struct kfile {
    int kind;
    int flags;
    int refs;
    mount_t *mnt;
    char path[KPATH];
    void *priv;
    intptr_t hfd;
    int64_t pos;
    char *buf;
    size_t buflen;
    kpipe_t *pipe;
    int pipe_write;
    int tty;               /* console (tab of the Terminal) */
    const void *dev;
    pthread_mutex_t lock;
};

typedef struct kproc {
    int used;
    int pid, ppid, pgid;
    uint32_t uid, gid;
    uint32_t groups[MAX_GROUPS];
    int ngroups;
    char cwd[KPATH];
    char name[64];
    char cmdline[256];
    char pkg[64];          /* capability label (package that owns the program) */
    char exe[KPATH];       /* file this process was started from */
    kfile_t *fds[MAX_FDS];
    char *env[MAX_ENV];
    uint32_t umask;
    int tty;               /* console this process belongs to */
    uint32_t caller;       /* who started it (see /sbin/spi-user) */
    int confined;          /* program made by someone (Java) and everything it starts */
    volatile uint32_t pending;  /* pending signals (bitmask) */
    uint32_t ignored;
    int killed;
    int exit_code;
    char state;            /* R, S, Z */
    int reaped_by_init;
    int adopted;           /* outside thread (graphical session, shutdown) */
    prog_main_t entry;
    int argc;
    char **argv;
    uint32_t auth_uid;     /* recently authenticated user (sudo/su) */
    int64_t auth_time;
    int64_t start_time;
} kproc_t;

typedef struct {
    char root[KPATH];
    char data[KPATH];
    int64_t boot_mono_ms;
    volatile int power_state;  /* 0 running */
    pthread_mutex_t power_lock;
    pthread_cond_t power_cond;
    int halted;
    int gui;               /* graphical interface: init does not open the text login */
    prog_resolver_t resolver;
    prog_binder_t binder;
    void (*shutdown_hook)(void);
    /* settings from /boot/kernel.cfg */
    uint32_t pbkdf2_iterations;
    int auth_timeout;
    uint64_t tmpfs_max;
    char hostname[64];
} kernel_t;

extern kernel_t g_kernel;

/* native.c: "#!shield-native library program" (a signed library of a package); -errno */
int native_program(const char *spec, prog_main_t *entry);

/* klog.c */
void klog(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
size_t klog_dump(char *buf, size_t n);
int64_t mono_ms(void);

/* perm.c - permission metadata of the rootfs */
int perm_init(const char *root);
int perm_get(const char *path, uint32_t *uid, uint32_t *gid, uint32_t *mode);
void perm_set(const char *path, uint32_t uid, uint32_t gid, uint32_t mode);
void perm_remove(const char *path);
void perm_rename(const char *from, const char *to);
void perm_drop(const char *prefix);
void perm_flush(void);

/* vfs.c */
void vfs_init(void);
int vfs_normalize(const char *cwd, const char *path, char *out);
mount_t *vfs_mount(const char *path, const char *fstype, const char *source, const fs_ops_t *ops, void *priv, int flags, uint32_t owner);
int vfs_umount(const char *path, int force);
mount_t *vfs_lookup(const char *abs, const char **rel);
int vfs_stat(const char *abs, kstat_t *st);
int vfs_mounts(mount_info_t *out, int max);
void vfs_unmount_all(void);
kfile_t *kfile_new(int kind);
void kfile_ref(kfile_t *f);
void kfile_unref(kfile_t *f);
int vfs_read_all(const char *abs, char **out, size_t *len); /* without checking permissions (kernel use) */

/* backends */
extern const fs_ops_t rootfs_ops;
extern const fs_ops_t partfs_ops;
void *partfs_new(mount_t *root, const char *rel, uint64_t quota, int fat, uint32_t owner);
int partfs_busy(mount_t *m);
int partfs_holds(mount_t *m, const char *rel);
int partfs_wipe(mount_t *root, const char *rel);
int devfs_set_blk(const char *list);
extern const fs_ops_t tmpfs_ops;
/* fs_fat.c - FAT16/FAT32 of the real drives */
extern const fs_ops_t fatfs_ops;
void *fatfs_new(const char *dev, uint64_t base, uint64_t sectors, uint32_t uid, uint32_t gid, int *err);
int fatfs_busy(mount_t *m);
extern const fs_ops_t procfs_ops;
extern const fs_ops_t devfs_ops;
extern const fs_ops_t sysfs_ops;
void *rootfs_new(const char *host_root);
void *tmpfs_new(uint64_t limit, uint32_t uid, uint32_t gid, uint32_t mode);
ssize_t vbuf_read(kfile_t *f, void *buf, size_t n);
int vbuf_set(kfile_t *f, const char *data, size_t len);

/* proc.c */
void proc_init(void);
kproc_t *proc_current(void);
kproc_t *proc_self(void);  /* current one or the kernel process */
int proc_spawn(kproc_t *parent, const spawn_opts_t *o, prog_main_t entry, int argc, char **argv, const char *label);
int proc_wait(int pid, int *status, int nohang);
int proc_kill(int pid, int sig, int force);
int proc_kill_group(int pgid, int sig);
int proc_interrupted(void);
int proc_list(proc_info_t *out, int max);
int proc_exists(int pid);
int proc_get_info(int pid, proc_info_t *out);
int proc_count(void);
void proc_kill_all(int sig);
int fd_install(kproc_t *p, kfile_t *f);
kfile_t *fd_get(kproc_t *p, int fd);
kproc_t *proc_adopt(const char *name);
void proc_release(kproc_t *p);
kproc_t *proc_adopt_user(const char *name, uint32_t uid);
void proc_set_current(kproc_t *p);
const char *env_get(kproc_t *p, const char *name);
int env_set(kproc_t *p, const char *name, const char *value);
int env_unset(kproc_t *p, const char *name);

/* pipe.c */
int pipe_create(kfile_t **r, kfile_t **w);
ssize_t pipe_read(kfile_t *f, void *buf, size_t n);
ssize_t pipe_write(kfile_t *f, const void *buf, size_t n);
void pipe_close(kfile_t *f);

/* console.c */
void console_init(void);
void console_reset(int tty);
int console_get_fg(int tty);
void console_set_fg(int tty, int pgid);
ssize_t console_read(int tty, void *buf, size_t n);
ssize_t console_write(int tty, const void *buf, size_t n);
int console_ioctl(int tty, int req, void *arg);
void console_wake(void);

/* user.c */
int user_by_name(const char *name, kpasswd_t *out);
int user_by_uid(uint32_t uid, kpasswd_t *out);
int user_groups(const char *name, uint32_t primary, uint32_t *out, int max);
int user_in_group(const char *name, const char *group);
int user_verify(const char *name, const char *password);
int user_set_password(const char *name, const char *password);
int user_get_hash(const char *name, char *out, size_t n);
int user_set_hash(const char *name, const char *hash);
int user_add(const char *name, const char *password, int wheel);
int user_data_dirs(const char *name);
int user_del(const char *name);

/* security.c */
void audit_log(const char *event, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
int security_pkg_owner(const char *path, char *pkg, size_t n);
int security_pkg_has_perm(const char *pkg, const char *perm);
int security_privacy_on(const char *key);
int security_check_cap(const char *cap);
int security_net_check(const char *url);
int security_official_check(void);
int security_download_check(const char *url, int tor);
int security_conn_check(const char *host, int tls, int tor);
int security_p2p_check(const char *host);
void net_count(const char *who, long long bytes);
int keyring_set(uint32_t uid, const char *name, const void *data, size_t len);
int keyring_get(uint32_t uid, const char *name, void *out, size_t max);
int keyring_clear(uint32_t uid, const char *name);
void keyring_wipe_all(void);
int security_device_key(uint32_t uid, uint8_t out[32]);
int host_read_file(const char *rel, char **out, size_t *len);
int host_write_file(const char *rel, const char *data, size_t len, int append);

/* csprng.c */
void csprng_init(void);
void csprng_bytes(void *buf, size_t n);

#endif
