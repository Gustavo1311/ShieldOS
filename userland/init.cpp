// Shield OS - init (PID 1) and login.
#include "ulib.h"
extern "C" {
#include "shield/session.h"
}
#include <cstring>
#include <cstdlib>
#include <ctime>
#include <map>

static int wait_child(int pid) {
    int st = 0, r;
    while ((r = sys_waitpid(pid, &st, 0)) == -EINTR) {
        if (sys_interrupted()) return 128 + K_SIGTERM;
    }
    return r < 0 ? r : st;
}

// Safe mode (Shield Boot writes /boot/modo): only what came with the system starts. A script of /etc/init.d
// that belongs to a package outside /etc/spi/preinstall and /etc/spi/required is skipped; the ones of the
// system image itself have no owner and always start.
static bool safe_mode() {
    std::string m;
    return u::read_file("/boot/modo", m) >= 0 && u::trim(m) == "seguranca";
}

static std::map<std::string, std::string> init_owners() {
    std::string data;
    std::map<std::string, std::string> m;
    u::read_file("/var/lib/spi/owners.db", data);
    for (auto &ln : u::split(data, '\n')) {
        size_t sp = ln.find(' ');
        if (sp != std::string::npos) m[ln.substr(sp + 1)] = ln.substr(0, sp);
    }
    return m;
}

static bool of_system(const std::string &pkg) {
    for (const char *list : {"/etc/spi/preinstall", "/etc/spi/required"}) {
        std::string data;
        u::read_file(list, data);
        for (auto &l : u::split(data, '\n'))
            if (u::trim(l) == pkg) return true;
    }
    return false;
}

int cmd_init(int, char **) {
    if (sys_getpid() != 1) {
        u::err("init: deve ser iniciado pelo nucleo\n");
        return 1;
    }
    sys_signal_ignore(K_SIGINT, 1);
    u::load_locale();
    u::out("\033[2J\033[H");
    u::out(C_BOLD C_CYAN
           "   _____ _     _      _     _    ____   _____ \n"
           "  / ____| |   (_)    | |   | |  / __ \\ / ____|\n"
           " | (___ | |__  _  ___| | __| | | |  | | (___  \n"
           "  \\___ \\| '_ \\| |/ _ \\ |/ _` | | |  | |\\___ \\ \n"
           "  ____) | | | | |  __/ | (_| | | |__| |____) |\n"
           " |_____/|_| |_|_|\\___|_|\\__,_|  \\____/|_____/ \n" C_RESET);
    u::out("\n " C_BOLD "%s %s" C_RESET " (%s) - privacidade e seguranca em primeiro lugar\n\n", SHIELD_OS_NAME,
           SHIELD_OS_VERSION, SHIELD_CODENAME);

    bool safe = safe_mode();
    std::map<std::string, std::string> owners;
    if (safe) {
        owners = init_owners();
        u::out("[" C_YELLOW " !! " C_RESET "] Modo de seguranca: so o que veio com o sistema\n");
    }
    // what a restore of Shield Backup left for the whole phone (Privacidade, the language, the accounts): before the
    // services, which start with it, and before boot-complete, so the start animation lasts until it is done
    if (u::is_dir("/var/lib/shield-backup/pendente")) {
        u::out("[" C_YELLOW " .. " C_RESET "] Aplicando o backup\n");
        int pid = u::spawn({"backup", "aplicar"}, -1, -1, -1, -1, 0, "/bin/backup");
        int st = pid < 0 ? pid : wait_child(pid);
        if (st == 0) u::out("[" C_GREEN " OK " C_RESET "] backup aplicado\n");
        else u::out("[" C_RED "FALHA" C_RESET "] backup (codigo %d)\n", st);
    }
    std::vector<kdirent_t> svcs;
    u::list_dir("/etc/init.d", svcs);
    for (auto &s : svcs) {
        if (s.type != KT_REG) continue;
        std::string name = s.name;
        size_t dash = name.find('-');
        std::string pretty = dash != std::string::npos && dash < 3 ? name.substr(dash + 1) : name;
        if (safe) {
            auto o = owners.find("/etc/init.d/" + name);
            if (o != owners.end() && !of_system(o->second)) {
                u::out("[" C_YELLOW " -- " C_RESET "] %s (modo de seguranca)\n", pretty.c_str());
                continue;
            }
        }
        u::out("[" C_YELLOW " .. " C_RESET "] Iniciando %s\n", pretty.c_str());
        int pid = u::spawn({"sh", "/etc/init.d/" + name}, -1, -1, -1, -1, 0, "/bin/sh");
        int st = pid < 0 ? pid : wait_child(pid);
        if (st == 0) u::out("[" C_GREEN " OK " C_RESET "] %s\n", pretty.c_str());
        else u::out("[" C_RED "FALHA" C_RESET "] %s (codigo %d)\n", pretty.c_str(), st);
    }
    u::out("\n");

    if (sys_gui_mode()) {
        // the graphical interface handles login; init only keeps the system up
        u::write_file("/run/boot-complete", "1\n");
        // once a minute: the automatic backups that are due (Shield Backup, "backup auto")
        while (!sys_interrupted()) {
            sys_sleep_ms(60000);
            if (sys_interrupted()) break;
            int pid = u::spawn({"backup", "auto"}, -1, -1, -1, -1, 0, "/bin/backup");
            if (pid > 0) wait_child(pid);
        }
        return 0;
    }

    for (;;) {
        if (sys_interrupted()) break;
        int pid = u::spawn({"login"}, 0, -1, -1, -1, 0, "/sbin/login");
        if (pid < 0) {
            u::err("init: nao foi possivel iniciar o login: %s\n", u::strerr(pid).c_str());
            return 1;
        }
        int st = wait_child(pid);
        if (st == 3 || sys_interrupted()) break;  // terminal closed
    }
    return 0;
}

static bool has_normal_user() {
    std::string data;
    u::read_file("/etc/passwd", data);
    for (auto &ln : u::split(data, '\n')) {
        auto f = u::split(ln, ':', false);
        if (f.size() < 3) continue;
        long uid = atol(f[2].c_str());
        if (uid >= 1000 && uid < 60000) return true;
    }
    return false;
}

// reads a line; false = end of file
static bool prompt(const std::string &p, std::string &out) {
    u::write_str(1, u::tr(p.c_str()));
    std::string s;
    if (!u::read_line(0, s) && s.empty()) return false;
    if (!s.empty() && s.back() == '\r') s.pop_back();
    out = u::trim(s);
    return true;
}

static int first_boot_setup() {
    u::out(C_BOLD "+--------------------------------------------------------+\n"
                  "|        Bem-vindo ao Shield OS - configuracao inicial    |\n"
                  "+--------------------------------------------------------+" C_RESET "\n");
    u::out("Vamos criar sua conta de usuario. Ela sera administradora (grupo wheel)\n"
           "e podera usar 'sudo'. A conta root fica bloqueada por seguranca.\n\n");
    for (;;) {
        std::string name;
        if (!prompt("Nome de usuario: ", name)) return 3;
        if (name.empty()) continue;
        std::string a = u::read_password("Senha (min. 6 caracteres): ");
        std::string b = u::read_password("Repita a senha: ");
        if (a != b) {
            u::err("As senhas nao conferem. Tente de novo.\n\n");
            continue;
        }
        if (a.size() < 6) {
            u::err("Senha curta demais.\n\n");
            continue;
        }
        u::out("Criando usuario e protegendo a senha (PBKDF2-SHA256)...\n");
        int r = sys_useradd(name.c_str(), a.c_str(), 1);
        secure_zero(&a[0], a.size());
        secure_zero(&b[0], b.size());
        if (r == -EINVAL) {
            u::err("Nome invalido: use letras minusculas, numeros, '_' ou '-' (comecando por letra).\n\n");
            continue;
        }
        if (r < 0) {
            u::err("Erro: %s\n\n", u::strerr(r).c_str());
            continue;
        }
        u::give_kept_backups(name);  // the backups kept by factory-reset go to this first account
        u::out(C_GREEN "Conta '%s' criada." C_RESET " Use-a para entrar abaixo.\n\n", name.c_str());
        return 0;
    }
}

int cmd_login(int, char **) {
    if (!u::is_root()) {
        u::err("login: precisa ser executado pelo init\n");
        return 1;
    }
    sys_signal_ignore(K_SIGINT, 1);
    if (!has_normal_user()) {
        int r = first_boot_setup();
        if (r) return r;
    }
    std::string issue, host;
    u::read_file("/etc/issue", issue);
    u::read_file("/etc/hostname", host);
    u::write_str(1, issue);
    for (int attempt = 0; attempt < 5; attempt++) {
        std::string user;
        if (!prompt(u::trim(host) + " login: ", user)) return 3;
        if (user.empty()) {
            attempt--;
            continue;
        }
        std::string pass = u::read_password("senha: ");
        int r = sys_auth(user.c_str(), pass.c_str());
        secure_zero(&pass[0], pass.size());
        kpasswd_t pw;
        if (r < 0 || sys_getpwnam(user.c_str(), &pw) < 0) {
            u::err("Login incorreto\n\n");
            continue;
        }
        // last access: helps notice unauthorized use
        std::string lastfile = "/var/lib/lastlog/" + user, last;
        u::read_file(lastfile, last);
        u::write_file(lastfile, u::time_string((int64_t)time(nullptr), "%Y-%m-%d %H:%M:%S") + "\n", false, 0600);
        std::string motd;
        if (u::read_file("/etc/motd", motd) == 0) u::write_str(1, motd);
        if (!u::trim(last).empty()) u::out(C_GRAY "Ultimo acesso: %s" C_RESET "\n", u::trim(last).c_str());
        sys_audit("login.ok", ("user=" + user).c_str());

        int pid = u::spawn({"sh", "-l"}, (int)pw.uid, -1, -1, -1, 0, pw.shell[0] ? pw.shell : "/bin/sh");
        if (pid < 0) {
            u::err("login: nao foi possivel iniciar o shell: %s\n", u::strerr(pid).c_str());
            return 1;
        }
        sys_tcsetpgrp(pid);
        wait_child(pid);
        sys_tcsetpgrp(sys_getpgid());
        vault_lock_user(pw.uid, false);
        sys_audit("logout", ("user=" + user).c_str());
        u::out("\n");
        return 0;
    }
    u::err("Muitas tentativas. Aguarde.\n");
    sys_sleep_ms(10000);
    return 1;
}
