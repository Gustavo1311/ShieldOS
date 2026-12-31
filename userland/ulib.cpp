// Shield OS - implementation of the userland base library.
#include "ulib.h"
#include "spi_format.h"
#include <cerrno>

extern "C" {
#include "shield/crypto.h"
}
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <ctime>
#include <algorithm>

namespace u {

void write_str(int fd, const std::string &s) {
    size_t off = 0;
    while (off < s.size()) {
        ssize_t r = sys_write(fd, s.data() + off, s.size() - off);
        if (r <= 0) return;
        off += (size_t)r;
    }
}

static std::string vfmt(const char *f, va_list ap) {
    f = tr(f);
    char buf[1024];
    va_list ap2;
    va_copy(ap2, ap);
    int n = vsnprintf(buf, sizeof buf, f, ap);
    if (n < 0) {
        va_end(ap2);
        return "";
    }
    if ((size_t)n < sizeof buf) {
        va_end(ap2);
        return std::string(buf, (size_t)n);
    }
    std::string s((size_t)n + 1, '\0');
    vsnprintf(&s[0], s.size(), f, ap2);
    va_end(ap2);
    s.resize((size_t)n);
    return s;
}

void out(const char *f, ...) {
    va_list ap;
    va_start(ap, f);
    write_str(1, vfmt(f, ap));
    va_end(ap);
}

void err(const char *f, ...) {
    va_list ap;
    va_start(ap, f);
    write_str(2, vfmt(f, ap));
    va_end(ap);
}

void fdprintf(int fd, const char *f, ...) {
    va_list ap;
    va_start(ap, f);
    write_str(fd, vfmt(f, ap));
    va_end(ap);
}

std::string fmt(const char *f, ...) {
    va_list ap;
    va_start(ap, f);
    std::string s = vfmt(f, ap);
    va_end(ap);
    return s;
}

std::string strerr(int e) {
    if (e < 0) e = -e;
    switch (e) {
    case ENOENT: return u::tr("arquivo ou diretorio inexistente");
    case EACCES: return u::tr("permissao negada");
    case EPERM: return u::tr("operacao nao permitida");
    case EEXIST: return u::tr("ja existe");
    case ENOTDIR: return u::tr("nao e um diretorio");
    case EISDIR: return u::tr("e um diretorio");
    case ENOTEMPTY: return u::tr("diretorio nao esta vazio");
    case EINVAL: return u::tr("argumento invalido");
    case ENOSPC: return u::tr("sem espaco");
    case ENOMEM: return u::tr("sem memoria");
    case EBADF: return u::tr("descritor invalido");
    case EBUSY: return u::tr("recurso ocupado");
    case EXDEV: return u::tr("operacao entre sistemas de arquivos diferentes");
    case EROFS: return u::tr("sistema de arquivos somente leitura");
    case ENAMETOOLONG: return u::tr("nome muito longo");
    case ENOEXEC: return u::tr("formato executavel invalido");
    case ECHILD: return u::tr("nenhum processo filho");
    case ESRCH: return u::tr("processo inexistente");
    case EINTR: return "interrompido";
    case EPIPE: return u::tr("pipe quebrado");
    case ENODEV: return u::tr("dispositivo indisponivel");
    case ENOSYS: return u::tr("funcao nao suportada");
    case EHOSTUNREACH: return u::tr("bloqueado pelo firewall");
    case ENOTTY: return u::tr("nao e um terminal");
    case EAGAIN: return u::tr("recurso temporariamente indisponivel");
    case EFBIG: return u::tr("arquivo muito grande");
    case EKEYREJECTED: return u::tr("recusado: o arquivo foi alterado depois de instalado");
    case EIO: return u::tr("erro de entrada/saida");
    default: return fmt("erro %d", e);
    }
}

int read_fd_all(int fd, std::string &out) {
    char buf[8192];
    out.clear();
    for (;;) {
        ssize_t r = sys_read(fd, buf, sizeof buf);
        if (r < 0) return (int)r;
        if (r == 0) break;
        out.append(buf, (size_t)r);
    }
    return 0;
}

int read_file(const std::string &path, std::string &out) {
    int fd = sys_open(path.c_str(), K_O_RDONLY, 0);
    if (fd < 0) return fd;
    int r = read_fd_all(fd, out);
    sys_close(fd);
    return r;
}

int write_file(const std::string &path, const std::string &data, bool append, uint32_t mode) {
    int fd = sys_open(path.c_str(), K_O_WRONLY | K_O_CREAT | (append ? K_O_APPEND : K_O_TRUNC), mode);
    if (fd < 0) return fd;
    size_t off = 0;
    while (off < data.size()) {
        ssize_t r = sys_write(fd, data.data() + off, data.size() - off);
        if (r <= 0) {
            sys_close(fd);
            return r < 0 ? (int)r : -EIO;
        }
        off += (size_t)r;
    }
    sys_close(fd);
    return 0;
}

bool read_line(int fd, std::string &line) {
    line.clear();
    char c;
    for (;;) {
        ssize_t r = sys_read(fd, &c, 1);
        if (r <= 0) return !line.empty();
        if (c == '\n') return true;
        line += c;
    }
}

std::string read_password(const std::string &prompt) {
    int off = 0, on = 1;
    write_str(1, tr(prompt.c_str()));
    sys_ioctl(0, K_IOC_ECHO, &off);
    std::string s;
    read_line(0, s);
    sys_ioctl(0, K_IOC_ECHO, &on);
    write_str(1, "\n");
    if (!s.empty() && s.back() == '\r') s.pop_back();
    return s;
}

std::string ask(const std::string &prompt) {
    write_str(1, tr(prompt.c_str()));
    std::string s;
    read_line(0, s);
    if (!s.empty() && s.back() == '\r') s.pop_back();
    return trim(s);
}

bool confirm(const std::string &prompt) {
    std::string a = lower(ask(prompt + " [s/N] "));
    return a == "s" || a == "sim" || a == "y" || a == "yes";
}

std::vector<std::string> split(const std::string &s, char sep, bool skip_empty) {
    std::vector<std::string> v;
    std::string cur;
    for (char c : s) {
        if (c == sep) {
            if (!cur.empty() || !skip_empty) v.push_back(cur);
            cur.clear();
        } else {
            cur += c;
        }
    }
    if (!cur.empty() || !skip_empty) v.push_back(cur);
    return v;
}

std::vector<std::string> split_ws(const std::string &s) {
    std::vector<std::string> v;
    std::string cur;
    for (char c : s) {
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
            if (!cur.empty()) v.push_back(cur);
            cur.clear();
        } else {
            cur += c;
        }
    }
    if (!cur.empty()) v.push_back(cur);
    return v;
}

std::string trim(const std::string &s) {
    size_t a = s.find_first_not_of(" \t\r\n");
    if (a == std::string::npos) return "";
    size_t b = s.find_last_not_of(" \t\r\n");
    return s.substr(a, b - a + 1);
}

bool starts_with(const std::string &s, const std::string &p) { return s.compare(0, p.size(), p) == 0; }
bool ends_with(const std::string &s, const std::string &p) {
    return s.size() >= p.size() && s.compare(s.size() - p.size(), p.size(), p) == 0;
}

std::string basename(const std::string &p) {
    std::string s = p;
    while (s.size() > 1 && s.back() == '/') s.pop_back();
    size_t i = s.rfind('/');
    return i == std::string::npos ? s : s.substr(i + 1);
}

std::string dirname(const std::string &p) {
    std::string s = p;
    while (s.size() > 1 && s.back() == '/') s.pop_back();
    size_t i = s.rfind('/');
    if (i == std::string::npos) return ".";
    if (i == 0) return "/";
    return s.substr(0, i);
}

std::string join(const std::string &a, const std::string &b) {
    if (b.empty()) return a;
    if (b[0] == '/') return b;
    if (a.empty()) return b;
    return a.back() == '/' ? a + b : a + "/" + b;
}

std::string lower(const std::string &s) {
    std::string r = s;
    for (auto &c : r) c = (char)tolower((unsigned char)c);
    return r;
}

size_t width(const std::string &s) {
    size_t n = 0;
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] == '\033') {
            while (i < s.size() && !isalpha((unsigned char)s[i])) i++;
            continue;
        }
        if (((unsigned char)s[i] & 0xc0) != 0x80) n++;
    }
    return n;
}

std::string pad(const std::string &s, size_t w) {
    size_t n = width(s);
    return n >= w ? s : s + std::string(w - n, ' ');
}

std::string columns(const std::vector<std::string> &names, const std::vector<std::string> &shown, size_t screen) {
    size_t n = names.size(), rows = n, cols = 1;
    if (n == 0) return "";
    std::vector<size_t> w(n), colw(1, 0);
    for (size_t i = 0; i < n; i++) w[i] = width(names[i]);
    for (size_t c = n; c >= 1; c--) {
        size_t r = (n + c - 1) / c;
        if ((n + r - 1) / r != c) continue;  // the same rows with fewer columns: that one is tried next
        std::vector<size_t> cw(c, 0);
        for (size_t i = 0; i < n; i++) cw[i / r] = std::max(cw[i / r], w[i]);
        size_t total = 0;
        for (size_t k = 0; k < c; k++) total += cw[k] + (k + 1 < c ? 2 : 0);
        if (total <= screen || c == 1) {
            rows = r, cols = c, colw = cw;
            break;
        }
    }
    std::string out;
    for (size_t r = 0; r < rows; r++) {
        for (size_t c = 0; c < cols; c++) {
            size_t i = c * rows + r;
            if (i >= n) break;
            out += shown.size() == n ? shown[i] : names[i];
            if (c + 1 < cols && i + rows < n) out += std::string(colw[c] - w[i] + 2, ' ');
        }
        out += '\n';
    }
    return out;
}

std::string getenv(const char *name, const std::string &def) {
    const char *v = sys_getenv(name);
    return v ? std::string(v) : def;
}

std::string cwd() {
    char buf[SHIELD_PATH_MAX];
    sys_getcwd(buf, sizeof buf);
    return buf;
}

std::string home() {
    std::string h = getenv("HOME");
    if (!h.empty()) return h;
    kpasswd_t pw;
    if (sys_getpwuid(sys_getuid(), &pw) == 0) return pw.home;
    return "/";
}

std::string username(uint32_t uid) {
    kpasswd_t pw;
    if (sys_getpwuid(uid, &pw) == 0) return pw.name;
    return std::to_string(uid);
}

static std::vector<std::vector<std::string>> group_lines() {
    std::string data;
    std::vector<std::vector<std::string>> v;
    if (read_file("/etc/group", data) < 0) return v;
    for (auto &ln : split(data, '\n')) {
        if (ln.empty() || ln[0] == '#') continue;
        auto f = split(ln, ':', false);
        if (f.size() >= 3) v.push_back(f);
    }
    return v;
}

std::string groupname(uint32_t gid) {
    for (auto &f : group_lines())
        if ((uint32_t)strtoul(f[2].c_str(), nullptr, 10) == gid) return f[0];
    return std::to_string(gid);
}

long group_gid(const std::string &name) {
    for (auto &f : group_lines())
        if (f[0] == name) return strtol(f[2].c_str(), nullptr, 10);
    return -1;
}

long user_uid(const std::string &name) {
    kpasswd_t pw;
    if (sys_getpwnam(name.c_str(), &pw) == 0) return pw.uid;
    return -1;
}

bool is_root() { return sys_getuid() == 0; }

bool exists(const std::string &p) {
    kstat_t st;
    return sys_stat(p.c_str(), &st) == 0;
}

bool is_dir(const std::string &p) {
    kstat_t st;
    return sys_stat(p.c_str(), &st) == 0 && st.type == KT_DIR;
}

int mkdir_p(const std::string &path, uint32_t mode) {
    char abs[SHIELD_PATH_MAX];
    int r = sys_realpath(path.c_str(), abs, sizeof abs);
    if (r < 0) return r;
    std::string cur;
    for (auto &part : split(abs, '/')) {
        cur += "/" + part;
        if (is_dir(cur)) continue;
        r = sys_mkdir(cur.c_str(), mode);
        if (r < 0 && r != -EEXIST) return r;
    }
    return 0;
}

int remove_tree(const std::string &path) {
    kstat_t st;
    int r = sys_stat(path.c_str(), &st);
    if (r < 0) return r;
    if (st.type == KT_DIR) {
        std::vector<kdirent_t> ents;
        r = list_dir(path, ents, false);
        if (r < 0) return r;
        for (auto &e : ents) {
            r = remove_tree(join(path, e.name));
            if (r < 0) return r;
        }
        return sys_rmdir(path.c_str());
    }
    return sys_unlink(path.c_str());
}

void give_kept_backups(const std::string &user) {
    kpasswd_t pw;
    if (sys_getpwnam(user.c_str(), &pw) < 0) return;
    const std::string kept = "/var/lib/shield-backup/guardados", mine = std::string(pw.home) + "/Backup";
    std::vector<kdirent_t> ents;
    if (list_dir(kept, ents) < 0) return;
    for (auto &e : ents) {
        std::string n = e.name;
        if (e.type != KT_REG || !ends_with(n, ".sbk")) continue;
        if (sys_mkdir(mine.c_str(), 0700) == 0) sys_chown(mine.c_str(), (int)pw.uid, (int)pw.gid);
        std::string to = mine + "/" + n;
        if (sys_rename((kept + "/" + n).c_str(), to.c_str()) == 0) sys_chown(to.c_str(), (int)pw.uid, (int)pw.gid);
    }
    sys_rmdir(kept.c_str());
}

int list_dir(const std::string &path, std::vector<kdirent_t> &out, bool sorted) {
    kdirent_t *list = nullptr;
    int n = 0;
    int r = sys_readdir(path.c_str(), &list, &n);
    if (r < 0) return r;
    out.assign(list, list + n);
    sys_freedir(list);
    if (sorted)
        std::sort(out.begin(), out.end(), [](const kdirent_t &a, const kdirent_t &b) { return strcmp(a.name, b.name) < 0; });
    return 0;
}

std::string hex(const uint8_t *b, size_t n) {
    static const char *hx = "0123456789abcdef";
    std::string s;
    s.reserve(n * 2);
    for (size_t i = 0; i < n; i++) {
        s += hx[b[i] >> 4];
        s += hx[b[i] & 15];
    }
    return s;
}

std::string hex(const std::string &s) { return hex((const uint8_t *)s.data(), s.size()); }

bool unhex(const std::string &h, std::vector<uint8_t> &out) {
    out.clear();
    if (h.size() % 2) return false;
    for (size_t i = 0; i < h.size(); i += 2) {
        auto v = [](char c) -> int {
            if (c >= '0' && c <= '9') return c - '0';
            if (c >= 'a' && c <= 'f') return c - 'a' + 10;
            if (c >= 'A' && c <= 'F') return c - 'A' + 10;
            return -1;
        };
        int a = v(h[i]), b = v(h[i + 1]);
        if (a < 0 || b < 0) return false;
        out.push_back((uint8_t)(a * 16 + b));
    }
    return true;
}

std::string human_size(uint64_t n) {
    const char *units[] = {"B", "K", "M", "G", "T"};
    double v = (double)n;
    int i = 0;
    while (v >= 1024 && i < 4) {
        v /= 1024;
        i++;
    }
    if (i == 0) return fmt("%lluB", (unsigned long long)n);
    return fmt("%.1f%s", v, units[i]);
}

std::string mode_string(int type, uint32_t mode) {
    std::string s;
    s += type == KT_DIR ? 'd' : type == KT_CHR ? 'c' : type == KT_BLK ? 'b' : '-';
    const char *rwx = "rwxrwxrwx";
    for (int i = 0; i < 9; i++) s += (mode & (0400 >> i)) ? rwx[i] : '-';
    if (mode & 01000) s[9] = (mode & 1) ? 't' : 'T';
    return s;
}

std::string time_string(int64_t t, const char *f) {
    time_t tt = (time_t)t;
    struct tm tm;
    localtime_r(&tt, &tm);
    char buf[64];
    strftime(buf, sizeof buf, f, &tm);
    return buf;
}

std::string sha256_hex(const std::string &data) {
    uint8_t h[32];
    sha256(data.data(), data.size(), h);
    return hex(h, 32);
}

std::string resolve_cmd(const std::string &name) {
    if (name.empty()) return "";
    if (name.find('/') != std::string::npos) return exists(name) ? name : "";
    std::string path = getenv("PATH", "/bin:/sbin:/usr/bin:/usr/sbin");
    for (auto &dir : split(path, ':')) {
        std::string full = join(dir, name);
        kstat_t st;
        if (sys_stat(full.c_str(), &st) == 0 && st.type == KT_REG) return full;
    }
    return "";
}

int spawn(const std::vector<std::string> &argv, int uid, int fd_in, int fd_out, int fd_err, int pgid,
          const std::string &path) {
    std::string p = path.empty() ? resolve_cmd(argv[0]) : path;
    if (p.empty()) return -ENOENT;
    std::vector<char *> av;
    for (auto &a : argv) av.push_back(const_cast<char *>(a.c_str()));
    av.push_back(nullptr);
    spawn_opts_t o;
    memset(&o, 0, sizeof o);
    o.path = p.c_str();
    o.argc = (int)argv.size();
    o.argv = av.data();
    o.fd_in = fd_in;
    o.fd_out = fd_out;
    o.fd_err = fd_err;
    o.pgid = pgid;
    o.uid = uid;
    return sys_spawn(&o);
}

int run(const std::vector<std::string> &argv, int uid, int fd_in, int fd_out, int fd_err) {
    int pid = spawn(argv, uid, fd_in, fd_out, fd_err, -1);
    if (pid < 0) return pid;
    int st = 0;
    while (sys_waitpid(pid, &st, 0) == -EINTR) {
        if (sys_interrupted()) return 128 + K_SIGTERM;
    }
    return st;
}

bool interrupted() { return sys_interrupted() != 0; }

const char *arch() {
#if defined(__aarch64__)
    return "arm64";
#elif defined(__arm__)
    return "arm";
#else
    return "x64";
#endif
}

struct Bar {
    int64_t start, drawn;
    long from;
    bool show, speed;
};
static thread_local Bar bar;

void bar_start(bool quiet, long from, bool speed) {
    bar = {sys_uptime(), 0, from, !quiet && sys_ioctl(1, K_IOC_ISATTY, nullptr) == 1, speed};
}

int bar_step(long done, long total) {
    if (total <= 0 || done > total) return -1;
    int64_t now = sys_uptime(), spent = now - bar.start, fresh = done - bar.from, left = fresh > 0 ? spent * (total - done) / fresh : 0;
    int pct = (int)((int64_t)done * 100 / total), secs = (int)std::min<int64_t>((left + 999) / 1000, 99999);
    if (bar.show && (done == total || !bar.drawn || now - bar.drawn >= 100)) {
        bar.drawn = now;
        std::string end = fmt(" %3d%%", pct);
        if (bar.speed && fresh > 0 && spent > 0) end += "  " + human_size((uint64_t)(fresh * 1000 / spent)) + "/s";
        if (fresh > 0 && done < total) end += secs < 60 ? fmt("  restante: %d s", secs) : fmt("  restante: %d min %d s", secs / 60, secs % 60);
        int size[2] = {80, 24};
        sys_ioctl(1, K_IOC_WINSZ, size);
        int w = std::max(4, std::min(30, size[0] - (bar.speed ? 40 : 28))), full = w * pct / 100;  // room for the text
        write_str(1, "\r\033[K\033[42m" + std::string(full, ' ') + "\033[100m" + std::string(w - full, ' ') + C_RESET + end + (done == total ? "\n" : ""));
    }
    return pct | secs << 8;
}

std::string config_get(const std::string &file, const std::string &key, const std::string &def) {
    std::string data;
    if (read_file(file, data) < 0) return def;
    std::string val = def;
    for (auto &ln : split(data, '\n')) {
        std::string t = trim(ln);
        if (t.empty() || t[0] == '#') continue;
        size_t eq = t.find('=');
        if (eq == std::string::npos) continue;
        if (trim(t.substr(0, eq)) == key) val = trim(t.substr(eq + 1));
    }
    return val;
}

Args::Args(int argc, char **argv, const char *with_value) {
    bool end = false;
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        if (!end && a == "--") {
            end = true;
            continue;
        }
        if (!end && a.size() > 1 && a[0] == '-' && !(a[1] >= '0' && a[1] <= '9')) {
            for (size_t k = 1; k < a.size(); k++) {
                char c = a[k];
                if (strchr(with_value, c)) {
                    std::string v = a.substr(k + 1);
                    if (v.empty() && i + 1 < argc) v = argv[++i];
                    vals[c] = v;
                    flags += c;
                    break;
                }
                flags += c;
            }
        } else {
            pos.push_back(a);
        }
    }
}

bool Args::has(char c) const { return flags.find(c) != std::string::npos; }
std::string Args::val(char c, const std::string &def) const {
    auto it = vals.find(c);
    return it == vals.end() ? def : it->second;
}

int tor_start(int (*step)(long done, long total), int (*install)()) {
    const char *lib = "/usr/lib/tor/libtor.so.gz";
    std::string data, sig, tag = std::string("tor:") + arch();
    if (!exists(lib) && (!install || install() != 0 || !exists(lib))) return -ENOPKG;
    char key[65] = "";
    uint8_t pk[32], s[64], msg[64];
    int r = read_file(lib, data);
    if (r == 0) r = read_file("/usr/lib/tor/libtor.sig", sig);
    sha256(tag.data(), tag.size(), msg);
    sha256(data.data(), data.size(), msg + 32);
    if (r < 0 || sys_app_key(key) < 0 || !spi::from_hex(key, pk, 32) || !spi::from_hex(trim(sig), s, 64) || ed25519_verify(s, msg, 64, pk) != 0) {
        sys_audit("tor.reject", "");
        return -EBADMSG;
    }
    r = sys_tor_start(data.data(), data.size(), step);
    return r > 0 ? r : r < 0 ? r : -EIO;
}

}  // namespace u
