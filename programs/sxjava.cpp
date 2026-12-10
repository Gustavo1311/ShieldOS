// Shield OS - javac, java and jar (package java): "#!shield-native sxjava <program>".
// They work like the ones of the JDK. The Java tool of the package does the work (compiler/Jdk.java, with the
// ECJ compiler and the D8 converter); this part reads the files and the folders the person names, checks the
// signature of the tool like devtool does, writes what it answers and, for java, runs the program it made in
// the isolated Java process of Shield OS (javavm).
#include "programs.h"
#include "spi_format.h"
#include "ulib.h"

#include <cstdlib>
#include <cstring>
#include <set>
#include <string>
#include <vector>

namespace {

// the tool runs in the memory of the app: what it receives has a limit
const size_t MAX_FILE = 8u << 20, MAX_ALL = 32u << 20;

void put(std::string &o, const std::string &s) {
    for (int i = 0; i < 4; i++) o += (char)((s.size() >> (8 * i)) & 0xff);
    o += s;
}

bool take(const std::string &s, size_t &i, std::string &out) {
    if (s.size() - i < 4) return false;
    size_t n = 0;
    for (int k = 0; k < 4; k++) n |= (size_t)(unsigned char)s[i++] << (8 * k);
    if (n > s.size() - i) return false;
    out = s.substr(i, n);
    i += n;
    return true;
}

// the arguments for the tool and the files it reads
struct Request {
    const char *name;
    std::vector<std::string> args;
    std::vector<std::string> listed;  // files of the folders named, after --shield-files
    std::string files;
    std::set<std::string> added;
    size_t total = 0;
    bool full = false;

    void add(const std::string &path) {
        if (added.count(path) || full) return;
        kstat_t st;
        if (sys_stat(path.c_str(), &st) < 0 || st.type != KT_REG) return;  // the tool says what is missing
        std::string d;
        if (st.size > MAX_FILE || total + st.size > MAX_ALL || u::read_file(path, d) < 0) {
            full = st.size > MAX_FILE || total + st.size > MAX_ALL;
            return;
        }
        total += d.size();
        added.insert(path);
        put(files, path);
        put(files, d);
    }

    // a file, or every file of a folder (with that ending, or any)
    void tree(const std::string &path, const std::string &ending, int depth = 0) {
        if (!u::is_dir(path)) {
            if (depth == 0 && u::exists(path)) {
                listed.push_back(path);
                add(path);
            }
            return;
        }
        if (depth > 32) return;
        std::vector<kdirent_t> ents;
        if (u::list_dir(path, ents) < 0) return;
        for (auto &e : ents) {
            std::string n = e.name;
            if (n == "." || n == "..") continue;
            std::string p = path == "." ? n : u::join(path, n);
            if (e.type == KT_DIR) tree(p, ending, depth + 1);
            else if (e.type == KT_REG && (ending.empty() || u::ends_with(p, ending))) {
                listed.push_back(p);
                add(p);
            }
        }
    }

    // the folders and .jar files of a classpath, separated by ":"
    void classpath(const std::string &cp) {
        for (auto &e : u::split(cp, ':')) tree(e.empty() ? "." : e, ".class");
    }
};

// runs the tool of the java package and writes what it answers; returns its status
int tool(Request &q) {
    char exe[SHIELD_PATH_MAX], pkg[64], key[65] = "";
    sys_exe(exe, sizeof exe, pkg, sizeof pkg);
    std::string base = u::dirname(u::dirname(exe)) + "/lib/apps/java", tag = "tool:java", dex, lib, sig;
    if (u::read_file(base + ".dex", dex) < 0 || u::read_file(base + ".sig", sig) < 0) {
        u::err("%s: ferramenta incompleta. Instale o pacote de novo.\n", q.name);
        return 1;
    }
    u::read_file(base + ".lib", lib);
    uint8_t pk[32], s[64], msg[64];
    std::string all = dex + lib;
    sha256(tag.data(), tag.size(), msg);
    sha256(all.data(), all.size(), msg + 32);
    all.clear();
    if (sys_app_key(key) < 0 || !spi::from_hex(key, pk, 32) || !spi::from_hex(u::trim(sig), s, 64) || ed25519_verify(s, msg, 64, pk) != 0) {
        sys_audit("tool.reject", base.c_str());
        u::err("%s: recusado, a assinatura não confere.\n", q.name);
        return 1;
    }
    if (q.full) {
        u::err(u::tr("%s: os arquivos passam do limite (8 MB cada, 32 MB no total).\n"), q.name);
        return 1;
    }
    std::vector<std::string> args = q.args;
    if (!q.listed.empty()) {
        args.push_back("--shield-files");
        args.insert(args.end(), q.listed.begin(), q.listed.end());
    }
    std::string req;
    put(req, lib);
    put(req, u::locale());
    put(req, u::username(sys_getuid()));
    put(req, std::to_string(args.size()));
    for (auto &a : args) put(req, a);
    req += q.files;
    q.files.clear();
    char *out = nullptr;
    size_t len = 0;
    int r = sys_tool_run(dex.data(), dex.size(), req.data(), req.size(), &out, &len);
    if (r < 0) {
        u::err("%s: %s\n", q.name, u::strerr(r).c_str());
        return 1;
    }
    std::string res(out, len), status, text, path, mode, data;
    free(out);
    size_t i = 0;
    if (!take(res, i, status) || !take(res, i, text)) return 1;
    while (take(res, i, path) && take(res, i, mode) && take(res, i, data)) {
        uint32_t m = mode == "x" ? 0755 : 0644;
        r = u::mkdir_p(u::dirname(path));
        if (r >= 0) r = u::write_file(path, data, false, m);
        if (r >= 0) r = sys_chmod(path.c_str(), m);
        if (r < 0) {
            u::err("%s: %s: %s\n", q.name, path.c_str(), u::strerr(r).c_str());
            return 1;
        }
    }
    int st = atoi(status.c_str());
    u::write_str(st ? 2 : 1, text);
    return st;
}

}  // namespace

int cmd_javac(int argc, char **argv) {
    Request q{"javac", {"--javac"}, {}, {}, {}, 0, false};
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        q.args.push_back(a);
        if ((a == "-cp" || a == "-classpath" || a == "--class-path") && i + 1 < argc) {
            q.args.push_back(argv[++i]);
            q.classpath(argv[i]);
        } else if (u::ends_with(a, ".java")) q.add(a);
    }
    return tool(q);
}

int cmd_java(int argc, char **argv) {
    Request q{"java", {"--java"}, {}, {}, {}, 0, false};
    std::string cp = ".", main, jar;
    int i = 1;
    for (; i < argc; i++) {
        std::string a = argv[i];
        if ((a == "-cp" || a == "-classpath" || a == "--class-path") && i + 1 < argc) cp = argv[++i];
        else if (a == "-jar" && i + 1 < argc) {
            jar = argv[++i];
            i++;
            break;
        } else if (a == "-version" || a == "--version" || a == "-showversion") {
            q.args.push_back("-version");
            return tool(q);
        } else if (a == "-h" || a == "-help" || a == "--help" || a == "-?") {
            tool(q);  // the usage
            return 0;
        } else if (u::starts_with(a, "-D") || u::starts_with(a, "-X") || a == "-ea" || a == "-da" || a == "-server" || a == "-client" || u::starts_with(a, "-verbose")) {
            // nothing to do on the Android runtime
        } else if (!a.empty() && a[0] == '-') {
            u::err(u::tr("java: opção desconhecida: %s\n"), a.c_str());
            return 2;
        } else {
            main = a;
            i++;
            break;
        }
    }
    if (main.empty() && jar.empty()) return tool(q);  // the usage
    // the program made by the tool: run once and removed
    std::string dir = u::home() + "/.cache/java", target = dir + "/run-" + std::to_string(sys_getpid());
    q.args.push_back(target);
    if (!jar.empty()) {
        q.args.push_back("-jar");
        q.args.push_back(jar);
        q.tree(jar, "");
    } else {
        q.args.push_back(main);
        q.classpath(cp);
    }
    int r = tool(q);
    if (r != 0) return r;
    std::vector<std::string> run = {target};
    for (; i < argc; i++) run.push_back(argv[i]);
    int st = u::run(run);
    sys_unlink(target.c_str());
    if (st < 0) {
        u::err("java: %s\n", u::strerr(st).c_str());
        return 1;
    }
    return st;
}

int cmd_jar(int argc, char **argv) {
    Request q{"jar", {"--jar"}, {}, {}, {}, 0, false};
    std::string base;
    bool after_c = false;
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        q.args.push_back(a);
        if (i == 1) continue;  // the options, such as cvf
        if (a == "-C") {
            after_c = true;
            continue;
        }
        if (after_c) {  // the folder of -C: only what is named after it is read
            base = a;
            after_c = false;
            continue;
        }
        q.tree(base.empty() ? a : u::join(base, a), "");
    }
    return tool(q);
}

SHIELD_PROGRAM("javac", cmd_javac)
SHIELD_PROGRAM("java", cmd_java)
SHIELD_PROGRAM("jar", cmd_jar)

const ShieldProgramV1 *const shield_programs[] = {&program_cmd_javac, &program_cmd_java, &program_cmd_jar, nullptr};
const char *const shield_program_names[] = {"javac", "java", "jar", nullptr};
