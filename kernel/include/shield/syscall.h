/*
 * Shield OS - system call interface.
 * Every userland program talks to the kernel only through these functions.
 * Convention: negative return = -errno.
 */
#ifndef SHIELD_SYSCALL_H
#define SHIELD_SYSCALL_H

#include <stddef.h>
#include <stdint.h>
#include <errno.h>
#include <sys/types.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SHIELD_PATH_MAX 1024

/* node types */
#define KT_REG 1
#define KT_DIR 2
#define KT_CHR 3
#define KT_BLK 4

typedef struct {
    int type;
    uint32_t mode;      /* permission bits (07777) */
    uint32_t uid, gid;
    uint64_t size;
    int64_t mtime;
} kstat_t;

typedef struct {
    char name[256];
    int type;
} kdirent_t;

/* open flags */
#define K_O_RDONLY   0x0
#define K_O_WRONLY   0x1
#define K_O_RDWR     0x2
#define K_O_ACCMODE  0x3
#define K_O_CREAT    0x40
#define K_O_EXCL     0x80
#define K_O_TRUNC    0x200
#define K_O_APPEND   0x400

#define K_SEEK_SET 0
#define K_SEEK_CUR 1
#define K_SEEK_END 2

/* signals */
#define K_SIGHUP  1
#define K_SIGINT  2
#define K_SIGKILL 9
#define K_SIGPIPE 13
#define K_SIGTERM 15

/* console ioctl */
#define K_IOC_ECHO   1   /* arg: 0/1 */
#define K_IOC_RAW    2   /* arg: 0/1 (non-canonical mode) */
#define K_IOC_WINSZ  3   /* arg: int[2] {columns, rows} */
#define K_IOC_ISATTY 4

/* power modes */
#define K_POWER_HALT   1
#define K_POWER_REBOOT 2

typedef struct {
    const char *path;   /* path of the program in the VFS */
    int argc;
    char **argv;
    int fd_in, fd_out, fd_err; /* -1 = herda o mesmo numero */
    int pgid;           /* 0 = novo grupo, >0 = entra no grupo, -1 = herda */
    int uid;            /* -1 = mesmo usuario */
} spawn_opts_t;

typedef struct {
    int pid, ppid, pgid;
    uint32_t uid;
    char state;
    char name[64];
    char cmdline[256];
    char pkg[64];
    int64_t start;
} proc_info_t;

typedef struct {
    char path[256];
    char fstype[16];
    char source[64];
    int flags;
    uint64_t total, used;
} mount_info_t;

typedef struct {
    char name[64];
    uint32_t uid, gid;
    char gecos[128];
    char home[256];
    char shell[256];
} kpasswd_t;

/* files */
int sys_open(const char *path, int flags, uint32_t mode);
ssize_t sys_read(int fd, void *buf, size_t n);
ssize_t sys_write(int fd, const void *buf, size_t n);
int sys_close(int fd);
int sys_dup(int fd);
int sys_dup2(int oldfd, int newfd);
int sys_pipe(int fds[2]);
int64_t sys_lseek(int fd, int64_t off, int whence);
int sys_stat(const char *path, kstat_t *st);
int sys_readdir(const char *path, kdirent_t **list, int *count); /* free with sys_freedir */
void sys_freedir(kdirent_t *list);
int sys_mkdir(const char *path, uint32_t mode);
int sys_rmdir(const char *path);
int sys_unlink(const char *path);
int sys_rename(const char *from, const char *to);
int sys_truncate(const char *path, uint64_t len);
int sys_chmod(const char *path, uint32_t mode);
int sys_chown(const char *path, int uid, int gid);
int sys_access(const char *path, int want); /* 4=r 2=w 1=x */
int sys_chdir(const char *path);
int sys_getcwd(char *buf, size_t n);
int sys_realpath(const char *path, char *out, size_t n);
int sys_ioctl(int fd, int req, void *arg);
int sys_umask(int mask); /* returns the previous one; mask<0 only queries */

/* mounting */
int sys_mount(const char *fstype, const char *target, const char *source);
int sys_umount(const char *target);
int sys_getmounts(mount_info_t *out, int max);
/* virtual disks (root only): mounts the data folder of a partition with a size limit; erases it (mkfs);
   names of the block devices in /dev, one "name size" per line */
int sys_mount_part(const char *target, const char *dev, const char *backing, uint64_t size, int fat);
int sys_part_format(const char *backing);
int sys_blkdevs(const char *list);
/* real drives (pen drives, HDs): list for anyone; open, read/write sectors and eject only for root */
/* mounts the FAT16/FAT32 at sectors [start, start+sectors) of a real drive ("sda"), read and written by the
 * kernel itself; files belong to uid. Root only. */
int sys_mount_fat(const char *target, const char *source, const char *drive, uint64_t start, uint64_t sectors, uint32_t uid);
int sys_rawdisk_list(char *buf, size_t n);
int sys_rawdisk_open(const char *name, uint64_t *sectors, uint32_t *ssize);
int sys_rawdisk_io(const char *name, int write, uint64_t lba, uint32_t count, void *buf);
int sys_rawdisk_close(const char *name);
/* local mail: delivers a message to /var/mail/<to> as the kernel (the sender comes from who calls) */
int sys_mail_send(const char *to, const char *data, size_t len);

/* processes */
int sys_spawn(const spawn_opts_t *o);
int sys_waitpid(int pid, int *status, int nohang);
int sys_kill(int pid, int sig);
int sys_getpid(void);
int sys_getppid(void);
uint32_t sys_getuid(void);
uint32_t sys_caller(void); /* user of the process that started this one */
uint32_t sys_getgid(void);
int sys_getgroups(uint32_t *out, int max);
int sys_tcsetpgrp(int pgid);
int sys_tcgetpgrp(void);
int sys_getpgid(void);
int sys_signal_ignore(int sig, int ignore);
int sys_interrupted(void);
int sys_proclist(proc_info_t *out, int max);
void sys_sleep_ms(int ms);

/* environment */
const char *sys_getenv(const char *name);
int sys_setenv(const char *name, const char *value);
int sys_unsetenv(const char *name);
int sys_environ(char ***out); /* copy; free with sys_freeenv */
void sys_freeenv(char **env);

/* users and security */
int sys_getpwnam(const char *name, kpasswd_t *out);
int sys_getpwuid(uint32_t uid, kpasswd_t *out);
int sys_auth(const char *user, const char *password);
int sys_auth_valid(uint32_t uid);
int sys_passwd(const char *user, const char *oldpw, const char *newpw);
int sys_own_hash(char *out, size_t n);
int sys_set_own_hash(const char *hash);
int sys_useradd(const char *name, const char *password, int wheel);
int sys_user_data(const char *name);
int sys_userdel(const char *name);
int sys_in_group(const char *group);
int sys_audit(const char *event, const char *detail);
int sys_device_key(uint8_t out[32]);
int sys_keyring_set(const char *name, const void *data, size_t len);
int sys_keyring_get(int uid, const char *name, void *out, size_t max);
int sys_keyring_clear(const char *name);
int sys_keyring_clear_uid(int uid, const char *name); /* root */
int sys_net_fetch(const char *url, char **out, size_t *len); /* free with free() */
/* official package of a build, or the newest list when build is 0; root only; free() */
/* progress (optional) is called by the calling thread during the download */
int sys_pkg_fetch(const char *name, int build, void (*progress)(long done, long total), char **out, size_t *len);
/* hdownload. step (done, total) is called by the calling thread and cancels when it returns 0 */
int sys_download_check(const char *url, int tor);
int sys_tor_start(const char *lib, size_t n, int (*step)(long done, long total)); /* port; then sys_tor_stop */
void sys_tor_stop(void);
/* the configuration Tor starts with (pontes, país de saída), one option per line; only UseBridges, Bridge (plain,
 * address:port and optional fingerprint), ExitNodes {cc} and StrictNodes are taken. It counts from the next start. */
int sys_tor_config(const char *text);
/* fd: read and write; tor: port of Tor, or 0 to connect directly; reply: see hal/Download.java */
int sys_download(const char *url, int fd, int tor, int (*step)(long done, long total), char *reply, size_t n);
/* connections of the browser (sxweb); same checks as hdownload. tor: port of Tor or 0. Answers a handle.
 * Errors: -EKEYREJECTED bad certificate, -ENOENT unknown site, -ECONNREFUSED, -ETIMEDOUT, -EPROTO plain http not allowed */
int sys_conn_open(const char *host, int port, int tls, int tor, const char *isolation);
int sys_conn_read(int h, void *buf, size_t n, int timeout_ms); /* 0 at the end, -ETIMEDOUT */
int sys_conn_write(int h, const void *buf, size_t n);
int sys_conn_close(int h);

/* Torrent (p2p.c): plain TCP and UDP, always direct, without blocking. Allowed by the permission "net" of the
 * package, the network switch and the firewall ("p2p no" turns it off). Only IPv4.
 * sys_p2p_wait: want/got bits 1 to read, 2 to write (a TCP connection is ready when writable), 4 error. */
int sys_p2p_tcp(const char *host, int port);
int sys_p2p_udp(void);
int sys_p2p_listen(int port);
int sys_p2p_accept(int h, char *from, size_t n);                              /* -EAGAIN when nobody */
int sys_p2p_send(int h, const void *buf, size_t n, const char *host, int port); /* UDP: host and port */
int sys_p2p_recv(int h, void *buf, size_t n, char *from, size_t fn);           /* 0 closed, -EAGAIN */
int sys_p2p_wait(const int *hs, const int *want, int *got, int count, int timeout_ms);
int sys_p2p_port(int h);
int sys_p2p_error(int h);
int sys_p2p_close(int h);
int sys_tool_run(const char *dex, size_t n, const char *req, size_t rn, char **out, size_t *len); /* free() */
/* runs Java code in an isolated Android process; sock is the only thing it has. Then sys_java_stop */
int sys_java_start(const char *code, size_t n, int *sock);
void sys_java_stop(int id);
int sys_app_key(char hex[65]);             /* public key that signs apps and tools, from the APK */
int sys_open_window(const char *path);     /* asks the graphical interface to open a program */
int sys_exe(char *path, size_t n, char *pkg, size_t pn); /* program file and package of this process */
int sys_getrandom(void *buf, size_t n);
/* From here on this process, and all it starts, cannot reach the open vault, the keys of the person
 * or another user. There is no way back. */
void sys_confine(void);
int sys_allowed(const char *permission); /* does the package of this process have it? Programs outside packages do */

/* system */
int sys_reboot(int mode);
int sys_sync(void);
int64_t sys_uptime(void);
int sys_uname(char *buf, size_t n);

#ifdef __cplusplus
}
#endif
#endif
