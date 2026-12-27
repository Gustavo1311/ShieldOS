// Shield OS - backup: copies the files and settings of an account into one encrypted file, and puts them back.
//
//   backup key                      a new security key: 20 letters, digits and symbols (nothing that looks alike)
//   backup conferir                 stdin: a key; says if it has that form
//   backup scan <account>           what there is to copy, by item (with progress lines while it looks)
//   backup create <account> <file>  stdin: the key, then what to copy (one item a line, or "item<TAB>path")
//   backup info <file>              stdin: the key; prints what the backup holds
//   backup restore <file> <account> stdin: the key, then the items to put back
//                                   (an empty key line: the one kept when the backup was made or first opened)
//   backup esquecer <file>...       deletes backups of ~/Backup and the keys kept for them
//   backup auto [account]           automatic backups that are due (run by init every minute, as root); with an
//                                   account, that one now, whatever the time
//   backup --fundo <log> <command> ...  the same, in the background: what it prints goes to <log>
//
// The .sbk file: "SBKP" | version 1 | PBKDF2 iterations (u32) | salt[16] | nonce[12] (all in clear, 37 bytes), then
// blocks of up to 1 MiB: length (u32) | last (u8) | ChaCha20-Poly1305 of the bytes | tag[16]. The nonce of a block is
// the one of the header with its number mixed in; the header, the number, the length and "last" are authenticated
// with it, so a block cut, removed, swapped or added is noticed. Inside: the list of items, then each file (item,
// path, mode, date, size, bytes). The key is not tied to this phone: the backup opens on another one.
#include "ulib.h"
#include <shield/own_hash.h>
#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <map>
#include <set>

namespace {

const char KEY_LETTERS[] = "ABCDEFGHJKLMNPQRSTUVWXYZabcdefghijkmnpqrstuvwxyz";
const char KEY_DIGITS[] = "23456789";  // no 0 or 1: they look like O and l
const char KEY_SYMBOLS[] = "!#$%&*+-=?@^_~";
const size_t KEY_LEN = 20, KEY_MIN_SYMBOLS = 4, KEY_MIN_DIGITS = 2;
const size_t BLOCK = 1u << 20;
const size_t HDR = 37;
const uint32_t MIN_ITERATIONS = 200000;
// settings of the whole system that belong in a backup (the rest of /etc/shield is about this phone: who logged in
// last, fingerprints)
const char *const SYSTEM_FILES[] = {"locale", "privacy.conf"};
// settings of the person that the shell keeps in Android, written by it into the folder of Shield Backup
const char *const PERSON_FILES[] = {"aparencia.conf", "regiao.conf"};
// what a restore leaves for the next start (init runs "backup aplicar" before the services)
const char PENDING[] = "/var/lib/shield-backup/pendente";
// made from the account files (only root reads /etc/shadow): "conta" is the password of the account, "contas" the
// other accounts of the phone (name, administrator or not, password)
const char *const ACCOUNT_PARTS[] = {"conta", "contas"};
// data folders of the system itself, not of an app of the person: never in a backup (nor put back from an old one)
const char *const NOT_IN_BACKUP[] = {"app-backup", "system-update", "shield-ui"};
// in the home folder, what is not of the person: Shield Backup's own logs, thumbnails
const char *const HOME_SKIP[] = {"Midia", "Backup", "Vault", ".vault", ".cache"};
// Véu: lists that are added to what is there when put back (nothing of the phone is lost)
const char *const MERGED[] = {"favoritos", "historico", "atalhos"};

// "backup auto" from init: nobody reads it. Per thread: the programs of Shield OS share one memory, and a
// global would silence every backup that runs after it
thread_local bool quiet = false;

// a line for the app that reads it (Shield Backup), not for people: never translated
void say(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void say(const char *fmt, ...) {
    if (quiet) return;
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    int len = vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (len > 0) u::write_str(1, std::string(buf, std::min<size_t>((size_t)len, sizeof buf - 1)));
}

void put_le(std::string &s, uint64_t v, int n) {
    for (int i = 0; i < n; i++) s += (char)((v >> (8 * i)) & 0xff);
}
uint64_t get_le(const uint8_t *p, int n) {
    uint64_t v = 0;
    for (int i = 0; i < n; i++) v |= (uint64_t)p[i] << (8 * i);
    return v;
}

std::string new_key() {
    const size_t nl = sizeof KEY_LETTERS - 1, nd = sizeof KEY_DIGITS - 1, ns = sizeof KEY_SYMBOLS - 1, all = nl + nd + ns;
    for (;;) {
        std::string k;
        size_t symbols = 0, digits = 0;
        while (k.size() < KEY_LEN) {
            uint8_t b;
            sys_getrandom(&b, 1);
            if (b >= 256 - 256 % all) continue;  // no bias
            size_t i = b % all;
            if (i < nl) k += KEY_LETTERS[i];
            else if (i < nl + nd) {
                k += KEY_DIGITS[i - nl];
                digits++;
            } else {
                k += KEY_SYMBOLS[i - nl - nd];
                symbols++;
            }
        }
        if (symbols >= KEY_MIN_SYMBOLS && digits >= KEY_MIN_DIGITS) return k;
        secure_zero(&k[0], k.size());
    }
}

// a key made by "backup key": 20 of its letters, digits and symbols, at least 4 symbols and 2 digits
bool key_ok(const std::string &k) {
    if (k.size() != KEY_LEN) return false;
    size_t symbols = 0, digits = 0;
    for (char c : k) {
        if (!c) return false;
        if (strchr(KEY_SYMBOLS, c)) symbols++;
        else if (strchr(KEY_DIGITS, c)) digits++;
        else if (!strchr(KEY_LETTERS, c)) return false;
    }
    return symbols >= KEY_MIN_SYMBOLS && digits >= KEY_MIN_DIGITS;
}

std::string clean_key(const std::string &k) {
    std::string out;
    for (char c : k)
        if (c != ' ' && c != '\t' && c != '\r' && c != '\n') out += c;
    return out;
}

void derive(const std::string &key, const uint8_t salt[16], uint32_t iters, uint8_t out[32]) {
    std::string k = clean_key(key);
    pbkdf2_sha256((const uint8_t *)k.data(), k.size(), salt, 16, iters, out, 32);
    secure_zero(&k[0], k.size());
}

void block_nonce(const uint8_t base[12], uint64_t n, uint8_t out[12]) {
    memcpy(out, base, 12);
    for (int i = 0; i < 8; i++) out[4 + i] ^= (uint8_t)(n >> (8 * i));
}

std::string block_aad(const std::string &hdr, uint64_t n, uint32_t len, bool last) {
    std::string a = hdr;
    put_le(a, n, 8);
    put_le(a, len, 4);
    a += (char)(last ? 1 : 0);
    return a;
}

bool write_all(int fd, const void *p, size_t n) {
    const char *c = (const char *)p;
    while (n) {
        ssize_t w = sys_write(fd, c, n);
        if (w <= 0) return false;
        c += w;
        n -= (size_t)w;
    }
    return true;
}

bool read_all(int fd, void *p, size_t n) {
    char *c = (char *)p;
    while (n) {
        ssize_t r = sys_read(fd, c, n);
        if (r <= 0) return false;
        c += r;
        n -= (size_t)r;
    }
    return true;
}

// writes the plain bytes as encrypted blocks
struct Sealer {
    int fd = -1;
    uint8_t key[32], base[12];
    std::string hdr, buf;
    uint64_t n = 0;
    bool ok = true;

    bool open(const std::string &path, const std::string &pass) {
        fd = sys_open(path.c_str(), K_O_WRONLY | K_O_CREAT | K_O_TRUNC, 0600);
        if (fd < 0) return false;
        uint8_t salt[16];
        sys_getrandom(salt, 16);
        sys_getrandom(base, 12);
        uint32_t iters = std::max<uint32_t>(MIN_ITERATIONS, (uint32_t)atol(u::config_get("/boot/kernel.cfg", "vault_iterations", "200000").c_str()));
        derive(pass, salt, iters, key);
        hdr = "SBKP";
        hdr += (char)1;
        put_le(hdr, iters, 4);
        hdr.append((const char *)salt, 16);
        hdr.append((const char *)base, 12);
        ok = write_all(fd, hdr.data(), hdr.size());
        return ok;
    }
    void block(bool last) {
        size_t len = std::min(buf.size(), BLOCK);
        std::string aad = block_aad(hdr, n, (uint32_t)len, last), out;
        put_le(out, len, 4);
        out += (char)(last ? 1 : 0);
        std::string ct(len, '\0');
        uint8_t nonce[12], tag[16];
        block_nonce(base, n, nonce);
        aead_encrypt(key, nonce, (const uint8_t *)aad.data(), aad.size(), (const uint8_t *)buf.data(), len, (uint8_t *)&ct[0], tag);
        out += ct;
        out.append((const char *)tag, 16);
        ok = ok && write_all(fd, out.data(), out.size());
        secure_zero(&buf[0], len);
        buf.erase(0, len);
        n++;
    }
    void put(const void *p, size_t len) {
        buf.append((const char *)p, len);
        while (buf.size() >= BLOCK) block(false);
    }
    void put(const std::string &s) { put(s.data(), s.size()); }
    bool finish() {
        block(true);  // put() keeps less than a block: this is all of it
        secure_zero(key, 32);
        if (sys_close(fd) < 0) ok = false;
        fd = -1;
        return ok;
    }
};

// reads them back: false at the first block that does not open (wrong key, a damaged or changed file)
struct Opener {
    int fd = -1;
    uint8_t key[32], base[12];
    std::string hdr, buf;
    size_t pos = 0;
    uint64_t n = 0;
    bool last = false, bad = false;

    // 0 ok, -1 not a backup, -2 wrong key or damaged
    int open(const std::string &path, const std::string &pass) {
        fd = sys_open(path.c_str(), K_O_RDONLY, 0);
        if (fd < 0) return -1;
        uint8_t h[HDR];
        if (!read_all(fd, h, HDR) || memcmp(h, "SBKP", 4) != 0 || h[4] != 1) return -1;
        hdr.assign((const char *)h, HDR);
        uint32_t iters = (uint32_t)get_le(h + 5, 4);
        if (iters < 1000 || iters > 50000000) return -1;
        memcpy(base, h + 25, 12);
        derive(pass, h + 9, iters, key);
        return more() ? 0 : -2;
    }
    bool more() {
        if (last) return false;
        uint8_t lh[5];
        if (!read_all(fd, lh, 5)) return !(bad = true);  // cut before the last block
        uint32_t len = (uint32_t)get_le(lh, 4);
        bool is_last = lh[4] == 1;
        if (len > BLOCK || lh[4] > 1) return !(bad = true);
        std::string ct(len + 16, '\0');
        if (!read_all(fd, &ct[0], ct.size())) return !(bad = true);
        std::string aad = block_aad(hdr, n, len, is_last), pt(len, '\0');
        uint8_t nonce[12];
        block_nonce(base, n, nonce);
        if (aead_decrypt(key, nonce, (const uint8_t *)aad.data(), aad.size(), (const uint8_t *)ct.data(), len, (const uint8_t *)ct.data() + len,
                         (uint8_t *)&pt[0]) != 0)
            return !(bad = true);
        buf.erase(0, pos);
        pos = 0;
        buf += pt;
        n++;
        last = is_last;
        if (last) {
            char extra;
            if (sys_read(fd, &extra, 1) > 0) return !(bad = true);  // something added after the end
        }
        return true;
    }
    bool get(void *p, size_t len) {
        while (buf.size() - pos < len)
            if (!more()) return false;
        memcpy(p, buf.data() + pos, len);
        pos += len;
        return true;
    }
    bool get(std::string &s, size_t len) {
        s.resize(len);
        return len == 0 || get(&s[0], len);
    }
    void close() {
        secure_zero(key, 32);
        if (fd >= 0) sys_close(fd);
        fd = -1;
    }
};

struct Item {
    std::string id, root;  // root: the folder it comes from on this phone
    uint64_t files = 0, bytes = 0;
    std::string account;
};

struct FileRef {
    std::string item, rel, full;
    char type;
    uint32_t mode;
    int64_t mtime;
    uint64_t size;
    bool made = false;  // its bytes are in data, not in a file
    std::string data;
};

std::string backup_dir_of(const std::string &account) { return "/data/System/" + account + "/app-backup"; }

bool one_of(const std::string &s, const char *const *list, size_t n) {
    for (size_t i = 0; i < n; i++)
        if (s == list[i]) return true;
    return false;
}
#define ONE_OF(s, list) one_of(s, list, sizeof list / sizeof *list)

// ---------------- the keys kept on this phone ----------------
// Shield Backup keeps, in its folder of the account (out of every backup), the key of each backup made or opened
// here: chaves.tsv, "<salt of the header in hex>\t<path>\t<key>". The salt is new in every backup, so a copy or a
// renamed file is still known. Reinstalling the app or resetting the system erases /data, and with it the keys.

std::string keys_file(const std::string &account) { return backup_dir_of(account) + "/chaves.tsv"; }

// the salt of a backup, in hex ("" if it is not one)
std::string salt_of(const std::string &file) {
    int fd = sys_open(file.c_str(), K_O_RDONLY, 0);
    if (fd < 0) return "";
    uint8_t h[HDR];
    bool ok = read_all(fd, h, HDR) && memcmp(h, "SBKP", 4) == 0;
    sys_close(fd);
    return ok ? u::hex(h + 9, 16) : "";
}

// the lines of chaves.tsv as they are, the ones that match left out
void write_keys(const std::string &account, const std::string &data) {
    std::string d = backup_dir_of(account), f = keys_file(account);
    u::mkdir_p(d, 0700);
    std::string tmp = f + ".novo";
    if (u::write_file(tmp, data, false, 0600) < 0 || sys_rename(tmp.c_str(), f.c_str()) < 0) {
        sys_unlink(tmp.c_str());
        return;
    }
    long uid = u::user_uid(account);
    if (u::is_root() && uid >= 0) sys_chown(f.c_str(), (int)uid, (int)uid);
}

// the kept lines without the ones of a salt or a path, and without the ones whose file is gone
std::string keys_without(const std::string &account, const std::string &salt, const std::set<std::string> &paths) {
    std::string data, out;
    u::read_file(keys_file(account), data);
    for (auto &l : u::split(data, '\n')) {
        auto f = u::split(l, '\t', false);
        if (f.size() < 3 || f[0] == salt || paths.count(f[1]) || !u::exists(f[1])) continue;
        out += l + "\n";
    }
    secure_zero(&data[0], data.size());
    return out;
}

void remember_key(const std::string &account, const std::string &file, const std::string &key) {
    std::string salt = salt_of(file), k = clean_key(key);
    if (salt.empty() || k.empty() || account.empty()) return;
    std::string out = keys_without(account, salt, {file}) + salt + "\t" + file + "\t" + k + "\n";
    write_keys(account, out);
    secure_zero(&out[0], out.size());
    secure_zero(&k[0], k.size());
}

// the key kept for a backup ("" if none): by its salt; the automatic one also by auto.chave
std::string known_key(const std::string &account, const std::string &file) {
    std::string salt = salt_of(file), data, key;
    if (salt.empty() || account.empty()) return "";
    u::read_file(keys_file(account), data);
    for (auto &l : u::split(data, '\n')) {
        auto f = u::split(l, '\t', false);
        if (f.size() >= 3 && f[0] == salt) key = f[2];
    }
    secure_zero(&data[0], data.size());
    if (key.empty() && u::basename(file) == "automatico.sbk") {
        u::read_file(backup_dir_of(account) + "/auto.chave", key);
        key = clean_key(key);
    }
    return key;
}

// who the keys of a command are kept for: the account that runs it (root: the account named, if any)
std::string key_owner(const std::string &account) {
    if (u::is_root()) return account;
    return u::username(sys_getuid());
}

// the lines of a file split at ':'
std::vector<std::vector<std::string>> colon_lines(const std::string &file) {
    std::vector<std::vector<std::string>> out;
    std::string data;
    if (u::read_file(file, data) < 0) return out;
    for (auto &l : u::split(data, '\n'))
        if (!l.empty() && l[0] != '#') out.push_back(u::split(l, ':', false));
    secure_zero(&data[0], data.size());
    return out;
}

std::string shadow_hash(const std::string &name) {
    for (auto &f : colon_lines("/etc/shadow"))
        if (f.size() >= 2 && f[0] == name) return f[1];
    return "";
}

bool in_wheel(const std::string &name) {
    for (auto &f : colon_lines("/etc/group"))
        if (f.size() >= 4 && f[0] == "wheel")
            for (auto &m : u::split(f[3], ',', false))
                if (m == name) return true;
    return false;
}

// "conta": the password of the account (one's own, or any as root); "contas": the other people of the phone, only as
// root. Empty: nothing to say
std::string account_part(const std::string &part, const std::string &account) {
    if (part == "conta") {
        std::string h;
        if (u::is_root()) h = shadow_hash(account);
        else if (u::username(sys_getuid()) == account) {  // one's own password: the kernel gives it, never another's
            char buf[256];
            if (sys_own_hash(buf, sizeof buf) == 0) h = buf;
            secure_zero(buf, sizeof buf);
        }
        return h.empty() ? "" : h + "\n";
    }
    if (!u::is_root()) return "";  // the other people of the phone: only an administrator
    std::string out;
    for (auto &f : colon_lines("/etc/passwd")) {
        if (f.size() < 7 || f[0] == account) continue;
        long uid = strtol(f[2].c_str(), nullptr, 10);
        if (uid < 1000 || uid >= 60000) continue;
        std::string h = shadow_hash(f[0]);
        if (h.empty()) continue;
        out += f[0] + "\t" + (in_wheel(f[0]) ? "1" : "0") + "\t" + h + "\n";
    }
    return out;
}

bool safe_rel(const std::string &rel) {
    if (rel.empty() || rel[0] == '/' || rel.find('\0') != std::string::npos) return false;
    for (auto &part : u::split(rel, '/', false))
        if (part.empty() || part == "." || part == "..") return false;
    return true;
}

// the files under root/rel, folders first
void walk(const std::string &root, const std::string &rel, const std::set<std::string> &skip, std::vector<FileRef> &out, const std::string &item,
          long &seen, bool progress) {
    std::vector<kdirent_t> ents;
    if (u::list_dir(rel.empty() ? root : u::join(root, rel), ents) < 0) return;
    for (auto &e : ents) {
        std::string r = rel.empty() ? std::string(e.name) : rel + "/" + e.name;
        if (rel.empty() && skip.count(e.name)) continue;
        std::string full = u::join(root, r);
        kstat_t st;
        if (sys_stat(full.c_str(), &st) < 0) continue;
        if (st.type == KT_DIR) {
            out.push_back({item, r, full, 'd', st.mode, st.mtime, 0});
            walk(root, r, skip, out, item, seen, progress);
        } else if (st.type == KT_REG) {
            out.push_back({item, r, full, 'f', st.mode, st.mtime, st.size});
            if (progress && ++seen % 100 == 0) say("procurando\t%ld\n", seen);
        }
    }
}

std::vector<Item> items_of(const std::string &account) {
    std::vector<Item> v;
    std::string home = "/home/" + account;
    if (u::is_dir(home + "/Midia")) v.push_back({"galeria", home + "/Midia"});
    if (u::is_dir(home)) v.push_back({"arquivos", home});
    for (const char *kind : {"System", "user"}) {
        std::string d = std::string("/data/") + kind + "/" + account;
        std::vector<kdirent_t> ents;
        if (u::list_dir(d, ents) < 0) continue;
        for (auto &e : ents) {
            std::string pkg = e.name;
            if (ONE_OF(pkg, NOT_IN_BACKUP) || !u::is_dir(u::join(d, pkg))) continue;
            v.push_back({"app:" + pkg, u::join(d, pkg)});
        }
    }
    v.push_back({"sistema", "/etc/shield"});
    v.back().account = account;
    return v;
}

std::set<std::string> skip_of(const std::string &id) {
    if (id == "arquivos") return std::set<std::string>(std::begin(HOME_SKIP), std::end(HOME_SKIP));
    return {};
}

// the files of an item (for "sistema", only the settings that belong in a backup)
std::vector<FileRef> files_of(const Item &it, long &seen, bool progress) {
    std::vector<FileRef> out;
    if (it.id == "sistema") {
        for (const char *f : SYSTEM_FILES) {
            kstat_t st;
            std::string full = u::join(it.root, f);
            if (sys_stat(full.c_str(), &st) == 0 && st.type == KT_REG) out.push_back({it.id, f, full, 'f', st.mode, st.mtime, st.size});
        }
        if (it.account.empty()) return out;
        for (const char *f : PERSON_FILES) {
            kstat_t st;
            std::string full = u::join(backup_dir_of(it.account), f);
            if (sys_stat(full.c_str(), &st) == 0 && st.type == KT_REG) out.push_back({it.id, f, full, 'f', st.mode, st.mtime, st.size});
        }
        for (const char *p : ACCOUNT_PARTS) {
            std::string d = account_part(p, it.account);
            if (d.empty()) continue;
            FileRef r{it.id, p, "", 'f', 0600, (int64_t)time(nullptr), d.size()};
            r.made = true;
            r.data = d;
            out.push_back(r);
        }
        return out;
    }
    walk(it.root, "", skip_of(it.id), out, it.id, seen, progress);
    return out;
}

int fail(const std::string &code, const std::string &why, int status) {
    say("erro\t%s\t%s\n", code.c_str(), why.c_str());
    return status;
}

// stdin: the key on the first line, then one selection a line
void read_input(std::string &key, std::vector<std::string> &lines) {
    std::string all;
    u::read_fd_all(0, all);
    size_t nl = all.find('\n');
    key = all.substr(0, nl);
    if (nl != std::string::npos)
        for (auto &l : u::split(all.substr(nl + 1), '\n'))
            if (!u::trim(l).empty()) lines.push_back(l);
    secure_zero(&all[0], all.size());
}

bool chosen(const std::map<std::string, std::vector<std::string>> &sel, const FileRef &f) {
    auto it = sel.find(f.item);
    if (it == sel.end()) return false;
    if (it->second.empty()) return true;  // the whole item
    for (auto &p : it->second) {
        // "bloqueio-*": every file whose path starts so
        if (!p.empty() && p.back() == '*') {
            if (u::starts_with(f.rel, p.substr(0, p.size() - 1))) return true;
            continue;
        }
        if (f.rel == p || u::starts_with(f.rel, p + "/") || u::starts_with(p, f.rel + "/")) return true;  // inside it, or a folder on the way
    }
    return false;
}

int cmd_scan(const std::string &account) {
    long seen = 0;
    uint64_t total_files = 0, total_bytes = 0;
    for (auto &it : items_of(account)) {
        Item x = it;
        for (auto &f : files_of(it, seen, true))
            if (f.type == 'f') x.files++, x.bytes += f.size;
        total_files += x.files;
        total_bytes += x.bytes;
        say("item\t%s\t%llu\t%llu\t%s\n", x.id.c_str(), (unsigned long long)x.files, (unsigned long long)x.bytes, x.root.c_str());
    }
    say("total\t%llu\t%llu\n", (unsigned long long)total_files, (unsigned long long)total_bytes);
    return 0;
}

int create(const std::string &account, const std::string &out, std::string &key, const std::vector<std::string> &lines, uint64_t *files_out = nullptr,
           uint64_t *bytes_out = nullptr) {
    if (clean_key(key).size() < 8) return fail("chave", u::tr("chave de segurança curta demais"), 2);
    std::map<std::string, std::vector<std::string>> sel;
    for (auto &l : lines) {
        size_t t = l.find('\t');
        std::string id = l.substr(0, t);
        auto &v = sel[id];
        if (t != std::string::npos && safe_rel(l.substr(t + 1))) v.push_back(l.substr(t + 1));
    }
    std::vector<FileRef> files;
    std::vector<Item> items;
    long seen = 0;
    for (auto &it : items_of(account)) {
        if (!sel.count(it.id)) continue;
        Item x = it;
        for (auto &f : files_of(it, seen, false)) {
            if (!chosen(sel, f)) continue;
            if (f.type == 'f') x.files++, x.bytes += f.size;
            files.push_back(f);
        }
        items.push_back(x);
    }
    uint64_t total_files = 0, total_bytes = 0;
    for (auto &x : items) total_files += x.files, total_bytes += x.bytes;
    std::string dir = u::dirname(out);
    u::mkdir_p(dir, 0700);
    std::string part = out + ".parcial", cancel = out + ".cancelar";
    sys_unlink(cancel.c_str());
    Sealer s;
    if (!s.open(part, key)) return fail("gravar", u::strerr(s.fd), 1);
    std::string kept = clean_key(key);  // kept on this phone once the file is there: it opens again without asking
    secure_zero(&key[0], key.size());
    // the list of items first
    std::string man = "conta\t" + account + "\ndata\t" + std::to_string((long long)time(nullptr)) + "\n";
    for (auto &x : items) man += "item\t" + x.id + "\t" + std::to_string((unsigned long long)x.files) + "\t" + std::to_string((unsigned long long)x.bytes) + "\t" + x.root + "\n";
    s.put("SBKM", 4);
    std::string len;
    put_le(len, man.size(), 4);
    s.put(len);
    s.put(man);
    uint64_t done_files = 0, done_bytes = 0;
    long long last_report = 0;
    std::vector<char> chunk(256 * 1024);
    for (auto &f : files) {
        if (u::exists(cancel)) {
            sys_unlink(cancel.c_str());
            s.finish();
            sys_unlink(part.c_str());
            secure_zero(&kept[0], kept.size());
            say("cancelado\n");
            return 4;
        }
        std::string e(1, f.type);
        put_le(e, f.item.size(), 2);
        e += f.item;
        put_le(e, f.rel.size(), 2);
        e += f.rel;
        put_le(e, f.mode, 4);
        put_le(e, (uint64_t)f.mtime, 8);
        if (f.type == 'd') {
            put_le(e, 0, 8);
            s.put(e);
            continue;
        }
        if (f.made) {
            put_le(e, f.data.size(), 8);
            s.put(e);
            s.put(f.data);
            secure_zero(&f.data[0], f.data.size());
            done_bytes += f.data.size();
            done_files++;
            continue;
        }
        int fd = sys_open(f.full.c_str(), K_O_RDONLY, 0);
        if (fd < 0) {  // gone or not readable since the list was made: written empty, and said so
            put_le(e, 0, 8);
            s.put(e);
            say("aviso\t%s\t%s\n", f.full.c_str(), u::strerr(fd).c_str());
            continue;
        }
        put_le(e, f.size, 8);
        s.put(e);
        uint64_t left = f.size;
        while (left) {
            ssize_t r = sys_read(fd, chunk.data(), (size_t)std::min<uint64_t>(left, chunk.size()));
            if (r <= 0) break;
            s.put(chunk.data(), (size_t)r);
            left -= (uint64_t)r;
            done_bytes += (uint64_t)r;
        }
        if (left) {  // it got shorter meanwhile: zeros keep the file readable
            std::string z((size_t)std::min<uint64_t>(left, chunk.size()), '\0');
            while (left) {
                size_t k = (size_t)std::min<uint64_t>(left, z.size());
                s.put(z.data(), k);
                left -= k;
            }
        }
        sys_close(fd);
        done_files++;
        long long now = (long long)time(nullptr);
        if (now != last_report || done_files == total_files) {
            last_report = now;
            say("progresso\t%llu\t%llu\t%llu\t%llu\n", (unsigned long long)done_files, (unsigned long long)total_files, (unsigned long long)done_bytes,
                   (unsigned long long)total_bytes);
        }
    }
    s.put("E", 1);
    if (!s.finish()) {
        sys_unlink(part.c_str());
        secure_zero(&kept[0], kept.size());
        return fail("gravar", u::tr("não foi possível gravar o arquivo do backup"), 1);
    }
    sys_rename(part.c_str(), out.c_str());
    remember_key(account, out, kept);
    secure_zero(&kept[0], kept.size());
    if (u::is_root()) {  // made by an administrator for another account: the file belongs to whoever owns the folder
        kstat_t st;
        if (sys_stat(dir.c_str(), &st) == 0) sys_chown(out.c_str(), (int)st.uid, (int)st.gid);
    }
    kstat_t st;
    sys_stat(out.c_str(), &st);
    say("progresso\t%llu\t%llu\t%llu\t%llu\n", (unsigned long long)total_files, (unsigned long long)total_files, (unsigned long long)total_bytes,
           (unsigned long long)total_bytes);
    say("ok\t%s\t%llu\n", out.c_str(), (unsigned long long)st.size);
    if (files_out) *files_out = total_files;
    if (bytes_out) *bytes_out = (uint64_t)st.size;
    return 0;
}

int cmd_create(const std::string &account, const std::string &out) {
    std::string key;
    std::vector<std::string> lines;
    read_input(key, lines);
    return create(account, out, key, lines);
}

struct Entry {
    char type;
    std::string item, rel;
    uint32_t mode;
    uint64_t size;
};

bool next_entry(Opener &o, Entry &e) {
    char t;
    if (!o.get(&t, 1)) return false;
    e.type = t;
    if (t == 'E') return true;
    if (t != 'f' && t != 'd') return false;
    uint8_t b[8];
    if (!o.get(b, 2) || !o.get(e.item, (size_t)get_le(b, 2)) || !o.get(b, 2) || !o.get(e.rel, (size_t)get_le(b, 2))) return false;
    if (!o.get(b, 4)) return false;
    e.mode = (uint32_t)get_le(b, 4);
    if (!o.get(b, 8) || !o.get(b, 8)) return false;  // the date, then the size
    e.size = get_le(b, 8);
    return true;
}

// opens and reads the list of items: 0, or the status to leave with
int open_backup(Opener &o, const std::string &file, const std::string &key, std::string &man) {
    int r = o.open(file, key);
    if (r == -1) return fail("formato", u::tr("este arquivo não é um backup do Shield OS"), 3);
    if (r == -2) return fail("chave", u::tr("chave incorreta ou arquivo danificado"), 2);
    char magic[4];
    uint8_t b[4];
    if (!o.get(magic, 4) || memcmp(magic, "SBKM", 4) != 0 || !o.get(b, 4) || get_le(b, 4) > (16u << 20) || !o.get(man, (size_t)get_le(b, 4)))
        return fail("chave", u::tr("chave incorreta ou arquivo danificado"), 2);
    return 0;
}

// what a restore never writes, even from a backup made before it was left out: the logs of Shield Backup in
// ~/.cache (one of them could take the place of the log of this restore), and the data of the system itself
bool not_of_person(const std::string &item, const std::string &rel) {
    if (item == "arquivos") {
        std::string top = rel.substr(0, rel.find('/'));
        return top == ".cache";
    }
    return u::starts_with(item, "app:") && ONE_OF(item.substr(4), NOT_IN_BACKUP);
}

// a path on one line of the log: no tab or newline in it
std::string one_line(std::string s) {
    for (char &c : s)
        if (c == '\t' || c == '\n' || c == '\r') c = ' ';
    return s;
}

// the key of the input, or with an empty line the one kept on this phone: 0, or the status to leave with
int resolve_key(std::string &key, bool &typed, const std::string &owner, const std::string &file) {
    typed = !clean_key(key).empty();
    if (typed) return 0;
    key = known_key(owner, file);
    if (key.empty()) return fail("semchave", u::tr("nenhuma chave guardada para este backup"), 2);
    return 0;
}

int cmd_info(const std::string &file) {
    std::string key;
    std::vector<std::string> lines;
    read_input(key, lines);
    std::string owner = key_owner("");
    bool typed;
    if (int r = resolve_key(key, typed, owner, file)) return r;
    Opener o;
    std::string man;
    int r = open_backup(o, file, key, man);
    o.close();
    if (!r && typed) remember_key(owner, file, key);  // a key that opens it: not asked again
    secure_zero(&key[0], key.size());
    if (r) return r;
    std::string shown;  // the data of the system itself, from a backup made before it was left out, is not offered
    for (auto &l : u::split(man, '\n')) {
        auto f = u::split(l, '\t', false);
        if (f.size() >= 2 && f[0] == "item" && not_of_person(f[1], "")) continue;
        if (!l.empty()) shown += l + "\n";
    }
    u::write_str(1, shown);
    say("ok\n");
    return 0;
}

// where an item goes back on this phone, for the account
std::string target_root(const std::string &id, const std::string &old_root, const std::string &account) {
    std::string home = "/home/" + account;
    if (id == "galeria") return home + "/Midia";
    if (id == "arquivos") return home;
    if (id == "sistema") return "/etc/shield";
    if (u::starts_with(id, "app:")) {
        std::string pkg = id.substr(4);
        if (!safe_rel(pkg) || pkg.find('/') != std::string::npos) return "";
        std::string kind = u::starts_with(old_root, "/data/System/") ? "System" : "user";
        return "/data/" + kind + "/" + account + "/" + pkg;
    }
    return "";
}

// the password of the account (a line of /etc/shadow) becomes the one of the backup
bool set_shadow_hash(const std::string &name, const std::string &hash) {
    if (hash.empty() || hash[0] != '$' || hash.find(':') != std::string::npos || hash.find('\n') != std::string::npos) return false;
    std::string data, out;
    u::read_file("/etc/shadow", data);
    bool done = false;
    for (auto &l : u::split(data, '\n')) {
        if (l.empty()) continue;
        if (!done && u::starts_with(l, name + ":")) {
            size_t rest = l.find(':', name.size() + 1);
            out += name + ":" + hash + (rest == std::string::npos ? ":" : l.substr(rest)) + "\n";
            done = true;
        } else out += l + "\n";
    }
    if (!done) out += name + ":" + hash + ":\n";
    int r = u::write_file("/etc/shadow", out, false, 0600);
    secure_zero(&data[0], data.size());
    secure_zero(&out[0], out.size());
    return r == 0;
}

// "conta" and "contas" of a backup, put back: the password of the account (one's own without root), and, as root, the
// accounts that are not on this phone (an account that exists is never changed). Answers how many changed.
int apply_account_part(const std::string &part, const std::string &data, const std::string &account) {
    int n = 0;
    if (part == "conta") {
        std::string h = u::trim(data.substr(0, data.find('\n')));
        if (u::is_root() ? set_shadow_hash(account, h) : u::username(sys_getuid()) == account && sys_set_own_hash(h.c_str()) == 0) n++;
        secure_zero(&h[0], h.size());
        return n;
    }
    for (auto &l : u::split(data, '\n')) {
        auto f = u::split(l, '\t', false);
        if (f.size() < 3 || f[0].empty()) continue;
        kpasswd_t pw;
        if (sys_getpwnam(f[0].c_str(), &pw) == 0) continue;  // already here: stays as it is
        std::string temp = new_key();  // replaced by the password of the backup right after
        int uid = sys_useradd(f[0].c_str(), temp.c_str(), f[1] == "1");
        secure_zero(&temp[0], temp.size());
        if (uid < 0) {
            say("aviso\tconta %s\t%s\n", f[0].c_str(), u::strerr(uid).c_str());
            continue;
        }
        set_shadow_hash(f[0], f[2]);
        n++;
    }
    return n;
}

// what of "sistema" belongs to the whole phone (Privacidade, the language, the other accounts), not to the person
bool device_part(const std::string &rel) { return ONE_OF(rel, SYSTEM_FILES) || rel == "contas"; }

// a small entry read whole into data (the parts of "sistema"; past 1 MB the rest is skipped)
bool read_whole(Opener &o, const Entry &e, std::string &data) {
    if (!o.get(data, (size_t)std::min<uint64_t>(e.size, 1u << 20))) return false;
    for (uint64_t left = e.size > (1u << 20) ? e.size - (1u << 20) : 0; left;) {
        std::string skip;
        size_t k = (size_t)std::min<uint64_t>(left, 1u << 20);
        if (!o.get(skip, k)) return false;
        left -= k;
    }
    return true;
}

// a part of the whole phone, kept for "backup aplicar" (root only, nobody else reads it)
bool stage(const std::string &rel, const std::string &data, const std::string &account) {
    u::mkdir_p(PENDING, 0700);
    sys_chmod(PENDING, 0700);
    u::write_file(std::string(PENDING) + "/conta", account + "\n", false, 0600);
    return u::write_file(std::string(PENDING) + "/" + rel, data, false, 0600) == 0;
}

bool merged(const std::string &id, const std::string &rel) {
    if (id != "app:shield-browser") return false;
    for (const char *m : MERGED)
        if (rel == m) return true;
    return false;
}

int cmd_restore(const std::string &file, const std::string &account) {
    std::string key;
    std::vector<std::string> lines;
    read_input(key, lines);
    std::set<std::string> want;
    std::map<std::string, std::set<std::string>> only;  // "item<TAB>part": only those parts of it
    for (auto &l : lines) {
        size_t t = l.find('\t');
        want.insert(l.substr(0, t));
        if (t != std::string::npos) only[l.substr(0, t)].insert(u::trim(l.substr(t + 1)));
    }
    // without an administrator, only what is the person's: Privacidade, Contas and the language of the phone are of
    // everyone (asked for by name, a refusal; with the whole "sistema", left out)
    bool root = u::is_root();
    if (!root && only.count("sistema"))
        for (auto &p : only["sistema"])
            if (device_part(p)) return fail("permissao", u::tr("Privacidade, Contas e o idioma do aparelho só voltam com a senha de um administrador"), 13);
    long uid = u::user_uid(account);
    if (uid < 0) return fail("conta", u::tr("conta não encontrada"), 1);
    std::string owner = key_owner(account);
    bool typed;
    if (int r = resolve_key(key, typed, owner, file)) return r;
    // first the whole file is checked: nothing is written from a backup that does not open to the end
    {
        Opener o;
        std::string man;
        int r = open_backup(o, file, key, man);
        if (r) {
            o.close();
            return r;
        }
        uint64_t n = 0, all = 0;
        for (auto &l : u::split(man, '\n')) {
            auto f = u::split(l, '\t', false);
            if (f.size() >= 5 && f[0] == "item") all += strtoull(f[2].c_str(), nullptr, 10);
        }
        say("conferindo\t0\t%llu\n", (unsigned long long)all);
        Entry e;
        long long last_check = (long long)time(nullptr);
        std::string skip;
        for (;;) {
            if (!next_entry(o, e)) {
                o.close();
                return fail("chave", u::tr("chave incorreta ou arquivo danificado"), 2);
            }
            if (e.type == 'E') break;
            for (uint64_t left = e.size; left;) {
                size_t k = (size_t)std::min<uint64_t>(left, 1u << 20);
                if (!o.get(skip, k)) {
                    o.close();
                    return fail("chave", u::tr("chave incorreta ou arquivo danificado"), 2);
                }
                left -= k;
            }
            if (e.type == 'f') n++;
            long long now = (long long)time(nullptr);
            if (now != last_check) {
                last_check = now;
                say("conferindo\t%llu\t%llu\n", (unsigned long long)n, (unsigned long long)all);
            }
        }
        // a last read: the end of the file must be the last block
        while (o.more()) {
        }
        bool bad = o.bad;
        o.close();
        if (bad) return fail("chave", u::tr("chave incorreta ou arquivo danificado"), 2);
        if (typed) remember_key(owner, file, key);  // it opens to the end: not asked again
    }
    Opener o;
    std::string man;
    int r = open_backup(o, file, key, man);
    secure_zero(&key[0], key.size());
    if (r) {
        o.close();
        return r;
    }
    std::map<std::string, std::string> roots;  // item -> where it was
    uint64_t total = 0;
    for (auto &l : u::split(man, '\n')) {
        auto f = u::split(l, '\t', false);
        if (f.size() >= 5 && f[0] == "item") {
            roots[f[1]] = f[4];
            if (want.count(f[1])) total += strtoull(f[2].c_str(), nullptr, 10);
        }
    }
    uint64_t done = 0;
    long long last_report = 0;
    std::string last_item;
    int pending = 0;
    Entry e;
    std::string data;
    while (next_entry(o, e) && e.type != 'E') {
        bool keep = want.count(e.item) && safe_rel(e.rel) && !not_of_person(e.item, e.rel);
        std::string dest = keep ? target_root(e.item, roots[e.item], account) : "";
        bool person = false, made = false;
        if (e.item == "sistema") {
            person = ONE_OF(e.rel, PERSON_FILES);
            made = ONE_OF(e.rel, ACCOUNT_PARTS);
            keep = keep && (ONE_OF(e.rel, SYSTEM_FILES) || person || made);
        }
        if (keep && only.count(e.item) && !only[e.item].count(e.rel)) keep = false;
        bool device = e.item == "sistema" && device_part(e.rel);
        if (keep && device && !root) keep = false;
        if (keep && device && e.type == 'f') {  // of the whole phone: applied by init at the next start, before the services
            if (!read_whole(o, e, data)) break;
            if (stage(e.rel, data, account)) pending++;
            secure_zero(&data[0], data.size());
            continue;
        }
        if (keep && person) dest = backup_dir_of(account);
        std::string path = dest.empty() ? "" : u::join(dest, e.rel);
        if (keep && made && e.type == 'f') {  // read whole and put into the account files
            if (!read_whole(o, e, data)) break;
            int changed = apply_account_part(e.rel, data, account);
            secure_zero(&data[0], data.size());
            say("contas\t%s\t%d\n", e.rel.c_str(), changed);
            done++;
            say("progresso\t%llu\t%llu\t%s\t%s\n", (unsigned long long)done, (unsigned long long)total, e.item.c_str(), e.rel.c_str());
            continue;
        }
        if (e.type == 'd') {
            if (keep && !path.empty()) {
                u::mkdir_p(path, 0755);
                if (u::is_root() && e.item != "sistema") sys_chown(path.c_str(), (int)uid, -1);
            }
            continue;
        }
        if (!keep || path.empty()) {  // not asked for: skipped, a piece at a time
            bool ok = true;
            for (uint64_t left = e.size; left && ok;) {
                size_t k = (size_t)std::min<uint64_t>(left, 1u << 20);
                ok = o.get(data, k);
                left -= k;
            }
            if (!ok) break;
            continue;
        }
        u::mkdir_p(u::dirname(path), 0755);
        if (person && u::is_root()) sys_chown(u::dirname(path).c_str(), (int)uid, -1);
        std::string tmp = path + ".restaurando";
        if (!merged(e.item, e.rel)) {  // straight into the file, a piece at a time (videos do not fit in memory)
            int fd = sys_open(tmp.c_str(), K_O_WRONLY | K_O_CREAT | K_O_TRUNC, e.mode & 0777);
            bool ok = true, written = fd >= 0;
            for (uint64_t left = e.size; left && ok;) {
                size_t k = (size_t)std::min<uint64_t>(left, 1u << 20);
                ok = o.get(data, k);
                if (ok && written) written = write_all(fd, data.data(), k);
                left -= k;
            }
            if (fd >= 0) sys_close(fd);
            if (!ok) {
                sys_unlink(tmp.c_str());
                break;
            }
            if (!written || sys_rename(tmp.c_str(), path.c_str()) < 0) {
                sys_unlink(tmp.c_str());
                say("aviso\t%s\n", path.c_str());
                continue;
            }
        } else {
        if (!o.get(data, (size_t)std::min<uint64_t>(e.size, 64u << 20))) break;
        if (u::exists(path)) {  // the lines that are not there yet go to the end
            std::string mine;
            u::read_file(path, mine);
            std::set<std::string> have;
            for (auto &l : u::split(mine, '\n')) have.insert(l);
            std::string add;
            for (auto &l : u::split(data, '\n'))
                if (!have.count(l)) {
                    add += l + "\n";
                    have.insert(l);
                }
            if (!mine.empty() && mine.back() != '\n') mine += "\n";
            data = mine + add;
        }
        if (u::write_file(tmp, data, false, e.mode & 0777) < 0 || sys_rename(tmp.c_str(), path.c_str()) < 0) {
            sys_unlink(tmp.c_str());
            say("aviso\t%s\n", path.c_str());
            continue;
        }
        }
        if (u::is_root() && (e.item != "sistema" || person)) sys_chown(path.c_str(), (int)uid, -1);
        done++;
        long long now = (long long)time(nullptr);
        if (now != last_report || e.item != last_item) {  // what is coming back, for the line under the bar
            last_report = now;
            last_item = e.item;
            say("progresso\t%llu\t%llu\t%s\t%s\n", (unsigned long long)done, (unsigned long long)total, e.item.c_str(), one_line(e.rel).c_str());
        }
    }
    o.close();
    say("progresso\t%llu\t%llu\n", (unsigned long long)done, (unsigned long long)total);
    if (pending) say("pendente\t%d\n", pending);
    say("ok\t%llu\n", (unsigned long long)done);
    return 0;
}

// "backup esquecer <file>...": backups of ~/Backup of the account that runs it are deleted, and so are their keys
int cmd_forget(int argc, char **argv) {
    std::string me = u::username(sys_getuid());
    if (me.empty()) return fail("conta", u::tr("conta não encontrada"), 1);
    std::string folder = "/home/" + me + "/Backup/";
    std::set<std::string> gone;
    for (int i = 2; i < argc; i++) {
        std::string f = argv[i], name = f.substr(std::min(f.size(), folder.size()));
        if (!u::starts_with(f, folder) || name.empty() || name.find('/') != std::string::npos || !safe_rel(name) || !u::ends_with(name, ".sbk"))
            return fail("permissao", u::tr("só backups da pasta Backup da própria conta"), 13);
    }
    for (int i = 2; i < argc; i++) {
        std::string f = argv[i];
        if (sys_unlink(f.c_str()) < 0 && u::exists(f)) {
            say("aviso\t%s\n", f.c_str());
            continue;
        }
        gone.insert(f);
    }
    std::string data, out;
    u::read_file(keys_file(me), data);
    for (auto &l : u::split(data, '\n')) {
        auto f = u::split(l, '\t', false);
        if (f.size() < 3 || gone.count(f[1]) || !u::exists(f[1])) continue;  // a copy of it keeps its own line
        out += l + "\n";
    }
    if (!data.empty()) write_keys(me, out);
    secure_zero(&data[0], data.size());
    secure_zero(&out[0], out.size());
    say("ok\t%zu\n", gone.size());
    return 0;
}

// "backup aplicar", by init before the services at each start: what a restore left for the whole phone
int cmd_apply() {
    if (!u::is_root()) return fail("permissao", u::tr("só o sistema aplica o que um backup deixou"), 13);
    if (!u::is_dir(PENDING)) return 0;
    std::string account;
    u::read_file(std::string(PENDING) + "/conta", account);
    account = u::trim(account);
    int n = 0;
    for (const char *f : SYSTEM_FILES) {
        std::string from = std::string(PENDING) + "/" + f, data;
        if (u::read_file(from, data) < 0) continue;
        std::string to = std::string("/etc/shield/") + f, tmp = to + ".restaurando";
        kstat_t st;
        uint32_t mode = sys_stat(to.c_str(), &st) == 0 ? st.mode & 0777 : 0644;
        if (u::write_file(tmp, data, false, mode) == 0 && sys_rename(tmp.c_str(), to.c_str()) == 0) {
            say("aplicado\t%s\n", f);
            n++;
        } else {
            sys_unlink(tmp.c_str());
            say("aviso\t%s\n", to.c_str());
        }
    }
    std::string contas;
    if (u::read_file(std::string(PENDING) + "/contas", contas) >= 0) {
        int changed = apply_account_part("contas", contas, account);
        secure_zero(&contas[0], contas.size());
        say("contas\tcontas\t%d\n", changed);
        n++;
    }
    u::remove_tree(PENDING);
    say("ok\t%d\n", n);
    return 0;
}

// ---------------- automatic backups ----------------
// Shield Backup keeps in its folder (out of every backup): auto.conf ("frequencia=<days>", "ultimo=<time>"),
// auto.chave (the key the person wrote down) and auto.selecao (what goes, as for "create"). The file is always
// ~/Backup/automatico.sbk: the new one takes the place of the last.

std::map<std::string, std::string> read_conf(const std::string &file) {
    std::map<std::string, std::string> m;
    std::string data;
    if (u::read_file(file, data) < 0) return m;
    for (auto &l : u::split(data, '\n')) {
        size_t eq = l.find('=');
        if (eq != std::string::npos) m[u::trim(l.substr(0, eq))] = u::trim(l.substr(eq + 1));
    }
    return m;
}

// a line for the notifications of the account (shield-notify shows it at its next minute)
void notice(const std::string &account, long uid, const std::string &title, const std::string &text) {
    std::string d = "/data/System/" + account + "/shield-notify";
    u::mkdir_p(d, 0700);
    std::string f = d + "/avisos.tsv";
    u::write_file(f, title + "\t" + text + "\tapp-backup\t\n", true, 0600);
    if (u::is_root() && uid >= 0) {
        sys_chown(d.c_str(), (int)uid, (int)uid);
        sys_chown(f.c_str(), (int)uid, (int)uid);
    }
}

const long DAY = 86400;

// 0: done or not due; otherwise the status of the backup that failed
int auto_one(const std::string &account, bool now_anyway) {
    std::string d = backup_dir_of(account), conf = d + "/auto.conf", lock = d + "/auto.rodando";
    auto c = read_conf(conf);
    if (c.empty()) return now_anyway ? fail("desligado", u::tr("a sincronização automática está desligada"), 1) : 0;  // off
    long days = std::max(1L, std::min(365L, strtol(c["frequencia"].c_str(), nullptr, 10)));
    long long last = strtoll(c["ultimo"].c_str(), nullptr, 10), now = (long long)time(nullptr);
    if (!now_anyway && now - last < days * DAY) return 0;
    kstat_t st;
    if (sys_stat(lock.c_str(), &st) == 0 && st.mtime > now - 6 * 3600)  // one is running already
        return now_anyway ? fail("ocupado", u::tr("um backup automático já está sendo feito"), 1) : 0;
    long uid = u::user_uid(account);
    u::write_file(lock, std::to_string(now) + "\n", false, 0600);
    std::string key, sel;
    u::read_file(d + "/auto.chave", key);
    u::read_file(d + "/auto.selecao", sel);
    key = clean_key(key);
    std::vector<std::string> lines;
    for (auto &l : u::split(sel, '\n'))
        if (!u::trim(l).empty()) lines.push_back(l);
    std::string home = "/home/" + account, dir = home + "/Backup";
    if (!u::is_dir(dir)) {
        u::mkdir_p(dir, 0700);
        if (u::is_root() && uid >= 0) sys_chown(dir.c_str(), (int)uid, (int)uid);
    }
    uint64_t files = 0, bytes = 0;
    int r = key.empty() ? 2 : create(account, dir + "/automatico.sbk", key, lines, &files, &bytes);
    secure_zero(&key[0], key.size());
    // a failure tries again in an hour, not every minute
    long long next_base = r == 0 ? now : now - days * DAY + 3600;
    u::write_file(conf, "frequencia=" + std::to_string(days) + "\nultimo=" + std::to_string(next_base) + "\n" + (r == 0 ? "" : "erro=1\n"), false, 0600);
    if (u::is_root() && uid >= 0) sys_chown(conf.c_str(), (int)uid, (int)uid);
    sys_unlink(lock.c_str());
    if (r == 0)
        notice(account, uid, u::tr("Backup automático feito"),
               u::fmt(u::tr("%llu arquivos  ·  %s"), (unsigned long long)files, u::human_size(bytes).c_str()));
    else
        notice(account, uid, u::tr("O backup automático não deu certo"),
               key.empty() && r == 2 ? u::tr("a chave guardada não foi encontrada") : u::tr("tente de novo no Shield Backup"));
    return r;
}

int cmd_auto(int argc, char **argv) {
    if (argc > 2) {  // "Fazer agora": the person, for their own account (or an administrator)
        std::string account = argv[2];
        if (!u::is_root() && u::username(sys_getuid()) != account) return fail("permissao", u::tr("só a própria conta"), 13);
        return auto_one(account, true);
    }
    if (!u::is_root()) return fail("permissao", u::tr("só o sistema roda os backups automáticos"), 13);
    quiet = true;
    for (auto &f : colon_lines("/etc/passwd")) {
        if (f.size() < 7) continue;
        long uid = strtol(f[2].c_str(), nullptr, 10);
        if (uid >= 1000 && uid < 60000 && safe_rel(f[0]) && f[0].find('/') == std::string::npos) auto_one(f[0], false);
    }
    return 0;
}

// the same command again, in the background: its input through a pipe, what it prints into the log
int background(int argc, char **argv) {
    std::string log = argv[2];
    std::vector<std::string> args = {"backup"};
    for (int i = 3; i < argc; i++) args.push_back(argv[i]);
    std::string input;
    u::read_fd_all(0, input);
    int p[2];
    if (sys_pipe(p) < 0) return fail("fundo", "pipe", 1);
    int out = sys_open(log.c_str(), K_O_WRONLY | K_O_CREAT | K_O_TRUNC, 0600);
    if (out < 0) return fail("fundo", u::strerr(out), 1);
    if (u::is_root()) {  // run with the password of an administrator: the app that asked reads the log
        std::string dir = log.substr(0, log.rfind('/') == std::string::npos ? 0 : log.rfind('/'));
        kstat_t st;
        if (!dir.empty() && sys_stat(dir.c_str(), &st) == 0) sys_chown(log.c_str(), (int)st.uid, (int)st.gid);
    }
    int pid = u::spawn(args, -1, p[0], out, out, 0, "/bin/backup");
    sys_close(p[0]);
    sys_close(out);
    if (pid < 0) {
        sys_close(p[1]);
        return fail("fundo", u::strerr(pid), 1);
    }
    write_all(p[1], input.data(), input.size());
    secure_zero(&input[0], input.size());
    sys_close(p[1]);
    say("fundo\t%d\n", pid);
    return 0;
}

}  // namespace

int cmd_backup(int argc, char **argv) {
    quiet = false;
    std::string op = argc > 1 ? argv[1] : "";
    if (op == "--fundo" && argc > 3) return background(argc, argv);
    if (op == "conferir") {  // stdin: a key; 0 if it has the form of the ones "backup key" makes
        std::string k;
        u::read_fd_all(0, k);
        k = k.substr(0, k.find('\n'));
        bool ok = key_ok(k);
        say(ok ? "ok\n" : "erro\n");
        return ok ? 0 : 1;
    }
    if (op == "key") {
        u::out("%s\n", new_key().c_str());
        return 0;
    }
    if (op == "scan" && argc > 2) return cmd_scan(argv[2]);
    if (op == "create" && argc > 3) return cmd_create(argv[2], argv[3]);
    if (op == "info" && argc > 2) return cmd_info(argv[2]);
    if (op == "restore" && argc > 3) return cmd_restore(argv[2], argv[3]);
    if (op == "auto") return cmd_auto(argc, argv);
    if (op == "aplicar") return cmd_apply();
    if (op == "esquecer" && argc > 2) return cmd_forget(argc, argv);
    u::err("%s", u::tr("uso: backup key | scan <conta> | create <conta> <arquivo> | info <arquivo> | restore <arquivo> <conta> | auto [conta] | aplicar | esquecer <arquivo>...\n"
                       "  a chave e o que copiar vêm pela entrada (a chave na primeira linha)\n"));
    return 2;
}
