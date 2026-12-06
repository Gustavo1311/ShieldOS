// Shield OS - runs Java programs made with Shield Tools.
//
// The Java code runs in another Android process, with no files, network or hardware. It only has a
// connection to this program, which does what it asks using the identity of its package: the kernel
// checks each request. The other side may send anything, so nothing it says is trusted.
#include "appwin.h"
#include "ulib.h"
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

namespace {

typedef std::vector<std::string> Fields;

const size_t MAX_MESSAGE = 32u << 20;
const int MAX_JOBS = 16;

struct Program {
    int sock = -1, id = -1;
    int64_t win = 0;  // 0 in the Terminal
    std::string data;
    std::mutex writing;
    std::atomic<bool> over{false};
    std::atomic<int> jobs{0};
    ~Program() {
        if (sock >= 0) close(sock);
    }

    void answer(uint32_t to, const Fields &f) {
        std::string m;
        auto num = [&](uint32_t v) {
            for (int s = 24; s >= 0; s -= 8) m += (char)(v >> s & 0xff);
        };
        size_t size = 8;
        for (auto &x : f) size += 4 + x.size();
        num((uint32_t)size);
        num(to);
        num((uint32_t)f.size());
        for (auto &x : f) {
            num((uint32_t)x.size());
            m += x;
        }
        std::lock_guard<std::mutex> g(writing);
        for (size_t i = 0; i < m.size() && !over && !u::interrupted();) {
            pollfd p{sock, POLLOUT, 0};
            if (poll(&p, 1, 200) == 0) continue;  // the program is busy
            ssize_t n = send(sock, m.data() + i, m.size() - i, MSG_NOSIGNAL | MSG_DONTWAIT);
            if (n > 0) i += (size_t)n;
            else if (n == 0 || (errno != EAGAIN && errno != EINTR)) over = true;
        }
    }
};

// slow requests run in their own process, so the window keeps answering
struct Job {
    std::shared_ptr<Program> p;
    uint32_t id;
    Fields f;
};
std::mutex lock;
std::map<int64_t, Job> waiting;

std::string number(const std::string &s) { return std::to_string(atoi(s.c_str())); }

// with a limit: a device or a command may never end
int read_some(int fd, std::string &out) {
    char b[65536];
    for (ssize_t n; (n = sys_read(fd, b, sizeof b)) != 0;) {
        if (n < 0) return (int)n;
        if (out.size() + (size_t)n > MAX_MESSAGE / 2) return -EFBIG;
        out.append(b, (size_t)n);
    }
    return 0;
}

// ---------- files ----------

bool own(const std::string &path, const std::string &data) { return path == data || u::starts_with(path, data + "/"); }

// Devices have their own permissions, checked by the kernel. Everything else needs "files".
int reach(const Program &p, const std::string &path, std::string &out) {
    char real[SHIELD_PATH_MAX];
    int r = sys_realpath(path.c_str(), real, sizeof real);
    if (r < 0) return r;
    out = real;
    if (own(out, p.data) || u::starts_with(out, "/dev/sensors/") || out == "/dev/location" || out == "/dev/vibrator" || u::starts_with(out, "/sys/class/power_supply/")) return 0;
    return sys_allowed("files") ? 0 : -EACCES;
}

int file(const Program &p, const Fields &f, std::string &out) {
    const std::string &op = f[0];
    std::string path, to;
    if (f.size() < 2) return -EINVAL;
    int r = reach(p, f[1], path);
    if (r < 0) return r;
    if (op == "read") {
        int fd = sys_open(path.c_str(), K_O_RDONLY, 0);
        if (fd < 0) return fd;
        r = read_some(fd, out);
        sys_close(fd);
        return r;
    }
    if (op == "write") return f.size() < 4 ? -EINVAL : u::write_file(path, f[3], f[2] == "a", 0644);
    if (op == "mkdir") return u::mkdir_p(path);
    if (op == "move") return f.size() < 3 ? -EINVAL : (r = reach(p, f[2], to)) < 0 ? r : sys_rename(path.c_str(), to.c_str());
    kstat_t st;
    if ((r = sys_stat(path.c_str(), &st)) < 0) return r;
    if (op == "stat") {
        out = std::to_string(st.size) + " " + std::to_string(st.mtime) + (st.type == KT_DIR ? " d" : " f");
        return 0;
    }
    if (op == "delete") return st.type == KT_DIR ? sys_rmdir(path.c_str()) : sys_unlink(path.c_str());
    if (op != "list") return -ENOSYS;
    std::vector<kdirent_t> ents;
    if ((r = u::list_dir(path, ents)) < 0) return r;
    for (auto &e : ents) out += (out.empty() ? "" : "\n") + std::string(e.name) + (e.type == KT_DIR ? "/" : "");
    return 0;
}

// ---------- slow requests ----------

int command(const Fields &f, std::string &out) {
    if (f.size() < 3) return -EINVAL;
    if (!sys_allowed("commands")) return -EACCES;
    int fds[2], null = sys_open("/dev/null", K_O_RDONLY, 0);
    if (null < 0 || sys_pipe(fds) < 0) return -EIO;
    int pid = u::spawn({"sh", "-c", f[2]}, -1, null, fds[1], fds[1], -1);
    sys_close(fds[1]);
    sys_close(null);
    int r = pid < 0 ? pid : read_some(fds[0], out);
    sys_close(fds[0]);
    if (pid >= 0) {
        if (r < 0) sys_kill(pid, K_SIGKILL);
        sys_waitpid(pid, nullptr, 0);
    }
    return r;
}

int slow(Program &p, const Fields &f, std::string &out) {
    if (f[0] == "run") return command(f, out);
    if (f[0] == "in") {
        char b[4096];
        ssize_t n = sys_read(0, b, sizeof b);
        if (n > 0) out.assign(b, (size_t)n);
        return n < 0 ? (int)n : 0;
    }
    if (f[0] == "fetch") {
        char *d = nullptr;
        size_t len = 0;
        int r = f.size() < 2 ? -EINVAL : sys_net_fetch(f[1].c_str(), &d, &len);
        if (r >= 0) out.assign(d ? d : "", len);
        free(d);
        return r;
    }
    return file(p, f, out);
}

int worker(int64_t key) {
    Job j;
    {
        std::lock_guard<std::mutex> g(lock);
        auto it = waiting.find(key);
        if (it == waiting.end()) return 1;
        j = it->second;
        waiting.erase(it);
    }
    if (j.f[0] == "events") {
        std::string e;
        for (int r; !j.p->over && (r = appwin::next(j.p->win, 300, e)) >= 0;) {
            if (!r) continue;
            Fields f = u::split(e, '\0', false);
            f.resize(4);
            j.p->answer(0, f);
        }
        j.p->over = true;
    } else {
        std::string out;
        int r = slow(*j.p, j.f, out);
        j.p->answer(j.id, {std::to_string(r < 0 ? r : 0), r < 0 ? "" : out});
        j.p->jobs--;
    }
    return 0;
}

bool hand_over(const std::shared_ptr<Program> &p, uint32_t id, const Fields &f, const std::string &exe, std::vector<int> &kids) {
    int64_t key = 0;
    sys_getrandom(&key, sizeof key);
    {
        std::lock_guard<std::mutex> g(lock);
        waiting[key] = {p, id, f};
    }
    int pid = u::spawn({u::basename(exe), "--request", std::to_string(key)}, -1, -1, -1, -1, -1, exe);
    if (pid >= 0) {
        kids.push_back(pid);
        return true;
    }
    std::lock_guard<std::mutex> g(lock);
    waiting.erase(key);
    return false;
}

// ---------- window ----------

// The graphical interface reads this text, so only what it expects goes through.
int frame(const Program &p, const Fields &f) {
    static const char *types[] = {"text", "title", "button", "input", "switch", "item", "row", "end", "space", "progress", "error"};
    if (!p.win || f.size() < 5 || (f.size() - 5) % 4 || f.size() > 5 + 4 * 2000) return -EINVAL;
    std::string o;
    auto add = [&](const std::string &s) {
        for (char c : s)
            if (c) o += c;
        o += '\0';
    };
    add(number(f[1]));
    add(f[2].substr(0, 200));
    add(number(f[3]));
    add(f[4].substr(0, 500));
    int rows = 0;
    for (size_t i = 5; i < f.size(); i += 4) {
        bool known = false;
        for (auto t : types) known |= f[i] == t;
        rows += f[i] == "row" ? 1 : f[i] == "end" ? -1 : 0;
        if (!known || rows < 0 || rows > 8 || o.size() > (4u << 20)) return -EINVAL;
        add(f[i]);
        add(number(f[i + 1]));
        add(f[i + 2]);
        add(f[i + 3]);
    }
    if (rows) return -EINVAL;
    appwin::post(p.win, o);
    return 0;
}

// ---------- program ----------

// false when the connection ended
bool receive(Program &p, std::string &buf, size_t want) {
    char b[65536];
    while (buf.size() < want) {
        if (p.over || u::interrupted()) return false;
        pollfd f{p.sock, POLLIN, 0};
        if (poll(&f, 1, 100) <= 0) continue;
        ssize_t n = recv(p.sock, b, std::min(sizeof b, want - buf.size()), 0);
        if (n == 0 || (n < 0 && errno != EINTR && errno != EAGAIN)) return false;
        if (n > 0) buf.append(b, (size_t)n);
    }
    return true;
}

uint32_t number(const std::string &s, size_t i) {
    return (uint32_t)(uint8_t)s[i] << 24 | (uint32_t)(uint8_t)s[i + 1] << 16 | (uint32_t)(uint8_t)s[i + 2] << 8 | (uint8_t)s[i + 3];
}

bool parse(const std::string &m, uint32_t &id, Fields &f) {
    id = number(m, 0);
    uint32_t n = number(m, 4);
    size_t i = 8;
    if (!id || !n || n > 10000) return false;
    for (; n; n--) {
        if (m.size() - i < 4) return false;
        uint32_t l = number(m, i);
        i += 4;
        if (l > m.size() - i) return false;
        f.push_back(m.substr(i, l));
        i += l;
    }
    return true;
}

int serve(const std::shared_ptr<Program> &p, const std::string &exe, const Fields &info, std::vector<int> &kids) {
    std::string head, body;
    if (p->win && !hand_over(p, 0, {"events"}, exe, kids)) return 1;
    for (;;) {
        head.clear();
        body.clear();
        if (!receive(*p, head, 4)) return 0;
        uint32_t size = number(head, 0), id;
        Fields f;
        if (size < 8 || size > MAX_MESSAGE || !receive(*p, body, size) || !parse(body, id, f)) return 1;
        const std::string &op = f[0];
        if (op == "exit") return f.size() > 1 ? atoi(f[1].c_str()) & 255 : 0;
        if (op == "info") p->answer(id, info);
        else if (op == "frame") p->answer(id, {std::to_string(frame(*p, f))});
        else if (op == "out") {
            if (f.size() > 2 && !p->win) u::write_str(f[1] == "2" ? 2 : 1, f[2]);
            p->answer(id, {"0"});
        } else if (op == "run" || op == "fetch" || op == "in" || (f.size() > 1 && u::starts_with(f[1], "/dev/"))) {
            for (size_t i = 0; i < kids.size();) {  // the ones that ended
                if (sys_waitpid(kids[i], nullptr, 1) != 0) kids.erase(kids.begin() + (long)i);
                else i++;
            }
            bool ok = ++p->jobs <= MAX_JOBS && hand_over(p, id, f, exe, kids);
            if (!ok) {
                p->jobs--;
                p->answer(id, {std::to_string(-EAGAIN)});
            }
        } else {
            std::string out;
            int r = file(*p, f, out);
            p->answer(id, {std::to_string(r < 0 ? r : 0), r < 0 ? "" : out});
        }
    }
}

}  // namespace

// Started by the window system with the window number; in the Terminal it asks for a window.
int cmd_javavm(int argc, char **argv) {
    char exe[SHIELD_PATH_MAX], pkg[64];
    sys_exe(exe, sizeof exe, pkg, sizeof pkg);
    if (argc == 3 && !strcmp(argv[1], "--request")) return worker(strtoll(argv[2], nullptr, 10));
    std::string code;
    int r = u::read_file(exe, code);
    if (r < 0) {
        u::err("%s: %s\n", u::basename(exe).c_str(), u::strerr(r).c_str());
        return 1;
    }
    size_t nl = code.find('\n');
    if (nl == std::string::npos) return 1;
    bool console = code.compare(0, nl, "#!native javavm console") == 0;
    auto p = std::make_shared<Program>();
    std::string name;
    if (!console) {
        p->win = argc > 1 ? strtoll(argv[1], nullptr, 10) : 0;
        if (!appwin::attach(p->win)) {
            r = sys_open_window(exe);
            if (r < 0) u::err("Este aplicativo precisa da interface gráfica.\n");
            return r < 0;
        }
        name = u::basename(exe);
        if (name == "run") name = u::basename(u::dirname(u::dirname(exe)));
        else if (u::ends_with(name, ".run")) name.resize(name.size() - 4);
    }
    // data of the apps: /data/System/<account>/<package> for the ones that come with the system, /data/user/... for the others
    std::string list, id = *pkg ? std::string(pkg) : "test-" + u::sha256_hex(exe).substr(0, 12);
    bool base = false;
    u::read_file("/etc/spi/preinstall", list);
    for (auto &l : u::split(list, '\n')) base |= *pkg && u::trim(l) == id;
    p->data = "/data/" + std::string(base ? "System" : "user") + "/" + u::username(sys_getuid()) + "/" + id;
    u::mkdir_p(p->data, 0700);
    Fields info = {"0", u::username(sys_getuid()), u::home(), p->data, u::locale(), name};
    if (console)
        for (int i = 1; i < argc; i++) info.push_back(argv[i]);
    sys_confine();
    code.erase(0, nl + 1);
    p->id = sys_java_start(code.data(), code.size(), &p->sock);
    int status = 1;
    std::vector<int> kids;
    if (p->id >= 0) {
        status = serve(p, exe, info, kids);
        p->over = true;
        shutdown(p->sock, SHUT_RDWR);
        for (int k : kids) sys_kill(k, K_SIGKILL);
        sys_java_stop(p->id);
    } else if (console) u::err("%s: %s\n", u::basename(exe).c_str(), u::strerr(p->id).c_str());
    else {
        std::string why = p->id == -EBUSY ? u::tr("Feche o outro aplicativo Java antes de abrir este.") : u::tr("O Java não pôde ser iniciado.");
        frame(*p, {"frame", "0", name, "1", "", "error", "-1", why, ""});
    }
    if (p->win) appwin::finish(p->win);
    return status;
}
