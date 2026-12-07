// Shield OS - basic file and text utilities.
#include "ulib.h"
#include <cstring>
#include <cstdlib>
#include <ctime>
#include <algorithm>
#include <set>

namespace {

bool tty_out() { return sys_ioctl(1, K_IOC_ISATTY, nullptr) == 1; }

int input_of(const std::string &path, std::string &data) {
    if (path.empty() || path == "-") return u::read_fd_all(0, data);
    return u::read_file(path, data);
}

std::vector<std::string> lines_of(const std::string &data) {
    std::vector<std::string> v = u::split(data, '\n', false);
    if (!v.empty() && v.back().empty()) v.pop_back();
    return v;
}

bool gmatch(const char *p, const char *s) {
    while (*p) {
        if (*p == '*') {
            p++;
            if (!*p) return true;
            for (; *s; s++)
                if (gmatch(p, s)) return true;
            return gmatch(p, s);
        }
        if (!*s || (*p != '?' && *p != *s)) return false;
        p++;
        s++;
    }
    return !*s;
}

std::string colored_name(const std::string &name, const kstat_t &st, bool color) {
    if (!color) return name;
    if (st.type == KT_DIR) return std::string(C_BOLD C_BLUE) + name + C_RESET;
    if (st.type == KT_CHR || st.type == KT_BLK) return std::string(C_YELLOW) + name + C_RESET;
    if (st.mode & 0111) return std::string(C_BOLD C_GREEN) + name + C_RESET;
    return name;
}

int copy_file(const std::string &src, const std::string &dst, uint32_t mode) {
    int in = sys_open(src.c_str(), K_O_RDONLY, 0);
    if (in < 0) return in;
    int out = sys_open(dst.c_str(), K_O_WRONLY | K_O_CREAT | K_O_TRUNC, mode);
    if (out < 0) {
        sys_close(in);
        return out;
    }
    char buf[65536];
    int r = 0;
    for (;;) {
        ssize_t n = sys_read(in, buf, sizeof buf);
        if (n < 0) { r = (int)n; break; }
        if (n == 0) break;
        ssize_t w = 0;
        while (w < n) {
            ssize_t k = sys_write(out, buf + w, (size_t)(n - w));
            if (k <= 0) { r = k < 0 ? (int)k : -EIO; break; }
            w += k;
        }
        if (r) break;
    }
    sys_close(in);
    sys_close(out);
    return r;
}

int copy_tree(const std::string &src, const std::string &dst) {
    kstat_t st;
    int r = sys_stat(src.c_str(), &st);
    if (r < 0) return r;
    if (st.type != KT_DIR) return copy_file(src, dst, st.mode & 0777);
    r = sys_mkdir(dst.c_str(), st.mode & 0777);
    if (r < 0 && r != -EEXIST) return r;
    std::vector<kdirent_t> ents;
    r = u::list_dir(src, ents);
    if (r < 0) return r;
    for (auto &e : ents) {
        if (u::interrupted()) return -EINTR;
        r = copy_tree(u::join(src, e.name), u::join(dst, e.name));
        if (r < 0) return r;
    }
    return 0;
}

}  // namespace

int cmd_ls(int argc, char **argv) {
    u::Args a(argc, argv);
    bool all = a.has('a'), lng = a.has('l'), one = a.has('1'), human = a.has('h');
    bool color = tty_out();
    std::vector<std::string> targets = a.pos;
    if (targets.empty()) targets.push_back(".");
    int status = 0;
    int wsz[2] = {80, 24};
    sys_ioctl(1, K_IOC_WINSZ, wsz);
    for (size_t t = 0; t < targets.size(); t++) {
        kstat_t st;
        int r = sys_stat(targets[t].c_str(), &st);
        if (r < 0) {
            u::err("ls: %s: %s\n", targets[t].c_str(), u::strerr(r).c_str());
            status = 1;
            continue;
        }
        std::vector<std::pair<std::string, kstat_t>> items;
        if (st.type == KT_DIR) {
            std::vector<kdirent_t> ents;
            r = u::list_dir(targets[t], ents);
            if (r < 0) {
                u::err("ls: %s: %s\n", targets[t].c_str(), u::strerr(r).c_str());
                status = 1;
                continue;
            }
            for (auto &e : ents) {
                if (!all && e.name[0] == '.') continue;
                kstat_t es;
                memset(&es, 0, sizeof es);
                es.type = e.type;
                sys_stat(u::join(targets[t], e.name).c_str(), &es);
                items.push_back({e.name, es});
            }
            if (targets.size() > 1) u::out("%s%s:\n", t ? "\n" : "", targets[t].c_str());
        } else {
            items.push_back({targets[t], st});
        }
        if (lng) {
            uint64_t total = 0;
            for (auto &it : items) total += it.second.size;
            if (st.type == KT_DIR) u::out("total %s\n", u::human_size(total).c_str());
            for (auto &it : items) {
                const kstat_t &s = it.second;
                std::string size = human ? u::human_size(s.size) : std::to_string((unsigned long long)s.size);
                u::out("%s %-8s %-8s %8s %s %s\n", u::mode_string(s.type, s.mode).c_str(), u::username(s.uid).c_str(),
                       u::groupname(s.gid).c_str(), size.c_str(), u::time_string(s.mtime).c_str(),
                       colored_name(it.first, s, color).c_str());
            }
        } else if (one || !color) {
            for (auto &it : items) u::out("%s\n", colored_name(it.first, it.second, color).c_str());
        } else {
            size_t w = 1;
            for (auto &it : items) w = std::max(w, it.first.size() + 2);
            size_t per = std::max<size_t>(1, (size_t)wsz[0] / w), k = 0;
            std::string line;
            for (auto &it : items) {
                line += colored_name(it.first, it.second, color) + std::string(w - it.first.size(), ' ');
                if (++k % per == 0) {
                    u::out("%s\n", line.c_str());
                    line.clear();
                }
            }
            if (!line.empty()) u::out("%s\n", line.c_str());
        }
    }
    return status;
}

int cmd_cat(int argc, char **argv) {
    u::Args a(argc, argv);
    std::vector<std::string> files = a.pos;
    if (files.empty()) files.push_back("-");
    int status = 0;
    for (auto &f : files) {
        int fd = f == "-" ? 0 : sys_open(f.c_str(), K_O_RDONLY, 0);
        if (fd < 0) {
            u::err("cat: %s: %s\n", f.c_str(), u::strerr(fd).c_str());
            status = 1;
            continue;
        }
        char buf[16384];
        long line = 1;
        bool bol = true;
        for (;;) {
            ssize_t n = sys_read(fd, buf, sizeof buf);
            if (n == -EINTR) return 130;
            if (n < 0) {
                u::err("cat: %s: %s\n", f.c_str(), u::strerr((int)n).c_str());
                status = 1;
                break;
            }
            if (n == 0) break;
            if (a.has('n')) {
                std::string s;
                for (ssize_t i = 0; i < n; i++) {
                    if (bol) s += u::fmt("%6ld  ", line++);
                    s += buf[i];
                    bol = buf[i] == '\n';
                }
                u::write_str(1, s);
            } else if (sys_write(1, buf, (size_t)n) < 0) {
                return 1;
            }
        }
        if (fd != 0) sys_close(fd);
    }
    return status;
}

int cmd_echo(int argc, char **argv) {
    bool newline = true, esc = false;
    int i = 1;
    for (; i < argc; i++) {
        if (!strcmp(argv[i], "-n")) newline = false;
        else if (!strcmp(argv[i], "-e")) esc = true;
        else if (!strcmp(argv[i], "-ne") || !strcmp(argv[i], "-en")) newline = false, esc = true;
        else break;
    }
    std::string s;
    for (int k = i; k < argc; k++) {
        if (k > i) s += ' ';
        std::string w = argv[k];
        if (esc) {
            for (size_t j = 0; j < w.size(); j++) {
                if (w[j] == '\\' && j + 1 < w.size()) {
                    char c = w[++j];
                    if (c == 'n') s += '\n';
                    else if (c == 't') s += '\t';
                    else if (c == 'e') s += '\033';
                    else if (c == '\\') s += '\\';
                    else if (c == 'r') s += '\r';
                    else { s += '\\'; s += c; }
                } else {
                    s += w[j];
                }
            }
        } else {
            s += w;
        }
    }
    if (newline) s += '\n';
    u::write_str(1, s);
    return 0;
}

int cmd_cp(int argc, char **argv) {
    u::Args a(argc, argv);
    if (a.pos.size() < 2) {
        u::err("uso: cp [-r] origem... destino\n");
        return 2;
    }
    std::string dst = a.pos.back();
    bool dst_dir = u::is_dir(dst);
    if (a.pos.size() > 2 && !dst_dir) {
        u::err("cp: destino '%s' nao e um diretorio\n", dst.c_str());
        return 1;
    }
    int status = 0;
    for (size_t i = 0; i + 1 < a.pos.size(); i++) {
        const std::string &src = a.pos[i];
        std::string target = dst_dir ? u::join(dst, u::basename(src)) : dst;
        kstat_t st;
        int r = sys_stat(src.c_str(), &st);
        if (r < 0) {
            u::err("cp: %s: %s\n", src.c_str(), u::strerr(r).c_str());
            status = 1;
            continue;
        }
        if (st.type == KT_DIR && !a.has('r') && !a.has('R')) {
            u::err("cp: %s e um diretorio (use -r)\n", src.c_str());
            status = 1;
            continue;
        }
        r = st.type == KT_DIR ? copy_tree(src, target) : copy_file(src, target, st.mode & 0777);
        if (r < 0) {
            u::err("cp: %s: %s\n", target.c_str(), u::strerr(r).c_str());
            status = 1;
        }
    }
    return status;
}

int cmd_mv(int argc, char **argv) {
    u::Args a(argc, argv);
    if (a.pos.size() < 2) {
        u::err("uso: mv origem... destino\n");
        return 2;
    }
    std::string dst = a.pos.back();
    bool dst_dir = u::is_dir(dst);
    int status = 0;
    for (size_t i = 0; i + 1 < a.pos.size(); i++) {
        const std::string &src = a.pos[i];
        std::string target = dst_dir ? u::join(dst, u::basename(src)) : dst;
        int r = sys_rename(src.c_str(), target.c_str());
        if (r == -EXDEV) {
            r = copy_tree(src, target);
            if (r == 0) r = u::remove_tree(src);
        }
        if (r < 0) {
            u::err("mv: %s: %s\n", src.c_str(), u::strerr(r).c_str());
            status = 1;
        }
    }
    return status;
}

int cmd_rm(int argc, char **argv) {
    u::Args a(argc, argv);
    bool rec = a.has('r') || a.has('R'), force = a.has('f');
    if (a.pos.empty()) {
        if (force) return 0;
        u::err("uso: rm [-rf] arquivo...\n");
        return 2;
    }
    int status = 0;
    for (auto &p : a.pos) {
        char abs[SHIELD_PATH_MAX];
        sys_realpath(p.c_str(), abs, sizeof abs);
        if (!strcmp(abs, "/")) {
            u::err("rm: recusando remover '/'\n");
            status = 1;
            continue;
        }
        kstat_t st;
        int r = sys_stat(p.c_str(), &st);
        if (r < 0) {
            if (!force) {
                u::err("rm: %s: %s\n", p.c_str(), u::strerr(r).c_str());
                status = 1;
            }
            continue;
        }
        if (st.type == KT_DIR && !rec) {
            u::err("rm: %s e um diretorio (use -r)\n", p.c_str());
            status = 1;
            continue;
        }
        r = rec ? u::remove_tree(p) : sys_unlink(p.c_str());
        if (r < 0 && !force) {
            u::err("rm: %s: %s\n", p.c_str(), u::strerr(r).c_str());
            status = 1;
        }
    }
    return status;
}

int cmd_mkdir(int argc, char **argv) {
    u::Args a(argc, argv, "m");
    uint32_t mode = a.has('m') ? (uint32_t)strtol(a.val('m').c_str(), nullptr, 8) : 0755;
    int status = 0;
    if (a.pos.empty()) {
        u::err("uso: mkdir [-p] [-m modo] diretorio...\n");
        return 2;
    }
    for (auto &p : a.pos) {
        int r = a.has('p') ? u::mkdir_p(p, mode) : sys_mkdir(p.c_str(), mode);
        if (r < 0) {
            u::err("mkdir: %s: %s\n", p.c_str(), u::strerr(r).c_str());
            status = 1;
        }
    }
    return status;
}

int cmd_rmdir(int argc, char **argv) {
    int status = 0;
    for (int i = 1; i < argc; i++) {
        int r = sys_rmdir(argv[i]);
        if (r < 0) {
            u::err("rmdir: %s: %s\n", argv[i], u::strerr(r).c_str());
            status = 1;
        }
    }
    return status;
}

int cmd_touch(int argc, char **argv) {
    int status = 0;
    for (int i = 1; i < argc; i++) {
        int fd = sys_open(argv[i], K_O_WRONLY | K_O_CREAT | K_O_APPEND, 0644);
        if (fd < 0) {
            u::err("touch: %s: %s\n", argv[i], u::strerr(fd).c_str());
            status = 1;
        } else {
            sys_close(fd);
        }
    }
    return status;
}

static bool parse_mode(const std::string &spec, uint32_t cur, int type, uint32_t &out) {
    if (!spec.empty() && isdigit((unsigned char)spec[0])) {
        char *end;
        long v = strtol(spec.c_str(), &end, 8);
        if (*end || v < 0 || v > 07777) return false;
        out = (uint32_t)v;
        return true;
    }
    uint32_t m = cur;
    for (auto &clause : u::split(spec, ',')) {
        size_t i = 0;
        uint32_t who = 0;
        while (i < clause.size() && strchr("ugoa", clause[i])) {
            char c = clause[i++];
            who |= c == 'u' ? 04700 : c == 'g' ? 02070 : c == 'o' ? 01007 : 07777;
        }
        if (!who) who = 0777;
        if (i >= clause.size()) return false;
        char op = clause[i++];
        if (!strchr("+-=", op)) return false;
        uint32_t bits = 0;
        for (; i < clause.size(); i++) {
            char c = clause[i];
            if (c == 'r') bits |= 0444;
            else if (c == 'w') bits |= 0222;
            else if (c == 'x') bits |= 0111;
            else if (c == 'X') { if (type == KT_DIR || (cur & 0111)) bits |= 0111; }
            else if (c == 't') bits |= 01000;
            else return false;
        }
        bits &= who | (bits & 01000);
        if (op == '+') m |= bits;
        else if (op == '-') m &= ~bits;
        else m = (m & ~(who & 0777)) | bits;
    }
    out = m;
    return true;
}

int cmd_chmod(int argc, char **argv) {
    u::Args a(argc, argv);
    std::vector<std::string> args;
    // allows "chmod -w file": Args treats -w as a flag, so the raw arguments are read again
    for (int i = 1; i < argc; i++)
        if (strcmp(argv[i], "-R")) args.push_back(argv[i]);
    if (args.size() < 2) {
        u::err("uso: chmod modo arquivo...\n");
        return 2;
    }
    int status = 0;
    for (size_t i = 1; i < args.size(); i++) {
        kstat_t st;
        int r = sys_stat(args[i].c_str(), &st);
        uint32_t m;
        if (r == 0 && !parse_mode(args[0], st.mode, st.type, m)) {
            u::err("chmod: modo invalido: %s\n", args[0].c_str());
            return 2;
        }
        if (r == 0) r = sys_chmod(args[i].c_str(), m);
        if (r < 0) {
            u::err("chmod: %s: %s\n", args[i].c_str(), u::strerr(r).c_str());
            status = 1;
        }
    }
    return status;
}

int cmd_chown(int argc, char **argv) {
    u::Args a(argc, argv);
    if (a.pos.size() < 2) {
        u::err("uso: chown usuario[:grupo] arquivo...\n");
        return 2;
    }
    std::string spec = a.pos[0], user = spec, group;
    size_t c = spec.find(':');
    if (c != std::string::npos) {
        user = spec.substr(0, c);
        group = spec.substr(c + 1);
    }
    long uid = -1, gid = -1;
    if (!user.empty()) {
        uid = isdigit((unsigned char)user[0]) ? atol(user.c_str()) : u::user_uid(user);
        if (uid < 0) {
            u::err("chown: usuario invalido: %s\n", user.c_str());
            return 1;
        }
    }
    if (!group.empty()) {
        gid = isdigit((unsigned char)group[0]) ? atol(group.c_str()) : u::group_gid(group);
        if (gid < 0) {
            u::err("chown: grupo invalido: %s\n", group.c_str());
            return 1;
        }
    }
    int status = 0;
    for (size_t i = 1; i < a.pos.size(); i++) {
        int r = sys_chown(a.pos[i].c_str(), (int)uid, (int)gid);
        if (r < 0) {
            u::err("chown: %s: %s\n", a.pos[i].c_str(), u::strerr(r).c_str());
            status = 1;
        }
    }
    return status;
}

int cmd_pwd(int, char **) {
    u::out("%s\n", u::cwd().c_str());
    return 0;
}

static long count_opt(u::Args &a, char **argv, int argc) {
    long n = 10;
    if (a.has('n')) n = atol(a.val('n').c_str());
    for (int i = 1; i < argc; i++)
        if (argv[i][0] == '-' && isdigit((unsigned char)argv[i][1])) n = atol(argv[i] + 1);
    // "-N" is not a file name
    std::vector<std::string> files;
    for (auto &p : a.pos)
        if (!(p.size() > 1 && p[0] == '-' && isdigit((unsigned char)p[1]))) files.push_back(p);
    a.pos = files;
    return n;
}

int cmd_head(int argc, char **argv) {
    u::Args a(argc, argv, "n");
    long n = count_opt(a, argv, argc);
    std::string f = a.pos.empty() ? "-" : a.pos[0];
    int fd = f == "-" ? 0 : sys_open(f.c_str(), K_O_RDONLY, 0);
    if (fd < 0) {
        u::err("head: %s: %s\n", f.c_str(), u::strerr(fd).c_str());
        return 1;
    }
    // reads little by little and stops as soon as it has N lines (works with "yes | head")
    long lines = 0;
    char buf[4096];
    while (lines < n) {
        ssize_t r = sys_read(fd, buf, sizeof buf);
        if (r <= 0) break;
        ssize_t upto = r;
        for (ssize_t i = 0; i < r; i++) {
            if (buf[i] == '\n' && ++lines >= n) {
                upto = i + 1;
                break;
            }
        }
        sys_write(1, buf, (size_t)upto);
    }
    if (fd != 0) sys_close(fd);
    return 0;
}

int cmd_tail(int argc, char **argv) {
    u::Args a(argc, argv, "n");
    long n = count_opt(a, argv, argc);
    std::string data;
    int r = input_of(a.pos.empty() ? "-" : a.pos[0], data);
    if (r < 0) {
        u::err("tail: %s\n", u::strerr(r).c_str());
        return 1;
    }
    auto ls = lines_of(data);
    size_t start = ls.size() > (size_t)n ? ls.size() - (size_t)n : 0;
    for (size_t i = start; i < ls.size(); i++) u::out("%s\n", ls[i].c_str());
    return 0;
}

int cmd_grep(int argc, char **argv) {
    u::Args a(argc, argv);
    if (a.pos.empty()) {
        u::err("uso: grep [-i -v -n -c] padrao [arquivo...]\n");
        return 2;
    }
    std::string pat = a.pos[0];
    bool icase = a.has('i'), inv = a.has('v'), num = a.has('n'), cnt = a.has('c');
    bool anchor_start = !pat.empty() && pat[0] == '^', anchor_end = pat.size() > 1 && pat.back() == '$';
    if (anchor_start) pat = pat.substr(1);
    if (anchor_end) pat.pop_back();
    if (icase) pat = u::lower(pat);
    std::vector<std::string> files(a.pos.begin() + 1, a.pos.end());
    if (files.empty()) files.push_back("-");
    bool color = tty_out() && !inv;
    int found = 0;
    for (auto &f : files) {
        std::string data;
        int r = input_of(f, data);
        if (r < 0) {
            u::err("grep: %s: %s\n", f.c_str(), u::strerr(r).c_str());
            continue;
        }
        long c = 0, ln = 0;
        for (auto &line : lines_of(data)) {
            ln++;
            std::string hay = icase ? u::lower(line) : line;
            size_t pos = hay.find(pat);
            bool m = pos != std::string::npos;
            if (m && anchor_start) m = pos == 0 || hay.compare(0, pat.size(), pat) == 0;
            if (m && anchor_start) pos = 0;
            if (m && anchor_end) m = u::ends_with(hay, pat);
            if (m && anchor_end && !anchor_start) pos = hay.size() - pat.size();
            if (m == inv) continue;
            c++;
            found = 1;
            if (cnt) continue;
            std::string prefix = files.size() > 1 ? f + ":" : "";
            if (num) prefix += std::to_string(ln) + ":";
            if (color && m && !pat.empty())
                u::out("%s%s" C_BOLD C_RED "%s" C_RESET "%s\n", prefix.c_str(), line.substr(0, pos).c_str(),
                       line.substr(pos, pat.size()).c_str(), line.substr(pos + pat.size()).c_str());
            else
                u::out("%s%s\n", prefix.c_str(), line.c_str());
        }
        if (cnt) u::out("%s%ld\n", files.size() > 1 ? (f + ":").c_str() : "", c);
    }
    return found ? 0 : 1;
}

int cmd_wc(int argc, char **argv) {
    u::Args a(argc, argv);
    bool l = a.has('l'), w = a.has('w'), c = a.has('c');
    if (!l && !w && !c) l = w = c = true;
    std::vector<std::string> files = a.pos;
    if (files.empty()) files.push_back("-");
    for (auto &f : files) {
        std::string data;
        int r = input_of(f, data);
        if (r < 0) {
            u::err("wc: %s: %s\n", f.c_str(), u::strerr(r).c_str());
            continue;
        }
        long nl = (long)std::count(data.begin(), data.end(), '\n');
        long nw = (long)u::split_ws(data).size();
        std::string s;
        if (l) s += u::fmt("%7ld ", nl);
        if (w) s += u::fmt("%7ld ", nw);
        if (c) s += u::fmt("%7zu ", data.size());
        u::out("%s%s\n", s.c_str(), f == "-" ? "" : f.c_str());
    }
    return 0;
}

int cmd_clear(int, char **) {
    u::write_str(1, "\033[H\033[2J\033[3J");  // 3J also erases what had scrolled away
    return 0;
}

int cmd_date(int argc, char **argv) {
    const char *f = "%a %d %b %Y %H:%M:%S %Z";
    if (argc > 1 && argv[1][0] == '+') f = argv[1] + 1;
    u::out("%s\n", u::time_string((int64_t)time(nullptr), f).c_str());
    return 0;
}

int cmd_env(int, char **) {
    char **env;
    sys_environ(&env);
    for (int i = 0; env[i]; i++) u::out("%s\n", env[i]);
    sys_freeenv(env);
    return 0;
}

int cmd_hexdump(int argc, char **argv) {
    u::Args a(argc, argv, "n");
    std::string data;
    int r = input_of(a.pos.empty() ? "-" : a.pos[0], data);
    if (r < 0) {
        u::err("hexdump: %s\n", u::strerr(r).c_str());
        return 1;
    }
    size_t lim = a.has('n') ? (size_t)atol(a.val('n').c_str()) : data.size();
    if (lim < data.size()) data.resize(lim);
    for (size_t off = 0; off < data.size(); off += 16) {
        std::string line = u::fmt("%08zx  ", off), ascii;
        for (size_t i = 0; i < 16; i++) {
            if (off + i < data.size()) {
                unsigned char c = (unsigned char)data[off + i];
                line += u::fmt("%02x ", c);
                ascii += (c >= 32 && c < 127) ? (char)c : '.';
            } else {
                line += "   ";
            }
            if (i == 7) line += " ";
        }
        u::out("%s |%s|\n", line.c_str(), ascii.c_str());
        if (u::interrupted()) return 130;
    }
    u::out("%08zx\n", data.size());
    return 0;
}

int cmd_sha256sum(int argc, char **argv) {
    u::Args a(argc, argv);
    std::vector<std::string> files = a.pos;
    if (files.empty()) files.push_back("-");
    int status = 0;
    for (auto &f : files) {
        int fd = f == "-" ? 0 : sys_open(f.c_str(), K_O_RDONLY, 0);
        if (fd < 0) {
            u::err("sha256sum: %s: %s\n", f.c_str(), u::strerr(fd).c_str());
            status = 1;
            continue;
        }
        sha256_ctx c;
        sha256_init(&c);
        char buf[16384];
        ssize_t n;
        while ((n = sys_read(fd, buf, sizeof buf)) > 0) sha256_update(&c, buf, (size_t)n);
        if (fd) sys_close(fd);
        uint8_t h[32];
        sha256_final(&c, h);
        u::out("%s  %s\n", u::hex(h, 32).c_str(), f.c_str());
    }
    return status;
}

int cmd_sleep(int argc, char **argv) {
    double s = argc > 1 ? atof(argv[1]) : 1;
    sys_sleep_ms((int)(s * 1000));
    return u::interrupted() ? 130 : 0;
}

int cmd_true(int, char **) { return 0; }
int cmd_false(int, char **) { return 1; }

static bool test_eval(std::vector<std::string> a) {
    if (a.empty()) return false;
    if (a[0] == "!") return !test_eval(std::vector<std::string>(a.begin() + 1, a.end()));
    if (a.size() == 1) return !a[0].empty();
    if (a.size() == 2) {
        const std::string &op = a[0], &v = a[1];
        kstat_t st;
        bool ex = sys_stat(v.c_str(), &st) == 0;
        if (op == "-e") return ex;
        if (op == "-f") return ex && st.type == KT_REG;
        if (op == "-d") return ex && st.type == KT_DIR;
        if (op == "-s") return ex && st.size > 0;
        if (op == "-r") return sys_access(v.c_str(), 4) == 0;
        if (op == "-w") return sys_access(v.c_str(), 2) == 0;
        if (op == "-x") return sys_access(v.c_str(), 1) == 0;
        if (op == "-z") return v.empty();
        if (op == "-n") return !v.empty();
        return false;
    }
    if (a.size() == 3) {
        const std::string &x = a[0], &op = a[1], &y = a[2];
        if (op == "=" || op == "==") return x == y;
        if (op == "!=") return x != y;
        long l = atol(x.c_str()), r = atol(y.c_str());
        if (op == "-eq") return l == r;
        if (op == "-ne") return l != r;
        if (op == "-lt") return l < r;
        if (op == "-le") return l <= r;
        if (op == "-gt") return l > r;
        if (op == "-ge") return l >= r;
    }
    return false;
}

int cmd_test(int argc, char **argv) {
    std::vector<std::string> a(argv + 1, argv + argc);
    if (!strcmp(argv[0], "[")) {
        if (a.empty() || a.back() != "]") {
            u::err("[: falta ']'\n");
            return 2;
        }
        a.pop_back();
    }
    return test_eval(a) ? 0 : 1;
}

int cmd_which(int argc, char **argv) {
    int status = 0;
    for (int i = 1; i < argc; i++) {
        std::string p = u::resolve_cmd(argv[i]);
        if (p.empty()) status = 1;
        else u::out("%s\n", p.c_str());
    }
    return status;
}

int cmd_yes(int argc, char **argv) {
    std::string s = argc > 1 ? argv[1] : "y";
    s += '\n';
    std::string block;
    while (block.size() < 4096) block += s;
    while (!u::interrupted())
        if (sys_write(1, block.data(), block.size()) < 0) break;
    return 0;
}

int cmd_seq(int argc, char **argv) {
    long a = 1, b = 1, step = 1;
    if (argc == 2) b = atol(argv[1]);
    else if (argc == 3) a = atol(argv[1]), b = atol(argv[2]);
    else if (argc >= 4) a = atol(argv[1]), step = atol(argv[2]), b = atol(argv[3]);
    if (step == 0) return 1;
    for (long i = a; step > 0 ? i <= b : i >= b; i += step) {
        u::out("%ld\n", i);
        if (u::interrupted()) return 130;
    }
    return 0;
}

int cmd_tee(int argc, char **argv) {
    u::Args a(argc, argv);
    std::vector<int> fds;
    for (auto &f : a.pos) {
        int fd = sys_open(f.c_str(), K_O_WRONLY | K_O_CREAT | (a.has('a') ? K_O_APPEND : K_O_TRUNC), 0644);
        if (fd < 0) u::err("tee: %s: %s\n", f.c_str(), u::strerr(fd).c_str());
        else fds.push_back(fd);
    }
    char buf[8192];
    ssize_t n;
    while ((n = sys_read(0, buf, sizeof buf)) > 0) {
        sys_write(1, buf, (size_t)n);
        for (int fd : fds) sys_write(fd, buf, (size_t)n);
    }
    for (int fd : fds) sys_close(fd);
    return 0;
}

int cmd_sort(int argc, char **argv) {
    u::Args a(argc, argv);
    std::string data;
    int r = input_of(a.pos.empty() ? "-" : a.pos[0], data);
    if (r < 0) {
        u::err("sort: %s\n", u::strerr(r).c_str());
        return 1;
    }
    auto ls = lines_of(data);
    if (a.has('n'))
        std::stable_sort(ls.begin(), ls.end(), [](const std::string &x, const std::string &y) { return atof(x.c_str()) < atof(y.c_str()); });
    else
        std::stable_sort(ls.begin(), ls.end());
    if (a.has('r')) std::reverse(ls.begin(), ls.end());
    std::string prev;
    bool first = true;
    for (auto &l : ls) {
        if (a.has('u') && !first && l == prev) continue;
        u::out("%s\n", l.c_str());
        prev = l;
        first = false;
    }
    return 0;
}

int cmd_uniq(int argc, char **argv) {
    u::Args a(argc, argv);
    std::string data;
    int r = input_of(a.pos.empty() ? "-" : a.pos[0], data);
    if (r < 0) return 1;
    auto ls = lines_of(data);
    for (size_t i = 0; i < ls.size();) {
        size_t j = i;
        while (j < ls.size() && ls[j] == ls[i]) j++;
        if (a.has('c')) u::out("%7zu %s\n", j - i, ls[i].c_str());
        else u::out("%s\n", ls[i].c_str());
        i = j;
    }
    return 0;
}

static void find_walk(const std::string &dir, const std::string &name, char type, int depth) {
    if (u::interrupted() || depth > 64) return;
    std::vector<kdirent_t> ents;
    if (u::list_dir(dir, ents) < 0) return;
    for (auto &e : ents) {
        std::string p = u::join(dir, e.name);
        bool ok = (name.empty() || gmatch(name.c_str(), e.name)) &&
                  (!type || (type == 'd' && e.type == KT_DIR) || (type == 'f' && e.type == KT_REG));
        if (ok) u::out("%s\n", p.c_str());
        if (e.type == KT_DIR && p != "/proc" && p != "/dev" && p != "/sys") find_walk(p, name, type, depth + 1);
    }
}

int cmd_find(int argc, char **argv) {
    std::string dir = ".", name;
    char type = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-name") && i + 1 < argc) name = argv[++i];
        else if (!strcmp(argv[i], "-type") && i + 1 < argc) type = argv[++i][0];
        else dir = argv[i];
    }
    if (!u::is_dir(dir)) {
        u::err("find: %s: nao e um diretorio\n", dir.c_str());
        return 1;
    }
    if (name.empty() && !type) u::out("%s\n", dir.c_str());
    find_walk(dir, name, type, 0);
    return 0;
}

int cmd_stat(int argc, char **argv) {
    int status = 0;
    for (int i = 1; i < argc; i++) {
        kstat_t st;
        int r = sys_stat(argv[i], &st);
        if (r < 0) {
            u::err("stat: %s: %s\n", argv[i], u::strerr(r).c_str());
            status = 1;
            continue;
        }
        const char *t = st.type == KT_DIR ? "diretorio" : st.type == KT_CHR ? "dispositivo" : st.type == KT_BLK ? "dispositivo de bloco" : "arquivo";
        u::out("  Arquivo: %s\n  Tipo: %s   Tamanho: %llu\n  Acesso: (%04o/%s)  Dono: %s(%u)  Grupo: %s(%u)\n  Modificado: %s\n",
               argv[i], t, (unsigned long long)st.size, st.mode, u::mode_string(st.type, st.mode).c_str(),
               u::username(st.uid).c_str(), st.uid, u::groupname(st.gid).c_str(), st.gid,
               u::time_string(st.mtime, "%Y-%m-%d %H:%M:%S").c_str());
    }
    return status;
}

int cmd_basename(int argc, char **argv) {
    if (argc < 2) return 1;
    std::string b = u::basename(argv[1]);
    if (argc > 2 && u::ends_with(b, argv[2])) b = b.substr(0, b.size() - strlen(argv[2]));
    u::out("%s\n", b.c_str());
    return 0;
}

int cmd_dirname(int argc, char **argv) {
    if (argc < 2) return 1;
    u::out("%s\n", u::dirname(argv[1]).c_str());
    return 0;
}

int cmd_genpass(int argc, char **argv) {
    u::Args a(argc, argv);
    int len = a.pos.empty() ? 20 : atoi(a.pos[0].c_str());
    if (len < 8) len = 8;
    if (len > 256) len = 256;
    std::string cs = "abcdefghijkmnopqrstuvwxyzABCDEFGHJKLMNPQRSTUVWXYZ23456789";
    if (!a.has('s')) cs += "!@#$%&*-_=+?";
    std::string out;
    while ((int)out.size() < len) {
        uint8_t b;
        sys_getrandom(&b, 1);
        if (b >= 256 - (256 % cs.size())) continue;  // no bias
        out += cs[b % cs.size()];
    }
    u::out("%s\n", out.c_str());
    secure_zero(&out[0], out.size());
    return 0;
}

int cmd_shred(int argc, char **argv) {
    u::Args a(argc, argv);
    if (a.pos.empty()) {
        u::err("uso: shred [-u] arquivo...\n");
        return 2;
    }
    int status = 0;
    for (auto &f : a.pos) {
        kstat_t st;
        int r = sys_stat(f.c_str(), &st);
        if (r < 0 || st.type != KT_REG) {
            u::err("shred: %s: %s\n", f.c_str(), r < 0 ? u::strerr(r).c_str() : u::tr("nao e um arquivo comum"));
            status = 1;
            continue;
        }
        for (int pass = 0; pass < 3 && r >= 0; pass++) {
            int fd = sys_open(f.c_str(), K_O_WRONLY, 0);
            if (fd < 0) { r = fd; break; }
            std::string block(65536, '\0');
            for (uint64_t off = 0; off < st.size; off += block.size()) {
                size_t n = (size_t)std::min<uint64_t>(block.size(), st.size - off);
                if (pass < 2) sys_getrandom(&block[0], n);
                else memset(&block[0], 0, n);
                sys_write(fd, block.data(), n);
            }
            sys_close(fd);
        }
        if (r >= 0 && a.has('u')) r = sys_unlink(f.c_str());
        if (r < 0) {
            u::err("shred: %s: %s\n", f.c_str(), u::strerr(r).c_str());
            status = 1;
        }
    }
    u::err("aviso: em memoria flash a sobrescrita nao garante apagamento fisico; use o cofre (vault) para dados sensiveis.\n");
    return status;
}
