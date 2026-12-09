// Shield OS - Véu, the browser (sxweb). Written from scratch in C++ (userland/web): HTML, CSS, layout, images,
// HTTP and a small JavaScript, all in this process. The system only gives the connection (Tor or direct, with the
// TLS of Android). Nothing is written to disk: no history, cache or cookies survive the window.
// Each window (tab) is its own process: a page that breaks the engine closes only its tab.
#include "appwin.h"
#include "ulib.h"
#include "web/css.h"
#include "web/dom.h"
#include "web/image.h"
#include "web/js/js.h"
#include "web/layout.h"
#include "web/net.h"
#include "web/text.h"

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstring>
#include <map>
#include <memory>
#include <set>

using namespace web;

namespace {

const char *SEARCH = "https://html.duckduckgo.com/html/?q=%s";  // the version without scripts
const char *HOME = "about:veu";
const size_t MAX_SHEETS = 40, MAX_SHEET = 2u << 20, MAX_SCRIPTS = 60, MAX_SCRIPT = 2u << 20, MAX_IMAGE = 4u << 20;

// ---------------- the connection: system calls ----------------

class ShieldTransport : public Transport {
public:
    int tor = 0;  // port of Tor, 0 for direct
    std::string identity = "1";
    long open(const std::string &host, int port, bool tls, const std::string &isolation) override {
        return sys_conn_open(host.c_str(), port, tls ? 1 : 0, tor, (isolation + "#" + identity).c_str());
    }
    long read(long h, char *buf, size_t n, int timeout_ms) override { return sys_conn_read((int)h, buf, n, timeout_ms); }
    long write(long h, const char *buf, size_t n) override { return sys_conn_write((int)h, buf, n); }
    void close(long h) override { sys_conn_close((int)h); }
};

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

struct Picture {
    bool loaded = false, failed = false, sent = false;
    int id = -1, w = 0, h = 0;  // natural size
    Image img;                  // scaled for the screen
};

struct Page {
    std::string url;  // as shown
    Url u;
    std::unique_ptr<Document> doc;
    std::vector<Sheet> sheets;
    LayoutResult lay;
    std::string raw;  // the bytes, for -s
    std::vector<std::string> blocked;  // what was not loaded: trackers, frames, media
    std::map<Node *, std::string> image_src;
    std::map<std::string, Picture> pictures;  // by address
    std::unique_ptr<js::Engine> js;
    std::vector<std::string> console;
    std::string first_party;
    bool scripts = false;
    float scroll_to = 0;
    int token = 0;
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
    bool direct = false, tor_failed = false, all_js = false, images_all = false;
    std::set<std::string> js_sites;  // only in memory
    Page page;
    std::vector<std::string> back_list, forward_list;
    std::string notice, error_title, error_text;
    float width = 400;
    int next_image = 1, tokens = 0;
    int64_t win = 0;
    std::string pending_nav;  // from scripts: done after they return
    int pending_hist = 0;
    std::function<void(const std::string &)> progress;  // what to show while loading
    std::function<bool()> cancelled;

    Browser() {
        http.reset(new HttpClient(net, cookies));
        block.load();
    }

    // ----- Tor -----
    bool ensure_net(std::string &why) {
        if (direct) {
            net.tor = 0;
            return true;
        }
        if (net.tor > 0) return true;
        static Browser *self;
        self = this;
        int r = u::tor_start(
            [](long done, long total) {
                if (self->progress) self->progress(u::fmt(u::tr("Conectando à rede Tor... %ld%%"), total > 0 ? done * 100 / total : 0));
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

    void new_identity() {
        http->drop_all();
        cookies.clear();
        js_sites.clear();
        back_list.clear();
        forward_list.clear();
        net.identity = std::to_string(atoi(net.identity.c_str()) + 1);  // new Tor circuits and TLS sessions
        page = Page();
    }

    // ----- fetching -----
    Response get(const Url &u, bool top, const std::string &method = "GET", const std::string &body = "", const std::string &ctype = "") {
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
        if (progress) progress(u::fmt(u::tr("Conectando a %s..."), u.host.c_str()));
        o.progress = [this](long done, long total) {
            if (progress && done > 0) progress(total > 0 ? u::fmt(u::tr("Carregando... %ld%%"), done * 100 / total) : u::fmt(u::tr("Carregando... %s"), u::human_size((uint64_t)done).c_str()));
            return !(cancelled && cancelled());
        };
        return http->fetch(q, top ? std::string() : page.first_party, o);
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
                               "</p><p><a href=\"veu-plain:" + esc(u.str()) + "\">" + esc(u::tr("Abrir mesmo assim, sem criptografia")) + "</a></p>";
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
                p.w = p.img.w;
                p.h = p.img.h;
                p.id = next_image++;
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
            return true;
        }
        if (r.status >= 400 && next.doc->title.empty()) next.doc->title = u::fmt(u::tr("Erro %d"), r.status);
        build(next);
        page = std::move(next);
        start_scripts();
        relayout();
        scroll_to_fragment();
        return true;
    }

    void show_html(Page &next, const std::string &html) {
        next.doc = parse_html(html);
        next.first_party = "veu";
        build(next);
        page = std::move(next);
        relayout();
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
        std::vector<Node *> styles;
        walk(d.root, [&](Node *n) {
            if (n->is("style") || (n->is("link") && lower(n->get("rel")).find("stylesheet") != std::string::npos && lower(n->get("rel")).find("alternate") == std::string::npos))
                styles.push_back(n);
            if (n->is("img") || (n->is("input") && lower(n->get("type")) == "image")) {
                Url iu = parse_url(n->get("src"), &base);
                if (iu.valid) {
                    p.image_src[n] = iu.str();
                    if (block.blocked(iu.host) && !p.u.host.empty() && iu.site() != p.u.site()) p.blocked.push_back(u::tr("rastreador: ") + iu.str());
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
    }

    void fetch_sheet(Page &p, const Url &u, const MediaEnv &env, int &fetched, int depth) {
        if (!u.valid || fetched >= (int)MAX_SHEETS || depth > 2) return;
        if (block.blocked(u.host) && u.site() != p.u.site()) {
            p.blocked.push_back(u::tr("rastreador: ") + u.str());
            return;
        }
        if (u.scheme == "file" && p.u.scheme != "file") return;  // sites cannot read your files
        fetched++;
        Response r = get(u, false);
        if (!r.error.empty() || r.status != 200 || r.body.size() > MAX_SHEET) return;
        std::vector<std::string> imports;
        p.sheets.push_back(parse_css(to_utf8(r.body, "utf-8"), env, &imports));
        for (auto &im : imports) fetch_sheet(p, parse_url(im, &u), env, fetched, depth + 1);
    }

    // ----- images -----
    ImageInfo info(Node *n) {
        ImageInfo i;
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

    bool load_image(Node *n) {
        auto s = page.image_src.find(n);
        if (s == page.image_src.end()) return false;
        Picture &pic = page.pictures[s->second];
        if (pic.loaded || pic.failed) return pic.loaded;
        Url u = parse_url(s->second);
        if (block.blocked(u.host) && u.site() != page.u.site()) {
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
        pic.w = pic.img.w;
        pic.h = pic.img.h;
        pic.id = next_image++;
        pic.img = downscale(pic.img, (int)(width * 2), 4096);
        return true;
    }

    void load_all_images() {
        std::set<std::string> done;
        for (auto &kv : page.image_src) {
            if (done.count(kv.second)) continue;
            done.insert(kv.second);
            if (cancelled && cancelled()) break;
            if (progress) progress(u::fmt(u::tr("Carregando imagens... %zu de %zu"), done.size(), page.image_src.size()));
            load_image(kv.first);
        }
    }

    // ----- scripts -----
    void start_scripts() {
        if (!page.scripts || !page.doc) return;
        js::Page jp;
        jp.doc = page.doc.get();
        jp.url = page.url;
        jp.log = [this](const std::string &s) {
            if (page.console.size() < 200) page.console.push_back(s);
        };
        jp.alert = [this](const std::string &s) { notice = s.substr(0, 300); };
        jp.navigate = [this](const std::string &s) { pending_nav = s; };
        jp.resolve = [this](const std::string &s) {
            Url r = parse_url(s, &page.u);
            return r.valid ? r.str() : s;
        };
        jp.history = [this](int d) { pending_hist = d; };
        page.js.reset(new js::Engine(jp));
        std::vector<Node *> scripts;
        walk(page.doc->root, [&](Node *n) {
            if (n->is("script")) {
                std::string t = lower(n->get("type"));
                if (t.empty() || t.find("javascript") != std::string::npos || t == "module") scripts.push_back(n);
            }
            return true;
        });
        size_t count = 0;
        for (Node *n : scripts) {
            if (count++ >= MAX_SCRIPTS) break;
            std::string code, name = "inline";
            if (n->has("src")) {
                Url su = parse_url(n->get("src"), &page.u);
                if (!su.valid) continue;
                if (block.blocked(su.host) && su.site() != page.u.site()) {
                    page.blocked.push_back(u::tr("rastreador: ") + su.str());
                    continue;
                }
                if (su.scheme == "file" && page.u.scheme != "file") continue;
                if (progress) progress(u::tr("Carregando scripts..."));
                Response r = get(su, false);
                if (!r.error.empty() || r.status != 200 || r.body.size() > MAX_SCRIPT) continue;
                code = to_utf8(r.body, "utf-8");
                name = su.str();
            } else code = n->text_content();
            page.js->run(code, name);
            page.js->collect();
        }
        page.js->dispatch(page.doc->root, "DOMContentLoaded");
        page.js->dispatch(nullptr, "load", false);
        page.js->collect();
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
            if (n->is("style") && n->js_id && extra.size() < 20) extra.push_back(parse_css(n->text_content(), env));
            return true;
        });
        for (auto &s : extra) sp.push_back(&s);
        apply_styles(*page.doc, sp, env);
        // images added by scripts
        walk(page.doc->root, [&](Node *n) {
            if (n->is("img") && !page.image_src.count(n)) {
                Url iu = parse_url(n->get("src"), &page.u);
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
        c.image = [this](Node *n) { return info(n); };
        c.image_label = u::tr("Imagem (toque para carregar)");
        c.frame_label = u::tr("Bloqueado: %s");
        page.lay = layout(*page.doc, c);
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
        std::string h = "<title>Véu</title><style>body{font-family:sans-serif} .m{padding:10px;border:1px solid #ccc;border-radius:8px}</style>";
        h += "<h1>Véu</h1><p>" + esc(u::tr("Um navegador feito do zero para o Shield OS, pensado para privacidade, segurança e anonimato.")) + "</p>";
        h += "<p class=m><b>" + esc(u::tr("Conexão")) + ":</b> " + esc(mode) + "</p>";
        h += "<h3>" + esc(u::tr("O que o Véu faz por você")) + "</h3><ul>";
        for (const char *t : {"Nada vai para o disco: sem histórico, cache ou cookies salvos. Fechar a janela apaga tudo.",
                              "Cookies separados por site e cookies de terceiros recusados.",
                              "A mesma identificação do Tor Browser para todos: tela, idioma e fuso iguais.",
                              "Rastreadores conhecidos, quadros (iframe), vídeos e fontes da web não carregam.",
                              "Imagens só carregam quando você toca nelas.",
                              "JavaScript desligado. Ligado num site, ele não tem rede nem armazenamento.",
                              "Parâmetros de rastreio (utm_, fbclid...) saem dos endereços."})
            h += "<li>" + esc(u::tr(t)) + "</li>";
        h += "</ul><h3>" + esc(u::tr("O que ele não faz")) + "</h3><p>" +
             esc(u::tr("Sites que dependem de JavaScript moderno podem não funcionar. O Tor esconde o seu endereço, mas o que você digita num site continua indo para ele.")) +
             "</p>";
        h += "<form action=\"" + esc(std::string(SEARCH).substr(0, std::string(SEARCH).find('?'))) + "\"><input name=q placeholder=\"" + esc(u::tr("Pesquisar no DuckDuckGo")) +
             "\"> <input type=submit value=\"" + esc(u::tr("Pesquisar")) + "\"></form>";
        h += "<p><small>man veu</small></p>";
        return h;
    }
    std::vector<std::string> blocked_of_last, console_of_last;

    // ----- forms -----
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
            load(address.substr(10), "GET", "", false, true);
            return;
        }
        if (address.compare(0, 9, "veu-save:") == 0) {
            save_download(url_decode(address.substr(9), false));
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

    void save_download(const std::string &name0) {
        std::string name = u::basename(name0);
        if (name.empty() || name[0] == '.') name = "arquivo";
        std::string dir = u::home() + "/Download";
        u::mkdir_p(dir);
        std::string path = dir + "/" + name;
        for (int k = 1; u::exists(path) && k < 100; k++) path = dir + "/" + std::to_string(k) + "-" + name;
        int r = u::write_file(path, page.raw, false, 0600);
        notice = r < 0 ? u::fmt(u::tr("Não foi possível salvar: %s"), u::strerr(r).c_str()) : u::fmt(u::tr("Salvo em %s"), path.c_str());
    }

    // what a tap on the page does; returns the field to edit, if any
    Node *tap(float x, float y) {
        Node *hit = nullptr;
        float area = 1e30f;
        for (auto &h : page.lay.hits) {
            if (x >= h.x - 4 && x <= h.x + h.w + 4 && y >= h.y - 4 && y <= h.y + h.h + 4 && h.w * h.h < area) {
                hit = h.node;
                area = h.w * h.h;
            }
        }
        if (!hit) return nullptr;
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
            Url to = parse_url(href, &page.u);
            if (to.valid && (to.scheme == "mailto" || to.scheme == "tel")) {
                notice = to.str();
                return nullptr;
            }
            if (to.valid && to.scheme == "file" && page.u.scheme != "file") return nullptr;
            go(to.valid ? to.str() : href);
        }
        return nullptr;
    }

    void set_field(Node *n, const std::string &value) {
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
        page.js->collect();
        if (!pending_nav.empty()) {
            std::string to = pending_nav;
            pending_nav.clear();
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
        for (auto &op : page.lay.ops) {
            switch (op.kind) {
                case Op::Rect:
                    if (!(op.color >> 24)) break;
                    o += "R\x1f" + num(op.x) + "\x1f" + num(op.y) + "\x1f" + num(op.w) + "\x1f" + num(op.h) + "\x1f" + hex32(op.color) + "\n";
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

    std::string mode_label() const {
        if (page.u.onion()) return "🧅 .onion";
        return direct ? u::tr("⚠ Direto") : "🧅 Tor";
    }
};

// ================= the window =================

enum {
    ID_PAGE = 1, ID_ADDRESS = 2, ID_GO = 3, ID_BACK = 4, ID_FORWARD = 5, ID_RELOAD = 6, ID_MENU = 7, ID_STATUS = 8,
    ID_IMAGES = 20, ID_JS = 21, ID_DIRECT = 22, ID_IDENTITY = 23, ID_BLOCKED = 24, ID_ABOUT = 25, ID_TAB = 26, ID_CLOSE_MENU = 27,
    ID_WARN_YES = 30, ID_WARN_NO = 31, ID_FIELD = 40, ID_FIELD_OK = 41, ID_FIELD_CANCEL = 42, ID_OPTION = 100, ID_STOP = 50
};

struct Window {
    Browser b;
    int64_t win;
    int ack = 0;
    std::string address;  // what is in the bar
    bool menu = false, warn_direct = false;
    Node *editing = nullptr;
    std::string edit_value;
    std::set<int> acked;  // images the window already has

    std::string frame(const std::string &loading = "") {
        std::string o;
        auto add = [&](const std::string &x) {
            o += x;
            o += '\0';
        };
        auto el = [&](const char *type, int id, const std::string &text, const std::string &extra) { add(type), add(std::to_string(id)), add(text), add(extra); };
        add(std::to_string(ack));
        std::string title = b.page.doc && !b.page.doc->title.empty() ? clean_text(trim(b.page.doc->title)) : "Véu";
        add(title.substr(0, 120));
        add(editing || menu || warn_direct || !loading.empty() || !b.back_list.empty() ? "" : "1");  // back goes back in the page
        add(b.notice);
        b.notice.clear();
        if (!loading.empty()) {
            el("text", ID_STATUS, loading, "");
            el("button", ID_STOP, u::tr("Parar"), "");
            return o;
        }
        if (warn_direct) {
            el("title", -1, u::tr("Conexão direta"), "");
            el("text", -1, u::tr("Sem o Tor, os sites e a sua rede veem o seu endereço IP e quais sites você visita. Use só quando o Tor não funcionar."), "");
            el("row", -1, "", "");
            el("button", ID_WARN_YES, u::tr("Usar conexão direta"), "");
            el("button", ID_WARN_NO, u::tr("Continuar com o Tor"), "");
            el("end", -1, "", "");
            return o;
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
                        el("item", ID_OPTION + k, clean_text(trim(x->text_content())), "");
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
        el("row", -1, "", "");
        el("input", ID_ADDRESS, u::tr("Endereço ou pesquisa"), address);
        el("button", ID_GO, u::tr("Ir"), "");
        el("end", -1, "", "");
        el("row", -1, "", "");
        el("button", ID_BACK, "◀", "");
        el("button", ID_FORWARD, "▶", "");
        el("button", ID_RELOAD, "⟳", "");
        el("button", ID_MENU, menu ? "✕" : "☰", "");
        el("end", -1, "", "");
        if (menu) {
            el("item", ID_IMAGES, u::tr("Carregar as imagens desta página"), "");
            el("switch", ID_JS, u::tr("JavaScript neste site"), b.js_sites.count(b.page.first_party) || b.all_js ? "1" : "");
            el("switch", ID_DIRECT, u::tr("Conexão direta (sem Tor)"), b.direct ? "1" : "");
            el("item", ID_IDENTITY, u::tr("Nova identidade (apaga tudo)"), "");
            el("item", ID_BLOCKED, u::fmt(u::tr("Bloqueados nesta página: %zu"), b.page.blocked.size()), "");
            el("item", ID_TAB, u::tr("Nova aba"), "");
            el("item", ID_ABOUT, u::tr("Sobre o Véu"), "");
        }
        std::string status = b.mode_label();
        if (!b.page.u.host.empty()) status += "  ·  " + b.page.u.host + (b.page.u.scheme == "https" || b.page.u.onion() ? "" : u::tr("  ·  sem criptografia"));
        if (!b.page.blocked.empty()) status += u::fmt(u::tr("  ·  %zu bloqueados"), b.page.blocked.size());
        if (b.page.scripts) status += "  ·  JS";
        el("text", ID_STATUS, status, "");
        // the page: size, navigation token and where to scroll; then what to draw
        el("page", ID_PAGE, num(b.width) + " " + num(std::max(b.page.lay.height, 10.f)) + " " + std::to_string(b.page.token) + " " + num(b.page.scroll_to), b.ops());
        // pictures the window does not have yet (RGBA in base64), sent until it says it got them
        size_t budget = 6u << 20;
        for (auto &kv : b.page.pictures) {
            Picture &p = kv.second;
            if (!p.loaded || acked.count(p.id) || budget < p.img.rgba.size()) continue;
            budget -= p.img.rgba.size();
            std::string raw(p.img.rgba.begin(), p.img.rgba.end());
            el("pageimg", p.id, std::to_string(p.img.w) + "x" + std::to_string(p.img.h), base64_encode(raw));
        }
        return o;
    }

    void post(const std::string &loading = "") { appwin::post(win, frame(loading)); }

    // events that arrive while loading: only "stop" and closing matter
    bool stop_asked = false, closing = false;
    bool poll_cancel() {
        std::string e;
        while (appwin::next(win, 0, e) > 0) {
            auto f = u::split(e, '\0', false);
            f.resize(4);
            ack = atoi(f[0].c_str());
            std::string id = f[2].substr(f[2].find(':') + 1);
            if ((f[1] == "tap" && id == std::to_string(ID_STOP)) || f[1] == "back") stop_asked = true;
            else if (f[1] == "metrics") b.metrics.load(f[3]);
            else if (f[1] == "got") note_got(f[3]);
        }
        return stop_asked;
    }

    void note_got(const std::string &ids) {
        for (auto &s : u::split(ids, ',')) acked.insert(atoi(s.c_str()));
    }

    void busy(const std::function<void()> &work) {
        stop_asked = false;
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
        address = b.page.url;
        acked.clear();  // a new page: the window may have dropped old pictures
    }

    void navigate(const std::string &typed) {
        std::string to = address_from_input(typed, SEARCH);
        busy([&] { b.go(to); });
    }

    int run(const std::string &start) {
        // the window measures its fonts and its width first; the home page does not need the network
        address = start;
        if (start == HOME) {
            b.load(HOME);
            address = "";
        } else navigate(start);
        post();
        for (;;) {
            std::string e;
            long wait = 500;
            if (b.page.js && !b.page.js->timers.empty()) {
                b.changed = false;
                long next = b.page.js->run_timers(b.page.js->now());
                busy([&] { b.after_scripts(); });
                if (next >= 0) wait = std::max(10L, std::min(wait, next));
                if (b.changed) post();
            }
            int r = appwin::next(win, (int)wait, e);
            if (r < 0) break;
            if (r == 0) continue;
            auto f = u::split(e, '\0', false);
            f.resize(4);
            ack = atoi(f[0].c_str());
            std::string kind = f[1], val = f[3];
            int id = atoi(f[2].substr(f[2].find(':') + 1).c_str());
            bool redraw = true;
            if (kind == "pause" || kind == "resume") continue;
            if (kind == "metrics") {
                if (b.metrics.load(val)) b.relayout();
            } else if (kind == "size") {
                float w = (float)atof(val.c_str());
                if (w >= 200 && w <= 2000 && std::fabs(w - b.width) >= 1) {
                    b.width = w;
                    b.restyle();
                    b.relayout();
                }
            } else if (kind == "got") {
                note_got(val);
                redraw = false;
            } else if (kind == "need") {
                for (auto &s : u::split(val, ',')) acked.erase(atoi(s.c_str()));
            } else if (kind == "back") {
                if (editing || menu || warn_direct) editing = nullptr, menu = false, warn_direct = false;
                else busy([&] { b.history(-1); });
            } else if (kind == "value") {
                if (id == ID_ADDRESS) {
                    address = val;
                    redraw = false;  // the window already shows what was typed
                } else if (id == ID_FIELD) {
                    edit_value = val;
                    redraw = false;
                } else if (id == ID_JS) {
                    std::string site = b.page.first_party;
                    if (val == "1") b.js_sites.insert(site);
                    else b.js_sites.erase(site);
                    menu = false;
                    busy([&] { b.reload(); });
                } else if (id == ID_DIRECT) {
                    if (val == "1") warn_direct = true;
                    else {
                        b.direct = false;
                        b.http->drop_all();
                        b.notice = u::tr("De volta ao Tor.");
                    }
                    menu = false;
                }
            } else if (kind == "tap") {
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
                else if (id == ID_BACK) busy([&] { b.history(-1); });
                else if (id == ID_FORWARD) busy([&] { b.history(1); });
                else if (id == ID_RELOAD) busy([&] { b.reload(); });
                else if (id == ID_MENU) menu = !menu;
                else if (id == ID_IMAGES) {
                    menu = false;
                    busy([&] {
                        b.load_all_images();
                        b.relayout();
                    });
                    address = b.page.url;
                } else if (id == ID_IDENTITY) {
                    menu = false;
                    b.new_identity();
                    b.load(HOME);
                    address = "";
                    acked.clear();
                    b.notice = u::tr("Nova identidade: cookies, abas e histórico apagados, e novos caminhos no Tor.");
                } else if (id == ID_BLOCKED) {
                    menu = false;
                    busy([&] { b.go("about:bloqueados"); });
                } else if (id == ID_ABOUT) {
                    menu = false;
                    busy([&] { b.go(HOME); });
                    address = "";
                } else if (id == ID_TAB) {
                    menu = false;
                    int r2 = sys_open_window("/usr/lib/apps/sxweb.run");
                    if (r2 < 0) b.notice = u::strerr(r2);
                } else if (id == ID_WARN_YES) {
                    warn_direct = false;
                    b.direct = true;
                    b.http->drop_all();
                    b.notice = u::tr("Conexão direta: os sites veem o seu endereço IP.");
                } else if (id == ID_WARN_NO) warn_direct = false;
                else if (id == ID_FIELD_OK && editing) {
                    Node *n = editing;
                    editing = nullptr;
                    b.set_field(n, edit_value);
                    if (n->is("input")) {
                        // Enter in a field sends its form, like in other browsers
                        Node *form = n;
                        while (form && !form->is("form")) form = form->parent;
                        if (form) busy([&] {
                                bool go_on = !b.page.js || b.page.js->dispatch(form, "submit");
                                b.after_scripts();
                                if (go_on) b.submit(form, nullptr);
                            });
                    }
                } else if (id == ID_FIELD_CANCEL) editing = nullptr;
                else if (id >= ID_OPTION && editing && editing->is("select")) {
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

}  // namespace

int cmd_sxweb(int argc, char **argv) {
    if (argc >= 2 && argv[1][0] >= '0' && argv[1][0] <= '9' && !strchr(argv[1], '.')) {  // opened as an app: argv[1] is the window
        int64_t win = strtoll(argv[1], nullptr, 10);
        if (appwin::attach(win)) {
            Window w;
            w.win = win;
            return w.run(argc > 2 ? argv[2] : HOME);
        }
    }
    bool direct = false;
    std::vector<char *> rest{argv[0]};
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--direct") == 0) direct = true;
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
               "  --direct  conecta sem o Tor (os sites veem o seu endereço IP)\n");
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
    return dump(b, a.pos[0], a.val('s'));
}
