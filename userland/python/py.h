// Shield OS - Python: an interpreter of Python 3 written from scratch (package python, program sxpython).
// This header is all the system sees: the interpreter itself does not know the system, it asks the Host for
// the terminal, the files and the clock (the Terminal gives one in programs/sxpython.cpp, the tests another).
#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace py {

const char *const VERSION = "3.12.0";  // the language it follows (a part of it: see man python)

struct Host {
    virtual ~Host() = default;
    virtual void write_out(const std::string &s) = 0;
    virtual void write_err(const std::string &s) = 0;
    virtual bool read_line(std::string &line) = 0;  // without the end of line; false at the end of the input
    // files: 0 or more when it worked, -errno otherwise
    virtual int read_file(const std::string &path, std::string &data) = 0;
    virtual int write_file(const std::string &path, const std::string &data, bool append) = 0;
    virtual int list_dir(const std::string &path, std::vector<std::string> &names) = 0;
    virtual int stat(const std::string &path, bool &is_dir, int64_t &size) = 0;
    virtual int mkdir(const std::string &path) = 0;
    virtual int remove(const std::string &path) = 0;
    virtual int rmdir(const std::string &path) = 0;
    virtual int rename(const std::string &from, const std::string &to) = 0;
    virtual std::string getcwd() = 0;
    virtual std::string getenv(const std::string &name) = 0;
    virtual double now() = 0;        // seconds since 1970
    virtual double monotonic() = 0;  // seconds, only differences matter
    virtual void sleep(double seconds) = 0;
    virtual uint64_t random_seed() = 0;
    virtual bool interrupted() { return false; }  // Ctrl+C
};

class Interp;

// One interpreter: its modules and globals live while it lives.
class Python {
public:
    Python(Host &host, const std::vector<std::string> &argv);
    ~Python();
    // runs a program; answers the exit code (0, 1 after an error shown with its traceback, or sys.exit's)
    int run_file(const std::string &path);
    int run_source(const std::string &source, const std::string &filename);
    // the interactive mode: >>> and ... until the end of the input or exit()
    int repl();

private:
    std::unique_ptr<Interp> in;
};

}  // namespace py
