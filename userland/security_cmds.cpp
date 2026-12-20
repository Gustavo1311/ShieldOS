// Shield OS - security and privacy tools:
//   vault    encrypted personal vault (ChaCha20-Poly1305, key tied to the device)
//   fw       outgoing firewall
//   audit    reads the audit log
//   perms    hardware/network permissions per package
//   privacy  global privacy switches
//   fetch    network access (always goes through the firewall)
#include "ulib.h"
#include "spi_format.h"
#include <cstring>
#include <cstdlib>
#include <algorithm>

// ======================= vault =======================
//
// File ~/.vault: "SVLT" | u8 version | u32 iterations | salt[16] | nonce[12] | u64 size | encrypted | tag[16]
// Key = HMAC-SHA256(device_key, PBKDF2(password, salt, iterations)).
// The device key comes from a secret kept in the Android Keystore: copying the
// vault file to another device is not enough to open it.
// While open, the content stays in a tmpfs (RAM only) at ~/Vault.

namespace {

const size_t kHdr = 4 + 1 + 4 + 16 + 12 + 8;

struct VaultPaths {
    std::string home, file, mount;
};

VaultPaths vault_paths(uint32_t uid) {
    kpasswd_t pw;
    VaultPaths v;
    v.home = sys_getpwuid(uid, &pw) == 0 ? pw.home : u::home();
    v.file = u::join(v.home, ".vault");
    v.mount = u::join(v.home, "Vault");
    return v;
}

bool is_mounted(const std::string &path) {
    mount_info_t mi[32];
    int n = sys_getmounts(mi, 32);
    for (int i = 0; i < n; i++)
        if (path == mi[i].path) return true;
    return false;
}

uint32_t vault_iterations() {
    long it = atol(u::config_get("/boot/kernel.cfg", "vault_iterations", "200000").c_str());
    return it < 50000 ? 50000 : (uint32_t)it;
}

bool derive_key(const std::string &pass, const uint8_t salt[16], uint32_t iters, uint8_t key[32]) {
    uint8_t dk[32], pk[32];
    if (sys_device_key(dk) < 0) return false;
    pbkdf2_sha256((const uint8_t *)pass.data(), pass.size(), salt, 16, iters, pk, 32);
    hmac_sha256(dk, 32, pk, 32, key);
    secure_zero(dk, 32);
    secure_zero(pk, 32);
    return true;
}

void put_le(std::string &s, uint64_t v, int n) {
    for (int i = 0; i < n; i++) s += (char)((v >> (8 * i)) & 0xff);
}
uint64_t get_le(const std::string &s, size_t off, int n) {
    uint64_t v = 0;
    for (int i = 0; i < n; i++) v |= (uint64_t)(uint8_t)s[off + (size_t)i] << (8 * i);
    return v;
}

std::string seal(const std::string &plain, const uint8_t key[32], const uint8_t salt[16], uint32_t iters) {
    uint8_t nonce[12], tag[16];
    sys_getrandom(nonce, 12);
    std::string hdr = "SVLT";
    hdr += (char)1;
    put_le(hdr, iters, 4);
    hdr.append((const char *)salt, 16);
    hdr.append((const char *)nonce, 12);
    put_le(hdr, plain.size(), 8);
    std::string ct(plain.size(), '\0');
    aead_encrypt(key, nonce, (const uint8_t *)hdr.data(), hdr.size(), (const uint8_t *)plain.data(), plain.size(),
                 (uint8_t *)&ct[0], tag);
    return hdr + ct + std::string((const char *)tag, 16);
}

bool parse_header(const std::string &blob, uint8_t salt[16], uint32_t &iters) {
    if (blob.size() < kHdr + 16 || blob.compare(0, 4, "SVLT") != 0 || blob[4] != 1) return false;
    iters = (uint32_t)get_le(blob, 5, 4);
    memcpy(salt, blob.data() + 9, 16);
    return get_le(blob, 37, 8) == blob.size() - kHdr - 16;
}

bool unseal(const std::string &blob, const uint8_t key[32], std::string &plain) {
    size_t len = blob.size() - kHdr - 16;
    plain.assign(len, '\0');
    return aead_decrypt(key, (const uint8_t *)blob.data() + 25, (const uint8_t *)blob.data(), kHdr,
                        (const uint8_t *)blob.data() + kHdr, len, (const uint8_t *)blob.data() + kHdr + len,
                        (uint8_t *)&plain[0]) == 0;
}

void collect(const std::string &root, const std::string &rel, std::vector<spi::Entry> &out) {
    std::vector<kdirent_t> ents;
    if (u::list_dir(rel.empty() ? root : u::join(root, rel), ents) < 0) return;
    for (auto &e : ents) {
        std::string r = rel.empty() ? e.name : rel + "/" + e.name;
        std::string full = u::join(root, r);
        kstat_t st;
        if (sys_stat(full.c_str(), &st) < 0) continue;
        if (st.type == KT_DIR) {
            out.push_back({'d', st.mode, r, ""});
            collect(root, r, out);
        } else {
            spi::Entry en{'f', st.mode, r, ""};
            u::read_file(full, en.data);
            out.push_back(en);
        }
    }
}

// keeps key + salt + iterations in the kernel keyring
bool keyring_load(uint32_t uid, uint8_t key[32], uint8_t salt[16], uint32_t &iters) {
    uint8_t buf[52];
    if (sys_keyring_get((int)uid, "vault", buf, sizeof buf) != 52) return false;
    memcpy(key, buf, 32);
    memcpy(salt, buf + 32, 16);
    memcpy(&iters, buf + 48, 4);
    secure_zero(buf, sizeof buf);
    return true;
}

void keyring_store(const uint8_t key[32], const uint8_t salt[16], uint32_t iters) {
    uint8_t buf[52];
    memcpy(buf, key, 32);
    memcpy(buf + 32, salt, 16);
    memcpy(buf + 48, &iters, 4);
    sys_keyring_set("vault", buf, sizeof buf);
    secure_zero(buf, sizeof buf);
}

int vault_save(uint32_t uid, bool unmount, bool quiet) {
    VaultPaths vp = vault_paths(uid);
    uint8_t key[32], salt[16];
    uint32_t iters;
    if (!is_mounted(vp.mount)) {
        if (!quiet) u::err("vault: o cofre nao esta aberto\n");
        return 1;
    }
    if (!keyring_load(uid, key, salt, iters)) {
        if (!quiet) u::err("vault: chave do cofre nao esta no keyring\n");
        return 1;
    }
    std::vector<spi::Entry> entries;
    collect(vp.mount, "", entries);
    std::string plain = spi::archive_pack(entries);
    std::string blob = seal(plain, key, salt, iters);
    secure_zero(key, sizeof key);
    secure_zero(&plain[0], plain.size());
    std::string tmp = vp.file + ".new";
    int r = u::write_file(tmp, blob, false, 0600);
    if (r == 0) r = sys_rename(tmp.c_str(), vp.file.c_str());
    if (r == 0 && u::is_root() && uid != 0) {
        kpasswd_t pw;
        if (sys_getpwuid(uid, &pw) == 0) sys_chown(vp.file.c_str(), (int)pw.uid, (int)pw.gid);
    }
    if (r < 0) {
        u::err("vault: falha ao gravar o cofre: %s (o conteudo continua aberto em %s)\n", u::strerr(r).c_str(), vp.mount.c_str());
        return 1;
    }
    if (unmount) {
        sys_umount(vp.mount.c_str());
        sys_keyring_clear_uid((int)uid, "vault");
        sys_audit("vault.lock", u::fmt("uid=%u files=%zu", uid, entries.size()).c_str());
    }
    if (!quiet) u::out("vault: cofre %s (%zu itens, %s cifrados)\n", unmount ? u::tr("trancado") : "salvo", entries.size(), u::human_size(blob.size()).c_str());
    return 0;
}

}  // namespace

int vault_lock_user(uint32_t uid, bool quiet) {
    VaultPaths vp = vault_paths(uid);
    if (!is_mounted(vp.mount)) return 0;
    return vault_save(uid, true, quiet);
}

void vault_lock_all_for_shutdown() {
    mount_info_t mi[32];
    int n = sys_getmounts(mi, 32);
    for (int i = 0; i < n; i++) {
        std::string p = mi[i].path;
        if (!u::starts_with(p, "/home/") || !u::ends_with(p, "/Vault")) continue;
        std::string user = p.substr(6, p.size() - 6 - 6);
        long uid = u::user_uid(user);
        if (uid >= 0) vault_lock_user((uint32_t)uid, true);
    }
}

int cmd_vault(int argc, char **argv) {
    std::string sub = argc > 1 ? argv[1] : "status";
    uint32_t uid = sys_getuid();
    VaultPaths vp = vault_paths(uid);
    if (sub == "init") {
        if (u::exists(vp.file)) {
            u::err("vault: ja existe um cofre em %s\n", vp.file.c_str());
            return 1;
        }
        std::string a = u::read_password("Nova senha do cofre (min. 8): ");
        std::string b = u::read_password("Repita: ");
        if (a != b || a.size() < 8) {
            u::err("vault: senhas diferentes ou curtas demais\n");
            return 1;
        }
        uint8_t salt[16], key[32];
        sys_getrandom(salt, 16);
        uint32_t iters = vault_iterations();
        u::out("vault: derivando chave (%u iteracoes PBKDF2)...\n", iters);
        if (!derive_key(a, salt, iters, key)) {
            u::err("vault: chave do aparelho indisponivel\n");
            return 1;
        }
        secure_zero(&a[0], a.size());
        secure_zero(&b[0], b.size());
        std::string blob = seal(spi::archive_pack({}), key, salt, iters);
        secure_zero(key, sizeof key);
        int r = u::write_file(vp.file, blob, false, 0600);
        if (r < 0) {
            u::err("vault: %s\n", u::strerr(r).c_str());
            return 1;
        }
        sys_audit("vault.init", "");
        u::out("vault: cofre criado. Abra com 'vault unlock'; os arquivos ficam em %s\n", vp.mount.c_str());
        return 0;
    }
    if (sub == "unlock" || sub == "open") {
        if (is_mounted(vp.mount)) {
            u::out("vault: o cofre ja esta aberto em %s\n", vp.mount.c_str());
            return 0;
        }
        std::string blob;
        if (u::read_file(vp.file, blob) < 0) {
            u::err("vault: nenhum cofre. Crie com 'vault init'\n");
            return 1;
        }
        uint8_t salt[16], key[32];
        uint32_t iters;
        if (!parse_header(blob, salt, iters)) {
            u::err("vault: arquivo do cofre corrompido\n");
            return 1;
        }
        std::string pass = u::read_password("Senha do cofre: ");
        bool ok = derive_key(pass, salt, iters, key);
        secure_zero(&pass[0], pass.size());
        std::string plain;
        if (!ok || !unseal(blob, key, plain)) {
            secure_zero(key, sizeof key);
            sys_audit("vault.fail", "");
            sys_sleep_ms(1500);
            u::err("vault: senha incorreta, aparelho diferente ou cofre adulterado\n");
            return 1;
        }
        std::vector<spi::Entry> entries;
        std::string err;
        if (!spi::archive_unpack(plain, entries, err)) {
            u::err("vault: %s\n", err.c_str());
            return 1;
        }
        if (!u::is_dir(vp.mount)) sys_mkdir(vp.mount.c_str(), 0700);
        int r = sys_mount("tmpfs", vp.mount.c_str(), "vault");
        if (r < 0) {
            u::err("vault: nao foi possivel montar %s: %s\n", vp.mount.c_str(), u::strerr(r).c_str());
            return 1;
        }
        for (auto &e : entries) {
            std::string p = u::join(vp.mount, e.path);
            if (e.type == 'd') sys_mkdir(p.c_str(), e.mode & 0777);
            else u::write_file(p, e.data, false, e.mode & 0777);
            secure_zero(&e.data[0], e.data.size());
        }
        secure_zero(&plain[0], plain.size());
        keyring_store(key, salt, iters);
        secure_zero(key, sizeof key);
        sys_audit("vault.unlock", u::fmt("files=%zu", entries.size()).c_str());
        u::out("vault: cofre aberto em " C_BOLD "%s" C_RESET " (somente na RAM). Tranque com 'vault lock'.\n", vp.mount.c_str());
        return 0;
    }
    if (sub == "lock" || sub == "close") return vault_save(uid, true, false);
    if (sub == "save") return vault_save(uid, false, false);
    if (sub == "passwd") {
        uint8_t key[32], salt[16];
        uint32_t iters;
        if (!is_mounted(vp.mount) || !keyring_load(uid, key, salt, iters)) {
            u::err("vault: abra o cofre antes (vault unlock)\n");
            return 1;
        }
        std::string a = u::read_password("Nova senha do cofre (min. 8): ");
        std::string b = u::read_password("Repita: ");
        if (a != b || a.size() < 8) {
            u::err("vault: senhas diferentes ou curtas demais\n");
            return 1;
        }
        sys_getrandom(salt, 16);
        iters = vault_iterations();
        if (!derive_key(a, salt, iters, key)) return 1;
        secure_zero(&a[0], a.size());
        keyring_store(key, salt, iters);
        secure_zero(key, sizeof key);
        sys_audit("vault.passwd", "");
        return vault_save(uid, false, false);
    }
    if (sub == "status") {
        bool has = u::exists(vp.file), open = is_mounted(vp.mount);
        u::out("cofre:   %s\n", has ? vp.file.c_str() : u::tr("(nenhum - crie com 'vault init')"));
        u::out("estado:  %s\n", open ? u::tr(C_YELLOW "ABERTO" C_RESET " em ~/Vault (RAM)") : C_GREEN "trancado" C_RESET);
        u::out("cifra:   ChaCha20-Poly1305, chave PBKDF2-SHA256 + chave do aparelho (Keystore)\n");
        return 0;
    }
    u::err("uso: vault [init|unlock|lock|save|passwd|status]\n");
    return 2;
}

// ======================= firewall =======================

namespace {
struct Rules {
    bool allow_default = false, https_only = true, p2p = true;  // p2p: torrent (always direct), off with "p2p no"
    std::vector<std::string> allow, deny;
};

Rules load_rules() {
    Rules r;
    std::string data;
    u::read_file("/etc/firewall.rules", data);
    for (auto &ln : u::split(data, '\n')) {
        auto w = u::split_ws(ln);
        if (w.size() < 2 || w[0][0] == '#') continue;
        if (w[0] == "default") r.allow_default = w[1] == "allow";
        else if (w[0] == "https-only") r.https_only = w[1] != "no";
        else if (w[0] == "p2p") r.p2p = w[1] != "no";
        else if (w[0] == "allow") r.allow.push_back(w[1]);
        else if (w[0] == "deny") r.deny.push_back(w[1]);
    }
    return r;
}

int save_rules(const Rules &r) {
    std::string s = "# Shield OS - firewall de saida (editado pelo comando 'fw')\n"
                    "# default allow|deny, https-only yes|no, p2p yes|no, allow <host>, deny <host> (aceita *.dominio)\n";
    s += std::string("default ") + (r.allow_default ? "allow" : "deny") + "\n";
    s += std::string("https-only ") + (r.https_only ? "yes" : "no") + "\n";
    if (!r.p2p) s += "p2p no\n";
    for (auto &h : r.allow) s += "allow " + h + "\n";
    for (auto &h : r.deny) s += "deny " + h + "\n";
    return u::write_file("/etc/firewall.rules", s, false, 0644);
}

bool valid_host(const std::string &h) {
    if (h.empty() || h.size() > 253) return false;
    for (char c : h)
        if (!(isalnum((unsigned char)c) || c == '.' || c == '-' || c == '*')) return false;
    return true;
}
}  // namespace

int cmd_fw(int argc, char **argv) {
    sys_umask(022);  // system files must be readable by everyone
    std::string sub = argc > 1 ? argv[1] : "status";
    Rules r = load_rules();
    if (sub == "status" || sub == "list") {
        u::out("Firewall de saida: politica padrao " C_BOLD "%s" C_RESET ", somente HTTPS: %s\n",
               r.allow_default ? u::tr(C_YELLOW "LIBERAR") : C_GREEN "BLOQUEAR", r.https_only ? u::tr("sim") : "nao");
        u::out(u::tr("Torrent (sempre direto): %s\n"), r.p2p ? u::tr("permitido") : u::tr("proibido"));
        u::out("Liberados:  %s\n", r.allow.empty() ? u::tr("(nenhum)") : "");
        for (auto &h : r.allow) u::out("  + %s\n", h.c_str());
        if (!r.deny.empty()) u::out("Bloqueados:\n");
        for (auto &h : r.deny) u::out("  - %s\n", h.c_str());
        return 0;
    }
    if (sub == "check") {
        u::out("politica=%s https-only=%s regras=%zu\n", r.allow_default ? "allow" : "deny", r.https_only ? "yes" : "no",
               r.allow.size() + r.deny.size());
        return 0;
    }
    if (!u::is_root()) {
        u::err("fw: precisa ser root (tente: sudo fw %s)\n", sub.c_str());
        return 1;
    }
    std::string arg = argc > 2 ? u::lower(argv[2]) : "";
    if ((sub == "allow" || sub == "deny" || sub == "remove") && !valid_host(arg)) {
        u::err("fw: host invalido\n");
        return 2;
    }
    auto drop = [&](std::vector<std::string> &v) { v.erase(std::remove(v.begin(), v.end(), arg), v.end()); };
    if (sub == "allow") { drop(r.deny); drop(r.allow); r.allow.push_back(arg); }
    else if (sub == "deny") { drop(r.allow); drop(r.deny); r.deny.push_back(arg); }
    else if (sub == "remove") { drop(r.allow); drop(r.deny); }
    else if (sub == "default" && (arg == "allow" || arg == "deny")) r.allow_default = arg == "allow";
    else if (sub == "https-only" && (arg == "on" || arg == "off")) r.https_only = arg == "on";
    else if (sub == "p2p" && (arg == "on" || arg == "off")) r.p2p = arg == "on";
    else {
        u::err("uso: fw [status|allow HOST|deny HOST|remove HOST|default allow|deny|https-only on|off|p2p on|off]\n");
        return 2;
    }
    int e = save_rules(r);
    if (e < 0) {
        u::err("fw: %s\n", u::strerr(e).c_str());
        return 1;
    }
    sys_audit("fw.change", (sub + " " + arg).c_str());
    u::out("fw: regras atualizadas\n");
    return 0;
}

// ======================= audit =======================

int cmd_audit(int argc, char **argv) {
    u::Args a(argc, argv, "n");
    bool summary = false;
    for (int i = 1; i < argc; i++)
        if (!strcmp(argv[i], "--summary")) summary = true;
    std::string data;
    int r = u::read_file("/var/log/audit.log", data);
    if (r < 0) {
        u::err("audit: %s (o log e legivel apenas pelo root: sudo audit)\n", u::strerr(r).c_str());
        return 1;
    }
    auto lines = u::split(data, '\n');
    if (summary) {
        long denies = 0, fails = 0;
        for (auto &l : lines) {
            if (l.find(".deny") != std::string::npos || l.find(".reject") != std::string::npos) denies++;
            if (l.find(".fail") != std::string::npos) fails++;
        }
        u::out("auditd: %zu eventos registrados, %ld bloqueios, %ld falhas de autenticacao\n", lines.size(), denies, fails);
        return 0;
    }
    std::string filter;
    for (auto &p : a.pos)
        if (p != "--summary") filter = p;
    size_t n = a.has('n') ? (size_t)atol(a.val('n').c_str()) : 30;
    std::vector<std::string> sel;
    for (auto &l : lines)
        if (filter.empty() || l.find(filter) != std::string::npos) sel.push_back(l);
    size_t start = sel.size() > n ? sel.size() - n : 0;
    for (size_t i = start; i < sel.size(); i++) {
        const std::string &l = sel[i];
        const char *color = (l.find(".deny") != std::string::npos || l.find(".fail") != std::string::npos ||
                             l.find(".reject") != std::string::npos) ? C_RED : "";
        u::out("%s%s" C_RESET "\n", color, l.c_str());
    }
    return 0;
}

// ======================= package permissions =======================

int cmd_perms(int argc, char **argv) {
    sys_umask(022);  // system files must be readable by everyone
    std::string sub = argc > 1 ? argv[1] : "list";
    if (sub == "list") {
        std::vector<kdirent_t> ents;
        u::list_dir("/var/lib/spi/installed", ents);
        u::out("%-18s %-28s %s\n", u::tr("PACOTE"), "PEDIDAS", u::tr("CONCEDIDAS"));
        for (auto &e : ents) {
            std::string n = e.name;
            if (!u::ends_with(n, ".manifest")) continue;
            n = n.substr(0, n.size() - 9);
            std::string raw, granted, err;
            spi::Manifest m;
            u::read_file("/var/lib/spi/installed/" + n + ".manifest", raw);
            spi::Manifest::parse(raw, m, err);
            u::read_file("/etc/spi/perms/" + n, granted);
            std::string g;
            for (auto &p : u::split_ws(granted)) g += p + " ";
            u::out("%-18s %-28s %s\n", n.c_str(), m.get("permissions", "-").c_str(), g.empty() ? "-" : g.c_str());
        }
        u::out("\nPermissoes: net, location, sensors, vibrator, files, commands. Programas fora de pacotes usam as do usuario.\n");
        return 0;
    }
    if ((sub == "grant" || sub == "revoke") && argc >= 4) {
        if (!u::is_root()) {
            u::err("perms: precisa ser root (tente: sudo perms %s ...)\n", sub.c_str());
            return 1;
        }
        std::string pkg = argv[2], perm = argv[3];
        if (!spi::valid_pkg_name(pkg) || !u::exists("/var/lib/spi/installed/" + pkg + ".manifest")) {
            u::err("perms: pacote '%s' nao esta instalado\n", pkg.c_str());
            return 1;
        }
        if (!spi::valid_perm(perm)) {
            u::err("perms: permissao desconhecida '%s'\n", perm.c_str());
            return 2;
        }
        std::string granted;
        u::read_file("/etc/spi/perms/" + pkg, granted);
        auto list = u::split_ws(granted);
        list.erase(std::remove(list.begin(), list.end(), perm), list.end());
        if (sub == "grant") {
            std::string raw, err;
            spi::Manifest m;
            u::read_file("/var/lib/spi/installed/" + pkg + ".manifest", raw);
            spi::Manifest::parse(raw, m, err);
            auto req = m.list("permissions");
            if (std::find(req.begin(), req.end(), perm) == req.end())
                u::err("perms: aviso: %s nao pediu a permissao '%s'\n", pkg.c_str(), perm.c_str());
            list.push_back(perm);
        }
        std::string s;
        for (auto &p : list) s += p + "\n";
        int r = u::write_file("/etc/spi/perms/" + pkg, s, false, 0644);
        if (r < 0) {
            u::err("perms: %s\n", u::strerr(r).c_str());
            return 1;
        }
        sys_audit(("perms." + sub).c_str(), ("pkg=" + pkg + " perm=" + perm).c_str());
        u::out("perms: %s %s '%s'\n", pkg.c_str(), sub == "grant" ? u::tr("recebeu") : "perdeu", perm.c_str());
        return 0;
    }
    u::err("uso: perms [list | grant PACOTE PERMISSAO | revoke PACOTE PERMISSAO]\n");
    return 2;
}

// ======================= privacy =======================

int cmd_privacy(int argc, char **argv) {
    sys_umask(022);  // system files must be readable by everyone
    const char *keys[] = {"location", "camera", "microphone", "sensors", "net", "vibrator", nullptr};
    if (argc < 3) {
        std::string st;
        u::read_file("/sys/kernel/privacy", st);
        u::out(C_BOLD "Interruptores de privacidade" C_RESET " (valem para todos os programas)\n");
        for (auto &ln : u::split(st, '\n')) {
            size_t eq = ln.find('=');
            if (eq == std::string::npos) continue;
            bool on = ln.substr(eq + 1) == "on";
            u::out("  %-10s %s\n", ln.substr(0, eq).c_str(), on ? u::tr(C_YELLOW "LIGADO" C_RESET) : C_GREEN "desligado" C_RESET);
        }
        u::out("\nUso: sudo privacy <location|camera|microphone|sensors|net|vibrator> <on|off>\n");
        return 0;
    }
    if (!u::is_root()) {
        u::err("privacy: precisa ser root\n");
        return 1;
    }
    std::string key = argv[1], val = argv[2];
    bool known = false;
    for (int i = 0; keys[i]; i++)
        if (key == keys[i]) known = true;
    if (!known || (val != "on" && val != "off")) {
        u::err("uso: privacy <location|camera|microphone|sensors|net|vibrator> <on|off>\n");
        return 2;
    }
    std::string cur;
    u::read_file("/sys/kernel/privacy", cur);
    std::string out = "# Shield OS - interruptores de privacidade (on/off)\n";
    for (auto &ln : u::split(cur, '\n')) {
        size_t eq = ln.find('=');
        if (eq == std::string::npos) continue;
        out += ln.substr(0, eq) == key ? key + "=" + val + "\n" : ln + "\n";
    }
    int r = u::write_file("/etc/shield/privacy.conf", out, false, 0644);
    if (r < 0) {
        u::err("privacy: %s\n", u::strerr(r).c_str());
        return 1;
    }
    sys_audit("privacy.change", (key + "=" + val).c_str());
    u::out("privacy: %s agora esta %s\n", key.c_str(), val == "on" ? u::tr("LIGADO") : "desligado");
    return 0;
}

// ======================= network =======================

int cmd_fetch(int argc, char **argv) {
    u::Args a(argc, argv, "o");
    if (a.pos.empty()) {
        u::err("uso: fetch URL [-o arquivo]\n");
        return 2;
    }
    char *data = nullptr;
    size_t len = 0;
    int r = sys_net_fetch(a.pos[0].c_str(), &data, &len);
    if (r < 0) {
        u::err("fetch: %s: %s\n", a.pos[0].c_str(), u::strerr(r).c_str());
        if (r == -EHOSTUNREACH) u::err("dica: libere o host com 'sudo fw allow <host>'\n");
        return 1;
    }
    std::string body(data ? data : "", len);
    free(data);
    if (a.has('o')) {
        r = u::write_file(a.val('o'), body);
        if (r < 0) {
            u::err("fetch: %s\n", u::strerr(r).c_str());
            return 1;
        }
        u::out("fetch: %s salvos em %s\n", u::human_size(len).c_str(), a.val('o').c_str());
    } else {
        u::write_str(1, body);
        if (!body.empty() && body.back() != '\n') u::write_str(1, "\n");
    }
    return 0;
}

// ======================= hardware =======================

int cmd_battery(int, char **) {
    std::string cap, st, temp;
    if (u::read_file("/sys/class/power_supply/battery/capacity", cap) < 0) {
        u::err("battery: informacao indisponivel\n");
        return 1;
    }
    u::read_file("/sys/class/power_supply/battery/status", st);
    u::read_file("/sys/class/power_supply/battery/temp", temp);
    int pct = atoi(cap.c_str());
    std::string bar;
    for (int i = 0; i < 20; i++) bar += i < pct / 5 ? "█" : "░";
    const char *color = pct > 50 ? C_GREEN : pct > 20 ? C_YELLOW : C_RED;
    std::string s = u::trim(st);
    const char *pt = s == "Charging" ? "carregando" : s == "Full" ? "cheia" : "descarregando";
    u::out("Bateria: %s%s" C_RESET " %d%%  (%s, %s C)\n", color, bar.c_str(), pct, pt, u::trim(temp).c_str());
    return 0;
}

int cmd_vibrate(int argc, char **argv) {
    std::string ms = argc > 1 ? argv[1] : "300";
    int r = u::write_file("/dev/vibrator", ms);
    if (r < 0) {
        u::err("vibrate: %s\n", u::strerr(r).c_str());
        return 1;
    }
    return 0;
}

int cmd_location(int, char **) {
    std::string d;
    int r = u::read_file("/dev/location", d);
    if (r < 0) {
        u::err("location: %s\n", u::strerr(r).c_str());
        if (r == -EACCES) u::err("A localizacao vem desligada por privacidade. Para ligar: sudo privacy location on\n");
        return 1;
    }
    auto f = u::split_ws(d);
    if (f.size() >= 3) u::out("latitude %s, longitude %s (precisao %s m)\n", f[0].c_str(), f[1].c_str(), f[2].c_str());
    else u::out("%s", d.c_str());
    return 0;
}

int cmd_sensors(int, char **) {
    const char *names[][2] = {{"accel", "acelerometro"}, {"gyro", "giroscopio"}, {"light", "luz"}, {"magnetic", "magnetometro"}};
    for (auto &n : names) {
        std::string d;
        int r = u::read_file(std::string("/dev/sensors/") + n[0], d);
        u::out("%-14s %s\n", n[1], r < 0 ? (C_GRAY + u::strerr(r) + C_RESET).c_str() : u::trim(d).c_str());
    }
    return 0;
}
