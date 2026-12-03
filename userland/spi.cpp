// Shield OS - spi: Shield Package Installer.
//
//  spi install <arquivo.spi>   instala (verifica hash, assinatura, dependencias e conflitos)
//  spi remove <pacote>         remove
//  spi list                    pacotes instalados
//  spi info <pacote|arquivo>   detalhes
//  spi files <pacote>          arquivos do pacote
//  spi verify [pacote|--all]   confere integridade dos arquivos instalados
//  spi search [termo]          pacotes disponiveis em /var/cache/spi
//  spi build <dir> [saida]     cria um .spi a partir de <dir>/manifest e <dir>/root/
//  spi keygen                  cria chave de assinatura em ~/.spi
//  spi trust <chave.pub>       confia numa chave publica (root)
//  spi preinstall              instala os pacotes de /etc/spi/preinstall (usado no boot)
#include "ulib.h"
#include "spi_format.h"
#include <cstring>
#include <algorithm>
#include <set>

namespace {

const char *DB = "/var/lib/spi/installed";
const char *OWNERS = "/var/lib/spi/owners.db";
const char *CACHE = "/var/cache/spi";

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
    std::string hash;  // "dir" para diretorios
    uint32_t mode;
    std::string path;  // absoluto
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
        // diretorios pais das areas permitidas (ex.: "usr", "var/lib")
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

// confere se a origem e confiavel; retorna descricao ou "" se recusado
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

// so a parte "usr/" muda de lugar; os atalhos ficam no sistema para a interface acha-los
std::string place(const std::string &rel, const std::string &prefix) {
    if (prefix == "/usr" || u::starts_with(rel + "/", "usr/share/applications/")) return "/" + rel;
    if (rel == "usr") return prefix;
    return u::starts_with(rel, "usr/") ? prefix + rel.substr(3) : "/" + rel;
}

// motivo para recusar uma pasta de instalacao, ou nullptr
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

// o Terminal acha os comandos instalados em outras pastas por este arquivo (lido por /etc/profile)
void save_paths() {
    std::set<std::string> dirs;
    for (auto &n : installed_list())
        if (prefix_of(n) != "/usr" && u::is_dir(prefix_of(n) + "/bin")) dirs.insert(prefix_of(n) + "/bin");
    std::string s = "# gerado pelo spi\n";
    for (auto &d : dirs) s += "export PATH=\"$PATH:" + d + "\"\n";
    u::write_file("/etc/spi/paths", s, false, 0644);
}

int install_named(const std::string &name, bool quiet, bool reinstall, const std::string &prefix);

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

int do_install(const std::string &file, bool quiet, bool reinstall, std::string prefix = "", bool with_deps = false) {
    spi::Package pkg;
    if (load_package(file, pkg, quiet)) return 1;
    std::string name = pkg.manifest.get("name"), ver = pkg.manifest.get("version");
    std::string trust = check_trust(pkg);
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
    if (prefix.empty()) prefix = prefix_of(name);  // atualizacoes continuam na mesma pasta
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
    if (installed(name)) {
        if (!quiet) u::out("spi: atualizando %s...\n", name.c_str());
        if (do_remove(name, true, true)) return 1;
        owners = load_owners();
    }

    if (!quiet) u::out("spi: instalando " C_BOLD "%s %s" C_RESET " (%s)\n", name.c_str(), ver.c_str(), trust.c_str());
    std::string files;
    for (auto &e : entries) {
        std::string abs = place(e.path, prefix);
        // registra todos os diretorios criados para remove-los depois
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
    }
    u::write_file(u::fmt("%s/%s.manifest", DB, name.c_str()), pkg.manifest_raw, false, 0644);
    u::write_file(u::fmt("%s/%s.files", DB, name.c_str()), files, false, 0644);
    u::write_file(u::fmt("%s/%s.prefix", DB, name.c_str()), prefix + "\n", false, 0644);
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
    if (!quiet) u::out("spi: %s instalado com sucesso\n", name.c_str());
    return 0;
}

int do_remove(const std::string &name, bool quiet, bool upgrading) {
    if (!installed(name)) {
        u::err("spi: %s nao esta instalado\n", name.c_str());
        return 1;
    }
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
    sys_unlink(u::fmt("%s/%s.prefix", DB, name.c_str()).c_str());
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

// installs what came with the system or downloads the official package
int install_named(const std::string &name, bool quiet, bool reinstall, const std::string &prefix) {
    std::string file = latest_in_cache(name);
    if (!file.empty()) return do_install(file, quiet, reinstall, prefix, true);
    if (!quiet) u::out("spi: baixando %s...\n", name.c_str());
    char *data = nullptr;
    size_t len = 0;
    int r = sys_pkg_fetch(name.c_str(), &data, &len);
    if (r < 0) {
        if (r == -EACCES) u::err("spi: a rede está desligada na privacidade ou bloqueada no firewall\n");
        else u::err("spi: não foi possível baixar '%s'. Confira o nome e a internet.\n", name.c_str());
        return 1;
    }
    std::string blob(data, len), tmp = "/var/tmp/" + name + ".spi", err;
    free(data);
    spi::Package pkg;
    if (!spi::parse(blob, pkg, err) || pkg.manifest.get("name") != name) {
        u::err("spi: %s: o arquivo baixado não é o pacote pedido\n", name.c_str());
        return 1;
    }
    r = u::write_file(tmp, blob, false, 0600);
    int st = r < 0 ? 1 : do_install(tmp, quiet, reinstall, prefix, true);
    sys_unlink(tmp.c_str());
    return st;
}

int need_root() {
    if (u::is_root()) return 0;
    u::err("spi: esta operacao precisa de root (tente: sudo spi ...)\n");
    return 1;
}

}  // namespace

int spi_trust_level(const spi::Package &pkg) {
    if (!pkg.is_signed) return -1;
    for (auto &k : trusted_keys())
        if (memcmp(k.data(), pkg.pubkey, 32) == 0) return 1;
    return 0;
}

int cmd_spi(int argc, char **argv) {
    sys_umask(022);  // arquivos de sistema precisam ser legiveis por todos
    if (argc < 2) {
        u::out("Shield Package Installer (spi) - pacotes .spi assinados com Ed25519\n\n"
               "  spi install <arquivo.spi>    instalar (--prefix <pasta> escolhe onde)\n"
               "  spi install <nome>           instalar, baixando se for preciso\n"
               "  spi remove <pacote>          remover\n"
               "  spi list                     instalados\n"
               "  spi search [termo]           disponiveis em /var/cache/spi\n"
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
    if (sub == "install") {
        if (need_root()) return 1;
        if (args.empty()) {
            u::err("uso: spi install <arquivo.spi>...\n");
            return 2;
        }
        int st = 0;
        for (auto &f : args) {
            if (u::ends_with(f, ".spi") || (u::exists(f) && !u::is_dir(f))) st |= do_install(f, quiet, reinstall, prefix);
            else st |= install_named(f, quiet, reinstall, prefix);
        }
        sys_sync();
        return st;
    }
    if (sub == "remove" || sub == "uninstall") {
        if (need_root()) return 1;
        int st = 0;
        for (auto &n : args) st |= do_remove(n, quiet, false);
        sys_sync();
        return st;
    }
    if (sub == "list") {
        auto list = installed_list();
        if (list.empty()) u::out("nenhum pacote instalado\n");
        for (auto &n : list) {
            spi::Manifest m;
            load_installed_manifest(n, m);
            u::out(C_GREEN "%-18s" C_RESET " %-10s %s\n", n.c_str(), m.get("version").c_str(), m.get("description").c_str());
        }
        return 0;
    }
    if (sub == "search") {
        std::vector<kdirent_t> ents;
        u::list_dir(CACHE, ents);
        for (auto &e : ents) {
            if (!u::ends_with(e.name, ".spi")) continue;
            spi::Package pkg;
            if (load_package(u::join(CACHE, e.name), pkg, true)) continue;
            std::string n = pkg.manifest.get("name"), d = pkg.manifest.get("description");
            if (!args.empty() && n.find(args[0]) == std::string::npos && u::lower(d).find(u::lower(args[0])) == std::string::npos) continue;
            u::out("%s%-18s" C_RESET " %-10s %s%s\n", installed(n) ? C_GREEN : "", n.c_str(), pkg.manifest.get("version").c_str(),
                   d.c_str(), installed(n) ? u::tr(" [instalado]") : "");
        }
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
        if (need_root()) return 1;
        // cada pacote base e oferecido uma unica vez: se a pessoa remover, ele nao volta
        const char *OFFERED = "/var/lib/spi/offered";
        std::string list, data;
        u::read_file("/etc/spi/preinstall", list);
        u::read_file(OFFERED, data);
        auto offered = u::split_ws(data);
        int st = 0, n = 0;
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
            } else if (seen) {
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
