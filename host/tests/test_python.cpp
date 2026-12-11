// Shield OS - the Python interpreter (userland/python) on the computer: runs a file, -c code, or the
// interactive mode with a Host made of POSIX calls. tests/python_test.py compares what it prints with CPython's.
#include "../../userland/python/py.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fstream>
#include <iostream>
#include <sstream>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>

namespace {

struct PosixHost : py::Host {
    void write_out(const std::string &s) override { fwrite(s.data(), 1, s.size(), stdout), fflush(stdout); }
    void write_err(const std::string &s) override { fwrite(s.data(), 1, s.size(), stderr), fflush(stderr); }
    bool read_line(std::string &line) override { return (bool)std::getline(std::cin, line); }
    int read_file(const std::string &path, std::string &data) override {
        struct stat st;
        if (::stat(path.c_str(), &st) < 0) return -errno;
        if (S_ISDIR(st.st_mode)) return -EISDIR;
        std::ifstream f(path, std::ios::binary);
        if (!f) return -EACCES;
        std::stringstream ss;
        ss << f.rdbuf();
        data = ss.str();
        return 0;
    }
    int write_file(const std::string &path, const std::string &data, bool append) override {
        FILE *f = fopen(path.c_str(), append ? "ab" : "wb");
        if (!f) return -errno;
        fwrite(data.data(), 1, data.size(), f);
        fclose(f);
        return 0;
    }
    int list_dir(const std::string &path, std::vector<std::string> &names) override {
        DIR *d = opendir(path.c_str());
        if (!d) return -errno;
        while (dirent *e = readdir(d)) names.push_back(e->d_name);
        closedir(d);
        std::sort(names.begin(), names.end());
        return 0;
    }
    int stat(const std::string &path, bool &is_dir, int64_t &size) override {
        struct stat st;
        if (::stat(path.c_str(), &st) < 0) return -errno;
        is_dir = S_ISDIR(st.st_mode);
        size = st.st_size;
        return 0;
    }
    int mkdir(const std::string &path) override { return ::mkdir(path.c_str(), 0755) < 0 ? -errno : 0; }
    int remove(const std::string &path) override { return ::unlink(path.c_str()) < 0 ? -errno : 0; }
    int rmdir(const std::string &path) override { return ::rmdir(path.c_str()) < 0 ? -errno : 0; }
    int rename(const std::string &a, const std::string &b) override { return ::rename(a.c_str(), b.c_str()) < 0 ? -errno : 0; }
    std::string getcwd() override {
        char b[4096];
        return ::getcwd(b, sizeof b) ? b : "/";
    }
    std::string getenv(const std::string &name) override {
        const char *v = ::getenv(name.c_str());
        return v ? v : "";
    }
    double now() override {
        using namespace std::chrono;
        return duration<double>(system_clock::now().time_since_epoch()).count();
    }
    double monotonic() override {
        using namespace std::chrono;
        return duration<double>(steady_clock::now().time_since_epoch()).count();
    }
    void sleep(double s) override { std::this_thread::sleep_for(std::chrono::duration<double>(s)); }
    uint64_t random_seed() override { return 12345; }
};

}  // namespace

int main(int argc, char **argv) {
    PosixHost host;
    if (argc >= 3 && std::string(argv[1]) == "-c") {
        std::vector<std::string> args = {"-c"};
        for (int i = 3; i < argc; i++) args.push_back(argv[i]);
        py::Python p(host, args);
        return p.run_source(argv[2], "<string>");
    }
    if (argc >= 2 && std::string(argv[1]) != "-") {
        std::vector<std::string> args(argv + 1, argv + argc);
        py::Python p(host, args);
        return p.run_file(argv[1]);
    }
    py::Python p(host, {""});
    return p.repl();
}
