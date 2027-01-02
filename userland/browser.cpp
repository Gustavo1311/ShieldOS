// Shield OS - Véu, the browser (sxweb). Written from scratch in C++ (userland/web): HTML, CSS, layout, images,
// HTTP and a small JavaScript, all in this process. The system only gives the connection (Tor or direct, with the
// TLS of Android). No cache and no cookies are written to disk; history, favorites and shortcuts are kept in the
// person's data folder (anonymous tabs write no history).
// Each window (tab) is its own process: a page that breaks the engine closes only its tab.
#include "appwin.h"
#include "ulib.h"
#include "web/css.h"
#include "web/dom.h"
#include "web/image.h"
#include "web/js/js.h"
#include "web/layout.h"
#include "web/net.h"
#include "web/svg.h"
#include "web/text.h"

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstring>
#include <deque>
#include <ctime>
#include <map>
#include <memory>
#include <chrono>
#include <set>

using namespace web;

namespace {

const char *SEARCH = "https://html.duckduckgo.com/html/?q=%s";  // the version without scripts
const char *HOME = "about:veu";
const size_t MAX_SHEETS = 40, MAX_SHEET = 2u << 20, MAX_SCRIPTS = 60, MAX_SCRIPT = 8u << 20, MAX_IMAGE = 4u << 20;
const int MAX_SCRIPT_REQUESTS = 300;   // fetch and XMLHttpRequest of a page
const size_t MAX_LOCAL = 5u << 20;     // localStorage of a site

// ---------------- the connection: system calls ----------------

class ShieldTransport : public Transport {
public:
    int tor = 0;  // port of Tor, 0 for direct
    std::string identity = "1";
    bool doh = false;  // DNS seguro: without Tor, the app resolves the name by DNS over HTTPS ("|doh" in the key)
    long open(const std::string &host, int port, bool tls, const std::string &isolation) override {
        if (!tor && u::ends_with(host, ".onion")) return -EHOSTUNREACH;  // the name would go to the DNS
        return sys_conn_open(host.c_str(), port, tls ? 1 : 0, tor, (isolation + "#" + identity + (doh && !tor ? "|doh" : "")).c_str());
    }
    long read(long h, char *buf, size_t n, int timeout_ms) override { return sys_conn_read((int)h, buf, n, timeout_ms); }
    long write(long h, const char *buf, size_t n) override { return sys_conn_write((int)h, buf, n); }
    void close(long h) override { sys_conn_close((int)h); }
};

// ---------------- what is kept: shortcuts, favorites and history ----------------

// one file per list in /data/user/<name>/shield-browser, a line per entry and fields separated by tabs
struct Store {
    std::string dir;
    bool on = false;
    void open() {
        dir = "/data/user/" + u::username(sys_getuid()) + "/shield-browser";
        on = u::mkdir_p(dir, 0700) >= 0 || u::exists(dir);
    }
    static std::string field(const std::string &s) {
        std::string o = s.substr(0, 2048);
        for (auto &c : o)
            if (c == '\t' || c == '\n' || c == '\r') c = ' ';
        return o;
    }
    std::vector<std::vector<std::string>> read(const char *name) const {
        std::vector<std::vector<std::string>> out;
        std::string data;
        if (!on || u::read_file(dir + "/" + name, data) < 0) return out;
        for (auto &ln : u::split(data, '\n')) out.push_back(u::split(ln, '\t', false));
        return out;
    }
    static std::string line(const std::vector<std::string> &row) {
        std::string s;
        for (size_t i = 0; i < row.size(); i++) s += (i ? "\t" : "") + field(row[i]);
        return s + "\n";
    }
    int write(const char *name, const std::vector<std::vector<std::string>> &rows) const {
        if (!on) return -EROFS;
        std::string s;
        for (auto &r : rows) s += line(r);
        return u::write_file(dir + "/" + name, s, false, 0600);
    }
    int append(const char *name, const std::vector<std::string> &row) const {
        if (!on) return -EROFS;
        return u::write_file(dir + "/" + name, line(row), true, 0600);
    }
};

const size_t MAX_SHORTCUTS = 4, MAX_FAVORITES = 200, MAX_HISTORY = 500;

struct Shortcut {
    const char *name, *url, *color, *letter, *icon;
};
// the fixed ones: the icon of the site, which comes with the package (the colored initial if it is missing)
const char *ICONS = "/usr/share/veu/icones/";
const Shortcut DEFAULT_SHORTCUTS[] = {{"Instagram", "https://www.instagram.com/", "#D62976", "I", "instagram.png"},
                                      {"Facebook", "https://www.facebook.com/", "#1877F2", "f", "facebook.png"},
                                      {"DuckDuckGo", "https://html.duckduckgo.com/html/", "#DE5833", "D", "duckduckgo.png"}};
const size_t MAX_ICON = 512u << 10;

// ---------------- trackers ----------------

struct Blocklist {
    std::set<std::string> hosts;
    void load() {
        std::string data;
        if (u::read_file("/etc/veu/bloqueio", data) < 0) return;
        for (auto &ln : u::split(data, '\n')) {
            std::string t = u::lower(u::trim(ln));
            if (t.empty() || t[0] == '#') continue;
            if (u::starts_with(t, "*.")) t = t.substr(2);
            hosts.insert(t);
        }
    }
    // the person's own list (one domain per line)
    void load_extra(const std::vector<std::string> &domains) {
        for (auto &d : domains) {
            std::string t = u::lower(u::trim(d));
            if (u::starts_with(t, "*.")) t = t.substr(2);
            if (!t.empty()) hosts.insert(t);
        }
    }
    bool blocked(const std::string &host) const {
        std::string h = u::lower(host);
        for (;;) {
            if (hosts.count(h)) return true;
            size_t d = h.find('.');
            if (d == std::string::npos) return false;
            h = h.substr(d + 1);
        }
    }
};

// cuts the transparent (or white) edges of an icon, so every icon fills the same size (some come with a margin,
// some without)
Image trim_margins(const Image &in) {
    int x0 = in.w, y0 = in.h, x1 = -1, y1 = -1;
    for (int y = 0; y < in.h; y++)
        for (int x = 0; x < in.w; x++) {
            const uint8_t *p = &in.rgba[((size_t)y * in.w + x) * 4];
            if (p[3] >= 24 && !(p[0] >= 240 && p[1] >= 240 && p[2] >= 240)) {
                x0 = std::min(x0, x), x1 = std::max(x1, x);
                y0 = std::min(y0, y), y1 = std::max(y1, y);
            }
        }
    if (x1 < 0) return in;
    // a square around what is drawn, so the picture is not stretched
    int w = x1 - x0 + 1, h = y1 - y0 + 1, side = std::max(w, h);
    if (side >= in.w && side >= in.h) return in;
    Image o;
    o.w = o.h = side;
    o.rgba.assign((size_t)side * side * 4, 0);
    int ox = (side - w) / 2, oy = (side - h) / 2;
    for (int y = 0; y < h; y++)
        memcpy(&o.rgba[((size_t)(y + oy) * side + ox) * 4], &in.rgba[((size_t)(y + y0) * in.w + x0) * 4], (size_t)w * 4);
    return o;
}

std::string clean_text(const std::string &s) {
    // the frame uses \0, and the page view uses \n and \x1f between fields
    std::string o;
    o.reserve(s.size());
    for (unsigned char c : s) o += c < 0x20 ? ' ' : (char)c;
    return o;
}

std::string num(float v) {
    char b[32];
    if (std::fabs(v - std::round(v)) < 0.05f) snprintf(b, sizeof b, "%d", (int)std::lround(v));
    else snprintf(b, sizeof b, "%.1f", v);
    return b;
}

std::string hex32(uint32_t c) {
    char b[16];
    snprintf(b, sizeof b, "%08x", c);
    return b;
}

std::string esc(const std::string &s) {
    std::string o;
    for (char c : s) {
        if (c == '<') o += "&lt;";
        else if (c == '>') o += "&gt;";
        else if (c == '&') o += "&amp;";
        else if (c == '"') o += "&quot;";
        else o += c;
    }
    return o;
}

// ---------------- a page ----------------

// url(...) of the backgrounds of a style sheet, made absolute from where the sheet came
static void absolutize(Sheet &sh, const Url &base) {
    for (auto &r : sh.rules)
        for (auto &d : r.decls) {
            if (d.prop.compare(0, 10, "background") != 0 || d.value.find("url(") == std::string::npos) continue;
            size_t a = d.value.find("url(");
            size_t b = d.value.find(')', a);
            if (b == std::string::npos) continue;
            std::string in = trim(d.value.substr(a + 4, b - a - 4));
            if (in.size() >= 2 && (in[0] == '"' || in[0] == '\'') && in.back() == in[0]) in = in.substr(1, in.size() - 2);
            if (u::starts_with(lower(in), "data:")) continue;
            Url abs = parse_url(in, &base);
            if (abs.valid) d.value = d.value.substr(0, a) + "url(\"" + abs.str() + "\")" + d.value.substr(b + 1);
        }
}

struct Picture {
    bool loaded = false, failed = false, sent = false;
    bool source = false;        // only painted into backgrounds: the window never gets it
    int id = -1, w = 0, h = 0;  // natural size
    Image img;                  // scaled for the screen
};

class Browser;

struct Page {
    bool dark = false;          // an internal page drawn in the dark theme: its paper is dark too
    std::string url;  // as shown
    Url u;
    std::unique_ptr<Document> doc;
    std::vector<Sheet> sheets;
    LayoutResult lay;
    std::string raw;  // the bytes, for -s
    std::vector<std::string> blocked;  // what was not loaded: trackers, frames, media
    std::map<Node *, std::string> image_src;
    std::map<Node *, std::string> bg_src;     // background-image of each element, absolute
    std::map<std::string, Node *> ids;        // id -> element, for <use href="#..."> of inline drawings
    bool ids_ready = false;
    size_t bg_bytes = 0;                      // backgrounds painted to the size of their boxes
    std::map<std::string, Picture> pictures;  // by address
    std::unique_ptr<js::Engine> js;
    std::vector<std::string> console;
    std::string first_party;
    bool scripts = false;
    std::set<Node *> ran;  // the <script> elements already run (or left out): the others were added by scripts
    size_t script_count = 0;
    float scroll_to = 0;
    int token = 0;
    // each <iframe> of a site: a page of its own, loaded by a Browser of its own (the same code), drawn in its box
    std::map<Node *, std::shared_ptr<Browser>> frames;
    std::map<Node *, std::string> frame_src;  // the address each one was loaded from
};

struct Field {
    Node *node = nullptr;
    std::string value;
};

class Browser {
public:
    ShieldTransport net;
    CookieJar cookies;
    std::unique_ptr<HttpClient> http;
    Blocklist block;
    Metrics metrics;
    bool direct = false, tor_failed = false, all_js = false, images_all = true;
    // a computer of development (host/tools/page_shot) brings the pages by another way: nothing else uses it
    std::function<Response(const Url &, bool top, const std::string &method, const std::string &body, const std::string &ctype)> transport;
    bool js_restricted = false;  // JavaScript com restrição: see start_scripts
    bool https_only = false;     // Modo somente HTTPS: a site without HTTPS does not open, not even after asking
    std::string download_dir;    // Pasta de download (empty: ~/Download)
    // the ad blocker: on or off, the sites where it is off, and the domains the person blocks too
    bool block_on = true, hide_cookie_banners = false, save_direct = false;
    // Bloquear anúncios que abrem outra aba; and Mostrar atalhos do Véu on the home page
    bool block_tabs = true, show_defaults = true;
    bool tapping = false;  // a tap of the person is being handled: only then may a page open a tab
    std::function<void(const std::string &)> on_new_tab;  // a tab the page asked for and the person allowed
    // the login window of Email (--login): the address that starts with login_back is not opened, it goes to on_login
    std::string login_back;
    std::function<void(const std::string &)> on_login;
    bool forgets() const { return anon || !login_back.empty(); }  // nothing of the sites is kept after the tab
    int tab_notice_token = -1;  // the page whose blocked tab was already told
    std::set<std::string> block_allowed;
    Blocklist mine;
    std::string tor_conf;  // the Tor configuration of the person (bridges, exit country), given before Tor starts
    bool tor_starting = false;  // Tor is being started right now
    int tor_pct = 0;            // how far Tor is while it starts, 0 to 100
    bool dark = false;          // the internal pages (home, errors...) in the dark theme
    bool anon = false;          // anonymous tab: Tor only, no history
    const Store *store = nullptr;  // the window's lists; none in the Terminal
    std::string request;        // a veu-atalho: link asked the window for a screen
    std::function<void(const Page &)> on_visit;  // a page from a site opened (for the history)
    std::set<std::string> js_sites;  // only in memory
    // localStorage of the sites (full JavaScript): normal tabs keep it in armazenamento/<site>, anonymous tabs
    // only here, until the tab closes
    std::map<std::string, std::map<std::string, std::string>> local_storage;
    std::set<std::string> local_dirty;  // sites to write at the next safe point
    int script_requests = 0;            // fetch and XMLHttpRequest of this page
    Page page;
    std::vector<std::string> back_list, forward_list;
    std::string notice, error_title, error_text;
    std::string magnet;  // a magnet link tapped on the page, for the window to download
    float width = 400;
    int next_image = 1, tokens = 0;
    int64_t win = 0;
    std::string pending_nav;  // from scripts: done after they return
    int pending_hist = 0;
    std::function<void(const std::string &)> progress;  // what to show while loading
    std::function<void(js::Engine &)> on_script;  // page_shot: each new engine of a page (to trace it)
    std::function<void(const std::string &, std::string &)> on_code;  // page_shot: each script run (name, code it may change)
    int load_pct = 0;  // how far the page is, 0 to 100: the thin yellow bar under the search bar
    std::function<bool()> cancelled;
    // Find in page: what is looked for, where it is in the drawing, and the one on the screen
    struct FindHit {
        size_t op;
        float x, y, w, h;
    };
    std::string find_q;
    std::vector<FindHit> found;
    int found_at = -1;

    Browser() {
        http.reset(new HttpClient(net, cookies));
        block.load();
    }

    // a frame of the page of parent: it asks the network, the cookies and the blocker of the parent
    Browser *frame_parent = nullptr;
    Node *frame_node = nullptr;  // its <iframe> in the page of the parent
    explicit Browser(Browser *parent, Node *iframe) : frame_parent(parent), frame_node(iframe) {
        http.reset(new HttpClient(net, cookies));
        direct = parent->direct, anon = parent->anon, all_js = parent->all_js, images_all = parent->images_all;
        js_restricted = parent->js_restricted, https_only = parent->https_only, login_back = parent->login_back;
        on_script = parent->on_script, on_code = parent->on_code;
    }
    Browser &root() { return frame_parent ? frame_parent->root() : *this; }
    CookieJar &jar() { return root().cookies; }
    int new_image_id() { return frame_parent ? frame_parent->new_image_id() : next_image++; }

    // a tracker or ad of the list (or of the person's list), from another site than the page, on a site not allowed
    bool should_block(const std::string &host, const std::string &site, const Page &p) const {
        if (frame_parent) return frame_parent->should_block(host, site, p);
        if (!block_on || block_allowed.count(p.first_party) || site == p.u.site()) return false;
        return block.blocked(host) || mine.blocked(host);
    }

    // the blocker of tabs works on this page (the blocker is on, and the site is not one of the allowed)
    bool tabs_blocked() const { return block_on && block_tabs && !block_allowed.count(page.first_party); }
    // an address of the list of ads (or of the person's), from another site
    bool ad_address(const Url &to) const { return !frame_parent && to.valid && !to.host.empty() && to.site() != page.u.site() && (block.blocked(to.host) || mine.blocked(to.host)); }
    // a tab an ad tried to open: kept in what was blocked on the page, and said once per page
    void tab_blocked(const std::string &to) {
        if (page.blocked.size() < 2000) page.blocked.push_back(u::tr("aba de anúncio: ") + to.substr(0, 500));
        if (tab_notice_token != page.token) notice = u::tr("Aba de anúncio bloqueada.");
        tab_notice_token = page.token;
    }

    // ----- Tor -----
    bool ensure_net(std::string &why) {
        if (direct && !anon) {
            net.tor = 0;
            return true;
        }
        if (net.tor > 0) return true;
        static Browser *self;
        self = this;
        struct Starting {
            bool &on;
            explicit Starting(bool &v) : on(v) { on = true; }
            ~Starting() { on = false; }
        } starting(tor_starting);
        tor_pct = 0;
        if (progress) progress(u::tr("Conectando à rede tor"));
        sys_tor_config(tor_conf.c_str());  // the bridges and exit country of the person, read by Tor when it starts
        int r = u::tor_start(
            [](long done, long total) {
                self->tor_pct = total > 0 ? (int)std::min(100L, std::max(0L, done * 100 / total)) : 0;
                if (self->progress) self->progress(u::fmt(u::tr("Conectando à rede Tor... %ld%%"), (long)self->tor_pct));
                return self->cancelled && self->cancelled() ? 0 : 1;
            },
            [] {
                if (self->progress) self->progress(u::tr("Instalando o Tor, só desta vez..."));
                return u::run({"/bin/spi", "install", std::string("tor-") + u::arch()}, -1, -1, -1, -1);
            });
        if (r > 0) {
            net.tor = r;
            return true;
        }
        if (r == -ENOPKG) why = u::fmt(u::tr("O Tor não está instalado. No Terminal: spi install tor-%s"), u::arch());
        else if (r == -EBADMSG) why = u::fmt(u::tr("O Tor foi recusado porque a assinatura não confere. No Terminal: spi install --reinstall tor-%s"), u::arch());
        else if (r == -EINTR) why = u::tr("Cancelado.");
        else why = u::tr("Não foi possível conectar à rede Tor. Nada foi carregado: o seu endereço não foi revelado.");
        return false;
    }

    // Tor starts again with the configuration of now, at the next page
    void restart_tor() {
        http->drop_all();
        if (net.tor > 0) sys_tor_stop();
        net.tor = 0;
    }

    void new_identity() {
        http->drop_all();
        cookies.clear();
        js_sites.clear();
        local_storage.clear();
        local_dirty.clear();
        back_list.clear();
        forward_list.clear();
        net.identity = std::to_string(atoi(net.identity.c_str()) + 1);  // new Tor circuits and TLS sessions
        page = Page();
    }

    // ----- fetching -----
    Response get(const Url &u, bool top, const std::string &method = "GET", const std::string &body = "", const std::string &ctype = "") {
        if (frame_parent && u.scheme != "data") return frame_parent->frame_get(*this, u, top, method, body, ctype);
        if (transport && u.scheme != "data") return transport(u, top, method, body, ctype);
        Response r;
        if (u.scheme == "data") {
            std::string mime;
            if (!decode_data_url(u, mime, r.body)) r.error = "address";
            else {
                r.status = 200;
                r.headers.emplace("content-type", mime);
            }
            r.url = u;
            return r;
        }
        if (u.scheme == "file") {
            r.url = u;
            int e = u::read_file(url_decode(u.path, false), r.body);
            if (e < 0) {
                r.error = "file";
                return r;
            }
            r.status = 200;
            std::string p = u::lower(u.path);
            r.headers.emplace("content-type", u::ends_with(p, ".png")   ? "image/png"
                                              : u::ends_with(p, ".jpg") || u::ends_with(p, ".jpeg") ? "image/jpeg"
                                              : u::ends_with(p, ".gif") ? "image/gif"
                                              : u::ends_with(p, ".css") ? "text/css"
                                              : u::ends_with(p, ".txt") ? "text/plain"
                                              : "text/html");
            return r;
        }
        std::string why;
        if (u.onion() && direct && !anon) {  // never asked to the DNS
            r.error = "tor";
            r.body = u::tr("Endereços .onion só abrem pelo Tor. Ative em Ajustes > Rede Tor.");
            return r;
        }
        if (!ensure_net(why)) {
            r.error = "tor";
            r.body = why;
            return r;
        }
        Request q;
        q.url = u;
        q.method = method;
        q.body = body;
        q.content_type = ctype;
        q.top_level = top;
        if (!top) {
            q.referrer = page.u.str(false);
            q.accept = "*/*";
        }
        HttpOptions o;
        o.limit = top ? MAX_PAGE : MAX_IMAGE;
        if (top) o.stop_at = login_back;
        if (top) load_pct = std::max(load_pct, 5);
        if (progress) progress(u::fmt(u::tr("Conectando a %s..."), u.host.c_str()));
        o.progress = [this, top](long done, long total) {
            // the page itself is 5 to 60% of the bar; without its size it creeps on slowly
            if (top && done > 0) load_pct = std::max(load_pct, total > 0 ? (int)(5 + 55 * done / total) : (int)std::min(55L, 5 + done / 20000));
            if (progress && done > 0) progress(total > 0 ? u::fmt(u::tr("Carregando... %ld%%"), done * 100 / total) : u::fmt(u::tr("Carregando... %s"), u::human_size((uint64_t)done).c_str()));
            return !(cancelled && cancelled());
        };
        return http->fetch(q, top ? std::string() : page.first_party, o);
    }

    // what a frame asks (its document: top; its scripts, pictures, fetch): the same way and cookies as the page
    Response frame_get(Browser &f, const Url &u, bool top, const std::string &method, const std::string &body, const std::string &ctype) {
        if (frame_parent) return frame_parent->frame_get(f, u, top, method, body, ctype);
        Response r;
        r.url = u;
        if (!u.http()) {  // no files nor other schemes inside a frame
            r.error = "address";
            return r;
        }
        if (transport) return transport(u, top, method, body, ctype);
        std::string why;
        if ((u.onion() && direct && !anon) || !ensure_net(why)) {
            r.error = "tor";
            r.body = why;
            return r;
        }
        Request q;
        q.url = u;
        q.method = method;
        q.body = body;
        q.content_type = ctype;
        q.top_level = top;
        q.referrer = (top ? page.u : f.page.u).str(false);
        if (!top) q.accept = "*/*";
        HttpOptions o;
        o.limit = top ? MAX_PAGE : MAX_IMAGE;
        o.progress = [this](long, long) { return !(cancelled && cancelled()); };
        return http->fetch(q, top ? std::string() : f.page.first_party, o);
    }

    std::string error_message(const Response &r, const Url &u) {
        const std::string &e = r.error;
        if (e == "tor") return r.body;
        if (e == "tls") return u::fmt(u::tr("O certificado de %s não é válido: a conexão pode estar sendo interceptada. A página não foi aberta."), u.host.c_str());
        if (e == "unknown") return u::fmt(u::tr("O site %s não foi encontrado."), u.host.c_str());
        if (e == "refused") return u::fmt(u::tr("O site %s recusou a conexão."), u.host.c_str());
        if (e == "timeout") return u::tr("O site demorou demais para responder.");
        if (e == "plain") return u::tr("O firewall do sistema só permite conexões com criptografia (https-only). Para mudar, no Terminal: fw https-only no");
        if (e == "firewall") return u::fmt(u::tr("O firewall do sistema bloqueia %s."), u.host.c_str());
        if (e == "blocked") return u::tr("A rede está desligada nas chaves de privacidade, ou o Véu não tem permissão de rede.");
        if (e == "too-big") return u::tr("A página é grande demais (mais de 8 MB).");
        if (e == "downgrade") return u::tr("O site tentou levar você para uma versão sem criptografia, e o Véu recusou.");
        if (e == "redirects") return u::tr("O site redireciona demais.");
        if (e == "cancelled") return u::tr("Cancelado.");
        if (e == "address") return u::tr("Endereço inválido.");
        if (e == "file") return u::tr("Não foi possível ler o arquivo.");
        return u::tr("Não foi possível conectar ao site.");
    }

    // ----- loading a page -----
    // returns false when it ended on an error page; fallback: an http address tried first as https
    bool load(std::string address, const std::string &method = "GET", const std::string &body = "", bool record = true, bool plain_ok = false) {
        if (!login_back.empty() && address.compare(0, login_back.size(), login_back) == 0) {  // the login is done
            if (on_login) on_login(address);
            return true;
        }
        if (!page.url.empty() && record) {
            back_list.push_back(page.url);
            if (back_list.size() > 100) back_list.erase(back_list.begin());
            forward_list.clear();
        }
        Url u = parse_url(address);
        if (u.valid) strip_tracking(u);
        Page next;
        next.token = ++tokens;
        if (u.scheme == "about" || address.compare(0, 6, "about:") == 0) {
            next.url = address;
            next.u = u;
            std::string html = about(lower(u.opaque.empty() ? address.substr(6) : u.opaque));
            show_html(next, html);
            if (preload_local()) relayout();
            return true;
        }
        if (!u.valid || (!u.http() && u.scheme != "file" && u.scheme != "data")) return fail(next, address, u::tr("Endereço inválido."));
        // https first: plain http only after asking, and .onion (Tor already encrypts it)
        if (u.scheme == "http" && !u.onion() && !plain_ok) {
            Url s = u;
            s.scheme = "https";
            if (s.port == 80) s.port = 0;
            Response r = get(s, true, method, body);
            if (r.error.empty() || r.error == "tor" || r.error == "cancelled") return finish(next, s, r);
            next.url = u.str();
            next.u = u;
            std::string html = "<title>" + esc(u::tr("Sem criptografia")) + "</title><h2>" + esc(u::tr("Este site não tem conexão segura")) + "</h2><p>" +
                               esc(u::fmt(u::tr("%s não respondeu com HTTPS. Sem criptografia, o que você vê e envia pode ser lido e alterado no caminho."), u.host.c_str())) +
                               "</p><p>" +
                               (https_only ? esc(u::tr("O Modo somente HTTPS está ligado em Ajustes > Privacidade e segurança."))
                                           : "<a href=\"veu-plain:" + esc(u.str()) + "\">" + esc(u::tr("Abrir mesmo assim, sem criptografia")) + "</a>") +
                               "</p>";
            show_html(next, html);
            return false;
        }
        next.url = u.str();
        Response r = get(u, true, method, body);
        return finish(next, u, r);
    }

    bool fail(Page &next, const std::string &address, const std::string &why) {
        next.url = address;
        next.u = parse_url(address);
        std::string html = "<title>" + esc(u::tr("Não abriu")) + "</title><h2>" + esc(u::tr("A página não abriu")) + "</h2><p>" + esc(why) + "</p><p><small>" +
                           esc(address) + "</small></p>";
        show_html(next, html);
        return false;
    }

    bool finish(Page &next, const Url &u, Response &r) {
        if (r.error == "stop") {  // a redirect to the way back of the login
            if (on_login) on_login(r.url.str());
            return true;
        }
        if (!r.error.empty()) return fail(next, u.str(), error_message(r, u));
        next.u = r.url;
        next.url = r.url.str();
        next.raw = r.body;
        std::string ct = lower(r.content_type());
        if (ct.empty() || ct.find("html") != std::string::npos || ct.find("xml") != std::string::npos) {
            next.doc = parse_html(r.body, r.header("content-type"));
        } else if (ct.compare(0, 5, "text/") == 0 || ct.find("json") != std::string::npos || ct.find("javascript") != std::string::npos) {
            next.doc = parse_html("<pre>" + esc(to_utf8(r.body, sniff_charset(r.body, r.header("content-type")))) + "</pre>");
            next.doc->title = u.path;
        } else if (ct.compare(0, 6, "image/") == 0) {
            // an image opened by itself: you asked for it, so it loads
            next.doc = parse_html("<body style=\"margin:0\"><img src=\"" + esc(next.url) + "\" style=\"max-width:100%\">");
            next.doc->title = u::basename(u.path);
            Picture p;
            if (decode_image(r.body, p.img)) {
                p.loaded = true;
                p.w = (int)std::lround(p.img.w / p.img.density);
                p.h = (int)std::lround(p.img.h / p.img.density);
                p.id = new_image_id();
                p.img = downscale(p.img, (int)(width * 2), 4096);
                next.pictures[next.url] = std::move(p);
            }
        } else {
            std::string name = u::basename(url_decode(u.path, false));
            if (name.empty()) name = "arquivo";
            std::string html = "<title>" + esc(name) + "</title><h2>" + esc(name) + "</h2><p>" +
                               esc(u::fmt(u::tr("Arquivo de %s (%s). O Véu não mostra este tipo."), u::human_size(r.body.size()).c_str(), ct.c_str())) +
                               "</p><p><a href=\"veu-save:" + esc(name) + "\">" + esc(u::tr("Salvar em Download")) + "</a></p>";
            std::string raw = r.body;
            show_html(next, html);
            page.raw = raw;
            if (save_direct) save_download(name);  // Salvar arquivos sem perguntar
            return true;
        }
        if (r.status >= 400 && next.doc->title.empty()) next.doc->title = u::fmt(u::tr("Erro %d"), r.status);
        build(next);
        page = std::move(next);
        start_scripts();
        relayout();
        std::string plain = noscript_fallback();
        // the page may draw itself a little later (timers, answers of XMLHttpRequest: Microsoft, Yahoo): a few
        // moments of its timers before deciding it drew nothing
        for (int round = 0; !plain.empty() && page.js && round < 6; round++) {
            page.js->run_timers(page.js->now() + 500);
            page.js->collect();
            run_added_scripts();
            if (page.js->dirty) {
                page.js->dirty = false;
                restyle();
                relayout();
            }
            if (!pending_nav.empty()) break;  // the script goes to another page by itself: that decides
            plain = noscript_fallback();
        }
        if (!plain.empty() && fallbacks < 2) {
            // the scripts made nothing to see and the page itself points to its version without scripts: that one
            fallbacks++;
            bool ok = load(plain, "GET", "", false);
            fallbacks--;
            return ok;
        }
        sync_frames();
        scroll_to_fragment();
        if (images_all && !page.image_src.empty()) {  // Carregar imagens sempre
            load_all_images();
            relayout();
        }
        if (on_visit) on_visit(page);
        return true;
    }

    int fallbacks = 0;
    // <noscript><meta http-equiv="refresh" content="0; url=..."> of a page whose scripts left it empty: that address
    std::string noscript_fallback() {
        if (!page.scripts || !page.doc) return "";
        // the scripts work on the page (they changed it): it is drawing itself, maybe slowly (Apple loads its
        // modules one after another), as in the browsers, where JavaScript on means <noscript> is never followed
        if (page.js && page.js->changes > 0) return "";
        std::string target;
        walk(page.doc->root, [&](Node *n) {
            if (!target.empty()) return false;
            if (!n->is("noscript")) return true;
            std::string inner = n->text_content();  // its content may be kept as text by the parser
            std::unique_ptr<Document> frag;
            if (!inner.empty() && inner.find("<meta") != std::string::npos) frag = parse_html(inner);
            auto look = [&](Node *root) {
                walk(root, [&](Node *m) {
                    if (target.empty() && m->is("meta") && lower(m->get("http-equiv")) == "refresh") {
                        std::string c = m->get("content");
                        size_t at = lower(c).find("url=");
                        if (at != std::string::npos) {
                            std::string u = trim(c.substr(at + 4));
                            while (!u.empty() && (u[0] == '"' || u[0] == '\'')) u.erase(0, 1);
                            while (!u.empty() && (u.back() == '"' || u.back() == '\'')) u.pop_back();
                            target = u;
                        }
                    }
                    return target.empty();
                });
            };
            look(n);
            if (frag) look(frag->root);
            return false;
        });
        if (target.empty()) return "";
        Url t = parse_url(target, &page.u);
        if (!t.valid || !t.http() || t.str() == page.u.str()) return "";
        // only when the page shows (almost) nothing
        size_t texts = 0, pictures = 0;
        for (const Op &o : page.lay.ops) {
            if (o.kind == Op::Text) texts += o.text.size();
            if (o.kind == Op::Image || o.kind == Op::Field) pictures++;
        }
        if (texts > 40 || pictures > 1) return "";
        return t.str();
    }

    void show_html(Page &next, const std::string &html) {
        // the dark theme goes last, over the colors of each page
        next.doc = parse_html(!dark ? html : html + "<style>body{background:#222226;color:#fff}a,.g a,.e a{color:#fff}.p{background:#3a3a42;color:#fff}.m{border-color:#56565e}</style>");
        next.first_party = "veu";
        next.dark = dark;
        build(next);
        page = std::move(next);
        relayout();
    }

    // the address of the picture of an <img>: the best of its srcset (and of the <source> of its <picture>) for the
    // width of the screen in device pixels, then src; data-src and data-srcset of pages that load pictures late
    std::string image_address(Node *n) const {
        float want = std::max(320.f, width * 2.5f);  // the phone draws about 2.5 device pixels per CSS pixel
        auto best = [&](const std::string &set) -> std::string {
            std::string pick, biggest;
            float pick_v = 1e9f, big_v = -1;
            for (auto &part : u::split(set, ',', false)) {
                std::string t = trim(part);
                if (t.empty()) continue;
                size_t sp = t.find_first_of(" \t\n");
                std::string url = sp == std::string::npos ? t : t.substr(0, sp), d = sp == std::string::npos ? "" : trim(t.substr(sp));
                float v = 1;
                if (!d.empty()) {
                    v = (float)atof(d.c_str());
                    if (d.back() == 'x') v *= width;  // 2x: twice the width of the page
                    if (v <= 0) v = width;
                } else v = width;
                if (v >= want && v < pick_v) pick = url, pick_v = v;
                if (v > big_v) biggest = url, big_v = v;
            }
            return pick.empty() ? biggest : pick;
        };
        auto usable = [](const std::string &type) {
            std::string t = lower(type);
            return t.empty() || t == "image/png" || t == "image/jpeg" || t == "image/jpg" || t == "image/gif" || t == "image/webp" || t == "image/svg+xml";
        };
        if (n->parent && n->parent->is("picture"))
            for (Node *c : n->parent->kids) {
                if (c == n) break;
                if (!c->is("source") || !usable(c->get("type"))) continue;
                std::string m = lower(c->get("media"));
                if (!m.empty()) {
                    MediaEnv env;
                    env.width = width;
                    if (parse_css("@media " + m + "{a{color:red}}", env).rules.empty()) continue;
                }
                std::string set = c->has("srcset") ? c->get("srcset") : c->get("data-srcset");
                std::string got = best(set);
                if (!got.empty()) return got;
            }
        std::string src = n->get("src");
        bool placeholder = src.empty() || u::starts_with(lower(src), "data:image/gif") || (u::starts_with(lower(src), "data:image/svg") && src.size() < 300);
        std::string set = n->get("srcset");
        if (set.empty() && placeholder) set = n->get("data-srcset");
        std::string got = best(set);
        if (!got.empty()) return got;
        if (placeholder) {
            for (const char *k : {"data-src", "data-lazy-src", "data-original"})
                if (!n->get(k).empty()) return n->get(k);
        }
        return src;
    }

    // styles and what the page refers to
    void build(Page &p) {
        Document &d = *p.doc;
        if (p.first_party.empty()) p.first_party = p.u.site();
        Url base = p.u;
        if (!d.base_url.empty()) {
            Url b = parse_url(d.base_url, &p.u);
            if (b.valid) base = b;
        }
        p.u = p.u;
        MediaEnv env;
        env.width = width;
        p.sheets.clear();
        p.scripts = all_js || js_sites.count(p.first_party) > 0;
        if (p.scripts) p.sheets.push_back(parse_css("noscript{display:none}", env));
        // Ocultar avisos de cookies: the usual boxes of consent, hidden before they are laid out
        if (hide_cookie_banners)
            p.sheets.push_back(parse_css("[id*=cookie-banner],[class*=cookie-banner],[id*=cookie-consent],[class*=cookie-consent],[id*=cookie-notice],"
                                         "[class*=cookie-notice],[id*=cookiebanner],[class*=cookiebanner],.cc-window,#onetrust-banner-sdk,#onetrust-consent-sdk,"
                                         "#CybotCookiebotDialog,.fc-consent-root{display:none !important}",
                                         env));
        std::vector<Node *> styles;
        walk(d.root, [&](Node *n) {
            if (p.scripts && n->is("noscript")) return false;  // with scripts its styles are not for this page (body{display:none}...)
            if (n->is("style") || (n->is("link") && lower(n->get("rel")).find("stylesheet") != std::string::npos && lower(n->get("rel")).find("alternate") == std::string::npos))
                styles.push_back(n);
            if (n->is("img") || (n->is("input") && lower(n->get("type")) == "image")) {
                // no address (src="" or none): nothing to fetch, not the page itself again
                std::string a = trim(n->is("img") ? image_address(n) : n->get("src"));
                Url iu = a.empty() ? Url() : parse_url(a, &base);
                if (iu.valid) {
                    p.image_src[n] = iu.str();
                    if (!p.u.host.empty() && should_block(iu.host, iu.site(), p)) p.blocked.push_back(u::tr("rastreador: ") + iu.str());
                }
            }
            if (n->is("iframe") || n->is("frame") || n->is("video") || n->is("audio") || n->is("embed") || n->is("object")) {
                std::string src = n->get("src");
                if (src.empty()) src = n->get("data");
                p.blocked.push_back(n->tag + ": " + (src.empty() ? std::string("-") : parse_url(src, &base).str()));
            }
            return true;
        });
        int fetched = 0;
        for (Node *n : styles) {
            if (p.sheets.size() >= MAX_SHEETS) break;
            if (n->is("style")) {
                std::string media = lower(n->get("media"));
                if (!media.empty() && media.find("screen") == std::string::npos && media.find("all") == std::string::npos) continue;
                std::vector<std::string> imports;
                p.sheets.push_back(parse_css(n->text_content(), env, &imports));
                absolutize(p.sheets.back(), base);
                for (auto &im : imports) fetch_sheet(p, parse_url(im, &base), env, fetched, 1);
                continue;
            }
            std::string media = lower(n->get("media"));
            if (!media.empty() && media.find("screen") == std::string::npos && media.find("all") == std::string::npos && media.find("width") == std::string::npos) continue;
            fetch_sheet(p, parse_url(n->get("href"), &base), env, fetched, 0);
        }
        std::vector<const Sheet *> sp;
        for (auto &s : p.sheets) sp.push_back(&s);
        apply_styles(d, sp, env);
        collect_backgrounds(p);
    }

    // the elements with a picture in the background (and that are shown), with its address
    void collect_backgrounds(Page &p) {
        p.bg_src.clear();
        if (!p.doc) return;
        walk(p.doc->root, [&](Node *n) {
            if (n->type != NodeType::Element || !n->style) return true;
            if (n->style->display == Display::None) return false;
            if (n->style->bg_image.empty() || p.bg_src.size() >= 400) return true;
            Url iu = parse_url(n->style->bg_image, &p.u);
            if (!iu.valid || !(iu.http() || iu.scheme == "data" || iu.scheme == "file")) return true;
            if (iu.http() && !p.u.host.empty() && should_block(iu.host, iu.site(), p)) return true;
            p.bg_src[n] = iu.str();
            return true;
        });
    }

    void fetch_sheet(Page &p, const Url &u, const MediaEnv &env, int &fetched, int depth) {
        if (!u.valid || fetched >= (int)MAX_SHEETS || depth > 2) return;
        if (should_block(u.host, u.site(), p)) {
            p.blocked.push_back(u::tr("rastreador: ") + u.str());
            return;
        }
        if (u.scheme == "file" && p.u.scheme != "file") return;  // sites cannot read your files
        fetched++;
        Response r = get(u, false);
        if (!r.error.empty() || r.status != 200 || r.body.size() > MAX_SHEET) return;
        std::vector<std::string> imports;
        p.sheets.push_back(parse_css(to_utf8(r.body, "utf-8"), env, &imports));
        absolutize(p.sheets.back(), u);
        for (auto &im : imports) fetch_sheet(p, parse_url(im, &u), env, fetched, depth + 1);
    }

    // ----- images -----
    ImageInfo info(Node *n) {
        ImageInfo i;
        if (n->is("svg")) return inline_svg(n);
        auto s = page.image_src.find(n);
        if (s == page.image_src.end()) return i;
        auto p = page.pictures.find(s->second);
        if (p == page.pictures.end() || !p->second.loaded) return i;
        i.loaded = true;
        i.width = p->second.w;
        i.height = p->second.h;
        i.id = p->second.id;
        return i;
    }

    // an <svg> written in the page: drawn at the size CSS gives it (or its own), sharper than that
    ImageInfo inline_svg(Node *n) {
        ImageInfo none;
        if (!n->style || page.bg_bytes > (64u << 20)) return none;
        const ComputedStyle &st = *n->style;
        float w, h;
        svg_size(n, w, h);
        float cw = !st.width.autom && st.width.pct == 0 ? st.width.px : -1, ch = !st.height.autom && st.height.pct == 0 ? st.height.px : -1;
        if (w <= 0 || h <= 0) {  // no size of its own: the viewBox gives the proportion, 24px the size of an icon
            float vw, vh;
            Node tmp;
            tmp.set("viewbox", n->get("viewbox"));
            svg_size(&tmp, vw, vh);
            w = vw > 0 ? vw : 24, h = vh > 0 ? vh : 24;
        }
        if (cw > 0 && ch > 0) w = cw, h = ch;
        else if (cw > 0) h = h * cw / w, w = cw;
        else if (ch > 0) w = w * ch / h, h = ch;
        if (w < 1 || h < 1 || w > 4096 || h > 4096) return none;
        float scale = std::min(2.5f, 1024 / std::max(w, h));
        int W = std::max(1, (int)std::lround(w * scale)), H = std::max(1, (int)std::lround(h * scale));
        char key[96];
        snprintf(key, sizeof key, "svg\x1f%p %d %d %08x", (void *)n, W, H, (unsigned)st.color);
        auto have = page.pictures.find(key);
        if (have == page.pictures.end()) {
            if (!page.ids_ready) {
                page.ids.clear();
                walk(page.doc->root, [&](Node *k) {
                    if (k->type == NodeType::Element && k->has("id")) page.ids.emplace(k->get("id"), k);
                    return true;
                });
                page.ids_ready = true;
            }
            Picture pic;
            auto find = [this](const std::string &id) -> const Node * {
                auto f = page.ids.find(id);
                return f == page.ids.end() ? nullptr : f->second;
            };
            if (render_svg(n, W, H, pic.img, st.color, find)) {
                bool any = false;
                for (size_t k = 3; k < pic.img.rgba.size() && !any; k += 4) any = pic.img.rgba[k] != 0;
                pic.loaded = any;
                pic.failed = !any;
                pic.w = (int)std::lround(w), pic.h = (int)std::lround(h);
                if (any) pic.id = new_image_id();
                page.bg_bytes += pic.img.rgba.size();
                if (!any) pic.img.rgba.clear();
            } else pic.failed = true;
            have = page.pictures.emplace(key, std::move(pic)).first;
        }
        if (!have->second.loaded) return none;
        none.loaded = true;
        none.width = have->second.w, none.height = have->second.h;
        none.id = have->second.id;
        return none;
    }

    bool load_image(Node *n) {
        auto s = page.image_src.find(n);
        if (s == page.image_src.end()) return false;
        return load_picture(s->second);
    }

    bool load_picture(const std::string &src) {
        Picture &pic = page.pictures[src];
        if (pic.loaded || pic.failed) return pic.loaded;
        Url u = parse_url(src);
        if (should_block(u.host, u.site(), page)) {
            pic.failed = true;  // a tracker stays blocked even when tapped
            notice = u::tr("Esta imagem vem de um rastreador e continua bloqueada.");
            return false;
        }
        if (u.scheme == "file" && page.u.scheme != "file") {
            pic.failed = true;
            return false;
        }
        Response r = get(u, false);
        if (!r.error.empty() || r.status != 200 || !decode_image(r.body, pic.img)) {
            pic.failed = true;
            if (!r.error.empty() && r.error != "cancelled") notice = u::tr("A imagem não carregou.");
            return false;
        }
        pic.loaded = true;
        pic.w = (int)std::lround(pic.img.w / pic.img.density);  // the CSS size (an SVG is drawn sharper)
        pic.h = (int)std::lround(pic.img.h / pic.img.density);
        pic.id = new_image_id();
        pic.img = downscale(pic.img, (int)(width * 2), 4096);
        return true;
    }

    // every picture of the page, in the order of the page (the top first), each address once
    void load_all_images() {
        std::vector<std::string> order;  // <img> and backgrounds, as they come in the page
        std::set<std::string> seen, of_img;
        walk(page.doc->root, [&](Node *n) {
            auto i = page.image_src.find(n);
            if (i != page.image_src.end()) {
                of_img.insert(i->second);
                if (seen.insert(i->second).second) order.push_back(i->second);
            }
            auto b = page.bg_src.find(n);
            if (b != page.bg_src.end() && seen.insert(b->second).second) order.push_back(b->second);
            return true;
        });
        for (size_t k = 0; k < order.size(); k++) {
            if (cancelled && cancelled()) break;
            load_pct = std::max(load_pct, (int)(75 + 25 * k / order.size()));  // the pictures: 75 to 100%
            if (progress) progress(u::fmt(u::tr("Carregando imagens... %zu de %zu"), k + 1, order.size()));
            if (load_picture(order[k]) && !of_img.count(order[k])) page.pictures[order[k]].source = true;
        }
    }

    // the background of a box, painted to its size (CSS pixels) from its picture: where it goes, its size and repeat
    ImageInfo background(Node *n, float bw, float bh) {
        ImageInfo none;
        auto s = page.bg_src.find(n);
        if (s == page.bg_src.end() || !n->style) return none;
        auto it = page.pictures.find(s->second);
        if (it == page.pictures.end() || !it->second.loaded) return none;
        const Picture &src = it->second;
        const ComputedStyle &st = *n->style;
        float nw = (float)std::max(1, src.w), nh = (float)std::max(1, src.h), tw = nw, th = nh;
        if (st.bg_size == 1 || st.bg_size == 2) {
            float k = st.bg_size == 1 ? std::max(bw / nw, bh / nh) : std::min(bw / nw, bh / nh);
            tw = nw * k, th = nh * k;
        } else if (st.bg_size == 3) {
            tw = st.bg_w.autom ? -1 : st.bg_w.of(bw);
            th = st.bg_h.autom ? -1 : st.bg_h.of(bh);
            if (tw < 0 && th < 0) tw = nw, th = nh;
            else if (tw < 0) tw = th * nw / nh;
            else if (th < 0) th = tw * nh / nw;
        }
        if (tw < 0.5f || th < 0.5f || bw < 1 || bh < 1) return none;
        float px = st.bg_pos[0].px + st.bg_pos[0].pct * (bw - tw) / 100, py = st.bg_pos[1].px + st.bg_pos[1].pct * (bh - th) / 100;
        float scale = std::min(2.5f, std::sqrt(1.2e6f / (bw * bh)));  // what the window takes in one go
        int W = std::max(1, (int)std::lround(bw * scale)), H = std::max(1, (int)std::lround(bh * scale));
        char key[200];
        snprintf(key, sizeof key, "\x1f%d %d %.2f %.2f %.2f %.2f %d%d", W, H, tw, th, px, py, (int)st.bg_rx, (int)st.bg_ry);
        std::string k = s->second + key;
        auto have = page.pictures.find(k);
        if (have == page.pictures.end()) {
            if (page.bg_bytes > (64u << 20)) return none;  // enough for one page
            const Image &im = src.img;
            if (im.w <= 0 || im.h <= 0) return none;
            Picture out;
            out.img.w = W, out.img.h = H;
            out.img.rgba.assign((size_t)W * H * 4, 0);
            bool any = false;
            std::vector<int> col((size_t)W, -1);
            for (int x = 0; x < W; x++) {
                float u = (x + 0.5f) / scale - px;
                if (st.bg_rx) u = std::fmod(u, tw), u = u < 0 ? u + tw : u;
                else if (u < 0 || u >= tw) continue;
                col[(size_t)x] = std::min(im.w - 1, (int)(u / tw * im.w));
            }
            for (int y = 0; y < H; y++) {
                float v = (y + 0.5f) / scale - py;
                if (st.bg_ry) v = std::fmod(v, th), v = v < 0 ? v + th : v;
                else if (v < 0 || v >= th) continue;
                int sy = std::min(im.h - 1, (int)(v / th * im.h));
                const uint8_t *row = &im.rgba[(size_t)sy * im.w * 4];
                uint8_t *dst = &out.img.rgba[(size_t)y * W * 4];
                for (int x = 0; x < W; x++)
                    if (col[(size_t)x] >= 0) {
                        memcpy(dst + x * 4, row + col[(size_t)x] * 4, 4);
                        any |= row[col[(size_t)x] * 4 + 3] != 0;
                    }
            }
            out.loaded = any;
            out.failed = !any;  // nothing of the picture falls in the box
            out.w = W, out.h = H;
            if (any) out.id = new_image_id();
            page.bg_bytes += out.img.rgba.size();
            if (!any) out.img.rgba.clear();
            have = page.pictures.emplace(k, std::move(out)).first;
        }
        if (!have->second.loaded) return none;
        none.loaded = true;
        none.width = have->second.w, none.height = have->second.h;
        none.id = have->second.id;
        return none;
    }

    // ----- frames -----
    static std::string origin_of(const Page &p) { return p.u.http() ? p.u.origin() : "null"; }
    // the target origin of postMessage: "*", "/" (the same as the sender) or the origin the receiver must have
    static bool origin_ok(const std::string &target, const std::string &from, const std::string &to) {
        if (target == "*") return true;
        if (target == "/") return from == to;
        Url t = parse_url(target);
        return t.valid && t.http() && t.origin() == to;
    }

    void message_from_frame(Browser &f, const std::string &json, const std::string &target) {
        if (!page.js || !origin_ok(target, origin_of(f.page), origin_of(page))) return;
        page.js->deliver_message(json, origin_of(f.page), 2, f.frame_node);
    }

    static bool connected(Node *n, Node *root) {
        while (n && n != root) n = n->parent;
        return n == root;
    }

    // loads the frames of the page (after its scripts ran): the <iframe> of http(s) addresses, not trackers, up to
    // 6; those removed or moved to another address go away. Frames of frames stay blocked, and with JavaScript com
    // restrição there are none (as before)
    // the frames load in the tick after the page is sent (the page shows first, "Carregando..." in their boxes)
    bool frames_due = false;

    void sync_frames(bool now = false) {
        if (frame_parent || !page.doc || !page.js || js_restricted) return;
        // only frames that show (in the layout, larger than 2x2: hidden ones are trackers and helpers like a
        // logout, heavy and never seen), and one of each address
        std::map<Node *, const Hit *> shown;
        for (auto &h : page.lay.hits)
            if (h.node && h.node->is("iframe") && h.w > 2 && h.h > 2) shown[h.node] = &h;
        std::map<Node *, std::string> want;
        std::set<std::string> seen;
        walk(page.doc->root, [&](Node *n) {
            if (n->is("iframe") && n->has("src") && want.size() < 6 && shown.count(n)) {
                Url u = parse_url(trim(n->get("src")), &page.u);
                if (u.valid && u.http() && !should_block(u.host, u.site(), page) && seen.insert(u.str()).second) want[n] = u.str();
            }
            return true;
        });
        bool any = false;
        for (auto it = page.frames.begin(); it != page.frames.end();) {
            auto w = want.find(it->first);
            if (w == want.end() || w->second != page.frame_src[it->first]) {
                page.frame_src.erase(it->first);
                it = page.frames.erase(it);
                any = true;
            } else ++it;
        }
        for (auto &kv : want) {
            if (page.frames.count(kv.first)) continue;
            if (!now) {  // later, from tick()
                frames_due = true;
                continue;
            }
            Node *n = kv.first;
            auto f = std::make_shared<Browser>(this, n);
            f->width = 300;
            for (auto &h : page.lay.hits)
                if (h.node == n) f->width = std::max(40.f, h.w);
            page.frames[n] = f;
            page.frame_src[n] = kv.second;
            int token = page.token;
            auto t0 = std::chrono::steady_clock::now();
            f->load(kv.second, "GET", "", false);
            others_wait(f.get(), ms_since(t0));  // the page did not wait for the frame: its time-outs neither
            if (page.token != token || !page.js) return;  // the page itself moved on meanwhile
            page.js->dispatch(n, "load", false);
            any = true;
        }
        if (any) {
            page.js->collect();
            restyle();
            relayout();
        }
    }

    // the Browser of the document of n: this one, or one of its frames
    Browser &owner(Node *n) {
        Node *r = n;
        while (r && r->parent) r = r->parent;
        for (auto &kv : page.frames)
            if (kv.second->page.doc && kv.second->page.doc->root == r) return *kv.second;
        return *this;
    }

    // the timers of this page (not of its frames) wait ms more: the time another page ran. The browsers run a
    // frame apart from the page around it; here one runs at a time, and a time-out of one (Apple: the widget
    // that must answer in some seconds) does not count the time the other took
    void wait_timers(long ms) {
        if (ms <= 0 || !page.js) return;
        for (auto &t : page.js->timers) t.at += ms;
    }

    void others_wait(Browser *busy, long ms) {
        Browser &top = root();
        if (&top != busy) top.wait_timers(ms);
        for (auto &kv : top.page.frames)
            if (kv.second.get() != busy) kv.second->wait_timers(ms);
    }

    static long ms_since(std::chrono::steady_clock::time_point t0) {
        return (long)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    }

    // timers of the page and of its frames, then what they changed; when the next one is due (-1: none)
    long tick(long ahead = 0) {
        long next = -1;
        auto soonest = [&](long t) {
            if (t >= 0) next = next < 0 ? t : std::min(next, t);
        };
        bool framed = !page.frames.empty() || frame_parent;
        if (page.js && !page.js->timers.empty()) {
            auto t0 = std::chrono::steady_clock::now();
            soonest(page.js->run_timers(page.js->now() + ahead));
            after_scripts();
            if (framed) others_wait(this, ms_since(t0));
        }
        if (frames_due) {  // the page was sent with the frames still to load: now
            frames_due = false;
            size_t had = page.frames.size();
            sync_frames(true);
            if (page.frames.size() != had) changed = true;
            soonest(0);
        }
        bool moved = false;
        std::vector<std::shared_ptr<Browser>> fs;
        for (auto &kv : page.frames) fs.push_back(kv.second);
        for (auto &f : fs) {
            f->changed = false;
            soonest(f->tick(ahead));
            if (f->changed) moved = true;
        }
        if (moved) relayout();
        return next;
    }

    bool has_timers() const {
        if (frames_due || (page.js && !page.js->timers.empty())) return true;
        for (auto &kv : page.frames)
            if (kv.second->has_timers()) return true;
        return false;
    }

    // the pictures of the page and of its frames
    void each_picture(const std::function<void(Picture &)> &fn) {
        for (auto &kv : page.pictures) fn(kv.second);
        for (auto &kv : page.frames) kv.second->each_picture(fn);
    }

    // ----- scripts -----
    void start_scripts() {
        if (!page.scripts || !page.doc) return;
        js::Page jp;
        jp.doc = page.doc.get();
        jp.url = page.url;
        jp.log = [this](const std::string &s) {
            // a line repeated many times would push the rest out: keep it once
            if (page.console.size() < 200 &&
                std::find(page.console.begin(), page.console.end(), s) == page.console.end())
                page.console.push_back(s);
        };
        jp.alert = [this](const std::string &s) { notice = s.substr(0, 300); };
        jp.slow = [this] {  // a long script: the window shows it works (frames ask the tab), and may stop it
            Browser &r = root();
            if (r.progress) r.progress(u::tr("Carregando..."));
            return !(r.cancelled && r.cancelled());
        };
        // restricted: a page moves (or goes back) only right after a tap of the person
        jp.restricted = js_restricted;
        jp.navigate = [this](const std::string &s) {
            if (!js_restricted || tapping) pending_nav = s;
        };
        jp.resolve = [this](const std::string &s) {
            Url r = parse_url(s, &page.u);
            return r.valid ? r.str() : s;
        };
        jp.history = [this](int d) {
            if (!js_restricted || tapping) pending_hist = d;
        };
        // window.open: blocked with the blocker of tabs on; otherwise a new tab, only from a tap of the person
        jp.open_window = [this](const std::string &s) {
            if (js_restricted) return;  // restricted: no other tabs at all
            if (tabs_blocked()) tab_blocked(s);
            else if (tapping && on_new_tab && parse_url(s).valid && parse_url(s).http()) on_new_tab(s);
        };
        // postMessage between this page and its frames (or the page around this frame)
        jp.framed = frame_parent != nullptr;
        jp.post_parent = [this](const std::string &json, const std::string &target) {
            if (frame_parent) frame_parent->message_from_frame(*this, json, target);
        };
        jp.post_frame = [this](Node *n, const std::string &json, const std::string &target) {
            auto it = page.frames.find(n);
            if (it == page.frames.end() || !it->second->page.js) return;  // not loaded (yet): lost, as with a blank frame
            Browser &f = *it->second;
            if (!origin_ok(target, origin_of(page), origin_of(f.page))) return;
            f.page.js->deliver_message(json, origin_of(page), 1);
        };
        // modules (import): from the network like the scripts; with restriction only those of the site itself
        jp.load_module = [this](const std::string &url, std::string &code) {
            Url mu = parse_url(url, &page.u);
            if (!mu.valid || should_block(mu.host, mu.site(), page)) return false;
            if (js_restricted && mu.site() != page.first_party) return false;
            if (mu.scheme == "file" && page.u.scheme != "file") return false;
            Response r = get(mu, false);
            if (!r.error.empty() || r.status != 200 || r.body.size() > MAX_SCRIPT) return false;
            code = to_utf8(r.body, "utf-8");
            return true;
        };
        // the full JavaScript: network and storage, kept like the rest of the tab (Tor, first party, trackers out)
        if (!js_restricted) {
            script_requests = 0;
            jp.fetch = [this](Request &q) {
                Response r;
                if (++script_requests > MAX_SCRIPT_REQUESTS || !(q.url.http() || (q.url.scheme == "file" && page.u.scheme == "file"))) {
                    r.error = "address";
                    return r;
                }
                if (should_block(q.url.host, q.url.site(), page)) {
                    if (page.blocked.size() < 200) page.blocked.push_back(u::tr("rastreador: ") + q.url.str());
                    r.error = "blocked";
                    return r;
                }
                if (https_only && q.url.scheme == "http" && page.u.scheme == "https") {
                    r.error = "downgrade";
                    return r;
                }
                return get(q.url, false, q.method, q.body, q.content_type);
            };
            jp.cookie_get = [this] { return jar().header(page.first_party, page.u); };
            jp.cookie_set = [this](const std::string &c) {
                if (page.u.http()) jar().store(page.first_party, page.u, c);
            };
            const std::string site = page.first_party;
            if (!site.empty()) {
                jp.storage = true;
                auto &mine = load_local(site);
                for (auto &kv : mine) jp.local.push_back(kv);
                jp.store = [this, site](const std::string &k, const std::string *v) {
                    auto &mine = local_storage[site];
                    if (k.empty() && !v) mine.clear();
                    else if (!v) mine.erase(k);
                    else {
                        size_t used = 0;
                        for (auto &kv : mine) used += kv.first.size() + kv.second.size();
                        if (used + k.size() + v->size() > MAX_LOCAL) return;  // 5 MB a site, like other browsers
                        mine[k] = *v;
                    }
                    local_dirty.insert(site);
                };
            }
        }
        js::Limits lim;
        if (js_restricted) lim.steps = 10000000, lim.timers = 50;
        else lim.memory = 160u << 20;  // the full JavaScript: apps as big as Apple's (its login is a frame with its own)
        page.js.reset(new js::Engine(jp, lim));
        page.js->ready_state = "loading";  // until DOMContentLoaded (jQuery and others wait for it)
        if (on_script) on_script(*page.js);
        std::vector<Node *> scripts, modules;
        walk(page.doc->root, [&](Node *n) {
            if (n->is("script")) {
                std::string t = lower(n->get("type"));
                if (t == "module") modules.push_back(n);  // after the others, in order, like defer
                else if ((t.empty() || t.find("javascript") != std::string::npos) && !n->has("nomodule")) scripts.push_back(n);  // nomodule: for browsers without modules
            }
            return true;
        });
        scripts.insert(scripts.end(), modules.begin(), modules.end());
        walk(page.doc->root, [&](Node *n) {  // every script of the page counts as seen, even those of other kinds
            if (n->is("script")) page.ran.insert(n);
            return true;
        });
        // in the browsers the parser puts the rest of the page in while the scripts run: what comes after a
        // script reaches the MutationObservers it made (Apple reads its data so), then their callbacks run
        std::vector<Node *> order;
        std::map<Node *, size_t> at;
        walk(page.doc->root, [&](Node *n) {
            at[n] = order.size();
            order.push_back(n);
            return true;
        });
        size_t classic = scripts.size() - modules.size();
        for (size_t i = 0; i < scripts.size(); i++) {
            run_script(scripts[i]);
            if (i >= classic || !page.js || !page.js->observing) continue;
            size_t from = at[scripts[i]] + 1, to = i + 1 < classic ? at[scripts[i + 1]] : order.size();
            for (size_t k = from; k < to && k < order.size(); k++) page.js->node_parsed(order[k]);
            page.js->run_timers(page.js->now());
        }
        page.js->ready_state = "interactive";
        page.js->dispatch(page.doc->root, "readystatechange", false);
        page.js->dispatch(page.doc->root, "DOMContentLoaded");
        page.js->ready_state = "complete";
        page.js->dispatch(page.doc->root, "readystatechange", false);
        page.js->dispatch(nullptr, "load", false);
        page.js->collect();
        run_added_scripts();
        save_local();
    }

    /** Runs one <script> (its file, or its text); false when it was not run (blocked, not downloaded, too many). */
    bool run_script(Node *n) {
        if (!page.js || page.script_count++ >= MAX_SCRIPTS) return false;
        bool module = lower(n->get("type")) == "module";
        std::string code, name = "inline";
        if (n->has("src")) {
            Url su = parse_url(n->get("src"), &page.u);
            if (!su.valid) return false;
            if (should_block(su.host, su.site(), page)) {
                page.blocked.push_back(u::tr("rastreador: ") + su.str());
                return false;
            }
            if (js_restricted && su.site() != page.first_party) {  // restricted: only the scripts of the site itself
                page.blocked.push_back(u::tr("script de outro site: ") + su.str());
                return false;
            }
            if (su.scheme == "file" && page.u.scheme != "file") return false;
            load_pct = std::max(load_pct, 60);  // the scripts: 60 to 75%
            if (progress) progress(u::tr("Carregando scripts..."));
            Response r = get(su, false);
            if (!r.error.empty() || r.status != 200 || r.body.size() > MAX_SCRIPT) return false;
            code = to_utf8(r.body, "utf-8");
            name = su.str();
        } else code = n->text_content();
        if (on_code) on_code(name, code);
        page.js->current_script = module ? nullptr : n;  // document.currentScript (null in modules, like the standard)
        if (module) {
            // a module runs once: the one of a <script src> goes in the list of import, so an import of the same
            // address later (Vite: a chunk imports the entry) gets its exports and does not run it again
            std::string mu = name == "inline" ? page.u.str(false) : parse_url(name).str(false);
            js::Value mods = page.js->get(js::Value(page.js->global), "__modules");
            if (name != "inline" && mods.obj() && mods.o->props.count(mu)) {
                page.js->current_script = nullptr;
                return true;
            }
            js::Obj *ns = page.js->make(js::Kind::Plain, nullptr);
            if (name != "inline" && mods.obj()) page.js->define(mods.o, mu, js::Value(ns));
            page.js->run_module(code, mu, ns);
        } else page.js->run(code, name);
        page.js->current_script = nullptr;
        page.js->collect();
        return true;
    }

    /** The <script> elements scripts put in the page (loaders of the main code: Microsoft, Yahoo, most sites built
     * with webpack): run in order, then their onload (or onerror), until no new one shows up. <link> elements get
     * their load event here too. */
    void run_added_scripts() {
        for (int round = 0; page.js && page.doc && round < 20; round++) {
            std::vector<Node *> fresh, links;
            walk(page.doc->root, [&](Node *n) {
                if (n->is("script") && !page.ran.count(n)) fresh.push_back(n);
                if (n->is("link") && !page.ran.count(n) && n->has("href")) links.push_back(n);
                return true;
            });
            if (fresh.empty() && links.empty()) return;
            bool any = false;
            // <link> (style sheets, preloads): their load event, which loaders wait for (Vite's import() of a page
            // part, onload="this.rel='stylesheet'"); the sheet itself is fetched at the next layout
            for (Node *n : links) {
                page.ran.insert(n);
                std::string rel = lower(n->get("rel"));
                if (rel.find("stylesheet") == std::string::npos && rel.find("preload") == std::string::npos) continue;
                any = true;
                page.js->dispatch(n, "load", false);
                page.js->collect();
            }
            for (Node *n : fresh) {
                if (!n->has("src") && trim(n->text_content()).empty()) continue;  // its text may still come: looked at again later
                page.ran.insert(n);
                any = true;
                std::string t = lower(n->get("type"));
                bool js = t.empty() || t == "module" || t.find("javascript") != std::string::npos;
                if (!js) continue;  // data (JSON), templates
                bool ok = run_script(n);
                if (n->has("src")) page.js->dispatch(n, ok ? "load" : "error", false);
                page.js->collect();
            }
            if (!any) return;
        }
    }

    // ----- localStorage of the sites -----
    static std::string escape_field(const std::string &s) {
        std::string o;
        for (char c : s) {
            if (c == '%' || c == '\t' || c == '\n' || c == '\r') o += u::fmt("%%%02X", (unsigned char)c);
            else o += c;
        }
        return o;
    }

    static std::string unescape_field(const std::string &s) {
        std::string o;
        for (size_t i = 0; i < s.size(); i++) {
            if (s[i] == '%' && i + 2 < s.size()) {
                o += (char)strtol(s.substr(i + 1, 2).c_str(), nullptr, 16);
                i += 2;
            } else o += s[i];
        }
        return o;
    }

    std::string local_file(const std::string &site) const {
        std::string name;
        for (char c : site) name += (isalnum((unsigned char)c) || c == '.' || c == '-') ? c : '_';
        return store->dir + "/armazenamento/" + name;
    }

    std::map<std::string, std::string> &load_local(const std::string &site) {
        auto it = local_storage.find(site);
        if (it != local_storage.end()) return it->second;
        auto &mine = local_storage[site];
        std::string data;
        if (!forgets() && store && store->on && u::read_file(local_file(site), data) >= 0)
            for (auto &ln : u::split(data, '\n')) {
                size_t tab = ln.find('\t');
                if (tab != std::string::npos) mine[unescape_field(ln.substr(0, tab))] = unescape_field(ln.substr(tab + 1));
            }
        return mine;
    }

    // writes what changed (normal tabs only; anonymous ones forget it with the tab)
    void save_local() {
        if (local_dirty.empty()) return;
        std::set<std::string> sites;
        sites.swap(local_dirty);
        if (forgets() || !store || !store->on) return;
        u::mkdir_p(store->dir + "/armazenamento", 0700);
        for (auto &site : sites) {
            std::string data;
            for (auto &kv : local_storage[site]) data += escape_field(kv.first) + "\t" + escape_field(kv.second) + "\n";
            if (data.empty()) sys_unlink(local_file(site).c_str());
            else u::write_file(local_file(site), data, false, 0600);
        }
    }

    // Apagar histórico (and on closing, if asked): the localStorage of every site
    void forget_local() {
        local_storage.clear();
        local_dirty.clear();
        if (store && store->on) u::remove_tree(store->dir + "/armazenamento");
    }

    // after scripts changed the document
    void restyle() {
        if (!page.doc) return;
        MediaEnv env;
        env.width = width;
        // <style> elements made by scripts count too
        std::vector<Sheet> extra;
        std::vector<const Sheet *> sp;
        for (auto &s : page.sheets) sp.push_back(&s);
        walk(page.doc->root, [&](Node *n) {
            if (page.scripts && n->is("noscript")) return false;  // as when the page came: its styles are not for this page
            if (n->is("style") && n->js_id && extra.size() < 20) extra.push_back(parse_css(n->text_content(), env));
            return true;
        });
        for (auto &s : extra) {
            absolutize(s, page.u);
            sp.push_back(&s);
        }
        apply_styles(*page.doc, sp, env);
        collect_backgrounds(page);
        // images added by scripts
        walk(page.doc->root, [&](Node *n) {
            if (n->is("img") && !page.image_src.count(n)) {
                std::string a = trim(image_address(n));
                Url iu = a.empty() ? Url() : parse_url(a, &page.u);
                if (iu.valid) page.image_src[n] = iu.str();
            }
            return true;
        });
    }

    bool changed = false;  // the window has to be drawn again
    void relayout() {
        changed = true;
        if (!page.doc) return;
        LayoutConfig c;
        c.width = width;
        c.metrics = &metrics;
        page.ids_ready = false;  // scripts may have changed the ids
        c.image = [this](Node *n) { return info(n); };
        c.background = [this](Node *n, float w, float h) { return background(n, w, h); };
        c.image_label = u::tr("Imagem (toque para carregar)");
        c.frame_label = u::tr("Bloqueado: %s");
        c.frame = [this](Node *n) -> const LayoutResult * {
            auto it = page.frames.find(n);
            return it != page.frames.end() && it->second->page.doc ? &it->second->page.lay : nullptr;
        };
        c.frame_wait = u::tr("Carregando...");
        c.frame_coming = [this](Node *n) {  // a frame sync_frames will load (the same test, without the layout)
            if (frame_parent || !page.js || js_restricted || page.frames.count(n) || !n->has("src")) return false;
            Url u = parse_url(trim(n->get("src")), &page.u);
            return u.valid && u.http() && !should_block(u.host, u.site(), page);
        };
        page.lay = layout(*page.doc, c);
        // a frame drawn wider or narrower than its page was laid out for: laid out again to its box
        bool again = false;
        for (auto &h : page.lay.hits) {
            auto it = page.frames.find(h.node);
            if (it == page.frames.end() || std::fabs(it->second->width - h.w) < 1 || h.w < 40) continue;
            it->second->width = h.w;
            it->second->relayout();
            again = true;
        }
        if (again) page.lay = layout(*page.doc, c);
        if (!find_q.empty()) {  // the drawing changed: the matches move with it
            int at = found_at;
            find(find_q);
            if (at >= 0 && at < (int)found.size()) found_at = at;
        }
    }

    // looks for q (letters A-Z without case) in the texts of the drawing; the first match is the current one
    void find(const std::string &q) {
        find_q = q;
        found.clear();
        found_at = -1;
        std::string lq = lower(q);
        if (lq.empty()) return;
        for (size_t i = 0; i < page.lay.ops.size() && found.size() < 2000; i++) {
            const Op &op = page.lay.ops[i];
            if (op.kind != Op::Text || op.text.size() < lq.size()) continue;
            std::string lt = lower(op.text);
            bool bold = op.flags & 1;
            float full = metrics.width(op.text, op.family, bold, op.size), k = full > 0 ? op.w / full : 1;
            for (size_t p = lt.find(lq); p != std::string::npos; p = lt.find(lq, p + lq.size())) {
                float x = op.x + metrics.width(op.text.substr(0, p), op.family, bold, op.size) * k;
                float w = metrics.width(op.text.substr(p, lq.size()), op.family, bold, op.size) * k;
                found.push_back({i, x, op.y - op.size * 0.95f, std::max(w, 2.f), op.size * 1.25f});
            }
        }
        if (!found.empty()) found_at = 0;
    }

    void clear_find() {
        find_q.clear();
        found.clear();
        found_at = -1;
    }

    void scroll_to_fragment() {
        page.scroll_to = 0;
        if (page.u.fragment.empty() || !page.doc) return;
        std::string id = url_decode(page.u.fragment, false);
        Node *target = nullptr;
        walk(page.doc->root, [&](Node *n) {
            if (target) return false;
            if (n->type == NodeType::Element && (n->get("id") == id || (n->is("a") && n->get("name") == id))) target = n;
            return true;
        });
        if (!target) return;
        for (auto &h : page.lay.hits)
            if (h.node == target) page.scroll_to = h.y;
        // an anchor without a tap area: the first text below it
        if (page.scroll_to == 0)
            for (Node *x = target; x && page.scroll_to == 0; x = x->kids.empty() ? nullptr : x->kids[0])
                for (auto &h : page.lay.hits)
                    if (h.node == x) page.scroll_to = h.y;
    }

    // ----- internal pages -----
    std::string about(const std::string &which) {
        std::string mode = direct ? u::tr("Direto: o seu endereço IP fica visível para os sites.") : u::tr("Tor: os sites não veem o seu endereço IP.");
        if (which == "bloqueados") {
            std::string h = "<title>" + esc(u::tr("Bloqueados")) + "</title><h2>" + esc(u::tr("O que não foi carregado")) + "</h2>";
            if (back_list.empty() || blocked_of_last.empty()) h += "<p>" + esc(u::tr("Nada foi bloqueado na página anterior.")) + "</p>";
            else {
                h += "<ul>";
                for (auto &b : blocked_of_last) h += "<li>" + esc(b) + "</li>";
                h += "</ul>";
            }
            if (!console_of_last.empty()) {
                h += "<h3>" + esc(u::tr("Mensagens dos scripts")) + "</h3><pre>";
                for (auto &c : console_of_last) h += esc(c) + "\n";
                h += "</pre>";
            }
            return h;
        }
        if (which == "sobre") {
            std::string h = "<title>" + esc(u::tr("Sobre o Véu")) + "</title><style>body{font-family:sans-serif} .m{padding:10px;border:1px solid #ccc;border-radius:8px}</style>";
            h += "<h1>Véu</h1><p>" + esc(u::tr("Um navegador feito do zero para o Shield OS, pensado para privacidade, segurança e anonimato.")) + "</p>";
            h += "<p class=m><b>" + esc(u::tr("Conexão")) + ":</b> " + esc(mode) + "</p>";
            h += "<h3>" + esc(u::tr("O que o Véu faz por você")) + "</h3><ul>";
            for (const char *t : {"Sem cache e sem cookies no disco: fechar a aba apaga os cookies dela.",
                                  "Histórico, favoritos e atalhos ficam só neste aparelho. Abas anônimas não gravam histórico.",
                                  "Cada aba tem os seus cookies, separados por site, e cookies de terceiros são recusados.",
                                  "A mesma identificação do Tor Browser para todos: tela, idioma e fuso iguais.",
                                  "Rastreadores conhecidos, quadros (iframe), vídeos e fontes da web não carregam.",
                                  "Imagens só carregam quando você toca nelas.",
                                  "JavaScript desligado. Ligado num site, ele não tem rede nem armazenamento.",
                                  "Parâmetros de rastreio (utm_, fbclid...) saem dos endereços."})
                h += "<li>" + esc(u::tr(t)) + "</li>";
            h += "</ul><h3>" + esc(u::tr("O que ele não faz")) + "</h3><p>" +
                 esc(u::tr("Sites que dependem de JavaScript moderno podem não funcionar. O Tor esconde o seu endereço, mas o que você digita num site continua indo para ele.")) +
                 "</p><p><small>man veu</small></p>";
            return h;
        }
        return home();
    }

    // the home page: a white page with the shortcuts in a centered grid of three columns, and + after them.
    // Each shortcut shows the icon of its site; without one, a colored circle with the initial.
    std::string home() {
        std::string h = "<title>Véu</title><style>"
                        "body{margin:0;background:#fff;font-family:sans-serif}"
                        ".g{width:300px;margin:16vh auto 0 auto;border-collapse:collapse}"
                        ".g td{width:92px;padding:10px 4px;text-align:center;vertical-align:top}"
                        ".g a{color:#000;text-decoration:none;font-size:13px}"
                        ".c{display:inline-block;width:48px;height:48px;line-height:48px;border-radius:50%;color:#fff;font-size:22px;font-weight:bold;text-align:center}"
                        ".i{width:48px;height:48px}"
                        ".p{background:#eceff1;color:#5f6368}"
                        ".e{text-align:center;margin-top:20px;font-size:13px}.e a{color:#000}"
                        "</style><table class=g>";
        std::vector<std::string> cells;
        auto cell = [&](const std::string &href, const std::string &color, const std::string &letter, const std::string &name, const std::string &cls, const std::string &icon) {
            std::string mark = !icon.empty() ? "<img class=i src=\"" + esc("file://" + icon) + "\" alt=\"\">"
                                             : "<span class=\"c" + cls + "\"" + (color.empty() ? "" : " style=\"background:" + color + "\"") + ">" + esc(letter) + "</span>";
            cells.push_back("<td><a href=\"" + esc(href) + "\">" + mark + "<br>" + esc(name) + "</a></td>");
        };
        for (auto &d : DEFAULT_SHORTCUTS) {
            if (!show_defaults) break;  // Ajustes > Página inicial: Mostrar atalhos do Véu
            std::string icon = std::string(ICONS) + d.icon;
            cell(d.url, d.color, d.letter, d.name, "", u::exists(icon) ? icon : "");
        }
        auto mine = shortcuts();
        static const char *colors[] = {"#5E35B1", "#00897B", "#E53935", "#3949AB", "#F4511E", "#43A047", "#8E24AA", "#00ACC1"};
        for (auto &m : mine) {
            unsigned hash = 0;
            for (unsigned char c : m[1]) hash = hash * 31 + c;
            std::string letter;
            size_t i = 0;
            if (!m[0].empty()) {
                next_utf8(m[0], i);
                letter = m[0].substr(0, i);
                if (letter.size() == 1) letter[0] = (char)toupper((unsigned char)letter[0]);
            }
            std::string name = m[0].size() > 14 ? m[0].substr(0, 13) + "…" : m[0], icon = icon_path(m[1]);
            cell(m[1], colors[hash % 8], letter, name, "", !icon.empty() && u::exists(icon) ? icon : "");
        }
        if (mine.size() < MAX_SHORTCUTS) cell("veu-atalho:novo", "", "+", u::tr("Adicionar"), " p", "");
        for (size_t i = 0; i < cells.size(); i += 3) {
            h += "<tr>";
            for (size_t k = i; k < i + 3 && k < cells.size(); k++) h += cells[k];
            h += "</tr>";
        }
        h += "</table>";
        if (!mine.empty()) h += "<p class=e><a href=\"veu-atalho:editar\">" + esc(u::tr("Editar atalhos")) + "</a></p>";
        return h;
    }

    // where the icon of a shortcut of the person is kept ("" in the Terminal)
    std::string icon_path(const std::string &url) const {
        if (!store || !store->on) return "";
        return store->dir + "/icones/" + u::sha256_hex(url).substr(0, 16) + ".img";
    }

    // where the icon of a site seen in a normal tab is kept, for the suggestions (an empty file: it has none)
    std::string site_icon_path(const std::string &host) const {
        if (!store || !store->on || host.empty()) return "";
        return store->dir + "/icones/s-" + u::sha256_hex(host).substr(0, 16) + ".img";
    }

    // the pictures of the internal pages (the icons of the shortcuts) load at once and without the network,
    // but only from the system or from the person's own icons; a site can never reach these files
    bool preload_local() {
        if (page.first_party != "veu") return false;
        bool any = false;
        for (auto &kv : page.image_src) {
            Picture &pic = page.pictures[kv.second];
            if (pic.loaded || pic.failed) continue;
            Url iu = parse_url(kv.second);
            std::string path = url_decode(iu.path, false), data;
            bool mine = store && store->on && u::starts_with(path, store->dir + "/icones/");
            if (iu.scheme != "file" || path.find("..") != std::string::npos || !(u::starts_with(path, ICONS) || mine) || u::read_file(path, data) < 0 ||
                data.size() > MAX_ICON || !decode_image(data, pic.img)) {
                pic.failed = true;
                continue;
            }
            pic.img = trim_margins(pic.img);  // the icons of the shortcuts all the same size
            pic.loaded = true;
            pic.w = pic.img.w;
            pic.h = pic.img.h;
            pic.id = new_image_id();
            pic.img = downscale(pic.img, 192, 192);
            any = true;
        }
        return any;
    }

    // the icon of a site, for its shortcut: a <link rel=icon> or apple-touch-icon in PNG, JPEG or GIF (the
    // ones Véu draws), the largest first, or /apple-touch-icon.png. Through Tor, like every page. "" if none.
    // With known, the page already open is read instead of being fetched again.
    std::string fetch_icon(const Url &site, const Page *known = nullptr) {
        std::vector<std::pair<int, Url>> found;
        Response r;
        std::unique_ptr<Document> fetched;
        const Document *doc = nullptr;
        Url base = site;
        if (known && known->doc) {
            doc = known->doc.get();
            base = known->u;
            r.url = known->u;
        } else {
            r = get(site, true);
            if (r.error.empty() && r.status == 200) {
                fetched = parse_html(r.body, r.header("content-type"));
                doc = fetched.get();
                base = r.url;
            }
        }
        if (doc) {
            walk(doc->root, [&](Node *n) {
                if (!n->is("link")) return true;
                std::string rel = lower(n->get("rel")), type = lower(n->get("type"));
                if (rel.find("icon") == std::string::npos || type.find("svg") != std::string::npos || type.find("x-icon") != std::string::npos ||
                    type.find("webp") != std::string::npos)
                    return true;
                Url iu = parse_url(n->get("href"), &base);
                std::string p = lower(iu.path);
                if (!iu.valid || !iu.http() || u::ends_with(p, ".ico") || u::ends_with(p, ".svg") || u::ends_with(p, ".webp") || (block_on && (block.blocked(iu.host) || mine.blocked(iu.host)))) return true;
                int size = atoi(n->get("sizes").c_str());
                if (size <= 0) size = rel.find("apple-touch") != std::string::npos ? 180 : 16;
                found.push_back({size > 512 ? 0 : size, iu});  // a huge picture is the last choice
                return true;
            });
        }
        std::stable_sort(found.begin(), found.end(), [](const std::pair<int, Url> &a, const std::pair<int, Url> &b) { return a.first > b.first; });
        Url touch = r.error.empty() ? r.url : site;
        touch.path = "/apple-touch-icon.png";
        touch.query.clear();
        touch.has_query = false;
        touch.fragment.clear();
        found.push_back({0, touch});
        for (size_t i = 0; i < found.size() && i < 4; i++) {
            if (cancelled && cancelled()) break;
            Response ir = get(found[i].second, false);
            Image img;
            if (ir.error.empty() && ir.status == 200 && ir.body.size() <= MAX_ICON && decode_image(ir.body, img) && img.w >= 16 && img.h >= 16) return ir.body;
        }
        return "";
    }

    // the person's shortcuts: name and address, only valid ones, at most four
    std::vector<std::vector<std::string>> shortcuts() const {
        std::vector<std::vector<std::string>> out;
        if (!store) return out;
        for (auto &r : store->read("atalhos"))
            if (r.size() >= 2 && parse_url(r[1]).valid && out.size() < MAX_SHORTCUTS) out.push_back({r[0], r[1]});
        return out;
    }
    std::vector<std::string> blocked_of_last, console_of_last;

    // ----- forms -----
    // Enter in a field sends its form, like in other browsers (in the page or frame of the field)
    void enter(Node *n) {
        Browser &o = owner(n);
        if (&o != this) {
            o.enter(n);
            relayout();
            return;
        }
        if (!n->is("input")) return;
        Node *form = n;
        while (form && !form->is("form")) form = form->parent;
        if (!form) return;
        bool go_on = !page.js || page.js->dispatch(form, "submit");
        after_scripts();
        if (go_on) submit(form, nullptr);
    }

    void submit(Node *form, Node *button) {
        if (!form) return;
        std::string action = form->has("action") ? form->get("action") : "";
        Url au = parse_url(action.empty() ? page.url : action, &page.u);
        if (!au.valid) return;
        std::string method = lower(form->get("method")) == "post" ? "POST" : "GET", data;
        auto add = [&](const std::string &k, const std::string &v) {
            if (k.empty()) return;
            if (!data.empty()) data += "&";
            data += url_encode(k) + "=" + url_encode(v);
        };
        walk(form, [&](Node *n) {
            if (n->type != NodeType::Element || n->has("disabled")) return true;
            std::string name = n->get("name"), type = lower(n->get("type"));
            if (n->is("input")) {
                if (type == "submit" || type == "image" || type == "button" || type == "reset" || type == "file") {
                    if (n == button && type == "submit") add(name, n->get("value"));
                } else if (type == "checkbox" || type == "radio") {
                    if (n->checked) add(name, n->has("value") ? n->get("value") : "on");
                } else add(name, n->value);
            } else if (n->is("textarea")) add(name, n->value);
            else if (n->is("select")) {
                std::vector<Node *> opts;
                walk(n, [&](Node *o) {
                    if (o->is("option")) opts.push_back(o);
                    return true;
                });
                int sel = -1;
                if (!n->value.empty()) sel = atoi(n->value.c_str());
                for (size_t i = 0; sel < 0 && i < opts.size(); i++)
                    if (opts[i]->has("selected")) sel = (int)i;
                if (sel < 0 && !opts.empty()) sel = 0;
                if (sel >= 0 && sel < (int)opts.size()) add(name, opts[(size_t)sel]->has("value") ? opts[(size_t)sel]->get("value") : trim(opts[(size_t)sel]->text_content()));
            } else if (n->is("button") && n == button && lower(n->get("type")) != "button") add(name, n->get("value"));
            return true;
        });
        if (method == "GET") {
            au.query = data;
            au.has_query = true;
            au.fragment.clear();
            go(au.str());
        } else go(au.str(), "POST", data);
    }

    void go(const std::string &address, const std::string &method = "GET", const std::string &body = "") {
        blocked_of_last = page.blocked;
        console_of_last = page.console;
        if (address.compare(0, 10, "veu-plain:") == 0) {
            load(address.substr(10), "GET", "", false, !https_only);  // Modo somente HTTPS: asking is not enough
            return;
        }
        if (address.compare(0, 9, "veu-save:") == 0) {
            save_download(url_decode(address.substr(9), false));
            return;
        }
        if (address.compare(0, 11, "veu-atalho:") == 0) {  // the + and "Editar atalhos" of the home page
            request = address.substr(11);
            return;
        }
        // a link to the same page with another #fragment: no new request
        Url to = parse_url(address);
        if (method == "GET" && page.doc && to.valid && !to.fragment.empty() && to.str(false) == page.u.str(false)) {
            page.u = to;
            page.url = to.str();
            page.token = ++tokens;
            scroll_to_fragment();
            return;
        }
        load(address, method, body);
    }

    // where files are saved: the Pasta de download, or ~/Download
    std::string downloads() const { return download_dir.empty() ? u::home() + "/Download" : download_dir; }

    void save_download(const std::string &name0) {
        std::string name = u::basename(name0);
        if (name.empty() || name[0] == '.') name = "arquivo";
        std::string dir = downloads();
        u::mkdir_p(dir);
        std::string path = dir + "/" + name;
        for (int k = 1; u::exists(path) && k < 100; k++) path = dir + "/" + std::to_string(k) + "-" + name;
        int r = u::write_file(path, page.raw, false, 0600);
        notice = r < 0 ? u::fmt(u::tr("Não foi possível salvar: %s"), u::strerr(r).c_str()) : u::fmt(u::tr("Salvo em %s"), path.c_str());
    }

    // what a tap on the page does; returns the field to edit, if any
    Node *tap(float x, float y) {
        Node *hit = nullptr;
        const Hit *box = nullptr;
        float area = 1e30f;
        for (auto &h : page.lay.hits) {
            if (x >= h.x - 4 && x <= h.x + h.w + 4 && y >= h.y - 4 && y <= h.y + h.h + 4 && h.w * h.h < area) {
                hit = h.node;
                box = &h;
                area = h.w * h.h;
            }
        }
        if (!hit) return nullptr;
        auto fr = page.frames.find(hit);
        if (fr != page.frames.end()) {  // inside a frame: its page gets the tap
            std::shared_ptr<Browser> f = fr->second;
            Node *field = f->tap(x - box->x, y - box->y);
            relayout();
            return field;
        }
        tapping = true;
        struct Done {
            bool &t;
            ~Done() { t = false; }
        } done{tapping};
        // scripts see the click first
        if (page.js) {
            bool go_on = page.js->dispatch(hit, "click");
            after_scripts();
            if (!go_on) return nullptr;
        }
        return activate(hit);
    }

    Node *activate(Node *n) {
        // the element itself or the nearest link around it
        Node *link = nullptr;
        for (Node *x = n; x; x = x->parent)
            if ((x->is("a") || x->is("area")) && x->has("href")) {
                link = x;
                break;
            }
        std::string type = lower(n->get("type"));
        if (n->is("img") && !(link && info(n).loaded)) {
            if (!info(n).loaded) {
                if (progress) progress(u::tr("Carregando a imagem..."));
                if (load_image(n)) relayout();
                return nullptr;
            }
        }
        if (n->is("input") && (type == "checkbox" || type == "radio")) {
            if (type == "radio") {
                std::string name = n->get("name");
                Node *form = n;
                while (form && !form->is("form")) form = form->parent;
                walk(form ? form : page.doc->root, [&](Node *o) {
                    if (o->is("input") && lower(o->get("type")) == "radio" && o->get("name") == name) o->checked = false;
                    return true;
                });
                n->checked = true;
            } else n->checked = !n->checked;
            if (page.js) {
                page.js->dispatch(n, "input");
                page.js->dispatch(n, "change");
                after_scripts();
            }
            relayout();
            return nullptr;
        }
        if ((n->is("input") && (type == "submit" || type == "image")) || (n->is("button") && type != "button" && type != "reset")) {
            Node *form = n;
            while (form && !form->is("form")) form = form->parent;
            if (form && page.js) {
                bool go_on = page.js->dispatch(form, "submit");
                after_scripts();
                if (!go_on) return nullptr;
            }
            submit(form, n);
            return nullptr;
        }
        if (n->is("input") && type == "reset") return nullptr;
        if (n->is("input") || n->is("textarea") || n->is("select")) return n;
        if (n->is("label")) {
            Node *target = nullptr;
            std::string f = n->get("for");
            walk(f.empty() ? n : page.doc->root, [&](Node *o) {
                if (target) return false;
                if ((o->is("input") || o->is("select") || o->is("textarea")) && (f.empty() || o->get("id") == f)) target = o;
                return true;
            });
            return target ? activate(target) : nullptr;
        }
        if (n->is("summary") && n->parent && n->parent->is("details")) {
            if (n->parent->has("open")) n->parent->remove_attr("open");
            else n->parent->set("open", "");
            restyle();
            relayout();
            return nullptr;
        }
        if (link) {
            std::string href = link->get("href");
            if (u::starts_with(lower(trim(href)), "javascript:")) return nullptr;
            if (u::starts_with(lower(trim(href)), "magnet:")) {  // for the torrent of the window (Ajustes > Torrent)
                magnet = trim(href);
                return nullptr;
            }
            Url to = parse_url(href, &page.u);
            if (to.valid && (to.scheme == "mailto" || to.scheme == "tel")) {
                notice = to.str();
                return nullptr;
            }
            if (to.valid && to.scheme == "file" && page.u.scheme != "file") return nullptr;
            // a link that opens another tab, to an ad: blocked with the blocker of tabs (other links open here)
            std::string target = lower(trim(link->get("target")));
            if (!target.empty() && target != "_self" && target != "_top" && target != "_parent" && tabs_blocked() && ad_address(to)) {
                tab_blocked(to.str());
                return nullptr;
            }
            go(to.valid ? to.str() : href);
        }
        return nullptr;
    }

    void set_field(Node *n, const std::string &value) {
        Browser &o = owner(n);
        if (&o != this) {  // a field of a frame
            o.set_field(n, value);
            relayout();
            return;
        }
        n->value = value;
        if (page.js) {
            page.js->dispatch(n, "input");
            page.js->dispatch(n, "change");
            after_scripts();
        }
        relayout();
    }

    // navigation asked by scripts, and the document they changed
    void after_scripts() {
        if (!page.js) return;
        page.js->collect_if_grown();
        run_added_scripts();
        save_local();
        if (!pending_nav.empty()) {
            std::string to = pending_nav;
            pending_nav.clear();
            if (!tapping && tabs_blocked() && ad_address(parse_url(to))) {  // a script that sends to an ad by itself
                tab_blocked(to);
                return;
            }
            go(to);
            return;
        }
        if (pending_hist) {
            int d = pending_hist;
            pending_hist = 0;
            history(d);
            return;
        }
        if (page.js->dirty) {
            page.js->dirty = false;
            restyle();
            relayout();
        }
        sync_frames();
    }

    void history(int d) {
        if (d < 0 && !back_list.empty()) {
            std::string to = back_list.back();
            back_list.pop_back();
            forward_list.push_back(page.url);
            blocked_of_last = page.blocked;
            load(to, "GET", "", false);
        } else if (d > 0 && !forward_list.empty()) {
            std::string to = forward_list.back();
            forward_list.pop_back();
            back_list.push_back(page.url);
            load(to, "GET", "", false);
        }
    }

    void reload() {
        std::string u = page.url.empty() ? HOME : page.url;
        load(u, "GET", "", false);
    }

    // ----- the page for the window -----
    std::string ops() {
        std::string o;
        o.reserve(page.lay.ops.size() * 40);
        size_t next_hit = 0;
        for (size_t i = 0; i < page.lay.ops.size(); i++) {
            const Op &op = page.lay.ops[i];
            // the matches of Find in page, painted under their text: the current one orange
            for (; next_hit < found.size() && found[next_hit].op == i; next_hit++) {
                const FindHit &h = found[next_hit];
                o += "R\x1f" + num(h.x) + "\x1f" + num(h.y) + "\x1f" + num(h.w) + "\x1f" + num(h.h) + "\x1f" + ((int)next_hit == found_at ? "FFFF9800" : "FFFFEB3B") + "\x1f" "2\n";
            }
            switch (op.kind) {
                case Op::Rect:
                    if (!(op.color >> 24)) break;
                    o += "R\x1f" + num(op.x) + "\x1f" + num(op.y) + "\x1f" + num(op.w) + "\x1f" + num(op.h) + "\x1f" + hex32(op.color) + (op.radius > 0 ? "\x1f" + num(op.radius) : "") + "\n";
                    break;
                case Op::Text:
                    o += "T\x1f" + num(op.x) + "\x1f" + num(op.y) + "\x1f" + num(op.size) + "\x1f" + std::to_string(op.flags) + "\x1f" + std::to_string((int)op.family) + "\x1f" +
                         hex32(op.color) + "\x1f" + num(op.w) + "\x1f" + clean_text(op.text) + "\n";
                    break;
                case Op::Image:
                    if (op.id >= 0) o += "I\x1f" + num(op.x) + "\x1f" + num(op.y) + "\x1f" + num(op.w) + "\x1f" + num(op.h) + "\x1f" + std::to_string(op.id) + "\n";
                    break;
                case Op::Field: break;  // drawn as rectangles and text already
            }
            if (o.size() > (24u << 20)) break;  // the window would not take more
        }
        return o;
    }

};

// ================= the window =================

enum {
    ID_PAGE = 1, ID_ADDRESS = 2, ID_GO = 3, ID_BACK = 4, ID_FORWARD = 5, ID_RELOAD = 6, ID_MENU = 7, ID_STATUS = 8, ID_TABS = 9, ID_HOME = 10, ID_SHEET = 11,
    ID_IMAGES = 20, ID_JS = 21, ID_IDENTITY = 23, ID_BLOCKED = 24, ID_ABOUT = 25, ID_FAV_TOGGLE = 26, ID_FAVS = 27, ID_HISTORY = 28, ID_DOWNLOADS = 29,
    ID_FAV_EDIT = 32, ID_HIST_CLEAR = 33, ID_SC_NAME = 34, ID_SC_URL = 35, ID_SC_SAVE = 36, ID_SC_CANCEL = 37,
    ID_SC_DONE = 38, ID_FIELD = 40, ID_FIELD_OK = 41, ID_FIELD_CANCEL = 42, ID_ACCOUNT = 43, ID_SETTINGS = 44, ID_DESKTOP = 45, ID_FIND = 46,
    ID_FIND_PREV = 47, ID_FIND_NEXT = 48, ID_FIND_CLOSE = 49, ID_STOP = 50, ID_LOGIN_CLOSE = 51,
    // Ajustes
    ID_SET_DESKTOP = 64, ID_SET_IMAGES = 65, ID_SET_FP_VEU = 66, ID_SET_FP_ANON = 67, ID_SET_CLEAR_EXIT = 68, ID_SET_BLOCK = 69, ID_SET_ALLOW_SITE = 70,
    ID_SET_BLOCKED_PAGE = 71, ID_SET_ALLOWED = 72, ID_SET_MINE = 73, ID_SET_COOKIES = 74, ID_TOR_STATE = 75, ID_TOR_COUNTRY = 76, ID_TOR_BRIDGES = 77,
    ID_TOR_RECONNECT = 78, ID_SET_SAVE_DIRECT = 79, ID_SET_DOWNLOADS = 80, ID_BRIDGE_USE = 81, ID_BRIDGE_INPUT = 82, ID_BRIDGE_ADD = 83, ID_MINE_INPUT = 84,
    ID_MINE_ADD = 85, ID_UNLOCK = 86, ID_SCREEN_BACK = 87,
    // the menus of Ajustes, and what is new in them
    ID_CAT_GERAL = 88, ID_CAT_INICIO = 89, ID_CAT_PESQUISA = 90, ID_CAT_ABAS = 91, ID_CAT_PRIV = 92, ID_CAT_BLOCK = 93, ID_CAT_TOR = 94, ID_CAT_DOWN = 95,
    ID_SET_SHORTCUTS = 96, ID_SC_ADD = 97, ID_SC_EDIT = 98, ID_SET_SUGGEST = 99, ID_ENGINE = 8400, ID_TABS_CLOSE_NORMAL = 8500, ID_TABS_CLOSE_ANON = 8501,
    ID_SET_CLOSE_ANON = 8502, ID_SET_BLOCK_TABS = 8503, ID_STATS_RESET = 8504, ID_CHART = 8505, ID_SET_SUGGEST_WEB = 8506, ID_SEC_LEVEL = 8507,
    ID_SET_PERMS = 8508, ID_SET_DNS = 8509, ID_SET_COOKIES_ON = 8510, ID_SET_JS = 8511, ID_JS_CHOOSE = 8512, ID_PERM_JS_DEL = 8600,
    ID_SET_HTTPS_ONLY = 8513, ID_SET_CAPTURE = 8514, ID_CAPTURE_CHOOSE = 8515, ID_SET_DL_DIR = 8516, ID_DL_DIR_UP = 8517, ID_DL_DIR_USE = 8518,
    ID_DL_DIR_ITEM = 8700, ID_COUNTRY = 8000, ID_BRIDGE_DEL = 8100, ID_ALLOWED_DEL = 8200, ID_MINE_DEL = 8300, ID_TAB_KIND = 60, ID_TAB_NEW = 61,
    ID_TAB_MENU = 62, ID_TAB_CLOSE_ALL = 63, ID_PERM_SW_JS = 8519, ID_PERM_SW_ADS = 8520, ID_PERM_SITE = 8900, ID_DOWN_FILE = 9000,
    ID_CAT_TORRENT = 8521, ID_SET_TORRENT = 8522, ID_TORRENT_WARN = 8523, ID_TORRENT_DOWN = 8524, ID_TORRENT_UP = 8525, ID_TORRENT_PEERS = 8526,
    ID_TOR_ON = 8531, ID_THEME = 8532, ID_THEME_CHOOSE = 8533, ID_SC_FORM = 8534, ID_LOADBAR = 8535, ID_SET_TORRENT_SHARE = 8527, ID_SET_TORRENT_DHT = 8528, ID_MAGNET_INPUT = 8529, ID_MAGNET_OPEN = 8530, ID_DOWN_TORRENT = 9400, ID_OPTION = 100, ID_TAB = 3000, ID_SC_DEL = 4000, ID_FAV_ITEM = 5000, ID_HIST_ITEM = 6000, ID_SUGGEST = 7000
};

const size_t MAX_TABS = 8;  // of each kind

// the icons of the window, drawn by the app from these paths (24x24, like Material icons): a new icon
// comes with a new version of the package, not of the app
const char *const ICON_SEARCH = "path:M15.5,14h-0.79l-0.28,-0.27C15.41,12.59 16,11.11 16,9.5 16,5.91 13.09,3 9.5,3S3,5.91 3,9.5 5.91,16 9.5,16c1.61,0 3.09,-0.59 4.23,-1.57l0.27,0.28v0.79l5,4.99L20.49,19l-4.99,-5zM9.5,14C7.01,14 5,11.99 5,9.5S7.01,5 9.5,5 14,7.01 14,9.5 11.99,14 9.5,14z";
const char *const ICON_BACK = "path:M15.41,7.41L14,6l-6,6 6,6 1.41,-1.41L10.83,12z";
const char *const ICON_NEXT = "path:M10,6L8.59,7.41 13.17,12l-4.58,4.59L10,18l6,-6z";
const char *const ICON_MENU = "path:M3,18h18v-2H3v2zM3,13h18v-2H3v2zM3,6v2h18V6H3z";
const char *const ICON_CLOSE = "path:M19,6.41L17.59,5 12,10.59 6.41,5 5,6.41 10.59,12 5,17.59 6.41,19 12,13.41 17.59,19 19,17.59 13.41,12z";
const char *const ICON_PLUS = "path:M19,13h-6v6h-2v-6H5v-2h6V5h2v6h6v2z";
// the options of the menu
const char *const ICON_STAR = "path:M12,17.27L18.18,21l-1.64,-7.03L22,9.24l-7.19,-0.61L12,2 9.19,8.63 2,9.24l5.46,4.73L5.82,21z";
const char *const ICON_STAR_OUTLINE = "path:M22,9.24l-7.19,-0.62L12,2 9.19,8.63 2,9.24l5.46,4.73L5.82,21 12,17.27 18.18,21l-1.63,-7.03L22,9.24zM12,15.4l-3.76,2.27 1,-4.28 -3.32,-2.88 4.38,-0.38L12,6.1l1.71,4.04 4.38,0.38 -3.32,2.88 1,4.28L12,15.4z";
const char *const ICON_BOOKMARKS = "path:M19,18l2,1V3c0,-1.1 -0.9,-2 -2,-2H8.99C7.89,1 7,1.9 7,3h10c1.1,0 2,0.9 2,2v13zM15,5H5c-1.1,0 -2,0.9 -2,2v16l7,-3 7,3V7c0,-1.1 -0.9,-2 -2,-2z";
const char *const ICON_HISTORY = "path:M13,3c-4.97,0 -9,4.03 -9,9H1l3.89,3.89 0.07,0.14L9,12H6c0,-3.87 3.13,-7 7,-7s7,3.13 7,7 -3.13,7 -7,7c-1.93,0 -3.68,-0.79 -4.94,-2.06l-1.42,1.42C8.27,19.99 10.51,21 13,21c4.97,0 9,-4.03 9,-9s-4.03,-9 -9,-9zM12,8v5l4.28,2.54 0.72,-1.21 -3.5,-2.08V8H12z";
const char *const ICON_RELOAD = "path:M17.65,6.35C16.2,4.9 14.21,4 12,4c-4.42,0 -7.99,3.58 -7.99,8s3.57,8 7.99,8c3.73,0 6.84,-2.55 7.73,-6h-2.08c-0.82,2.33 -3.04,4 -5.65,4 -3.31,0 -6,-2.69 -6,-6s2.69,-6 6,-6c1.66,0 3.14,0.69 4.22,1.78L13,11h7V4l-2.35,2.35z";
const char *const ICON_IMAGE = "path:M21,19V5c0,-1.1 -0.9,-2 -2,-2H5c-1.1,0 -2,0.9 -2,2v14c0,1.1 0.9,2 2,2h14c1.1,0 2,-0.9 2,-2zM8.5,13.5l2.5,3.01L14.5,12l4.5,6H5l3.5,-4.5z";
const char *const ICON_CODE = "path:M9.4,16.6L4.8,12l4.6,-4.6L8,6l-6,6 6,6 1.4,-1.4zM14.6,16.6l4.6,-4.6 -4.6,-4.6L16,6l6,6 -6,6 -1.4,-1.4z";
const char *const ICON_DIRECT = "path:M12,2C6.48,2 2,6.48 2,12s4.48,10 10,10 10,-4.48 10,-10S17.52,2 12,2zM11,19.93c-3.95,-0.49 -7,-3.85 -7,-7.93 0,-0.62 0.08,-1.21 0.21,-1.79L9,15v1c0,1.1 0.9,2 2,2v1.93zM17.9,17.39c-0.26,-0.81 -1,-1.39 -1.9,-1.39h-1v-3c0,-0.55 -0.45,-1 -1,-1H8v-2h2c0.55,0 1,-0.45 1,-1V7h2c1.1,0 2,-0.9 2,-2v-0.41c2.93,1.19 5,4.06 5,7.41 0,2.08 -0.8,3.97 -2.1,5.39z";
const char *const ICON_IDENTITY = "path:M12,6v3l4,-4 -4,-4v3c-4.42,0 -8,3.58 -8,8 0,1.57 0.46,3.03 1.24,4.26L6.7,14.8c-0.45,-0.83 -0.7,-1.79 -0.7,-2.8 0,-3.31 2.69,-6 6,-6zM18.76,7.74L17.3,9.2c0.44,0.84 0.7,1.79 0.7,2.8 0,3.31 -2.69,6 -6,6v-3l-4,4 4,4v-3c4.42,0 8,-3.58 8,-8 0,-1.57 -0.46,-3.03 -1.24,-4.26z";
const char *const ICON_BLOCK = "path:M12,2C6.48,2 2,6.48 2,12s4.48,10 10,10 10,-4.48 10,-10S17.52,2 12,2zM4,12c0,-4.42 3.58,-8 8,-8 1.85,0 3.55,0.63 4.9,1.69L5.69,16.9C4.63,15.55 4,13.85 4,12zM12,20c-1.85,0 -3.55,-0.63 -4.9,-1.69L18.31,7.1C19.37,8.45 20,10.15 20,12c0,4.42 -3.58,8 -8,8z";
const char *const ICON_INFO = "path:M12,2C6.48,2 2,6.48 2,12s4.48,10 10,10 10,-4.48 10,-10S17.52,2 12,2zM13,17h-2v-6h2v6zM13,9h-2V7h2v2z";
// what the window understands (the "ui" event): 3 has lists with icons, the ⋮ button "more" and no title bar
const int UI_COMPACT = 3;
// 4: the search bar with buttons inside ("pill"), the menu above the bottom bar ("sheet"), suggestions ("entry")
const int UI_PILL = 4;
const char *const ICON_HOME = "path:M10,20v-6h4v6h5v-8h3L12,3 2,12h3v8z";
// the options of the menu in a grid, and the arrow that closes it
const char *const ICON_DOWNLOAD = "path:M19,9h-4V3H9v6H5l7,7 7,-7zM5,18v2h14v-2H5z";
const char *const ICON_ACCOUNT = "path:M12,2C6.48,2 2,6.48 2,12s4.48,10 10,10 10,-4.48 10,-10S17.52,2 12,2zM12,5c1.66,0 3,1.34 3,3s-1.34,3 -3,3 -3,-1.34 -3,-3 1.34,-3 3,-3zM12,19.2c-2.5,0 -4.71,-1.28 -6,-3.22 0.03,-1.99 4,-3.08 6,-3.08 1.99,0 5.97,1.09 6,3.08 -1.29,1.94 -3.5,3.22 -6,3.22z";
const char *const ICON_SETTINGS = "path:M19.14,12.94c0.04,-0.3 0.06,-0.61 0.06,-0.94 0,-0.32 -0.02,-0.64 -0.07,-0.94l2.03,-1.58c0.18,-0.14 0.23,-0.41 0.12,-0.61l-1.92,-3.32c-0.12,-0.22 -0.37,-0.29 -0.59,-0.22l-2.39,0.96c-0.5,-0.38 -1.03,-0.7 -1.62,-0.94L14.4,2.81c-0.04,-0.24 -0.24,-0.41 -0.48,-0.41h-3.84c-0.24,0 -0.43,0.17 -0.47,0.41L9.25,5.35C8.66,5.59 8.12,5.92 7.63,6.29L5.24,5.33c-0.22,-0.08 -0.47,0 -0.59,0.22L2.74,8.87C2.62,9.08 2.66,9.34 2.86,9.48l2.03,1.58C4.84,11.36 4.8,11.69 4.8,12s0.02,0.64 0.07,0.94l-2.03,1.58c-0.18,0.14 -0.23,0.41 -0.12,0.61l1.92,3.32c0.12,0.22 0.37,0.29 0.59,0.22l2.39,-0.96c0.5,0.38 1.03,0.7 1.62,0.94l0.36,2.54c0.05,0.24 0.24,0.41 0.48,0.41h3.84c0.24,0 0.44,-0.17 0.47,-0.41l0.36,-2.54c0.59,-0.24 1.13,-0.56 1.62,-0.94l2.39,0.96c0.22,0.08 0.47,0 0.59,-0.22l1.92,-3.32c0.12,-0.22 0.07,-0.47 -0.12,-0.61L19.14,12.94zM12,15.6c-1.98,0 -3.6,-1.62 -3.6,-3.6s1.62,-3.6 3.6,-3.6 3.6,1.62 3.6,3.6S13.98,15.6 12,15.6z";
const char *const ICON_EXPAND = "path:M16.59,8.59L12,13.17 7.41,8.59 6,10l6,6 6,-6z";
// 5: "dock" (a button fixed at the bottom, centered), "remove" from swiping a suggestion, ":on" on icons
const int UI_DOCK = 5;
const char *const ICON_DESKTOP = "path:M21,2H3C1.9,2 1,2.9 1,4v12c0,1.1 0.9,2 2,2h7v2H8v2h8v-2h-2v-2h7c1.1,0 2,-0.9 2,-2V4C23,2.9 22.1,2 21,2zM21,16H3V4h18V16z";
const char *const ICON_FIND = "path:M20,19.59V8l-6,-6H6C4.9,2 4.01,2.9 4.01,4L4,20c0,1.1 0.89,2 1.99,2H18c0.45,0 0.85,-0.15 1.19,-0.4l-4.43,-4.43c-0.8,0.52 -1.74,0.83 -2.76,0.83 -2.76,0 -5,-2.24 -5,-5s2.24,-5 5,-5 5,2.24 5,5c0,1.02 -0.31,1.96 -0.83,2.75L20,19.59zM9,13c0,1.66 1.34,3 3,3s3,-1.34 3,-3 -1.34,-3 -3,-3 -3,1.34 -3,3z";
const char *const ICON_UP = "path:M12,8l-6,6 1.41,1.41L12,10.83l4.59,4.58L18,14z";
const float DESKTOP_WIDTH = 980;
// 6: "auth" (the phone confirms who uses it), and icons in a circle green with ":on" and gray with ":off"
const int UI_AUTH = 6;
// 7: Véu picks its own look ("style": the bars, the menu and the circles) and gets "hold" (touch and hold an icon);
// the "ui" event also says the theme of the phone
const int UI_STYLE = 7;
// 8: a "title" in the bar at the top (the name of the screen, big), pictures as icons of items and "choose" (a menu
// in the center of the screen)
const int UI_TITLE = 8;
// 9: the window obeys the program in more: every color ("gray", "pill", "entrytext", "text"...), the color of the
// status bar ("status"), captures of the screen ("capture=1") and "launch <app> [argument]"
const int UI_APP = 9;
// 10: a theme of the window itself ("theme=light|dark" and the keys "window", "card", "fg", "dim", "paper"), a question
// with fields in the center ("form") and a notification that stays while each frame has it ("pin")
const int UI_THEME = 10;
// 11: a choice with round marks in the center ("pick": extra = option now, \x1e, options), a centered line at the top of a
// screen ("text" with the extra "lead") and how far a notification that stays is ("pin" with a percentage in its extra)
const int UI_PICK = 11;
// 12: the bar at the top hides while a site scrolls down ("head" with "hide") and a thin yellow bar under it while a
// page loads ("progress" with "thin:FFC107"), in place of the line "Carregando..."
const int UI_SCROLL = 12;
// 13: "head" with "pull:ID" too: pulling the page down at its top and letting go taps ID (reload)
const int UI_PULL = 13;
// 14: "empty": a screen with nothing to show, an icon and a line, faint and not touchable
const int UI_EMPTY = 14;
const char *const ICON_LOCK = "path:M18,8h-1V6c0,-2.76 -2.24,-5 -5,-5S7,3.24 7,6v2H6c-1.1,0 -2,0.9 -2,2v10c0,1.1 0.9,2 2,2h12c1.1,0 2,-0.9 2,-2V10c0,-1.1 -0.9,-2 -2,-2zM12,17c-1.1,0 -2,-0.9 -2,-2s0.9,-2 2,-2 2,0.9 2,2 -0.9,2 -2,2zM15.1,8H8.9V6c0,-1.71 1.39,-3.1 3.1,-3.1 1.71,0 3.1,1.39 3.1,3.1v2z";
const char *const ICON_DELETE = "path:M6,19c0,1.1 0.9,2 2,2h8c1.1,0 2,-0.9 2,-2V7H6v12zM19,4h-3.5l-1,-1h-5l-1,1H5v2h14V4z";
const char *const ICON_BRIDGE = "path:M14,4l2.29,2.29 -2.88,2.88 1.42,1.42 2.88,-2.88L20,10V4zM10,4H4v6l2.29,-2.29 4.71,4.7V20h2v-8.41l-5.29,-5.3z";
const char *const ICON_LIST = "path:M3,13h2v-2H3v2zM3,17h2v-2H3v2zM3,9h2V7H3v2zM7,13h14v-2H7v2zM7,17h14v-2H7v2zM7,7v2h14V7H7z";
// País de saída: the countries offered, with the code Tor knows them by
struct Country {
    const char *name, *code;
};
const Country COUNTRIES[] = {{"Automático", ""},        {"Alemanha", "de"},     {"Holanda", "nl"}, {"Suíça", "ch"},       {"França", "fr"}, {"Suécia", "se"},
                             {"Estados Unidos", "us"}, {"Canadá", "ca"},       {"Reino Unido", "gb"}, {"Brasil", "br"}, {"Japão", "jp"}};
const size_t MAX_BRIDGES = 12, MAX_MINE = 200;
// Pesquisa: the search engines offered, all of them work without JavaScript
// icon: in /usr/share/veu/icones; suggest: where Sugestões de pesquisa come from (a JSON ["what", ["a", "b"]])
struct Engine {
    const char *key, *name, *url, *icon, *suggest;
};
const char *const SUGGEST_DDG = "https://duckduckgo.com/ac/?q=%s&type=list";
const Engine ENGINES[] = {{"duckduckgo", "DuckDuckGo", "https://html.duckduckgo.com/html/?q=%s", "duckduckgo.png", SUGGEST_DDG},
                          {"startpage", "Startpage", "https://www.startpage.com/do/search?q=%s", "startpage.png", SUGGEST_DDG},
                          {"mojeek", "Mojeek", "https://www.mojeek.com/search?q=%s", "mojeek.png", SUGGEST_DDG},
                          {"brave", "Brave Search", "https://search.brave.com/search?q=%s", "brave.png", "https://search.brave.com/api/suggest?q=%s"}};
const char *const ICON_TAB = "path:M21,3H3C1.9,3 1,3.9 1,5v14c0,1.1 0.9,2 2,2h18c1.1,0 2,-0.9 2,-2V5C23,3.9 22.1,3 21,3zM21,19H3V5h10v4h8V19z";
const char *const ICON_FOLDER = "path:M10,4H4c-1.1,0 -1.99,0.9 -1.99,2L2,18c0,1.1 0.9,2 2,2h16c1.1,0 2,-0.9 2,-2V8c0,-1.1 -0.9,-2 -2,-2h-8l-2,-2z";
// the formats of the files downloaded
const char *const ICON_FILE = "path:M6,2c-1.1,0 -1.99,0.9 -1.99,2L4,20c0,1.1 0.89,2 1.99,2H18c1.1,0 2,-0.9 2,-2V8l-6,-6H6zM13,9V3.5L18.5,9H13z";
const char *const ICON_DOC = "path:M14,2H6c-1.1,0 -1.99,0.9 -1.99,2L4,20c0,1.1 0.89,2 1.99,2H18c1.1,0 2,-0.9 2,-2V8l-6,-6zM16,18H8v-2h8v2zM16,14H8v-2h8v2zM13,9V3.5L18.5,9H13z";
const char *const ICON_VIDEO = "path:M17,10.5V7c0,-0.55 -0.45,-1 -1,-1H4c-0.55,0 -1,0.45 -1,1v10c0,0.55 0.45,1 1,1h12c0.55,0 1,-0.45 1,-1v-3.5l4,4v-11l-4,4z";
const char *const ICON_MUSIC = "path:M12,3v10.55c-0.59,-0.34 -1.27,-0.55 -2,-0.55 -2.21,0 -4,1.79 -4,4s1.79,4 4,4 4,-1.79 4,-4V7h4V3h-6z";
const char *const ICON_PDF = "path:M20,2H8c-1.1,0 -2,0.9 -2,2v12c0,1.1 0.9,2 2,2h12c1.1,0 2,-0.9 2,-2V4c0,-1.1 -0.9,-2 -2,-2zM11.5,9.5c0,0.83 -0.67,1.5 -1.5,1.5H9v2H7.5V7H10c0.83,0 1.5,0.67 1.5,1.5v1zM16.5,11.5c0,0.83 -0.67,1.5 -1.5,1.5h-2.5V7H15c0.83,0 1.5,0.67 1.5,1.5v3zM20.5,8.5H19v1h1.5V11H19v2h-1.5V7h3v1.5zM9,9.5h1v-1H9v1zM4,6H2v14c0,1.1 0.9,2 2,2h14v-2H4V6zM14,11.5h1v-3h-1v3z";
const char *const ICON_TABLE = "path:M3,3h18v18H3zM5,5v4h6V5zM13,5v4h6V5zM5,11v3h6v-3zM13,11v3h6v-3zM5,16v3h6v-3zM13,16v3h6v-3z";
const char *const ICON_SLIDES = "path:M2,3h20v2h-1v11c0,1.1 -0.9,2 -2,2h-5l3,4h-2.5L12,18.7 9.5,22H7l3,-4H5c-1.1,0 -2,-0.9 -2,-2V5H2zM10,7.5v6l5,-3z";
const char *const ICON_ZIP = "path:M20.54,5.23l-1.39,-1.68C18.88,3.21 18.47,3 18,3H6c-0.47,0 -0.88,0.21 -1.16,0.55L3.46,5.23C3.17,5.57 3,6.02 3,6.5V19c0,1.1 0.9,2 2,2h14c1.1,0 2,-0.9 2,-2V6.5c0,-0.48 -0.17,-0.93 -0.46,-1.27zM12,17.5L6.5,12H10v-2h4v2h3.5L12,17.5zM5.12,5l0.81,-1h12l0.94,1H5.12z";
const char *const ICON_PACKAGE = "path:M12,2l9,5v10l-9,5 -9,-5V7zM12,4.3L6.1,7.6 12,10.9l5.9,-3.3zM5,9.3v6.5l6,3.3v-6.5zM19,9.3l-6,3.3v6.5l6,-3.3z";
const char *const ICON_SHIELD = "path:M12,1L3,5v6c0,5.55 3.84,10.74 9,12 5.16,-1.26 9,-6.45 9,-12V5l-9,-4z";
const char *const ICON_TUNE = "path:M3,17v2h6v-2H3zM3,5v2h10V5H3zM13,21v-2h8v-2h-8v-2h-2v6h2zM7,9v2H3v2h4v2h2V9H7zM21,13v-2H11v2h10zM15,9h2V7h4V5h-4V3h-2v6z";
// Desktop and Find in page where they cannot be used: only thin lines, almost gone on the gray circle
const char *const ICON_DESKTOP_FAINT = "path:M2,3h20v0.8H2zM2,15.2h20v0.8H2zM2,3h0.8v13H2zM21.2,3h0.8v13h-0.8zM11.6,16h0.8v3h-0.8zM8,19h8v0.8H8z";
const char *const ICON_FIND_FAINT = "path:M5,2h0.8v20H5zM5,2h9v0.8H5zM18.2,8h0.8v14h-0.8zM5,21.2h14v0.8H5zM14,2l5,6h-1l-5,-6z"
                                    "M15,12.5c0,1.66 -1.34,3 -3,3s-3,-1.34 -3,-3 1.34,-3 3,-3 3,1.34 3,3zM14.3,12.5c0,-1.27 -1.03,-2.3 -2.3,-2.3s-2.3,1.03 -2.3,2.3 1.03,2.3 2.3,2.3 2.3,-1.03 2.3,-2.3z"
                                    "M14.1,14.6l0.6,-0.6 2.6,2.6 -0.6,0.6z";

// a plain bridge as Tor takes it: IPv4:port or [IPv6]:port, and maybe the 40 hex of its fingerprint ("" if not valid)
std::string clean_bridge(std::string t) {
    t = u::trim(t);
    if (u::starts_with(t, "Bridge ") || u::starts_with(t, "bridge ")) t = u::trim(t.substr(7));
    auto parts = u::split(t, ' ');
    std::vector<std::string> f;
    for (auto &x : parts)
        if (!x.empty()) f.push_back(x);
    if (f.empty() || f.size() > 2) return "";
    std::string addr = f[0];
    size_t colon = addr.rfind(':');
    if (colon == std::string::npos || colon == 0 || colon + 1 >= addr.size() || colon + 6 < addr.size()) return "";
    std::string host = addr.substr(0, colon), port = addr.substr(colon + 1);
    if (port.find_first_not_of("0123456789") != std::string::npos || atoi(port.c_str()) < 1 || atoi(port.c_str()) > 65535) return "";
    if (host[0] == '[') {
        if (host.size() < 4 || host.back() != ']' || host.find_first_not_of("0123456789abcdefABCDEF:", 1) != host.size() - 1) return "";
    } else {
        int dots = 0;
        for (char c : host) {
            if (c == '.') dots++;
            else if (c < '0' || c > '9') return "";
        }
        if (dots != 3) return "";
    }
    if (f.size() == 2 && (f[1].size() != 40 || f[1].find_first_not_of("0123456789abcdefABCDEF") != std::string::npos)) return "";
    return f.size() == 2 ? addr + " " + f[1] : addr;
}

// a domain the person blocks: letters, digits, dots and hyphens, with a dot ("" if not valid)
std::string clean_domain(std::string t) {
    t = u::lower(u::trim(t));
    size_t sch = t.find("://");
    if (sch != std::string::npos) t = t.substr(sch + 3);
    t = t.substr(0, t.find('/'));
    if (u::starts_with(t, "*.")) t = t.substr(2);
    if (u::starts_with(t, "www.")) t = t.substr(4);
    if (t.size() < 3 || t.size() > 253 || t.find('.') == std::string::npos || t.front() == '.' || t.back() == '.' ||
        t.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789.-") != std::string::npos)
        return "";
    return t;
}  // the width pages are laid out at in desktop mode, then shrunk to the screen

// another window of Véu (a tab), as the system lists them
struct Tab {
    int64_t win;
    bool anon;
    std::string title;
};

struct Window {
    Browser b;
    Store store;
    int64_t win;
    int ack = 0;
    std::string address;  // what is in the bar
    // screens over the page: "menu", "fav", "hist", "add" (new shortcut), "edit" (remove shortcuts)
    std::string screen;
    bool fav_editing = false, ask_close_all = false;
    bool ask_js = false;                // Ativar javascript: the menu in the center, asked once
    bool ask_theme = false;             // Tema: the same
    bool ask_shortcut = false;          // the + of the home page: the question in the center
    bool tor_due = false;               // Ativar tor is on and Tor is not connected yet: tried when nothing else happens
    std::string tor_step;               // how far it is, for Rede Tor
    int64_t tor_checked = 0, tor_after = 0;  // when the Ajustes were last looked at, and not to connect before
    std::string tor_round;              // changes when the configuration of Tor does: every tab has to let it go
    bool ask_capture = false;           // Permitir captura de tela: the same
    bool picking = false;               // the app Arquivos was opened to choose the Pasta de download
    std::string dl_browse;              // the folder shown while the Pasta de download is chosen
    // Sugestões de pesquisa: what the search engine suggested, by what was typed (a few kept), and the ones swiped away
    std::map<std::string, std::vector<std::string>> web_suggest;
    std::set<std::string> web_dismissed;
    std::vector<std::string> web_terms;          // the ones on the screen, first among the suggestions
    std::map<size_t, std::string> engine_icons;
    std::vector<std::string> dl_folders;  // the folders on the screen of the Pasta de download  // the pictures of the search engines, decoded once
    bool tabs_anon = false;             // the kind of tabs the tab manager ("tabs" screen) shows
    bool desktop = false;               // pages laid out as wide as a computer screen
    bool finding = false;               // Localizar na página is open: its field is in place of the search bar
    bool locked = false;                // the phone has to confirm who uses Véu first (fingerprint, face or PIN)
    std::string auth_for;               // what the confirmation asked is for: "unlock", "set:<key>" or "anon"
    std::string bridge_input, mine_input;  // what is typed in Pontes and Meus bloqueios
    std::vector<std::string> trail;     // the screens the one on top was opened from: back goes to the last
    const void *counted_doc = nullptr;  // the page whose blocked things are already in the statistics,
    size_t counted_n = 0;               // and how many of them
    float view_width = 400;             // the width of the window, in CSS pixels
    int ui = 0;                         // what the window understands, from its "ui" event
    bool phone_dark = false;            // the theme of the phone, from the same event (windows from 7 on)
    bool focused = false;               // the search bar is being typed in: suggestions over the page
    std::string query;                  // what was typed since then (the suggestions are filtered by it)
    std::vector<std::string> suggested; // the addresses of the suggestions on the screen, in order
    std::deque<std::string> stash;      // events that arrived while an icon was being fetched
    std::deque<std::pair<std::string, int>> icon_queue;  // sites whose icon is still to be fetched, and attempts
    std::set<std::string> icon_asked;   // sites already queued in this window
    std::map<std::string, std::string> icon_specs;  // the icon of a site for the window, by host ("" none)
    std::vector<std::string> actions;   // requests to the system, sent once with the next frame
    bool memory_asked = false;          // the Monitor asked how much memory this tab uses: said with the next frame
    std::vector<Tab> tabs_shown;        // the tabs on the screen, in order
    Node *editing = nullptr;
    std::string edit_value, sc_name, sc_url;
    std::set<int> acked;  // images the window already has
    // the login of Email: since when its page is on the way (a site that shows nothing for a minute gets a notice)
    std::string login_url;
    long login_since = 0;
    std::vector<std::vector<std::string>> listed;  // the favorites or history on the screen, in order
    std::vector<std::string> down_files;           // the files of Download on the screen, in order
    std::vector<std::string> down_torrents;        // the torrents of Download on the screen, in order (their ids)
    std::map<std::string, int> torrent_pid;        // torrents running, started by this window
    bool ask_torrent = false;                      // the first torrent: the warning first
    std::string pending_torrent;                   // what opens after the warning
    std::string magnet_input;                      // Abrir magnet, in Ajustes > Torrent
    int64_t torrent_drawn = 0;
    std::vector<std::string> perm_sites;           // the sites of Permissões de sites on the screen, in order
    std::string perm_site;                         // the site whose permissions are open

    static std::string host_of(const std::string &url) {
        Url x = parse_url(url);
        std::string h = x.valid && !x.host.empty() ? x.host : url;
        if (u::starts_with(h, "www.")) h = h.substr(4);
        return h;
    }

    bool is_site() const { return b.page.u.http() || b.page.u.scheme == "file"; }

    int favorite_index() const {
        auto favs = store.read("favoritos");
        for (size_t i = 0; i < favs.size(); i++)
            if (favs[i].size() >= 2 && favs[i][1] == b.page.url) return (int)i;
        return -1;
    }

    std::string page_title() const {
        return b.page.doc && !b.page.doc->title.empty() ? clean_text(trim(b.page.doc->title)) : host_of(b.page.url);
    }

    void visited(const Page &p) {
        if (b.anon || !store.on || !(p.u.http() || p.u.scheme == "file")) return;
        std::string title = p.doc && !p.doc->title.empty() ? trim(p.doc->title) : host_of(p.url);
        store.append("historico", {std::to_string((long long)time(nullptr)), title, p.url});
        std::string path = b.site_icon_path(p.u.host);
        if (p.u.http() && !path.empty() && !u::exists(path) && icon_asked.insert(p.u.host).second) icon_queue.push_back({p.url, 0});
        auto all = store.read("historico");
        if (all.size() > MAX_HISTORY + 50) store.write("historico", std::vector<std::vector<std::string>>(all.end() - MAX_HISTORY, all.end()));
    }

    // the icon of a site for a suggestion: the one of its shortcut, the one kept from a visit, or a globe
    std::string site_icon(const std::string &url) {
        Url x = parse_url(url);
        if (!x.valid) return ICON_DIRECT;
        auto f = icon_specs.find(x.host);
        if (f != icon_specs.end()) return f->second.empty() ? std::string(ICON_DIRECT) : f->second;
        std::string path, host = host_of(url);
        for (auto &d : DEFAULT_SHORTCUTS)
            if (host_of(d.url) == host) path = std::string(ICONS) + d.icon;
        for (auto &m : b.shortcuts())
            if (path.empty() && host_of(m[1]) == host) path = b.icon_path(m[1]);
        std::string data, spec;
        Image img;
        if ((path.empty() || !u::exists(path)) && !b.anon) path = b.site_icon_path(x.host);
        if (!path.empty() && u::read_file(path, data) >= 0 && !data.empty() && data.size() <= MAX_ICON && decode_image(data, img)) {
            img = downscale(img, 32, 32);
            std::string raw(img.rgba.begin(), img.rgba.end());
            spec = "img:" + std::to_string(img.w) + "x" + std::to_string(img.h) + ":" + base64_encode(raw);
        }
        icon_specs[x.host] = spec;
        return spec.empty() ? std::string(ICON_DIRECT) : spec;
    }

    // when, beside a suggestion: the hour today, "yesterday", or the day
    static std::string when(const std::string &stamp) {
        int64_t t = atoll(stamp.c_str()), now = time(nullptr);
        if (t <= 0) return "";
        std::string day = u::time_string(t, "%Y%m%d");
        if (day == u::time_string(now, "%Y%m%d")) return u::time_string(t, "%H:%M");
        if (day == u::time_string(now - 86400, "%Y%m%d")) return u::tr("ontem");
        return u::time_string(t, "%d/%m");
    }

    // the suggestions while the search bar is being typed in: favorites, then history, filtered by what was typed
    template <class El>
    void suggestions(El &el) {
        suggested.clear();
        web_terms.clear();
        std::string q = lower(trim(query));
        auto match = [&](const std::string &title, const std::string &url) { return q.empty() || lower(title).find(q) != std::string::npos || lower(url).find(q) != std::string::npos; };
        // an empty "gray" list first: the window paints the page gray; the suggestions go on it, out of the card
        el("list", -1, "", "gray");
        el("end", -1, "", "");
        bool local = flag("sugestoes", true), web = web_suggestions_on();
        if (!local && !web) {  // Ajustes > Pesquisa
            el("text", -1, u::tr("As sugestões estão desligadas em Ajustes > Pesquisa."), "");
            return;
        }
        // Sugestões de pesquisa: what the search engine suggested for what is typed (asked in a pause of the typing)
        auto w = web ? web_suggest.find(trim(query)) : web_suggest.end();
        if (w != web_suggest.end()) {
            size_t k = 0;
            for (auto &t : w->second) {
                if (web_dismissed.count(t)) continue;
                if (!k++) el("text", -1, u::fmt(u::tr("Pesquisar no %s"), ENGINES[engine_index()].name), "");
                el("entry", ID_SUGGEST + (int)suggested.size(), t + "\t", "\t" + std::string(ICON_SEARCH));
                suggested.push_back(address_from_input(t, search_url()));
                web_terms.push_back(t);
            }
        }
        if (!local) return;
        bool any = false;
        size_t n = 0;
        for (auto &f : store.read("favoritos")) {
            if (f.size() < 2 || !match(f[0], f[1]) || n >= 8) continue;
            if (!n++) el("text", -1, u::tr("Favoritos"), "");
            el("entry", ID_SUGGEST + (int)suggested.size(), clean_text(f[0]).substr(0, 200) + "\t" + f[1].substr(0, 300), (f.size() > 2 ? when(f[2]) : "") + "\t" + site_icon(f[1]));
            suggested.push_back(f[1]);
        }
        any = n > 0;
        auto hist = store.read("historico");
        std::set<std::string> seen;
        n = 0;
        for (auto h = hist.rbegin(); h != hist.rend() && n < 30; ++h) {
            if (h->size() < 3 || !seen.insert((*h)[2]).second || !match((*h)[1], (*h)[2])) continue;
            if (!n++) el("text", -1, u::tr("Histórico"), "");
            el("entry", ID_SUGGEST + (int)suggested.size(), clean_text((*h)[1]).substr(0, 200) + "\t" + (*h)[2].substr(0, 300), when((*h)[0]) + "\t" + site_icon((*h)[2]));
            suggested.push_back((*h)[2]);
        }
        any |= n > 0;
        if (!any && web_terms.empty()) el("text", -1, q.empty() ? u::tr("Os seus favoritos e o histórico aparecem aqui.") : u::tr("Nada nos favoritos nem no histórico."), "");
    }

    // New identity: the icons kept from visits go with the history (the ones of shortcuts stay)
    void forget_site_icons() {
        icon_queue.clear();
        icon_asked.clear();
        icon_specs.clear();
        if (!store.on) return;
        std::string dir = store.dir + "/icones";
        std::vector<kdirent_t> all;
        if (u::list_dir(dir, all) < 0) return;
        for (auto &d : all) {
            std::string n = d.name;
            if (u::starts_with(n, "s-") && u::ends_with(n, ".img")) sys_unlink((dir + "/" + n).c_str());
        }
    }

    // fetches the icon of one site seen, while nothing else happens; an event stops it and is handled next
    void fetch_queued_icon() {
        auto job = icon_queue.front();
        icon_queue.pop_front();
        Url x = parse_url(job.first);
        std::string path = b.site_icon_path(x.host);
        if (path.empty() || u::exists(path)) return;
        bool stopped = false;
        b.cancelled = [&] {
            std::string e;
            int got = appwin::next(win, 0, e);
            if (got > 0) stash.push_back(e);
            if (got != 0) stopped = true;  // an event, or the window closed
            return stopped;
        };
        std::string icon = b.fetch_icon(x, b.page.u.host == x.host ? &b.page : nullptr);
        b.cancelled = nullptr;
        if (stopped && icon.empty()) {
            if (job.second < 2) icon_queue.push_back({job.first, job.second + 1});
            return;
        }
        if (u::mkdir_p(u::dirname(path), 0700) >= 0) u::write_file(path, icon, false, 0600);
        icon_specs.erase(x.host);
    }

    // ----- the look of Véu: it is picked here, the window only paints it -----
    // the bottom bar gray; the menu white, with dark text; Desktop and Find in page, where they cannot be used, a
    // darker gray circle with the icon almost gone; touch and hold opens the options of the ad blocker
    // the circles of the menu a very dark gray. From UI_APP on: while the search bar is typed in, on a light phone,
    // the screen and the status bar white and the suggestions in black; and captures where the Ajustes allow them
    std::string look() const {
        // only the ad blocker does something when held: the other icons of the menu do not vibrate when held
        std::string s = "hold=" + std::to_string(ID_BLOCKED) + ";ring=#2C2C30;";
        if (ui >= UI_APP && capture_allowed()) s += "capture=1;";
        if (ui >= UI_THEME) {  // one theme for everything
            if (dark())
                return s + "theme=dark;window=#222226;status=#222226;head=#222226;foot=#2A2A30;sheet=#2A2A30;sheettext=#FFFFFF;gray=#222226;pill=#3A3A42;card=#343438;bar=#FFFFFF;"
                           "fg=#FFFFFF;dim=#FFFFFF;text=#FFFFFF;entrytext=#FFFFFF;entrydim=#FFFFFF;off=#4A4A52;officon=#6A6A72;ring=#4A4A52" + (b.page.dark ? ";paper=#222226" : "");
            return s + (b.page.dark ? "paper=#222226;" : "") + "theme=light;window=#FFFFFF;status=#FFFFFF;head=#FFFFFF;foot=#E8EAED;sheet=#FFFFFF;sheettext=#000000;gray=#FFFFFF;pill=#EEF0F2;card=#F1F3F4;bar=#000000;"
                       "fg=#000000;dim=#000000;text=#000000;entrytext=#000000;entrydim=#000000;off=#9AA0A6;officon=#A7ACB1";
        }
        if (b.anon) return s + "foot=#2A2A30;off=#4A4A52;officon=#56565E";
        s += phone_dark ? "foot=#2A2A30;" : "foot=#E8EAED;";
        if (ui >= UI_APP && focused && !phone_dark) s += "gray=#FFFFFF;pill=#EEF0F2;entrytext=#000000;entrydim=#000000;text=#000000;status=#FFFFFF;";
        return s + "sheet=#FFFFFF;sheettext=#2E2E33;off=#9AA0A6;officon=#A7ACB1";
    }
    // Ajustes > Geral > Tema: "claro", "escuro" or the one of the system; anonymous tabs are always dark
    bool dark() const {
        if (b.anon) return true;
        std::string t = setting("tema");
        return t == "escuro" || (t != "claro" && phone_dark);
    }
    // the internal page on the screen again, when the theme changed
    void apply_theme() {
        bool now = ui >= UI_THEME && dark();
        if (now == b.dark) return;
        b.dark = now;
        if (b.page.url.compare(0, 6, "about:") == 0) b.load(b.page.url, "GET", "", false);
    }
    // Permitir captura de tela: "abas", "anonimas" or "ambas"; in the tab manager, the kind it shows
    bool capture_allowed() const {
        std::string m = setting("captura");
        bool anon = screen == "tabs" ? tabs_anon : b.anon;
        return m == "ambas" || (m == "abas" && !anon) || (m == "anonimas" && anon);
    }

    // ----- screens over the page: back goes to the one each was opened from -----
    void open_screen(const std::string &name) {
        if (!screen.empty() && screen != "menu" && screen != name) trail.push_back(screen);
        screen = name;
    }
    void go_back() {
        if (trail.empty()) {
            screen.clear();
            return;
        }
        screen = trail.back();
        trail.pop_back();
    }
    // the name of the screen, in the bar at the top in place of the search bar
    std::string screen_name() const {
        static const std::pair<const char *, const char *> names[] = {
            {"ajustes", "Ajustes"}, {"set-geral", "Geral"}, {"set-inicio", "Página inicial"}, {"set-pesquisa", "Pesquisa"}, {"set-abas", "Abas"},
            {"set-privacidade", "Privacidade e segurança"}, {"bloqueador", "Bloqueador de anúncios"}, {"set-tor", "Rede Tor"},
            {"set-downloads", "Downloads"}, {"set-torrent", "Torrent"}, {"pais", "País de saída"}, {"pontes", "Pontes"}, {"permitidos", "Sites permitidos"},
            {"meus-bloqueios", "Meus bloqueios"}, {"permissoes", "Permissões de sites"}, {"permissao-site", ""}, {"pasta", "Pasta de download"}, {"fav", "Favoritos"}, {"hist", "Histórico"}, {"down", "Download"}, {"conta", "Conta"},
            {"add", "Novo atalho"}, {"edit", "Editar atalhos"}};
        if (screen == "permissao-site") return perm_site;
        for (auto &n : names)
            if (screen == n.first) return u::tr(n.second);
        return "Véu";
    }

    // the name of a screen in big letters: windows from UI_TITLE on have it in the bar at the top, next to back
    template <class El>
    void heading(El &el, const std::string &name) {
        if (ui < UI_TITLE) el("title", -1, name, "");
    }
    // a screen with nothing to show: an icon (if any) and a line, in the middle
    template <class El>
    void empty_state(El &el, const std::string &text, const char *ic) {
        if (ui >= UI_EMPTY) {  // nothing there: faint, and a tap does nothing
            el("empty", -1, text, ic ? ic : "");
            return;
        }
        if (ui < UI_DOCK) {
            el("text", -1, text, "center");
            return;
        }
        el("text", -1, "\n\n\n\n\n\n", "");
        if (!ic) {
            el("text", -1, text, "center");
            return;
        }
        el("grid", -1, "", "1");
        el("icon", -1, text, ic);
        el("text", -1, text, "");
        el("end", -1, "", "");
    }

    // ----- Pesquisa -----
    // the icon of a search engine: its picture in /usr/share/veu/icones, the one kept from a visit, or a magnifier
    std::string engine_icon(size_t i) {
        if (ui < UI_TITLE) return ICON_SEARCH;
        auto kept = engine_icons.find(i);
        if (kept != engine_icons.end()) return kept->second;
        std::string data, path = std::string(ICONS) + ENGINES[i].icon;
        Image img;
        if (u::read_file(path, data) >= 0 && !data.empty() && data.size() <= MAX_ICON && decode_image(data, img)) {
            img = downscale(img, 48, 48);
            std::string raw(img.rgba.begin(), img.rgba.end());
            return engine_icons[i] = "img:" + std::to_string(img.w) + "x" + std::to_string(img.h) + ":" + base64_encode(raw);
        }
        std::string spec = site_icon(ENGINES[i].url);
        return u::starts_with(spec, "img:") ? spec : std::string(ICON_SEARCH);
    }
    bool web_suggestions_on() const { return flag("sugestoes_pesquisa"); }
    // what the search engine suggests for q: asked after a pause in the typing, and given up at the next event
    void fetch_web_suggestions() {
        std::string q = trim(query);
        if (q.empty() || q.size() > 200 || web_suggest.count(q) || parse_url(q).http()) return;
        std::string tpl = ENGINES[engine_index()].suggest, url;
        size_t at = tpl.find("%s");
        url = tpl.substr(0, at) + url_encode(q) + tpl.substr(at + 2);
        bool stopped = false;
        b.cancelled = [&] {
            std::string e;
            int got = appwin::next(win, 0, e);
            if (got > 0) stash.push_back(e);
            if (got != 0) stopped = true;  // an event, or the window closed
            return stopped;
        };
        Response r = b.get(parse_url(url), true);
        b.cancelled = nullptr;
        if (stopped) return;
        std::vector<std::string> found;
        if (r.error.empty() && r.status == 200) found = suggest_list(r.body);
        if (web_suggest.size() > 40) web_suggest.clear();
        web_suggest[q] = found;  // nothing found is kept too: it is not asked again
        if (q == trim(query) && focused) post();
    }
    // ["what was typed", ["first", "second", ...]]: the strings of the second list, at most 5
    static std::vector<std::string> suggest_list(const std::string &json) {
        std::vector<std::string> out;
        size_t i = json.find('[');
        if (i == std::string::npos) return out;
        i = json.find('[', i + 1);
        if (i == std::string::npos) return out;
        for (i++; i < json.size() && json[i] != ']' && out.size() < 5;) {
            if (json[i] != '"') {
                i++;
                continue;
            }
            std::string v;
            for (i++; i < json.size() && json[i] != '"'; i++) {
                if (json[i] == '\\' && i + 1 < json.size()) {
                    char c = json[++i];
                    if (c == 'u' && i + 4 < json.size()) {  // a "u" and four hex digits, in UTF-8
                        unsigned cp = (unsigned)strtoul(json.substr(i + 1, 4).c_str(), nullptr, 16);
                        i += 4;
                        if (cp < 0x80) v += (char)cp;
                        else if (cp < 0x800) v += (char)(0xC0 | cp >> 6), v += (char)(0x80 | (cp & 0x3F));
                        else v += (char)(0xE0 | cp >> 12), v += (char)(0x80 | (cp >> 6 & 0x3F)), v += (char)(0x80 | (cp & 0x3F));
                    } else v += c == 'n' ? ' ' : c == 't' ? ' ' : c;
                } else v += json[i];
            }
            i++;
            v = trim(clean_text(v));
            if (!v.empty()) out.push_back(v.substr(0, 200));
        }
        return out;
    }

    // ----- Privacidade e segurança: how safe the Ajustes leave the person -----
    // Tor 2 (direct with DNS seguro 1), the ad blocker 1, JavaScript off or restricted 1:
    // 0-1 Sem segurança, 2-3 Seguro, 4 Muito seguro
    // the level counts every option that protects: how much of them is on, from 0 to 100. Tor counts twice
    // (it hides who is browsing); outside it, the DNS seguro counts once
    int safety_score() const {
        bool tor = !b.direct || b.anon;
        std::string capture = setting("captura");
        const bool on[] = {
            tor, tor || flag("dns_seguro", true),
            b.block_on, b.block_tabs,
            !b.all_js || b.js_restricted,
            !flag("cookies", true),
            flag("somente_https"),
            flag("digital_veu"), flag("digital_anon"),
            capture.empty() || capture == "nenhuma",
            !web_suggestions_on(),
            flag("apagar_ao_sair"), flag("fechar_anon"),
        };
        int n = 0, all = (int)(sizeof on / sizeof on[0]);
        for (bool v : on) n += v;
        return n * 100 / all;
    }
    // the bar of the level: it fills up as options are turned on, in the color of the level (red, yellow, green);
    // the rest of it the same color, faded
    static std::string level_picture(int score, int W, int H, uint32_t back) {
        std::vector<uint16_t> px((size_t)W * H);
        auto rgb = [](uint32_t c) { return (uint16_t)((((c >> 16) & 0xFF) >> 3) << 11 | (((c >> 8) & 0xFF) >> 2) << 5 | ((c & 0xFF) >> 3)); };
        uint16_t bg = rgb(back);
        bool dark = back == 0x222226;
        for (auto &p : px) p = bg;
        static const uint32_t full[] = {0xD93025, 0xF9AB00, 0x1E8E3E}, faded[] = {0xF6CBC8, 0xFDE6B0, 0xBFE0C8}, faded_dark[] = {0x5A2E2C, 0x5C4A1E, 0x23452E};
        int level = score < 40 ? 0 : score < 70 ? 1 : 2, r = H / 2;
        score = score < 0 ? 0 : score > 100 ? 100 : score;
        int filled = score == 0 ? 0 : std::max(H, W * score / 100);  // a little dot even with one option on
        uint16_t c = rgb(full[level]), rest = rgb(dark ? faded_dark[level] : faded[level]);
        for (int y = 0; y < H; y++)
            for (int x = 0; x < W; x++) {
                int cx = x < r ? r : x >= W - r ? W - r - 1 : x;  // round ends
                if ((x - cx) * (x - cx) + (y - r) * (y - r) > r * r) continue;
                px[(size_t)y * W + x] = x < filled ? c : rest;
            }
        std::string raw(px.size() * 2, '\0');
        for (size_t i = 0; i < px.size(); i++) raw[2 * i] = (char)(px[i] & 0xFF), raw[2 * i + 1] = (char)(px[i] >> 8);
        return base64_encode(raw);
    }
    // "2 B", "1.5 MB": as the app Arquivos shows it
    static std::string size_text(uint64_t n) {
        std::string t = u::human_size(n);
        char unit = t.back();
        t.pop_back();
        return t + " " + (unit == 'B' ? "B" : std::string(1, unit) + "B");
    }
    // the icon of a file, by its format
    static const char *file_icon(const std::string &name) {
        size_t dot = name.rfind('.');
        std::string e = dot == std::string::npos ? "" : name.substr(dot + 1);
        for (auto &c : e) c = (char)tolower((unsigned char)c);
        static const struct {
            const char *icon, *formats;
        } kinds[] = {
            {ICON_IMAGE, " jpg jpeg png gif webp bmp svg heic heif ico avif "},
            {ICON_VIDEO, " mp4 mkv webm mov m4v 3gp avi "},
            {ICON_MUSIC, " mp3 ogg oga opus wav m4a flac aac mid midi "},
            {ICON_PDF, " pdf "},
            {ICON_DOC, " txt md doc docx odt rtf epub log "},
            {ICON_TABLE, " xls xlsx ods csv tsv "},
            {ICON_SLIDES, " ppt pptx odp "},
            {ICON_ZIP, " zip tar gz tgz xz bz2 7z rar zst "},
            {ICON_PACKAGE, " spi apk deb rpm exe iso img "},
            {ICON_CODE, " html htm xml json js css c cpp h java py sh "},
        };
        if (!e.empty() && e.find(' ') == std::string::npos)
            for (auto &k : kinds)
                if (strstr(k.formats, (" " + e + " ").c_str())) return k.icon;
        return ICON_FILE;
    }
    // a folder of the person: inside the home, without ".."
    static bool inside_home(const std::string &p) {
        std::string h = u::home();
        return p.find("/..") == std::string::npos && (p == h || u::starts_with(p, h + "/")) && u::is_dir(p);
    }
    // where the app Arquivos writes the folder chosen in it ("pick:")
    static std::string picked_file() { return u::home() + "/.cache/pasta-escolhida"; }
    void use_folder(const std::string &dir) {
        set_setting("pasta_download", dir);
        apply_settings();
        b.notice = u::fmt(u::tr("Os arquivos vão para %s."), home_path(dir).c_str());
    }
    // back from the app Arquivos: the folder chosen there, if one was
    void take_picked() {
        std::string dir;
        if (!picking || u::read_file(picked_file(), dir) < 0) return;
        picking = false;
        sys_unlink(picked_file().c_str());
        while (!dir.empty() && dir.back() == '\n') dir.pop_back();
        if (inside_home(dir)) use_folder(dir);
    }
    // how a folder is shown: from the home ("Download", "Documentos/Livros"), the home itself as "~"
    static std::string home_path(const std::string &p) {
        std::string h = u::home();
        if (p == h) return "~";
        return u::starts_with(p, h + "/") ? p.substr(h.size() + 1) : p;
    }
    // JavaScript: "" off, "completo" (sem restrição) or "restrito" (com restrição)
    std::string js_mode() const {
        std::string m = setting("javascript");
        return m == "completo" || m == "restrito" ? m : "";
    }
    size_t engine_index() const {
        std::string k = setting("pesquisa");
        for (size_t i = 0; i < sizeof ENGINES / sizeof ENGINES[0]; i++)
            if (k == ENGINES[i].key) return i;
        return 0;
    }
    std::string search_url() const { return ENGINES[engine_index()].url; }

    // ----- what the blocker stopped: per day (the last 30) and per site (the 50 with most) -----
    // the new entries of what was blocked on this page go to the statistics; anonymous tabs keep nothing
    void count_blocked() {
        if (b.anon || !store.on) return;
        const void *doc = b.page.doc.get();
        if (doc != counted_doc || b.page.blocked.size() < counted_n) counted_doc = doc, counted_n = 0;
        if (b.page.blocked.size() == counted_n) return;
        std::string ad = u::tr("rastreador: "), tab = u::tr("aba de anúncio: ");
        long long ads = 0, tabs_n = 0;
        for (size_t i = counted_n; i < b.page.blocked.size(); i++) {
            if (u::starts_with(b.page.blocked[i], ad)) ads++;
            else if (u::starts_with(b.page.blocked[i], tab)) tabs_n++;
        }
        counted_n = b.page.blocked.size();
        if (ads || tabs_n) add_stats(ads, tabs_n, b.page.first_party);
    }
    void add_stats(long long ads, long long tabs_n, const std::string &site) {
        std::string today = u::time_string(time(nullptr), "%Y%m%d");
        auto days = store.read("bloqueio-estatisticas");
        bool found = false;
        for (auto &r : days) {
            if (r.size() < 3 || r[0] != today) continue;
            r[1] = std::to_string(atoll(r[1].c_str()) + ads);
            r[2] = std::to_string(atoll(r[2].c_str()) + tabs_n);
            found = true;
        }
        if (!found) days.push_back({today, std::to_string(ads), std::to_string(tabs_n)});
        std::sort(days.begin(), days.end());
        if (days.size() > 30) days.erase(days.begin(), days.end() - 30);
        store.write("bloqueio-estatisticas", days);
        if (site.empty() || site == "veu") return;
        auto sites = store.read("bloqueio-sites");
        found = false;
        for (auto &r : sites)
            if (r.size() >= 2 && r[0] == site) r[1] = std::to_string(atoll(r[1].c_str()) + ads + tabs_n), found = true;
        if (!found) sites.push_back({site, std::to_string(ads + tabs_n)});
        std::stable_sort(sites.begin(), sites.end(), [](const std::vector<std::string> &x, const std::vector<std::string> &y) {
            return (x.size() > 1 ? atoll(x[1].c_str()) : 0) > (y.size() > 1 ? atoll(y[1].c_str()) : 0);
        });
        if (sites.size() > 50) sites.resize(50);
        store.write("bloqueio-sites", sites);
    }
    struct Day {
        std::string label;
        long long ads = 0, tabs = 0;
    };
    // the last 7 days, oldest first
    std::vector<Day> last_days() const {
        static const char *week[] = {"dom", "seg", "ter", "qua", "qui", "sex", "sáb"};
        auto rows = store.read("bloqueio-estatisticas");
        std::vector<Day> out;
        int64_t now = time(nullptr);
        for (int k = 6; k >= 0; k--) {
            int64_t t = now - (int64_t)k * 86400;
            Day d;
            d.label = k == 0 ? u::tr("hoje") : u::tr(week[atoi(u::time_string(t, "%w").c_str()) % 7]);
            std::string key = u::time_string(t, "%Y%m%d");
            for (auto &r : rows)
                if (r.size() >= 3 && r[0] == key) d.ads = atoll(r[1].c_str()), d.tabs = atoll(r[2].c_str());
            out.push_back(d);
        }
        return out;
    }
    static std::string thousands(long long n) {
        std::string s = std::to_string(n < 0 ? 0 : n), out;
        for (size_t i = 0; i < s.size(); i++) {
            if (i && (s.size() - i) % 3 == 0) out += u::tr(".");
            out += s[i];
        }
        return out;
    }
    // the bars of the 7 days, drawn here: a picture of W x H in RGB565, as the window takes it ("canvas")
    static std::string chart_picture(const std::vector<Day> &days, int W, int H) {
        std::vector<uint16_t> px((size_t)W * H);
        auto rgb = [](uint32_t c) { return (uint16_t)((((c >> 16) & 0xFF) >> 3) << 11 | (((c >> 8) & 0xFF) >> 2) << 5 | ((c & 0xFF) >> 3)); };
        auto rect = [&](int x0, int y0, int x1, int y1, uint32_t c, int radius = 0) {  // radius rounds the top corners
            uint16_t v = rgb(c);
            for (int y = std::max(0, y0); y < std::min(H, y1); y++)
                for (int x = std::max(0, x0); x < std::min(W, x1); x++) {
                    if (radius > 0 && y < y0 + radius) {
                        int cx = x < x0 + radius ? x0 + radius : x >= x1 - radius ? x1 - radius - 1 : x, cy = y0 + radius;
                        if ((x - cx) * (x - cx) + (y - cy) * (y - cy) > radius * radius) continue;
                    }
                    px[(size_t)y * W + x] = v;
                }
        };
        // a white card with round corners on the background of the screen
        rect(0, 0, W, H, 0xFAFAFB);
        rect(0, 0, W, H, 0xFFFFFF, 24);
        for (int y = H - 24; y < H; y++)  // the bottom corners too
            for (int x = 0; x < W; x++) {
                int cx = x < 24 ? 24 : x >= W - 24 ? W - 25 : x, cy = H - 25;
                if (y > cy && (x - cx) * (x - cx) + (y - cy) * (y - cy) > 24 * 24) px[(size_t)y * W + x] = rgb(0xFAFAFB);
            }
        long long top = 1;
        for (auto &d : days) top = std::max(top, d.ads + d.tabs);
        int base = H - 24, room = base - 28, slot = W / (int)std::max<size_t>(days.size(), 1);
        for (int k = 1; k <= 2; k++) rect(16, base - room * k / 2, W - 16, base - room * k / 2 + 2, 0xEEF0F2);  // half and the top
        for (size_t i = 0; i < days.size(); i++) {
            int x0 = (int)i * slot + slot / 5, x1 = (int)(i + 1) * slot - slot / 5;
            long long all = days[i].ads + days[i].tabs;
            if (!all) {
                rect(x0, base - 6, x1, base, 0xE3E5E8, 3);
                continue;
            }
            int h = std::max(8, (int)(room * all / top)), ha = (int)((long long)h * days[i].ads / all);
            rect(x0, base - h, x1, base - ha, 0xA5D6A7, ha == h ? 0 : 10);  // the tabs on top, light green
            rect(x0, base - ha, x1, base, 0x2E9D4A, ha == h ? 10 : 0);      // ads and trackers, green
        }
        rect(16, base, W - 16, base + 2, 0xDADCE0);
        std::string raw(px.size() * 2, '\0');
        for (size_t i = 0; i < px.size(); i++) raw[2 * i] = (char)(px[i] & 0xFF), raw[2 * i + 1] = (char)(px[i] >> 8);
        return base64_encode(raw);
    }
    // the top of the blocker: the total, the chart of the week with its days, and the numbers
    template <class El>
    void stats_view(El &el, bool compact) {
        auto days = last_days();
        long long ads = 0, tabs_n = 0;
        for (auto &d : days) ads += d.ads, tabs_n += d.tabs;
        el("title", -1, u::fmt(u::tr("%s bloqueados"), thousands(ads + tabs_n).c_str()), "");
        el("text", -1, b.anon ? u::tr("Nos últimos 7 dias. As abas anônimas não entram na conta.") : u::tr("Nos últimos 7 dias"), "");
        if (compact) {
            el("canvas", ID_CHART, "700x260", chart_picture(days, 700, 260));
            el("grid", -1, "", "7");
            for (auto &d : days) el("text", -1, d.label, "");
            el("end", -1, "", "");
        }
        el("text", -1, u::tr("Estatísticas"), "");
        if (compact) el("list", -1, "", "");
        el("item", -1, u::fmt(u::tr("Anúncios e rastreadores: %s"), thousands(ads).c_str()), compact ? ICON_BLOCK : "");
        el("item", -1, u::fmt(u::tr("Abas de anúncio: %s"), thousands(tabs_n).c_str()), compact ? ICON_TAB : "");
        auto sites = store.read("bloqueio-sites");
        if (!sites.empty()) el("text", -1, u::tr("Sites com mais bloqueios"), "");
        for (size_t i = 0; i < sites.size() && i < 3; i++)
            if (sites[i].size() >= 2) el("item", -1, u::fmt(u::tr("%s: %s"), sites[i][0].c_str(), thousands(atoll(sites[i][1].c_str())).c_str()), compact ? ICON_DIRECT : "");
        el("item", ID_STATS_RESET, u::tr("Zerar estatísticas"), compact ? ICON_DELETE : "");
        if (compact) el("end", -1, "", "");
    }

    /** About how many bytes this tab keeps: decoded pictures, the page, its nodes and its text. */
    size_t memory_used() const {
        size_t n = b.page.raw.size() + b.page.url.size();
        for (auto &kv : b.page.pictures) n += kv.second.img.rgba.capacity() + sizeof(Picture) + kv.first.size();
        if (b.page.doc) {
            n += b.page.doc->pool.size() * (sizeof(Node) + 64);
            for (auto &node : b.page.doc->pool) n += node->text.capacity();
        }
        for (auto &c : b.page.console) n += c.size();
        return n;
    }

    std::string frame(const std::string &loading = "", bool keep_page = false) {
        std::string o;
        auto add = [&](const std::string &x) {
            o += x;
            o += '\0';
        };
        auto el = [&](const char *type, int id, const std::string &text, const std::string &extra) { add(type), add(std::to_string(id)), add(text), add(extra); };
        if (!finding && !b.find_q.empty()) b.clear_find();
        bool over = editing || !screen.empty() || focused || locked;
        add(std::to_string(ack));
        add((over ? std::string("Véu") : page_title().empty() ? std::string("Véu") : page_title()).substr(0, 120));
        add(over || !loading.empty() || !b.back_list.empty() ? "" : "1");  // back goes back in the page or closes a screen
        add(b.notice);
        b.notice.clear();
        if (b.anon) el("mode", -1, "dark", "");
        if (ui >= UI_STYLE) el("style", -1, look(), "");
        if (ui >= UI_THEME && (b.tor_starting || b.net.tor > 0)) {  // in every frame: the notification goes away with it
            if (!b.tor_starting) el("pin", -1, u::tr("Conectado à rede tor"), ui >= UI_PICK ? "100" : "");
            else if (ui >= UI_PICK) el("pin", -1, u::fmt(u::tr("Conectando à rede tor · %d%%"), b.tor_pct), std::to_string(b.tor_pct));
            else el("pin", -1, u::tr("Conectando à rede tor"), "");
        }
        for (auto &a : actions) el("action", -1, a, "");
        actions.clear();
        if (memory_asked) {  // for the Monitor: the pictures, the page and its nodes (an estimate)
            memory_asked = false;
            el("memory", -1, std::to_string(memory_used()), "");
        }
        if (locked) {  // only the lock until the phone confirms who uses Véu
            el("title", -1, u::tr("Véu bloqueado"), "");
            el("text", -1, b.anon && !flag("digital_veu") ? u::tr("As abas anônimas pedem a sua digital.") : u::tr("O Véu pede a sua digital para abrir."), "");
            el("button", ID_UNLOCK, u::tr("Desbloquear"), "");
            return o;
        }
        if (screen == "tabs") return tab_manager(o, el);

        // the bar at the top: search or address, and the state of the connection. The search bar is only on the
        // home page and on sites: the other screens have back and their name there
        if (screen.empty()) trail.clear();
        bool login = !b.login_back.empty();  // the login of Email: no search bar, only X and the site
        bool searchbar = !login && (screen.empty() || screen == "menu");
        // on a site, the bar hides while the page scrolls down (not while typing, loading or finding)
        bool hides = ui >= UI_SCROLL && !login && screen.empty() && is_site() && !focused && !editing && !finding && loading.empty();
        // pulling down at the top of a site reloads it (not while typing, finding or already loading)
        std::string headx = hides ? "hide" : "";
        if (hides && ui >= UI_PULL) headx += " pull:" + std::to_string(ID_RELOAD);
        el("head", -1, "", headx);
        std::string hint = b.anon ? u::tr("Aba anônima: pesquisar ou digitar endereço") : u::tr("Pesquisar ou digitar endereço");
        if (login) {
            el("row", -1, "", "");
            el(ui >= UI_TITLE ? "title" : "text", -1, b.page.u.host.empty() ? std::string("Véu") : b.page.u.host, "");
            el("icon", ID_LOGIN_CLOSE, u::tr("Fechar"), ICON_CLOSE);  // on the right
            el("end", -1, "", "");
        } else if (!searchbar) {
            el("row", -1, "", "");
            el("icon", ID_SCREEN_BACK, u::tr("Voltar"), ICON_BACK);
            el(ui >= UI_TITLE ? "title" : "text", -1, screen_name(), "");  // from UI_TITLE on, big: the title of the screen
            el("end", -1, "", "");
        } else if (finding && !focused) {
            // Find in page: the field, previous, next and close; how many were found below it
            el(ui >= UI_PILL ? "pill" : "row", -1, "", "");
            el("input", ID_FIND, u::tr("Localizar na página"), b.find_q);
            el("icon", ID_FIND_PREV, u::tr("Anterior"), std::string(ICON_UP) + (b.found.empty() ? ":off" : ""));
            el("icon", ID_FIND_NEXT, u::tr("Próximo"), std::string(ICON_EXPAND) + (b.found.empty() ? ":off" : ""));
            el("icon", ID_FIND_CLOSE, u::tr("Fechar busca"), ICON_CLOSE);
            el("end", -1, "", "");
            if (!b.find_q.empty())
                el("text", ID_STATUS, b.found.empty() ? u::tr("Nenhum resultado") : u::fmt(u::tr("%d de %zu"), b.found_at + 1, b.found.size()), "");
        } else if (ui >= UI_PILL) {
            // the search bar, with the star and reload inside it on a site (not while typing)
            bool tools = is_site() && !focused && loading.empty() && screen.empty() && !editing;
            bool fav = tools && favorite_index() >= 0;
            bool stop = ui >= UI_SCROLL && !loading.empty();  // loading: stop takes the place of reload
            el("pill", -1, "", "");
            if (tools) el("icon", ID_FAV_TOGGLE, fav ? u::tr("Remover dos favoritos") : u::tr("Adicionar aos favoritos"), fav ? ICON_STAR : ICON_STAR_OUTLINE);
            el("input", ID_ADDRESS, hint, address);
            if (stop) el("icon", ID_STOP, u::tr("Parar"), ICON_CLOSE);
            else if (tools) el("icon", ID_RELOAD, u::tr("Recarregar"), ICON_RELOAD);
            el("end", -1, "", "");
        } else {
            el("row", -1, "", "");
            el("input", ID_ADDRESS, hint, address);
            el("end", -1, "", "");
        }
        if (!loading.empty() && login) {  // the login: only the thin yellow bar at the top, never a line of text
            el("progress", ID_LOADBAR, std::to_string(std::max(2, std::min(100, b.load_pct))), "thin:FFC107");
        } else if (!loading.empty() && ui >= UI_SCROLL && searchbar && !finding) {
            // a thin yellow bar under the search bar: how far the page is (no line of text)
            el("progress", ID_LOADBAR, std::to_string(std::max(2, std::min(100, b.load_pct))), "thin:FFC107");
        } else if (!loading.empty()) {
            el("row", -1, "", "");
            el("text", ID_STATUS, loading, "");
            el("button", ID_STOP, u::tr("Parar"), "");
            el("end", -1, "", "");
        } else if (!finding && searchbar) {
            // under the bar only a risk is shown; what was blocked and JavaScript are in the menu
            std::string warn;
            if (b.page.u.scheme == "http" && !b.page.u.onion()) warn = u::tr("⚠ Sem criptografia: o que você vê e envia pode ser lido no caminho");
            if (!warn.empty()) el("text", ID_STATUS, warn, "");
        }
        el("end", -1, "", "");

        // the bar at the bottom: back, forward, menu and the tabs (not while the search bar is typed in, nor in the login)
        if (!focused && !login) {
            el("foot", -1, "", "");
            el("icon", ID_BACK, u::tr("Voltar"), std::string(ICON_BACK) + (b.back_list.empty() ? ":off" : ""));
            el("icon", ID_FORWARD, u::tr("Avançar"), std::string(ICON_NEXT) + (b.forward_list.empty() ? ":off" : ""));
            el("icon", ID_HOME, u::tr("Início"), std::string(ICON_HOME) + (b.page.url == HOME && screen.empty() ? ":off" : ""));
            el("icon", ID_MENU, u::tr("Menu"), screen == "menu" ? ICON_CLOSE : ICON_MENU);
            size_t mine = 0;
            for (auto &t : tabs()) mine += t.anon == b.anon;
            el("count", ID_TABS, u::tr("Abas"), std::to_string(std::max<size_t>(mine, 1)));
            el("end", -1, "", "");
        }

        if (login) {
            if (b.page.url != login_url) login_url = b.page.url, login_since = sys_uptime();
            bool shown = false;
            for (auto &op : b.page.lay.ops)
                if (op.kind == Op::Text || op.kind == Op::Field) {
                    shown = true;
                    break;
                }
            // a minute and nothing to read: never an empty, silent window
            if (!shown && login_since && sys_uptime() - login_since > 60000) {
                el("title", -1, u::tr("A página está demorando para carregar"), "");
                el("text", -1, u::tr("O site ainda não mostrou nada. Você pode esperar mais ou tentar de novo."), "");
                el("button", ID_RELOAD, u::tr("Tentar de novo"), "");
                return o;
            }
        }
        if (!loading.empty() && !keep_page) return o;  // keep_page: the page stays under the thin bar
        if (ask_shortcut) {  // over the home page
            el("form", ID_SC_FORM, std::string(u::tr("Novo atalho")) + "\t" + u::tr("Salvar"), std::string(u::tr("Nome")) + "\x1f" + sc_name + "\t" + u::tr("Link") + "\x1f" + sc_url);
            ask_shortcut = false;
        }
        if (editing) {
            std::string type = lower(editing->get("type"));
            std::string label = editing->get("placeholder");
            if (label.empty()) label = editing->get("aria-label");
            if (label.empty()) label = editing->get("name");
            if (editing->is("select")) {
                el("title", -1, label.empty() ? u::tr("Escolha uma opção") : clean_text(label), "");
                int k = 0;
                walk(editing, [&](Node *x) {
                    if (x->is("option")) {
                        if (k < ID_SC_DEL - ID_OPTION) el("item", ID_OPTION + k, clean_text(trim(x->text_content())), "");
                        k++;
                        return false;
                    }
                    return true;
                });
                el("button", ID_FIELD_CANCEL, u::tr("Cancelar"), "");
                return o;
            }
            el("title", -1, label.empty() ? u::tr("Digite") : clean_text(label), "");
            el(type == "password" ? "password" : "input", ID_FIELD, u::tr("Texto"), edit_value);
            el("row", -1, "", "");
            el("button", ID_FIELD_OK, editing->is("textarea") ? u::tr("OK") : u::tr("Enviar"), "");
            el("button", ID_FIELD_CANCEL, u::tr("Cancelar"), "");
            el("end", -1, "", "");
            return o;
        }
        if (focused && ui >= UI_PILL) {
            suggestions(el);
            return o;
        }
        // the menu: eight options. In the sheet, a grid of four columns (a row of icons, then a row of their names)
        // and the arrow that closes it; older windows get a list
        struct Option {
            int id;
            const char *name;
            std::string icon;
        };
        // Desktop shows when it is on (windows that understand it)
        // Desktop and Find in page: green when on, gray where there is no page to use them on
        auto state = [&](bool on_now) { return ui < UI_DOCK ? std::string() : !is_site() ? std::string(":off") : on_now ? std::string(":on") : std::string(); };
        // where they cannot be used, only thin lines of the icon: almost gone on the gray circle
        // (windows from UI_STYLE on paint the icon almost the color of the circle: the whole icon then)
        bool faint = ui >= UI_DOCK && ui < UI_STYLE && !is_site();
        std::string desktop_icon = std::string(faint ? ICON_DESKTOP_FAINT : ICON_DESKTOP) + state(desktop),
                    find_icon = std::string(faint ? ICON_FIND_FAINT : ICON_FIND) + state(finding),
                    block_icon = std::string(ICON_BLOCK) + (ui >= UI_DOCK && b.block_on ? ":on" : "");  // a tap turns it on and off
        const Option options[] = {{ID_FAVS, "Favoritos", ICON_BOOKMARKS},         {ID_HISTORY, "Histórico", ICON_HISTORY},
                                  {ID_DESKTOP, "Desktop", desktop_icon},          {ID_BLOCKED, "Bloqueador de anúncio", block_icon},
                                  {ID_DOWNLOADS, "Download", ICON_DOWNLOAD},      {ID_ACCOUNT, "Conta", ICON_ACCOUNT},
                                  {ID_SETTINGS, "Ajustes", ICON_SETTINGS},        {ID_FIND, "Localizar na página", find_icon}};
        const size_t n_options = sizeof options / sizeof options[0], COLS = 4;
        bool compact = ui >= UI_COMPACT;
        auto icon = [&](const std::string &i) { return compact ? i : std::string(); };
        auto on = [&](bool v, const char *i) { return std::string(v ? "1" : "") + (compact ? std::string(" ") + i : std::string()); };
        auto menu = [&] {
            if (ui >= UI_PILL) {
                el("grid", -1, "", std::to_string(COLS));
                for (size_t at = 0; at < n_options; at += COLS) {
                    for (size_t k = at; k < at + COLS; k++) {
                        if (k < n_options) el("icon", options[k].id, u::tr(options[k].name), options[k].icon);
                        else el("text", -1, "", "");
                    }
                    for (size_t k = at; k < at + COLS && k < n_options; k++) el("text", -1, u::tr(options[k].name), "");
                    for (size_t k = n_options; k < at + COLS; k++) el("text", -1, "", "");
                }
                el("end", -1, "", "");
                el("icon", ID_SHEET, u::tr("Fechar menu"), ICON_EXPAND);
                return;
            }
            if (compact) el("list", -1, "", "");
            for (auto &op : options) el("item", op.id, u::tr(op.name), icon(op.icon));
            if (compact) el("end", -1, "", "");
        };
        if (screen == "menu" && ui < UI_PILL) {
            menu();
            return o;
        }
        // the Ajustes in categories: a title, then a card with its options
        auto card = [&](const std::string &title) {
            el("text", -1, title, "");
            if (compact) el("list", -1, "", "");
        };
        auto card_end = [&] {
            if (compact) el("end", -1, "", "");
        };
        auto blocker = [&] {
            card(u::tr("Bloqueador de anúncios"));
            el("switch", ID_SET_BLOCK, u::tr("Bloquear anúncios e rastreadores"), on(b.block_on, ICON_BLOCK));
            el("switch", ID_SET_BLOCK_TABS, u::tr("Bloquear anúncios que abrem outra aba"), on(b.block_tabs, ICON_TAB));
            if (is_site()) {
                el("switch", ID_SET_ALLOW_SITE, u::fmt(u::tr("Permitir anúncios em %s"), b.page.first_party.c_str()), on(b.block_allowed.count(b.page.first_party) > 0, ICON_DIRECT));
                el("item", ID_SET_BLOCKED_PAGE, u::fmt(u::tr("Bloqueado nesta página: %zu"), b.page.blocked.size()), icon(ICON_LIST));
            }
            el("item", ID_SET_ALLOWED, u::fmt(u::tr("Sites permitidos (%zu)"), b.block_allowed.size()), icon(ICON_DIRECT));
            size_t mine = column("bloqueio-meus").size();
            el("item", ID_SET_MINE, u::fmt(u::tr("Meus bloqueios (%zu)"), mine), icon(ICON_BLOCK));
            el("switch", ID_SET_COOKIES, u::tr("Ocultar avisos de cookies"), on(b.hide_cookie_banners, ICON_CLOSE));
            card_end();
        };
        if (screen == "bloqueador") {
            stats_view(el, compact);
            blocker();
            return o;
        }
        if (screen == "ajustes") {  // the menus, by category: each one opens its screen
            heading(el, u::tr("Ajustes"));
            card(u::tr("Geral"));
            el("item", ID_CAT_GERAL, u::tr("Geral"), icon(ICON_TUNE));
            el("item", ID_CAT_PESQUISA, u::tr("Pesquisa"), icon(ICON_SEARCH));
            card_end();
            card(u::tr("Privacidade"));
            el("item", ID_CAT_PRIV, u::tr("Privacidade e segurança"), icon(ICON_SHIELD));
            el("item", ID_CAT_BLOCK, u::tr("Bloqueador de anúncios"), icon(ICON_BLOCK));
            el("item", ID_CAT_TOR, u::tr("Rede Tor"), icon(ICON_DIRECT));
            card_end();
            card(u::tr("Arquivos e informações"));
            el("item", ID_CAT_DOWN, u::tr("Downloads"), icon(ICON_DOWNLOAD));
            el("item", ID_CAT_TORRENT, u::tr("Torrent"), icon(ICON_BRIDGE));
            el("item", ID_ABOUT, u::tr("Sobre o Véu"), icon(ICON_INFO));
            card_end();
            return o;
        }
        if (screen == "set-geral") {
            heading(el, u::tr("Geral"));
            if (ui >= UI_THEME) {
                std::string t = setting("tema");
                if (ask_theme && ui >= UI_PICK)
                    el("pick", ID_THEME_CHOOSE, u::tr("Tema do navegador"),  // extra: the option now, \x1e, the options
                       std::string(t == "claro" ? "0" : t == "escuro" ? "1" : "2") + "\x1e" + u::tr("Claro") + "\t" + u::tr("Escuro") + "\t" +
                           u::tr("Manter tema do sistema"));
                else if (ask_theme) {
                    el("choose", ID_THEME_CHOOSE, u::tr("Tema"),
                       std::string(u::tr("Claro")) + "\x1f" + u::tr("Fundo claro e textos pretos.") + "\t" + u::tr("Escuro") + "\x1f" + u::tr("Fundo cinza e textos brancos.") + "\t" +
                           u::tr("Igual ao sistema") + "\x1f" + u::tr("Segue o tema do Shield OS."));
                }
                ask_theme = false;
                const char *name = t == "claro" ? u::tr("Claro") : t == "escuro" ? u::tr("Escuro") : ui >= UI_PICK ? u::tr("Manter tema do sistema") : u::tr("Igual ao sistema");
                card(u::tr("Aparência"));
                el("item", ID_THEME, u::fmt(u::tr("Tema: %s"), name), icon(ICON_IMAGE));
                card_end();
            }
            card(u::tr("Páginas"));
            el("switch", ID_SET_DESKTOP, u::tr("Abrir páginas no modo desktop"), on(flag("desktop_padrao"), ICON_DESKTOP));
            el("switch", ID_SET_IMAGES, u::tr("Carregar imagens"), on(b.images_all, ICON_IMAGE));
            card_end();
            return o;
        }
        if (screen == "set-pesquisa") {
            heading(el, u::tr("Pesquisa"));
            card(u::tr("Mecanismo de pesquisa"));
            size_t chosen = engine_index();
            for (size_t i = 0; i < sizeof ENGINES / sizeof ENGINES[0]; i++)
                el("item", ID_ENGINE + (int)i, std::string(i == chosen ? "✓ " : "") + ENGINES[i].name, icon(engine_icon(i)));
            card_end();
            card(u::tr("Barra de pesquisa"));
            el("switch", ID_SET_SUGGEST_WEB, u::tr("Sugestões de pesquisa"), on(web_suggestions_on(), ICON_SEARCH));
            el("switch", ID_SET_SUGGEST, u::tr("Sugestões de histórico e favoritos"), on(flag("sugestoes", true), ICON_HISTORY));
            card_end();
            return o;
        }
        if (screen == "set-privacidade") {
            heading(el, u::tr("Privacidade e segurança"));
            // Permitir captura de tela: the menu in the center, with the kinds of tabs
            if (ask_capture) {
                std::string t = u::tr("Abas"), a = u::tr("Abas anônimas"), both = u::tr("Ambos");
                if (ui >= UI_TITLE)
                    el("choose", ID_CAPTURE_CHOOSE, u::tr("Permitir captura de tela"),
                       t + "\x1f" + u::tr("Nas abas normais.") + "\t" + a + "\x1f" + u::tr("Só nas abas anônimas.") + "\t" + both + "\x1f" +
                           u::tr("Nas abas normais e nas anônimas."));
                else el("dialog", ID_CAPTURE_CHOOSE, u::tr("Permitir captura de tela"), std::string(u::tr("Cancelar")) + "\t" + t + "\t" + a + "\t" + both);
                ask_capture = false;
            }
            // Ativar javascript: the menu in the center, with the two ways
            if (ask_js) {
                std::string full = u::tr("Sem restrição"), part = u::tr("Com restrição");
                if (ui >= UI_TITLE)
                    el("choose", ID_JS_CHOOSE, u::tr("Ativar javascript"),
                       full + "\x1f" + u::tr("Os scripts podem usar a rede e guardar dados do site (cookies e localStorage).") + "\t" + part + "\x1f" +
                           u::tr("Só os scripts do próprio site, sem rede nem dados guardados."));
                else el("dialog", ID_JS_CHOOSE, u::tr("Ativar javascript"), std::string(u::tr("Cancelar")) + "\t" + full + "\t" + part);
                ask_js = false;
            }
            // the level, at the top: a bar that fills up with the options on, in the color of the level, and the names
            static const char *levels[] = {"Sem segurança", "Seguro", "Muito seguro"};
            el("canvas", ID_SEC_LEVEL, "700x28", level_picture(safety_score(), 700, 28, ui >= UI_THEME ? (dark() ? 0x222226 : 0xFFFFFF) : phone_dark ? 0x222226 : 0xFAFAFB));
            el("grid", -1, "", "3");
            for (auto *n : levels) el("text", -1, u::tr(n), "");
            el("end", -1, "", "");
            card(u::tr("Sites"));
            el("item", ID_SET_PERMS, u::tr("Permissões de sites"), icon(ICON_LIST));
            el("switch", ID_SET_COOKIES_ON, u::tr("Ativar cookies"), on(flag("cookies", true), ICON_INFO));
            el("switch", ID_SET_DNS, u::tr("DNS seguro"), on(flag("dns_seguro", true), ICON_SHIELD));
            el("switch", ID_SET_HTTPS_ONLY, u::tr("Modo somente HTTPS"), on(flag("somente_https"), ICON_LOCK));
            card_end();
            if (ui >= UI_AUTH) {
                card(u::tr("Digital"));
                el("switch", ID_SET_FP_VEU, u::tr("Ativar digital ao abrir o navegador"), on(flag("digital_veu"), ICON_LOCK));
                el("switch", ID_SET_FP_ANON, u::tr("Ativar digital nas abas anônimas"), on(flag("digital_anon"), ICON_LOCK));
                card_end();
            }
            card(u::tr("Páginas"));
            std::string js = js_mode();
            el("switch", ID_SET_JS, js.empty() ? u::tr("Ativar javascript") : js == "completo" ? u::tr("Ativar javascript: sem restrição") : u::tr("Ativar javascript: com restrição"),
               on(!js.empty(), ICON_CODE));
            if (js.empty() && is_site()) el("switch", ID_JS, u::tr("JavaScript neste site"), on(b.js_sites.count(b.page.first_party) > 0, ICON_CODE));
            std::string cap = setting("captura");
            el("switch", ID_SET_CAPTURE,
               cap == "anonimas" ? u::tr("Permitir captura de tela em abas anônimas") : cap == "ambas" ? u::tr("Permitir captura de tela em ambas as abas") : u::tr("Permitir captura de tela"),
               on(cap == "abas" || cap == "anonimas" || cap == "ambas", ICON_IMAGE));
            card_end();
            card(u::tr("Histórico"));
            if (!b.anon) el("switch", ID_SET_CLEAR_EXIT, u::tr("Apagar o histórico ao fechar o Véu"), on(flag("apagar_ao_sair"), ICON_DELETE));
            el("item", ID_IDENTITY, u::tr("Nova identidade (apaga o histórico)"), icon(ICON_IDENTITY));
            card_end();
            return o;
        }
        if (screen == "set-tor") {
            heading(el, u::tr("Rede Tor"));
            el("text", -1, u::tr("Ative a rede tor para navegar em segurança."), ui >= UI_PICK ? "lead" : "");
            if (!b.anon) {  // off, the sites see the address; anonymous tabs always use Tor
                if (compact) el("list", -1, "", "");
                el("switch", ID_TOR_ON, u::tr("Ativar tor"), on(!b.direct, ICON_SHIELD));
                card_end();
                if (b.direct) return o;
            }
            card(u::tr("Conexão"));
            std::string st = b.net.tor > 0 ? u::tr("Conectado ao Tor") : b.tor_starting ? tor_step : u::tr("Desconectado: conecta ao abrir uma página");
            el("item", ID_TOR_STATE, u::fmt(u::tr("Estado: %s"), st.c_str()), icon(ICON_INFO));
            el("item", ID_TOR_RECONNECT, u::tr("Reconectar ao Tor"), icon(ICON_RELOAD));
            card_end();
            card(u::tr("Caminho"));
            std::string cc = setting("tor_pais"), country = u::tr("Automático");
            for (auto &c : COUNTRIES)
                if (cc == c.code) country = u::tr(c.name);
            el("item", ID_TOR_COUNTRY, u::fmt(u::tr("País de saída: %s"), country.c_str()), icon(ICON_DIRECT));
            size_t bridges = column("pontes").size();
            el("item", ID_TOR_BRIDGES, flag("tor_pontes") ? u::fmt(u::tr("Pontes: ligadas (%zu)"), bridges) : u::tr("Pontes: desligadas"), icon(ICON_BRIDGE));
            card_end();
            return o;
        }
        if (screen == "set-downloads") {
            heading(el, u::tr("Downloads"));
            card(u::tr("Arquivos"));
            el("switch", ID_SET_SAVE_DIRECT, u::tr("Salvar arquivos sem perguntar"), on(b.save_direct, ICON_DOWNLOAD));
            el("item", ID_SET_DL_DIR, u::fmt(u::tr("Pasta de download: %s"), home_path(b.downloads()).c_str()), icon(ICON_FOLDER));
            el("item", ID_SET_DOWNLOADS, u::tr("Ver arquivos baixados"), icon(ICON_FOLDER));
            card_end();
            el("text", -1, u::fmt(u::tr("Os arquivos vão para %s."), home_path(b.downloads()).c_str()), "");
            return o;
        }
        if (screen == "set-torrent") {  // always on and always direct, never through Tor: the first one asks first
            heading(el, u::tr("Torrent"));
            if (ask_torrent) {
                el("dialog", ID_TORRENT_WARN, u::tr("Os outros participantes do torrent veem o seu IP: ele é sempre direto, sem o Tor. Continuar?"),
                   std::string(u::tr("Continuar")) + "\t" + u::tr("Cancelar"));
                ask_torrent = false;
            }
            std::string down = speed_limit(setting("torrent_down", "0")), up = speed_limit(setting("torrent_up", "0")), most = setting("torrent_conexoes", "30");
            card(u::tr("Velocidade"));
            el("item", ID_TORRENT_DOWN, u::fmt(u::tr("Limite de download: %s"), down.c_str()), icon(ICON_DOWNLOAD));
            el("item", ID_TORRENT_UP, u::fmt(u::tr("Limite de upload: %s"), up.c_str()), icon(ICON_UP));
            el("item", ID_TORRENT_PEERS, u::fmt(u::tr("Máximo de conexões: %s"), most.c_str()), icon(ICON_LIST));
            card_end();
            card(u::tr("Compartilhar"));
            el("switch", ID_SET_TORRENT_SHARE, u::tr("Enviar enquanto baixa"), on(flag("torrent_enviar", true), ICON_UP));
            el("switch", ID_SET_TORRENT_DHT, u::tr("Achar participantes sem rastreador (DHT)"), on(flag("torrent_dht", true), ICON_DIRECT));
            card_end();
            el("input", ID_MAGNET_INPUT, u::tr("Link magnet (magnet:?xt=...)"), magnet_input);
            el("button", ID_MAGNET_OPEN, u::tr("Abrir magnet"), "");
            return o;
        }
        if (screen == "pasta") {  // Pasta de download: the folders inside the home, one level at a time
            heading(el, u::tr("Pasta de download"));
            if (dl_browse.empty() || !inside_home(dl_browse)) dl_browse = u::home();
            el("text", -1, home_path(dl_browse), "");
            dl_folders.clear();
            std::vector<kdirent_t> all;
            if (u::list_dir(dl_browse, all) >= 0)
                for (auto &d : all) {
                    std::string n = d.name;
                    if (n.empty() || n[0] == '.' || dl_folders.size() >= 200 || !u::is_dir(dl_browse + "/" + n)) continue;
                    dl_folders.push_back(n);
                }
            if (compact) el("list", -1, "", "");
            if (dl_browse != u::home()) el("item", ID_DL_DIR_UP, u::tr("Voltar uma pasta"), icon(ICON_UP));
            for (size_t i = 0; i < dl_folders.size(); i++) el("item", ID_DL_DIR_ITEM + (int)i, clean_text(dl_folders[i]).substr(0, 200), icon(ICON_FOLDER));
            if (compact) el("end", -1, "", "");
            if (dl_folders.empty()) el("text", -1, u::tr("Nenhuma pasta aqui."), "");
            el("button", ID_DL_DIR_USE, u::tr("Usar esta pasta"), "");
            return o;
        }
        if (screen == "pais") {
            heading(el, u::tr("País de saída"));
            el("text", -1, u::tr("Os sites veem o Tor saindo por este país. Automático deixa o Tor escolher."), "");
            std::string cc = setting("tor_pais");
            if (compact) el("list", -1, "", "");
            for (size_t i = 0; i < sizeof COUNTRIES / sizeof COUNTRIES[0]; i++)
                el("item", ID_COUNTRY + (int)i, std::string(cc == COUNTRIES[i].code ? "✓ " : "") + u::tr(COUNTRIES[i].name), icon(ICON_DIRECT));
            if (compact) el("end", -1, "", "");
            return o;
        }
        if (screen == "pontes") {
            heading(el, u::tr("Pontes"));
            el("text", -1, u::tr("Pontes ajudam quando a sua rede bloqueia o Tor. Só pontes comuns: endereço:porta e, se tiver, a impressão digital."), "");
            if (compact) el("list", -1, "", "");
            el("switch", ID_BRIDGE_USE, u::tr("Usar pontes"), on(flag("tor_pontes"), ICON_BRIDGE));
            if (compact) el("end", -1, "", "");
            el("input", ID_BRIDGE_INPUT, u::tr("Ponte (ex.: 192.0.2.1:443)"), bridge_input);
            el("button", ID_BRIDGE_ADD, u::tr("Adicionar ponte"), "");
            auto bridges = column("pontes");
            if (bridges.empty()) el("text", -1, u::tr("Nenhuma ponte."), "");
            for (size_t i = 0; i < bridges.size(); i++) el("item", ID_BRIDGE_DEL + (int)i, u::fmt(u::tr("Remover: %s"), bridges[i].c_str()), "");
            return o;
        }
        if (screen == "permissoes") {  // the sites allowed something beyond the rules: JavaScript or ads
            heading(el, u::tr("Permissões de sites"));
            perm_sites = allowed_sites();
            if (perm_sites.empty()) {
                empty_state(el, u::tr("Nenhum site com permissões permitidas"), nullptr);
                return o;
            }
            if (compact) el("list", -1, "", "");
            for (size_t i = 0; i < perm_sites.size() && i < 100; i++) {
                bool js = b.js_sites.count(perm_sites[i]) > 0, ads = b.block_allowed.count(perm_sites[i]) > 0;
                std::string what = js && ads ? u::tr("JavaScript e anúncios") : js ? u::tr("JavaScript") : u::tr("Anúncios");
                el("item", ID_PERM_SITE + (int)i, perm_sites[i] + "\n" + what, icon(ICON_DIRECT));
            }
            if (compact) el("end", -1, "", "");
            if (!js_mode().empty()) el("text", -1, u::tr("O JavaScript está ligado para todos os sites em Ativar javascript."), "");
            return o;
        }
        if (screen == "permissao-site") {  // what one site was allowed, each with a switch: off, it is gone
            heading(el, perm_site);
            bool js = b.js_sites.count(perm_site) > 0, ads = b.block_allowed.count(perm_site) > 0;
            if (compact) el("list", -1, "", "");
            if (js) el("switch", ID_PERM_SW_JS, u::tr("JavaScript"), on(true, ICON_CODE));
            if (ads) el("switch", ID_PERM_SW_ADS, u::tr("Anúncios"), on(true, ICON_BLOCK));
            if (compact) el("end", -1, "", "");
            return o;
        }
        if (screen == "permitidos") {
            heading(el, u::tr("Sites permitidos"));
            el("text", -1, u::tr("Nestes sites o bloqueador fica desligado. Toque para remover."), "");
            auto sites = column("bloqueio-excecoes");
            if (sites.empty()) el("text", -1, u::tr("Nenhum site."), "");
            for (size_t i = 0; i < sites.size(); i++) el("item", ID_ALLOWED_DEL + (int)i, u::fmt(u::tr("Remover: %s"), sites[i].c_str()), "");
            return o;
        }
        if (screen == "meus-bloqueios") {
            heading(el, u::tr("Meus bloqueios"));
            el("text", -1, u::tr("Domínios que o Véu bloqueia além da lista dele."), "");
            el("input", ID_MINE_INPUT, u::tr("Domínio (ex.: anuncios.exemplo.com)"), mine_input);
            el("button", ID_MINE_ADD, u::tr("Adicionar"), "");
            auto mine = column("bloqueio-meus");
            if (mine.empty()) el("text", -1, u::tr("Nenhum domínio."), "");
            for (size_t i = 0; i < mine.size(); i++) el("item", ID_MINE_DEL + (int)i, u::fmt(u::tr("Remover: %s"), mine[i].c_str()), "");
            return o;
        }
        if (screen == "conta") {
            heading(el, u::tr("Conta"));
            el("text", -1, u::tr("Contas em breve."), "");
            return o;
        }
        if (screen == "down") {  // the files of the Pasta de download, the newest at the top
            heading(el, u::tr("Download"));
            struct File {
                std::string name;
                uint64_t size;
                int64_t when;
            };
            std::vector<File> files;
            std::vector<kdirent_t> all;
            if (u::list_dir(b.downloads(), all) >= 0)
                for (auto &d : all) {
                    std::string n = d.name;
                    kstat_t st;
                    if (n.empty() || n[0] == '.' || sys_stat((b.downloads() + "/" + n).c_str(), &st) < 0 || st.type != KT_REG) continue;
                    files.push_back({n, st.size, st.mtime});
                }
            down_files.clear();
            // the torrents first, with their progress; their files only once they are done
            down_torrents.clear();
            std::vector<std::vector<std::string>> rows;
            auto saved = store.read("torrents");
            std::set<std::string> busy_names;
            for (auto &r : saved) {
                if (r.size() < 3) continue;
                auto st = torrent_state(r[0]);
                bool running = torrent_running(r[0]);
                uint64_t size = strtoull(st["size"].c_str(), nullptr, 10), done = strtoull(st["done"].c_str(), nullptr, 10);
                if (!running && size && done == size) continue;  // done: it is a file of the folder now
                rows.push_back(r);
                std::string name = st["name"].empty() ? r[2] : st["name"];
                busy_names.insert(name);
                std::string pct = size ? u::fmt("%d%%", (int)(done * 100 / size)) : "";
                std::string line;
                std::string error = st["error"], state = st["state"], peers = st["peers"].empty() ? std::string("0") : st["peers"];
                std::string down = size_text(atol(st["down"].c_str())), up = size_text(atol(st["up"].c_str()));
                if (!running) line = error.empty() ? u::tr("Pausado · toque para continuar") : u::fmt(u::tr("Parado: %s"), error.c_str());
                else if (state == "conferindo") line = u::tr("Conferindo o que já foi baixado");
                else if (state == "enviando") line = u::fmt(u::tr("Enviando · %s/s"), up.c_str());
                else if (state == "baixando") line = u::fmt(u::tr("Baixando · %s/s · %s participantes"), down.c_str(), peers.c_str());
                else line = u::tr("Procurando participantes");
                std::string title = clean_text(name).substr(0, 200);
                if (ui >= UI_DOCK) el("entry", ID_DOWN_TORRENT + (int)down_torrents.size(), title + "\t" + line, pct + "\t" + std::string(ICON_BRIDGE));
                else el("item", ID_DOWN_TORRENT + (int)down_torrents.size(), title + "\n" + line + (pct.empty() ? "" : "  ·  " + pct), icon(ICON_BRIDGE));
                down_torrents.push_back(r[0]);
            }
            if (rows.size() != saved.size()) store.write("torrents", rows);
            files.erase(std::remove_if(files.begin(), files.end(), [&](const File &f) { return busy_names.count(f.name) > 0; }), files.end());
            if (files.empty()) {
                if (down_torrents.empty()) empty_state(el, u::tr("Nenhum download baixado"), ICON_DOWNLOAD);
                return o;
            }
            std::stable_sort(files.begin(), files.end(), [](const File &x, const File &y) { return x.when > y.when; });
            if (files.size() > 300) files.resize(300);
            std::string today = u::time_string(time(nullptr), "%Y%m%d");
            // from UI_DOCK on, a file swiped to either side goes to the Lixeira, like a visit in the search bar
            if (compact && ui < UI_DOCK) el("list", -1, "", "");
            for (auto &f : files) {
                std::string when = u::time_string(f.when, u::time_string(f.when, "%Y%m%d") == today ? "%H:%M" : "%d/%m/%Y %H:%M");
                if (ui >= UI_DOCK) {
                    el("entry", ID_DOWN_FILE + (int)down_files.size(), clean_text(f.name).substr(0, 200) + "\t" + size_text(f.size), when + "\t" + std::string(file_icon(f.name)));
                    down_files.push_back(f.name);
                } else {
                    el("item", -1, clean_text(f.name).substr(0, 200) + "\n" + when + "  ·  " + size_text(f.size), icon(file_icon(f.name)));
                }
            }
            if (compact && ui < UI_DOCK) el("end", -1, "", "");
            return o;
        }
        if (screen == "fav") {
            heading(el, u::tr("Favoritos"));
            listed = store.read("favoritos");
            if (listed.empty()) {
                empty_state(el, u::tr("Nenhum favorito salvo"), ICON_STAR_OUTLINE);
                return o;
            }
            for (size_t i = 0; i < listed.size() && i < MAX_FAVORITES; i++) {
                auto &f = listed[i];
                if (f.size() < 2) continue;
                std::string title = clean_text(f[0]).substr(0, 200);
                el("item", ID_FAV_ITEM + (int)i, fav_editing ? u::fmt(u::tr("Remover: %s"), title.c_str()) : title + "\n" + host_of(f[1]), "");
            }
            if (!listed.empty()) el("button", ID_FAV_EDIT, fav_editing ? u::tr("Pronto") : u::tr("Editar"), "");
            return o;
        }
        if (screen == "hist" && ui >= UI_PILL) {
            // like the suggestions of the search bar: a gray page, the visits by day, and swiping one removes it
            el("list", -1, "", "gray");
            el("end", -1, "", "");
            heading(el, u::tr("Histórico"));
            if (b.anon) el("text", -1, u::tr("Esta aba é anônima: o que você abre nela não entra no histórico."), "");
            listed = store.read("historico");
            std::reverse(listed.begin(), listed.end());
            if (listed.size() > MAX_HISTORY) listed.resize(MAX_HISTORY);
            if (listed.empty()) {
                empty_state(el, u::tr("Nenhum histórico encontrado"), ICON_HISTORY);
                return o;
            }
            std::string day, today = u::time_string(time(nullptr), "%Y%m%d"), yesterday = u::time_string(time(nullptr) - 86400, "%Y%m%d");
            for (size_t i = 0; i < listed.size(); i++) {
                auto &h = listed[i];
                if (h.size() < 3) continue;
                int64_t t = atoll(h[0].c_str());
                std::string d = u::time_string(t, "%Y%m%d");
                if (d != day) {
                    day = d;
                    el("text", -1, d == today ? u::tr("Hoje") : d == yesterday ? u::tr("Ontem") : u::time_string(t, "%d/%m/%Y"), "");
                }
                el("entry", ID_HIST_ITEM + (int)i, clean_text(h[1]).substr(0, 200) + "\t" + h[2].substr(0, 300), u::time_string(t, "%H:%M") + "\t" + site_icon(h[2]));
            }
            if (!listed.empty()) el(ui >= UI_DOCK ? "dock" : "button", ID_HIST_CLEAR, u::tr("Apagar histórico"), "");
            return o;
        }
        if (screen == "hist") {
            heading(el, u::tr("Histórico"));
            if (b.anon) el("text", -1, u::tr("Esta aba é anônima: o que você abre nela não entra no histórico."), "");
            listed = store.read("historico");
            std::reverse(listed.begin(), listed.end());
            if (listed.size() > MAX_HISTORY) listed.resize(MAX_HISTORY);
            if (listed.empty()) {
                empty_state(el, u::tr("Nenhum histórico encontrado"), ICON_HISTORY);
                return o;
            }
            for (size_t i = 0; i < listed.size(); i++) {
                auto &h = listed[i];
                if (h.size() < 3) continue;
                el("item", ID_HIST_ITEM + (int)i, clean_text(h[1]).substr(0, 200) + "\n" + host_of(h[2]) + "  ·  " + u::time_string(atoll(h[0].c_str()), "%d/%m %H:%M"), "");
            }
            if (!listed.empty()) el("button", ID_HIST_CLEAR, u::tr("Apagar histórico"), "");
            return o;
        }
        if (screen == "add") {
            heading(el, u::tr("Novo atalho"));
            el("input", ID_SC_NAME, u::tr("Nome (opcional)"), sc_name);
            el("input", ID_SC_URL, u::tr("Endereço do site"), sc_url);
            el("row", -1, "", "");
            el("button", ID_SC_SAVE, u::tr("Salvar"), "");
            el("button", ID_SC_CANCEL, u::tr("Cancelar"), "");
            el("end", -1, "", "");
            return o;
        }
        if (screen == "edit") {
            heading(el, u::tr("Editar atalhos"));
            listed = b.shortcuts();
            if (listed.empty()) el("text", -1, u::tr("Nenhum atalho seu."), "");
            for (size_t i = 0; i < listed.size(); i++) el("item", ID_SC_DEL + (int)i, u::fmt(u::tr("Remover: %s"), clean_text(listed[i][0]).c_str()), "");
            el("button", ID_SC_DONE, u::tr("Pronto"), "");
            return o;
        }
        // the page: size, navigation token and where to scroll; then what to draw
        el("page", ID_PAGE, num(b.width) + " " + num(std::max(b.page.lay.height, 10.f)) + " " + std::to_string(b.page.token) + " " + num(b.page.scroll_to), b.ops());
        // pictures the window does not have yet (RGBA in base64), sent until it says it got them
        size_t budget = 6u << 20;
        b.each_picture([&](Picture &p) {  // the frames' too
            if (!p.loaded || p.source || acked.count(p.id) || budget < p.img.rgba.size()) return;
            budget -= p.img.rgba.size();
            std::string raw(p.img.rgba.begin(), p.img.rgba.end());
            el("pageimg", p.id, std::to_string(p.img.w) + "x" + std::to_string(p.img.h), base64_encode(raw));
        });
        if (screen == "menu") {  // over the page, right above the bottom bar
            el("sheet", ID_SHEET, u::tr("Menu"), "");
            menu();
            el("end", -1, "", "");
        }
        return o;
    }

    // the windows of Véu open now, oldest first (this one included)
    std::vector<Tab> tabs() const {
        std::vector<Tab> out;
        for (auto &l : u::split(appwin::list(win), '\n')) {
            auto f = u::split(l, '\t', false);
            if (f.size() < 3 || f[0].empty() || (f[1] == "login" && atoll(f[0].c_str()) != win)) continue;  // the login of Email is no tab
            out.push_back({atoll(f[0].c_str()), f[1] == "anon", f[2]});
        }
        if (out.empty()) out.push_back({win, b.anon, ""});  // a window of its own (Terminal tests): only this one
        return out;
    }

    // the tab manager: the two kinds of tabs, a grid of previews with an X, and the floating + button
    template <class El>
    std::string &tab_manager(std::string &o, El &el) {
        auto all = tabs();
        size_t normal = 0, anon = 0;
        for (auto &t : all) (t.anon ? anon : normal)++;
        if (ask_close_all) {
            el("dialog", ID_TAB_CLOSE_ALL, tabs_anon ? u::tr("Fechar todas as abas anônimas?") : u::tr("Fechar todas as abas?"),
               std::string(u::tr("Fechar todas")) + "\t" + u::tr("Cancelar"));
            ask_close_all = false;
        }
        std::string kinds = u::fmt(u::tr("Abas  %zu"), normal) + "\t" + u::fmt(u::tr("Anônimo  %zu"), anon);
        if (ui >= UI_COMPACT) {  // at the top: the two kinds and the ⋮ button, whose options open right below it
            el("head", -1, "", "");
            el("row", -1, "", "");
            el("choice", ID_TAB_KIND, kinds, tabs_anon ? "1 dark" : "0");
            el("more", ID_TAB_MENU, u::tr("Mais opções"), u::tr("Fechar todas as abas"));
            el("end", -1, "", "");
            el("end", -1, "", "");
        } else {
            el("menu", ID_TAB_MENU, u::tr("Mais opções"), u::tr("Fechar todas as abas"));
            el("choice", ID_TAB_KIND, kinds, tabs_anon ? "1 dark" : "0");
        }
        tabs_shown.clear();
        for (auto &t : all)
            if (t.anon == tabs_anon) tabs_shown.push_back(t);
        if (tabs_shown.empty()) {
            el("text", -1, tabs_anon ? u::tr("Nenhuma aba anônima. Abas anônimas usam sempre o Tor e não gravam histórico.") : u::tr("Nenhuma aba."), "center");
        } else {
            el("grid", -1, "", "2");
            for (size_t i = 0; i < tabs_shown.size(); i++) {
                auto &t = tabs_shown[i];
                std::string title = t.win == win ? page_title() : t.title;
                if (title.empty()) title = "Véu";
                el("tile", ID_TAB + (int)i, title.substr(0, 120), "window:" + std::to_string(t.win) + (t.win == win ? " current" : ""));
            }
            el("end", -1, "", "");
        }
        el("fab", ID_TAB_NEW, u::tr("Nova aba"), ICON_PLUS);
        return o;
    }

    // closes these tabs; when this one goes too, the tab manager goes on in another tab
    void close_tabs(std::vector<Tab> gone) {
        // Fechar as abas anônimas junto com a última aba normal
        if (flag("fechar_anon")) {
            auto all = tabs();
            bool normal_left = false;
            for (auto &t : all) {
                bool going = false;
                for (auto &g : gone) going |= g.win == t.win;
                normal_left |= !going && !t.anon;
            }
            bool any_normal = false;
            for (auto &g : gone) any_normal |= !g.anon;
            if (any_normal && !normal_left)
                for (auto &t : all)
                    if (t.anon && std::none_of(gone.begin(), gone.end(), [&](const Tab &g) { return g.win == t.win; })) gone.push_back(t);
        }
        bool self = false;
        for (auto &t : gone) {
            if (t.win == win) self = true;
            else actions.push_back("close " + std::to_string(t.win));
        }
        if (!self) return;
        // the newest tab that stays, of the kind on the screen if there is one
        int64_t next = 0;
        bool same = false;
        for (auto &t : tabs()) {
            bool going = false;
            for (auto &g : gone) going |= g.win == t.win;
            if (going || (same && t.anon != tabs_anon)) continue;
            next = t.win;
            same = t.anon == tabs_anon;
        }
        if (next) actions.push_back("focus " + std::to_string(next) + " tabs:" + (tabs_anon ? "1" : "0"));
        actions.push_back("close " + std::to_string(win));
    }

    void new_tab(bool anon) {
        size_t n = 0;
        for (auto &t : tabs()) n += t.anon == anon;
        if (n >= MAX_TABS) {
            b.notice = u::tr("Já há 8 abas abertas. Feche uma para abrir outra.");
            return;
        }
        screen.clear();
        note_left();  // going to another tab of Véu is not leaving it
        actions.push_back(anon ? "open anon" : "open");
    }

    void post(const std::string &loading = "") {
        if (!b.magnet.empty()) {
            std::string m = b.magnet;
            b.magnet.clear();
            start_torrent(m);
        }
        count_blocked();
        appwin::post(win, frame(loading));
    }

    // ----- Ajustes: one line "key TAB value" each, in the file "ajustes" -----
    std::string setting(const std::string &key, const std::string &def = "") const {
        for (auto &r : store.read("ajustes"))
            if (r.size() >= 2 && r[0] == key) return r[1];
        return def;
    }
    bool flag(const std::string &key, bool def = false) const { return setting(key, def ? "1" : "0") == "1"; }
    void set_setting(const std::string &key, const std::string &value) {
        auto all = store.read("ajustes");
        bool found = false;
        for (auto &r : all)
            if (r.size() >= 2 && r[0] == key) r[1] = value, found = true;
        if (!found) all.push_back({key, value});
        int r = store.write("ajustes", all);
        if (r < 0) b.notice = u::fmt(u::tr("Não foi possível salvar: %s"), u::strerr(r).c_str());
    }
    std::vector<std::string> column(const char *file) const {
        std::vector<std::string> out;
        for (auto &r : store.read(file))
            if (!r.empty() && !r[0].empty()) out.push_back(r[0]);
        return out;
    }
    void write_column(const char *file, const std::vector<std::string> &values) {
        std::vector<std::vector<std::string>> rows;
        for (auto &v : values) rows.push_back({v});
        store.write(file, rows);
    }

    // the Tor configuration of the Ajustes, as the kernel takes it
    std::string tor_text() const {
        std::string t, cc = setting("tor_pais");
        if (!cc.empty()) t += "ExitNodes {" + cc + "}\nStrictNodes 1\n";
        auto bridges = column("pontes");
        if (flag("tor_pontes") && !bridges.empty()) {
            t += "UseBridges 1\n";
            for (auto &x : bridges) t += "Bridge " + x + "\n";
        }
        return t;
    }

    // what the Ajustes change in the browser itself
    void apply_settings() {
        b.block_on = flag("bloquear", true);
        b.hide_cookie_banners = flag("cookies_aviso");
        b.save_direct = flag("salvar_direto");
        b.block_tabs = flag("bloquear_abas", true);
        b.show_defaults = flag("atalhos_padrao", true);
        b.images_all = flag("imagens", true);  // on unless turned off: the pictures come by themselves
        std::string js = js_mode();
        b.all_js = !js.empty();
        b.js_restricted = js == "restrito";
        b.cookies.enabled = flag("cookies", true) || !b.login_back.empty();
        if (!b.login_back.empty()) b.all_js = true, b.js_restricted = false;  // the login: full JavaScript in this window only
        b.net.doh = flag("dns_seguro", true);
        b.https_only = flag("somente_https");
        std::string dir = setting("pasta_download");
        b.download_dir = !dir.empty() && inside_home(dir) ? dir : "";
        b.block_allowed.clear();
        for (auto &x : column("bloqueio-excecoes")) b.block_allowed.insert(x);
        b.mine = Blocklist();
        b.mine.load_extra(column("bloqueio-meus"));
        b.tor_conf = tor_text();
    }

    // the page again with the new rules of the blocker
    void reload_site() {
        if (is_site()) busy([&] { b.reload(); });
    }

    // the phone confirms who uses Véu (fingerprint, face or PIN): the answer comes back as the "auth" event
    void ask_auth(const std::string &for_what, const std::string &why) {
        auth_for = for_what;
        actions.push_back("auth " + why);
    }

    // a lock of the Ajustes for this window: Véu as a whole, or only the anonymous tabs
    bool lock_applies() const { return ui >= UI_AUTH && (flag("digital_veu") || (b.anon && flag("digital_anon"))); }

    // Véu was left: the moment is kept for every window of the person (a change of tab is not leaving)
    void note_left() { store.write("saida", {{std::to_string((long long)time(nullptr))}}); }
    bool away_long() const {
        auto r = store.read("saida");
        long long t = r.empty() || r[0].empty() ? 0 : atoll(r[0][0].c_str());
        return time(nullptr) - t >= 3;
    }
    void lock_if_away() {
        if (!locked && auth_for.empty() && lock_applies() && away_long()) {
            locked = true;
            ask_auth("unlock", u::tr("Desbloquear o Véu"));
        }
    }

    // the page as wide as the window, or as a computer screen
    void apply_width() {
        float w = desktop ? DESKTOP_WIDTH : view_width;
        if (std::fabs(w - b.width) < 1) return;
        b.width = w;
        b.restyle();
        b.relayout();
    }

    // scrolls to the current match of Find in page
    void show_found() {
        if (b.found_at < 0 || b.found_at >= (int)b.found.size()) return;
        b.page.scroll_to = std::max(0.f, b.found[b.found_at].y - 80);
        b.page.token = ++b.tokens;
    }

    void step_found(int d) {
        if (b.found.empty()) return;
        int n = (int)b.found.size();
        b.found_at = ((b.found_at + d) % n + n) % n;
        show_found();
    }

    // the sites allowed JavaScript or ads, in order
    std::vector<std::string> allowed_sites() const {
        std::set<std::string> all(b.js_sites.begin(), b.js_sites.end());
        all.insert(b.block_allowed.begin(), b.block_allowed.end());
        all.erase("");
        return std::vector<std::string>(all.begin(), all.end());
    }

    // a file of Download to the Lixeira (~/.Lixeira, the same as Files): it can be restored there for 30 days
    void to_trash(const std::string &name) {
        std::string path = b.downloads() + "/" + name, home = u::home(), t = home + "/.Lixeira";
        if (name.empty() || name.find('/') != std::string::npos || name == "." || name == "..") return;
        bool keeps = u::starts_with(path, home + "/") && !u::starts_with(path, home + "/Vault/") && !u::starts_with(path, t + "/");
        if (!keeps) {  // outside the home (or in the vault): deleted, as Files does
            sys_unlink(path.c_str());
            return;
        }
        sys_mkdir(t.c_str(), 0700);
        sys_mkdir((t + "/files").c_str(), 0700);
        sys_mkdir((t + "/info").c_str(), 0700);
        static int next = 0;
        long long ms = (long long)time(nullptr) * 1000;
        std::string id = std::to_string(ms) + "-v" + std::to_string(next++) + "-" + name;
        if (u::write_file(t + "/info/" + id, path + "\n" + std::to_string(ms) + "\n") < 0) return;
        if (sys_rename(path.c_str(), (t + "/files/" + id).c_str()) < 0) sys_unlink((t + "/info/" + id).c_str());
    }

    // swiping a suggestion or a visit away: a favorite leaves the favorites, an address leaves the history;
    // a file of Download goes to the Lixeira
    void remove_listed(int id) {
        if (id >= ID_DOWN_TORRENT && id < ID_DOWN_TORRENT + 100) {  // stopped and out of the list; what was downloaded stays
            size_t i = (size_t)(id - ID_DOWN_TORRENT);
            if (i >= down_torrents.size()) return;
            std::string tid = down_torrents[i];
            stop_torrent(tid);
            auto rows = store.read("torrents");
            rows.erase(std::remove_if(rows.begin(), rows.end(), [&](const std::vector<std::string> &r) { return !r.empty() && r[0] == tid; }), rows.end());
            store.write("torrents", rows);
            sys_unlink(torrent_status(tid).c_str());
            return;
        }
        if (id >= ID_DOWN_FILE && id < ID_DOWN_FILE + 300) {
            size_t i = (size_t)(id - ID_DOWN_FILE);
            if (i < down_files.size()) to_trash(down_files[i]);
            return;
        }
        if (id >= ID_SUGGEST && id < ID_SUGGEST + 100) {
            size_t i = (size_t)(id - ID_SUGGEST);
            if (i >= suggested.size()) return;
            if (i < web_terms.size()) {  // a suggestion of the search engine: not shown again
                web_dismissed.insert(web_terms[i]);
                return;
            }
            std::string url = suggested[i];
            auto favs = store.read("favoritos");
            size_t before = favs.size();
            favs.erase(std::remove_if(favs.begin(), favs.end(), [&](const std::vector<std::string> &f) { return f.size() >= 2 && f[1] == url; }), favs.end());
            if (favs.size() != before) store.write("favoritos", favs);
            else {
                auto hist = store.read("historico");
                hist.erase(std::remove_if(hist.begin(), hist.end(), [&](const std::vector<std::string> &h) { return h.size() >= 3 && h[2] == url; }), hist.end());
                store.write("historico", hist);
            }
        } else if (id >= ID_HIST_ITEM && id < ID_SUGGEST) {
            size_t i = (size_t)(id - ID_HIST_ITEM);
            if (i >= listed.size() || listed[i].size() < 3) return;
            auto hist = store.read("historico");
            for (size_t k = hist.size(); k-- > 0;)
                if (hist[k].size() >= 3 && hist[k][0] == listed[i][0] && hist[k][2] == listed[i][2]) {
                    hist.erase(hist.begin() + (long)k);
                    break;
                }
            store.write("historico", hist);
        } else return;
        b.notice = u::tr("Removido.");
    }

    // events that arrive while loading: only "stop" and closing matter
    bool stop_asked = false;
    bool poll_cancel() {
        std::string e;
        int got;
        while ((got = appwin::next(win, 0, e)) > 0) {
            auto f = u::split(e, '\0', false);
            f.resize(4);
            ack = atoi(f[0].c_str());
            std::string id = f[2].substr(f[2].find(':') + 1);
            if ((f[1] == "tap" && id == std::to_string(ID_STOP)) || f[1] == "back") stop_asked = true;
            else if (f[1] == "tap" && id == std::to_string(ID_LOGIN_CLOSE)) stop_asked = true, close_login();
            else if (f[1] == "metrics") b.metrics.load(f[3]);
            else if (f[1] == "got") note_got(f[3]);
        }
        return stop_asked || got < 0;  // a closed window stops too
    }

    void note_got(const std::string &ids) {
        for (auto &s : u::split(ids, ',')) acked.insert(atoi(s.c_str()));
    }

    // Ativar tor, as it is now in the Ajustes (any tab may have changed it); true if it changed. Never turns to the
    // direct connection by itself: only the person does
    bool sync_tor() {
        std::string round = setting("tor_vez");
        bool direct = !b.anon && !flag("tor"), again = round != tor_round;
        if (direct == b.direct && !again) return false;
        tor_round = round;
        bool used = b.net.tor > 0;
        b.direct = direct;
        b.tor_conf = tor_text();
        b.restart_tor();
        tor_due = !direct && (!b.anon || used);
        if (again) wait_tabs();
        return true;
    }

    // Tor is one for every tab and only ends when the last one lets it go: time for the others to see the change
    void wait_tabs() { tor_after = sys_uptime() + (tabs().size() > 1 ? 3000 : 0); }

    // Tor starts again, for every tab, with the configuration of now
    void renew_tor() {
        tor_round = std::to_string(atoll(setting("tor_vez").c_str()) + 1);
        set_setting("tor_vez", tor_round);
        b.restart_tor();
        tor_due = !b.direct || b.anon;
        wait_tabs();
    }

    // connects with the screens still there: any touch stops it, is answered, and it goes on by itself after
    void tor_connect() {
        tor_due = false;
        if ((b.direct && !b.anon) || b.net.tor > 0) return;
        bool touched = false;
        long last = -1000;
        b.progress = [&](const std::string &msg) {
            long now = sys_uptime();
            if (now - last < 300 && msg == tor_step) return;
            last = now;
            tor_step = msg;
            post();
        };
        b.cancelled = [&] {
            std::string e;
            int got;
            while ((got = appwin::next(win, 0, e)) > 0) {
                auto f = u::split(e, '\0', false);
                f.resize(4);
                if (f[1] == "metrics") b.metrics.load(f[3]);
                else if (f[1] == "got") note_got(f[3]);
                else stash.push_back(e), touched = true;
            }
            return touched || got < 0;
        };
        std::string why;
        bool ok = b.ensure_net(why);
        b.progress = nullptr;
        b.cancelled = nullptr;
        if (!ok && touched) tor_due = true;
        else if (!ok) b.notice = why;
        post();
    }

    void busy(const std::function<void()> &work) {
        if (sys_uptime() - tor_checked >= 500) tor_checked = sys_uptime(), sync_tor();
        std::string was = b.page.url;
        struct Done {  // another page closes Find in page
            Window *w;
            std::string was;
            ~Done() {
                if (w->b.page.url != was) w->finding = false;
            }
        } done{this, was};
        stop_asked = false;
        b.load_pct = 0;
        long last = -1000;
        b.progress = [&](const std::string &msg) {
            long now = sys_uptime();
            if (now - last < 150) return;  // a few frames a second is enough
            last = now;
            post(msg);
        };
        b.cancelled = [&] { return poll_cancel(); };
        work();  // the loading screen shows up with the first network step
        b.progress = nullptr;
        b.cancelled = nullptr;
        address = b.page.url.compare(0, 6, "about:") == 0 ? "" : b.page.url;
        acked.clear();  // a new page: the window may have dropped old pictures
        if (!b.request.empty()) {  // a link of the home page asked for a screen
            screen = b.request == "novo" ? "add" : b.request == "editar" ? "edit" : "";
            if (screen == "add" && b.shortcuts().size() >= MAX_SHORTCUTS) {
                screen.clear();
                b.notice = u::tr("Já há quatro atalhos seus. Remova um para adicionar outro.");
            }
            sc_name.clear();
            sc_url.clear();
            b.request.clear();
            if (screen == "add" && ui >= UI_THEME) screen.clear(), ask_shortcut = true;
        }
    }

    // the work of the page itself (timers, frames, answers of fetch): the page stays on the screen. Only if it takes
    // long (a frame that loads, a big script) a thin bar shows over it; touches wait for it, Fechar of the login stops it
    void background(const std::function<void()> &work) {
        std::string was = b.page.url;
        long start = sys_uptime(), last = -1000;
        b.progress = [&](const std::string &) {
            long now = sys_uptime();
            if (now - start < 700 || now - last < 300 || editing) return;  // a field open: its screen stays
            last = now;
            count_blocked();
            appwin::post(win, frame(u::tr("Carregando..."), true));
        };
        b.cancelled = [&] { return poll_quiet(); };
        work();
        b.progress = nullptr;
        b.cancelled = nullptr;
        if (b.page.url != was) {  // a script went to another page
            finding = false;
            address = b.page.url.compare(0, 6, "about:") == 0 ? "" : b.page.url;
            acked.clear();
        }
        if (sys_uptime() - start >= 700) b.changed = true;  // the bar goes away
    }

    // while the page works by itself: what the person does waits in the stash, only the closing of the window stops it
    bool poll_quiet() {
        std::string e;
        int got;
        while ((got = appwin::next(win, 0, e)) > 0) {
            auto f = u::split(e, '\0', false);
            f.resize(4);
            std::string id = f[2].substr(f[2].find(':') + 1);
            if (f[1] == "tap" && id == std::to_string(ID_LOGIN_CLOSE)) {
                ack = atoi(f[0].c_str());
                stop_asked = true;
                close_login();
            } else if (f[1] == "metrics") b.metrics.load(f[3]);
            else if (f[1] == "got") note_got(f[3]);
            else stash.push_back(e);
        }
        return stop_asked || got < 0;
    }

    void navigate(const std::string &typed) {
        if (trim(typed).empty()) return;
        if (u::starts_with(lower(trim(typed)), "magnet:")) {
            screen.clear();
            start_torrent(trim(typed));
            return;
        }
        std::string to = address_from_input(typed, search_url());
        screen.clear();
        busy([&] { b.go(to); });
    }

    void open_listed(size_t i, size_t field) {
        if (i >= listed.size() || listed[i].size() <= field) return;
        std::string to = listed[i][field];
        screen.clear();
        busy([&] { b.go(to); });
    }

    // false when the address is not valid
    bool save_shortcut() {
        std::string url = address_from_input(trim(sc_url), "");
        Url x = parse_url(url);
        if (trim(sc_url).empty() || !x.valid || !x.http() || x.host.find('.') == std::string::npos) {
            b.notice = u::tr("Endereço inválido.");
            return false;
        }
        auto all = store.read("atalhos");
        if (b.shortcuts().size() >= MAX_SHORTCUTS) {
            b.notice = u::tr("Já há quatro atalhos seus. Remova um para adicionar outro.");
            screen.clear();
            return true;
        }
        std::string name = trim(sc_name).empty() ? host_of(x.str()) : trim(sc_name);
        all.push_back({name, x.str()});
        int r = store.write("atalhos", all);
        if (r < 0) b.notice = u::fmt(u::tr("Não foi possível salvar: %s"), u::strerr(r).c_str());
        screen.clear();
        // the icon of the site, fetched once (Stop leaves the initial in its place)
        std::string icon;
        if (r >= 0) busy([&] { icon = b.fetch_icon(x); });
        std::string path = b.icon_path(x.str());
        if (!icon.empty() && !path.empty() && u::mkdir_p(u::dirname(path), 0700) >= 0) u::write_file(path, icon, false, 0600);
        if (b.page.url == HOME) b.load(HOME, "GET", "", false);
        return true;
    }

    // a switch of the Ajustes or of the blocker; false if the id is not one of them
    bool setting_switch(int id, bool v) {
        std::string one = v ? "1" : "0";
        switch (id) {
            case ID_SET_DESKTOP: set_setting("desktop_padrao", one); return true;
            case ID_SET_IMAGES: set_setting("imagens", one), b.images_all = v; return true;
            case ID_SET_FP_VEU:
            case ID_SET_FP_ANON: {
                std::string key = id == ID_SET_FP_VEU ? "digital_veu" : "digital_anon";
                if (!v) set_setting(key, "0");
                else ask_auth("set:" + key, u::tr("Confirme para ligar a digital no Véu"));  // only on after the phone confirms
                return true;
            }
            case ID_SET_CLEAR_EXIT: set_setting("apagar_ao_sair", one); return true;
            case ID_SET_TORRENT_SHARE: set_setting("torrent_enviar", one); return true;
            case ID_SET_TORRENT_DHT: set_setting("torrent_dht", one); return true;
            case ID_SET_BLOCK:
                set_setting("bloquear", one);
                apply_settings();
                reload_site();
                return true;
            case ID_PERM_SW_JS:
            case ID_PERM_SW_ADS: {  // Permissões de sites: a permission of the open site; the last one off, it is gone
                if (id == ID_PERM_SW_JS) {
                    if (v) b.js_sites.insert(perm_site);
                    else b.js_sites.erase(perm_site);
                } else {
                    auto sites = column("bloqueio-excecoes");
                    sites.erase(std::remove(sites.begin(), sites.end(), perm_site), sites.end());
                    if (v && !perm_site.empty()) sites.push_back(perm_site);
                    write_column("bloqueio-excecoes", sites);
                    apply_settings();
                }
                if (!b.js_sites.count(perm_site) && !b.block_allowed.count(perm_site)) go_back();
                return true;
            }
            case ID_SET_ALLOW_SITE: {
                std::string site = b.page.first_party;
                auto sites = column("bloqueio-excecoes");
                sites.erase(std::remove(sites.begin(), sites.end(), site), sites.end());
                if (v && !site.empty() && site != "veu") sites.push_back(site);
                write_column("bloqueio-excecoes", sites);
                apply_settings();
                reload_site();
                return true;
            }
            case ID_SET_COOKIES:
                set_setting("cookies_aviso", one);
                apply_settings();
                reload_site();
                return true;
            case ID_SET_SAVE_DIRECT: set_setting("salvar_direto", one), b.save_direct = v; return true;
            case ID_SET_BLOCK_TABS: set_setting("bloquear_abas", one), b.block_tabs = v; return true;
            case ID_SET_SUGGEST: set_setting("sugestoes", one); return true;
            case ID_SET_SUGGEST_WEB:
                set_setting("sugestoes_pesquisa", one);
                if (v) b.notice = b.direct && !b.anon ? u::tr("As sugestões de pesquisa enviam o que você digita ao mecanismo de pesquisa.")
                                                  : u::tr("As sugestões de pesquisa enviam o que você digita ao mecanismo de pesquisa, pelo Tor.");
                return true;
            case ID_SET_DNS:
                set_setting("dns_seguro", one);
                apply_settings();
                b.http->drop_all();  // the next connections resolve the new way
                return true;
            case ID_SET_COOKIES_ON:
                set_setting("cookies", one);
                apply_settings();
                if (!v) b.cookies.clear();
                reload_site();
                return true;
            case ID_SET_JS:  // on: the menu in the center asks how; off: at once
                if (v) ask_js = true;
                else {
                    set_setting("javascript", "");
                    apply_settings();
                    reload_site();
                }
                return true;
            case ID_SET_HTTPS_ONLY:
                set_setting("somente_https", one);
                apply_settings();
                return true;
            case ID_SET_CAPTURE:  // on: the menu in the center asks where; off: at once
                if (v) ask_capture = true;
                else set_setting("captura", "");
                return true;
            case ID_BRIDGE_USE:
                set_setting("tor_pontes", one);
                tor_changed();
                return true;
            default: return false;
        }
    }

    // the bridges or the exit country changed: Tor starts again with them at the next page
    void tor_changed() {
        apply_settings();
        renew_tor();
        b.notice = u::tr("O Tor vai reconectar com a nova configuração.");
    }

    void add_bridge() {
        std::string x = clean_bridge(bridge_input);
        auto all = column("pontes");
        if (x.empty()) {
            b.notice = bridge_input.find("obfs") != std::string::npos || bridge_input.find("snowflake") != std::string::npos || bridge_input.find("meek") != std::string::npos
                           ? u::tr("Só pontes comuns (sem obfs4, snowflake ou meek).")
                           : u::tr("Ponte inválida. Use endereço:porta e, se tiver, a impressão digital.");
            return;
        }
        if (all.size() >= MAX_BRIDGES) {
            b.notice = u::tr("Já há 12 pontes. Remova uma para adicionar outra.");
            return;
        }
        if (std::find(all.begin(), all.end(), x) == all.end()) all.push_back(x);
        write_column("pontes", all);
        bridge_input.clear();
        if (flag("tor_pontes")) tor_changed();
        else b.notice = u::tr("Ponte adicionada. Ligue Usar pontes para usá-la.");
    }

    void add_mine() {
        std::string x = clean_domain(mine_input);
        auto all = column("bloqueio-meus");
        if (x.empty()) {
            b.notice = u::tr("Domínio inválido.");
            return;
        }
        if (all.size() >= MAX_MINE) {
            b.notice = u::tr("A lista está cheia (200).");
            return;
        }
        if (std::find(all.begin(), all.end(), x) == all.end()) all.push_back(x);
        write_column("bloqueio-meus", all);
        mine_input.clear();
        apply_settings();
        b.notice = u::fmt(u::tr("%s será bloqueado."), x.c_str());
    }

    void open_magnet() {
        std::string m = trim(magnet_input);
        if (!u::starts_with(lower(m), "magnet:?")) {
            b.notice = u::tr("Cole um link magnet (magnet:?xt=...).");
            return;
        }
        magnet_input.clear();
        start_torrent(m);
    }

    static void erase_at(std::vector<std::string> &v, size_t i) {
        if (i < v.size()) v.erase(v.begin() + (long)i);
    }

    // a tap of the Ajustes and their screens; false if the id is not one of them
    // ----- torrent: the command torrent in the background, always direct; its state in a file of Véu -----
    std::string torrent_status(const std::string &id) const { return store.dir + "/torrent-" + id; }
    std::map<std::string, std::string> torrent_state(const std::string &id) const {
        std::map<std::string, std::string> st;
        std::string data;
        if (u::read_file(torrent_status(id), data) < 0) return st;
        for (auto &ln : u::split(data, '\n')) {
            size_t eq = ln.find('=');
            if (eq != std::string::npos) st[ln.substr(0, eq)] = ln.substr(eq + 1);
        }
        return st;
    }
    bool torrent_running(const std::string &id) {
        auto it = torrent_pid.find(id);
        if (it == torrent_pid.end()) return false;
        int status = 0;
        if (sys_waitpid(it->second, &status, 1) == 0) return true;
        torrent_pid.erase(it);
        return false;
    }
    bool any_torrent_running() {
        for (auto it = torrent_pid.begin(); it != torrent_pid.end();) {
            std::string id = (it++)->first;
            if (torrent_running(id)) return true;
        }
        return false;
    }
    void stop_torrent(const std::string &id) {
        auto it = torrent_pid.find(id);
        if (it == torrent_pid.end()) return;
        sys_kill(it->second, K_SIGTERM);
        int status = 0;
        for (int k = 0; k < 40 && sys_waitpid(it->second, &status, 1) == 0; k++) sys_sleep_ms(50);
        torrent_pid.erase(it);
    }
    static std::string speed_limit(const std::string &kb) {
        long n = atol(kb.c_str());
        if (n <= 0) return u::tr("Sem limite");
        return n >= 1024 ? u::fmt("%ld MB/s", n / 1024) : u::fmt("%ld KB/s", n);
    }
    void run_torrent(const std::string &id, const std::string &source) {
        std::vector<std::string> a = {"/bin/torrent", "get", source, "-d", b.downloads(), "--status", torrent_status(id)};
        for (auto &kv : {std::make_pair("torrent_down", "--down"), std::make_pair("torrent_up", "--up")}) {
            long n = atol(setting(kv.first, "0").c_str());
            if (n > 0) a.push_back(kv.second), a.push_back(std::to_string(n));
        }
        a.push_back("--peers");
        a.push_back(setting("torrent_conexoes", "30"));
        if (flag("torrent_enviar", true)) a.push_back("--share");
        if (!flag("torrent_dht", true)) a.push_back("--no-dht");
        u::mkdir_p(b.downloads());
        int null = sys_open("/dev/null", K_O_RDWR, 0);
        int pid = u::spawn(a, -1, null, null, null, 0);
        if (null >= 0) sys_close(null);
        if (pid < 0) b.notice = u::fmt(u::tr("Não foi possível iniciar o torrent: %s"), u::strerr(pid).c_str());
        else torrent_pid[id] = pid;
    }
    // the warning about the IP was seen (or the torrent was turned on before it was always on)
    bool torrent_warned() const { return flag("torrent_avisado") || flag("torrent"); }
    // a magnet link or a .torrent: downloaded to the Pasta de download, shown in Download
    void start_torrent(const std::string &source) {
        if (b.anon) {
            b.notice = u::tr("O torrent não abre no modo anônimo: ele é sempre direto, sem o Tor.");
            return;
        }
        if (!torrent_warned()) {  // the first torrent: the warning about the IP, once
            pending_torrent = source;
            ask_torrent = true;
            open_screen("set-torrent");
            return;
        }
        if (source.empty()) return;
        auto rows = store.read("torrents");
        for (auto &r : rows)
            if (r.size() >= 3 && r[1] == source) {
                if (!torrent_running(r[0])) run_torrent(r[0], source);
                open_screen("down");
                return;
            }
        if (rows.size() >= 50) {
            b.notice = u::tr("Há torrents demais em Download. Remova algum para começar outro.");
            return;
        }
        std::string name = source.substr(source.rfind('/') + 1);
        size_t dn = source.find("dn=");
        if (u::starts_with(lower(source), "magnet:")) name = dn != std::string::npos ? source.substr(dn + 3, source.find('&', dn) - dn - 3) : u::tr("Torrent");
        for (auto &c : name)
            if (c == '+') c = ' ';
        std::string id = std::to_string((long long)time(nullptr)) + "-" + std::to_string(rows.size());
        store.append("torrents", {id, source, name});
        run_torrent(id, source);
        open_screen("down");
    }

    bool settings_tap(int id) {
        if (id >= ID_DOWN_TORRENT && id < ID_DOWN_TORRENT + 100) {  // a tap: pauses, or goes on
            size_t i = (size_t)(id - ID_DOWN_TORRENT);
            if (i >= down_torrents.size()) return true;
            std::string tid = down_torrents[i];
            if (torrent_running(tid)) stop_torrent(tid);
            else
                for (auto &r : store.read("torrents"))
                    if (r.size() >= 2 && r[0] == tid) start_torrent(r[1]);  // the warning first, the first time
            return true;
        }
        if (id >= ID_DOWN_FILE && id < ID_DOWN_FILE + 300) {  // a .torrent downloaded: a tap opens it
            size_t i = (size_t)(id - ID_DOWN_FILE);
            if (i < down_files.size() && u::ends_with(lower(down_files[i]), ".torrent")) start_torrent(b.downloads() + "/" + down_files[i]);
            return true;
        }
        if (id == ID_CAT_TORRENT) {
            open_screen("set-torrent");
            return true;
        }
        if (id == ID_TORRENT_DOWN || id == ID_TORRENT_UP || id == ID_TORRENT_PEERS) {  // each tap, the next choice
            static const std::vector<long> down = {0, 256, 1024, 5120, 20480}, up = {0, 64, 256, 1024}, peers = {10, 30, 60, 100};
            const char *key = id == ID_TORRENT_DOWN ? "torrent_down" : id == ID_TORRENT_UP ? "torrent_up" : "torrent_conexoes";
            auto &list = id == ID_TORRENT_DOWN ? down : id == ID_TORRENT_UP ? up : peers;
            long now = atol(setting(key, id == ID_TORRENT_PEERS ? "30" : "0").c_str());
            size_t k = 0;
            while (k < list.size() && list[k] != now) k++;
            set_setting(key, std::to_string(list[(k + 1) % list.size()]));
            return true;
        }
        if (id == ID_MAGNET_OPEN) {
            open_magnet();
            return true;
        }
        if (id == ID_SET_BLOCKED_PAGE) {
            screen.clear();
            busy([&] { b.go("about:bloqueados"); });
        } else if (id == ID_SET_ALLOWED || id == ID_SET_MINE) open_screen(id == ID_SET_ALLOWED ? "permitidos" : "meus-bloqueios");
        else if (id == ID_TOR_COUNTRY) open_screen("pais");
        else if (id == ID_SET_PERMS) {  // read again: another window of Véu may have changed them
            apply_settings();
            open_screen("permissoes");
        }
        else if (id >= ID_PERM_SITE && id < ID_PERM_SITE + 100) {
            size_t i = (size_t)(id - ID_PERM_SITE);
            if (i < perm_sites.size()) {
                perm_site = perm_sites[i];
                open_screen("permissao-site");
            }
        }
        else if (id == ID_TOR_BRIDGES) open_screen("pontes");
        else if (id >= ID_CAT_GERAL && id <= ID_CAT_DOWN) {  // a menu of Ajustes
            static const char *screens[] = {"set-geral", "set-inicio", "set-pesquisa", "set-abas", "set-privacidade", "bloqueador", "set-tor", "set-downloads"};
            open_screen(screens[id - ID_CAT_GERAL]);
        } else if (id == ID_SCREEN_BACK) {
            editing = nullptr;
            go_back();
        } else if (id == ID_THEME) ask_theme = true;
        else if (id == ID_SC_ADD) {
            if (b.shortcuts().size() >= MAX_SHORTCUTS) b.notice = u::tr("Já há quatro atalhos seus. Remova um para adicionar outro.");
            else {
                sc_name.clear();
                sc_url.clear();
                open_screen("add");
            }
        } else if (id == ID_SC_EDIT) open_screen("edit");
        else if (id >= ID_ENGINE && id < ID_ENGINE + (int)(sizeof ENGINES / sizeof ENGINES[0])) {
            set_setting("pesquisa", ENGINES[id - ID_ENGINE].key);
            b.notice = u::fmt(u::tr("Pesquisas no %s."), ENGINES[id - ID_ENGINE].name);
        } else if (id == ID_SET_DL_DIR) {
            if (ui >= UI_APP) {  // chosen in the app Arquivos, which leaves the answer in a file; read when Véu is back
                u::mkdir_p(b.downloads());
                u::mkdir_p(u::dirname(picked_file()));
                sys_unlink(picked_file().c_str());
                picking = true;
                actions.push_back("launch files pick:" + b.downloads());
            } else {
                dl_browse = b.downloads();
                if (!inside_home(dl_browse)) dl_browse = u::home();
                open_screen("pasta");
            }
        } else if (id == ID_DL_DIR_UP) {
            if (dl_browse != u::home()) dl_browse = u::dirname(dl_browse);
        } else if (id >= ID_DL_DIR_ITEM && id < ID_DL_DIR_ITEM + 200) {
            size_t i = (size_t)(id - ID_DL_DIR_ITEM);
            if (i < dl_folders.size()) dl_browse += "/" + dl_folders[i];
        } else if (id == ID_DL_DIR_USE) {
            if (inside_home(dl_browse)) {
                use_folder(dl_browse);
            }
            go_back();
        } else if (id == ID_STATS_RESET) {
            store.write("bloqueio-estatisticas", {});
            store.write("bloqueio-sites", {});
            counted_n = b.page.blocked.size(), counted_doc = b.page.doc.get();
            b.notice = u::tr("Estatísticas zeradas.");
        }
        else if (id == ID_TOR_RECONNECT) {
            renew_tor();
            b.notice = u::tr("Reconectando ao Tor...");
        } else if (id == ID_TOR_STATE) {
        } else if (id == ID_SET_DOWNLOADS) {  // the app Arquivos, in the folder; older windows have the list of Véu
            if (ui >= UI_APP) {
                u::mkdir_p(b.downloads());
                actions.push_back("launch files only:" + b.downloads());
            } else open_screen("down");
        }
        else if (id == ID_BRIDGE_ADD) add_bridge();
        else if (id == ID_MINE_ADD) add_mine();
        else if (id == ID_UNLOCK) ask_auth("unlock", u::tr("Desbloquear o Véu"));
        else if (id >= ID_COUNTRY && id < ID_COUNTRY + (int)(sizeof COUNTRIES / sizeof COUNTRIES[0])) {
            set_setting("tor_pais", COUNTRIES[id - ID_COUNTRY].code);
            go_back();
            tor_changed();
        } else if (id >= ID_BRIDGE_DEL && id < ID_BRIDGE_DEL + 100) {
            auto all = column("pontes");
            erase_at(all, (size_t)(id - ID_BRIDGE_DEL));
            write_column("pontes", all);
            if (flag("tor_pontes")) tor_changed();
        } else if (id >= ID_ALLOWED_DEL && id < ID_ALLOWED_DEL + 100) {
            auto all = column("bloqueio-excecoes");
            erase_at(all, (size_t)(id - ID_ALLOWED_DEL));
            write_column("bloqueio-excecoes", all);
            apply_settings();
        } else if (id >= ID_MINE_DEL && id < ID_MINE_DEL + 100) {
            auto all = column("bloqueio-meus");
            erase_at(all, (size_t)(id - ID_MINE_DEL));
            write_column("bloqueio-meus", all);
            apply_settings();
        } else return false;
        return true;
    }

    bool login_done = false;

    // the X of the login: the window closes without an address, so Email gets nothing
    void close_login() {
        if (login_done || b.login_back.empty()) return;
        login_done = true;
        actions.push_back("close " + std::to_string((long long)win));
    }

    // a site opened at once (the login of Email, a link of another app): first what the window understands and its
    // fonts and width, or the page is laid out for an old window (a line "Carregando...", texts out of place)
    void wait_window() {
        bool got_ui = ui > 0, got_metrics = false;
        long until = sys_uptime() + 1500;
        while (!(got_ui && got_metrics)) {
            long left = until - sys_uptime();
            if (left <= 0) break;
            std::string e;
            int r = appwin::next(win, (int)left, e);
            if (r < 0) break;
            if (r == 0) continue;
            auto f = u::split(e, '\0', false);
            f.resize(4);
            if (f[1] == "ui") {
                ui = atoi(f[3].c_str());
                phone_dark = f[3].find("dark") != std::string::npos;
                apply_theme();
                lock_if_away();
                got_ui = true;
            } else if (f[1] == "metrics") {
                b.metrics.load(f[3]);
                got_metrics = true;
            } else if (f[1] == "size") {
                float w = (float)atof(f[3].c_str());
                if (w >= 200 && w <= 2000) view_width = w, apply_width();
            } else stash.push_back(e);
        }
    }

    int run(const std::string &start) {
        // the window measures its fonts and its width first; the home page does not need the network
        if (!b.anon && b.login_back.empty()) b.on_visit = [this](const Page &p) { visited(p); };
        if (!b.login_back.empty()) {
            // the login of Email: the address of the way back goes to a file only this account reads, and the window closes
            b.on_login = [this](const std::string &to) {
                if (login_done) return;
                login_done = true;
                std::string dir = u::home() + "/.cache";
                u::mkdir_p(dir, 0700);
                u::write_file(dir + "/veu-login-" + std::to_string((long long)win), to + "\n", false, 0600);
                actions.push_back("close " + std::to_string((long long)win));
            };
            b.notice = u::tr("JavaScript ativado");
        }
        // a tab a page opened (Bloquear anúncios que abrem outra aba off): the new window takes the address from
        // "aba-pendente"; anonymous tabs write nothing, so their page opens in the same tab
        b.on_new_tab = [this](const std::string &to) {
            if (b.anon) b.pending_nav = to;
            else {
                store.write("aba-pendente", {{std::to_string((long long)time(nullptr)), to}});
                actions.push_back("open");
            }
        };
        apply_settings();
        tor_round = setting("tor_vez");
        sync_tor();
        b.dark = b.anon || setting("tema") == "escuro";  // until the window says what it understands
        // Tor was on by default before: who already used Véu is told once
        if (!b.anon && setting("tor").empty() && !flag("tor_aviso")) {
            if (!store.read("ajustes").empty() || !store.read("historico").empty()) b.notice = u::tr("O Tor agora vem desligado: os sites veem o seu endereço IP. Ative em Ajustes > Rede Tor.");
            set_setting("tor_aviso", "1");
        }
        desktop = flag("desktop_padrao");
        std::string first = start;
        if (first == HOME && !b.anon) {
            auto pending = store.read("aba-pendente");
            if (!pending.empty() && pending[0].size() >= 2) {
                store.write("aba-pendente", {});
                if (time(nullptr) - atoll(pending[0][0].c_str()) <= 10 && parse_url(pending[0][1]).valid) first = pending[0][1];
            }
        }
        address = first == HOME ? "" : first;
        b.load(HOME);
        if (!b.login_back.empty()) post();  // the login says JavaScript is on before the page of the provider loads
        if (first != HOME) {
            wait_window();
            post();
            navigate(first);
        }
        post();
        for (;;) {
            std::string e;
            long wait = 500;
            if (b.has_timers()) {
                b.changed = false;
                long next = -1;
                stop_asked = false;
                background([&] { next = b.tick(); });
                if (next >= 0) wait = std::max(10L, std::min(wait, next));
                if (b.changed && screen.empty()) post();
            }
            int r = 1;
            if (!stash.empty()) {
                e = stash.front();
                stash.pop_front();
            } else r = appwin::next(win, (int)wait, e);
            if (r < 0) break;
            if (r == 0) {
                if (sys_uptime() - tor_checked >= 2000) {  // another tab may have turned it on or off
                    tor_checked = sys_uptime();
                    if (sync_tor()) post();
                }
                if (tor_due && !focused && !locked && sys_uptime() >= tor_after) {
                    tor_connect();
                    continue;
                }
                if (screen == "down" && sys_uptime() - torrent_drawn >= 1000 && any_torrent_running()) {  // the progress of the torrents
                    torrent_drawn = sys_uptime();
                    post();
                    continue;
                }
                if (focused && web_suggestions_on() && !trim(query).empty() && !web_suggest.count(trim(query))) fetch_web_suggestions();
                else if (!icon_queue.empty() && !focused) fetch_queued_icon();
                continue;
            }
            auto f = u::split(e, '\0', false);
            f.resize(4);
            ack = atoi(f[0].c_str());
            std::string kind = f[1], val = f[3];
            int id = atoi(f[2].substr(f[2].find(':') + 1).c_str());
            bool redraw = true;
            if (kind == "memoria?") {  // the Monitor: how much memory this tab uses
                memory_asked = true;
                post();
                continue;
            }
            if (kind == "pause") {  // Véu went to the background (or to another of its tabs)
                if (auth_for.empty()) note_left();
                continue;
            }
            if (kind == "focus" && id == ID_ADDRESS) {  // the search bar: suggestions while it is typed in
                bool now = val == "1" && ui >= UI_PILL;
                if (now == focused) continue;
                focused = now;
                query.clear();
                if (focused) screen.clear(), editing = nullptr;
                else address = b.page.url.compare(0, 6, "about:") == 0 ? "" : b.page.url;
                post();
                continue;
            }
            if (kind == "ui") {  // what the window understands, said once when it opens
                ui = atoi(val.c_str());
                phone_dark = val.find("dark") != std::string::npos;
                apply_theme();
                lock_if_away();  // a lock of the Ajustes: only windows that can confirm who uses them
                post();
                continue;
            }
            if (kind == "resume") {  // other tabs may have opened or closed meanwhile
                lock_if_away();
                take_picked();
                sync_tor();
                apply_theme();
                post();
                continue;
            }
            if (kind == "auth") {  // the phone answered: ok, fail (cancelled) or none (no fingerprint nor screen lock)
                std::string what = auth_for;
                auth_for.clear();
                if (what == "unlock") {
                    if (val != "fail") locked = false;
                    if (val == "none") b.notice = u::tr("Este aparelho não tem digital nem bloqueio de tela: o Véu abriu sem pedir.");
                } else if (u::starts_with(what, "set:")) {
                    if (val == "ok") set_setting(what.substr(4), "1");
                    else if (val == "none") b.notice = u::tr("Cadastre uma digital ou um bloqueio de tela no aparelho para usar esta opção.");
                } else if (what == "anon") {
                    if (val != "fail") tabs_anon = true;
                    if (val == "none") b.notice = u::tr("Este aparelho não tem digital nem bloqueio de tela: as abas anônimas abriram sem pedir.");
                }
                post();
                continue;
            }
            if (kind == "message") {  // another tab closed itself from the tab manager: it goes on here
                if (u::starts_with(val, "tabs:")) {
                    screen = "tabs";
                    tabs_anon = val == "tabs:1";
                    editing = nullptr;
                }
                post();
                continue;
            }
            if (kind == "choice" && id == ID_TAB_KIND) {
                // the anonymous tabs may ask the fingerprint first (from a normal tab)
                if (val == "1" && !b.anon && ui >= UI_AUTH && flag("digital_anon")) ask_auth("anon", u::tr("Abrir as abas anônimas"));
                else tabs_anon = val == "1";
                post();
                continue;
            }
            if (kind == "menu" && id == ID_TAB_MENU) {
                bool any = false;
                for (auto &t : tabs()) any |= t.anon == tabs_anon;
                ask_close_all = any;
                post();
                continue;
            }
            if (kind == "dialog" && id == ID_CAPTURE_CHOOSE) {  // Permitir captura de tela: the old dialog has Cancelar first
                static const char *kinds[] = {"abas", "anonimas", "ambas"};
                int k = atoi(val.c_str()) - (ui >= UI_TITLE ? 0 : 1);
                if (val != "-1" && k >= 0 && k <= 2) set_setting("captura", kinds[k]);
                post();
                continue;
            }
            if (kind == "dialog" && id == ID_JS_CHOOSE) {  // Ativar javascript: the old dialog has Cancelar first
                int k = atoi(val.c_str()) - (ui >= UI_TITLE ? 0 : 1);
                if (val != "-1" && (k == 0 || k == 1)) {
                    set_setting("javascript", k == 0 ? "completo" : "restrito");
                    apply_settings();
                    reload_site();
                }
                post();
                continue;
            }
            if (kind == "dialog" && id == ID_THEME_CHOOSE) {
                static const char *themes[] = {"claro", "escuro", "sistema"};
                int k = atoi(val.c_str());
                if (k >= 0 && k <= 2) set_setting("tema", themes[k]);
                apply_theme();
                post();
                continue;
            }
            if (kind == "form" && id == ID_SC_FORM) {
                size_t cut = val.find('\x1f');
                sc_name = val.substr(0, cut);
                sc_url = cut == std::string::npos ? "" : val.substr(cut + 1);
                if (!save_shortcut()) ask_shortcut = true;  // again, with what was typed
                post();
                continue;
            }
            if (kind == "dialog" && id == ID_TORRENT_WARN) {
                std::string src = pending_torrent;
                pending_torrent.clear();
                if (val == "0") {
                    set_setting("torrent_avisado", "1");
                    if (!src.empty()) start_torrent(src);
                }
                post();
                continue;
            }
            if (kind == "dialog" && id == ID_TAB_CLOSE_ALL) {
                if (val == "0") {
                    std::vector<Tab> gone;
                    for (auto &t : tabs())
                        if (t.anon == tabs_anon) gone.push_back(t);
                    close_tabs(gone);
                }
                post();
                continue;
            }
            if (kind == "close" && id >= ID_TAB && id < ID_SC_DEL) {
                size_t i = (size_t)(id - ID_TAB);
                if (i < tabs_shown.size()) close_tabs({tabs_shown[i]});
                post();
                continue;
            }
            if (kind == "remove") {  // a suggestion, a visit or a downloaded file swiped away
                remove_listed(id);
                post();
                continue;
            }
            if (kind == "metrics") {
                if (b.metrics.load(val)) b.relayout();
            } else if (kind == "size") {
                float w = (float)atof(val.c_str());
                if (w >= 200 && w <= 2000) {
                    view_width = w;
                    apply_width();
                }
            } else if (kind == "got") {
                note_got(val);
                redraw = false;
            } else if (kind == "need") {
                for (auto &s : u::split(val, ',')) acked.erase(atoi(s.c_str()));
            } else if (kind == "back") {
                if (focused) {
                    focused = false;
                    actions.push_back("blur");
                    address = b.page.url.compare(0, 6, "about:") == 0 ? "" : b.page.url;
                } else if (!editing && !screen.empty() && !trail.empty()) go_back();
                else if (editing || !screen.empty()) editing = nullptr, screen.clear(), fav_editing = false;
                else if (finding) finding = false;
                else busy([&] { b.history(-1); });
            } else if (kind == "submit") {
                if (id == ID_FIND) step_found(1);
                else if (id == ID_BRIDGE_INPUT) add_bridge();
                else if (id == ID_MINE_INPUT) add_mine();
                else if (id == ID_MAGNET_INPUT) open_magnet();
                else if (id == ID_ADDRESS) {
                    focused = false;
                    navigate(address);
                } else if (id == ID_SC_URL || id == ID_SC_NAME) save_shortcut();
                else redraw = false;
            } else if (kind == "value") {
                redraw = false;  // the window already shows what was typed
                if (id == ID_ADDRESS) {
                    address = val;
                    if (focused) query = val, redraw = true;  // the suggestions follow what is typed
                } else if (id == ID_BRIDGE_INPUT) bridge_input = val;
                else if (id == ID_MINE_INPUT) mine_input = val;
                else if (id == ID_MAGNET_INPUT) magnet_input = val;
                else if (setting_switch(id, val == "1")) redraw = true;
                else if (id == ID_FIND && finding) {
                    b.find(val);
                    show_found();
                    redraw = true;
                }
                else if (id == ID_FIELD) edit_value = val;
                else if (id == ID_SC_NAME) sc_name = val;
                else if (id == ID_SC_URL) sc_url = val;
                else if (id == ID_JS) {
                    std::string site = b.page.first_party;
                    if (val == "1") b.js_sites.insert(site);
                    else b.js_sites.erase(site);
                    screen.clear();
                    busy([&] { b.reload(); });
                    redraw = true;
                } else if (id == ID_TOR_ON && !b.anon) {
                    set_setting("tor", val == "1" ? "1" : "0");
                    sync_tor();
                    if (b.direct) b.notice = u::tr("Tor desligado: os sites veem o seu endereço IP.");
                    redraw = true;
                }
            } else if (kind == "hold") {  // touch and hold: the ad blocker opens its options
                if (id == ID_BLOCKED) {
                    trail.clear();
                    editing = nullptr;
                    screen = "bloqueador";
                }
            } else if (kind == "tap") {
                if (id == ID_LOGIN_CLOSE) {  // X: the login window closes, Email hears nothing came back
                    close_login();
                    post();
                    continue;
                }
                if (id == ID_PAGE) {
                    float x = 0, y = 0;
                    sscanf(val.c_str(), "%f %f", &x, &y);
                    Node *field = nullptr;
                    busy([&] { field = b.tap(x, y); });
                    if (field) {
                        editing = field;
                        edit_value = field->value;
                    }
                } else if (id == ID_GO) navigate(address);
                else if (id >= ID_SUGGEST && id < ID_SUGGEST + 100) {
                    size_t i = (size_t)(id - ID_SUGGEST);
                    focused = false;
                    if (i < suggested.size()) {
                        actions.push_back("blur");
                        std::string to = suggested[i];
                        screen.clear();
                        busy([&] { b.go(to); });
                    }
                } else if (id == ID_SHEET) screen.clear();
                else if (id == ID_HOME) {
                    screen.clear(), editing = nullptr;
                    if (b.page.url != HOME) busy([&] { b.go(HOME); });
                }
                else if (id == ID_TABS) {
                    screen = "tabs";
                    tabs_anon = b.anon;
                    editing = nullptr, fav_editing = false;
                } else if (id == ID_TAB_NEW) new_tab(tabs_anon);
                else if (id >= ID_TAB && id < ID_SC_DEL) {
                    size_t i = (size_t)(id - ID_TAB);
                    screen.clear();
                    if (i < tabs_shown.size() && tabs_shown[i].win != win) actions.push_back("focus " + std::to_string(tabs_shown[i].win));
                }
                else if (id == ID_BACK) {
                    screen.clear(), editing = nullptr;
                    busy([&] { b.history(-1); });
                } else if (id == ID_FORWARD) {
                    screen.clear(), editing = nullptr;
                    busy([&] { b.history(1); });
                } else if (id == ID_MENU) {
                    screen = screen == "menu" ? "" : "menu";
                    trail.clear();
                    editing = nullptr, fav_editing = false;
                } else if (id == ID_RELOAD) {
                    screen.clear();
                    login_since = sys_uptime();  // Tentar de novo: another minute
                    busy([&] { b.reload(); });
                } else if (id == ID_IMAGES) {
                    screen.clear();
                    busy([&] {
                        b.load_all_images();
                        b.relayout();
                    });
                } else if (id == ID_FAV_TOGGLE) {
                    auto favs = store.read("favoritos");
                    int at = favorite_index();
                    if (at >= 0) {
                        favs.erase(favs.begin() + at);
                        b.notice = u::tr("Removido dos favoritos.");
                    } else if (favs.size() >= MAX_FAVORITES) b.notice = u::tr("Os favoritos estão cheios (200).");
                    else {
                        favs.push_back({page_title(), b.page.url, std::to_string((long long)time(nullptr))});
                        b.notice = u::tr("Adicionado aos favoritos.");
                    }
                    int r2 = store.write("favoritos", favs);
                    if (r2 < 0) b.notice = u::fmt(u::tr("Não foi possível salvar: %s"), u::strerr(r2).c_str());
                    screen.clear();
                } else if (id == ID_FAVS) screen = "fav", fav_editing = false;
                else if (id == ID_SETTINGS) screen = "ajustes";
                else if (id == ID_ACCOUNT) screen = "conta";
                else if (id == ID_DOWNLOADS) screen = "down";
                else if (id == ID_HISTORY) screen = "hist";
                else if ((id == ID_DESKTOP || id == ID_FIND) && !is_site()) {  // only on a page
                    screen.clear();
                    b.notice = u::tr("Abra uma página para usar.");
                } else if (id == ID_DESKTOP) {
                    desktop = !desktop;
                    apply_width();
                    screen.clear();
                    b.notice = desktop ? u::tr("Modo desktop ligado.") : u::tr("Modo desktop desligado.");
                } else if (id == ID_FIND) {
                    finding = !finding;  // the menu turns it on and off; it stays on with the menu open
                    screen.clear();
                    b.clear_find();
                } else if (id == ID_FIND_NEXT) step_found(1);
                else if (id == ID_FIND_PREV) step_found(-1);
                else if (id == ID_FIND_CLOSE) finding = false;
                else if (settings_tap(id)) {
                }
                else if (id == ID_FAV_EDIT) fav_editing = !fav_editing;
                else if (id >= ID_FAV_ITEM && id < ID_HIST_ITEM) {
                    size_t i = (size_t)(id - ID_FAV_ITEM);
                    if (!fav_editing) open_listed(i, 1);
                    else if (i < listed.size()) {
                        auto favs = store.read("favoritos");
                        if (i < favs.size()) favs.erase(favs.begin() + (long)i);
                        store.write("favoritos", favs);
                    }
                } else if (id >= ID_HIST_ITEM && id < ID_SUGGEST) open_listed((size_t)(id - ID_HIST_ITEM), 2);
                else if (id == ID_HIST_CLEAR) {
                    store.write("historico", {});
                    store.write("bloqueio-sites", {});  // the sites with most blocked say where you went
                    b.forget_local();                   // and what sites kept with JavaScript
                    b.notice = u::tr("Histórico apagado.");
                } else if (id == ID_SC_SAVE) save_shortcut();
                else if (id == ID_SC_CANCEL || id == ID_SC_DONE) {
                    go_back();  // to Ajustes > Página inicial when they came from there
                    if (b.page.url == HOME) b.load(HOME, "GET", "", false);
                } else if (id >= ID_SC_DEL && id < ID_FAV_ITEM) {
                    size_t i = (size_t)(id - ID_SC_DEL);
                    auto mine = b.shortcuts();
                    if (i < mine.size()) {
                        std::string url = mine[i][1], icon = b.icon_path(url);
                        mine.erase(mine.begin() + (long)i);
                        store.write("atalhos", mine);
                        bool other = false;  // the same site may have another shortcut
                        for (auto &m : mine) other |= m[1] == url;
                        if (!icon.empty() && !other) sys_unlink(icon.c_str());
                    }
                    if (mine.empty()) screen.clear();
                    if (b.page.url == HOME) b.load(HOME, "GET", "", false);
                } else if (id == ID_IDENTITY) {
                    screen.clear();
                    b.new_identity();
                    store.write("historico", {});
                    store.write("bloqueio-sites", {});
                    forget_site_icons();
                    b.load(HOME);
                    address = "";
                    acked.clear();
                    std::vector<Tab> others;
                    for (auto &t : tabs())
                        if (t.win != win) others.push_back(t);
                    close_tabs(others);
                    b.notice = u::tr("Nova identidade: cookies e histórico apagados, outras abas fechadas e novos caminhos no Tor.");
                } else if (id == ID_BLOCKED && ui >= UI_DOCK) {  // turns the blocker on and off; its options are in Ajustes
                    bool now = !b.block_on;
                    screen.clear();
                    setting_switch(ID_SET_BLOCK, now);
                    b.notice = now ? u::tr("Bloqueador de anúncios ligado.") : u::tr("Bloqueador de anúncios desligado.");
                } else if (id == ID_BLOCKED) {
                    screen = "bloqueador";
                } else if (id == ID_ABOUT) {
                    screen.clear();
                    busy([&] { b.go("about:sobre"); });
                }
                else if (id == ID_FIELD_OK && editing) {
                    Node *n = editing;
                    editing = nullptr;
                    b.set_field(n, edit_value);
                    if (n->is("input")) busy([&] { b.enter(n); });
                } else if (id == ID_FIELD_CANCEL) editing = nullptr;
                else if (id >= ID_OPTION && id < ID_SC_DEL && editing && editing->is("select")) {
                    Node *n = editing;
                    editing = nullptr;
                    int k = 0;
                    walk(n, [&](Node *x) {
                        if (x->is("option")) {
                            if (k == id - ID_OPTION) x->set("selected", "");
                            else x->remove_attr("selected");
                            k++;
                            return false;
                        }
                        return true;
                    });
                    b.set_field(n, std::to_string(id - ID_OPTION));
                }
            }
            if (redraw) post();
        }
        b.restart_tor();  // lets Tor go: it ends with the last tab that uses it
        // Apagar o histórico ao fechar o Véu: when the last normal tab closes
        if (!b.anon && flag("apagar_ao_sair")) {
            bool other = false;
            for (auto &t : tabs()) other |= t.win != win && !t.anon;
            if (!other) store.write("historico", {}), store.write("bloqueio-sites", {}), b.forget_local();
        }
        appwin::finish(win);
        return 0;
    }
};

// ================= the Terminal =================

int dump(Browser &b, const std::string &address, const std::string &save) {
    b.cancelled = [] { return u::interrupted(); };
    bool shown = false;  // a progress line is on the Terminal and must be erased
    b.progress = [&](const std::string &msg) {
        if (sys_ioctl(2, K_IOC_ISATTY, nullptr) != 1) return;
        u::write_str(2, "\r\033[K" + msg);
        shown = true;
    };
    std::string to = address_from_input(address, SEARCH);
    bool ok = b.load(to);
    if (shown) u::write_str(2, "\r\033[K");
    if (!save.empty()) {
        int r = u::write_file(save, b.page.raw, false, 0600);
        if (r < 0) {
            u::err("sxweb: %s: %s\n", save.c_str(), u::strerr(r).c_str());
            return 1;
        }
    }
    if (b.page.js) b.page.js->run_timers(b.page.js->now() + 1000);
    if (b.page.js && b.page.js->dirty) b.restyle();
    if (!b.page.doc) return 1;
    std::string title = trim(b.page.doc->title);
    if (!title.empty()) u::out("%s\n\n", title.c_str());
    TextDump t = dump_text(*b.page.doc, 78);
    u::write_str(1, t.text);
    if (!t.links.empty()) {
        u::out("\nReferências\n\n");
        for (size_t i = 0; i < t.links.size(); i++) {
            Url l = parse_url(t.links[i]->get("href"), &b.page.u);
            if (l.valid) strip_tracking(l);
            u::out("%4zu. %s\n", i + 1, l.valid ? l.str().c_str() : t.links[i]->get("href").c_str());
        }
    }
    for (auto &c : b.page.console) u::err("console: %s\n", c.c_str());
    return ok ? 0 : 1;
}

// --js-report: what breaks the scripts of a page, the most frequent first (to know what the engine lacks)
int js_report(Browser &b, const std::string &address) {
    b.all_js = true;
    b.cancelled = [] { return u::interrupted(); };
    std::string to = address_from_input(address, SEARCH);
    bool ok = b.load(to);
    if (b.page.js)
        for (int i = 0; i < 5; i++) b.page.js->run_timers(b.page.js->now() + 1000 * (i + 1));  // a few seconds of timers and answers
    u::out("Relatório do JavaScript: %s\n", b.page.url.c_str());
    if (!ok || !b.page.doc) {
        u::out("a página não abriu: %s\n", b.error_title.c_str());
        return 1;
    }
    size_t classic = 0, modules = 0, external = 0;
    walk(b.page.doc->root, [&](Node *n) {
        if (n->is("script")) {
            std::string t = lower(n->get("type"));
            if (t == "module") modules++;
            else if (t.empty() || t.find("javascript") != std::string::npos) classic++;
            else return true;
            if (n->has("src")) external++;
        }
        return true;
    });
    u::out("scripts: %zu (%zu módulos, %zu de arquivos)\n", classic + modules, modules, external);
    std::map<std::string, int> errors, missing;
    for (auto &line : b.page.console) {
        size_t at = std::string::npos;
        for (const char *kind : {"SyntaxError: ", "ReferenceError: ", "TypeError: ", "RangeError: ", "Error: ", "Uncaught ", "stopped ("}) {
            size_t k = line.find(kind);
            if (k != std::string::npos && k < at) at = k;
        }
        if (at == std::string::npos) continue;
        std::string what = line.substr(at);
        errors[what]++;
        size_t nd = what.find(" is not defined");
        if (what.compare(0, 16, "ReferenceError: ") == 0 && nd != std::string::npos) missing[what.substr(16, nd - 16)]++;
        size_t nf = what.find(" is not a function");
        if (what.compare(0, 11, "TypeError: ") == 0 && nf != std::string::npos) missing[what.substr(11, nf - 11) + "()"]++;
    }
    auto sorted = [](const std::map<std::string, int> &m) {
        std::vector<std::pair<int, std::string>> v;
        for (auto &kv : m) v.push_back({kv.second, kv.first});
        std::sort(v.begin(), v.end(), [](const std::pair<int, std::string> &x, const std::pair<int, std::string> &y) { return x.first != y.first ? x.first > y.first : x.second < y.second; });
        return v;
    };
    u::out("\nerros: %zu\n", errors.size());
    for (auto &e : sorted(errors)) u::out("  %3d×  %s\n", e.first, e.second.substr(0, 200).c_str());
    if (!missing.empty()) {
        u::out("\no que falta (nomes):\n");
        for (auto &m : sorted(missing)) u::out("  %3d×  %s\n", m.first, m.second.c_str());
    }
    if (!b.page.blocked.empty()) {
        u::out("\nbloqueados: %zu\n", b.page.blocked.size());
        for (size_t i = 0; i < b.page.blocked.size() && i < 30; i++) u::out("  %s\n", b.page.blocked[i].c_str());
    }
    std::string text = trim(dump_text(*b.page.doc, 78).text);
    u::out("\ntexto da página depois dos scripts: %zu caracteres\n", text.size());
    u::out("%s\n", text.substr(0, 600).c_str());
    return 0;
}

}  // namespace

int cmd_sxweb(int argc, char **argv) {
    if (argc >= 2 && argv[1][0] >= '0' && argv[1][0] <= '9' && !strchr(argv[1], '.')) {  // opened as an app: argv[1] is the window
        int64_t win = strtoll(argv[1], nullptr, 10);
        if (appwin::attach(win)) {
            Window w;
            w.win = win;
            std::string start = HOME;
            for (int i = 2; i < argc; i++) {
                if (strcmp(argv[i], "--anon") == 0) w.b.anon = true;
                else if (strcmp(argv[i], "--login") == 0 && i + 1 < argc) w.b.login_back = argv[++i];
                else start = argv[i];
            }
            w.store.open();  // anonymous tabs still use the shortcuts and favorites; they only skip the history
            w.b.store = &w.store;
            return w.run(start);
        }
    }
    bool direct = false, report = false;
    std::vector<char *> rest{argv[0]};
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--direct") == 0) direct = true;
        else if (strcmp(argv[i], "--js-report") == 0) report = true;
        else rest.push_back(argv[i]);
    }
    u::Args a((int)rest.size(), rest.data(), "s");
    if (a.pos.empty() && a.flags.empty() && !direct) {
        int r = sys_open_window("/usr/lib/apps/sxweb.run");
        if (r < 0) {
            u::err("sxweb: não foi possível abrir a janela: %s\n", u::strerr(r).c_str());
            return 1;
        }
        return 0;
    }
    if (a.has('h')) {
        u::out("uso: sxweb [-d] [-j] [-s arquivo.html] [--direct] endereço\n"
               "  sem nada: abre a janela do Véu. Com um endereço: mostra a página como texto\n"
               "  -d  mostra a página como texto, com os links numerados (o padrão no Terminal)\n"
               "  -j  roda o JavaScript da página\n"
               "  -s  grava o HTML recebido\n"
               "  --direct  conecta sem o Tor (os sites veem o seu endereço IP)\n"
               "  --js-report  roda o JavaScript e conta o que quebra os scripts da página\n");
        return 0;
    }
    if (a.pos.empty()) {
        u::err("sxweb: falta o endereço\n");
        return 2;
    }
    Browser b;
    b.direct = direct;
    b.all_js = a.has('j');
    if (direct) u::err("sxweb: conexão direta: os sites veem o seu endereço IP\n");
    if (report) return js_report(b, a.pos[0]);
    return dump(b, a.pos[0], a.val('s'));
}
