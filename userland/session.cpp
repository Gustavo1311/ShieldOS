// Shield OS - graphical session.
// The interface (Java) never talks directly to the kernel: each request arrives here and runs
// with the identity of whoever logged in, under the same permissions as any program.
#include "session.h"
#include "appwin.h"
#include "ulib.h"
#include "spi_format.h"
#include <cstdlib>
#include <cstring>
#include <algorithm>
#include <set>

extern "C" {
#include "shield/session.h"
}

namespace {

int terms[KTTYS];  // shell of each tab of the Terminal
std::map<int64_t, int> programs;  // open windows of programs made with Shield Tools

// "title.en" in the manifest when the system is in English
std::string local(const spi::Manifest &m, const std::string &key) {
    std::string t = m.get(key + "." + u::locale());
    return t.empty() ? m.get(key) : t;
}

void field(std::string &o, const std::string &s) {
    o += s;
    o += '\0';
}

std::vector<std::string> normal_users() {
    std::string data;
    std::vector<std::string> v;
    u::read_file("/etc/passwd", data);
    for (auto &ln : u::split(data, '\n')) {
        auto f = u::split(ln, ':', false);
        if (f.size() < 3) continue;
        long uid = atol(f[2].c_str());
        if (uid >= 1000 && uid < 60000) v.push_back(f[0]);
    }
    return v;
}

// checks the password without opening the 5 minute sudo window for the session
int check_password(const std::string &user, const std::string &pass) {
    void *saved = ksession_root_begin();
    int r = sys_auth(user.c_str(), pass.c_str());
    ksession_root_end(saved);
    return r;
}

std::string strip_ansi(const std::string &s) {
    std::string o;
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] == '\033' && i + 1 < s.size() && s[i + 1] == '[') {
            i += 2;
            while (i < s.size() && !(s[i] >= 0x40 && s[i] <= 0x7e)) i++;
            continue;
        }
        o += s[i];
    }
    return o;
}

// runs a program with input and output through pipes (passwords never go in arguments)
int capture(const std::vector<std::string> &argv, int uid, const std::string &input, std::string &out) {
    int in[2], po[2];
    if (argv.empty()) return -EINVAL;
    if (sys_pipe(in) < 0) return -EMFILE;
    if (sys_pipe(po) < 0) {
        sys_close(in[0]);
        sys_close(in[1]);
        return -EMFILE;
    }
    int pid = u::spawn(argv, uid, in[0], po[1], po[1], 0);
    sys_close(in[0]);
    sys_close(po[1]);
    if (pid < 0) {
        sys_close(in[1]);
        sys_close(po[0]);
        out = u::strerr(pid);
        return pid;
    }
    if (!input.empty()) sys_write(in[1], input.data(), input.size());
    sys_close(in[1]);
    u::read_fd_all(po[0], out);
    sys_close(po[0]);
    out = strip_ansi(out);
    int st = 0;
    int r = sys_waitpid(pid, &st, 0);
    return r < 0 ? r : st;
}

void term_stop(int n) {
    int &shell = terms[n];
    if (!shell) return;
    // ends the shell and everything born from it
    static proc_info_t pl[128];
    int count = sys_proclist(pl, 128);
    std::set<int> tree = {shell};
    for (bool grew = true; grew;) {
        grew = false;
        for (int i = 0; i < count; i++)
            if (tree.count(pl[i].ppid) && tree.insert(pl[i].pid).second) grew = true;
    }
    for (int pid : tree) sys_kill(pid, K_SIGKILL);
    for (int i = 0; i < 30; i++) {
        int st;
        if (sys_waitpid(shell, &st, 1) != 0) break;
        sys_sleep_ms(50);
    }
    shell = 0;
}

bool term_alive(int n) {
    int st;
    if (terms[n] && sys_waitpid(terms[n], &st, 1) != 0) terms[n] = 0;
    return terms[n] != 0;
}

int term_start(int n) {
    if (term_alive(n)) return 0;
    int r = ksession_tty(n, 1);
    if (r < 0) return r;
    int tty = sys_open("/dev/tty", K_O_RDWR, 0);
    if (tty < 0) return tty;
    int pid = u::spawn({"sh", "-l"}, -1, tty, tty, tty, 0, "/bin/sh");
    sys_close(tty);
    if (pid < 0) return pid;
    terms[n] = pid;
    sys_tcsetpgrp(pid);
    return 0;
}

void program_stop(int64_t win) {
    auto it = programs.find(win);
    if (it == programs.end()) return;
    appwin::close(win);
    sys_kill(it->second, K_SIGKILL);
    for (int i = 0; i < 20; i++) {
        int st;
        if (sys_waitpid(it->second, &st, 1) != 0) break;
        sys_sleep_ms(20);
    }
    programs.erase(it);
}

void logout() {
    if (!ksession_active()) return;
    for (int i = 0; i < KTTYS; i++) term_stop(i);
    while (!programs.empty()) program_stop(programs.begin()->first);
    vault_lock_user(sys_getuid(), true);
    sys_audit("logout", "gui");
    ksession_close();
}

const char *LAST_USER = "/etc/shield/last_user";

// Unlocking by fingerprint or face: Android only hands over the code after recognizing the person.
// Only its SHA-256 stays here, by account number. "weak" (simple face) does not start a session.
std::string bio_file(uint32_t uid, const std::string &kind) { return u::fmt("/etc/shield/bio/%u.", uid) + kind; }

bool bio_check(const std::string &user, const std::string &kind, const std::string &token) {
    kpasswd_t pw;
    std::string want;
    if (token.size() != 32 || (kind != "strong" && kind != "weak")) return false;
    if (sys_getpwnam(user.c_str(), &pw) < 0) return false;
    void *saved = ksession_root_begin();
    u::read_file(bio_file(pw.uid, kind), want);
    std::string got = u::sha256_hex(token);
    unsigned diff = want.size() != got.size();
    for (size_t i = 0; !diff && i < got.size(); i++) diff |= (unsigned)(want[i] ^ got[i]);
    sys_audit(diff ? "bio.fail" : "bio.ok", ("user=" + user).c_str());
    ksession_root_end(saved);
    return !diff;
}

int bio_set(const std::string &kind, const std::string &token) {
    if (kind != "strong" && kind != "weak") return -EINVAL;
    if (!token.empty() && token.size() != 32) return -EINVAL;
    uint32_t uid = sys_getuid();
    void *saved = ksession_root_begin();
    int r = 0;
    if (token.empty()) {
        sys_unlink(bio_file(uid, kind).c_str());
    } else {
        sys_mkdir("/etc/shield/bio", 0700);
        r = u::write_file(bio_file(uid, kind), u::sha256_hex(token), false, 0600);
    }
    sys_audit(token.empty() ? "bio.off" : "bio.on", u::fmt("uid=%u kind=%s", uid, kind.c_str()).c_str());
    ksession_root_end(saved);
    return r < 0 ? r : 0;
}

bool is_admin(const std::string &user) {
    std::string data;
    u::read_file("/etc/group", data);
    for (auto &ln : u::split(data, '\n')) {
        auto f = u::split(ln, ':', false);
        if (f.size() < 4 || f[0] != "wheel") continue;
        auto m = u::split(f[3], ',');
        return std::find(m.begin(), m.end(), user) != m.end();
    }
    return false;
}

int login(const std::string &user, const std::string &pass, const std::string &token = "") {
    kpasswd_t pw;
    auto users = normal_users();
    if (std::find(users.begin(), users.end(), user) == users.end()) return -EACCES;
    int r = token.empty() ? check_password(user, pass) : bio_check(user, "strong", token) ? 0 : -EACCES;
    if (r < 0) return r;
    logout();
    void *saved = ksession_root_begin();
    u::write_file(LAST_USER, user + "\n");
    sys_user_data(user.c_str());  // /data/System/<user> and /data/user/<user>
    ksession_root_end(saved);
    if (sys_getpwnam(user.c_str(), &pw) < 0) return -EACCES;
    r = ksession_open(pw.uid);
    if (r < 0) return r;
    for (int i = 0; i < 3; i++) sys_open("/dev/null", K_O_RDWR, 0);  // stdin, stdout, stderr
    sys_audit("login.ok", "gui");
    return 0;
}

void list_packages(std::string &out) {
    std::set<std::string> have;
    std::vector<kdirent_t> ents;
    auto emit = [&](const spi::Manifest &m, const std::string &state, const std::string &file) {
        std::string granted;
        u::read_file("/etc/spi/perms/" + m.get("name"), granted);
        std::string g;
        for (auto &p : u::split_ws(granted)) g += (g.empty() ? "" : ",") + p;
        for (auto k : {"name", "version", "description", "author", "permissions", "title"}) field(out, local(m, k));
        field(out, g);
        field(out, state);
        field(out, file);
    };
    u::list_dir("/var/lib/spi/installed", ents);
    for (auto &e : ents) {
        std::string raw, err;
        spi::Manifest m;
        if (!u::ends_with(e.name, ".manifest")) continue;
        if (u::read_file(u::join("/var/lib/spi/installed", e.name), raw) < 0 || !spi::Manifest::parse(raw, m, err)) continue;
        have.insert(m.get("name"));
        emit(m, "installed", "");
    }
    ents.clear();
    u::list_dir("/var/cache/spi", ents);
    for (auto &e : ents) {
        std::string blob, err;
        spi::Package p;
        if (!u::ends_with(e.name, ".spi")) continue;
        if (u::read_file(u::join("/var/cache/spi", e.name), blob) < 0 || !spi::parse(blob, p, err)) continue;
        if (have.insert(p.manifest.get("name")).second) emit(p.manifest, "available", u::join("/var/cache/spi", e.name));
    }
}

}  // namespace

// Shortcut and code of an app with a window, only if the signature matches the key of the APK.
// module: only the parts of the system, always from /usr.
static int signed_app(const std::string &id, const std::string &key, bool module, std::string &out) {
    std::string desk, dex, sig;
    uint8_t pk[32], s[64], msg[64];
    if (!spi::valid_pkg_name(id) || key.size() != 64 || !spi::from_hex(key, pk, 32)) return -EINVAL;
    int r = u::read_file("/usr/share/applications/" + id + ".app", desk);
    if (r == 0 && module && ("\n" + desk).find("\nmodule=") == std::string::npos) return -EPERM;
    // the package may have been installed in another folder
    std::string base = "/usr", pre;
    if (!module && u::read_file("/var/lib/spi/installed/app-" + id + ".prefix", pre) == 0 && !u::trim(pre).empty()) base = u::trim(pre);
    if (r == 0) r = u::read_file(base + "/lib/apps/" + id + ".dex", dex);
    if (r == 0) r = u::read_file(base + "/lib/apps/" + id + ".sig", sig);
    if (r < 0) return r;
    sha256(desk.data(), desk.size(), msg);
    sha256(dex.data(), dex.size(), msg + 32);
    if (!spi::from_hex(u::trim(sig), s, 64) || ed25519_verify(s, msg, 64, pk) != 0) {
        sys_audit("app.reject", ("id=" + id).c_str());
        return -EPERM;
    }
    field(out, desk);
    out += dex;
    return 0;
}

int session_call(const std::vector<std::string> &a, std::string &out) {
    if (a.empty()) return -EINVAL;
    const std::string &op = a[0];
    auto arg = [&](size_t i) { return i < a.size() ? a[i] : std::string(); };

    // ----- before login -----
    if (op == "state") {
        field(out, u::exists("/run/boot-complete") ? "1" : "0");
        // last used account first
        auto users = normal_users();
        std::string last;
        void *saved = ksession_root_begin();
        u::read_file(LAST_USER, last);
        ksession_root_end(saved);
        std::stable_partition(users.begin(), users.end(), [&](const std::string &n) { return n == u::trim(last); });
        for (auto &n : users) field(out, n);
        return 0;
    }
    if (op == "setup") {
        // only exists while there is no account
        if (!normal_users().empty()) return -EPERM;
        if (arg(2).size() < 6) return -EINVAL;
        void *saved = ksession_root_begin();
        if (arg(3) == "en" || arg(3) == "pt") {
            u::write_file("/etc/shield/locale", arg(3) + "\n");
            u::load_locale();
        }
        int r = sys_useradd(arg(1).c_str(), arg(2).c_str(), 1);
        if (r >= 0) u::give_kept_backups(arg(1));  // the backups kept by Ajustes > Restaurar (factory-reset)
        ksession_root_end(saved);
        return r < 0 ? r : 0;
    }
    if (op == "module") {
        // module <id> <key>: parts of the system itself (lock screen, home screen, touch), needed
        // before anyone logs in. Only signed code whose shortcut says it is a module.
        void *saved = ksession_root_begin();
        int r = signed_app(arg(1), arg(2), true, out);
        ksession_root_end(saved);
        return r;
    }
    if (op == "base") {
        // base i18n | icons: the translations and icons of the interface (package shield-base, and any package
        // that brings its own), read by the app instead of the copies inside the APK. Needed before login.
        bool icons = arg(1) == "icons";
        if (!icons && arg(1) != "i18n") return -EINVAL;
        std::string dir = icons ? "/usr/share/shield/icons" : "/usr/share/shield/i18n", ext = icons ? ".icon" : ".tsv";
        void *saved = ksession_root_begin();
        std::vector<std::string> names;
        std::vector<kdirent_t> ents;
        u::list_dir(dir, ents);
        for (auto &e : ents) {
            std::string n = e.name;
            if (e.type == KT_REG && n.size() > ext.size() && u::ends_with(n, ext)) names.push_back(n);
        }
        std::sort(names.begin(), names.end());  // en.tsv first, then what each package adds over it
        if (!icons && std::find(names.begin(), names.end(), "en.tsv") != names.end()) {
            names.erase(std::find(names.begin(), names.end(), "en.tsv"));
            names.insert(names.begin(), "en.tsv");
        }
        size_t total = 0;
        for (auto &n : names) {
            std::string text;
            if (u::read_file(dir + "/" + n, text) < 0 || text.size() > 512 * 1024 || (total += text.size()) > 8u * 1024 * 1024) continue;
            if (icons) {
                field(out, n.substr(0, n.size() - ext.size()));
                field(out, text);
            } else {
                out += text;
                if (!text.empty() && text.back() != '\n') out += '\n';
            }
        }
        ksession_root_end(saved);
        return 0;
    }
    if (op == "login") return login(arg(1), arg(2));
    if (op == "biologin") return arg(2).empty() ? -EACCES : login(arg(1), "", arg(2));

    // ----- from here on only with an authenticated user -----
    if (!ksession_active()) return -EACCES;
    std::string me = u::username(sys_getuid());

    if (op == "unlock") return check_password(me, arg(1));
    if (op == "biounlock") return bio_check(me, arg(1), arg(2)) ? 0 : -EACCES;
    if (op == "bioset") {  // turning on requires the password; turning off (empty code) does not
        int r = arg(3).empty() ? 0 : check_password(me, arg(1));
        return r < 0 ? r : bio_set(arg(2), arg(3));
    }
    if (op == "isadmin") return sys_in_group("wheel") ? 0 : -EPERM;
    if (op == "accounts") {
        for (auto &n : normal_users()) {
            field(out, n);
            field(out, is_admin(n) ? "1" : "0");
        }
        return 0;
    }
    if (op == "logout") {
        logout();
        return 0;
    }
    if (op == "ls") {
        std::vector<kdirent_t> ents;
        int r = u::list_dir(arg(1), ents);
        if (r < 0) return r;
        for (auto &e : ents) {
            kstat_t st;
            memset(&st, 0, sizeof st);
            st.type = e.type;
            sys_stat(u::join(arg(1), e.name).c_str(), &st);
            field(out, e.name);
            field(out, e.type == KT_DIR ? "d" : e.type == KT_CHR || e.type == KT_BLK ? "c" : "f");
            field(out, std::to_string((unsigned long long)st.size));
            field(out, std::to_string((long long)st.mtime));
            field(out, u::mode_string(st.type, st.mode) + " " + u::username(st.uid));
        }
        return 0;
    }
    if (op == "read") {
        kstat_t st;
        int r = sys_stat(arg(1).c_str(), &st);
        if (r < 0) return r;
        if (st.type == KT_CHR || st.type == KT_BLK) return -EINVAL;  // endless devices (/dev/zero)
        if (st.size > 4u * 1024 * 1024) return -EFBIG;
        return u::read_file(arg(1), out);
    }
    if (op == "write") return u::write_file(arg(1), arg(2), false, 0644);
    if (op == "fd" || op == "device") {
        // fd <file> [w]: descriptor for large files; device <name>: checks and records the use of the device
        bool dev = op == "device";
        if (dev && arg(1) != "camera" && arg(1) != "microphone") return -EINVAL;
        kstat_t st;
        if (!dev && sys_stat(arg(1).c_str(), &st) == 0 && st.type != KT_REG) return -EINVAL;
        int fd = sys_open(dev ? ("/dev/" + arg(1)).c_str() : arg(1).c_str(), arg(2) == "w" ? K_O_RDWR | K_O_CREAT | K_O_TRUNC : K_O_RDONLY, 0644);
        if (fd < 0) return fd;
        int h = dev ? 0 : ksession_host_fd(fd);
        sys_close(fd);
        if (h >= 0 && !dev) out = std::to_string(h);
        return h < 0 ? h : 0;
    }
    if (op == "exists") return u::exists(arg(1)) ? 0 : -ENOENT;
    if (op == "run") return capture(std::vector<std::string>(a.begin() + std::min<size_t>(2, a.size()), a.end()), -1, arg(1), out);
    if (op == "adminok") return sys_auth_valid(sys_getuid()) ? 0 : -EACCES;
    if (op == "admin") {
        // admin <password or empty> <input> <command...>: like sudo, requires a password and the wheel group
        if (!arg(1).empty()) {
            if (sys_auth(me.c_str(), arg(1).c_str()) < 0) return -EACCES;
        } else if (!sys_auth_valid(sys_getuid())) {
            return -EACCES;
        }
        return capture(std::vector<std::string>(a.begin() + std::min<size_t>(3, a.size()), a.end()), 0, arg(2), out);
    }
    if (op == "ps") {
        static proc_info_t pl[128];
        int n = sys_proclist(pl, 128);
        for (int i = 0; i < n; i++) {
            if (pl[i].state == 'Z') continue;
            field(out, std::to_string(pl[i].pid));
            field(out, pl[i].name);
            field(out, u::username(pl[i].uid));
            field(out, pl[i].cmdline);
        }
        return 0;
    }
    if (op == "disk") {
        mount_info_t mi[32];
        int n = sys_getmounts(mi, 32);
        for (int i = 0; i < n; i++) {
            if (!mi[i].total) continue;
            field(out, mi[i].path);
            field(out, std::to_string((unsigned long long)mi[i].used));
            field(out, std::to_string((unsigned long long)mi[i].total));
        }
        return 0;
    }
    if (op == "packages") {
        list_packages(out);
        return 0;
    }
    if (op == "commands") {  // commands installed by packages
        std::string db;
        u::read_file("/var/lib/spi/owners.db", db);
        for (auto &ln : u::split(db, '\n')) {
            size_t sp = ln.find(' ');
            std::string path = sp == std::string::npos ? "" : ln.substr(sp + 1), name = u::basename(path);
            if (u::basename(u::dirname(path)) != "bin") continue;
            field(out, name);
            field(out, u::starts_with(path, "/usr/bin/") ? name : "\"" + path + "\"");
            field(out, ln.substr(0, sp));
        }
        return 0;
    }
    if (op == "pkginfo") {  // data of a .spi file for the installation assistant
        std::string blob, err;
        spi::Package p;
        int r = u::read_file(arg(1), blob);
        if (r < 0) return r;
        if (!spi::parse(blob, p, err)) {
            out = err;
            return 1;
        }
        std::string old;
        spi::Manifest m;
        if (u::read_file("/var/lib/spi/installed/" + p.manifest.get("name") + ".manifest", old) == 0) spi::Manifest::parse(old, m, err);
        for (auto k : {"name", "version", "title", "author", "description", "permissions", "relocatable"}) field(out, local(p.manifest, k));
        field(out, std::to_string(spi_trust_level(p)));
        field(out, m.get("version"));
        return 0;
    }
    if (op == "apps") {  // shortcuts of apps with a window
        std::vector<kdirent_t> ents;
        u::list_dir("/usr/share/applications", ents);
        for (auto &e : ents) {
            std::string n = e.name, raw, err;
            if (!u::ends_with(n, ".app") || u::read_file("/usr/share/applications/" + n, raw) < 0) continue;
            field(out, n.substr(0, n.size() - 4));
            field(out, raw);
        }
        return 0;
    }
    if (op == "app") {
        // app <id> <public key in hexadecimal>: returns shortcut and code, only if the
        // signature matches. The key comes from the APK, so not even root here can replace it.
        return signed_app(arg(1), arg(2), false, out);
    }
    if (op == "win_open") {  // win_open <app or file> [anon | login <https address> <way back>]: starts a program and returns its window
        std::string path = arg(1), pre;
        if (path.empty()) return -EINVAL;
        if (path[0] != '/') {
            if (!spi::valid_pkg_name(path)) return -EINVAL;
            u::read_file("/var/lib/spi/installed/app-" + path + ".prefix", pre);
            path = (u::trim(pre).empty() ? "/usr" : u::trim(pre)) + "/lib/apps/" + path + ".run";
        }
        std::string head;
        int r = u::read_file(path, head);
        if (r < 0) return r;
        // programs that draw in a window: Java ones and the signed libraries of packages (Véu, Shield GL)
        bool library = u::starts_with(head, "#!shield-native ");
        if (!library && !u::starts_with(head, "#!native javavm\n")) return -ENOEXEC;
        bool anon = arg(2) == "anon";  // another kind of window of the same program, like an anonymous tab
        // the login of Email in Véu: opens the address, and the way back (only to this phone) comes back to Email.
        // Microsoft gives back its own page for apps (nativeclient): Véu stops there and does not open it
        bool login = arg(2) == "login";
        bool back_ok = u::starts_with(arg(4), "http://127.0.0.1:") || arg(4) == "https://login.microsoftonline.com/common/oauth2/nativeclient";
        if (login && (u::trim(head) != "#!shield-native sxweb" || !u::starts_with(arg(3), "https://") || !back_ok ||
                      arg(3).find_first_of(" \t\r\n") != std::string::npos || arg(4).find_first_of(" \t\r\n") != std::string::npos))
            return -EINVAL;
        if ((anon && !library) || (!anon && !login && !arg(2).empty())) return -EINVAL;
        int64_t win = appwin::create();
        appwin::describe(win, path, anon ? "anon" : login ? "login" : "");
        std::vector<std::string> args{u::basename(path), std::to_string(win)};
        if (anon) args.push_back("--anon");
        if (login) {
            args.push_back("--login");
            args.push_back(arg(4));
            args.push_back(arg(3));
        }
        int pid = u::spawn(args, -1, -1, -1, -1, 0, path);
        if (pid < 0) {
            appwin::close(win);
            return pid;
        }
        programs[win] = pid;
        out = std::to_string(win);
        return 0;
    }
    if (op == "win_close") {
        program_stop(strtoll(arg(1).c_str(), nullptr, 10));
        return 0;
    }
    if (op == "vault") {
        std::string home = u::home();
        mount_info_t mi[32];
        int n = sys_getmounts(mi, 32);
        bool open = false;
        for (int i = 0; i < n; i++) open |= home + "/Vault" == mi[i].path;
        field(out, u::exists(home + "/.vault") ? "1" : "0");
        field(out, open ? "1" : "0");
        return 0;
    }
    if (u::starts_with(op, "term_")) {  // term_... <tab>
        int n = atoi(arg(1).c_str());
        if (n < 0 || n >= KTTYS) return -EINVAL;
        if (op == "term_start") return term_start(n);
        if (op == "term_alive") return term_alive(n) ? 0 : -ESRCH;
        if (op == "term_stop") {
            term_stop(n);
            return 0;
        }
    }
    return -ENOSYS;
}
