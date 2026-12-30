// Shield OS - system utilities: processes, users, privileges, mounting and power.
#include "ulib.h"
#include <cstring>
#include <cstdlib>
#include <ctime>
#include <algorithm>
#include <set>

static int need_root(const char *prog) {
    if (u::is_root()) return 0;
    u::err("%s: precisa ser root (tente: sudo %s)\n", prog, prog);
    return 1;
}

int cmd_ps(int, char **) {
    static proc_info_t pl[256];
    int n = sys_proclist(pl, 256);
    u::out("%5s %5s %-10s %-2s %-14s %s\n", "PID", "PPID", u::tr("USUARIO"), "E", u::tr("PACOTE"), "COMANDO");
    for (int i = 0; i < n; i++) {
        u::out("%5d %5d %-10s %-2c %-14s %s\n", pl[i].pid, pl[i].ppid, u::username(pl[i].uid).c_str(), pl[i].state,
               pl[i].pkg[0] ? pl[i].pkg : "-", pl[i].cmdline);
    }
    return 0;
}

int cmd_kill(int argc, char **argv) {
    int sig = K_SIGTERM, i = 1, status = 0;
    if (argc > 1 && argv[1][0] == '-') {
        std::string s = argv[1] + 1;
        if (s == "s" && argc > 2) {
            s = argv[2];
            i = 3;
        } else {
            i = 2;
        }
        if (s == "l") {
            u::out("HUP INT KILL PIPE TERM\n");
            return 0;
        }
        if (isdigit((unsigned char)s[0])) sig = atoi(s.c_str());
        else if (s == "KILL" || s == "SIGKILL") sig = K_SIGKILL;
        else if (s == "INT" || s == "SIGINT") sig = K_SIGINT;
        else if (s == "HUP" || s == "SIGHUP") sig = K_SIGHUP;
        else if (s == "TERM" || s == "SIGTERM") sig = K_SIGTERM;
        else {
            u::err("kill: sinal invalido: %s\n", s.c_str());
            return 2;
        }
    }
    if (i >= argc) {
        u::err("uso: kill [-9|-s SINAL] pid...\n");
        return 2;
    }
    for (; i < argc; i++) {
        int r = sys_kill(atoi(argv[i]), sig);
        if (r < 0) {
            u::err("kill: %s: %s\n", argv[i], u::strerr(r).c_str());
            status = 1;
        }
    }
    return status;
}

int cmd_whoami(int, char **) {
    u::out("%s\n", u::username(sys_getuid()).c_str());
    return 0;
}

int cmd_id(int argc, char **argv) {
    uint32_t uid = sys_getuid(), gid = sys_getgid();
    uint32_t groups[16];
    int n;
    if (argc > 1) {
        kpasswd_t pw;
        if (sys_getpwnam(argv[1], &pw) < 0) {
            u::err("id: %s: usuario inexistente\n", argv[1]);
            return 1;
        }
        u::out("uid=%u(%s) gid=%u(%s)\n", pw.uid, pw.name, pw.gid, u::groupname(pw.gid).c_str());
        return 0;
    }
    n = sys_getgroups(groups, 16);
    std::string g;
    for (int i = 0; i < n; i++) g += u::fmt("%s%u(%s)", i ? "," : "", groups[i], u::groupname(groups[i]).c_str());
    u::out("uid=%u(%s) gid=%u(%s) grupos=%s\n", uid, u::username(uid).c_str(), gid, u::groupname(gid).c_str(), g.c_str());
    return 0;
}

static bool account_locked(const std::string &user) {
    // only root can read /etc/shadow; for everyone else the attempt simply fails
    std::string data;
    if (u::read_file("/etc/shadow", data) < 0) return false;
    for (auto &ln : u::split(data, '\n')) {
        auto f = u::split(ln, ':', false);
        if (f.size() >= 2 && f[0] == user) return f[1].empty() || f[1][0] == '!' || f[1][0] == '*';
    }
    return false;
}

int cmd_su(int argc, char **argv) {
    std::string target = "root", command;
    bool login = false;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-") || !strcmp(argv[i], "-l")) login = true;
        else if (!strcmp(argv[i], "-c") && i + 1 < argc) command = argv[++i];
        else target = argv[i];
    }
    kpasswd_t pw;
    if (sys_getpwnam(target.c_str(), &pw) < 0) {
        u::err("su: usuario '%s' nao existe\n", target.c_str());
        return 1;
    }
    if (!u::is_root() && pw.uid == 0) {
        // the root account has no password: administrators become root with their own, as with sudo
        uint32_t me = sys_getuid();
        std::string user = u::username(me);
        if (!sys_in_group("wheel")) {
            u::err("su: %s nao esta no grupo wheel. Este incidente foi registrado.\n", user.c_str());
            sys_audit("su.deny", ("user=" + user).c_str());
            return 1;
        }
        if (!sys_auth_valid(me)) {
            std::string pass = u::read_password(u::fmt("[su] senha de %s: ", user.c_str()));
            int r = sys_auth(user.c_str(), pass.c_str());
            secure_zero(&pass[0], pass.size());
            if (r < 0) {
                u::err("su: falha na autenticacao\n");
                return 1;
            }
        }
    } else if (!u::is_root()) {
        std::string pass = u::read_password("Senha: ");
        int r = sys_auth(target.c_str(), pass.c_str());
        secure_zero(&pass[0], pass.size());
        if (r < 0) {
            u::err("su: falha na autenticacao\n");
            return 1;
        }
    } else if (account_locked(target) && pw.uid != 0) {
        u::err("su: aviso: a conta '%s' esta bloqueada para login\n", target.c_str());
    }
    std::vector<std::string> av = {"sh"};
    if (login) av.push_back("-l");
    if (!command.empty()) {
        av = {"sh", "-c", command};
    }
    int st = u::run(av, (int)pw.uid);
    if (st < 0) {
        u::err("su: %s\n", u::strerr(st).c_str());
        return 1;
    }
    return st;
}

int cmd_sudo(int argc, char **argv) {
    int i = 1;
    std::string target = "root";
    while (i < argc && argv[i][0] == '-') {
        if (!strcmp(argv[i], "-u") && i + 1 < argc) {
            target = argv[i + 1];
            i += 2;
        } else if (!strcmp(argv[i], "-i") || !strcmp(argv[i], "-s")) {
            break;
        } else {
            u::err("sudo: opcao invalida: %s\n", argv[i]);
            return 1;
        }
    }
    std::vector<std::string> cmd;
    if (i < argc && (!strcmp(argv[i], "-i") || !strcmp(argv[i], "-s"))) cmd = {"sh", "-l"};
    else
        for (; i < argc; i++) cmd.push_back(argv[i]);
    if (cmd.empty()) {
        u::err("uso: sudo [-u usuario] comando [args...]\n");
        return 1;
    }
    kpasswd_t pw;
    if (sys_getpwnam(target.c_str(), &pw) < 0) {
        u::err("sudo: usuario '%s' nao existe\n", target.c_str());
        return 1;
    }
    uint32_t me = sys_getuid();
    if (me != 0) {
        if (!sys_in_group("wheel")) {
            u::err("sudo: %s nao esta no grupo wheel. Este incidente foi registrado.\n", u::username(me).c_str());
            sys_audit("sudo.deny", ("user=" + u::username(me)).c_str());
            return 1;
        }
        if (!sys_auth_valid(me)) {
            int tries = 0, r = -1;
            std::string user = u::username(me);
            while (tries++ < 3) {
                std::string pass = u::read_password(u::fmt("[sudo] senha de %s: ", user.c_str()));
                r = sys_auth(user.c_str(), pass.c_str());
                secure_zero(&pass[0], pass.size());
                if (r == 0) break;
                u::err("Desculpe, tente novamente.\n");
            }
            if (r < 0) {
                u::err("sudo: 3 tentativas incorretas\n");
                return 1;
            }
        }
    }
    std::string path = u::resolve_cmd(cmd[0]);
    if (path.empty()) {
        u::err("sudo: %s: comando nao encontrado\n", cmd[0].c_str());
        return 127;
    }
    int pid = u::spawn(cmd, (int)pw.uid, -1, -1, -1, -1, path);
    if (pid < 0) {
        u::err("sudo: %s\n", u::strerr(pid).c_str());
        return 1;
    }
    int st = 0;
    sys_signal_ignore(K_SIGINT, 1);
    while (sys_waitpid(pid, &st, 0) == -EINTR) {
        if (sys_interrupted()) break;
    }
    return st;
}

int cmd_passwd(int argc, char **argv) {
    std::string me = u::username(sys_getuid());
    std::string user = argc > 1 ? argv[1] : me;
    if (user != me && !u::is_root()) {
        u::err("passwd: so o root pode trocar a senha de outro usuario\n");
        return 1;
    }
    std::string old;
    if (!u::is_root()) old = u::read_password("Senha atual: ");
    std::string a = u::read_password("Nova senha: ");
    std::string b = u::read_password("Repita a nova senha: ");
    int status = 0;
    if (a != b) {
        u::err("passwd: as senhas nao conferem\n");
        status = 1;
    } else if (a.size() < 6) {
        u::err("passwd: a senha precisa ter pelo menos 6 caracteres\n");
        status = 1;
    } else {
        int r = sys_passwd(user.c_str(), old.empty() ? nullptr : old.c_str(), a.c_str());
        if (r < 0) {
            u::err("passwd: %s\n", r == -EACCES ? u::tr("senha atual incorreta") : u::strerr(r).c_str());
            status = 1;
        } else {
            u::out("passwd: senha atualizada\n");
        }
    }
    secure_zero(&old[0], old.size());
    secure_zero(&a[0], a.size());
    secure_zero(&b[0], b.size());
    return status;
}

int cmd_useradd(int argc, char **argv) {
    sys_umask(022);  // system files must be readable by everyone
    if (need_root("useradd")) return 1;
    u::Args a(argc, argv);
    if (a.pos.empty()) {
        u::err("uso: useradd [-w] nome   (-w = grupo wheel, pode usar sudo)\n");
        return 2;
    }
    std::string p1 = u::read_password("Senha para " + a.pos[0] + ": ");
    std::string p2 = u::read_password("Repita: ");
    if (p1 != p2 || p1.size() < 6) {
        u::err("useradd: senhas diferentes ou com menos de 6 caracteres\n");
        return 1;
    }
    int r = sys_useradd(a.pos[0].c_str(), p1.c_str(), a.has('w'));
    secure_zero(&p1[0], p1.size());
    secure_zero(&p2[0], p2.size());
    if (r < 0) {
        u::err("useradd: %s\n", r == -EINVAL ? u::tr("nome invalido (use letras minusculas, numeros, _ e -)") : u::strerr(r).c_str());
        return 1;
    }
    u::out("usuario %s criado (uid %d)\n", a.pos[0].c_str(), r);
    return 0;
}

int cmd_userdel(int argc, char **argv) {
    if (need_root("userdel")) return 1;
    u::Args a(argc, argv);
    if (a.pos.empty()) {
        u::err("uso: userdel [-r] nome   (-r = apaga tambem os arquivos)\n");
        return 2;
    }
    std::string name = a.pos[0];
    kpasswd_t pw;
    if (sys_getpwnam(name.c_str(), &pw) < 0) {
        u::err("userdel: %s\n", u::strerr(-ENOENT).c_str());
        return 1;
    }
    int r = sys_userdel(name.c_str());
    if (r < 0) {
        u::err("userdel: %s\n", r == -EBUSY ? u::tr("e a unica conta administradora") : u::strerr(r).c_str());
        return 1;
    }
    for (const char *k : {"strong", "weak"}) sys_unlink(u::fmt("/etc/shield/bio/%u.%s", pw.uid, k).c_str());
    if (a.has('r')) {
        std::string home = "/home/" + name;
        // programs installed inside the folder leave through the installer, so no record is left behind
        std::vector<kdirent_t> ents;
        u::list_dir("/var/lib/spi/installed", ents);
        for (auto &e : ents) {
            std::string f = e.name, p;
            if (!u::ends_with(f, ".prefix")) continue;
            u::read_file("/var/lib/spi/installed/" + f, p);
            if (u::starts_with(u::trim(p) + "/", home + "/")) u::run({"spi", "remove", f.substr(0, f.size() - 7)}, -1, -1, -1, -1);
        }
        for (const char *k : {"System", "user"}) u::remove_tree("/data/" + std::string(k) + "/" + name);  // data of the apps
        r = u::remove_tree(home);
        if (r < 0 && r != -ENOENT) {
            u::err("userdel: %s: %s\n", home.c_str(), u::strerr(r).c_str());
            return 1;
        }
        u::out("usuario %s e seus arquivos removidos\n", name.c_str());
        return 0;
    }
    u::out("usuario %s removido (a pasta /home/%s foi mantida)\n", name.c_str(), name.c_str());
    return 0;
}

// ---------- factory-reset: Ajustes > Sobre > Restaurar, without downloading the system again ----------
// Everything of the people goes (accounts, their folders, mail, vaults, disks, programs they installed, the
// settings of the phone); the system and its base programs stay as they are. The backups in ~/Backup are kept in
// /var/lib/shield-backup/guardados and go to the first account created afterwards (session "setup").
static const char FACTORY[] = "/usr/share/shield/factory", KEPT[] = "/var/lib/shield-backup/guardados";

static std::vector<std::string> names_in(const std::string &dir) {
    std::vector<kdirent_t> ents;
    std::vector<std::string> out;
    u::list_dir(dir, ents);
    for (auto &e : ents)
        if (strcmp(e.name, ".") && strcmp(e.name, "..")) out.push_back(e.name);
    return out;
}

static std::vector<std::string> lines_of(const std::string &path) {
    std::string t;
    std::vector<std::string> out;
    u::read_file(path, t);
    for (auto &l : u::split(t, '\n')) {
        std::string x = u::trim(l);
        if (!x.empty() && x[0] != '#') out.push_back(x);
    }
    return out;
}

// the files of the factory, as paths below /: etc/passwd, boot/kernel.cfg...
static void factory_files(const std::string &rel, std::vector<std::string> &out) {
    for (auto &n : names_in(std::string(FACTORY) + "/" + rel)) {
        std::string r = rel.empty() ? n : rel + "/" + n;
        if (u::is_dir(std::string(FACTORY) + "/" + r)) factory_files(r, out);
        else out.push_back(r);
    }
}

// empties a folder; what is mounted inside it is left alone (a pen drive is not the phone's)
static void empty_dir(const std::string &dir, const std::vector<std::string> &mounted, const std::set<std::string> &keep = {}) {
    for (auto &n : names_in(dir)) {
        std::string p = dir + "/" + n;
        if (keep.count(n)) continue;
        bool busy = false;
        for (auto &m : mounted) busy |= m == p || u::starts_with(m, p + "/");
        if (busy) continue;
        u::remove_tree(p);
    }
}

int cmd_factory_reset(int argc, char **argv) {
    if (need_root("factory-reset")) return 1;
    u::Args a(argc, argv);
    if (!a.has('y')) {
        u::err("%s", u::tr("uso: factory-reset -y   (apaga contas, arquivos, cofres e programas instalados; o sistema fica)\n"));
        return 2;
    }
    std::vector<std::string> factory;
    factory_files("", factory);
    if (std::find(factory.begin(), factory.end(), "etc/passwd") == factory.end()) {  // nothing to go back to: nothing is erased
        u::err("factory-reset: %s\n", u::tr("faltam os arquivos de fábrica (pacote shield-base)"));
        return 1;
    }
    // 1. the backups: kept for the next account
    sys_mkdir("/var/lib/shield-backup", 0700);
    sys_mkdir(KEPT, 0700);
    int kept = 0;
    for (auto &user : names_in("/home"))
        for (auto &f : names_in("/home/" + user + "/Backup"))
            if (u::ends_with(f, ".sbk") && sys_rename(("/home/" + user + "/Backup/" + f).c_str(), (std::string(KEPT) + "/" + f).c_str()) == 0) kept++;
    // 2. the disks of the people are unmounted (their images go); what is not a disk of the phone stays mounted
    std::string mounts;
    u::read_file("/proc/mounts", mounts);
    std::vector<std::string> mounted;
    for (auto &l : u::split(mounts, '\n')) {
        auto f = u::split_ws(l);
        if (f.size() >= 2 && (u::starts_with(f[1], "/mnt/") || u::starts_with(f[1], "/home/"))) mounted.push_back(f[1]);
    }
    std::sort(mounted.rbegin(), mounted.rend());  // the deepest first
    std::vector<std::string> still;
    for (auto &m : mounted)
        if (sys_umount(m.c_str()) < 0) still.push_back(m);
    // 3. the programs they installed (the base ones stay, in the version they have)
    std::set<std::string> base;
    for (const char *f : {"/etc/spi/preinstall", "/etc/spi/required"})
        for (auto &l : lines_of(f)) base.insert(u::split_ws(l)[0]);
    int removed = 0;
    for (auto &f : names_in("/var/lib/spi/installed")) {
        if (!u::ends_with(f, ".manifest")) continue;
        std::string name = f.substr(0, f.size() - 9);
        if (base.count(name)) continue;
        if (u::run({"spi", "remove", name}, -1, -1, -1, -1) == 0) removed++;
    }
    // 4. what belongs to the people
    empty_dir("/home", still);
    empty_dir("/root", still);
    empty_dir("/data", still);
    for (const char *d : {"/data/System", "/data/user"}) sys_mkdir(d, 0755);
    for (const char *d : {"/var/mail", "/var/lib/disks", "/var/log", "/tmp", "/var/tmp", "/etc/shield", "/etc/veu"}) empty_dir(d, still);
    empty_dir("/var/lib/shield-backup", still, {"guardados"});
    u::remove_tree("/var/lib/lastlog");
    sys_mkdir("/var/lib/lastlog", 0755);
    for (auto &n : names_in("/mnt")) sys_rmdir(("/mnt/" + n).c_str());  // only the empty ones
    // only the key of Shield OS is trusted again (keys of authors trusted by the people go)
    for (auto &n : names_in("/etc/spi/trusted.d"))
        if (n != "shield-official.pub") sys_unlink(("/etc/spi/trusted.d/" + n).c_str());
    // the permissions of the programs, as they came
    std::set<std::string> perms;
    for (auto &f : factory)
        if (u::starts_with(f, "etc/spi/perms/")) perms.insert(f.substr(14));
    for (auto &n : names_in("/etc/spi/perms"))
        if (!perms.count(n) && n[0] != '.') sys_unlink(("/etc/spi/perms/" + n).c_str());
    // 5. the files of the factory; the accounts last
    std::string pw;
    for (int last = 0; last < 2; last++)
        for (auto &f : factory) {
            bool account = f == "etc/passwd" || f == "etc/shadow" || f == "etc/group";
            if (account != (last == 1)) continue;
            std::string data;
            u::read_file(std::string(FACTORY) + "/" + f, data);
            if (f == "etc/passwd") {
                pw = data;
                continue;  // the very last one: until then root is still known as it was
            }
            u::write_file("/" + f, data, false, f == "etc/shadow" ? 0600 : 0644);
        }
    u::write_file("/etc/passwd", pw, false, 0644);
    sys_audit("factory-reset", ("programs=" + std::to_string(removed) + " backups=" + std::to_string(kept)).c_str());
    u::out(u::tr("sistema restaurado: %d programas removidos, %d backups guardados para a próxima conta\n"), removed, kept);
    return 0;
}

int cmd_uname(int argc, char **argv) {
    char buf[256];
    sys_uname(buf, sizeof buf);
    // format: "Shield OS <host> <version> <kernel> <arch>"
    auto f = u::split_ws(buf);
    std::string sys = "ShieldOS", host = f.size() > 2 ? f[2] : "shield", ver = f.size() > 3 ? f[3] : "",
                kern = f.size() > 4 ? f[4] : "", arch = f.size() > 5 ? f[5] : "";
    u::Args a(argc, argv);
    if (a.has('a')) {
        u::out("%s %s %s-%s %s Shield/Android\n", sys.c_str(), host.c_str(), kern.c_str(), ver.c_str(), arch.c_str());
        return 0;
    }
    std::string o;
    if (a.flags.empty() || a.has('s')) o += sys + " ";
    if (a.has('n')) o += host + " ";
    if (a.has('r')) o += ver + " ";
    if (a.has('m')) o += arch + " ";
    u::out("%s\n", u::trim(o).c_str());
    return 0;
}

int cmd_df(int, char **) {
    mount_info_t mi[32];
    int n = sys_getmounts(mi, 32);
    u::out("%-14s %-8s %9s %9s %9s %4s  %s\n", u::tr("Origem"), "Tipo", u::tr("Tamanho"), "Usado", u::tr("Livre"), "Uso%", u::tr("Montado em"));
    for (int i = 0; i < n; i++) {
        if (mi[i].total == 0 && strcmp(mi[i].fstype, "tmpfs") != 0) continue;
        uint64_t freeb = mi[i].total > mi[i].used ? mi[i].total - mi[i].used : 0;
        int pct = mi[i].total ? (int)(mi[i].used * 100 / mi[i].total) : 0;
        u::out("%-14s %-8s %9s %9s %9s %3d%%  %s\n", mi[i].source, mi[i].fstype, u::human_size(mi[i].total).c_str(),
               u::human_size(mi[i].used).c_str(), u::human_size(freeb).c_str(), pct, mi[i].path);
    }
    return 0;
}

int cmd_free(int, char **) {
    std::string data;
    u::read_file("/proc/meminfo", data);
    std::map<std::string, long> m;
    for (auto &ln : u::split(data, '\n')) {
        size_t c = ln.find(':');
        if (c == std::string::npos) continue;
        m[ln.substr(0, c)] = atol(ln.substr(c + 1).c_str());
    }
    long total = m["MemTotal"], avail = m.count("MemAvailable") ? m["MemAvailable"] : m["MemFree"];
    long used = total - avail;
    u::out("%-8s %10s %10s %10s\n", "", "total", u::tr("usado"), "disponivel");
    u::out("%-8s %10s %10s %10s\n", "Mem:", u::human_size((uint64_t)total * 1024).c_str(),
           u::human_size((uint64_t)(used > 0 ? used : 0) * 1024).c_str(), u::human_size((uint64_t)avail * 1024).c_str());
    u::out("%-8s %10s %10s %10s\n", "Swap:", u::human_size((uint64_t)m["SwapTotal"] * 1024).c_str(),
           u::human_size((uint64_t)(m["SwapTotal"] - m["SwapFree"]) * 1024).c_str(),
           u::human_size((uint64_t)m["SwapFree"] * 1024).c_str());
    return 0;
}

static std::string usb_kind(const std::string &k) {
    static const char *names[][2] = {{"keyboard", "teclado"}, {"mouse", "mouse"}, {"storage", "armazenamento"}, {"gamepad", "controle"},
                                     {"audio", "audio"}, {"camera", "camera"}, {"hub", "hub"}, {"printer", "impressora"}, {"network", "rede"}};
    for (auto &n : names)
        if (k == n[0]) return u::tr(n[1]);
    return u::tr("outro");
}

int cmd_lsusb(int argc, char **argv) {
    bool verbose = argc > 1 && !strcmp(argv[1], "-v");
    std::string data;
    if (u::read_file("/sys/bus/usb/devices", data) < 0) data.clear();
    int n = 0;
    for (auto &ln : u::split(data, '\n')) {
        auto f = u::split(ln, '\t', false);
        if (f.size() < 4 || f[0].empty()) continue;
        n++;
        std::string name = f[2].empty() ? f[3] : f[3].empty() ? f[2] : f[2] + " " + f[3];
        std::string kind = usb_kind(f[1]);
        std::string line = "Bus 001 Device " + std::string(n < 10 ? "00" : n < 100 ? "0" : "") + std::to_string(n) + ": ID " + f[0] + " " + name + " (" + kind + ")";
        u::out("%s\n", line.c_str());
        if (verbose) {
            std::string label = u::tr("  Fabricante: ");
            label += f[2];
            u::out("%s\n", label.c_str());
            label = u::tr("  Produto: ");
            label += f[3];
            u::out("%s\n", label.c_str());
            label = u::tr("  Tipo: ");
            label += kind;
            u::out("%s\n", label.c_str());
        }
    }
    if (n == 0) u::out("Nenhum dispositivo USB conectado\n");
    return 0;
}

int disk_mount(const std::string &dev, const std::string &target, int uid);
int disk_mount_all();
std::string disk_mountpoint(const std::string &dev);

int cmd_mount(int argc, char **argv) {
    u::Args a(argc, argv, "to");
    int uid = -1;  // -o uid=N (a FAT of a pen drive)
    for (auto &o : u::split(a.val('o', ""), ','))
        if (u::starts_with(o, "uid=")) {
            kpasswd_t pw;
            std::string v = o.substr(4);
            if (!v.empty() && isdigit((unsigned char)v[0])) uid = atoi(v.c_str());
            else if (sys_getpwnam(v.c_str(), &pw) == 0) uid = (int)pw.uid;
            else {
                u::err("mount: uid=%s: %s\n", v.c_str(), u::tr("usuario nao existe"));
                return 1;
            }
        }
    if (a.has('a')) {  // what /etc/fstab lists
        if (need_root("mount")) return 1;
        return disk_mount_all();
    }
    if (a.pos.size() >= 2 && (u::starts_with(a.pos[0], "/dev/vd") || u::starts_with(a.pos[0], "/dev/sd") || u::starts_with(a.pos[0], "UUID=") || u::starts_with(a.pos[0], "LABEL="))) {
        if (need_root("mount")) return 1;
        return disk_mount(a.pos[0], a.pos[1], uid) ? 32 : 0;
    }
    if (a.pos.empty()) {
        mount_info_t mi[32];
        int n = sys_getmounts(mi, 32);
        for (int i = 0; i < n; i++) u::out("%s em %s tipo %s (%s)\n", mi[i].source, mi[i].path, mi[i].fstype, mi[i].flags & 1 ? "ro" : "rw");
        return 0;
    }
    std::string type = a.val('t', "tmpfs");
    std::string src = a.pos.size() > 1 ? a.pos[0] : type;
    std::string target = a.pos.back();
    int r = sys_mount(type.c_str(), target.c_str(), src.c_str());
    if (r < 0) {
        u::err("mount: %s: %s\n", target.c_str(), u::strerr(r).c_str());
        return 1;
    }
    return 0;
}

int cmd_umount(int argc, char **argv) {
    if (argc < 2) {
        u::err("uso: umount ponto\n");
        return 2;
    }
    std::string target = argv[1];
    if (u::starts_with(target, "/dev/vd") || u::starts_with(target, "/dev/sd")) {  // the device of a virtual disk: where it is mounted
        target = disk_mountpoint(target);
        if (target.empty()) {
            u::err("umount: %s: nao esta montado\n", argv[1]);
            return 32;
        }
    }
    int r = sys_umount(target.c_str());
    if (r < 0) {
        if (r == -EBUSY) u::err("umount: %s: em uso (feche os arquivos e programas que usam essa pasta)\n", target.c_str());
        else u::err("umount: %s: %s\n", argv[1], u::strerr(r).c_str());
        return 1;
    }
    return 0;
}

static int power(const char *prog, int mode) {
    if (need_root(prog)) return 1;
    sys_sync();
    u::out("\n" C_BOLD "%s" C_RESET "\n", mode == K_POWER_REBOOT ? u::tr("O sistema vai reiniciar agora.") : "O sistema vai desligar agora.");
    int r = sys_reboot(mode);
    if (r < 0) {
        u::err("%s: %s\n", prog, u::strerr(r).c_str());
        return 1;
    }
    sys_sleep_ms(5000);
    return 0;
}

int cmd_reboot(int, char **) { return power("reboot", K_POWER_REBOOT); }
int cmd_shutdown(int argc, char **argv) {
    if (argc > 1 && !strcmp(argv[1], "-r")) return power("shutdown", K_POWER_REBOOT);
    return power(argv[0], K_POWER_HALT);
}

int cmd_dmesg(int, char **) {
    std::string d;
    int r = u::read_file("/proc/dmesg", d);
    if (r < 0) return 1;
    u::write_str(1, d);
    return 0;
}

static std::string fmt_uptime() {
    int64_t s = sys_uptime() / 1000;
    int d = (int)(s / 86400), h = (int)(s % 86400 / 3600), m = (int)(s % 3600 / 60);
    if (d) return u::fmt("%d dia(s), %02d:%02d", d, h, m);
    if (h) return u::fmt("%d h %02d min", h, m);
    return u::fmt("%d min %02d s", m, (int)(s % 60));
}

int cmd_uptime(int, char **) {
    static proc_info_t pl[256];
    int n = sys_proclist(pl, 256);
    u::out("%s ligado ha %s, %d processo(s)\n", u::time_string((int64_t)time(nullptr), "%H:%M:%S").c_str(), fmt_uptime().c_str(), n);
    return 0;
}

int cmd_hostname(int argc, char **argv) {
    sys_umask(022);  // system files must be readable by everyone
    if (argc > 1) {
        if (need_root("hostname")) return 1;
        std::string n = argv[1];
        for (char c : n)
            if (!(isalnum((unsigned char)c) || c == '-')) {
                u::err("hostname: nome invalido\n");
                return 1;
            }
        int r = u::write_file("/etc/hostname", n + "\n");
        if (r < 0) {
            u::err("hostname: %s\n", u::strerr(r).c_str());
            return 1;
        }
        return 0;
    }
    std::string h;
    u::read_file("/etc/hostname", h);
    u::out("%s\n", u::trim(h).c_str());
    return 0;
}

int cmd_sync(int, char **) {
    sys_sync();
    return 0;
}

int cmd_shieldfetch(int, char **) {
    std::string model, host, bat, mem;
    std::string info;
    u::read_file("/sys/devices/model", info);
    for (auto &ln : u::split(info, '\n'))
        if (u::starts_with(ln, "model=")) model = ln.substr(6);
    u::read_file("/etc/hostname", host);
    u::read_file("/sys/class/power_supply/battery/capacity", bat);
    std::string meminfo;
    u::read_file("/proc/meminfo", meminfo);
    long total = 0, avail = 0;
    for (auto &ln : u::split(meminfo, '\n')) {
        if (u::starts_with(ln, "MemTotal:")) total = atol(ln.c_str() + 9);
        if (u::starts_with(ln, "MemAvailable:")) avail = atol(ln.c_str() + 13);
    }
    std::vector<kdirent_t> pk;
    u::list_dir("/var/lib/spi/installed", pk);
    int pkgs = 0;
    for (auto &e : pk)
        if (u::ends_with(e.name, ".manifest")) pkgs++;
    char un[256];
    sys_uname(un, sizeof un);
    auto f = u::split_ws(un);
    const char *logo[] = {
        "      .--''--.      ",
        " .---'        '---. ",
        " |                | ",
        " |     SHIELD     | ",
        " |       OS       | ",
        "  \\              /  ",
        "   \\            /   ",
        "    '.        .'    ",
        "      '--..--'      ",
    };
    std::string user = u::username(sys_getuid());
    std::vector<std::string> lines = {
        std::string(C_BOLD C_CYAN) + user + "@" + u::trim(host) + C_RESET,
        "-----------------------",
        std::string(C_BOLD "SO:      " C_RESET) + SHIELD_OS_NAME + " " + SHIELD_OS_VERSION + " (" + SHIELD_CODENAME + ")",
        std::string(C_BOLD "Nucleo:  " C_RESET) + SHIELD_KERNEL_NAME + " " + (f.size() > 5 ? f[5] : ""),
        std::string(C_BOLD "Ligado:  " C_RESET) + fmt_uptime(),
        std::string(C_BOLD "Pacotes: " C_RESET) + std::to_string(pkgs) + " (spi)",
        std::string(C_BOLD "Shell:   " C_RESET) + "shsh",
        std::string(C_BOLD "Memoria: " C_RESET) + u::human_size((uint64_t)(total - avail) * 1024) + " / " + u::human_size((uint64_t)total * 1024),
        std::string(C_BOLD "Aparelho:" C_RESET) + " " + (model.empty() ? "?" : model) + (bat.empty() ? "" : "  bateria " + u::trim(bat) + "%"),
    };
    for (size_t i = 0; i < 9; i++)
        u::out(C_BOLD C_CYAN "%s" C_RESET " %s\n", logo[i], i < lines.size() ? lines[i].c_str() : "");
    return 0;
}
