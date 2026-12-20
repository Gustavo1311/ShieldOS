// Shield OS - torrent: downloads (and shares) files with BitTorrent, always direct, never through Tor.
//
// What it understands: .torrent files and magnet links (the data of the torrent asked to the peers, BEP 9 and 10),
// trackers by HTTP, HTTPS and UDP (BEP 3, 15 and 23), the DHT only to find peers (BEP 5, read-only, BEP 43), and
// peers given by hand. Every piece is checked by its SHA-1 before it is kept; what was already downloaded is
// checked again when it starts, so a download goes on where it stopped.
// Véu starts it in the background and reads its state from the file given with --status.
// The other participants see the IP of the phone: the firewall can turn it off ("p2p no").
#include "ulib.h"
#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <set>

extern "C" {
#include "shield/crypto.h"
}

namespace {

// ---------------- bencode ----------------

struct BVal {
    enum Kind { INT, STR, LIST, DICT } kind = STR;
    long long i = 0;
    std::string s;
    std::vector<BVal> list;
    std::vector<std::pair<std::string, BVal>> dict;
    size_t from = 0, to = 0;  // where it was in the text (the info dictionary is hashed as it came)

    const BVal *get(const std::string &k) const {
        if (kind != DICT) return nullptr;
        for (auto &kv : dict)
            if (kv.first == k) return &kv.second;
        return nullptr;
    }
    std::string str(const std::string &k) const {
        auto v = get(k);
        return v && v->kind == STR ? v->s : "";
    }
    long long num(const std::string &k, long long def = -1) const {
        auto v = get(k);
        return v && v->kind == INT ? v->i : def;
    }
};

bool bdecode(const std::string &t, size_t &p, BVal &v, int depth = 0) {
    if (p >= t.size() || depth > 40) return false;
    v.from = p;
    char c = t[p];
    if (c == 'i') {
        size_t e = t.find('e', p);
        if (e == std::string::npos || e == p + 1 || e - p > 21) return false;
        std::string n = t.substr(p + 1, e - p - 1);
        for (size_t k = 0; k < n.size(); k++)
            if (!(isdigit((unsigned char)n[k]) || (k == 0 && n[k] == '-'))) return false;
        v.kind = BVal::INT;
        v.i = atoll(n.c_str());
        p = e + 1;
    } else if (isdigit((unsigned char)c)) {
        size_t colon = t.find(':', p);
        if (colon == std::string::npos || colon - p > 9) return false;
        size_t n = (size_t)atoll(t.substr(p, colon - p).c_str());
        if (colon + 1 + n > t.size()) return false;
        v.kind = BVal::STR;
        v.s = t.substr(colon + 1, n);
        p = colon + 1 + n;
    } else if (c == 'l' || c == 'd') {
        v.kind = c == 'l' ? BVal::LIST : BVal::DICT;
        p++;
        while (p < t.size() && t[p] != 'e') {
            if (v.kind == BVal::LIST) {
                v.list.emplace_back();
                if (!bdecode(t, p, v.list.back(), depth + 1) || v.list.size() > 100000) return false;
            } else {
                BVal key, val;
                if (!bdecode(t, p, key, depth + 1) || key.kind != BVal::STR || !bdecode(t, p, val, depth + 1) || v.dict.size() > 100000) return false;
                v.dict.emplace_back(key.s, std::move(val));
            }
        }
        if (p >= t.size()) return false;
        p++;
    } else {
        return false;
    }
    v.to = p;
    return true;
}

std::string bstr(const std::string &s) { return std::to_string(s.size()) + ":" + s; }
std::string bint(long long n) { return "i" + std::to_string(n) + "e"; }

// ---------------- small helpers ----------------

std::string hex(const uint8_t *p, size_t n) {
    static const char *d = "0123456789abcdef";
    std::string o;
    for (size_t i = 0; i < n; i++) o += d[p[i] >> 4], o += d[p[i] & 15];
    return o;
}

std::string url_escape(const std::string &s) {
    static const char *d = "0123456789ABCDEF";
    std::string o;
    for (unsigned char c : s) {
        if (isalnum(c) || strchr("-_.~", c)) o += (char)c;
        else o += '%', o += d[c >> 4], o += d[c & 15];
    }
    return o;
}

std::string url_unescape(const std::string &s) {
    std::string o;
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] == '%' && i + 2 < s.size() && isxdigit((unsigned char)s[i + 1]) && isxdigit((unsigned char)s[i + 2])) {
            o += (char)strtol(s.substr(i + 1, 2).c_str(), nullptr, 16);
            i += 2;
        } else {
            o += s[i] == '+' ? ' ' : s[i];
        }
    }
    return o;
}

uint32_t be32(const std::string &s, size_t p) {
    return (uint32_t)(uint8_t)s[p] << 24 | (uint32_t)(uint8_t)s[p + 1] << 16 | (uint32_t)(uint8_t)s[p + 2] << 8 | (uint8_t)s[p + 3];
}
std::string put32(uint32_t n) { return std::string{(char)(n >> 24), (char)(n >> 16), (char)(n >> 8), (char)n}; }
std::string put64(uint64_t n) { return put32((uint32_t)(n >> 32)) + put32((uint32_t)n); }
std::string put16(uint16_t n) { return std::string{(char)(n >> 8), (char)n}; }

// peers in 6 bytes (address and port), as trackers and the DHT give them
void compact_peers(const std::string &s, std::vector<std::string> &out) {
    for (size_t p = 0; p + 6 <= s.size(); p += 6) {
        const uint8_t *b = (const uint8_t *)s.data() + p;
        int port = b[4] << 8 | b[5];
        if (port == 0 || b[0] == 0) continue;
        out.push_back(u::fmt("%u.%u.%u.%u:%d", b[0], b[1], b[2], b[3], port));
    }
}

bool split_addr(const std::string &a, std::string &host, int &port) {
    size_t c = a.rfind(':');
    if (c == std::string::npos || c == 0) return false;
    host = a.substr(0, c);
    port = atoi(a.c_str() + c + 1);
    return port > 0 && port < 65536;
}

// a name from the torrent made safe for a folder: no "..", no "/", no control characters
std::string safe_part(std::string s) {
    std::string o;
    for (unsigned char c : s)
        if (c >= 32 && c != '/' && c != '\\' && c != 127) o += (char)c;
    while (!o.empty() && (o[0] == '.' || o[0] == ' ')) o.erase(0, 1);
    if (o.size() > 200) o.resize(200);
    return o.empty() ? "torrent" : o;
}

// ---------------- the torrent ----------------

struct FileEntry {
    std::string path;  // inside the folder of the download
    uint64_t length, offset;
};

struct Meta {
    uint8_t hash[20] = {};
    std::string name, pieces, info;  // info: the dictionary as it came, once known
    uint64_t total = 0;
    uint32_t piece_len = 0, count = 0;
    std::vector<FileEntry> files;
    std::vector<std::string> trackers, peers;

    bool known() const { return !info.empty(); }
    uint32_t length_of(uint32_t i) const { return i + 1 < count ? piece_len : (uint32_t)(total - (uint64_t)piece_len * (count - 1)); }
};

const uint64_t MAX_TOTAL = 1ull << 40;  // 1 TB
const size_t MAX_INFO = 16u << 20;

// the info dictionary, checked against the hash of the torrent
bool parse_info(const std::string &raw, Meta &m, std::string &why) {
    uint8_t h[20];
    sha1(raw.data(), raw.size(), h);
    if (memcmp(h, m.hash, 20) != 0) return why = u::tr("os dados do torrent não conferem"), false;
    size_t p = 0;
    BVal v;
    if (raw.size() > MAX_INFO || !bdecode(raw, p, v) || v.kind != BVal::DICT || p != raw.size()) return why = u::tr("torrent danificado"), false;
    long long pl = v.num("piece length");
    m.pieces = v.str("pieces");
    m.name = safe_part(v.str("name.utf-8").empty() ? v.str("name") : v.str("name.utf-8"));
    if (pl < 16384 || pl > (64 << 20) || m.pieces.empty() || m.pieces.size() % 20) return why = u::tr("torrent danificado"), false;
    m.piece_len = (uint32_t)pl;
    m.files.clear();
    m.total = 0;
    if (auto files = v.get("files")) {
        if (files->kind != BVal::LIST || files->list.empty() || files->list.size() > 20000) return why = u::tr("torrent danificado"), false;
        for (auto &f : files->list) {
            long long len = f.num("length");
            auto path = f.get("path.utf-8") ? f.get("path.utf-8") : f.get("path");
            if (len < 0 || !path || path->kind != BVal::LIST || path->list.empty() || path->list.size() > 30) return why = u::tr("torrent danificado"), false;
            std::string rel;
            for (auto &part : path->list) {
                if (part.kind != BVal::STR) return why = u::tr("torrent danificado"), false;
                rel += (rel.empty() ? "" : "/") + safe_part(part.s);
            }
            m.files.push_back({m.name + "/" + rel, (uint64_t)len, m.total});
            m.total += (uint64_t)len;
            if (m.total > MAX_TOTAL) return why = u::tr("torrent grande demais"), false;
        }
    } else {
        long long len = v.num("length");
        if (len < 0) return why = u::tr("torrent danificado"), false;
        m.files.push_back({m.name, (uint64_t)len, 0});
        m.total = (uint64_t)len;
    }
    if (m.total == 0 || m.total > MAX_TOTAL) return why = u::tr("torrent grande demais"), false;
    m.count = (uint32_t)(m.pieces.size() / 20);
    if ((uint64_t)m.count != (m.total + m.piece_len - 1) / m.piece_len) return why = u::tr("torrent danificado"), false;
    m.info = raw;
    return true;
}

bool parse_torrent(const std::string &text, Meta &m, std::string &why) {
    size_t p = 0;
    BVal v;
    if (!bdecode(text, p, v) || v.kind != BVal::DICT) return why = u::tr("não é um arquivo .torrent"), false;
    auto info = v.get("info");
    if (!info || info->kind != BVal::DICT) return why = u::tr("não é um arquivo .torrent"), false;
    std::string raw = text.substr(info->from, info->to - info->from);
    sha1(raw.data(), raw.size(), m.hash);
    if (!parse_info(raw, m, why)) return false;
    std::string a = v.str("announce");
    if (!a.empty()) m.trackers.push_back(a);
    if (auto list = v.get("announce-list"))
        for (auto &tier : list->list)
            for (auto &t : tier.list)
                if (t.kind == BVal::STR && std::find(m.trackers.begin(), m.trackers.end(), t.s) == m.trackers.end()) m.trackers.push_back(t.s);
    return true;
}

bool base32(const std::string &s, uint8_t out[20]) {
    if (s.size() != 32) return false;
    uint64_t acc = 0;
    int bits = 0;
    size_t o = 0;
    for (char c : s) {
        int v = c >= 'A' && c <= 'Z' ? c - 'A' : c >= 'a' && c <= 'z' ? c - 'a' : c >= '2' && c <= '7' ? c - '2' + 26 : -1;
        if (v < 0) return false;
        acc = acc << 5 | (uint64_t)v;
        bits += 5;
        if (bits >= 8) out[o++] = (uint8_t)(acc >> (bits - 8)), bits -= 8;
    }
    return o == 20;
}

bool parse_magnet(const std::string &uri, Meta &m, std::string &why) {
    if (uri.compare(0, 8, "magnet:?") != 0) return why = u::tr("link magnet inválido"), false;
    bool hash = false;
    for (auto &kv : u::split(uri.substr(8), '&')) {
        size_t eq = kv.find('=');
        if (eq == std::string::npos) continue;
        std::string k = kv.substr(0, eq), v = url_unescape(kv.substr(eq + 1));
        if (k == "xt" && v.compare(0, 9, "urn:btih:") == 0) {
            std::string h = v.substr(9);
            if (h.size() == 40) {
                hash = true;
                for (int i = 0; i < 20; i++) {
                    if (!isxdigit((unsigned char)h[2 * i]) || !isxdigit((unsigned char)h[2 * i + 1])) hash = false;
                    m.hash[i] = (uint8_t)strtol(h.substr(2 * i, 2).c_str(), nullptr, 16);
                }
            } else {
                hash = base32(h, m.hash);
            }
        } else if (k == "dn") {
            m.name = safe_part(v);
        } else if (k == "tr" || k.compare(0, 3, "tr.") == 0) {
            if (m.trackers.size() < 50) m.trackers.push_back(v);
        } else if (k == "x.pe") {
            std::string host;
            int port;
            if (split_addr(v, host, port)) m.peers.push_back(v);
        }
    }
    if (!hash) return why = u::tr("link magnet inválido"), false;
    if (m.name.empty()) m.name = hex(m.hash, 20);
    return true;
}

// ---------------- the files on the disk ----------------

struct Store {
    std::string dir;
    const Meta *m = nullptr;
    std::vector<int> fds;

    ~Store() {
        for (int fd : fds)
            if (fd >= 0) sys_close(fd);
    }
    int open_count = 0;

    // the files are made now, and opened when used: at most 64 at a time
    bool open(std::string &why) {
        for (auto &f : m->files) {
            std::string path = u::join(dir, f.path);
            size_t slash = path.rfind('/');
            if (slash != std::string::npos) u::mkdir_p(path.substr(0, slash));
            int fd = sys_open(path.c_str(), K_O_RDWR | K_O_CREAT, 0644);
            if (fd < 0) return why = u::strerr(fd), false;
            sys_close(fd);
            kstat_t st;
            if (sys_stat(path.c_str(), &st) == 0 && st.size < f.length) sys_truncate(path.c_str(), f.length);
            fds.push_back(-1);
        }
        return true;
    }
    int fd_of(size_t i) {
        if (fds[i] >= 0) return fds[i];
        if (open_count >= 64) {
            for (int &fd : fds)
                if (fd >= 0) sys_close(fd), fd = -1;
            open_count = 0;
        }
        fds[i] = sys_open(u::join(dir, m->files[i].path).c_str(), K_O_RDWR, 0);
        if (fds[i] >= 0) open_count++;
        return fds[i];
    }
    // reads or writes at a place of the whole torrent, across its files
    bool io(uint64_t off, char *buf, size_t n, bool write) {
        for (size_t i = 0; i < m->files.size() && n; i++) {
            auto &f = m->files[i];
            if (off >= f.offset + f.length || f.length == 0) continue;
            uint64_t in = off - f.offset;
            size_t take = (size_t)std::min<uint64_t>(n, f.length - in);
            int fd = fd_of(i);
            if (fd < 0 || sys_lseek(fd, (int64_t)in, 0) < 0) return false;
            ssize_t r = write ? sys_write(fd, buf, take) : sys_read(fd, buf, take);
            if (r != (ssize_t)take) return false;
            off += take, buf += take, n -= take;
        }
        return n == 0;
    }
};

// ---------------- peers ----------------

const uint32_t BLOCK = 16384;
const int PIPELINE = 24;

struct Peer {
    int h = -1;
    std::string addr, in, out;
    bool connecting = true, incoming = false, greeted = false, sent_hello = false;
    bool choked = true, interested_sent = false, peer_interested = false, unchoked_them = false;
    int meta_id = 0;  // their number for ut_metadata
    long long meta_size = 0;
    std::vector<bool> has;
    std::string early_bits;              // the bitfield and the haves that came before the data of the torrent was known
    std::vector<uint32_t> early_haves;
    std::vector<std::pair<uint32_t, uint32_t>> asked;  // piece, offset
    std::vector<std::string> wanted;                   // requests of theirs: piece, offset, length (12 bytes)
    int64_t since = 0, heard = 0;
    uint64_t got = 0;
};

struct Piece {
    std::string data;
    std::vector<uint8_t> state;  // per block: 0 missing, 1 asked, 2 here
    int64_t touched = 0;
};

struct Options {
    std::string source, dir = ".", status;
    long down = 0, up = 0;  // bytes per second, 0 without limit
    int peers = 30, port = 0, max_time = 0;  // max_time: seconds, then it stops (0: never)
    bool seed = false, share = false, dht = true;  // share: sends pieces while it downloads; seed: also after, until stopped
    std::vector<std::string> extra_peers;
};

class Engine {
public:
    Meta m;
    Options o;
    std::string why;

    bool start() {
        sys_getrandom(id, sizeof id);
        memcpy(id, "-SH0100-", 8);
        sys_getrandom(node, sizeof node);
        for (auto &p : m.peers) add_peer(p);
        for (auto &p : o.extra_peers) add_peer(p);
        if ((udp = sys_p2p_udp()) < 0) return why = refused(udp), false;
        listener = sys_p2p_listen(o.port);
        if (listener >= 0) port = sys_p2p_port(listener);
        if (m.known() && !begin()) return false;
        if (!m.known()) state = "metadados";
        write_status();
        return true;
    }

    // until it is done (and, with --seed, until it is stopped)
    int run() {
        int64_t last_status = 0, began = sys_uptime();
        while (!u::interrupted()) {
            int64_t now = sys_uptime();
            if (o.max_time > 0 && now - began > (int64_t)o.max_time * 1000) break;
            if (now - second >= 1000) tick(now);
            if (now - last_status >= 1000) {
                last_status = now;
                write_status();
            }
            if (done() && !o.seed) break;
            wait_once(200);
        }
        if (done()) state = o.seed ? "parado" : "concluido";
        else state = "parado";
        write_status();
        for (auto &p : peers) sys_p2p_close(p->h);
        return done() ? 0 : 1;
    }

    static std::string refused(int r) {
        return r == -EACCES ? u::tr("o torrent está desligado (interruptor da rede ou firewall)") : u::strerr(r);
    }

private:
    uint8_t id[20], node[20];
    int udp = -1, listener = -1, port = 0;
    std::vector<std::unique_ptr<Peer>> peers;
    std::vector<std::string> pool;  // peers to try
    std::set<std::string> tried;
    std::vector<bool> have;
    std::map<uint32_t, Piece> partial;
    Store store;
    uint64_t verified = 0, down_total = 0, up_total = 0;
    long down_left = 0, up_left = 0, down_rate = 0, up_rate = 0, down_count = 0, up_count = 0;
    int64_t second = 0;
    std::string state;
    std::string meta;  // the info dictionary, while it comes from the peers
    std::vector<uint8_t> meta_got;

    // trackers
    struct Tracker {
        std::string url;
        int64_t next = 0;
        int h = -1, fails = 0;
        bool udp = false, sent = false;
        std::string in;
        uint32_t tx = 0;
        uint64_t conn = 0;
        int64_t asked = 0;
    };
    std::vector<Tracker> trackers;

    // DHT: the nodes closest to the torrent, asked for peers
    struct Node {
        std::string addr;
        uint8_t id[20];
        bool asked = false;
    };
    std::vector<Node> nodes;
    std::map<std::string, int64_t> dht_tx;  // transaction -> when
    int dht_asked = 0;
    int64_t dht_next = 0;

    bool done() const { return m.known() && verified == m.total; }

    void add_peer(const std::string &a) {
        if (tried.count(a) || pool.size() > 2000) return;
        std::string host;
        int p;
        if (!split_addr(a, host, p)) return;
        pool.push_back(a);
    }

    // the data of the torrent is known: the files, and what is already on the disk
    bool begin() {
        store.dir = o.dir;
        store.m = &m;
        if (!store.open(why)) return false;
        have.assign(m.count, false);
        std::string buf;
        state = "conferindo";
        write_status();
        for (uint32_t i = 0; i < m.count && !u::interrupted(); i++) {
            buf.resize(m.length_of(i));
            if (!store.io((uint64_t)i * m.piece_len, &buf[0], buf.size(), false)) continue;
            uint8_t h[20];
            sha1(buf.data(), buf.size(), h);
            if (memcmp(h, m.pieces.data() + 20 * i, 20) == 0) have[i] = true, verified += buf.size();
        }
        for (auto &p : peers) {
            p->has.assign(m.count, false);
            apply_bits(*p, p->early_bits);
            for (uint32_t i : p->early_haves)
                if (i < m.count) p->has[i] = true;
            p->early_bits.clear();
            p->early_haves.clear();
            if (!p->greeted || p->h < 0) continue;
            send_bitfield(*p);
            if (!p->interested_sent && wants_from(*p)) {
                p->interested_sent = true;
                queue(*p, put32(1) + std::string(1, 2));
            }
        }
        state = !done() ? "baixando" : o.seed ? "enviando" : "concluido";
        return true;
    }

    // ---------------- once a second ----------------

    void tick(int64_t now) {
        second = now;
        down_rate = down_count, up_rate = up_count;
        down_count = up_count = 0;
        down_left = o.down > 0 ? o.down : -1;
        up_left = o.up > 0 ? o.up : -1;
        if (trackers.empty())
            for (auto &t : m.trackers) {
                Tracker k;
                k.url = t;
                k.udp = t.compare(0, 6, "udp://") == 0;
                if (k.udp || t.compare(0, 7, "http://") == 0 || t.compare(0, 8, "https://") == 0) trackers.push_back(k);
                if (trackers.size() >= 12) break;
            }
        for (auto &t : trackers)
            if (t.h < 0 && !t.sent && now >= t.next) announce(t);
        if (o.dht && now >= dht_next && peers.size() < (size_t)o.peers) dht_start(now);
        dht_more();
        // peers that went quiet, or never answered
        for (auto &p : peers)
            if ((p->connecting && now - p->since > 10000) || (!p->connecting && now - p->heard > 120000)) drop(*p);
        clean();
        connect_more();
        choke_round();
        for (auto &p : peers) {
            if (!p->connecting && p->greeted && now - p->heard > 60000) queue(*p, put32(0));  // keep-alive
            ask(*p);
            serve(*p);
        }
        // blocks asked long ago go back, so another peer can give them
        for (auto &kv : partial)
            if (now - kv.second.touched > 30000)
                for (auto &s : kv.second.state)
                    if (s == 1) s = 0;
    }

    void connect_more() {
        while (peers.size() < (size_t)o.peers && !pool.empty()) {
            std::string a = pool.back(), host;
            pool.pop_back();
            int p;
            if (tried.count(a) || !split_addr(a, host, p)) continue;
            tried.insert(a);
            int h = sys_p2p_tcp(host.c_str(), p);
            if (h < 0) continue;
            auto peer = std::make_unique<Peer>();
            peer->h = h;
            peer->addr = a;
            peer->since = peer->heard = sys_uptime();
            if (m.known()) peer->has.assign(m.count, false);
            hello(*peer);
            peers.push_back(std::move(peer));
        }
    }

    // up to four interested peers get pieces, if sharing is on
    void choke_round() {
        int n = 0;
        for (auto &p : peers) {
            bool want = (o.seed || o.share) && p->peer_interested && n < 4 && m.known();
            if (want) n++;
            if (want != p->unchoked_them && p->greeted) {
                p->unchoked_them = want;
                queue(*p, put32(1) + std::string(1, want ? 1 : 0));
                if (!want) p->wanted.clear();
            }
        }
    }

    // ---------------- the loop ----------------

    void wait_once(int ms) {
        std::vector<int> hs, want, got;
        std::vector<int> kind;  // 0 udp, 1 listener, 2 peer, 3 tracker
        std::vector<size_t> which;
        auto add = [&](int h, int w, int k, size_t i) {
            if (h < 0) return;
            hs.push_back(h), want.push_back(w), kind.push_back(k), which.push_back(i);
        };
        add(udp, 1, 0, 0);
        add(listener, 1, 1, 0);
        for (size_t i = 0; i < peers.size(); i++) add(peers[i]->h, 1 | (peers[i]->connecting || !peers[i]->out.empty() ? 2 : 0), 2, i);
        for (size_t i = 0; i < trackers.size(); i++)
            if (!trackers[i].udp) add(trackers[i].h, trackers[i].sent ? 1 : 3, 3, i);
        got.assign(hs.size(), 0);
        if (sys_p2p_wait(hs.data(), want.data(), got.data(), (int)hs.size(), ms) <= 0) return;
        for (size_t i = 0; i < hs.size(); i++) {
            if (!got[i]) continue;
            if (kind[i] == 0) read_udp();
            else if (kind[i] == 1) accept_peers();
            else if (kind[i] == 2) peer_event(*peers[which[i]], got[i]);
            else tracker_event(trackers[which[i]], got[i]);
        }
        clean();
    }

    void clean() {
        peers.erase(std::remove_if(peers.begin(), peers.end(), [](const std::unique_ptr<Peer> &p) { return p->h < 0; }), peers.end());
    }

    void drop(Peer &p) {
        if (p.h < 0) return;
        sys_p2p_close(p.h);
        p.h = -1;
        for (auto &a : p.asked) {
            auto it = partial.find(a.first);
            if (it != partial.end() && it->second.state[a.second / BLOCK] == 1) it->second.state[a.second / BLOCK] = 0;
        }
        p.asked.clear();
    }

    void accept_peers() {
        char from[64];
        int h;
        while ((h = sys_p2p_accept(listener, from, sizeof from)) >= 0) {
            if (peers.size() >= (size_t)o.peers + 10) {
                sys_p2p_close(h);
                continue;
            }
            auto peer = std::make_unique<Peer>();
            peer->h = h;
            peer->addr = from;
            peer->incoming = true;
            peer->connecting = false;
            peer->since = peer->heard = sys_uptime();
            if (m.known()) peer->has.assign(m.count, false);
            peers.push_back(std::move(peer));
        }
    }

    void queue(Peer &p, const std::string &msg) { p.out += msg; }

    void flush(Peer &p) {
        while (!p.out.empty() && p.h >= 0) {
            int r = sys_p2p_send(p.h, p.out.data(), p.out.size(), nullptr, 0);
            if (r == -EAGAIN) return;
            if (r <= 0) return drop(p);
            p.out.erase(0, (size_t)r);
        }
    }

    void peer_event(Peer &p, int got) {
        if (p.h < 0) return;
        if (p.connecting) {
            if (got & 4 || sys_p2p_error(p.h) < 0) return drop(p);
            if (got & 2) p.connecting = false;
        }
        if (got & 2) flush(p);
        if (got & 1) {
            char buf[65536];
            for (int k = 0; k < 8 && p.h >= 0; k++) {
                int r = sys_p2p_recv(p.h, buf, sizeof buf, nullptr, 0);
                if (r == -EAGAIN) break;
                if (r <= 0) return drop(p);
                p.in.append(buf, (size_t)r);
                p.heard = sys_uptime();
                if (p.in.size() > (4u << 20)) return drop(p);
            }
            parse(p);
        }
        if (p.h >= 0 && !p.out.empty()) flush(p);
    }

    // ---------------- the protocol of the peers ----------------

    void hello(Peer &p) {
        std::string r(8, '\0');
        r[5] = 0x10;  // extension protocol (BEP 10)
        queue(p, std::string(1, 19) + "BitTorrent protocol" + r + std::string((const char *)m.hash, 20) + std::string((const char *)id, 20));
        p.sent_hello = true;
    }

    void ext_hello(Peer &p) {
        std::string d = "d1:md11:ut_metadatai1ee";
        if (m.known()) d += "13:metadata_size" + bint((long long)m.info.size());
        d += "1:p" + bint(port > 0 ? port : 0) + "1:v" + bstr("Shield OS") + "e";
        queue(p, put32((uint32_t)d.size() + 2) + std::string{20, 0} + d);
    }

    void send_bitfield(Peer &p) {
        if (!m.known() || verified == 0) return;
        std::string bits((m.count + 7) / 8, '\0');
        for (uint32_t i = 0; i < m.count; i++)
            if (have[i]) bits[i / 8] |= (char)(0x80 >> (i % 8));
        queue(p, put32((uint32_t)bits.size() + 1) + std::string(1, 5) + bits);
    }

    void parse(Peer &p) {
        if (!p.greeted) {
            if (p.in.size() < 68) return;
            if (p.in[0] != 19 || p.in.compare(1, 19, "BitTorrent protocol") != 0 || memcmp(p.in.data() + 28, m.hash, 20) != 0) return drop(p);
            bool ext = (p.in[25] & 0x10) != 0;
            p.in.erase(0, 68);
            p.greeted = true;
            if (!p.sent_hello) hello(p);
            if (ext) ext_hello(p);
            send_bitfield(p);
        }
        while (p.h >= 0 && p.in.size() >= 4) {
            uint32_t len = be32(p.in, 0);
            if (len > (1u << 20) + 64) return drop(p);
            if (p.in.size() < 4 + (size_t)len) return;
            std::string msg = p.in.substr(4, len);
            p.in.erase(0, 4 + (size_t)len);
            if (len) message(p, msg);
        }
    }

    void message(Peer &p, const std::string &msg) {
        uint8_t kind = (uint8_t)msg[0];
        switch (kind) {
            case 0: p.choked = true; break;
            case 1: p.choked = false; break;
            case 2: p.peer_interested = true; break;
            case 3: p.peer_interested = false; break;
            case 4:
                if (msg.size() < 5) break;
                if (!m.known()) {
                    if (p.early_haves.size() < 100000) p.early_haves.push_back(be32(msg, 1));
                } else if (be32(msg, 1) < m.count) p.has[be32(msg, 1)] = true;
                break;
            case 5:
                if (!m.known()) p.early_bits = msg.substr(1, 1u << 20);
                else apply_bits(p, msg.substr(1));
                break;
            case 6:
                if (msg.size() >= 13 && p.unchoked_them && p.wanted.size() < 64) p.wanted.push_back(msg.substr(1, 12));
                serve(p);
                break;
            case 7:
                if (msg.size() > 9) block(p, be32(msg, 1), be32(msg, 5), msg.substr(9));
                break;
            case 8:
                if (msg.size() >= 13) p.wanted.erase(std::remove(p.wanted.begin(), p.wanted.end(), msg.substr(1, 12)), p.wanted.end());
                break;
            case 20:
                if (msg.size() >= 2) extended(p, (uint8_t)msg[1], msg.substr(2));
                break;
        }
        if (m.known() && !p.interested_sent && wants_from(p)) {
            p.interested_sent = true;
            queue(p, put32(1) + std::string(1, 2));
        }
        ask(p);
    }

    void apply_bits(Peer &p, const std::string &bits) {
        for (uint32_t i = 0; i < m.count && i / 8 < bits.size(); i++) p.has[i] = ((uint8_t)bits[i / 8] & (0x80 >> (i % 8))) != 0;
    }

    bool wants_from(const Peer &p) const {
        for (uint32_t i = 0; i < m.count; i++)
            if (!have[i] && p.has[i]) return true;
        return false;
    }

    // BEP 10 and 9: the hello of the extensions, and the data of the torrent in pieces of 16 KB
    void extended(Peer &p, uint8_t ext, const std::string &body) {
        size_t pos = 0;
        BVal d;
        if (!bdecode(body, pos, d) || d.kind != BVal::DICT) return;
        if (ext == 0) {
            if (auto mm = d.get("m")) p.meta_id = (int)mm->num("ut_metadata", 0);
            p.meta_size = d.num("metadata_size", 0);
            ask_meta(p);
            return;
        }
        if (ext != 1) return;  // our number for ut_metadata
        long long type = d.num("msg_type"), piece = d.num("piece");
        if (type == 0) {  // a request: the data if we have it
            if (!m.known() || piece < 0 || (uint64_t)piece * BLOCK >= m.info.size() || !p.meta_id) return;
            std::string part = m.info.substr((size_t)piece * BLOCK, BLOCK);
            std::string r = "d8:msg_typei1e5:piece" + bint(piece) + "10:total_size" + bint((long long)m.info.size()) + "e" + part;
            queue(p, put32((uint32_t)r.size() + 2) + std::string{20, (char)p.meta_id} + r);
        } else if (type == 1 && !m.known() && piece >= 0 && (size_t)piece < meta_got.size()) {
            std::string part = body.substr(pos);
            size_t at = (size_t)piece * BLOCK, want = std::min<size_t>(BLOCK, meta.size() - at);
            if (part.size() != want) return;
            meta.replace(at, want, part);
            meta_got[(size_t)piece] = 2;
            if (std::all_of(meta_got.begin(), meta_got.end(), [](uint8_t g) { return g == 2; })) {
                std::string err;
                if (parse_info(meta, m, err) && begin()) {
                    for (auto &q : peers)
                        if (q->greeted) ext_hello(*q);
                } else {
                    meta_got.assign(meta_got.size(), 0);  // a peer lied: ask again
                }
            }
        } else if (type == 2 && !m.known() && piece >= 0 && (size_t)piece < meta_got.size()) {
            meta_got[(size_t)piece] = 0;
        }
    }

    void ask_meta(Peer &p) {
        if (m.known() || !p.meta_id || p.meta_size <= 0 || p.meta_size > (long long)MAX_INFO) return;
        if (meta.empty()) {
            meta.assign((size_t)p.meta_size, '\0');
            meta_got.assign((meta.size() + BLOCK - 1) / BLOCK, 0);
        }
        if ((long long)meta.size() != p.meta_size) return;
        for (size_t i = 0, n = 0; i < meta_got.size() && n < 4; i++)
            if (meta_got[i] == 0) {
                meta_got[i] = 1;
                n++;
                std::string r = "d8:msg_typei0e5:piece" + bint((long long)i) + "e";
                queue(p, put32((uint32_t)r.size() + 2) + std::string{20, (char)p.meta_id} + r);
            }
    }

    // asks blocks of pieces the peer has: those already started first, then the rarest
    void ask(Peer &p) {
        if (p.h < 0 || !p.greeted) return;
        if (!m.known()) {
            if (!meta_got.empty() && std::count(meta_got.begin(), meta_got.end(), 1) == 0) ask_meta(p);
            return;
        }
        if (p.choked || done()) return;
        while ((int)p.asked.size() < PIPELINE && down_left != 0) {
            uint32_t pick = pick_piece(p);
            if (pick == UINT32_MAX) return;
            Piece &pc = partial[pick];
            if (pc.data.empty()) {
                pc.data.assign(m.length_of(pick), '\0');
                pc.state.assign((pc.data.size() + BLOCK - 1) / BLOCK, 0);
            }
            bool any = false;
            for (size_t b = 0; b < pc.state.size() && (int)p.asked.size() < PIPELINE; b++) {
                if (pc.state[b] != 0) continue;
                uint32_t off = (uint32_t)b * BLOCK, len = std::min<uint32_t>(BLOCK, (uint32_t)pc.data.size() - off);
                pc.state[b] = 1;
                pc.touched = sys_uptime();
                p.asked.push_back({pick, off});
                queue(p, put32(13) + std::string(1, 6) + put32(pick) + put32(off) + put32(len));
                if (down_left > 0) down_left = std::max<long>(0, down_left - (long)len);
                any = true;
                if (down_left == 0) break;
            }
            if (!any) return;
        }
    }

    uint32_t pick_piece(const Peer &p) {
        for (auto &kv : partial)
            if (p.has[kv.first] && std::count(kv.second.state.begin(), kv.second.state.end(), 0)) return kv.first;
        if (partial.size() >= 32) return UINT32_MAX;
        uint32_t best = UINT32_MAX;
        int rarest = 1 << 30;
        uint32_t startp = m.count ? (uint32_t)(rand() % m.count) : 0;
        for (uint32_t k = 0; k < m.count; k++) {
            uint32_t i = (startp + k) % m.count;
            if (have[i] || !p.has[i] || partial.count(i)) continue;
            int n = 0;
            for (auto &q : peers)
                if (q->h >= 0 && !q->has.empty() && q->has[i]) n++;
            if (n < rarest) rarest = n, best = i;
        }
        return best;
    }

    void block(Peer &p, uint32_t piece, uint32_t off, const std::string &data) {
        auto mine = std::find(p.asked.begin(), p.asked.end(), std::make_pair(piece, off));
        if (mine != p.asked.end()) p.asked.erase(mine);
        auto it = partial.find(piece);
        if (it == partial.end() || off % BLOCK || off >= it->second.data.size()) return;
        Piece &pc = it->second;
        size_t b = off / BLOCK;
        if (pc.state[b] == 2 || data.size() != std::min<size_t>(BLOCK, pc.data.size() - off)) return;
        pc.data.replace(off, data.size(), data);
        pc.state[b] = 2;
        pc.touched = sys_uptime();
        p.got += data.size();
        down_total += data.size();
        down_count += (long)data.size();
        if (std::count(pc.state.begin(), pc.state.end(), 2) != (long)pc.state.size()) return;
        uint8_t h[20];
        sha1(pc.data.data(), pc.data.size(), h);
        if (memcmp(h, m.pieces.data() + 20 * piece, 20) == 0 && store.io((uint64_t)piece * m.piece_len, &pc.data[0], pc.data.size(), true)) {
            have[piece] = true;
            verified += pc.data.size();
            for (auto &q : peers)
                if (q->greeted && q->h >= 0) queue(*q, put32(5) + std::string(1, 4) + put32(piece));
            partial.erase(it);
            if (done()) state = o.seed ? "enviando" : "concluido";
        } else {
            pc.state.assign(pc.state.size(), 0);  // wrong: all of it again
        }
    }

    // pieces asked by peers we unchoked, within the limit of sending
    void serve(Peer &p) {
        while (p.h >= 0 && !p.wanted.empty() && p.unchoked_them && up_left != 0 && p.out.size() < (256u << 10)) {
            std::string r = p.wanted.front();
            p.wanted.erase(p.wanted.begin());
            uint32_t piece = be32(r, 0), off = be32(r, 4), len = be32(r, 8);
            if (piece >= m.count || !have[piece] || len == 0 || len > BLOCK || (uint64_t)off + len > m.length_of(piece)) continue;
            std::string data(len, '\0');
            if (!store.io((uint64_t)piece * m.piece_len + off, &data[0], len, false)) continue;
            queue(p, put32(len + 9) + std::string(1, 7) + put32(piece) + put32(off) + data);
            up_total += len;
            up_count += (long)len;
            if (up_left > 0) up_left = std::max<long>(0, up_left - (long)len);
        }
        flush(p);
    }

    // ---------------- trackers ----------------

    std::string query(const char *event) {
        uint64_t left = m.known() ? m.total - verified : 1;
        return "info_hash=" + url_escape(std::string((const char *)m.hash, 20)) + "&peer_id=" + url_escape(std::string((const char *)id, 20)) +
               "&port=" + std::to_string(port > 0 ? port : 6881) + "&uploaded=" + std::to_string(up_total) + "&downloaded=" + std::to_string(down_total) +
               "&left=" + std::to_string(left) + "&compact=1&numwant=50" + (event ? std::string("&event=") + event : "");
    }

    void announce(Tracker &t) {
        t.in.clear();
        t.asked = sys_uptime();
        std::string rest = t.url.substr(t.url.find("://") + 3), hostport = rest.substr(0, rest.find('/')), path = rest.find('/') == std::string::npos ? "/" : rest.substr(rest.find('/'));
        std::string host = hostport;
        int p = t.udp ? 0 : t.url[4] == 's' ? 443 : 80;
        if (hostport.find(':') != std::string::npos) split_addr(hostport, host, p);
        if (host.empty() || p <= 0) return fail(t);
        if (t.udp) {
            sys_getrandom(&t.tx, 4);
            std::string pkt = put64(0x41727101980ull) + put32(0) + put32(t.tx);
            t.sent = sys_p2p_send(udp, pkt.data(), pkt.size(), host.c_str(), p) > 0;
            t.conn = 0;
            if (!t.sent) fail(t);
            return;
        }
        std::string req = "GET " + path + (path.find('?') == std::string::npos ? "?" : "&") + query(t.fails == 0 && t.next == 0 ? "started" : nullptr) +
                          " HTTP/1.0\r\nHost: " + hostport + "\r\nUser-Agent: Shield OS\r\nConnection: close\r\n\r\n";
        if (t.url[4] == 's') {  // HTTPS: with the encryption of the system, waited here (once in a while)
            int h = sys_conn_open(host.c_str(), p, 1, 0, "torrent");
            if (h < 0 || sys_conn_write(h, req.data(), req.size()) < 0) {
                if (h >= 0) sys_conn_close(h);
                return fail(t);
            }
            char buf[16384];
            int r;
            while (t.in.size() < (1u << 20) && (r = sys_conn_read(h, buf, sizeof buf, 8000)) > 0) t.in.append(buf, (size_t)r);
            sys_conn_close(h);
            return tracker_reply(t);
        }
        t.h = sys_p2p_tcp(host.c_str(), p);
        if (t.h < 0) return fail(t);
        t.in = req;  // to send, once connected
        t.sent = false;
    }

    void fail(Tracker &t) {
        if (t.h >= 0) sys_p2p_close(t.h);
        t.h = -1;
        t.sent = false;
        t.fails++;
        t.next = sys_uptime() + std::min(30 * 60000, 15000 << std::min(t.fails, 6));
    }

    void tracker_event(Tracker &t, int got) {
        if (t.h < 0) return;
        if (got & 4) return fail(t);
        if (!t.sent && (got & 2)) {
            if (sys_p2p_error(t.h) < 0) return fail(t);
            int r = sys_p2p_send(t.h, t.in.data(), t.in.size(), nullptr, 0);
            if (r < 0 && r != -EAGAIN) return fail(t);
            if (r > 0) t.in.erase(0, (size_t)r);
            if (t.in.empty()) t.sent = true;
            return;
        }
        if (got & 1) {
            char buf[16384];
            int r = sys_p2p_recv(t.h, buf, sizeof buf, nullptr, 0);
            if (r == -EAGAIN) return;
            if (r > 0 && t.in.size() < (1u << 20)) return (void)t.in.append(buf, (size_t)r);
            sys_p2p_close(t.h);
            t.h = -1;
            t.sent = false;
            tracker_reply(t);
        }
    }

    void tracker_reply(Tracker &t) {
        size_t body = t.in.find("\r\n\r\n");
        if (body == std::string::npos) return fail(t);
        std::string b = t.in.substr(body + 4);
        size_t pos = 0;
        BVal d;
        if (!bdecode(b, pos, d) || d.kind != BVal::DICT || d.get("failure reason")) return fail(t);
        std::vector<std::string> found;
        if (auto p = d.get("peers")) {
            if (p->kind == BVal::STR) compact_peers(p->s, found);
            else if (p->kind == BVal::LIST)
                for (auto &x : p->list)
                    if (!x.str("ip").empty() && x.num("port") > 0) found.push_back(x.str("ip") + ":" + std::to_string(x.num("port")));
        }
        for (auto &a : found) add_peer(a);
        long long interval = std::max(120ll, std::min(3600ll, d.num("interval", 1800)));
        t.fails = 0;
        t.next = sys_uptime() + interval * 1000;
        t.in.clear();
    }

    // ---------------- UDP: trackers (BEP 15) and the DHT (BEP 5) ----------------

    void read_udp() {
        char buf[4096], from[64];
        for (int k = 0; k < 32; k++) {
            int r = sys_p2p_recv(udp, buf, sizeof buf, from, sizeof from);
            if (r <= 0) return;
            std::string pkt(buf, (size_t)r);
            if (pkt[0] == 'd') dht_reply(pkt, from);
            else if (pkt.size() >= 8) udp_tracker(pkt);
        }
    }

    void udp_tracker(const std::string &pkt) {
        uint32_t action = be32(pkt, 0), tx = be32(pkt, 4);
        for (auto &t : trackers) {
            if (!t.udp || !t.sent || t.tx != tx) continue;
            std::string rest = t.url.substr(6), hostport = rest.substr(0, rest.find('/')), host;
            int p = 0;
            split_addr(hostport, host, p);
            if (action == 0 && pkt.size() >= 16) {  // connected: now the announce
                t.conn = (uint64_t)be32(pkt, 8) << 32 | be32(pkt, 12);
                sys_getrandom(&t.tx, 4);
                uint64_t left = m.known() ? m.total - verified : 1;
                uint32_t key;
                sys_getrandom(&key, 4);
                std::string a = put64(t.conn) + put32(1) + put32(t.tx) + std::string((const char *)m.hash, 20) + std::string((const char *)id, 20) +
                                put64(down_total) + put64(left) + put64(up_total) + put32(0) + put32(0) + put32(key) + put32(50) + put16((uint16_t)(port > 0 ? port : 6881));
                if (sys_p2p_send(udp, a.data(), a.size(), host.c_str(), p) <= 0) fail(t);
            } else if (action == 1 && pkt.size() >= 20) {
                std::vector<std::string> found;
                compact_peers(pkt.substr(20), found);
                for (auto &a : found) add_peer(a);
                t.sent = false;
                t.fails = 0;
                t.next = sys_uptime() + std::max<int64_t>(120, std::min<int64_t>(3600, be32(pkt, 8))) * 1000;
            } else {
                t.sent = false;
                fail(t);
            }
            return;
        }
    }

    void dht_start(int64_t now) {
        dht_next = now + 15 * 60000;
        dht_asked = 0;
        for (auto &n : nodes) n.asked = false;
        if (nodes.empty())
            for (const char *b : {"router.bittorrent.com:6881", "dht.transmissionbt.com:6881", "router.utorrent.com:6881", "dht.libtorrent.org:25401"}) {
                std::string host;
                int p;
                split_addr(b, host, p);
                dht_ask(host, p);
            }
    }

    void dht_ask(const std::string &host, int p) {
        uint8_t t[2];
        sys_getrandom(t, 2);
        std::string tx((const char *)t, 2);
        std::string q = "d1:ad2:id" + bstr(std::string((const char *)node, 20)) + "9:info_hash" + bstr(std::string((const char *)m.hash, 20)) +
                        "e1:q9:get_peers2:roi1e1:t" + bstr(tx) + "1:y1:qe";
        if (sys_p2p_send(udp, q.data(), q.size(), host.c_str(), p) > 0) {
            dht_tx[tx] = sys_uptime();
            dht_asked++;
        }
    }

    // asks the closest nodes not yet asked, a few at a time
    void dht_more() {
        if (!o.dht || dht_asked > 300) return;
        int64_t now = sys_uptime();
        for (auto it = dht_tx.begin(); it != dht_tx.end();) it = now - it->second > 5000 ? dht_tx.erase(it) : std::next(it);
        int busy = (int)dht_tx.size();
        std::sort(nodes.begin(), nodes.end(), [&](const Node &a, const Node &b) {
            for (int i = 0; i < 20; i++) {
                uint8_t x = a.id[i] ^ m.hash[i], y = b.id[i] ^ m.hash[i];
                if (x != y) return x < y;
            }
            return false;
        });
        for (size_t i = 0; i < nodes.size() && i < 24 && busy < 8; i++) {
            if (nodes[i].asked) continue;
            nodes[i].asked = true;
            std::string host;
            int p;
            if (split_addr(nodes[i].addr, host, p)) dht_ask(host, p), busy++;
        }
    }

    void dht_reply(const std::string &pkt, const std::string &from) {
        size_t pos = 0;
        BVal d;
        if (!bdecode(pkt, pos, d) || d.kind != BVal::DICT || d.str("y") != "r") return;
        auto t = dht_tx.find(d.str("t"));
        if (t == dht_tx.end()) return;
        dht_tx.erase(t);
        auto r = d.get("r");
        if (!r) return;
        if (auto v = r->get("values"))
            for (auto &x : v->list)
                if (x.kind == BVal::STR && x.s.size() == 6) {
                    std::vector<std::string> one;
                    compact_peers(x.s, one);
                    for (auto &a : one) add_peer(a);
                }
        std::string ns = r->str("nodes");
        for (size_t p = 0; p + 26 <= ns.size() && nodes.size() < 500; p += 26) {
            std::vector<std::string> one;
            compact_peers(ns.substr(p + 20, 6), one);
            if (one.empty() || std::any_of(nodes.begin(), nodes.end(), [&](const Node &n) { return n.addr == one[0]; })) continue;
            Node n;
            n.addr = one[0];
            memcpy(n.id, ns.data() + p, 20);
            nodes.push_back(n);
        }
        (void)from;
    }

    // ---------------- the state, for Véu ----------------

    void write_status() {
        if (o.status.empty()) return;
        int connected = 0;
        for (auto &p : peers)
            if (p->h >= 0 && p->greeted) connected++;
        std::string s = "pid=" + std::to_string(sys_getpid()) + "\nname=" + m.name + "\nsize=" + std::to_string(m.known() ? m.total : 0) +
                        "\ndone=" + std::to_string(verified) + "\nstate=" + state + "\npeers=" + std::to_string(connected) + "\ndown=" + std::to_string(down_rate) +
                        "\nup=" + std::to_string(up_rate) + "\nhash=" + hex(m.hash, 20) + "\nsource=" + o.source + "\ndir=" + o.dir + "\n" +
                        (why.empty() ? "" : "error=" + why + "\n");
        u::write_file(o.status + ".new", s, false, 0600);
        sys_rename((o.status + ".new").c_str(), o.status.c_str());
    }
};

int usage() {
    u::err("uso: torrent get <link magnet | arquivo.torrent> [-d pasta] [--status arquivo] [--down KB/s] [--up KB/s]\n"
           "                [--peers N] [--share] [--seed] [--no-dht] [--peer ip:porta] [--port N] [--max-time segundos]\n"
           "     torrent info <link magnet | arquivo.torrent>\n"
           "     torrent create <arquivo> -o <saída.torrent> [--tracker endereço]\n"
           "O torrent é sempre direto, sem o Tor: os outros participantes veem o seu IP.\n");
    return 2;
}

bool load(const std::string &src, Meta &m, std::string &why) {
    if (src.compare(0, 8, "magnet:?") == 0) return parse_magnet(src, m, why);
    std::string text;
    kstat_t st;
    if (sys_stat(src.c_str(), &st) < 0 || st.size > (32u << 20)) return why = u::tr("arquivo não encontrado"), false;
    if (u::read_file(src, text) < 0) return why = u::tr("arquivo não encontrado"), false;
    return parse_torrent(text, m, why);
}

// a .torrent of one file: pieces of 256 KB
int create(const std::string &file, const std::string &out, const std::string &tracker) {
    int fd = sys_open(file.c_str(), K_O_RDONLY, 0);
    if (fd < 0) {
        u::err("torrent: %s: %s\n", file.c_str(), u::strerr(fd).c_str());
        return 1;
    }
    const uint32_t plen = 262144;
    std::string pieces, buf(plen, '\0');
    uint64_t total = 0;
    for (;;) {
        size_t got = 0;
        while (got < plen) {
            ssize_t r = sys_read(fd, &buf[got], plen - got);
            if (r <= 0) break;
            got += (size_t)r;
        }
        if (!got) break;
        uint8_t h[20];
        sha1(buf.data(), got, h);
        pieces.append((const char *)h, 20);
        total += got;
        if (got < plen) break;
    }
    sys_close(fd);
    if (!total) {
        u::err("torrent: %s está vazio\n", file.c_str());
        return 1;
    }
    std::string name = safe_part(file.substr(file.rfind('/') + 1));
    std::string info = "d6:length" + bint((long long)total) + "4:name" + bstr(name) + "12:piece length" + bint(plen) + "6:pieces" + bstr(pieces) + "e";
    std::string t = "d" + (tracker.empty() ? "" : "8:announce" + bstr(tracker)) + "10:created by" + bstr("Shield OS") + "4:info" + info + "e";
    if (u::write_file(out, t) < 0) {
        u::err("torrent: não foi possível gravar %s\n", out.c_str());
        return 1;
    }
    uint8_t h[20];
    sha1(info.data(), info.size(), h);
    u::out("%s\nmagnet:?xt=urn:btih:%s&dn=%s\n", out.c_str(), hex(h, 20).c_str(), url_escape(name).c_str());
    return 0;
}

}  // namespace

int cmd_torrent(int argc, char **argv) {
    if (argc < 3) return usage();
    std::string sub = argv[1];
    if (sub == "create") {
        std::string out, tracker;
        for (int i = 3; i < argc; i++) {
            std::string a = argv[i];
            if (a == "-o" && i + 1 < argc) out = argv[++i];
            else if (a == "--tracker" && i + 1 < argc) tracker = argv[++i];
            else return usage();
        }
        return out.empty() ? usage() : create(argv[2], out, tracker);
    }
    Engine e;
    e.o.source = argv[2];
    std::string why;
    if (!load(e.o.source, e.m, why)) {
        u::err("torrent: %s\n", why.c_str());
        return 1;
    }
    if (sub == "info") {
        u::out("nome: %s\nhash: %s\n", e.m.name.c_str(), hex(e.m.hash, 20).c_str());
        if (e.m.known()) {
            u::out("tamanho: %s\npeças: %u de %s\n", u::human_size(e.m.total).c_str(), e.m.count, u::human_size(e.m.piece_len).c_str());
            for (auto &f : e.m.files) u::out("  %s (%s)\n", f.path.c_str(), u::human_size(f.length).c_str());
        } else {
            u::out("%s", u::tr("os arquivos são conhecidos quando os participantes enviam os dados do torrent\n"));
        }
        for (auto &t : e.m.trackers) u::out("rastreador: %s\n", t.c_str());
        return 0;
    }
    if (sub != "get") return usage();
    for (int i = 3; i < argc; i++) {
        std::string a = argv[i];
        auto next = [&]() { return i + 1 < argc ? std::string(argv[++i]) : std::string(); };
        if (a == "-d") e.o.dir = next();
        else if (a == "--status") e.o.status = next();
        else if (a == "--down") e.o.down = atol(next().c_str()) * 1024;
        else if (a == "--up") e.o.up = atol(next().c_str()) * 1024;
        else if (a == "--peers") e.o.peers = std::max(1, std::min(100, atoi(next().c_str())));
        else if (a == "--port") e.o.port = atoi(next().c_str());
        else if (a == "--peer") e.o.extra_peers.push_back(next());
        else if (a == "--seed") e.o.seed = true;
        else if (a == "--share") e.o.share = true;
        else if (a == "--no-dht") e.o.dht = false;
        else if (a == "--max-time") e.o.max_time = atoi(next().c_str());
        else return usage();
    }
    if (e.o.dir.empty() || u::mkdir_p(e.o.dir) < 0 || !u::is_dir(e.o.dir)) {
        u::err("torrent: pasta inválida\n");
        return 1;
    }
    if (!e.start()) {
        u::err("torrent: %s\n", e.why.c_str());
        return 1;
    }
    u::out("torrent: %s\n", e.m.name.c_str());
    int r = e.run();
    u::out("%s", r == 0 ? u::tr("torrent: concluído\n") : u::tr("torrent: parado\n"));
    return r;
}
