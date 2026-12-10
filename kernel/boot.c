/*
 * Shield OS - kernel startup and shutdown.
 */
#include "kinternal.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>

kernel_t g_kernel;
static pthread_t flushd;
static int shutting_down = 0;
static pthread_mutex_t sd_lock = PTHREAD_MUTEX_INITIALIZER;

int kexec_spawn(kproc_t *parent, const spawn_opts_t *o);
const void *devfs_table(void);
const void *sysfs_table(void);

void kernel_set_program_resolver(prog_resolver_t r) { g_kernel.resolver = r; }
void kernel_set_program_binder(prog_binder_t b) { g_kernel.binder = b; }
void kernel_set_shutdown_hook(void (*hook)(void)) { g_kernel.shutdown_hook = hook; }

static void load_config(void) {
    char *data, *save = NULL, *ln;
    size_t len;
    g_kernel.pbkdf2_iterations = 100000;
    g_kernel.auth_timeout = 300;
    g_kernel.tmpfs_max = 64ull * 1024 * 1024;
    snprintf(g_kernel.hostname, sizeof g_kernel.hostname, "shield");
    if (host_read_file("/boot/kernel.cfg", &data, &len) == 0) {
        for (ln = strtok_r(data, "\n", &save); ln; ln = strtok_r(NULL, "\n", &save)) {
            char k[64], v[128];
            if (ln[0] == '#' || sscanf(ln, " %63[^= ] = %127s", k, v) != 2) continue;
            if (strcmp(k, "pbkdf2_iterations") == 0) g_kernel.pbkdf2_iterations = (uint32_t)strtoul(v, NULL, 10);
            else if (strcmp(k, "auth_timeout") == 0) g_kernel.auth_timeout = atoi(v);
            else if (strcmp(k, "tmpfs_max_mb") == 0) g_kernel.tmpfs_max = strtoull(v, NULL, 10) * 1024 * 1024;
        }
        free(data);
    }
    if (g_kernel.pbkdf2_iterations < 10000) g_kernel.pbkdf2_iterations = 10000;
    if (host_read_file("/etc/hostname", &data, &len) == 0) {
        char *nl = strchr(data, '\n');
        if (nl) *nl = 0;
        if (*data) snprintf(g_kernel.hostname, sizeof g_kernel.hostname, "%s", data);
        free(data);
    }
}

static void *flush_thread(void *arg) {
    (void)arg;
    while (!g_kernel.halted) {
        int i;
        for (i = 0; i < 20 && !g_kernel.halted; i++) usleep(100000);
        perm_flush();
    }
    return NULL;
}

int kernel_boot(const char *rootfs_dir, const char *data_dir) {
    struct stat st;
    spawn_opts_t o;
    char *argv[] = {(char *)"/sbin/init", NULL};
    int pid;
    prog_resolver_t resolver = g_kernel.resolver;
    prog_binder_t binder = g_kernel.binder;
    void (*hook)(void) = g_kernel.shutdown_hook;
    int gui = g_kernel.gui;

    memset(&g_kernel, 0, sizeof g_kernel);
    g_kernel.resolver = resolver;
    g_kernel.binder = binder;
    g_kernel.shutdown_hook = hook;
    g_kernel.gui = gui;
    g_kernel.boot_mono_ms = mono_ms();
    pthread_mutex_init(&g_kernel.power_lock, NULL);
    pthread_cond_init(&g_kernel.power_cond, NULL);
    if (stat(rootfs_dir, &st) != 0 || !S_ISDIR(st.st_mode)) return -ENOENT;
    {
        void *rp = rootfs_new(rootfs_dir);
        snprintf(g_kernel.root, sizeof g_kernel.root, "%s", (const char *)rp);
        vfs_init();
        load_config();
        klog("%s %s (%s) iniciando", SHIELD_OS_NAME, SHIELD_OS_VERSION, SHIELD_CODENAME);
        klog("nucleo: %s, raiz=%s", SHIELD_KERNEL_NAME, g_kernel.root);
        snprintf(g_kernel.data, sizeof g_kernel.data, "%s", data_dir);
        mkdir(data_dir, 0700);
        csprng_init();
        klog("csprng: semeado (chacha20 drbg)");
        if (perm_init(g_kernel.root) == 0) klog("perm: banco de metadados carregado");
        else klog("perm: AVISO meta.db ausente, usando padroes");
        vfs_mount("/", "rootfs", "shieldos.zip", &rootfs_ops, rp, 0, 0);
    }
    vfs_mount("/proc", "procfs", "proc", &procfs_ops, NULL, MNT_VIRTUAL, 0);
    vfs_mount("/dev", "devfs", "dev", &devfs_ops, (void *)devfs_table(), MNT_VIRTUAL, 0);
    vfs_mount("/sys", "sysfs", "sys", &sysfs_ops, (void *)sysfs_table(), MNT_VIRTUAL, 0);
    vfs_mount("/tmp", "tmpfs", "tmpfs", &tmpfs_ops, tmpfs_new(g_kernel.tmpfs_max, 0, 0, 01777), 0, 0);
    vfs_mount("/run", "tmpfs", "tmpfs", &tmpfs_ops, tmpfs_new(16ull * 1024 * 1024, 0, 0, 0755), 0, 0);
    proc_init();
    console_init();
    pthread_create(&flushd, NULL, flush_thread, NULL);
    klog("seguranca: jaula de caminhos, auditoria, firewall e assinaturas ed25519 ativos");
    audit_log("boot", "version=%s", SHIELD_OS_VERSION);

    if (!g_kernel.resolver) {
        klog("ERRO: nenhum userland registrado");
        return -ENOEXEC;
    }
    memset(&o, 0, sizeof o);
    o.path = "/sbin/init";
    o.argc = 1;
    o.argv = argv;
    o.fd_in = o.fd_out = o.fd_err = -1;
    o.pgid = 0;
    o.uid = -1;
    pid = kexec_spawn(NULL, &o);
    if (pid < 0) {
        klog("ERRO: nao foi possivel iniciar /sbin/init (%d)", pid);
        return pid;
    }
    klog("init iniciado com pid %d", pid);
    return 0;
}

static void *shutdown_thread(void *arg) {
    int mode = (int)(intptr_t)arg, i;
    kproc_t *self;
    klog("desligando (%s)", mode == K_POWER_REBOOT ? "reiniciar" : "desligar");
    self = proc_adopt("shutdown");
    audit_log("shutdown", "mode=%s", mode == K_POWER_REBOOT ? "reboot" : "halt");
    if (g_kernel.shutdown_hook) g_kernel.shutdown_hook();
    proc_release(self);

    g_kernel.power_state = mode;
    console_wake();
    proc_kill_all(K_SIGTERM);
    for (i = 0; i < 30 && proc_count() > 0; i++) usleep(100000);
    if (proc_count() > 0) {
        klog("forcando encerramento de %d processo(s)", proc_count());
        proc_kill_all(K_SIGKILL);
        for (i = 0; i < 20 && proc_count() > 0; i++) usleep(100000);
    }
    keyring_wipe_all();
    perm_flush();
    vfs_unmount_all();
    klog("sistema parado");

    pthread_mutex_lock(&g_kernel.power_lock);
    g_kernel.halted = 1;
    pthread_cond_broadcast(&g_kernel.power_cond);
    pthread_mutex_unlock(&g_kernel.power_lock);
    hal_power_event(mode);
    return NULL;
}

void kernel_shutdown(int mode) {
    pthread_t th;
    pthread_mutex_lock(&sd_lock);
    if (shutting_down) {
        pthread_mutex_unlock(&sd_lock);
        return;
    }
    shutting_down = 1;
    pthread_mutex_unlock(&sd_lock);
    if (mode != K_POWER_REBOOT) mode = K_POWER_HALT;
    pthread_create(&th, NULL, shutdown_thread, (void *)(intptr_t)mode);
    pthread_detach(th);
}

void kernel_on_init_exit(int code) {
    klog("init terminou (codigo %d)", code);
    kernel_shutdown(code == 2 ? K_POWER_REBOOT : K_POWER_HALT);
}

int kernel_wait(void) {
    pthread_mutex_lock(&g_kernel.power_lock);
    while (!g_kernel.halted) pthread_cond_wait(&g_kernel.power_cond, &g_kernel.power_lock);
    pthread_mutex_unlock(&g_kernel.power_lock);
    return g_kernel.power_state;
}
