// Véu: addresses, cookies and the HTTP/1.1 client. The client is ours; the bytes go through a Transport, which
// in Shield OS is the system's TLS (through Tor or directly) and on the host a plain socket for the tests.
#pragma once
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace web {

// ---------------- URL ----------------

struct Url {
    std::string scheme, host, path = "/", query, fragment, opaque;  // opaque: everything after "about:", "data:", "mailto:"...
    int port = 0;                                                    // 0: the scheme's own
    bool valid = false, has_query = false;
    std::string str(bool with_fragment = true) const;
    std::string origin() const;  // https://host[:port]
    std::string site() const;    // registrable domain: example.com for www.example.com, example.co.uk
    int real_port() const { return port ? port : scheme == "https" ? 443 : 80; }
    bool http() const { return scheme == "http" || scheme == "https"; }
    bool onion() const;
    std::string request_target() const;  // path?query
};

// with base: resolves relative addresses. Hosts with letters outside ASCII are refused (lookalike domains).
Url parse_url(const std::string &text, const Url *base = nullptr);
// removes utm_*, fbclid, gclid and the other tracking parameters; true when something was removed
bool strip_tracking(Url &u);
std::string url_encode(const std::string &s, bool form = true);
std::string url_decode(const std::string &s, bool plus_is_space = true);
// what the address bar turns into an address: a search when it does not look like one
std::string address_from_input(const std::string &typed, const std::string &search_url);
bool same_site(const Url &a, const Url &b);
// data: URLs (images and style sheets written inside the page)
bool decode_data_url(const Url &u, std::string &mime, std::string &bytes);
std::string base64_decode(const std::string &s);
std::string base64_encode(const std::string &s);

// ---------------- cookies ----------------

// Only in memory and kept apart for each site you visit (first-party isolation): a cookie set while you read
// a.com never reaches b.com, even from the same tracker. Third-party cookies are refused.
class CookieJar {
public:
    void store(const std::string &first_party, const Url &from, const std::string &set_cookie);
    std::string header(const std::string &first_party, const Url &to) const;
    void clear() { jars.clear(); }
    size_t count() const;
    bool enabled = true;  // off (Ativar cookies): nothing is kept and nothing is sent

private:
    struct Cookie {
        std::string name, value, domain, path;
        bool host_only = true, secure = false;
    };
    std::map<std::string, std::vector<Cookie>> jars;
};

// ---------------- HTTP ----------------

class Transport {
public:
    virtual ~Transport() {}
    // a stream to host:port; isolation keeps sites apart in Tor. Negative errno on failure
    virtual long open(const std::string &host, int port, bool tls, const std::string &isolation) = 0;
    virtual long read(long h, char *buf, size_t n, int timeout_ms) = 0;  // 0 at the end, negative on errors
    virtual long write(long h, const char *buf, size_t n) = 0;
    virtual void close(long h) = 0;
};

struct Request {
    std::string method = "GET";
    Url url;
    std::string body, content_type, referrer;  // referrer: the page that asked
    std::string accept = "text/html,application/xhtml+xml,application/xml;q=0.9,*/*;q=0.8";
    bool top_level = false;  // the page itself: its site becomes the first party, also after redirects
};

struct Response {
    int status = 0;
    std::string error;  // empty when the server answered: net, tls, timeout, too-big, downgrade, redirects, address, cancelled
    std::multimap<std::string, std::string> headers;
    std::string body;
    Url url;  // after redirects
    std::string header(const std::string &name) const;
    std::string content_type() const;
};

struct HttpOptions {
    std::string user_agent = "Mozilla/5.0 (Windows NT 10.0; rv:140.0) Gecko/20100101 Firefox/140.0";  // the same as Tor Browser
    size_t limit = 8u << 20;
    int max_redirects = 10;
    int timeout_ms = 60000;
    bool allow_downgrade = false;  // https page redirecting to http
    std::string stop_at;           // a redirect to an address that starts with this is not followed: error "stop", url it
    std::function<bool(long done, long total)> progress;  // false cancels
};

class HttpClient {
public:
    HttpClient(Transport &t, CookieJar &jar) : net(t), cookies(jar) {}
    ~HttpClient() { drop_all(); }
    // first_party: the site of the page in the tab (cookies and Tor circuits are kept per first party)
    Response fetch(Request req, const std::string &first_party, const HttpOptions &opt);
    void drop_all();  // closes kept connections (new identity)
    // what was sent last, for the tests
    std::string last_request;

private:
    Transport &net;
    CookieJar &cookies;
    struct Kept {
        std::string key;
        long h;
    };
    std::vector<Kept> pool;
    Response once(const Request &req, const std::string &first_party, const HttpOptions &opt, bool &retry);
};

std::string inflate_body(const std::string &data, bool gzip_or_zlib, bool &ok);

}  // namespace web
