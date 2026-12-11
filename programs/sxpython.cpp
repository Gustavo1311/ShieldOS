// Shield OS - python and python3 (package python): "#!shield-native sxpython python".
// The interpreter (userland/python) is written from scratch; this part gives it the Terminal, the files and
// the clock of Shield OS.
#include "../userland/python/py.h"
#include "programs.h"
#include "ulib.h"

#include <chrono>
#include <cstring>
#include <ctime>
#include <string>
#include <vector>

namespace {

struct ShieldHost : py::Host {
    void write_out(const std::string &s) override { u::write_str(1, s); }
    void write_err(const std::string &s) override { u::write_str(2, s); }
    bool read_line(std::string &line) override { return u::read_line(0, line); }
    int read_file(const std::string &path, std::string &data) override { return u::read_file(path, data); }
    int write_file(const std::string &path, const std::string &data, bool append) override {
        return u::write_file(path, data, append);
    }
    int list_dir(const std::string &path, std::vector<std::string> &names) override {
        std::vector<kdirent_t> ents;
        int r = u::list_dir(path, ents);
        if (r < 0) return r;
        for (auto &e : ents) names.push_back(e.name);
        return 0;
    }
    int stat(const std::string &path, bool &is_dir, int64_t &size) override {
        kstat_t st;
        int r = sys_stat(path.c_str(), &st);
        if (r < 0) return r;
        is_dir = st.type == KT_DIR;
        size = (int64_t)st.size;
        return 0;
    }
    int mkdir(const std::string &path) override { return sys_mkdir(path.c_str(), 0755); }
    int remove(const std::string &path) override { return sys_unlink(path.c_str()); }
    int rmdir(const std::string &path) override { return sys_rmdir(path.c_str()); }
    int rename(const std::string &from, const std::string &to) override { return sys_rename(from.c_str(), to.c_str()); }
    std::string getcwd() override { return u::cwd(); }
    std::string getenv(const std::string &name) override { return u::getenv(name.c_str()); }
    double now() override {
        using namespace std::chrono;
        return duration<double>(system_clock::now().time_since_epoch()).count();
    }
    double monotonic() override {
        using namespace std::chrono;
        return duration<double>(steady_clock::now().time_since_epoch()).count();
    }
    void sleep(double seconds) override { sys_sleep_ms((int)(seconds * 1000)); }
    uint64_t random_seed() override {
        uint64_t s = 0;
        if (sys_getrandom(&s, sizeof s) < 0) s = (uint64_t)time(nullptr);
        return s;
    }
    bool interrupted() override { return u::interrupted(); }
};

void usage() {
    u::out("%s", u::tr("uso: python [arquivo.py [argumentos...]]\n     python -c \"código\" [argumentos...]\n     python --version\nSem arquivo, abre o modo interativo (saia com exit() ou Ctrl+D). Veja: man python\n"));
}

}  // namespace

int cmd_python(int argc, char **argv) {
    ShieldHost host;
    int i = 1;
    while (i < argc && argv[i][0] == '-' && argv[i][1]) {
        std::string a = argv[i];
        if (a == "--version" || a == "-V") {
            std::string version = std::string("Python ") + py::VERSION + "\n";  // the same in every language
            u::write_str(1, version);
            return 0;
        }
        if (a == "-h" || a == "--help") {
            usage();
            return 0;
        }
        if (a == "-c") {
            if (i + 1 >= argc) {
                u::err("%s", u::tr("python: -c precisa de um código\n"));
                return 2;
            }
            std::vector<std::string> args = {"-c"};
            for (int k = i + 2; k < argc; k++) args.push_back(argv[k]);
            py::Python p(host, args);
            return p.run_source(argv[i + 1], "<string>");
        }
        if (a == "-u" || a == "-B" || a == "-I" || a == "-E" || a == "-s" || a == "-q") {  // nothing to change here
            i++;
            continue;
        }
        if (a == "--") {
            i++;
            break;
        }
        u::err(u::tr("python: opção desconhecida: %s\n"), a.c_str());
        usage();
        return 2;
    }
    if (i >= argc || std::string(argv[i]) == "-") {
        py::Python p(host, {""});
        u::out(u::tr("Python %s no Shield OS (feito do zero). Digite exit() para sair.\n"), py::VERSION);
        return p.repl();
    }
    std::vector<std::string> args;
    for (int k = i; k < argc; k++) args.push_back(argv[k]);
    py::Python p(host, args);
    return p.run_file(argv[i]);
}

SHIELD_PROGRAM("python", cmd_python)

int cmd_python3(int argc, char **argv) { return cmd_python(argc, argv); }
SHIELD_PROGRAM("python3", cmd_python3)

const ShieldProgramV1 *const shield_programs[] = {&program_cmd_python, &program_cmd_python3, nullptr};
const char *const shield_program_names[] = {"python", "python3", nullptr};
