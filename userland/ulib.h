// Shield OS - userland base library (the equivalent of a minimal "libc").
#pragma once
#include <string>
#include <vector>
#include <map>
#include <cstdint>
#include <cstdarg>
#include <cctype>
#include <cstddef>

extern "C" {
#include "shield/syscall.h"
#include "shield/crypto.h"
#include "shield/kernel.h"
}

#define C_RESET "\033[0m"
#define C_BOLD "\033[1m"
#define C_RED "\033[31m"
#define C_GREEN "\033[32m"
#define C_YELLOW "\033[33m"
#define C_BLUE "\033[34m"
#define C_MAGENTA "\033[35m"
#define C_CYAN "\033[36m"
#define C_GRAY "\033[90m"

namespace u {

void write_str(int fd, const std::string &s);
void out(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void err(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void fdprintf(int fd, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
std::string fmt(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
std::string strerr(int e);
const char *tr(const char *pt);  // translates to the system language
void load_locale();
const char *locale();

int read_file(const std::string &path, std::string &out);
int write_file(const std::string &path, const std::string &data, bool append = false, uint32_t mode = 0644);
int read_fd_all(int fd, std::string &out);
bool read_line(int fd, std::string &line);
std::string read_password(const std::string &prompt);
std::string ask(const std::string &prompt);
bool confirm(const std::string &prompt);

std::vector<std::string> split(const std::string &s, char sep, bool skip_empty = true);
std::vector<std::string> split_ws(const std::string &s);
std::string trim(const std::string &s);
bool starts_with(const std::string &s, const std::string &p);
bool ends_with(const std::string &s, const std::string &p);
std::string basename(const std::string &p);
std::string dirname(const std::string &p);
std::string join(const std::string &a, const std::string &b);
std::string lower(const std::string &s);
size_t width(const std::string &s);  // columns on the screen: colors take none
std::string pad(const std::string &s, size_t w);  // s and spaces up to w columns (accents count as one)
// names in columns like GNU ls: as many as fit in "screen", top to bottom, each as wide as its longest name.
// shown: what is printed for each name (with colors), or empty to print the names
std::string columns(const std::vector<std::string> &names, const std::vector<std::string> &shown, size_t screen);

std::string getenv(const char *name, const std::string &def = "");
std::string cwd();
std::string home();
std::string username(uint32_t uid);
std::string groupname(uint32_t gid);
long group_gid(const std::string &name);
long user_uid(const std::string &name);
bool is_root();

bool exists(const std::string &p);
bool is_dir(const std::string &p);
int mkdir_p(const std::string &path, uint32_t mode = 0755);
int remove_tree(const std::string &path);
// the backups kept by factory-reset (/var/lib/shield-backup/guardados) into ~/Backup of the account, which gets them
void give_kept_backups(const std::string &user);
int list_dir(const std::string &path, std::vector<kdirent_t> &out, bool sorted = true);

std::string hex(const uint8_t *b, size_t n);
std::string hex(const std::string &s);
bool unhex(const std::string &h, std::vector<uint8_t> &out);
std::string human_size(uint64_t n);
std::string mode_string(int type, uint32_t mode);
std::string time_string(int64_t t, const char *fmt = "%Y-%m-%d %H:%M");
std::string sha256_hex(const std::string &data);

std::string resolve_cmd(const std::string &name);
int spawn(const std::vector<std::string> &argv, int uid = -1, int fd_in = -1, int fd_out = -1, int fd_err = -1,
          int pgid = -1, const std::string &path = "");
int run(const std::vector<std::string> &argv, int uid = -1, int fd_in = -1, int fd_out = -1, int fd_err = -1);
bool interrupted();
const char *arch();  // processor the packages with native code are made for: arm64, arm or x64
// Tor from its official package: installs it on first use (install(): returns 0 when it worked), checks the
// signature and starts it. step(done, total) shows the progress and cancels when it returns 0.
// Answers the port, or -ENOPKG (not installed), -EBADMSG (bad signature), -EINTR (cancelled) or another error.
int tor_start(int (*step)(long done, long total), int (*install)());

// Progress bar of the Terminal. "from" is what was already done before, which does not count for the time left.
void bar_start(bool quiet, long from = 0, bool speed = false);
int bar_step(long done, long total);  // percentage | seconds left << 8, or -1

std::string config_get(const std::string &file, const std::string &key, const std::string &def = "");

struct Args {
    std::string flags;
    std::map<char, std::string> vals;
    std::vector<std::string> pos;
    Args(int argc, char **argv, const char *with_value = "");
    bool has(char c) const;
    std::string val(char c, const std::string &def = "") const;
};

}  // namespace u

// security commands reused by the shutdown hook
void vault_lock_all_for_shutdown();
int vault_lock_user(uint32_t uid, bool quiet);

namespace spi { struct Package; }
// 1 trusted, 0 unknown key, -1 unsigned
int spi_trust_level(const spi::Package &pkg);
