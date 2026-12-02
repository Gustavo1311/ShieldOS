// Shield OS - versao host: roda o mesmo nucleo e userland do app num terminal Linux.
// Uso: shieldos-host [--zip shieldos.zip] [--data diretorio] [--reset]
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <pthread.h>
#include <termios.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include "zipfile.h"

extern "C" {
#include "shield/kernel.h"
#include "shield/syscall.h"
}

extern "C" {
char g_host_data_dir[4096];
int g_host_raw_tty = 0;
}

static struct termios saved_tio;
static bool tio_saved = false;

static void restore_tty() {
    if (tio_saved) tcsetattr(0, TCSANOW, &saved_tio);
}

static void *input_thread(void *) {
    char buf[256];
    for (;;) {
        ssize_t n = read(0, buf, sizeof buf);
        if (n <= 0) break;
        console_input(buf, (size_t)n);
    }
    console_hangup();
    return nullptr;
}

static void mkdirs(const std::string &p) {
    std::string cur;
    for (size_t i = 0; i < p.size(); i++) {
        cur += p[i];
        if (p[i] == '/' && i) mkdir(cur.c_str(), 0700);
    }
    mkdir(p.c_str(), 0700);
}

static bool extract(const std::string &zip, const std::string &dest) {
    std::vector<ZipEntry> entries;
    std::string err;
    if (!zip_read(zip, entries, err)) {
        fprintf(stderr, "shieldos-host: %s\n", err.c_str());
        return false;
    }
    mkdirs(dest);
    for (auto &e : entries) {
        if (e.name.find("..") != std::string::npos || e.name[0] == '/') {
            fprintf(stderr, "shieldos-host: entrada suspeita ignorada: %s\n", e.name.c_str());
            continue;
        }
        std::string p = dest + "/" + e.name;
        if (e.dir) {
            mkdirs(p);
            continue;
        }
        mkdirs(p.substr(0, p.rfind('/')));
        FILE *f = fopen(p.c_str(), "wb");
        if (!f) return false;
        fwrite(e.data.data(), 1, e.data.size(), f);
        fclose(f);
        chmod(p.c_str(), 0600);
    }
    return true;
}

int main(int argc, char **argv) {
    std::string zip = "shieldos.zip", data = "shield-data";
    bool reset = false;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--zip") && i + 1 < argc) zip = argv[++i];
        else if (!strcmp(argv[i], "--data") && i + 1 < argc) data = argv[++i];
        else if (!strcmp(argv[i], "--reset")) reset = true;
        else {
            fprintf(stderr, "uso: %s [--zip shieldos.zip] [--data dir] [--reset]\n", argv[0]);
            return 2;
        }
    }
    std::string rootfs = data + "/rootfs", priv = data + "/private";
    struct stat st;
    if (reset) {
        std::string cmd = "rm -rf '" + data + "'";
        if (system(cmd.c_str()) != 0) return 1;
    }
    if (stat((rootfs + "/etc/os-release").c_str(), &st) != 0) {
        fprintf(stderr, "Instalando Shield OS a partir de %s ...\n", zip.c_str());
        if (!extract(zip, rootfs)) return 1;
    }
    mkdirs(priv);
    snprintf(g_host_data_dir, sizeof g_host_data_dir, "%s", priv.c_str());

    if (isatty(0)) {
        struct termios t;
        tcgetattr(0, &saved_tio);
        tio_saved = true;
        t = saved_tio;
        t.c_lflag &= ~(ICANON | ECHO | ISIG | IEXTEN);
        t.c_iflag &= ~(IXON | ICRNL);
        t.c_cc[VMIN] = 1;
        t.c_cc[VTIME] = 0;
        tcsetattr(0, TCSANOW, &t);
        atexit(restore_tty);
        struct winsize ws;
        if (ioctl(1, TIOCGWINSZ, &ws) == 0) console_set_size(ws.ws_col, ws.ws_row);
    }

    userland_init();
    int r = kernel_boot(rootfs.c_str(), priv.c_str());
    if (r < 0) {
        fprintf(stderr, "shieldos-host: falha no boot (%d)\n", r);
        return 1;
    }
    pthread_t th;
    pthread_create(&th, nullptr, input_thread, nullptr);
    pthread_detach(th);
    int mode = kernel_wait();
    restore_tty();
    if (mode == K_POWER_REBOOT && isatty(0)) {
        fprintf(stderr, "\nReiniciando...\n");
        execv("/proc/self/exe", argv);
    }
    fprintf(stderr, "\nShield OS desligado.\n");
    return 0;
}
