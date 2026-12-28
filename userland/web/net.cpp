// Véu: URL parser, cookie jar and HTTP/1.1 client.
#include "net.h"

#include <zlib.h>

#include <algorithm>
#include <cerrno>
#include <cstring>

#include "dom.h"

namespace web {

namespace {

bool special(const std::string &s) { return s == "http" || s == "https" || s == "file"; }

std::string lower_ascii(std::string s) {
    for (char &c : s)
        if (c >= 'A' && c <= 'Z') c = (char)(c + 32);
    return s;
}

// percent-encodes what cannot travel as it is
std::string encode_part(const std::string &s, const char *also) {
    static const char *hex = "0123456789ABCDEF";
    std::string o;
    for (unsigned char c : s) {
        if (c <= 0x20 || c >= 0x7F || c == '"' || c == '<' || c == '>' || c == '`' || strchr(also, (char)c)) {
            if (c == '%') {
                o += c;
                continue;
            }
            o += '%';
            o += hex[c >> 4];
            o += hex[c & 15];
        } else o += (char)c;
    }
    return o;
}

std::string remove_dots(const std::string &path) {
    std::vector<std::string> out;
    size_t i = 0;
    bool trailing = false;
    while (i <= path.size()) {
        size_t e = path.find('/', i);
        if (e == std::string::npos) e = path.size();
        std::string seg = path.substr(i, e - i);
        std::string l = lower_ascii(seg);
        if (l == "." || l == "%2e") trailing = true;
        else if (l == ".." || l == ".%2e" || l == "%2e." || l == "%2e%2e") {
            if (!out.empty()) out.pop_back();
            trailing = true;
        } else {
            if (!(i == 0 && seg.empty())) out.push_back(seg);
            trailing = false;
        }
        i = e + 1;
    }
    std::string r;
    for (auto &s : out) r += "/" + s;
    if (trailing || r.empty()) r += "/";
    return r;
}

const char *TWO_LEVEL[] = {"co.uk", "org.uk", "ac.uk", "gov.uk", "me.uk", "ltd.uk", "plc.uk", "net.uk", "com.br", "net.br", "org.br", "gov.br", "edu.br",
                           "art.br", "blog.br", "com.au", "net.au", "org.au", "edu.au", "gov.au", "co.jp", "ne.jp", "or.jp", "ac.jp", "go.jp", "co.nz",
                           "org.nz", "co.in", "net.in", "org.in", "co.za", "org.za", "com.mx", "org.mx", "com.ar", "com.tr", "com.cn", "net.cn", "org.cn",
                           "com.tw", "com.hk", "co.kr", "or.kr", "com.sg", "com.my", "co.id", "com.pt", "com.es", "co.il", "com.ua", "com.pl", "github.io",
                           "gitlab.io", "blogspot.com", "herokuapp.com", "appspot.com", "netlify.app", "vercel.app", "pages.dev", "workers.dev",
                           "cloudfront.net", "azurewebsites.net", "s3.amazonaws.com", "web.app", "firebaseapp.com", "wordpress.com", "tumblr.com",
                           "neocities.org", "codeberg.page"};

const char *TRACKING[] = {"fbclid", "gclid", "dclid", "gbraid", "wbraid", "msclkid", "mc_eid", "mc_cid", "_hsenc", "_hsmi", "igshid", "yclid", "twclid",
                          "ttclid", "li_fat_id", "s_cid", "mkt_tok", "oly_anon_id", "oly_enc_id", "vero_id", "_openstat", "srsltid", "ga_source",
                          "ga_medium", "ga_campaign", "rb_clickid", "ef_id", "_ga", "_gl", "epik", "pk_campaign", "pk_kwd", "zanpid", "spm"};

}  // namespace

bool Url::onion() const { return host.size() > 6 && host.compare(host.size() - 6, 6, ".onion") == 0; }

std::string Url::request_target() const { return (path.empty() ? "/" : path) + (has_query ? "?" + query : ""); }

std::string Url::str(bool with_fragment) const {
    if (!valid) return "";
    if (!opaque.empty() || (!special(scheme) && host.empty())) return scheme + ":" + opaque;
    std::string s = scheme + "://" + host;
    if (port && !((scheme == "http" && port == 80) || (scheme == "https" && port == 443))) s += ":" + std::to_string(port);
    s += request_target();
    if (with_fragment && !fragment.empty()) s += "#" + fragment;
    return s;
}

std::string Url::origin() const {
    if (!http()) return scheme + ":";
    std::string s = scheme + "://" + host;
    if (port && port != (scheme == "https" ? 443 : 80)) s += ":" + std::to_string(port);
    return s;
}

std::string Url::site() const {
    if (!http()) return scheme + ":" + (host.empty() ? opaque : host);
    if (host.empty() || host[0] == '[' || host.find_first_not_of("0123456789.") == std::string::npos) return host;
    std::vector<size_t> dots;
    for (size_t i = 0; i < host.size(); i++)
        if (host[i] == '.') dots.push_back(i);
    if (dots.size() < 2) return host;
    std::string last2 = host.substr(dots[dots.size() - 2] + 1);
    for (auto t : TWO_LEVEL)
        if (last2 == t) return dots.size() >= 3 ? host.substr(dots[dots.size() - 3] + 1) : host;
    // three-level suffixes such as s3.amazonaws.com
    if (dots.size() >= 3) {
        std::string last3 = host.substr(dots[dots.size() - 3] + 1);
        for (auto t : TWO_LEVEL)
            if (last3 == t) return dots.size() >= 4 ? host.substr(dots[dots.size() - 4] + 1) : host;
    }
    return last2;
}

bool same_site(const Url &a, const Url &b) { return a.site() == b.site(); }

Url parse_url(const std::string &text0, const Url *base) {
    Url u;
    std::string text;
    for (char c : text0)
        if (c != '\t' && c != '\n' && c != '\r') text += c;
    text = trim(text);
    // scheme
    size_t colon = text.find(':');
    bool has_scheme = false;
    if (colon != std::string::npos && colon > 0 && isalpha((unsigned char)text[0])) {
        has_scheme = true;
        for (size_t i = 0; i < colon; i++) {
            char c = text[i];
            if (!(isalnum((unsigned char)c) || c == '+' || c == '-' || c == '.')) has_scheme = false;
        }
    }
    std::string rest;
    if (has_scheme) {
        u.scheme = lower_ascii(text.substr(0, colon));
        rest = text.substr(colon + 1);
        if (base && base->valid && u.scheme == base->scheme && special(u.scheme) && rest.compare(0, 2, "//") != 0) {
            // "http:page.html" relative to an http page
            Url r = parse_url(rest, base);
            return r;
        }
    } else {
        if (!base || !base->valid) return u;
        u.scheme = base->scheme;
        rest = text;
    }
    // fragment and query
    size_t hash = rest.find('#');
    if (hash != std::string::npos) {
        u.fragment = rest.substr(hash + 1);
        rest = rest.substr(0, hash);
    }
    if (!special(u.scheme)) {
        if (u.scheme == "javascript" || u.scheme == "about" || u.scheme == "data" || u.scheme == "mailto" || u.scheme == "tel" || u.scheme == "blob" ||
            u.scheme == "sms" || u.scheme == "magnet" || u.scheme == "irc" || u.scheme == "xmpp" || u.scheme == "geo") {
            u.opaque = rest;
            if (u.scheme == "about") u.opaque = lower_ascii(rest);
            u.valid = true;
            u.path.clear();
        }
        return u;
    }
    for (char &c : rest)
        if (c == '\\') c = '/';
    size_t q = rest.find('?');
    if (q != std::string::npos) {
        u.query = encode_part(rest.substr(q + 1), "'");
        u.has_query = true;
        rest = rest.substr(0, q);
    }
    if (rest.compare(0, 2, "//") == 0) {
        // authority
        std::string auth = rest.substr(2);
        size_t slash = auth.find('/');
        std::string path = slash == std::string::npos ? "/" : auth.substr(slash);
        auth = auth.substr(0, slash);
        size_t at = auth.rfind('@');
        if (at != std::string::npos) auth = auth.substr(at + 1);  // user:password@ is dropped (it is used to fool people)
        std::string host = auth;
        size_t pc = auth[0] == '[' ? auth.find("]:") : auth.rfind(':');
        if (pc != std::string::npos) {
            size_t start = auth[0] == '[' ? pc + 2 : pc + 1;
            host = auth.substr(0, auth[0] == '[' ? pc + 1 : pc);
            std::string ps = auth.substr(start);
            if (!ps.empty()) {
                if (ps.find_first_not_of("0123456789") != std::string::npos || ps.size() > 5) return u;
                u.port = atoi(ps.c_str());
                if (u.port <= 0 || u.port > 65535) return u;
            }
        }
        host = lower_ascii(url_decode(host, false));
        while (!host.empty() && host.back() == '.') host.pop_back();
        if (u.scheme != "file") {
            if (host.empty()) return u;
            for (unsigned char c : host)
                if (c >= 0x80 || !(isalnum(c) || c == '.' || c == '-' || c == '_' || c == '[' || c == ']' || c == ':')) return u;  // no lookalike letters
        }
        u.host = host;
        u.path = remove_dots(encode_part(path, ""));
        if ((u.scheme == "http" && u.port == 80) || (u.scheme == "https" && u.port == 443)) u.port = 0;
        u.valid = true;
        return u;
    }
    if (has_scheme && u.scheme != "file" && !(base && base->scheme == u.scheme)) return u;  // "https:" without a host
    if (!base || !base->valid) {
        if (u.scheme == "file") {
            u.path = remove_dots(encode_part(rest.empty() ? "/" : rest, ""));
            u.valid = true;
        }
        return u;
    }
    u.host = base->host;
    u.port = base->port;
    if (rest.empty()) {
        u.path = base->path;
        if (!u.has_query) {
            u.query = base->query;
            u.has_query = base->has_query;
        }
    } else if (rest[0] == '/') u.path = remove_dots(encode_part(rest, ""));
    else {
        std::string dir = base->path.substr(0, base->path.rfind('/') + 1);
        u.path = remove_dots(encode_part(dir + rest, ""));
    }
    u.valid = true;
    return u;
}

bool strip_tracking(Url &u) {
    if (!u.has_query || u.query.empty()) return false;
    std::string out;
    bool removed = false;
    size_t i = 0;
    while (i <= u.query.size()) {
        size_t e = u.query.find('&', i);
        if (e == std::string::npos) e = u.query.size();
        std::string pair = u.query.substr(i, e - i);
        std::string name = lower_ascii(pair.substr(0, pair.find('=')));
        bool drop = name.compare(0, 4, "utm_") == 0;
        for (auto t : TRACKING) drop |= name == t;
        if (drop) removed = true;
        else if (!pair.empty()) out += (out.empty() ? "" : "&") + pair;
        i = e + 1;
    }
    if (removed) {
        u.query = out;
        u.has_query = !out.empty();
    }
    return removed;
}

std::string url_encode(const std::string &s, bool form) {
    static const char *hex = "0123456789ABCDEF";
    std::string o;
    for (unsigned char c : s) {
        if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~' || (!form && c == '/')) o += (char)c;
        else if (c == ' ' && form) o += '+';
        else {
            o += '%';
            o += hex[c >> 4];
            o += hex[c & 15];
        }
    }
    return o;
}

std::string url_decode(const std::string &s, bool plus) {
    std::string o;
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] == '%' && i + 2 < s.size() && isxdigit((unsigned char)s[i + 1]) && isxdigit((unsigned char)s[i + 2])) {
            o += (char)strtol(s.substr(i + 1, 2).c_str(), nullptr, 16);
            i += 2;
        } else if (s[i] == '+' && plus) o += ' ';
        else o += s[i];
    }
    return o;
}

std::string address_from_input(const std::string &typed0, const std::string &search) {
    std::string t = trim(typed0);
    if (t.empty()) return "about:veu";
    std::string l = lower_ascii(t);
    if (l.compare(0, 6, "about:") == 0 || l.compare(0, 7, "http://") == 0 || l.compare(0, 8, "https://") == 0 || l.compare(0, 7, "file://") == 0) return t;
    bool spaces = t.find(' ') != std::string::npos;
    std::string host = l.substr(0, l.find_first_of("/?#:"));
    bool dotted = host.find('.') != std::string::npos && host.back() != '.' && host[0] != '.';
    if (!spaces && (dotted || host == "localhost")) {
        // looks like an address: https unless it is inside Tor
        std::string h = host;
        bool onion = h.size() > 6 && h.compare(h.size() - 6, 6, ".onion") == 0;
        return (onion ? "http://" : "https://") + t;
    }
    std::string q = search;
    size_t p = q.find("%s");
    if (p == std::string::npos) return q + url_encode(t);
    return q.replace(p, 2, url_encode(t));
}

std::string base64_decode(const std::string &s) {
    static int8_t T[256];
    static bool ready = false;
    if (!ready) {
        memset(T, -1, sizeof T);
        const char *a = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        for (int i = 0; i < 64; i++) T[(unsigned char)a[i]] = (int8_t)i;
        T[(unsigned char)'-'] = 62;
        T[(unsigned char)'_'] = 63;
        ready = true;
    }
    std::string o;
    uint32_t acc = 0;
    int n = 0;
    for (unsigned char c : s) {
        if (T[c] < 0) continue;
        acc = acc << 6 | (uint32_t)T[c];
        if (++n == 4) {
            o += (char)(acc >> 16);
            o += (char)(acc >> 8);
            o += (char)acc;
            acc = 0;
            n = 0;
        }
    }
    if (n == 2) o += (char)(acc >> 4);
    else if (n == 3) {
        o += (char)(acc >> 10);
        o += (char)(acc >> 2);
    }
    return o;
}

std::string base64_encode(const std::string &s) {
    static const char *a = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string o;
    o.reserve((s.size() + 2) / 3 * 4);
    size_t i = 0;
    for (; i + 2 < s.size(); i += 3) {
        uint32_t v = (uint32_t)(unsigned char)s[i] << 16 | (uint32_t)(unsigned char)s[i + 1] << 8 | (unsigned char)s[i + 2];
        o += a[v >> 18], o += a[(v >> 12) & 63], o += a[(v >> 6) & 63], o += a[v & 63];
    }
    if (i + 1 == s.size()) {
        uint32_t v = (uint32_t)(unsigned char)s[i] << 16;
        o += a[v >> 18], o += a[(v >> 12) & 63], o += "==";
    } else if (i + 2 == s.size()) {
        uint32_t v = (uint32_t)(unsigned char)s[i] << 16 | (uint32_t)(unsigned char)s[i + 1] << 8;
        o += a[v >> 18], o += a[(v >> 12) & 63], o += a[(v >> 6) & 63], o += '=';
    }
    return o;
}

bool decode_data_url(const Url &u, std::string &mime, std::string &bytes) {
    if (u.scheme != "data") return false;
    size_t comma = u.opaque.find(',');
    if (comma == std::string::npos) return false;
    std::string meta = u.opaque.substr(0, comma), data = u.opaque.substr(comma + 1);
    bool b64 = meta.size() >= 7 && lower_ascii(meta.substr(meta.size() - 7)) == ";base64";
    mime = lower_ascii(meta.substr(0, meta.find(';')));
    if (mime.empty()) mime = "text/plain";
    bytes = b64 ? base64_decode(url_decode(data, false)) : url_decode(data, false);
    return true;
}

// ---------------- cookies ----------------

void CookieJar::store(const std::string &fp, const Url &from, const std::string &sc) {
    if (!enabled || from.site() != fp) return;  // off, or third party: refused
    auto parts = std::vector<std::string>();
    size_t i = 0;
    while (i <= sc.size()) {
        size_t e = sc.find(';', i);
        if (e == std::string::npos) e = sc.size();
        parts.push_back(trim(sc.substr(i, e - i)));
        i = e + 1;
    }
    if (parts.empty() || parts[0].find('=') == std::string::npos) return;
    Cookie c;
    c.name = trim(parts[0].substr(0, parts[0].find('=')));
    c.value = trim(parts[0].substr(parts[0].find('=') + 1));
    if (c.name.empty() || c.name.size() + c.value.size() > 4096) return;
    c.domain = from.host;
    c.path = "/";
    bool expired = false;
    for (size_t k = 1; k < parts.size(); k++) {
        std::string a = parts[k], name = lower_ascii(trim(a.substr(0, a.find('=')))), val = a.find('=') == std::string::npos ? "" : trim(a.substr(a.find('=') + 1));
        if (name == "domain" && !val.empty()) {
            std::string d = lower_ascii(val[0] == '.' ? val.substr(1) : val);
            // only the site itself or a parent inside it
            bool inside = from.host == d || (from.host.size() > d.size() && from.host.compare(from.host.size() - d.size() - 1, d.size() + 1, "." + d) == 0);
            Url du;
            du.scheme = "https";
            du.host = d;
            du.valid = true;
            if (!inside || du.site() != from.site() || d.find('.') == std::string::npos) return;
            c.domain = d;
            c.host_only = false;
        } else if (name == "path" && !val.empty() && val[0] == '/') c.path = val;
        else if (name == "secure") c.secure = true;
        else if (name == "max-age") expired = atol(val.c_str()) <= 0;
        else if (name == "expires") {
            // the year is enough to see a deletion ("Thu, 01 Jan 1970")
            for (size_t p = 0; p + 4 <= val.size(); p++)
                if (isdigit((unsigned char)val[p]) && isdigit((unsigned char)val[p + 1]) && isdigit((unsigned char)val[p + 2]) && isdigit((unsigned char)val[p + 3])) {
                    int year = atoi(val.substr(p, 4).c_str());
                    if (year >= 1900 && year < 2026) expired = true;
                    break;
                }
        }
    }
    if (c.secure && from.scheme != "https" && !from.onion()) return;
    auto &v = jars[fp];
    v.erase(std::remove_if(v.begin(), v.end(), [&](const Cookie &x) { return x.name == c.name && x.domain == c.domain && x.path == c.path; }), v.end());
    if (!expired && v.size() < 300) v.push_back(c);
}

std::string CookieJar::header(const std::string &fp, const Url &to) const {
    if (!enabled || to.site() != fp) return "";
    auto it = jars.find(fp);
    if (it == jars.end()) return "";
    std::string h;
    for (auto &c : it->second) {
        bool host_ok = c.host_only ? to.host == c.domain
                                   : (to.host == c.domain || (to.host.size() > c.domain.size() && to.host.compare(to.host.size() - c.domain.size() - 1, c.domain.size() + 1, "." + c.domain) == 0));
        bool path_ok = to.path.compare(0, c.path.size(), c.path) == 0 && (to.path.size() == c.path.size() || c.path.back() == '/' || to.path[c.path.size()] == '/');
        if (!host_ok || !path_ok || (c.secure && to.scheme != "https" && !to.onion())) continue;
        if (!h.empty()) h += "; ";
        h += c.name + "=" + c.value;
    }
    return h;
}

size_t CookieJar::count() const {
    size_t n = 0;
    for (auto &j : jars) n += j.second.size();
    return n;
}

// ---------------- HTTP ----------------

std::string Response::header(const std::string &name) const {
    auto it = headers.find(name);
    return it == headers.end() ? "" : it->second;
}

std::string Response::content_type() const { return lower_ascii(header("content-type")); }

std::string inflate_body(const std::string &data, bool auto_header, bool &ok) {
    z_stream z;
    memset(&z, 0, sizeof z);
    ok = false;
    if (inflateInit2(&z, auto_header ? 32 + 15 : -15) != Z_OK) return "";
    std::string out;
    char buf[65536];
    z.next_in = (Bytef *)data.data();
    z.avail_in = (uInt)data.size();
    int r;
    do {
        z.next_out = (Bytef *)buf;
        z.avail_out = sizeof buf;
        r = inflate(&z, Z_NO_FLUSH);
        if (r != Z_OK && r != Z_STREAM_END && r != Z_BUF_ERROR) break;
        out.append(buf, sizeof buf - z.avail_out);
        if (out.size() > (64u << 20)) break;
        if (r == Z_BUF_ERROR && z.avail_in == 0) break;
    } while (r != Z_STREAM_END);
    ok = r == Z_STREAM_END || (z.avail_in == 0 && !out.empty());
    inflateEnd(&z);
    return out;
}

namespace {

class Reader {
public:
    Reader(Transport &t, long h, int timeout) : net(t), handle(h), ms(timeout) {}
    int fill() {
        if (pos > 0 && pos == buf.size()) {
            buf.clear();
            pos = 0;
        }
        char tmp[16384];
        long n = net.read(handle, tmp, sizeof tmp, ms);
        if (n > 0) buf.append(tmp, (size_t)n);
        return (int)n;
    }
    // a line without its \r\n; false at the end
    bool line(std::string &out, size_t max) {
        for (;;) {
            size_t e = buf.find('\n', pos);
            if (e != std::string::npos) {
                out = buf.substr(pos, e - pos);
                if (!out.empty() && out.back() == '\r') out.pop_back();
                pos = e + 1;
                return true;
            }
            if (buf.size() - pos > max) return false;
            if (fill() <= 0) return false;
        }
    }
    // up to n bytes, appended
    long take(std::string &out, size_t n) {
        if (pos == buf.size() && fill() <= 0) return 0;
        size_t k = std::min(n, buf.size() - pos);
        out.append(buf, pos, k);
        pos += k;
        return (long)k;
    }
    bool error = false;

private:
    Transport &net;
    long handle;
    int ms;
    std::string buf;
    size_t pos = 0;
};

}  // namespace

void HttpClient::drop_all() {
    for (auto &k : pool) net.close(k.h);
    pool.clear();
}

Response HttpClient::once(const Request &req, const std::string &fp, const HttpOptions &opt, bool &retry) {
    Response r;
    r.url = req.url;
    const Url &u = req.url;
    bool tls = u.scheme == "https";
    std::string key = (tls ? "s:" : "p:") + u.host + ":" + std::to_string(u.real_port()) + "|" + fp;
    long h = -1;
    bool reused = false;
    for (size_t i = 0; i < pool.size(); i++)
        if (pool[i].key == key) {
            h = pool[i].h;
            pool.erase(pool.begin() + (long)i);
            reused = true;
            break;
        }
    if (h < 0) {
        h = net.open(u.host, u.real_port(), tls, fp.empty() ? u.site() : fp);
        if (h < 0) {
            // tls: bad certificate; plain: http refused by the firewall (https-only); firewall: a "deny" rule
            r.error = h == -ETIMEDOUT ? "timeout" : h == -EKEYREJECTED || h == -EBADMSG ? "tls" : h == -EPROTO ? "plain" : h == -ENOENT ? "unknown"
                      : h == -ECONNREFUSED ? "refused" : h == -EACCES || h == -EPERM ? "blocked" : h == -EHOSTUNREACH ? "firewall" : "net";
            return r;
        }
    }
    std::string q = req.method + " " + u.request_target() + " HTTP/1.1\r\nHost: " + u.host;
    if (u.port) q += ":" + std::to_string(u.port);
    q += "\r\nUser-Agent: " + opt.user_agent + "\r\nAccept: " + req.accept + "\r\nAccept-Language: en-US,en;q=0.5\r\nAccept-Encoding: gzip, deflate\r\n";
    // the referrer goes only to the same site, and only its origin
    if (!req.referrer.empty()) {
        Url from = parse_url(req.referrer);
        if (from.valid && same_site(from, u)) q += "Referer: " + from.origin() + "/\r\n";
    }
    std::string ck = cookies.header(fp, u);
    if (!ck.empty()) q += "Cookie: " + ck + "\r\n";
    // like Firefox (and Tor Browser) over https: some sites (Facebook) refuse a page asked without them
    if (u.scheme == "https" && req.top_level) {
        Url from = req.referrer.empty() ? Url() : parse_url(req.referrer);
        std::string site = !from.valid ? "none" : from.origin() == u.origin() ? "same-origin" : same_site(from, u) ? "same-site" : "cross-site";
        q += "Upgrade-Insecure-Requests: 1\r\nSec-Fetch-Dest: document\r\nSec-Fetch-Mode: navigate\r\nSec-Fetch-Site: " + site + "\r\nSec-Fetch-User: ?1\r\n";
    }
    if (req.method == "POST" || req.method == "PUT" || req.method == "PATCH" || !req.body.empty()) {
        q += "Content-Type: " + (req.content_type.empty() ? std::string("application/x-www-form-urlencoded") : req.content_type) + "\r\n";
        q += "Content-Length: " + std::to_string(req.body.size()) + "\r\n";
    }
    q += "Connection: keep-alive\r\n\r\n";
    last_request = q;
    q += req.body;
    if (net.write(h, q.data(), q.size()) < 0) {
        net.close(h);
        if (reused) retry = true;
        r.error = "net";
        return r;
    }
    Reader rd(net, h, opt.timeout_ms);
    std::string line;
    for (;;) {
        if (!rd.line(line, 16384)) {
            net.close(h);
            if (reused) retry = true;
            r.error = "net";
            return r;
        }
        // HTTP/1.1 200 OK
        if (line.compare(0, 5, "HTTP/") != 0 || line.size() < 12) {
            net.close(h);
            r.error = "net";
            return r;
        }
        r.status = atoi(line.substr(9, 3).c_str());
        r.headers.clear();
        size_t total = 0;
        while (rd.line(line, 16384) && !line.empty()) {
            total += line.size();
            if (total > 131072 || r.headers.size() > 256) {
                net.close(h);
                r.error = "net";
                return r;
            }
            size_t c = line.find(':');
            if (c == std::string::npos) continue;
            r.headers.emplace(lower_ascii(trim(line.substr(0, c))), trim(line.substr(c + 1)));
        }
        if (r.status / 100 != 1) break;  // 100 Continue and friends
    }
    for (auto it = r.headers.equal_range("set-cookie"); it.first != it.second; ++it.first) cookies.store(fp, u, it.first->second);
    bool chunked = lower_ascii(r.header("transfer-encoding")).find("chunked") != std::string::npos;
    std::string cl = r.header("content-length");
    long length = cl.empty() || chunked ? -1 : atol(cl.c_str());
    bool no_body = req.method == "HEAD" || r.status == 204 || r.status == 304 || (r.status >= 300 && r.status < 400 && length < 0 && !chunked && false);
    bool keep = lower_ascii(r.header("connection")).find("close") == std::string::npos;
    std::string body;
    bool ok = true;
    auto step = [&](long done) {
        if (opt.progress && !opt.progress(done, length)) {
            r.error = "cancelled";
            return false;
        }
        return true;
    };
    if (no_body) {
    } else if (chunked) {
        for (;;) {
            if (!rd.line(line, 1024)) {
                ok = false;
                break;
            }
            long n = strtol(line.c_str(), nullptr, 16);
            if (n < 0 || body.size() + (size_t)n > opt.limit) {
                r.error = "too-big";
                ok = false;
                break;
            }
            if (n == 0) {
                while (rd.line(line, 16384) && !line.empty()) {
                }
                break;
            }
            long got = 0;
            while (got < n) {
                long k = rd.take(body, (size_t)(n - got));
                if (k <= 0) break;
                got += k;
            }
            if (got < n) {
                ok = false;
                break;
            }
            rd.line(line, 16);
            if (!step((long)body.size())) {
                ok = false;
                break;
            }
        }
    } else if (length >= 0) {
        if ((size_t)length > opt.limit) {
            r.error = "too-big";
            ok = false;
        } else
            while ((long)body.size() < length) {
                if (rd.take(body, (size_t)length - body.size()) <= 0) {
                    ok = false;
                    break;
                }
                if (!step((long)body.size())) {
                    ok = false;
                    break;
                }
            }
    } else {
        keep = false;
        while (rd.take(body, 65536) > 0) {
            if (body.size() > opt.limit) {
                r.error = "too-big";
                ok = false;
                break;
            }
            if (!step((long)body.size())) {
                ok = false;
                break;
            }
        }
    }
    if (ok && keep && pool.size() < 6) pool.push_back(Kept{key, h});
    else net.close(h);
    if (!ok && r.error.empty()) r.error = "net";
    std::string enc = lower_ascii(r.header("content-encoding"));
    if (ok && (enc == "gzip" || enc == "x-gzip" || enc == "deflate")) {
        bool fine;
        std::string plain = inflate_body(body, true, fine);
        if (!fine && enc == "deflate") plain = inflate_body(body, false, fine);  // raw deflate, as some servers send
        if (fine) body = plain.size() > opt.limit ? plain.substr(0, opt.limit) : plain;
    }
    r.body = std::move(body);
    return r;
}

Response HttpClient::fetch(Request req, const std::string &fp, const HttpOptions &opt) {
    Response r;
    for (int hop = 0; hop <= opt.max_redirects; hop++) {
        if (!req.url.valid || !req.url.http()) {
            r.error = "address";
            return r;
        }
        bool retry = false;
        std::string party = req.top_level ? req.url.site() : fp;
        r = once(req, party, opt, retry);
        if (retry) r = once(req, party, opt, retry);  // a kept connection the server had closed
        if (!r.error.empty()) return r;
        if (r.status == 301 || r.status == 302 || r.status == 303 || r.status == 307 || r.status == 308) {
            std::string loc = r.header("location");
            if (loc.empty()) return r;
            Url next = parse_url(loc, &req.url);
            if (!next.valid || !next.http()) {
                r.error = "address";
                return r;
            }
            if (!opt.stop_at.empty() && next.str().compare(0, opt.stop_at.size(), opt.stop_at) == 0) {  // the way back of a login
                r.error = "stop";
                r.url = next;
                return r;
            }
            if (req.url.scheme == "https" && next.scheme == "http" && !next.onion() && !opt.allow_downgrade) {
                r.error = "downgrade";
                r.url = next;
                return r;
            }
            strip_tracking(next);
            if (r.status == 303 || ((r.status == 301 || r.status == 302) && req.method == "POST")) {
                req.method = "GET";
                req.body.clear();
            }
            // the referrer goes only to the same site, and only its origin
            req.referrer = same_site(req.url, next) ? req.url.origin() + "/" : "";
            req.url = next;
            continue;
        }
        r.url = req.url;
        return r;
    }
    r.error = "redirects";
    return r;
}

}  // namespace web
