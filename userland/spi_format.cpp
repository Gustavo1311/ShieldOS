// Shield OS - implementation of the .spi format and the SAR archive.
#include "spi_format.h"
#include <cstring>
#include <cstdlib>
#include <cctype>

extern "C" {
#include "shield/crypto.h"
}

namespace spi {

const char *kValidPerms[] = {"net", "location", "sensors", "vibrator", "files", "commands", nullptr};

bool valid_perm(const std::string &p) {
    for (int i = 0; kValidPerms[i]; i++)
        if (p == kValidPerms[i]) return true;
    return false;
}

static void put_u16(std::string &s, uint16_t v) {
    s += (char)(v & 0xff);
    s += (char)(v >> 8);
}
static void put_u32(std::string &s, uint32_t v) {
    for (int i = 0; i < 4; i++) s += (char)((v >> (8 * i)) & 0xff);
}
static void put_u64(std::string &s, uint64_t v) {
    for (int i = 0; i < 8; i++) s += (char)((v >> (8 * i)) & 0xff);
}

struct Reader {
    const std::string &b;
    size_t pos = 0;
    bool ok = true;
    explicit Reader(const std::string &s) : b(s) {}
    bool need(size_t n) {
        if (!ok || b.size() - pos < n || pos > b.size()) ok = false;
        return ok;
    }
    uint64_t le(int bytes) {
        if (!need((size_t)bytes)) return 0;
        uint64_t v = 0;
        for (int i = 0; i < bytes; i++) v |= (uint64_t)(uint8_t)b[pos + (size_t)i] << (8 * i);
        pos += (size_t)bytes;
        return v;
    }
    std::string take(uint64_t n) {
        if (n > b.size() || !need((size_t)n)) return "";
        std::string s = b.substr(pos, (size_t)n);
        pos += (size_t)n;
        return s;
    }
};

std::string archive_pack(const std::vector<Entry> &entries) {
    std::string s = "SAR1";
    put_u32(s, (uint32_t)entries.size());
    for (auto &e : entries) {
        s += e.type;
        put_u32(s, e.mode);
        put_u16(s, (uint16_t)e.path.size());
        s += e.path;
        put_u64(s, e.type == 'f' ? e.data.size() : 0);
        if (e.type == 'f') s += e.data;
    }
    return s;
}

bool archive_unpack(const std::string &blob, std::vector<Entry> &out, std::string &err) {
    Reader r(blob);
    out.clear();
    if (r.take(4) != "SAR1") {
        err = "arquivo SAR invalido";
        return false;
    }
    uint32_t n = (uint32_t)r.le(4);
    if (n > 100000) {
        err = "arquivo SAR com entradas demais";
        return false;
    }
    for (uint32_t i = 0; i < n && r.ok; i++) {
        Entry e;
        std::string t = r.take(1);
        if (t.empty()) break;
        e.type = t[0];
        e.mode = (uint32_t)r.le(4);
        e.path = r.take(r.le(2));
        uint64_t len = r.le(8);
        e.data = r.take(len);
        if (!r.ok) break;
        if ((e.type != 'f' && e.type != 'd') || !safe_rel_path(e.path)) {
            err = "entrada invalida no arquivo: " + e.path;
            return false;
        }
        out.push_back(e);
    }
    if (!r.ok) {
        err = "arquivo SAR truncado";
        return false;
    }
    return true;
}

static std::string trim(const std::string &s) {
    size_t a = s.find_first_not_of(" \t\r\n");
    if (a == std::string::npos) return "";
    size_t b = s.find_last_not_of(" \t\r\n");
    return s.substr(a, b - a + 1);
}

std::string Manifest::get(const std::string &k, const std::string &def) const {
    for (auto &kv : items)
        if (kv.first == k) return kv.second;
    return def;
}

std::vector<std::string> Manifest::list(const std::string &k) const {
    std::vector<std::string> v;
    std::string s = get(k), cur;
    for (char c : s + ",") {
        if (c == ',' || c == ' ') {
            if (!cur.empty()) v.push_back(cur);
            cur.clear();
        } else {
            cur += c;
        }
    }
    return v;
}

bool Manifest::parse(const std::string &text, Manifest &m, std::string &err) {
    m.items.clear();
    size_t start = 0;
    while (start <= text.size()) {
        size_t nl = text.find('\n', start);
        std::string ln = trim(text.substr(start, nl == std::string::npos ? std::string::npos : nl - start));
        start = nl == std::string::npos ? text.size() + 1 : nl + 1;
        if (ln.empty() || ln[0] == '#') continue;
        size_t eq = ln.find('=');
        if (eq == std::string::npos) {
            err = "linha invalida no manifesto: " + ln;
            return false;
        }
        m.items.push_back({trim(ln.substr(0, eq)), trim(ln.substr(eq + 1))});
    }
    if (m.get("name").empty() || m.get("version").empty()) {
        err = "manifesto precisa de 'name' e 'version'";
        return false;
    }
    if (!valid_pkg_name(m.get("name"))) {
        err = "nome de pacote invalido: " + m.get("name");
        return false;
    }
    for (auto &p : m.list("permissions"))
        if (!valid_perm(p)) {
            err = "permissao desconhecida no manifesto: " + p;
            return false;
        }
    return true;
}

static const size_t kTrailer = 32 + 32 + 64;

std::string build(const std::string &manifest_raw, const std::string &payload, const uint8_t *sk64) {
    std::string s = "SPI1";
    put_u16(s, 1);
    put_u16(s, sk64 ? 1 : 0);
    put_u32(s, (uint32_t)manifest_raw.size());
    s += manifest_raw;
    put_u64(s, payload.size());
    s += payload;
    uint8_t d[32], sig[64];
    sha256(s.data(), s.size(), d);
    s.append((const char *)d, 32);
    if (sk64) {
        ed25519_sign(sig, d, 32, sk64);
        s.append((const char *)sk64 + 32, 32);
        s.append((const char *)sig, 64);
    } else {
        s.append(96, '\0');
    }
    return s;
}

bool parse(const std::string &blob, Package &pkg, std::string &err) {
    if (blob.size() < 4 + 2 + 2 + 4 + 8 + kTrailer || blob.compare(0, 4, "SPI1") != 0) {
        err = "nao e um pacote .spi valido";
        return false;
    }
    Reader r(blob);
    r.take(4);
    uint16_t ver = (uint16_t)r.le(2);
    uint16_t flags = (uint16_t)r.le(2);
    if (ver != 1) {
        err = "versao de formato .spi nao suportada";
        return false;
    }
    uint32_t mlen = (uint32_t)r.le(4);
    pkg.manifest_raw = r.take(mlen);
    uint64_t plen = r.le(8);
    pkg.payload = r.take(plen);
    if (!r.ok || blob.size() - r.pos != kTrailer) {
        err = "pacote truncado ou corrompido";
        return false;
    }
    size_t body = r.pos;
    uint8_t d[32];
    sha256(blob.data(), body, d);
    memcpy(pkg.digest, blob.data() + body, 32);
    memcpy(pkg.pubkey, blob.data() + body + 32, 32);
    memcpy(pkg.sig, blob.data() + body + 64, 64);
    if (!ct_equal(d, pkg.digest, 32)) {
        err = "hash SHA-256 nao confere (pacote corrompido ou adulterado)";
        return false;
    }
    pkg.is_signed = (flags & 1) != 0;
    if (pkg.is_signed && ed25519_verify(pkg.sig, pkg.digest, 32, pkg.pubkey) != 0) {
        err = "assinatura Ed25519 invalida";
        return false;
    }
    if (!Manifest::parse(pkg.manifest_raw, pkg.manifest, err)) return false;
    return true;
}

bool valid_pkg_name(const std::string &n) {
    if (n.empty() || n.size() > 63) return false;
    if (!(n[0] >= 'a' && n[0] <= 'z') && !(n[0] >= '0' && n[0] <= '9')) return false;
    for (char c : n)
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '.' || c == '_')) return false;
    return true;
}

bool safe_rel_path(const std::string &p) {
    if (p.empty() || p[0] == '/' || p.size() > 900) return false;
    size_t start = 0;
    while (start <= p.size()) {
        size_t sl = p.find('/', start);
        std::string part = p.substr(start, sl == std::string::npos ? std::string::npos : sl - start);
        if (part.empty() || part == "." || part == "..") return false;
        for (char c : part)
            if ((unsigned char)c < 0x20 || c == '\\') return false;
        if (sl == std::string::npos) break;
        start = sl + 1;
    }
    return true;
}

int version_compare(const std::string &a, const std::string &b) {
    size_t i = 0, j = 0;
    while (i < a.size() || j < b.size()) {
        long x = 0, y = 0;
        while (i < a.size() && a[i] != '.') {
            if (isdigit((unsigned char)a[i])) x = x * 10 + (a[i] - '0');
            i++;
        }
        while (j < b.size() && b[j] != '.') {
            if (isdigit((unsigned char)b[j])) y = y * 10 + (b[j] - '0');
            j++;
        }
        if (x != y) return x < y ? -1 : 1;
        i++;
        j++;
    }
    return 0;
}

std::string to_hex(const uint8_t *b, size_t n) {
    static const char *hx = "0123456789abcdef";
    std::string s;
    for (size_t i = 0; i < n; i++) {
        s += hx[b[i] >> 4];
        s += hx[b[i] & 15];
    }
    return s;
}

bool from_hex(const std::string &h, uint8_t *out, size_t n) {
    if (h.size() < n * 2) return false;
    for (size_t i = 0; i < n; i++) {
        auto v = [](char c) -> int {
            if (c >= '0' && c <= '9') return c - '0';
            if (c >= 'a' && c <= 'f') return c - 'a' + 10;
            if (c >= 'A' && c <= 'F') return c - 'A' + 10;
            return -1;
        };
        int a = v(h[2 * i]), b = v(h[2 * i + 1]);
        if (a < 0 || b < 0) return false;
        out[i] = (uint8_t)(a * 16 + b);
    }
    return true;
}

std::string encode_secret_key(const uint8_t sk[64]) {
    return "SHIELD-SPI-SECRET-KEY-V1\n" + to_hex(sk, 64) + "\n";
}

bool decode_secret_key(const std::string &text, uint8_t sk[64]) {
    size_t nl = text.find('\n');
    if (text.compare(0, 24, "SHIELD-SPI-SECRET-KEY-V1") != 0 || nl == std::string::npos) return false;
    if (!from_hex(trim(text.substr(nl + 1)), sk, 64)) return false;
    uint8_t pk[32], chk[64];
    ed25519_keypair(pk, chk, sk);
    bool ok = memcmp(pk, sk + 32, 32) == 0;
    secure_zero(chk, sizeof chk);
    return ok;
}

std::string encode_public_key(const uint8_t pk[32], const std::string &name) {
    return to_hex(pk, 32) + "  " + name + "\n";
}

bool decode_public_key(const std::string &text, uint8_t pk[32]) {
    std::string t = trim(text);
    return t.size() >= 64 && from_hex(t.substr(0, 64), pk, 32);
}

}  // namespace spi
