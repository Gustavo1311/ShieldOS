// Tests the graphical session on the real kernel: identity, passwords, administration, vault and shutdown.
#include "session.h"
#include "zipfile.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cerrno>
#include <string>
#include <thread>
#include <unistd.h>
#include <sys/stat.h>
#include <time.h>

extern "C" {
#include "shield/kernel.h"
#include "shield/session.h"
#include "shield/syscall.h"
char g_host_data_dir[4096];
int g_host_raw_tty = 0;
}

static int failures = 0;
static void check(bool ok, const char *name) {
    fprintf(stderr, "%s %s\n", ok ? "ok    " : "FAILED", name);
    if (!ok) failures++;
}
static std::string out;
static int call(std::vector<std::string> a) {
    out.clear();
    return session_call(a, out);
}

int main(int argc, char **argv) {
    if (argc < 3) return 2;
    std::string dir = argv[2], err, root = dir + "/rootfs";
    if (system(("rm -rf '" + dir + "' && mkdir -p '" + root + "' '" + dir + "/private'").c_str())) return 1;
    std::vector<ZipEntry> ents;
    if (!zip_read(argv[1], ents, err)) return 1;
    for (auto &e : ents) {
        std::string p = root + "/" + e.name;
        if (e.dir) { mkdir(p.c_str(), 0700); continue; }
        FILE *f = fopen(p.c_str(), "wb");
        if (!f) return 1;
        fwrite(e.data.data(), 1, e.data.size(), f);
        fclose(f);
    }
    {
        // safe mode (Shield Boot): init starts the scripts of the system and skips one of a package of outside
        auto put = [&](const std::string &p, const std::string &d, bool add) {
            FILE *f = fopen((root + p).c_str(), add ? "ab" : "wb");
            if (f) fwrite(d.data(), 1, d.size(), f), fclose(f);
        };
        put("/boot/modo", "seguranca\n", false);
        put("/etc/init.d/90-fora", "echo x > /run/fora-rodou\n", false);
        put("/etc/init.d/91-dentro", "echo x > /run/dentro-rodou\n", false);
        put("/var/lib/spi/owners.db", "jogo-de-fora /etc/init.d/90-fora\nshield-base /etc/init.d/91-dentro\n", true);
        // a restore of Shield Backup left Privacidade for the next start: init applies it before boot-complete
        if (system(("mkdir -p '" + root + "/var/lib/shield-backup/pendente'").c_str())) return 1;
        put("/var/lib/shield-backup/pendente/privacy.conf", "# do backup\nlocation=off\nsensors=on\nnet=on\nvibrator=on\n", false);
        put("/var/lib/shield-backup/pendente/conta", "ana\n", false);
    }
    snprintf(g_host_data_dir, sizeof g_host_data_dir, "%s/private", dir.c_str());
    kernel_set_gui(1);
    userland_init();
    if (kernel_boot(root.c_str(), g_host_data_dir) != 0) return 1;
    for (int i = 0; i < 300; i++) {
        call({"state"});
        if (out[0] == '1') break;
        usleep(100000);
    }
    check(out[0] == '1', "full graphical boot, without text login");
    {
        // what the backup left was applied before the start was over (the animation waits for boot-complete)
        std::string conf, left;
        FILE *f = fopen((root + "/etc/shield/privacy.conf").c_str(), "r");
        char b[512] = "";
        if (f) b[fread(b, 1, sizeof b - 1, f)] = 0, fclose(f);
        conf = b;
        struct stat st;
        check(conf.find("# do backup") != std::string::npos && stat((root + "/var/lib/shield-backup/pendente").c_str(), &st) != 0,
              "a restore of the whole phone is applied by init before the start is over");
    }
    check(call({"read", "/etc/passwd"}) == -EACCES, "nothing is accessible without login");
    check(call({"admin", "", "", "whoami"}) == -EACCES, "no administration without login");
    {
        // parts of the system (the lock screen) come out before login, only signed with the key of the APK
        std::string z = argv[1], key;
        FILE *f = fopen((z.substr(0, z.rfind('/')) + "/keys/shield-official.pub").c_str(), "r");
        char k[65] = "";
        if (f && fread(k, 1, 64, f) == 64) key = k;
        if (f) fclose(f);
        check(call({"module", "shield-security", key}) == 0 && out.find("modulo") != std::string::npos && out.find("module=security") != std::string::npos, "lock screen comes out before login");
        check(call({"module", "calculator", key}) == -EPERM, "before login only the parts of the system come out");
        check(call({"module", "shield-security", std::string(64, 'a')}) < 0, "part of the system with another key is refused");
        check(call({"module", "../etc/shadow", key}) < 0, "module only accepts package names");
    }
    {
        // the translations and the icons of the interface come from the system (package shield-base), before login
        check(call({"base", "i18n"}) == 0 && out.find("Configurações\tSettings") != std::string::npos
                  && out.find("Do pacote shield-kernel\t") != std::string::npos, "translations of the system, before login");
        check(call({"base", "icons"}) == 0 && out.find(std::string("folder") + '\0') != std::string::npos
                  && out.find("viewport 24") != std::string::npos && out.find("stroke 2 round round") != std::string::npos,
              "icons of the system, before login");
        check(call({"base", "../etc"}) == -EINVAL, "base only knows translations and icons");
    }
    check(call({"setup", "ana", "segredo1"}) == 0, "creates the first account");
    check(call({"setup", "eva", "segredo2"}) == -EPERM, "a second account cannot be created without login");
    check(call({"login", "ana", "errada"}) < 0, "wrong password refused");
    check(call({"login", "root", "x"}) < 0, "root cannot enter the interface");
    check(call({"login", "ana", "segredo1"}) == 0, "login");
    int other = -1;
    std::thread([&] { std::string o; other = session_call({"read", "/etc/passwd"}, o); }).join();
    check(other == -EACCES, "another thread does not inherit the session");
    check(call({"run", "", "whoami"}) == 0 && out == "ana\n", "programs run as the user");
    check(call({"read", "/etc/shadow"}) == -EACCES, "cannot read /etc/shadow");
    check(call({"ls", "/root"}) == -EACCES, "cannot enter the root folder");
    check(call({"write", "/etc/passwd", "x"}) == -EACCES, "cannot change system files");
    check(call({"write", "/home/ana/a b.txt", "oi"}) == 0 && call({"read", "/home/ana/a b.txt"}) == 0 && out == "oi", "writes and reads in the home folder");
    check(call({"unlock", "errada"}) < 0 && call({"unlock", "segredo1"}) == 0, "unlocking checks the password");
    check(call({"admin", "", "", "whoami"}) == -EACCES, "login and unlocking do not grant administration");
    check(call({"admin", "errada", "", "whoami"}) == -EACCES, "administration with the wrong password fails");
    check(call({"admin", "segredo1", "", "whoami"}) == 0 && out == "root\n", "administration with password");
    check(call({"admin", "", "", "cat", "/run/dentro-rodou"}) == 0 && call({"admin", "", "", "cat", "/run/fora-rodou"}) != 0,
          "safe mode: the scripts of the system start, the one of a package of outside does not");
    check(call({"admin", "", "", "privacy", "location", "on"}) == 0, "changes a privacy switch");
    check(call({"read", "/sys/kernel/privacy"}) == 0 && out.find("location=on") != std::string::npos, "switch applied");
    check(call({"admin", "", "", "useradd", "bia"}) != 0 && call({"admin", "", "segredo3\nsegredo3\n", "useradd", "bia"}) == 0, "password arrives through a pipe");
    check(call({"ls", "/home/bia"}) == -EACCES, "cannot read another person's folder");
    check(call({"run", "cofre-123\ncofre-123\n", "vault", "init"}) == 0, "creates a vault");
    check(call({"run", "errada\n", "vault", "unlock"}) != 0, "vault refuses the wrong password");
    check(call({"run", "cofre-123\n", "vault", "unlock"}) == 0, "opens the vault");
    // Shield Backup: the key, and a search in the background (what the app runs), read from its log
    {
        int k = call({"run", "", "backup", "key"});
        std::string key = out;
        check(k == 0 && key.size() == 21, ("backup key from the app: status " + std::to_string(k) + " out " + key).c_str());
        call({"run", "", "mkdir", "-p", "--", "/home/ana/.cache"});
        // init runs "backup auto" every minute, quiet: the programs share one memory, and that must not silence the next ones
        check(call({"admin", "", "", "backup", "auto"}) == 0, "backup auto as the system");
        int f = call({"run", "", "backup", "--fundo", "/home/ana/.cache/b.log", "scan", "ana"});
        std::string started = out;
        std::string log;
        for (int i = 0; i < 100 && log.find("total\t") == std::string::npos; i++) {
            usleep(100000);
            if (call({"read", "/home/ana/.cache/b.log"}) == 0) log = out;
        }
        check(f == 0 && log.find("total\t") != std::string::npos,
              ("backup in the background from the app: status " + std::to_string(f) + " " + started + " log: " + log).c_str());
    }
    {
        // one's own password goes in the backup without an administrator; the other accounts do not
        call({"run", "", "backup", "key"});
        std::string key = out.substr(0, out.find('\n'));
        int c1 = call({"run", key + "\nsistema\tconta\n", "backup", "create", "ana", "/home/ana/c.sbk"});
        std::string made = out;
        call({"run", key + "\n", "backup", "info", "/home/ana/c.sbk"});
        bool has = out.find("item\tsistema\t1\t") != std::string::npos;
        check(c1 == 0 && has, ("backup of one's own password without an administrator: " + made + " " + out).c_str());
        int c2 = call({"run", key + "\nsistema\tcontas\n", "backup", "create", "ana", "/home/ana/d.sbk"});
        call({"run", key + "\n", "backup", "info", "/home/ana/d.sbk"});
        check(c2 == 0 && out.find("item\tsistema\t0\t") != std::string::npos, ("the other accounts need an administrator: " + out).c_str());
        // the password changes, and the one of the backup comes back without an administrator
        check(call({"run", "segredo1\nnova-senha9\nnova-senha9\n", "passwd"}) == 0, "passwd changes the password");
        int r = call({"run", key + "\nsistema\tconta\n", "backup", "restore", "/home/ana/c.sbk", "ana"});
        check(r == 0 && out.find("contas\tconta\t1") != std::string::npos, ("one's own password comes back from the backup: " + out).c_str());
        check(call({"unlock", "nova-senha9"}) < 0 && call({"unlock", "segredo1"}) == 0, "the password of the backup works again");
        int pr = call({"run", key + "\nsistema\tprivacy.conf\n", "backup", "restore", "/home/ana/c.sbk", "ana"});
        check(pr == 13, ("Privacidade needs an administrator: " + std::to_string(pr) + " " + out).c_str());
    }
    check(call({"write", "/home/ana/Vault/s", "segredo"}) == 0, "writes in the vault");
    {
        // large files: the interface receives a descriptor, with the usual permissions
        char b[16] = "";
        check(call({"fd", "/home/ana/foto.jpg", "w"}) == 0 && write(atoi(out.c_str()), "imagem", 6) == 6 && close(atoi(out.c_str())) == 0, "writes through a descriptor");
        check(call({"read", "/home/ana/foto.jpg"}) == 0 && out == "imagem", "file written through a descriptor");
        check(call({"fd", "/home/ana/Vault/s"}) == 0 && read(atoi(out.c_str()), b, 15) == 7 && !strcmp(b, "segredo"), "vault reads through a copy in memory");
        close(atoi(out.c_str()));
        check(call({"fd", "/home/ana/Vault/novo", "w"}) < 0, "vault cannot be written through a descriptor");
        check(call({"fd", "/etc/shadow"}) == -EACCES && call({"fd", "/etc/passwd", "w"}) == -EACCES && call({"fd", "/dev/zero"}) < 0, "descriptor respects the permissions");
        check(call({"device", "camera"}) == 0 && call({"device", "microphone"}) == 0, "camera and microphone allowed");
        call({"admin", "", "", "privacy", "camera", "off"});
        check(call({"device", "camera"}) == -EACCES && call({"device", "microphone"}) == 0, "switch turns the camera off");
        call({"admin", "", "", "privacy", "camera", "on"});
        check(call({"device", "../home/ana/foto.jpg"}) < 0, "device only accepts the known ones");
    }
    check(call({"packages"}) == 0 && out.find("hello-shield") != std::string::npos, "lists packages");
    check(call({"commands"}) == 0 && out.find("sysinfo") != std::string::npos, "lists package commands");
    {
        // app code only comes out with a valid signature of the key stored in the APK
        std::string z = argv[1], key, dex = "/usr/lib/apps/calculator.dex";
        FILE *f = fopen((z.substr(0, z.rfind('/')) + "/keys/shield-official.pub").c_str(), "r");
        char k[65] = "";
        if (f && fread(k, 1, 64, f) == 64) key = k;
        if (f) fclose(f);
        check(call({"apps"}) == 0 && out.find("Calculadora") != std::string::npos, "lists apps with a window");
        check(call({"app", "calculator", key}) == 0 && out.find("codigo") != std::string::npos, "signed code is accepted");
        check(call({"app", "calculator", std::string(64, 'a')}) < 0, "another key is refused");
        call({"admin", "segredo1", "", "sh", "-c", "echo troca > " + dex});
        check(call({"app", "calculator", key}) == EPERM * -1, "not even root replaces the code of an app");
    }
    check(call({"term_start"}) == 0 && call({"term_alive"}) == 0, "session terminal");
    console_input("echo term-$(whoami) > ~/t; sleep 500\r", 37);
    sleep(2);
    check(call({"read", "/home/ana/t"}) == 0 && out == "term-ana\n", "terminal opens already logged in");
    {
        // tabs: each one has its own input and Ctrl+C
        auto type = [](int tab, const char *s) { tty_input(tab, s, strlen(s)); };
        check(call({"term_start", "1"}) == 0 && call({"term_start", "8"}) == -EINVAL, "second tab");
        type(1, "echo dois > ~/t2; sleep 400; echo fim > ~/t3\r");
        sleep(2);
        check(call({"read", "/home/ana/t2"}) == 0 && out == "dois\n", "each tab has its own input");
        type(0, "\x03");
        sleep(1);
        call({"ps"});
        check(out.find("sleep 400") != std::string::npos && out.find("sleep 500") == std::string::npos, "Ctrl+C only reaches its tab");
        type(0, "sleep 500\r");
        sleep(1);
        // Tab completes names without the right case, with accents and with spaces
        type(1, "\x03");
        type(1, "cd; mkdir -p 'Vídeos novos' Docs; echo a > 'Vídeos novos/Um.txt'; echo b > Docs/b.txt\r");
        type(1, "cat vid\tum\t> c1\r");
        type(1, "cd doc\t\recho certo > ../c2; cd\r");
        type(1, "Docs/b\t\001cat \005> c3\r");
        type(1, "cat \"víd\tu\t > c4\r");
        type(1, "ech\tcinco > ~/do\t/c5\r");
        sleep(2);
        check(call({"read", "/home/ana/c1"}) == 0 && out == "a\n", "Tab: accents and spaces");
        check(call({"read", "/home/ana/c2"}) == 0 && out == "certo\n", "Tab: folder after cd");
        check(call({"read", "/home/ana/c3"}) == 0 && out == "b\n", "Tab: file as the first word");
        check(call({"read", "/home/ana/c4"}) == 0 && out == "a\n", "Tab: inside quotes");
        check(call({"read", "/home/ana/Docs/c5"}) == 0 && out == "cinco\n", "Tab: command and folder after >");
        check(call({"term_stop", "1"}) == 0 && call({"term_alive", "1"}) == -ESRCH && call({"term_alive", "0"}) == 0, "closing a tab keeps the other");
    }
    check(call({"term_stop"}) == 0 && call({"term_alive"}) == -ESRCH, "terminal closes");
    call({"ps"});
    check(out.find("sleep") == std::string::npos, "terminal programs are ended");
    check(call({"run", "segredo1\nnova-senha\nnova-senha\n", "passwd"}) == 0 && call({"unlock", "nova-senha"}) == 0, "password change");
    {
        // fingerprint and face: the system only trusts the code stored for the account itself
        std::string t1(32, 'a'), t2(32, 'b');
        check(call({"biounlock", "strong", t1}) < 0, "disabled biometrics open nothing");
        check(call({"bioset", "errada", "strong", t1}) < 0 && call({"biounlock", "strong", t1}) < 0, "enabling biometrics requires the password");
        check(call({"bioset", "nova-senha", "strong", t1}) == 0 && call({"bioset", "nova-senha", "weak", t2}) == 0, "enables fingerprint and face");
        check(call({"biounlock", "strong", t1}) == 0 && call({"biounlock", "weak", t2}) == 0, "biometrics unlock");
        check(call({"biounlock", "strong", t2}) < 0 && call({"biounlock", "strong", ""}) < 0 && call({"biounlock", "../1000.strong", t1}) < 0, "wrong code refused");
        check(call({"read", "/etc/shield/bio/1000.strong"}) == -EACCES, "only root reads the stored code");
        check(call({"accounts"}) == 0 && out == std::string("ana\0" "1\0" "bia\0" "0\0", 12), "lists accounts and types");
        check(call({"isadmin"}) == 0, "ana is an administrator");
        check(call({"logout"}) == 0 && call({"biologin", "ana", t2}) < 0, "simple face does not start a session");
        check(call({"biologin", "bia", t1}) < 0, "code of another account refused");
        check(call({"biologin", "ana", t1}) == 0 && call({"run", "", "whoami"}) == 0 && out == "ana\n", "fingerprint starts the session");
        check(call({"bioset", "", "strong", ""}) == 0 && call({"biounlock", "strong", t1}) < 0, "disabling takes effect right away");
        // regular account
        check(call({"login", "bia", "segredo3"}) == 0 && call({"isadmin"}) == -EPERM, "regular account logs in");
        call({"state"});
        check(out.compare(0, 6, std::string("1\0bia\0", 6)) == 0, "last used account comes first");
        check(call({"admin", "segredo3", "", "whoami"}) != 0, "regular account cannot administer even with its own password");
        check(call({"admin", "segredo3", "", "spi", "remove", "app-calculator"}) != 0 && call({"run", "", "spi", "remove", "app-calculator"}) != 0
              && call({"exists", "/usr/lib/apps/calculator.dex"}) == 0, "conta comum nao remove aplicativo");
        check(call({"run", "segredo3\n", "sudo", "whoami"}) != 0, "sudo refuses a regular account");
        check(call({"write", "/usr/bin/x", "x"}) < 0 && call({"write", "/etc/profile", "x"}) < 0 && call({"write", "/bin/x", "x"}) < 0, "regular account cannot change the system");
        check(call({"ls", "/home/ana"}) == -EACCES && call({"fd", "/home/ana/foto.jpg"}) == -EACCES, "cannot read the administrator's folder or photo");
        call({"write", "/tmp/da-bia", "x"});
        // deleting accounts
        check(call({"login", "ana", "nova-senha"}) == 0, "back to the administrator");
        check(call({"admin", "nova-senha", "", "userdel", "-r", "ana"}) != 0, "the only administrator cannot be deleted");
        check(call({"admin", "", "", "userdel", "-r", "bia"}) == 0 && call({"exists", "/home/bia"}) == -ENOENT, "deletes account and files");
        check(call({"admin", "", "segredo4\nsegredo4\n", "useradd", "leo"}) == 0 && call({"run", "", "id", "leo"}) >= 0, "creates another account");
        call({"read", "/etc/passwd"});
        check(out.find("leo:x:1002:") != std::string::npos, "number of a deleted account is not reused");
    }
    time_t t0 = time(nullptr);
    kernel_shutdown(K_POWER_HALT);
    kernel_wait();
    check(time(nullptr) - t0 <= 3, "shutdown does not wait for the session");
    struct stat st;
    check(stat((root + "/home/ana/.vault").c_str(), &st) == 0 && st.st_size > 85, "vault locked on shutdown");
    check(stat((root + "/home/ana/Vault/s").c_str(), &st) != 0, "vault content never touched the disk");
    fprintf(stderr, "\n%d failure(s)\n", failures);
    _exit(failures ? 1 : 0);
}
