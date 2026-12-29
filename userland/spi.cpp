// Shield OS - spi: Shield Package Installer.
//
//  spi install <file.spi>      installs (checks hash, signature, dependencies and conflicts)
//  spi remove <package>        removes
//  spi list [repo]             installed packages; "repo" includes the ones of the repository
//  spi search [term]           looks for packages in the repository
//  spi update                  downloads the list of the repository
//  spi upgrade [package]       installs the newer versions
//  spi info <package|file>     details
//  spi files <package>         files of the package
//  spi verify [package|--all]  checks the integrity of the installed files
//  spi build <dir> [output]    creates a .spi from <dir>/manifest and <dir>/root/
//  spi keygen                  creates a signing key in ~/.spi
//  spi trust <key.pub>         trusts a public key (root)
//  spi preinstall              installs the packages of /etc/spi/preinstall (used at boot)
#include "ulib.h"
#include "spi_format.h"
#include "session.h"
#include <shield/abi.h>
#include <cstring>
#include <ctime>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <mutex>
#include <set>

namespace {

const char *DB = "/var/lib/spi/installed";
const char *OWNERS = "/var/lib/spi/owners.db";
const char *CACHE = "/var/cache/spi";
const char *REPO = "/var/lib/spi/repo";  // signed list of the official repository
const char *HISTORY = "/var/log/spi.history";  // what was installed, updated and removed, for the Update center
const int NEEDS_ADMIN = 3;               // exit code: the same command works with sudo

// Everything runs in one process, so a mutex is enough to keep two tabs from installing at once.
std::timed_mutex busy;
// user who asked, when the work is done by spi-user on behalf of someone without root (each program is a thread)
thread_local int guest = -1;

// ---------- progress ----------

std::atomic<int> working{-1};  // percentage | seconds left << 8, for the interface

void bar_step(long done, long total) {
    int n = u::bar_step(done, total);
    if (n >= 0) working = n;
}

const char *kAllowedPrefixes[] = {"usr/", "opt/", "etc/", "var/lib/", "var/cache/", nullptr};
const char *kProtected[] = {"etc/passwd",  "etc/group",      "etc/shadow", "etc/spi/", "etc/shield/", "etc/firewall.rules",
                            "etc/init.d/", "etc/hostname",   "etc/profile", "var/lib/spi/", "var/lib/meta.db",
                            "var/cache/spi/", nullptr};

bool installed(const std::string &name) { return u::exists(u::fmt("%s/%s.manifest", DB, name.c_str())); }

bool load_installed_manifest(const std::string &name, spi::Manifest &m) {
    std::string raw, err;
    if (u::read_file(u::fmt("%s/%s.manifest", DB, name.c_str()), raw) < 0) return false;
    return spi::Manifest::parse(raw, m, err);
}

std::vector<std::string> installed_list() {
    std::vector<kdirent_t> ents;
    std::vector<std::string> v;
    u::list_dir(DB, ents);
    for (auto &e : ents) {
        std::string n = e.name;
        if (u::ends_with(n, ".manifest")) v.push_back(n.substr(0, n.size() - 9));
    }
    return v;
}

struct FileRec {
    std::string hash;  // "dir" for directories
    uint32_t mode;
    std::string path;  // absolute
};

std::vector<FileRec> load_files(const std::string &name) {
    std::string data;
    std::vector<FileRec> v;
    u::read_file(u::fmt("%s/%s.files", DB, name.c_str()), data);
    for (auto &ln : u::split(data, '\n')) {
        size_t a = ln.find(' '), b = ln.find(' ', a + 1);
        if (a == std::string::npos || b == std::string::npos) continue;
        v.push_back({ln.substr(0, a), (uint32_t)strtoul(ln.substr(a + 1, b - a - 1).c_str(), nullptr, 8), ln.substr(b + 1)});
    }
    return v;
}

std::map<std::string, std::string> load_owners() {
    std::string data;
    std::map<std::string, std::string> m;
    u::read_file(OWNERS, data);
    for (auto &ln : u::split(data, '\n')) {
        size_t sp = ln.find(' ');
        if (sp != std::string::npos) m[ln.substr(sp + 1)] = ln.substr(0, sp);
    }
    return m;
}

int save_owners(const std::map<std::string, std::string> &m) {
    std::string s;
    for (auto &kv : m) s += kv.second + " " + kv.first + "\n";
    return u::write_file(OWNERS, s, false, 0644);
}

std::vector<std::vector<uint8_t>> trusted_keys() {
    std::vector<std::vector<uint8_t>> keys;
    std::vector<kdirent_t> ents;
    u::list_dir("/etc/spi/trusted.d", ents);
    for (auto &e : ents) {
        if (!u::ends_with(e.name, ".pub")) continue;
        std::string data;
        uint8_t pk[32];
        if (u::read_file(u::join("/etc/spi/trusted.d", e.name), data) == 0 && spi::decode_public_key(data, pk))
            keys.push_back(std::vector<uint8_t>(pk, pk + 32));
    }
    return keys;
}

bool path_allowed(const std::string &rel, bool is_dir) {
    bool ok = false;
    for (int i = 0; kAllowedPrefixes[i]; i++) {
        if (u::starts_with(rel, kAllowedPrefixes[i])) ok = true;
        // parent directories of the allowed areas (e.g. "usr", "var/lib")
        if (is_dir && u::starts_with(kAllowedPrefixes[i], rel + "/")) ok = true;
    }
    for (int i = 0; kProtected[i]; i++) {
        std::string p = kProtected[i];
        if (rel == p || (p.back() == '/' && u::starts_with(rel, p))) ok = false;
    }
    return ok;
}

int load_package(const std::string &file, spi::Package &pkg, bool quiet) {
    std::string blob, err;
    int r = u::read_file(file, blob);
    if (r < 0) {
        u::err("spi: %s: %s\n", file.c_str(), u::strerr(r).c_str());
        return 1;
    }
    if (!spi::parse(blob, pkg, err)) {
        u::err("spi: %s: %s\n", file.c_str(), err.c_str());
        return 1;
    }
    (void)quiet;
    return 0;
}

// checks whether the origin is trusted; returns a description, or "" if refused
std::string check_trust(const spi::Package &pkg) {
    std::string allow_unsigned = u::config_get("/etc/spi/spi.conf", "allow_unsigned", "no");
    if (!pkg.is_signed) return allow_unsigned == "yes" ? "NAO ASSINADO (permitido em spi.conf)" : "";
    for (auto &k : trusted_keys())
        if (memcmp(k.data(), pkg.pubkey, 32) == 0) return u::tr("assinatura Ed25519 confiavel");
    std::string allow_untrusted = u::config_get("/etc/spi/spi.conf", "allow_untrusted", "no");
    return allow_untrusted == "yes" ? "assinado por chave desconhecida (permitido em spi.conf)" : "";
}

std::string place(const std::string &rel, const std::string &prefix);

int run_script(const std::string &pkg, const std::string &path, const std::string &prefix) {
    if (path.empty()) return 0;
    std::string abs = place(path, prefix);
    if (!u::exists(abs)) return 0;
    int st = u::run({"sh", abs}, -1, -1, -1, -1);
    if (st != 0) u::err("spi: aviso: script %s de %s terminou com codigo %d\n", path.c_str(), pkg.c_str(), st);
    return st;
}

int do_remove(const std::string &name, bool quiet, bool upgrading);

std::string prefix_of(const std::string &name) {
    std::string p;
    u::read_file(u::fmt("%s/%s.prefix", DB, name.c_str()), p);
    p = u::trim(p);
    return p.empty() ? "/usr" : p;
}

// only the "usr/" part moves; the shortcuts stay in the system so the interface finds them
std::string place(const std::string &rel, const std::string &prefix) {
    if (prefix == "/usr" || u::starts_with(rel + "/", "usr/share/applications/")) return "/" + rel;
    if (rel == "usr") return prefix;
    return u::starts_with(rel, "usr/") ? prefix + rel.substr(3) : "/" + rel;
}

// reason to refuse an installation folder, or nullptr
const char *bad_prefix(std::string &prefix) {
    char abs[SHIELD_PATH_MAX];
    if (prefix.empty() || prefix[0] != '/' || sys_realpath(prefix.c_str(), abs, sizeof abs) < 0) return u::tr("pasta invalida");
    prefix = abs;
    if (prefix == "/usr") return nullptr;
    for (char ch : prefix)
        if ((unsigned char)ch < 0x20 || strchr("\"'`$:\\", ch)) return u::tr("pasta invalida");
    auto parts = u::split(prefix, '/');
    bool ok = (parts[0] == "opt" || parts[0] == "usr" || parts[0] == "mnt") ? parts.size() >= 2 : parts[0] == "home" && parts.size() >= 3;
    if (!ok) return u::tr("escolha uma pasta dentro de /opt, /usr, /mnt ou da pasta pessoal");
    mount_info_t mi[32];
    int n = sys_getmounts(mi, 32);
    for (int i = 0; i < n; i++)
        if (strcmp(mi[i].path, "/") && u::starts_with(prefix + "/", std::string(mi[i].path) + "/")) return u::tr("essa pasta so existe na memoria");
    if (u::exists(prefix) && !u::is_dir(prefix)) return u::tr("pasta invalida");
    return nullptr;
}

// the Terminal finds commands installed in other folders through this file (read by /etc/profile)
void save_paths() {
    std::set<std::string> dirs;
    for (auto &n : installed_list())
        if (prefix_of(n) != "/usr" && u::is_dir(prefix_of(n) + "/bin")) dirs.insert(prefix_of(n) + "/bin");
    std::string s = "# gerado pelo spi\n";
    for (auto &d : dirs) {
        std::string add = "export PATH=\"$PATH:" + d + "\"";
        auto p = u::split(d, '/');
        // a personal folder only counts for its owner, who could put other commands there
        s += p[0] == "home" ? "if [ \"$HOME\" = \"/home/" + p[1] + "\" ]; then " + add + "; fi\n" : add + "\n";
    }
    u::write_file("/etc/spi/paths", s, false, 0644);
}

int install_named(const std::string &name, bool quiet, bool reinstall, const std::string &prefix);

std::string record(const std::string &name, const char *what) {
    std::string s;
    u::read_file(u::fmt("%s/%s.%s", DB, name.c_str(), what), s);
    return u::trim(s);
}

std::string official_key() {
    std::string key;
    uint8_t pk[32];
    if (u::read_file("/etc/spi/trusted.d/shield-official.pub", key) < 0 || !spi::decode_public_key(key, pk)) return "-";
    return spi::to_hex(pk, 32);
}

// key that signed the installed package; before this was recorded only the official ones are known
std::string installed_key(const std::string &name) {
    std::string k = record(name, "key"), base;
    if (!k.empty()) return k;
    u::read_file("/etc/spi/preinstall", base);
    bool system = name == "shield-tools" || name == "shield-compiler" || ("\n" + base + "\n").find("\n" + name + "\n") != std::string::npos;
    return system ? official_key() : "";
}

bool own_key(const spi::Package &pkg) {
    kpasswd_t pw;
    std::string key;
    uint8_t pk[32];
    return pkg.is_signed && sys_getpwuid((uint32_t)guest, &pw) == 0 && u::read_file(u::join(pw.home, ".spi/signing.pub"), key) == 0 &&
           spi::decode_public_key(key, pk) && memcmp(pk, pkg.pubkey, 32) == 0;
}

// Why an ordinary user cannot install this package without an administrator, or nullptr.
const char *sensitive(const spi::Package &pkg, const std::vector<spi::Entry> &entries, const std::string &prefix) {
    std::string name = pkg.manifest.get("name"), id = name.size() > 4 ? name.substr(4) : "";
    bool trusted = spi_trust_level(pkg) == 1;
    if (!trusted && !own_key(pkg)) return u::tr("a assinatura não é de uma chave confiável");
    if (!pkg.manifest.get("postinstall").empty() || !pkg.manifest.get("preremove").empty()) return u::tr("ele roda comandos no sistema ao instalar");
    if (installed(name) && installed_key(name) != spi::to_hex(pkg.pubkey, 32)) return u::tr("ele substitui um programa de outro autor");
    spi::Manifest old;
    if (load_installed_manifest(name, old) && spi::version_compare(pkg.manifest.get("version"), old.get("version")) < 0) return u::tr("ele é mais antigo que o instalado");
    if (prefix != "/usr") {
        kpasswd_t pw;
        if (sys_getpwuid((uint32_t)guest, &pw) < 0 || !u::starts_with(prefix, std::string(pw.home) + "/")) return u::tr("a pasta escolhida não é sua");
    }
    for (auto &e : entries) {
        if (e.type == 'd') {
            if (e.path != "usr" && !u::starts_with(e.path, "usr/")) return u::tr("ele muda partes do sistema");
            continue;
        }
        if (!trusted) {  // own apps: only the isolated programs that Shield Compiler creates
            bool run = (e.path == "usr/lib/apps/" + id + ".run" && u::starts_with(e.data, "#!native javavm\n")) ||
                       (e.path == "usr/bin/" + id && u::starts_with(e.data, "#!native javavm console\n"));
            bool icon = e.path == "usr/share/applications/" + id + ".app" && ("\n" + e.data).find("\ntype=program\n") != std::string::npos;
            if (!u::starts_with(name, "app-") || (!run && !icon)) return u::tr("ele não é um aplicativo isolado do Shield Tools");
        }
        if (!u::starts_with(e.path, "usr/bin/") && !u::starts_with(e.path, "usr/lib/") && !u::starts_with(e.path, "usr/share/")) return u::tr("ele muda partes do sistema");
        std::string cmd = u::basename(e.path);
        if (u::starts_with(e.path, "usr/bin/") && (u::exists("/bin/" + cmd) || u::exists("/sbin/" + cmd))) return u::tr("ele usa o nome de um comando do sistema");
    }
    return nullptr;
}

int refuse(const std::string &name, const char *why) {
    u::err("spi: %s precisa de um administrador: %s. Use sudo.\n", name.c_str(), why);
    sys_audit("spi.reject", u::fmt("pkg=%s reason=admin uid=%d", name.c_str(), guest).c_str());
    return NEEDS_ADMIN;
}

// parts of the system itself (lock screen, home screen, touch): they cannot be removed and come back at boot
bool required(const std::string &name) {
    std::string list;
    u::read_file("/etc/spi/required", list);
    for (auto &l : u::split(list, '\n'))
        if (u::trim(l) == name) return true;
    return false;
}

// one line per change: time, action (install, update, reinstall, remove, system), package, old version, new version
void history(const char *action, const std::string &name, const std::string &old, const std::string &now) {
    std::string data;
    u::read_file(HISTORY, data);
    auto lines = u::split(data, '\n');
    std::string keep;
    for (size_t i = lines.size() > 499 ? lines.size() - 499 : 0; i < lines.size(); i++)
        if (!lines[i].empty()) keep += lines[i] + "\n";
    keep += u::fmt("%lld\t%s\t%s\t%s\t%s\n", (long long)time(nullptr), action, name.c_str(), old.c_str(), now.c_str());
    u::write_file(HISTORY, keep, false, 0644);
}

// names of the packages that come with the system only accept the official key
bool impostor(const spi::Package &pkg) {
    std::string list, key;
    uint8_t pk[32];
    u::read_file("/etc/spi/preinstall", list);
    bool base = false;
    for (auto &l : u::split(list, '\n')) base |= u::trim(l) == pkg.manifest.get("name");
    if (!base) return false;
    return u::read_file("/etc/spi/trusted.d/shield-official.pub", key) < 0 || !spi::decode_public_key(key, pk) || memcmp(pk, pkg.pubkey, 32) != 0;
}

bool abi_fits(const std::string &abi);

int do_install(const std::string &file, bool quiet, bool reinstall, std::string prefix = "", bool with_deps = false) {
    spi::Package pkg;
    if (load_package(file, pkg, quiet)) return 1;
    std::string name = pkg.manifest.get("name"), ver = pkg.manifest.get("version");
    std::string trust = check_trust(pkg);
    if (guest >= 0 && own_key(pkg)) trust = u::tr("assinado por você");
    if (trust.empty() && guest >= 0) return refuse(name, u::tr("a assinatura não é de uma chave confiável"));
    if (trust.empty()) {
        std::string why = pkg.is_signed
                              ? "Assinado por chave nao confiavel (fingerprint " + spi::to_hex(pkg.pubkey, 8) + "...). Use 'spi trust'."
                              : std::string("Pacote nao assinado (ative allow_unsigned em /etc/spi/spi.conf por sua conta e risco).");
        u::err("spi: %s: recusado. %s\n", name.c_str(), why.c_str());
        sys_audit("spi.reject", ("pkg=" + name + " reason=trust").c_str());
        return 1;
    }
    if (pkg.is_signed && impostor(pkg)) {
        u::err("spi: %s: recusado. Este nome pertence a um programa do sistema; escolha outro.\n", name.c_str());
        sys_audit("spi.reject", ("pkg=" + name + " reason=name").c_str());
        return 1;
    }
    if (installed(name)) {
        spi::Manifest old;
        load_installed_manifest(name, old);
        int c = spi::version_compare(ver, old.get("version"));
        if (c == 0 && !reinstall) {
            if (!quiet) u::out("spi: %s %s ja esta instalado\n", name.c_str(), ver.c_str());
            return 0;
        }
        if (c < 0 && !reinstall) {
            u::err("spi: %s: versao instalada (%s) e mais nova que %s\n", name.c_str(), old.get("version").c_str(), ver.c_str());
            return 1;
        }
    }
    if (!abi_fits(pkg.manifest.get("abi"))) {
        u::err("spi: %s: este pacote precisa de um Shield App mais novo. Atualize o aplicativo.\n", name.c_str());
        sys_audit("spi.reject", ("pkg=" + name + " reason=abi").c_str());
        return 1;
    }
    if (prefix.empty()) prefix = prefix_of(name);  // updates stay in the same folder
    if (const char *why = bad_prefix(prefix)) {
        u::err("spi: %s: %s\n", prefix.c_str(), u::tr(why));
        return 1;
    }
    if (prefix != "/usr" && pkg.manifest.get("relocatable") != "yes") {
        u::err("spi: %s so funciona na pasta padrao do sistema\n", name.c_str());
        return 1;
    }
    for (auto &dep : pkg.manifest.list("depends")) {
        if (!installed(dep) && with_deps) install_named(dep, quiet, false, "");
        if (!installed(dep)) {
            u::err("spi: %s depende de '%s', que nao esta instalado\n", name.c_str(), dep.c_str());
            return 1;
        }
    }
    std::vector<spi::Entry> entries;
    std::string err;
    if (!spi::archive_unpack(pkg.payload, entries, err)) {
        u::err("spi: %s: %s\n", name.c_str(), err.c_str());
        return 1;
    }
    if (guest >= 0)
        if (const char *why = sensitive(pkg, entries, prefix)) return refuse(name, why);
    auto owners = load_owners();
    for (auto &e : entries) {
        if (!path_allowed(e.path, e.type == 'd')) {
            u::err("spi: %s: caminho nao permitido para pacotes: /%s\n", name.c_str(), e.path.c_str());
            sys_audit("spi.reject", ("pkg=" + name + " reason=path path=/" + e.path).c_str());
            return 1;
        }
        if (e.type != 'f') continue;
        std::string abs = place(e.path, prefix);
        auto it = owners.find(abs);
        if (it != owners.end() && it->second != name) {
            u::err("spi: conflito: %s pertence ao pacote %s\n", abs.c_str(), it->second.c_str());
            return 1;
        }
        if (it == owners.end() && u::exists(abs)) {
            u::err("spi: conflito: %s ja existe\n", abs.c_str());
            return 1;
        }
    }
    std::string by = installed(name) ? record(name, "by") : std::to_string(guest < 0 ? 0 : guest), before;
    if (installed(name)) {
        spi::Manifest old;
        load_installed_manifest(name, old);
        before = old.get("version");
        if (!quiet) u::out("spi: atualizando %s...\n", name.c_str());
        if (do_remove(name, true, true)) return 1;
        owners = load_owners();
    }

    if (!quiet) u::out("spi: instalando " C_BOLD "%s %s" C_RESET " (%s)\n", name.c_str(), ver.c_str(), trust.c_str());
    std::string files;
    long total = 0, written = 0;
    for (auto &e : entries) total += (long)e.data.size();
    u::bar_start(quiet);
    for (auto &e : entries) {
        std::string abs = place(e.path, prefix);
        // records every directory created so they can be removed later
        std::vector<std::string> chain;
        for (std::string p = e.type == 'd' ? abs : u::dirname(abs); p != "/" && !u::is_dir(p); p = u::dirname(p)) chain.push_back(p);
        std::reverse(chain.begin(), chain.end());
        for (auto &p : chain) {
            int r = sys_mkdir(p.c_str(), 0755);
            if (r < 0) {
                u::err("spi: %s: %s\n", p.c_str(), u::strerr(r).c_str());
                return 1;
            }
            files += u::fmt("dir %04o %s\n", 0755, p.c_str());
        }
        if (e.type == 'd') continue;
        uint32_t mode = (e.mode & 0111) ? 0755 : 0644;
        int r = u::write_file(abs, e.data, false, mode);
        if (r == 0) r = sys_chmod(abs.c_str(), mode);
        if (r < 0) {
            u::err("spi: %s: %s\n", abs.c_str(), u::strerr(r).c_str());
            return 1;
        }
        files += u::fmt("%s %04o %s\n", u::sha256_hex(e.data).c_str(), mode, abs.c_str());
        owners[abs] = name;
        written += (long)e.data.size();
        if (!e.data.empty()) bar_step(written, total);
    }
    u::write_file(u::fmt("%s/%s.manifest", DB, name.c_str()), pkg.manifest_raw, false, 0644);
    u::write_file(u::fmt("%s/%s.files", DB, name.c_str()), files, false, 0644);
    u::write_file(u::fmt("%s/%s.prefix", DB, name.c_str()), prefix + "\n", false, 0644);
    u::write_file(u::fmt("%s/%s.key", DB, name.c_str()), pkg.is_signed ? spi::to_hex(pkg.pubkey, 32) : "-", false, 0644);
    u::write_file(u::fmt("%s/%s.by", DB, name.c_str()), by, false, 0644);
    save_owners(owners);
    save_paths();

    auto perms = pkg.manifest.list("permissions");
    if (!perms.empty() && !quiet) {
        u::out("spi: o pacote pede as permissoes: " C_YELLOW);
        for (auto &p : perms) u::out("%s ", p.c_str());
        u::out(C_RESET "\n     Elas NAO foram concedidas. Para liberar: sudo perms grant %s <permissao>\n", name.c_str());
    }
    run_script(name, pkg.manifest.get("postinstall"), prefix);
    sys_audit("spi.install", ("pkg=" + name + " version=" + ver).c_str());
    history(before.empty() ? "install" : before == ver ? "reinstall" : "update", name, before, ver);
    if (!quiet) u::out("spi: %s instalado com sucesso\n", name.c_str());
    return 0;
}

int do_remove(const std::string &name, bool quiet, bool upgrading) {
    if (!installed(name)) {
        u::err("spi: %s nao esta instalado\n", name.c_str());
        return 1;
    }
    if (!upgrading && guest >= 0 && record(name, "by") != std::to_string(guest)) return refuse(name, u::tr("quem instalou foi outra conta ou o sistema"));
    if (!upgrading) {
        for (auto &other : installed_list()) {
            spi::Manifest m;
            if (other == name || !load_installed_manifest(other, m)) continue;
            for (auto &d : m.list("depends"))
                if (d == name) {
                    u::err("spi: %s e necessario para %s\n", name.c_str(), other.c_str());
                    return 1;
                }
        }
    }
    spi::Manifest m;
    load_installed_manifest(name, m);
    if (!upgrading) run_script(name, m.get("preremove"), prefix_of(name));
    if (!upgrading) history("remove", name, m.get("version"), "");
    auto files = load_files(name);
    auto owners = load_owners();
    for (auto &f : files) {
        if (f.hash == "dir") continue;
        sys_unlink(f.path.c_str());
        owners.erase(f.path);
    }
    for (auto it = files.rbegin(); it != files.rend(); ++it)
        if (it->hash == "dir") sys_rmdir(it->path.c_str());
    save_owners(owners);
    sys_unlink(u::fmt("%s/%s.manifest", DB, name.c_str()).c_str());
    sys_unlink(u::fmt("%s/%s.files", DB, name.c_str()).c_str());
    for (auto k : {"prefix", "key", "by"}) sys_unlink(u::fmt("%s/%s.%s", DB, name.c_str(), k).c_str());
    if (!upgrading) save_paths();
    if (!upgrading) {
        sys_unlink(("/etc/spi/perms/" + name).c_str());
        sys_audit("spi.remove", ("pkg=" + name).c_str());
        if (!quiet) u::out("spi: %s removido\n", name.c_str());
    }
    return 0;
}

int do_verify(const std::string &name, bool quiet) {
    int bad = 0;
    for (auto &f : load_files(name)) {
        if (f.hash == "dir") {
            if (!u::is_dir(f.path)) {
                u::out("  " C_RED "AUSENTE " C_RESET " %s/\n", f.path.c_str());
                bad++;
            }
            continue;
        }
        std::string data;
        if (u::read_file(f.path, data) < 0) {
            u::out("  " C_RED "AUSENTE " C_RESET " %s\n", f.path.c_str());
            bad++;
        } else if (u::sha256_hex(data) != f.hash) {
            u::out("  " C_RED "ALTERADO" C_RESET " %s\n", f.path.c_str());
            bad++;
        }
    }
    if (!quiet || bad) u::out("%s: %s\n", name.c_str(), bad ? u::tr(C_RED "FALHOU" C_RESET) : C_GREEN "integro" C_RESET);
    if (bad) sys_audit("spi.verify.fail", ("pkg=" + name).c_str());
    return bad ? 1 : 0;
}

void collect_tree(const std::string &root, const std::string &rel, std::vector<spi::Entry> &out) {
    std::vector<kdirent_t> ents;
    std::string dir = rel.empty() ? root : u::join(root, rel);
    if (u::list_dir(dir, ents) < 0) return;
    for (auto &e : ents) {
        std::string r = rel.empty() ? e.name : rel + "/" + e.name;
        std::string full = u::join(root, r);
        kstat_t st;
        if (sys_stat(full.c_str(), &st) < 0) continue;
        if (st.type == KT_DIR) {
            out.push_back({'d', 0755, r, ""});
            collect_tree(root, r, out);
        } else {
            spi::Entry en{'f', st.mode, r, ""};
            u::read_file(full, en.data);
            out.push_back(en);
        }
    }
}

int do_build(const std::vector<std::string> &args, bool unsigned_pkg) {
    if (args.empty()) {
        u::err("uso: spi build <diretorio> [saida.spi] [--unsigned]\n");
        return 2;
    }
    std::string dir = args[0], raw, err;
    int r = u::read_file(u::join(dir, "manifest"), raw);
    if (r < 0) {
        u::err("spi: %s/manifest: %s\n", dir.c_str(), u::strerr(r).c_str());
        return 1;
    }
    spi::Manifest m;
    if (!spi::Manifest::parse(raw, m, err)) {
        u::err("spi: manifesto: %s\n", err.c_str());
        return 1;
    }
    std::vector<spi::Entry> entries;
    collect_tree(u::join(dir, "root"), "", entries);
    uint8_t sk[64];
    const uint8_t *skp = nullptr;
    if (!unsigned_pkg) {
        std::string keytext;
        if (u::read_file(u::join(u::home(), ".spi/signing.key"), keytext) < 0 || !spi::decode_secret_key(keytext, sk)) {
            u::err("spi: chave de assinatura nao encontrada. Rode 'spi keygen' ou use --unsigned.\n");
            return 1;
        }
        skp = sk;
        secure_zero(&keytext[0], keytext.size());
    }
    std::string out = args.size() > 1 ? args[1] : m.get("name") + "-" + m.get("version") + ".spi";
    std::string blob = spi::build(raw, spi::archive_pack(entries), skp);
    secure_zero(sk, sizeof sk);
    r = u::write_file(out, blob, false, 0644);
    if (r < 0) {
        u::err("spi: %s: %s\n", out.c_str(), u::strerr(r).c_str());
        return 1;
    }
    u::out("spi: criado %s (%zu arquivos, %s, %s)\n", out.c_str(), entries.size(), u::human_size(blob.size()).c_str(),
           skp ? u::tr("assinado") : "NAO assinado");
    return 0;
}

int do_keygen() {
    std::string dir = u::join(u::home(), ".spi");
    if (u::exists(u::join(dir, "signing.key"))) {
        u::err("spi: ja existe uma chave em %s/signing.key\n", dir.c_str());
        return 1;
    }
    u::mkdir_p(dir, 0700);
    sys_chmod(dir.c_str(), 0700);
    uint8_t seed[32], pk[32], sk[64];
    sys_getrandom(seed, 32);
    ed25519_keypair(pk, sk, seed);
    std::string user = u::username(sys_getuid());
    int r = u::write_file(u::join(dir, "signing.key"), spi::encode_secret_key(sk), false, 0600);
    if (r == 0) r = u::write_file(u::join(dir, "signing.pub"), spi::encode_public_key(pk, user), false, 0644);
    secure_zero(seed, sizeof seed);
    secure_zero(sk, sizeof sk);
    if (r < 0) {
        u::err("spi: %s\n", u::strerr(r).c_str());
        return 1;
    }
    u::out("spi: chave criada.\n  privada: %s/signing.key (nunca compartilhe)\n  publica: %s/signing.pub\n  fingerprint: %s\n",
           dir.c_str(), dir.c_str(), spi::to_hex(pk, 8).c_str());
    u::out("Para o sistema aceitar seus pacotes: sudo spi trust %s/signing.pub\n", dir.c_str());
    return 0;
}

int print_info(const spi::Manifest &m, const std::string &extra) {
    u::out(C_BOLD "%s" C_RESET " %s\n", m.get("name").c_str(), m.get("version").c_str());
    u::out("  descricao:   %s\n", m.get("description", "-").c_str());
    u::out("  autor:       %s\n", m.get("author", "-").c_str());
    u::out("  licenca:     %s\n", m.get("license", "-").c_str());
    u::out("  depende de:  %s\n", m.get("depends", "-").c_str());
    u::out("  permissoes:  %s\n", m.get("permissions", u::tr("nenhuma")).c_str());
    if (!extra.empty()) u::out("%s", extra.c_str());
    return 0;
}

std::string latest_in_cache(const std::string &name) {
    std::vector<kdirent_t> ents;
    u::list_dir(CACHE, ents);
    std::string best, bestver;
    for (auto &e : ents) {
        std::string n = e.name;
        if (!u::ends_with(n, ".spi") || !u::starts_with(n, name + "-")) continue;
        std::string ver = n.substr(name.size() + 1, n.size() - name.size() - 5);
        if (ver.empty() || !isdigit((unsigned char)ver[0])) continue;
        if (best.empty() || spi::version_compare(ver, bestver) > 0) {
            best = u::join(CACHE, n);
            bestver = ver;
        }
    }
    return best;
}

// ---------- repository ----------

struct Repo {
    int build = 0;  // build that published the list
    std::map<std::string, spi::Manifest> pkgs;
};

bool parse_repo(const std::string &blob, Repo &r) {
    spi::Package list;
    std::vector<spi::Entry> ents;
    std::string err;
    if (!spi::parse(blob, list, err) || !list.is_signed || spi::to_hex(list.pubkey, 32) != official_key()) return false;
    if (list.manifest.get("name") != "packages" || !spi::archive_unpack(list.payload, ents, err)) return false;
    r.build = atoi(list.manifest.get("version").c_str());
    for (auto &e : ents) {
        spi::Manifest m;
        if (e.type == 'f' && spi::Manifest::parse(e.data, m, err) && (m.get("arch").empty() || m.get("arch") == u::arch())) r.pkgs[m.get("name")] = m;
    }
    return true;
}

int fetch(const std::string &name, int build, std::string &blob, void (*progress)(long, long) = nullptr) {
    char *data = nullptr;
    size_t len = 0;
    int r = sys_pkg_fetch(name.c_str(), build, progress, &data, &len);
    if (r == -EACCES) u::err("spi: a rede está desligada na privacidade ou bloqueada no firewall\n");
    if (r < 0) return r;
    blob.assign(data, len);
    free(data);
    return 0;
}

// downloads the list; root only
int update_repo() {
    std::string blob, old;
    Repo fresh, have;
    int r = fetch("packages", 0, blob);
    if (r < 0) {
        if (r != -EACCES) u::err("spi: não foi possível baixar a lista do repositório. Confira a internet.\n");
        return 1;
    }
    if (!parse_repo(blob, fresh)) {
        u::err("spi: a lista do repositório foi recusada: assinatura inválida\n");
        sys_audit("spi.reject", "repo reason=signature");
        return 1;
    }
    if (u::read_file(REPO, old) == 0 && parse_repo(old, have) && have.build > fresh.build) {
        u::err("spi: a lista do repositório foi recusada: é mais antiga que a atual\n");
        sys_audit("spi.reject", "repo reason=old");
        return 1;
    }
    r = u::write_file(REPO, blob, false, 0644);
    if (r < 0) u::err("spi: %s\n", u::strerr(r).c_str());
    return r < 0 ? 1 : 0;
}

// saved list; without one, downloads it
bool load_repo(Repo &r) {
    std::string blob;
    if (u::read_file(REPO, blob) == 0 && parse_repo(blob, r)) return true;
    int st = u::is_root() ? update_repo() : u::run({"/sbin/spi-user", "update", "--quiet"});
    return st == 0 && u::read_file(REPO, blob) == 0 && parse_repo(blob, r);
}

// build of this system and fingerprint of what apps with a window use from it
void system_api(std::string &api, int &build) {
    std::string s;
    u::read_file("/boot/api", s);
    auto f = u::split_ws(s);
    api = f.size() > 0 ? f[0] : "";
    build = f.size() > 1 ? atoi(f[1].c_str()) : 0;
}

// programs delivered as libraries (shield/abi.h): the same ABI, and no function the system lacks
bool abi_fits(const std::string &abi) {
    if (abi.empty()) return true;
    size_t dot = abi.find('.');
    return dot != std::string::npos && atoi(abi.c_str()) == SHIELD_ABI && atoi(abi.c_str() + dot + 1) <= SHIELD_ABI_FUNCTIONS;
}

bool fits(const spi::Manifest &m) {
    std::string api;
    int build;
    system_api(api, build);
    return (m.get("api").empty() || m.get("api") == api) && abi_fits(m.get("abi"));
}

bool newer(const spi::Manifest &m) {
    spi::Manifest have;
    return load_installed_manifest(m.get("name"), have) && installed_key(m.get("name")) == official_key() &&
           spi::version_compare(m.get("version"), have.get("version")) > 0;
}

std::string local(const spi::Manifest &m, const std::string &k) {
    std::string t = m.get(k + "." + u::locale());
    return t.empty() ? m.get(k) : t;
}

void print_package(const spi::Manifest &m, const Repo *repo) {
    std::string n = m.get("name"), note;
    spi::Manifest have;
    if (load_installed_manifest(n, have)) {
        note = C_GREEN + std::string(u::tr("[instalado]")) + C_RESET + " ";
        auto it = repo ? repo->pkgs.find(n) : std::map<std::string, spi::Manifest>::const_iterator();
        if (repo && it != repo->pkgs.end() && newer(it->second))
            note += C_YELLOW + u::fmt("[nova versão: %s]", it->second.get("version").c_str()) + C_RESET + " ";
    }
    std::string head = C_BOLD + n + C_RESET " " + note + (note.empty() ? m : have).get("version"), about = local(m, "description");
    int size[2] = {0, 0};  // the description only goes to the next row when it does not fit
    if (sys_ioctl(1, K_IOC_ISATTY, nullptr) == 1) sys_ioctl(1, K_IOC_WINSZ, size);
    bool one_row = u::width(head) + u::width(about) + 3 <= (size_t)size[0];
    u::write_str(1, head + (one_row ? " - " : "\n  ") + about + "\n");
}

int count_updates(const Repo &r, int &blocked) {
    int n = 0;
    blocked = 0;
    for (auto &kv : r.pkgs)
        if (newer(kv.second)) (fits(kv.second) ? n : blocked)++;
    return n;
}

// installs what came with the system or downloads the official package
int install_named(const std::string &name, bool quiet, bool reinstall, const std::string &prefix) {
    std::string file = latest_in_cache(name), blob, err, api;
    Repo repo;
    int build;
    system_api(api, build);  // the packages of this build always work here
    const spi::Manifest *m = nullptr;
    // offline, what came with the system is enough: only asks for the list when there is nothing else
    if ((u::read_file(REPO, blob) != 0 || !parse_repo(blob, repo)) && file.empty()) load_repo(repo);
    auto it = repo.pkgs.find(name);
    if (it != repo.pkgs.end() && fits(it->second)) m = &it->second;
    if (!file.empty()) {
        std::string ver = u::basename(file).substr(name.size() + 1);
        if (!m || spi::version_compare(m->get("version"), ver.substr(0, ver.size() - 4)) <= 0) return do_install(file, quiet, reinstall, prefix, true);
    }
    if (!quiet) u::out("spi: baixando %s...\n", name.c_str());
    u::bar_start(quiet);
    int r = fetch(name, m ? repo.build : build, blob, bar_step);
    if (r < 0) {
        if (!file.empty()) return do_install(file, quiet, reinstall, prefix, true);
        if (r != -EACCES) u::err("spi: não foi possível baixar '%s'. Confira o nome e a internet.\n", name.c_str());
        return 1;
    }
    std::string tmp = u::fmt("/run/spi-%d.spi", sys_getpid());  // only root writes there
    spi::Package pkg;
    if (!spi::parse(blob, pkg, err) || pkg.manifest.get("name") != name || !pkg.is_signed || spi::to_hex(pkg.pubkey, 32) != official_key() ||
        (m && u::sha256_hex(blob) != m->get("sha256"))) {
        u::err("spi: %s: o arquivo baixado não é o pacote pedido\n", name.c_str());
        return 1;
    }
    r = u::write_file(tmp, blob, false, 0600);
    int st = r < 0 ? 1 : do_install(tmp, quiet, reinstall, prefix, true);
    sys_unlink(tmp.c_str());
    return st;
}

int do_upgrade(const std::vector<std::string> &only, bool quiet) {
    Repo repo;
    if (!load_repo(repo)) return 1;
    int st = 0, done = 0, blocked = 0;
    for (auto &n : only)
        if (!installed(n)) {
            u::err("spi: %s nao esta instalado\n", n.c_str());
            st = 1;
        }
    for (auto &kv : repo.pkgs) {
        if ((!only.empty() && std::find(only.begin(), only.end(), kv.first) == only.end()) || !newer(kv.second)) continue;
        if (!fits(kv.second)) {
            blocked++;
            continue;
        }
        int r = install_named(kv.first, quiet, false, "");
        if (r) st = r;
        else done++;
    }
    if (done) u::out("spi: pacotes atualizados: %d\n", done);
    else if (!st && !blocked) u::out("spi: tudo já está atualizado\n");
    if (blocked) u::out("spi: %d dependem de um Shield App mais novo: instale o APK da build-%d\n", blocked, repo.build);
    return st;
}

int need_root() {
    if (u::is_root()) return 0;
    u::err("spi: esta operacao precisa de root (tente: sudo spi ...)\n");
    return 1;
}


// Without root: hands the work to spi-user. Files are read here, with the permissions of the user.
int as_guest(const std::string &sub, const std::vector<std::string> &args, const std::string &prefix, bool reinstall, bool quiet) {
    if (sub == "preinstall") return need_root();
    if (sub == "install" && args.empty()) {
        u::err("uso: spi install <arquivo.spi>...\n");
        return 2;
    }
    int st = 0;
    std::vector<std::string> names;
    for (auto &f : args) {
        if (sub != "install" || !(u::ends_with(f, ".spi") || (u::exists(f) && !u::is_dir(f)))) {
            names.push_back(f);
            continue;
        }
        std::string blob;
        int r = u::read_file(f, blob), p[2];
        if (r == 0) r = sys_pipe(p);
        if (r < 0) {
            u::err("spi: %s: %s\n", f.c_str(), u::strerr(r).c_str());
            st = 1;
            continue;
        }
        std::vector<std::string> av = {"spi-user", "install", "-"};
        if (!prefix.empty()) av.insert(av.end(), {"--prefix", prefix});
        if (reinstall) av.push_back("--reinstall");
        if (quiet) av.push_back("--quiet");
        int pid = u::spawn(av, -1, p[0], -1, -1, -1, "/sbin/spi-user");
        sys_close(p[0]);
        if (pid > 0) sys_write(p[1], blob.data(), blob.size());
        sys_close(p[1]);
        r = pid;
        int code = 0;
        while (pid > 0 && (r = sys_waitpid(pid, &code, 0)) == -EINTR && !u::interrupted()) {}
        if (r < 0) code = 1;
        if (code) st = code;
    }
    if (names.empty() && !args.empty()) return st;
    std::vector<std::string> av = {"/sbin/spi-user", sub == "uninstall" ? "remove" : sub};
    av.insert(av.end(), names.begin(), names.end());
    if (!prefix.empty()) av.insert(av.end(), {"--prefix", prefix});
    if (reinstall) av.push_back("--reinstall");
    if (quiet) av.push_back("--quiet");
    int r = u::run(av);
    return r ? (r < 0 ? 1 : r) : st;
}

// package sent by as_guest
int read_input(std::string &blob) {
    char buf[16384];
    ssize_t n;
    while ((n = sys_read(0, buf, sizeof buf)) > 0) {
        blob.append(buf, (size_t)n);
        if (blob.size() > 64u * 1024 * 1024) {
            u::err("spi: arquivo grande demais\n");
            return 1;
        }
    }
    return n < 0 ? 1 : 0;
}

}  // namespace

int spi_progress() { return working; }

int spi_trust_level(const spi::Package &pkg) {
    if (!pkg.is_signed) return -1;
    for (auto &k : trusted_keys())
        if (memcmp(k.data(), pkg.pubkey, 32) == 0) return 1;
    return 0;
}

static int run_spi(int argc, char **argv) {
    if (argc < 2) {
        u::out("Shield Package Installer (spi) - pacotes .spi assinados com Ed25519\n\n"
               "  spi install <arquivo.spi>    instalar (--prefix <pasta> escolhe onde)\n"
               "  spi install <nome>           instalar, baixando se for preciso\n"
               "  spi remove <pacote>          remover\n"
               "  spi list                     instalados\n"
               "  spi list repo                todos os pacotes do repositório\n"
               "  spi search [termo]           buscar no repositório\n"
               "  spi update                   atualizar a lista do repositório\n"
               "  spi upgrade [pacote]         instalar as versões novas\n"
               "  spi info <pacote|arquivo>    detalhes\n"
               "  spi files <pacote>           arquivos\n"
               "  spi verify [pacote|--all]    integridade\n"
               "  spi build <dir> [saida]      criar pacote\n"
               "  spi keygen                   criar chave de assinatura\n"
               "  spi trust <chave.pub>        confiar em chave publica\n");
        return 0;
    }
    std::string sub = argv[1];
    std::vector<std::string> args;
    std::string prefix;
    bool quiet = false, unsigned_pkg = false, all = false, reinstall = false;
    for (int i = 2; i < argc; i++) {
        std::string a = argv[i];
        if (a == "--quiet" || a == "-q") quiet = true;
        else if (a == "--unsigned") unsigned_pkg = true;
        else if (a == "--all" || a == "-a") all = true;
        else if (a == "--reinstall") reinstall = true;
        else if (a == "--prefix" && i + 1 < argc) prefix = argv[++i];
        else args.push_back(a);
    }
    bool changes = sub == "install" || sub == "remove" || sub == "uninstall" || sub == "update" || sub == "upgrade" || sub == "preinstall";
    if (changes && !u::is_root()) return as_guest(sub, args, prefix, reinstall, quiet);
    std::string blob;
    if (guest >= 0 && args.size() == 1 && args[0] == "-" && read_input(blob)) return 1;
    std::unique_lock<std::timed_mutex> lock(busy, std::defer_lock);
    if (changes && !lock.try_lock_for(std::chrono::seconds(60))) {
        u::err("spi: outra instalação está em andamento\n");
        return 1;
    }
    struct Idle {
        bool on;
        ~Idle() { if (on) working = -1; }
    } idle{changes};
    if (sub == "install") {
        if (args.empty()) {
            u::err("uso: spi install <arquivo.spi>...\n");
            return 2;
        }
        int st = 0;
        for (auto &f : args) {
            int r;
            if (guest >= 0 && f == "-") {
                std::string tmp = u::fmt("/run/spi-%d.spi", sys_getpid());
                r = u::write_file(tmp, blob, false, 0600) < 0 ? 1 : do_install(tmp, quiet, reinstall, prefix);
                sys_unlink(tmp.c_str());
            } else if (guest < 0 && (u::ends_with(f, ".spi") || (u::exists(f) && !u::is_dir(f)))) {
                r = do_install(f, quiet, reinstall, prefix);
            } else {
                r = spi::valid_pkg_name(f) ? install_named(f, quiet, reinstall, prefix) : 1;
                if (!spi::valid_pkg_name(f)) u::err("spi: nome de pacote invalido: %s\n", f.c_str());
            }
            if (r) st = r;
        }
        sys_sync();
        return st;
    }
    if (sub == "remove" || sub == "uninstall") {
        int st = 0;
        for (auto &n : args) {
            if (required(n)) {
                u::err("spi: %s faz parte do sistema e não pode ser removido\n", n.c_str());
                st = 1;
                continue;
            }
            if (int r = do_remove(n, quiet, false)) st = r;
        }
        sys_sync();
        return st;
    }
    if (sub == "update") {
        if (update_repo()) return 1;
        Repo r;
        if (quiet || !load_repo(r)) return 0;
        int blocked, n = count_updates(r, blocked);
        u::out("spi: lista atualizada. Pacotes no repositório: %d\n", (int)r.pkgs.size());
        if (n) u::out("spi: versões novas: %d. Para instalar: spi upgrade\n", n);
        if (blocked) u::out("spi: %d dependem de um Shield App mais novo: instale o APK da build-%d\n", blocked, r.build);
        if (!n && !blocked) u::out("spi: tudo já está atualizado\n");
        return 0;
    }
    if (sub == "upgrade") {
        int st = do_upgrade(args, quiet);
        sys_sync();
        return st;
    }
    if (sub == "list" && !args.empty() && args[0] == "updates") {
        // for the Update center: name, installed version, new version, title (with the saved list)
        Repo r;
        if (u::read_file(REPO, blob) == 0) parse_repo(blob, r);
        for (auto &kv : r.pkgs) {
            spi::Manifest have;
            if (!newer(kv.second) || !load_installed_manifest(kv.first, have)) continue;
            std::string title = local(kv.second, "title"), state = fits(kv.second) ? "ok" : "build-" + std::to_string(r.build);
            u::out("%s\t%s\t%s\t%s\t%s\n", kv.first.c_str(), have.get("version").c_str(), kv.second.get("version").c_str(), title.c_str(), state.c_str());
        }
        return 0;
    }
    if (sub == "list" || sub == "search") {
        Repo r;
        bool repo = sub == "search" || (!args.empty() && args[0] == "repo");
        if (repo && !load_repo(r)) return 1;
        if (!repo && u::read_file(REPO, blob) == 0) parse_repo(blob, r);  // only to show new versions
        std::map<std::string, spi::Manifest> show;
        if (repo) show = r.pkgs;
        if (sub == "list")
            for (auto &n : installed_list()) {
                spi::Manifest m;
                if (load_installed_manifest(n, m)) show.insert({n, m});
            }
        int n = 0;
        for (auto &kv : show) {
            auto &m = kv.second;
            std::string text = u::lower(kv.first + " " + m.get("title") + " " + m.get("title.en") + " " + m.get("description") + " " + m.get("description.en"));
            if (sub == "search" && !args.empty() && text.find(u::lower(args[0])) == std::string::npos) continue;
            print_package(m, &r);
            n++;
        }
        if (!n) u::out("nenhum pacote encontrado\n");
        return 0;
    }
    if (sub == "info") {
        if (args.empty()) return 2;
        if (u::ends_with(args[0], ".spi")) {
            spi::Package pkg;
            if (load_package(args[0], pkg, false)) return 1;
            std::string t = check_trust(pkg);
            std::vector<spi::Entry> ents;
            std::string err;
            spi::archive_unpack(pkg.payload, ents, err);
            return print_info(pkg.manifest, u::fmt("  assinatura:  %s\n  chave:       %s\n  arquivos:    %zu\n  sha256:      %s\n",
                                                   pkg.is_signed ? u::tr("Ed25519 valida") : "nenhuma",
                                                   pkg.is_signed ? (spi::to_hex(pkg.pubkey, 8) + "... " + (t.empty() ? u::tr("(NAO confiavel)") : "(confiavel)")).c_str() : "-",
                                                   ents.size(), spi::to_hex(pkg.digest, 32).c_str()));
        }
        spi::Manifest m;
        if (!load_installed_manifest(args[0], m)) {
            u::err("spi: %s nao esta instalado\n", args[0].c_str());
            return 1;
        }
        std::string granted;
        u::read_file("/etc/spi/perms/" + args[0], granted);
        std::string g;
        for (auto &p : u::split_ws(granted)) g += p + " ";
        return print_info(m, u::fmt("  concedidas:  %s\n  estado:      instalado\n", g.empty() ? u::tr("nenhuma") : g.c_str()));
    }
    if (sub == "files") {
        if (args.empty()) return 2;
        if (!installed(args[0])) {
            u::err("spi: %s nao esta instalado\n", args[0].c_str());
            return 1;
        }
        for (auto &f : load_files(args[0])) u::out("%s%s\n", f.path.c_str(), f.hash == "dir" ? "/" : "");
        return 0;
    }
    if (sub == "verify") {
        int st = 0;
        std::vector<std::string> names = all || args.empty() ? installed_list() : args;
        for (auto &n : names) st |= do_verify(n, quiet);
        return st;
    }
    if (sub == "build") return do_build(args, unsigned_pkg);
    if (sub == "keygen") return do_keygen();
    if (sub == "trust") {
        if (need_root()) return 1;
        if (args.empty()) {
            u::err("uso: spi trust <chave.pub>\n");
            return 2;
        }
        std::string data;
        uint8_t pk[32];
        if (u::read_file(args[0], data) < 0 || !spi::decode_public_key(data, pk)) {
            u::err("spi: chave publica invalida: %s\n", args[0].c_str());
            return 1;
        }
        std::string dst = "/etc/spi/trusted.d/" + spi::to_hex(pk, 8) + ".pub";
        int r = u::write_file(dst, data, false, 0644);
        if (r < 0) {
            u::err("spi: %s\n", u::strerr(r).c_str());
            return 1;
        }
        sys_audit("spi.trust", ("key=" + spi::to_hex(pk, 32)).c_str());
        u::out("spi: chave %s... agora e confiavel\n", spi::to_hex(pk, 8).c_str());
        return 0;
    }
    if (sub == "preinstall") {
        // each base package is offered only once: if the person removes it, it does not come back
        const char *OFFERED = "/var/lib/spi/offered", *BUILT = "/var/lib/spi/build";
        std::string list, data, api, was;
        int build;
        system_api(api, build);
        if (u::read_file(BUILT, was) < 0 || atoi(was.c_str()) != build) {  // a new Shield App brought a new system
            if (!u::trim(was).empty()) history("system", "Shield OS", "build-" + u::trim(was), "build-" + std::to_string(build));
            u::write_file(BUILT, std::to_string(build) + "\n", false, 0644);
        }
        int st = 0, n = 0;
        // packages that left the system (the Video app: videos play in the Gallery) go away from where they are
        std::string gone;
        u::read_file("/etc/spi/retired", gone);
        for (auto &line : u::split(gone, '\n')) {
            std::string name = u::trim(line);
            if (name.empty() || name[0] == '#' || !spi::valid_pkg_name(name) || !installed(name) || required(name)) continue;
            if (do_remove(name, true, false) == 0) {
                u::out("spi: %s saiu do sistema e foi removido\n", name.c_str());
                n++;
            } else {
                st = 1;
            }
        }
        u::read_file("/etc/spi/preinstall", list);
        u::read_file(OFFERED, data);
        auto offered = u::split_ws(data);
        for (auto &line : u::split(list, '\n')) {
            std::string name = u::trim(line);
            if (name.empty() || name[0] == '#') continue;
            bool seen = std::find(offered.begin(), offered.end(), name) != offered.end();
            std::string f = latest_in_cache(name);
            if (f.empty()) continue;
            if (installed(name)) {
                spi::Manifest old;
                load_installed_manifest(name, old);
                std::string ver = u::basename(f).substr(name.size() + 1);
                ver = ver.substr(0, ver.size() - 4);
                if (spi::version_compare(ver, old.get("version")) <= 0) {
                    if (!seen) u::write_file(OFFERED, name + "\n", true, 0644);
                    continue;
                }
            } else if (seen && !required(name)) {
                continue;
            }
            if (do_install(f, true, false) == 0) {
                u::out("spi: pre-instalado %s\n", name.c_str());
                if (!seen) u::write_file(OFFERED, name + "\n", true, 0644);
                n++;
            } else {
                st = 1;
            }
        }
        if (n) sys_sync();
        return st;
    }
    u::err("spi: subcomando desconhecido: %s\n", sub.c_str());
    return 2;
}

int cmd_spi(int argc, char **argv) {
    sys_umask(022);  // system files must be readable by everyone
    return run_spi(argc, argv);
}

// spi-user: started by anyone, runs as root (see kexec_spawn). Only does what cannot affect the system
// or the other accounts. The package comes through the input, read with the permissions of who asked.
int cmd_spi_user(int argc, char **argv) {
    std::string sub = argc > 1 ? argv[1] : "";
    if (!u::is_root() || sys_caller() == 0 || (sub != "install" && sub != "remove" && sub != "update" && sub != "upgrade")) {
        u::err("spi-user: use o comando spi\n");
        return 2;
    }
    sys_umask(022);
    sys_signal_ignore(K_SIGINT, 1);  // Ctrl+C would leave half a package
    sys_chdir("/");
    sys_setenv("PATH", "/bin:/sbin:/usr/bin:/usr/sbin");
    guest = (int)sys_caller();
    int st = run_spi(argc, argv);
    guest = -1;
    return st;
}
