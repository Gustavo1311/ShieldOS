// Tests of Véu's engine (userland/web): HTML, CSS, layout, text dump, images, cookies, HTTP and JavaScript,
// plus broken and random input. Usage: test_web <folder with the WebImages.java pictures>
#include "web/css.h"
#include "web/dom.h"
#include "web/image.h"
#include "web/js/js.h"
#include "web/layout.h"
#include "web/net.h"
#include "web/svg.h"
#include "web/text.h"

#include <arpa/inet.h>
#include <dlfcn.h>
#include <execinfo.h>
#include <signal.h>
#include <unistd.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#include <zlib.h>

#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>
#include <random>
#include <set>
#include <algorithm>
#include <cmath>
#include <sstream>
#include <thread>

using namespace web;

static int failures = 0, checks = 0;
#define CHECK(cond, what)                                                   \
    do {                                                                    \
        checks++;                                                           \
        if (!(cond)) {                                                      \
            failures++;                                                     \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, what); \
        }                                                                   \
    } while (0)

static bool has(const std::string &s, const std::string &part) { return s.find(part) != std::string::npos; }

static std::string read_file(const std::string &p) {
    std::ifstream f(p, std::ios::binary);
    std::stringstream s;
    s << f.rdbuf();
    return s.str();
}

static void styled(Document &d, float width = 400) {
    std::vector<Sheet> sheets;
    MediaEnv env;
    env.width = width;
    walk(d.root, [&](Node *n) {
        if (n->is("style")) sheets.push_back(parse_css(n->text_content(), env));
        return true;
    });
    std::vector<const Sheet *> sp;
    for (auto &s : sheets) sp.push_back(&s);
    apply_styles(d, sp, env);
}

// ---------------- HTML ----------------

// ---------------- a crash says where it was ----------------

static const char *stage = "start";

// on a crash (also of a stack that ran out): the part of the test, then the calls, with names and lines from the
// debug information (this is for the CI: a test that only says "SegFault" is hard to fix)
static void crashed(int sig) {
    void *pc[64];
    int n = backtrace(pc, 64);
    fprintf(stderr, "\n*** test_web: signal %d during %s\n", sig, stage);
    backtrace_symbols_fd(pc, n, 2);
    std::string cmd = "addr2line -f -C -i -p -e /proc/" + std::to_string(getpid()) + "/exe";
    for (int i = 0; i < n; i++) {
        Dl_info d;
        char a[32];
        if (dladdr(pc[i], &d) && d.dli_fbase) {
            snprintf(a, sizeof a, " 0x%lx", (unsigned long)((char *)pc[i] - (char *)d.dli_fbase) - (i ? 1 : 0));
            cmd += a;
        }
    }
    cmd += " 1>&2";
    if (system(cmd.c_str()) != 0) fprintf(stderr, "(addr2line did not run)\n");
    signal(sig, SIG_DFL);
    raise(sig);
}

static void on_crash() {
    static char alt[256 * 1024];
    stack_t st = {};
    st.ss_sp = alt;
    st.ss_size = sizeof alt;
    sigaltstack(&st, nullptr);
    struct sigaction sa = {};
    sa.sa_handler = crashed;
    sa.sa_flags = SA_ONSTACK;
    for (int sig : {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT}) sigaction(sig, &sa, nullptr);
    setvbuf(stdout, nullptr, _IOLBF, 0);  // what was checked before a crash is not lost in a buffer
}

static void test_html() {
    auto d = parse_html("<title>T&eacute;st</title><p>one<p>two &amp; three<table><tr><td>a<td>b</table><ul><li>x<li>y</ul>"
                        "<input type=checkbox checked name=c><input value=\"v\">");
    CHECK(d->title == "Tést", "title with entity");
    Node *body = d->body();
    CHECK(body != nullptr, "body made implicitly");
    int ps = 0, tds = 0, lis = 0;
    Node *check = nullptr, *text = nullptr;
    walk(d->root, [&](Node *n) {
        if (n->is("p")) ps++;
        if (n->is("td")) tds++;
        if (n->is("li")) lis++;
        if (n->is("input") && n->get("type") == "checkbox") check = n;
        if (n->is("input") && n->get("type").empty()) text = n;
        return true;
    });
    CHECK(ps == 2 && tds == 2 && lis == 2, "implicit closing of p, td and li");
    CHECK(check && check->checked, "checked attribute becomes state");
    CHECK(text && text->value == "v", "value attribute becomes state");
    auto latin = parse_html(std::string("<meta charset=iso-8859-1><p>caf\xe9</p>"));
    CHECK(has(latin->body()->text_content(), "café"), "Latin-1 converted to UTF-8");
    std::string deep;
    for (int i = 0; i < 5000; i++) deep += "<div>";
    auto dd = parse_html(deep + "x");
    CHECK(dd->truncated, "too deep is cut");
    CHECK(serialize(parse_html("<p>a<b>b</b></p>")->body()) == "<p>a<b>b</b></p>", "serialize");
}

// ---------------- CSS and layout ----------------

// position: absolute and fixed out of the flow, relative, translate, opacity 0, pictures with no address, and the
// button of Google's login (inline-flex, two effects drawn over it and a span)
static void test_layout_positioned() {
    auto d = parse_html(
        "<style>body{margin:0} .f{position:relative;height:56px;border:1px solid #777} .lab{position:absolute;bottom:17px;left:16px}"
        ".lr{position:absolute;left:10px;right:30px;top:0;background:#eee} .st{position:absolute} .neg{position:absolute;z-index:-1;top:0;left:0;"
        "width:50px;height:20px;background:#f00} .fx{position:fixed;right:0;bottom:0;width:60px} .up{position:absolute;top:60px;transform:translateY(-41px)}"
        ".rel{position:relative;left:20px;top:5px} .gone{opacity:0;position:absolute} .box{opacity:0} "
        ".btn{display:inline-flex;position:relative;height:40px;padding:0 24px;align-items:center;font-size:14px}"
        ".rip{position:absolute;width:100%;height:100%;top:0;left:0}</style>"
        "<div class=f><input id=i><div class=lab>Email or phone</div><div class=neg></div><div class=lr>Wide</div>"
        "<div class=up>Up</div><div class=gone>Loading</div></div>"
        "<p id=after>After</p><p>Start<span class=st>Static</span></p><p class=rel>Moved</p><div class=fx>Fixed</div>"
        "<label><input type=checkbox class=box id=cb> Keep</label><img src=\"\"><img alt=\"Logo\"><p>Tail</p>"
        "<button class=btn><div class=rip></div><div class=rip></div><span>Next</span></button>");
    styled(*d);
    LayoutConfig c;
    c.width = 400;
    c.height = 800;
    Metrics m;
    c.metrics = &m;
    LayoutResult r = layout(*d, c);
    auto text = [&](const std::string &t) -> const Op * {
        for (auto &op : r.ops)
            if (op.kind == Op::Text && op.text == t) return &op;
        return nullptr;
    };
    auto index = [&](const Op *o) { return o ? (long)(o - r.ops.data()) : -1; };
    const Op *lab = text("Email or phone"), *after = text("After"), *wide = text("Wide"), *st = text("Static"), *start = text("Start"),
             *moved = text("Moved"), *fx = text("Fixed"), *up = text("Up"), *next = text("Next"), *logo = text("Logo");
    CHECK(lab && lab->y > 1 && lab->y <= 58, "an absolute with bottom/left stays in the box of its positioned parent");
    CHECK(lab && std::fabs(lab->x - 17) < 1.5f, "left counts from the padding box");
    CHECK(after && after->y > 58 && after->y < 100, "and the next block does not go down for it");
    CHECK(wide && std::fabs(wide->x - 11) < 1.5f, "left + right give the place");
    bool wide_bg = false;
    for (auto &op : r.ops)
        if (op.kind == Op::Rect && op.color == 0xFFEEEEEE && std::fabs(op.w - (398 - 40)) < 1.5f) wide_bg = true;
    CHECK(wide_bg, "and the width (400 - borders - 10 - 30)");
    CHECK(st && start && std::fabs(st->y - start->y) < 1 && st->x >= start->x + start->w - 1, "no offsets: where it would have been");
    const Op *neg = nullptr;
    for (auto &op : r.ops)
        if (op.kind == Op::Rect && op.color == 0xFFFF0000) neg = &op;
    const Op *field = nullptr;
    for (auto &op : r.ops)
        if (op.kind == Op::Field && !field) field = &op;
    CHECK(neg && field && index(neg) < index(field) && index(neg) < index(lab), "z-index below 0 is drawn first");
    CHECK(fx && fx->x >= 340 - 1 && fx->y > 760 && fx->y <= 800, "fixed goes to the screen (right 0, bottom 0)");
    CHECK(up && std::fabs(up->y - (1 + 60 - 41 + 14)) < 4, "translateY moves it up");
    CHECK(moved && std::fabs(moved->x - 20) < 1, "relative moves the box");
    CHECK(!text("Loading"), "opacity 0 out of the flow: not drawn");
    Node *cb = nullptr;
    walk(d->root, [&](Node *n) {
        if (n->get("id") == "cb") cb = n;
        return true;
    });
    const Hit *cbh = nullptr;
    for (auto &h : r.hits)
        if (h.node == cb) cbh = &h;
    bool cb_drawn = false;
    for (auto &op : r.ops)
        if (cbh && op.kind == Op::Rect && op.w <= cbh->w + 1 && op.x >= cbh->x - 0.5f && op.x < cbh->x + cbh->w && op.y >= cbh->y - 0.5f && op.y < cbh->y + cbh->h)
            cb_drawn = true;
    CHECK(cbh && !cb_drawn, "an input of opacity 0 keeps its taps and draws nothing");
    CHECK(logo && !text("Image"), "<img> with no address: its alt as text, nothing for the one without");
    int boxes = 0;
    for (auto &op : r.ops)
        if (op.kind == Op::Rect && op.color == 0xFFEEF1F5) boxes++;
    CHECK(boxes == 0, "and no empty picture frame");
    CHECK(next && std::count_if(r.ops.begin(), r.ops.end(), [](const Op &o) { return o.kind == Op::Text && (o.text == "Nex" || o.text == "t"); }) == 0,
          "Next on one line");
    const Hit *bh = nullptr;
    for (auto &h : r.hits)
        if (h.node && h.node->is("button")) bh = &h;
    CHECK(bh && std::fabs(bh->h - 40) < 0.5f && std::fabs(bh->w - (48 + 2 + next->w)) < 1, "the button: its text, padding and border, 40 high");
    CHECK(next && bh && next->y - 14 * 0.5f > bh->y + 10 && next->y < bh->y + 35, "its text in the middle of it");
}

static void test_css_layout() {
    auto d = parse_html("<style>p{color:red} .x{color:#00ff00} #y{color:blue} p.x{font-weight:bold} .gone{display:none}"
                        "@media (max-width:300px){p{color:black}} div > span{font-size:20px} :root{--c:rgb(1,2,3)} em{color:var(--c)}</style>"
                        "<p>plain</p><p class=x>green</p><p class=x id=y>blue</p><p style=\"color:#123456 !important\" class=x>inline</p>"
                        "<div><span>big</span></div><em>v</em><p class=gone>hidden</p><h1>Title</h1>");
    styled(*d);
    std::vector<Node *> p;
    Node *span = nullptr, *em = nullptr;
    walk(d->root, [&](Node *n) {
        if (n->is("p")) p.push_back(n);
        if (n->is("span")) span = n;
        if (n->is("em")) em = n;
        return true;
    });
    CHECK(p[0]->style->color == 0xFFFF0000, "type selector");
    CHECK(p[1]->style->color == 0xFF00FF00 && p[1]->style->bold, "class beats type");
    CHECK(p[2]->style->color == 0xFF0000FF, "id beats class");
    CHECK(p[3]->style->color == 0xFF123456, "inline style");
    CHECK(span->style->font_size == 20, "child combinator");
    CHECK(em->style->color == 0xFF010203, "custom properties");
    CHECK(p[4]->style->display == Display::None, "display none");

    LayoutConfig c;
    c.width = 400;
    Metrics m;
    c.metrics = &m;
    LayoutResult r = layout(*d, c);
    float y_plain = -1, y_title = -1;
    bool hidden = false;
    for (auto &op : r.ops) {
        if (op.kind != Op::Text) continue;
        if (op.text == "plain") y_plain = op.y;
        if (op.text == "Title") y_title = op.y;
        if (op.text == "hidden") hidden = true;
        CHECK(op.x >= 0 && op.x + op.w <= 400.5f, "text inside the page");
    }
    CHECK(y_plain > 0 && y_title > y_plain, "blocks go down the page");
    CHECK(!hidden, "display:none draws nothing");
    CHECK(r.height > y_title, "height covers the content");

    // rounded corners and light-dark()
    auto rd = parse_html("<style>html{background:light-dark(#eee,#222)} .c{display:inline-block;width:56px;height:56px;border-radius:50%;background:#123456}"
                         " .b{background-color:red;border-radius:6px;height:20px}</style><span class=c>I</span><div class=b>x</div>");
    styled(*rd);
    LayoutResult rr = layout(*rd, c);
    float circle = -1, box = -1;
    for (auto &op : rr.ops) {
        if (op.kind == Op::Rect && op.color == 0xFF123456) circle = op.radius;
        if (op.kind == Op::Rect && op.color == 0xFFFF0000) box = op.radius;
    }
    CHECK(std::fabs(circle - 28) < 0.01f, "border-radius: 50% makes a circle");
    CHECK(std::fabs(box - 6) < 0.01f, "border-radius in px");
    Node *html_el = nullptr;
    walk(rd->root, [&](Node *n) {
        if (n->is("html")) html_el = n;
        return !html_el;
    });
    CHECK(html_el && html_el->style && html_el->style->background == 0xFFEEEEEE, "light-dark() takes the light color");

    // words wrap inside the width
    std::string words;
    for (int i = 0; i < 200; i++) words += "palavra ";
    auto w = parse_html("<p>" + words + "</p>");
    styled(*w);
    LayoutResult wr = layout(*w, c);
    float maxx = 0;
    std::set<float> lines;
    for (auto &op : wr.ops)
        if (op.kind == Op::Text) {
            maxx = std::max(maxx, op.x + op.w);
            lines.insert(op.y);
        }
    CHECK(maxx <= 400.5f && lines.size() > 10, "line breaking");

    // metrics sent by the window change the widths
    std::string ms;
    for (int fam = 0; fam < 3; fam++)
        for (int b = 0; b < 2; b++) {
            ms += std::to_string(fam) + " " + std::to_string(b);
            for (uint32_t k = Metrics::FIRST; k <= Metrics::LAST; k++) ms += " 50";
            ms += "\n";
        }
    Metrics fixed;
    CHECK(fixed.load(ms) && fixed.measured, "metrics load");
    CHECK(std::fabs(fixed.width("abcd", Family::Sans, false, 10) - 20) < 0.01f, "measured widths are used");

    // the text dump
    auto t = parse_html("<h1>Head</h1><p>Read <a href=\"/x\">this</a> and <a href=\"https://b.org/\">that</a>.</p>"
                        "<table><tr><td>a</td><td>b</td></tr></table><ul><li>item</li></ul><script>var no;</script>");
    styled(*t);
    TextDump td = dump_text(*t, 60);
    CHECK(has(td.text, "HEAD") && has(td.text, "this[1]") && has(td.text, "that[2]"), "links numbered");
    CHECK(td.links.size() == 2, "two links");
    CHECK(has(td.text, "a | b"), "table cells");
    CHECK(!has(td.text, "var no"), "scripts are not text");
}

// ---------------- images ----------------

static void test_images(const std::string &dir) {
    const char *files[] = {"rgb.png", "rgba.png", "gray.png", "gray16.png", "interlaced.png", "palette2.png", "palette4.png", "indexed.png",
                           "baseline.jpg", "progressive.jpg", "gray.jpg", "grayprog.jpg", "picture.gif", "interlaced.gif"};
    for (auto f : files) {
        std::string data = read_file(dir + "/" + f), ref = read_file(dir + "/" + f + ".rgba");
        if (data.empty() || ref.size() < 8) {
            CHECK(false, (std::string("missing picture ") + f).c_str());
            continue;
        }
        auto be = [&](size_t o) { return (int)((unsigned char)ref[o] << 24 | (unsigned char)ref[o + 1] << 16 | (unsigned char)ref[o + 2] << 8 | (unsigned char)ref[o + 3]); };
        Image im;
        std::string err;
        bool ok = decode_image(data, im, &err);
        CHECK(ok && im.w == be(0) && im.h == be(4), (std::string("decodes ") + f + " " + err).c_str());
        if (!ok || im.w != be(0) || im.h != be(4) || ref.size() != 8 + im.rgba.size()) continue;
        int tolerance = has(f, ".jpg") ? 3 : 0, worst = 0;
        for (size_t k = 0; k < im.rgba.size(); k++) {
            if (k % 4 < 3 && (unsigned char)ref[8 + k - k % 4 + 3] == 0) continue;  // color of transparent pixels
            worst = std::max(worst, std::abs((int)im.rgba[k] - (int)(unsigned char)ref[8 + k]));
        }
        CHECK(worst <= tolerance, (std::string("pixels of ") + f + " differ by " + std::to_string(worst)).c_str());
        // broken copies never crash
        for (size_t cut : {data.size() / 2, data.size() / 3, (size_t)40}) {
            Image b;
            decode_image(data.substr(0, std::min(cut, data.size())), b);
        }
    }
    Image big;
    big.w = 100, big.h = 50;
    big.rgba.assign(100 * 50 * 4, 200);
    Image small = downscale(big, 40, 40);
    CHECK(small.w == 40 && small.h == 20, "downscale keeps the proportion");
}

// WebP: files made by cwebp/img2webp, against what dwebp (the reference decoder) writes; lossless must be the same
// pixels, lossy differs at most by 1 (the rounding of YUV to RGB)
static void test_webp(const std::string &dir) {
    const char *files[] = {"lossless.webp", "lossless-alpha.webp", "lossy.webp", "lossy-segments.webp", "lossy-nofilter.webp", "alpha.webp", "animated.webp", "blue.webp"};
    for (auto f : files) {
        std::string data = read_file(dir + "/" + f), ref = read_file(dir + "/" + f + ".png");
        Image im, want;
        std::string err;
        bool ok = !data.empty() && decode_image(data, im, &err);
        CHECK(ok, (std::string("decodes ") + f + " " + err).c_str());
        CHECK(decode_png(ref, want), (std::string("reference of ") + f).c_str());
        if (!ok || im.w != want.w || im.h != want.h) {
            CHECK(false, (std::string("size of ") + f).c_str());
            continue;
        }
        int worst = 0;
        for (size_t k = 0; k < im.rgba.size(); k++) {
            if (im.rgba[k | 3] == 0 && want.rgba[k | 3] == 0) continue;  // the color of what cannot be seen
            worst = std::max(worst, std::abs((int)im.rgba[k] - (int)want.rgba[k]));
        }
        CHECK(worst <= (has(f, "lossless") || has(f, "animated") ? 0 : 1), (std::string("pixels of ") + f + " differ by " + std::to_string(worst)).c_str());
        // cut or damaged copies never crash
        for (size_t cut : {data.size() / 2, data.size() / 3, data.size() - 1, (size_t)30}) {
            Image b;
            decode_image(data.substr(0, std::min(cut, data.size())), b);
        }
        uint32_t seed = 7;
        for (int t = 0; t < 40; t++) {
            std::string bad = data;
            for (int k = 0; k < 6; k++) {
                seed = seed * 1103515245u + 12345u;
                size_t at = 20 + (seed >> 8) % (bad.size() - 20);
                bad[at] = (char)(seed >> 3);
            }
            Image b;
            decode_image(bad, b);
        }
    }
}

// SVG drawings, pictures in the background (sprites), fields made blocks and hidden checkboxes of pictures
static void test_svg_and_backgrounds() {
    auto px = [](const Image &im, int x, int y) {
        const uint8_t *p = &im.rgba[((size_t)y * im.w + x) * 4];
        return (uint32_t)p[3] << 24 | (uint32_t)p[0] << 16 | (uint32_t)p[1] << 8 | p[2];
    };
    std::string file = "<?xml version=\"1.0\"?><svg xmlns=\"http://www.w3.org/2000/svg\" xmlns:xlink=\"http://www.w3.org/1999/xlink\" viewBox=\"0 0 40 20\" width=\"40\" height=\"20\">"
                       "<style>.r{fill:#ff0000}</style><defs><linearGradient id=\"g\"><stop offset=\"0\" stop-color=\"#00f\"/><stop offset=\"1\" stop-color=\"#00f\"/></linearGradient>"
                       "<path id=\"sq\" d=\"M0 0h4v4H0z\"/></defs>"
                       "<rect class=\"r\" x=\"0\" y=\"0\" width=\"10\" height=\"10\"/>"
                       "<circle cx=\"25\" cy=\"5\" r=\"4\" fill=\"url(#g)\"/>"
                       "<path d=\"M30 10 a5 5 0 1 0 10 0 a5 5 0 1 0 -10 0zM33 10a2 2 0 1 0 4 0a2 2 0 1 0-4 0z\" fill-rule=\"evenodd\" fill=\"#0f0\"/>"
                       "<g transform=\"translate(12 12) scale(2)\"><use xlink:href=\"#sq\" fill=\"#000\"/></g>"
                       "<line x1=\"0\" y1=\"18\" x2=\"10\" y2=\"18\" stroke=\"#f0f\" stroke-width=\"2\"/></svg>";
    Image im;
    std::string err;
    CHECK(image_format(file) == "svg" && decode_image(file, im, &err), ("decodes an SVG file " + err).c_str());
    if (im.w > 0) {
        CHECK(im.w == 100 && im.h == 50 && std::fabs(im.density - 2.5f) < 0.01f, "an SVG is drawn 2.5x sharper than its size");
        float k = im.density;
        auto at = [&](float x, float y) { return px(im, (int)(x * k), (int)(y * k)); };
        CHECK(at(5, 5) == 0xFFFF0000, "rect painted by the class of <style>");
        CHECK(at(25, 5) == 0xFF0000FF, "circle painted by its gradient");
        CHECK(at(31, 10) == 0xFF00FF00 && (at(35, 10) >> 24) == 0, "evenodd leaves the hole of the ring");
        CHECK(at(15, 15) == 0xFF000000 && (at(21, 15) >> 24) == 0, "use + translate + scale");
        CHECK(at(5, 18) == 0xFFFF00FF && (at(5, 16) >> 24) == 0, "stroke as wide as stroke-width");
        CHECK((at(15, 5) >> 24) == 0, "nothing drawn stays transparent");
    }
    for (const char *bad : {"<svg viewBox=\"0 0 0 0\"><path d=\"M\"/></svg>", "<svg><path d=\"M1 1 L 2\"/><circle r=\"-3\"/><use href=\"#x\"/></svg>",
                            "<svg width=\"100000\" height=\"5\"><rect width=\"5\" height=\"5\"/></svg>", "<svg><path d=\"M0 0 A 1e300 1e300 0 1 1 5 5\"/></svg>"}) {
        Image b;
        decode_image(bad, b);  // never crashes
    }

    // an inline drawing: laid out at its size, the browser draws it (here: a stand-in that answers its size)
    auto d = parse_html("<p>a<svg width=\"24\" height=\"12\" viewBox=\"0 0 2 1\"><rect width=\"2\" height=\"1\"/></svg>b</p>"
                        "<svg viewBox=\"0 0 10 5\" style=\"width:100px\"><circle cx=\"5\" cy=\"2\" r=\"2\"/></svg>"
                        "<svg width=\"30\" height=\"30\"></svg>");
    styled(*d);
    LayoutConfig c;
    c.width = 400;
    Metrics m;
    c.metrics = &m;
    std::vector<Node *> svgs;
    c.image = [&](Node *n) {
        ImageInfo i;
        if (!n->is("svg")) return i;
        svgs.push_back(n);
        float w, h;
        svg_size(n, w, h);
        Image out;
        if (n->kids.empty() || !render_svg(n, 20, 10, out)) return i;
        i.loaded = true, i.width = (int)w, i.height = (int)h, i.id = 7;
        if (w <= 0) i.width = 10, i.height = 5;
        return i;
    };
    LayoutResult r = layout(*d, c);
    std::vector<const Op *> imgs;
    for (auto &op : r.ops)
        if (op.kind == Op::Image) imgs.push_back(&op);
    CHECK(imgs.size() == 2, "two inline drawings drawn, the empty one takes no room");
    if (imgs.size() == 2) {
        CHECK(std::fabs(imgs[0]->w - 24) < 0.5f && std::fabs(imgs[0]->h - 12) < 0.5f, "inline svg at its width/height");
        CHECK(std::fabs(imgs[1]->w - 100) < 0.5f && std::fabs(imgs[1]->h - 50) < 0.5f, "inline svg: CSS width, height from the viewBox");
    }

    // a sprite: the picture in the background of a box, where background-position puts it
    auto sp = parse_html("<style>.i{display:inline-block;width:16px;height:16px;background:url(s.png) no-repeat -16px 0}"
                         ".c{background-image:url('c.png');background-size:cover;height:40px}</style><span class=i></span><div class=c>x</div>");
    styled(*sp);
    Node *icon = nullptr, *cov = nullptr;
    walk(sp->root, [&](Node *n) {
        if (n->has_class("i")) icon = n;
        if (n->has_class("c")) cov = n;
        return true;
    });
    CHECK(icon && icon->style->bg_image == "s.png" && !icon->style->bg_rx && icon->style->bg_pos[0].px == -16, "background shorthand: url, no-repeat, position");
    CHECK(cov && cov->style->bg_image == "c.png" && cov->style->bg_size == 1, "background-image and background-size: cover");
    int asked = 0;
    float bw = 0, bh = 0;
    c.background = [&](Node *n, float w, float h) {
        ImageInfo i;
        asked++;
        if (n == icon) bw = w, bh = h;
        i.loaded = true, i.width = (int)w, i.height = (int)h, i.id = 9;
        return i;
    };
    LayoutResult rs = layout(*sp, c);
    int bg_ops = 0;
    for (auto &op : rs.ops)
        if (op.kind == Op::Image && op.id == 9) bg_ops++;
    CHECK(asked == 2 && bg_ops == 2 && bw == 16 && bh == 16, "each background drawn over its box");

    // a field made a block still is a field; the picture of a checked hidden checkbox gets a blue frame
    auto f = parse_html("<style>input.q{display:block;width:100%} .h{display:none}</style><form><input class=q name=q></form>"
                        "<label><input type=checkbox class=h id=k><img src=a.jpg></label>");
    styled(*f);
    Node *box = nullptr;
    walk(f->root, [&](Node *n) {
        if (n->is("input") && n->get("type") == "checkbox") box = n;
        return true;
    });
    LayoutConfig fc = c;
    fc.image = [](Node *n) {
        ImageInfo i;
        if (n->is("img")) i.loaded = true, i.width = 100, i.height = 100, i.id = 3;
        return i;
    };
    auto count = [&](uint32_t color, Op::Kind kind) {
        LayoutResult lr = layout(*f, fc);
        int k = 0;
        for (auto &op : lr.ops)
            if (op.kind == kind && (kind != Op::Rect || op.color == color)) k++;
        return k;
    };
    CHECK(count(0, Op::Field) == 1, "an input with display:block is drawn as a field");
    CHECK(count(0xFF1A73E8, Op::Rect) == 0, "unchecked: no frame");
    if (box) box->checked = true;
    CHECK(count(0xFF1A73E8, Op::Rect) == 5, "checked: blue frame and blue square");
}

// ---------------- URLs and cookies ----------------

static void test_urls_cookies() {
    Url base = parse_url("https://www.example.co.uk/a/b.html?x=1#f");
    CHECK(base.valid && base.host == "www.example.co.uk" && base.path == "/a/b.html", "parse");
    CHECK(base.site() == "example.co.uk", "registrable domain");
    CHECK(parse_url("../c?d", &base).str() == "https://www.example.co.uk/c?d", "relative address");
    CHECK(parse_url("//cdn.x.org/y", &base).str() == "https://cdn.x.org/y", "scheme-relative");
    CHECK(!parse_url("https://exаmple.com/").valid, "letters outside ASCII refused");
    Url t = parse_url("https://a.com/p?utm_source=x&id=7&fbclid=abc");
    CHECK(strip_tracking(t) && t.str() == "https://a.com/p?id=7", "tracking parameters removed");
    CHECK(address_from_input("hello world", "https://s/?q=%s") == "https://s/?q=hello+world", "search");
    CHECK(address_from_input("example.com", "") == "https://example.com", "https by default");
    CHECK(address_from_input("abc.onion", "") == "http://abc.onion", "onion inside Tor");

    CookieJar jar;
    Url a = parse_url("https://a.com/"), tracker = parse_url("https://tracker.net/p.gif");
    jar.store("a.com", a, "sid=1; Path=/");
    jar.store("a.com", tracker, "uid=9; Domain=tracker.net");  // third party: refused
    CHECK(jar.header("a.com", a) == "sid=1", "first-party cookie kept");
    CHECK(jar.header("a.com", tracker).empty(), "third-party cookie refused");
    CHECK(jar.header("b.com", a).empty(), "cookies kept apart per first party");
    jar.clear();
    CHECK(jar.count() == 0, "new identity erases cookies");
    jar.enabled = false;  // Ativar cookies off
    jar.store("a.com", a, "sid=2; Path=/");
    CHECK(jar.count() == 0 && jar.header("a.com", a).empty(), "cookies off: nothing kept, nothing sent");
}

// ---------------- HTTP against a local server ----------------

struct Server {
    int fd = -1, port = 0;
    std::thread th;
    std::atomic<bool> stop{false};
    std::mutex lock;
    std::vector<std::string> requests;
    int connections = 0;

    static std::string gzip(const std::string &s) {
        z_stream z{};
        deflateInit2(&z, 9, Z_DEFLATED, 31, 8, Z_DEFAULT_STRATEGY);
        std::string out(s.size() + 128, '\0');
        z.next_in = (Bytef *)s.data();
        z.avail_in = (uInt)s.size();
        z.next_out = (Bytef *)&out[0];
        z.avail_out = (uInt)out.size();
        deflate(&z, Z_FINISH);
        out.resize(z.total_out);
        deflateEnd(&z);
        return out;
    }

    std::string answer(const std::string &req) {
        std::string path = req.substr(req.find(' ') + 1);
        path = path.substr(0, path.find(' '));
        auto ok = [](const std::string &body, const std::string &extra = "") {
            return "HTTP/1.1 200 OK\r\nContent-Type: text/html\r\nContent-Length: " + std::to_string(body.size()) + "\r\n" + extra + "\r\n" + body;
        };
        if (path == "/redirect") return "HTTP/1.1 302 Found\r\nLocation: /final?utm_source=x\r\nContent-Length: 0\r\n\r\n";
        if (path.compare(0, 6, "/final") == 0) return ok("<title>Final</title>arrived", "Set-Cookie: s=42; Path=/\r\n");
        if (path == "/chunked") return "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n5\r\nhello\r\n6\r\n world\r\n0\r\n\r\n";
        if (path == "/gzip") {
            std::string z = gzip("compressed text");
            return "HTTP/1.1 200 OK\r\nContent-Encoding: gzip\r\nContent-Length: " + std::to_string(z.size()) + "\r\n\r\n" + z;
        }
        if (path == "/big") return "HTTP/1.1 200 OK\r\nContent-Length: 999999999\r\n\r\nxxxx";
        return ok("echo");
    }

    void serve(int c) {
        std::string buf;
        char b[4096];
        for (;;) {
            size_t end;
            while ((end = buf.find("\r\n\r\n")) == std::string::npos) {
                ssize_t n = ::read(c, b, sizeof b);
                if (n <= 0) {
                    ::close(c);
                    return;
                }
                buf.append(b, (size_t)n);
            }
            std::string head = buf.substr(0, end + 4);
            size_t len = 0, cl = head.find("Content-Length: ");
            if (cl != std::string::npos) len = (size_t)atol(head.c_str() + cl + 16);
            while (buf.size() < end + 4 + len) {
                ssize_t n = ::read(c, b, sizeof b);
                if (n <= 0) break;
                buf.append(b, (size_t)n);
            }
            std::string req = buf.substr(0, end + 4 + len);
            buf.erase(0, req.size());
            {
                std::lock_guard<std::mutex> g(lock);
                requests.push_back(req);
            }
            std::string a = answer(req);
            if (::write(c, a.data(), a.size()) < 0) break;
        }
        ::close(c);
    }

    void start() {
        fd = socket(AF_INET, SOCK_STREAM, 0);
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        bind(fd, (sockaddr *)&a, sizeof a);
        socklen_t l = sizeof a;
        getsockname(fd, (sockaddr *)&a, &l);
        port = ntohs(a.sin_port);
        listen(fd, 16);
        th = std::thread([this] {
            while (!stop) {
                int c = accept(fd, nullptr, nullptr);
                if (c < 0) break;
                {
                    std::lock_guard<std::mutex> g(lock);
                    connections++;
                }
                std::thread(&Server::serve, this, c).detach();
            }
        });
    }
    void end() {
        stop = true;
        shutdown(fd, SHUT_RDWR);
        ::close(fd);
        th.join();
    }
    std::string last() {
        std::lock_guard<std::mutex> g(lock);
        return requests.empty() ? "" : requests.back();
    }
};

class TcpTransport : public Transport {
public:
    long open(const std::string &host, int port, bool tls, const std::string &) override {
        if (tls) return -EPROTONOSUPPORT;
        int s = socket(AF_INET, SOCK_STREAM, 0);
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_port = htons((uint16_t)port);
        inet_pton(AF_INET, host.c_str(), &a.sin_addr);
        if (connect(s, (sockaddr *)&a, sizeof a) < 0) {
            ::close(s);
            return -ECONNREFUSED;
        }
        return s;
    }
    long read(long h, char *buf, size_t n, int) override { return ::read((int)h, buf, n); }
    long write(long h, const char *buf, size_t n) override { return ::write((int)h, buf, n); }
    void close(long h) override { ::close((int)h); }
};

static void test_http() {
    Server srv;
    srv.start();
    TcpTransport net;
    CookieJar jar;
    HttpClient http(net, jar);
    std::string base = "http://127.0.0.1:" + std::to_string(srv.port);
    HttpOptions o;
    Request q;
    q.url = parse_url(base + "/redirect");
    q.top_level = true;
    Response r = http.fetch(q, "", o);
    CHECK(r.error.empty() && r.status == 200 && has(r.body, "arrived"), "redirect followed");
    CHECK(has(r.url.str(), "/final"), "address after redirects");
    std::string req = srv.last();
    CHECK(has(req, "User-Agent: Mozilla/5.0 (Windows NT 10.0; rv:140.0) Gecko/20100101 Firefox/140.0"), "the same User-Agent as Tor Browser");
    CHECK(has(req, "Accept-Language: en-US"), "the same language for everybody");

    q.url = parse_url(base + "/echo");
    q.top_level = false;
    q.referrer = base + "/page/secret?q=1";
    r = http.fetch(q, "127.0.0.1", o);
    req = srv.last();
    CHECK(has(req, "Cookie: s=42"), "cookie sent back to its site");
    CHECK(!has(req, "secret"), "referrer cut to the origin");

    q.url = parse_url(base + "/chunked");
    r = http.fetch(q, "127.0.0.1", o);
    CHECK(r.body == "hello world", "chunked");
    q.url = parse_url(base + "/gzip");
    r = http.fetch(q, "127.0.0.1", o);
    CHECK(r.body == "compressed text", "gzip");
    q.url = parse_url(base + "/big");
    r = http.fetch(q, "127.0.0.1", o);
    CHECK(r.error == "too-big", "size limit");

    Request post;
    post.method = "POST";
    post.url = parse_url(base + "/echo");
    post.body = "a=1&b=%C3%A9";
    r = http.fetch(post, "127.0.0.1", o);
    req = srv.last();
    CHECK(has(req, "POST /echo") && has(req, "Content-Length: 12") && has(req, "a=1&b=%C3%A9"), "form sent with POST");
    CHECK(srv.connections < 6, "connections are kept and reused");

    Request tls;
    tls.url = parse_url("https://127.0.0.1:1/");
    r = http.fetch(tls, "", o);
    CHECK(!r.error.empty(), "failed connection reported");
    http.drop_all();
    srv.end();
}

// ---------------- JavaScript ----------------

static std::string run_js(const std::string &html, const std::string &code, std::string *err = nullptr, js::Limits lim = js::Limits()) {
    auto d = parse_html(html);
    js::Page pg;
    pg.doc = d.get();
    pg.url = "https://example.com/dir/page.html";
    std::string out;
    pg.log = [&](const std::string &s) { out += s + "\n"; };
    pg.resolve = [](const std::string &s) { return "https://example.com" + s; };
    js::Engine e(pg, lim);
    std::string error;
    e.run(code, "test.js", &error);
    e.run_timers(e.now() + 100000);
    if (err) *err = error;
    e.collect();
    return out;
}

static void test_js_open() {
    // window.open: the browser decides (Véu blocks it, or opens a tab after a tap); the page always gets null
    auto d = parse_html("");
    js::Page pg;
    pg.doc = d.get();
    pg.url = "https://example.com/";
    std::string out, opened;
    pg.log = [&](const std::string &s) { out += s + "\n"; };
    pg.resolve = [](const std::string &s) { return s.compare(0, 4, "http") == 0 ? s : "https://example.com" + s; };
    pg.open_window = [&](const std::string &s) { opened += s + ";"; };
    js::Engine e(pg);
    e.run("console.log(window.open('/ad') === null, open('https://ads.example/x', '_blank') === null); open();", "t.js");
    CHECK(opened == "https://example.com/ad;https://ads.example/x;about:blank;", "window.open goes to the browser, resolved");
    CHECK(out == "true true\n", "and the page gets null");
}

static void test_js_restricted() {
    // JavaScript com restrição: what is typed in a password stays with the person, and the clock says only the second
    auto d = parse_html("<input id=p type=password><input id=t>");
    for (bool restricted : {false, true}) {
        js::Page pg;
        pg.doc = d.get();
        pg.url = "https://example.com/";
        pg.restricted = restricted;
        std::string out;
        pg.log = [&](const std::string &s) { out += s + "\n"; };
        js::Engine e(pg);
        e.run("var p = document.getElementById('p'), t = document.getElementById('t'); p.value = 'segredo'; t.value = 'texto';"
              "console.log(p.value, t.value, Date.now() % 1000 === 0, new Date().getTime() % 1000 === 0, performance.now() % 1000 === 0);",
              "t.js");
        if (restricted) CHECK(out == " texto true true true\n", "restricted: the password reads empty and the clock is in seconds");
        else CHECK(out.compare(0, 14, "segredo texto ") == 0, "unrestricted: the password reads as typed");
    }
    for (bool restricted : {false, true}) {  // eval and new Function: only with the full JavaScript
        js::Page pg;
        pg.doc = d.get();
        pg.url = "https://example.com/";
        pg.restricted = restricted;
        std::string out, err;
        pg.log = [&](const std::string &s) { out += s + "\n"; };
        js::Engine e(pg);
        e.run("var f = new Function('a', 'b', 'return a * b + k'); var k = 1; eval('var g = 5; g + 2');"
              "console.log(eval('({n: 3}).n + 1'), f(2, 3), g, Function('return 7')(), eval(42), typeof eval('function q(){}; q'));"
              "try { eval('1 +'); } catch (x) { console.log(x.name); }", "t.js", &err);
        if (restricted) CHECK(has(err, "EvalError"), "restricted: eval refused");
        else CHECK(out == "4 7 5 7 42 function\nSyntaxError\n", ("eval and new Function: " + out + err).c_str());
    }
}

// full JavaScript: async/await, fetch and XMLHttpRequest through the browser, storage, cookies and modules
static void test_js_full() {
    auto d = parse_html("");
    std::string out, asked, kept, jar;
    std::map<std::string, std::string> modules = {
        {"https://example.com/m/a.js", "export const x = 1; export default function hi() { return 'hi'; } export {x as y}; export * from './b.js';"},
        {"https://example.com/m/b.js", "export const z = 3; export let counter = 0; export function inc() { counter++; }"},
        {"https://example.com/m/bad.js", "export const = ;"},
    };
    auto page = [&](bool full) {
        js::Page pg;
        pg.doc = d.get();
        pg.url = "https://example.com/dir/page.html";
        pg.log = [&](const std::string &s) { out += s + "\n"; };
        pg.resolve = [](const std::string &s) { return "https://example.com" + s; };
        pg.load_module = [&](const std::string &url, std::string &code) {
            auto it = modules.find(url);
            if (it == modules.end()) return false;
            code = it->second;
            return true;
        };
        if (!full) return pg;
        pg.fetch = [&](Request &q) {
            asked += q.method + " " + q.url.str(false) + (q.body.empty() ? "" : " " + q.body) + ";";
            Response r;
            if (q.url.path == "/fail") r.error = "net";
            else {
                r.status = 200;
                r.body = "{\"a\": 7}";
                r.url = q.url;
                r.headers.insert({"Content-Type", "application/json"});
                r.headers.insert({"Set-Cookie", "s=1"});
            }
            return r;
        };
        pg.storage = true;
        pg.local = {{"k", "v"}};
        pg.store = [&](const std::string &k, const std::string *v) { kept += k + "=" + (v ? *v : "-") + ";"; };
        pg.cookie_get = [&] { return jar; };
        pg.cookie_set = [&](const std::string &c) { jar += (jar.empty() ? "" : "; ") + c.substr(0, c.find(';')); };
        return pg;
    };
    {
        js::Engine e(page(false));
        e.run("console.log(typeof fetch, typeof XMLHttpRequest, typeof localStorage, typeof sessionStorage, '[' + document.cookie + ']', navigator.cookieEnabled);"
              "document.cookie = 'a=1';", "t.js");
        CHECK(out == "undefined undefined undefined undefined [] false\n", "restricted: no network, storage or cookies for scripts");
    }
    out.clear();
    {
        js::Engine e(page(true));
        e.run(R"(
            var log = console.log;
            async function five() { return 5; }
            five().then(v => log("async", v));
            const obj = { async m() { throw new Error("no"); } };
            obj.m().catch(e => log("rejected", e.message));
            (async () => {
                const r = await fetch("/api?q=1");
                const j = await r.json();
                log("fetch", r.ok, r.status, j.a, r.headers.get("content-type"), r.headers.get("set-cookie"));
                try { await fetch("/fail"); } catch (e) { log("failed", e.name); }
                const t = await (await fetch("api2", {method: "post", body: "x=1", headers: {"Content-Type": "text/plain"}})).text();
                log("posted", t.length);
            })();
            var x = new XMLHttpRequest();
            x.open("GET", "/xhr");
            x.onload = function () { log("xhr", this.status, this.readyState, JSON.parse(this.responseText).a, x.getResponseHeader("Content-Type")); };
            x.send();
            var y = new XMLHttpRequest();
            y.responseType = "json";
            y.addEventListener("load", e => log("xhr json", e.target.response.a));
            y.open("GET", "/y", true);
            y.send();
            log(localStorage.getItem("k"), localStorage.length, localStorage.getItem("nada"));
            localStorage.setItem("n", 1);
            sessionStorage.setItem("s", "2");
            log(sessionStorage.getItem("s"), localStorage.key(1), localStorage.length);
            localStorage.removeItem("k");
            document.cookie = "c=3; path=/";
            log("cookie", document.cookie, navigator.cookieEnabled);
            log("sync");
        )", "t.js");
        e.run_timers(e.now() + 100000);
        const char *want[] = {"v 1 null", "2 n 2", "cookie c=3 true", "sync", "async 5", "rejected no", "fetch true 200 7 application/json null", "failed TypeError",
                              "posted 8", "xhr 200 4 7 application/json", "xhr json 7"};
        for (auto w : want) CHECK(has(out, w), (std::string("full JS: ") + w + "\n--- got:\n" + out).c_str());
        CHECK(out.find("sync") < out.find("async 5") && out.find("sync") < out.find("xhr 200"), "fetch, XMLHttpRequest and async answer after the script");
        CHECK(has(asked, "GET https://example.com/api?q=1;") && has(asked, "GET https://example.com/xhr;") && has(asked, "GET https://example.com/y;") &&
                  has(asked, "GET https://example.com/fail;POST https://example.com/dir/api2 x=1;"),
              (std::string("requests through the browser, relative to the page: ") + asked).c_str());
        CHECK(kept == "n=1;k=-;", (std::string("only localStorage goes to the browser: ") + kept).c_str());
    }
    out.clear();
    {
        // Response.prototype is kept alive for the collector (it was held only by native code: after a
        // collection, fetch answers had no json()); new Response works too
        js::Engine e(page(true));
        e.run("setTimeout(function(){var g=[];for(var i=0;i<20000;i++)g.push({i:i});}, 0);", "t.js");
        e.run_timers(e.now() + 1000);
        e.collect();
        e.run("fetch('/api').then(function(r){console.log('after gc', typeof r.json, r instanceof Response);return r.json()}).then(function(j){console.log('json', j.a)});"
              "var h=new Headers({'X-B':'2','a':'1'});console.log('hdr', JSON.stringify(Object.fromEntries(h)), Array.from(h.keys()).join());"
              "var r=new Response('{\"b\":5}',{status:201});console.log('resp', r.status, r.ok);r.json().then(function(j){console.log('rjson', j.b)});", "t.js");
        e.run_timers(e.now() + 100000);
        CHECK(has(out, "after gc function true") && has(out, "json 7") && has(out, "resp 201 true") && has(out, "rjson 5") && has(out, "hdr {\"a\":\"1\",\"x-b\":\"2\"} a,x-b"), ("Response after a collection: " + out).c_str());
    }
    out.clear();
    {
        js::Engine e(page(true));
        std::string error;
        bool ok = e.run_module(R"(
            import hi, {x, y as why, z} from "../m/a.js";
            import * as b from "/m/b.js";
            import "./m-nada-not-needed.js".length;
        )", "https://example.com/dir/page.html", e.make(), &error);
        CHECK(!ok && has(error, "SyntaxError"), "a bad import is a syntax error");
        ok = e.run_module(R"(
            import hi, {x, y as why, z} from "../m/a.js";
            import * as b from "/m/b.js";
            const log = console.log;
            log("module", hi(), x, why, z, typeof b.inc, import.meta.url);
            b.inc();
            log("live", b.counter);
            import("/m/a.js").then(m => log("dynamic", m.x, m.default === hi));
            import("/m/nada.js").catch(e => log("missing", e.name));
            import("/m/bad.js").catch(e => log("broken", e.name));
            const v = await import("/m/b.js");
            log("awaited", v.z);
            export const mine = 1;
        )", "https://example.com/dir/page.html", e.make(), &error);
        e.run_timers(e.now() + 100000);
        CHECK(ok, (std::string("a module runs: ") + error).c_str());
        const char *want[] = {"module hi 1 1 3 function https://example.com/dir/page.html", "live 1", "awaited 3", "dynamic 1 true", "missing TypeError", "broken SyntaxError"};
        for (auto w : want) CHECK(has(out, w), (std::string("modules: ") + w + "\n--- got:\n" + out).c_str());
        out.clear();
        e.run("import x from './a.js';", "classic.js", &error);
        CHECK(has(error, "SyntaxError") && has(error, "module"), "import in a classic script: a syntax error that says why");
        e.run("import('/m/b.js').then(m => console.log('classic dynamic', m.z));", "classic.js");
        e.run_timers(e.now() + 100000);
        CHECK(has(out, "classic dynamic 3"), "a classic script may import()");
    }
}

// the arguments objects given back after the call (those nothing else can hold) and the ones that leave it
static void test_js_arguments() {
    std::string o = run_js("", R"(
        function n() { return arguments.length + ":" + arguments[0]; }
        function sum() { let t = 0; for (let i = 0; i < arguments.length; i++) t += arguments[i]; return t; }
        function fwd() { return sum.apply(null, arguments); }
        function sl() { return Array.prototype.slice.call(arguments, 1).join(""); }
        function keep() { return arguments; }
        function arrow() { return () => arguments[0]; }
        function inner() { return function () { return arguments.length; }; }
        let calls = []; for (let i = 0; i < 1000; i++) calls.push(n(i, i));
        const kept = keep("a", "b"), later = arrow("x")(), f = inner();
        n(1, 2, 3); sum(9, 9); fwd(4, 5);
        console.log(calls[999], sum(1, 2, 3), fwd(4, 5), sl("x", "y", "z"), typeof (function () { return typeof arguments; })());
        console.log("kept", kept.length, kept[0], kept[1], later, f(1, 2, 3));
    )");
    const char *want[] = {"2:999 6 9 yz string", "kept 2 a b x 3"};
    for (auto w : want) CHECK(has(o, w), (std::string("arguments: ") + w + "\n--- got:\n" + o).c_str());
}

// page.slow: called now and then during long scripts (the browser shows its bar and reads the taps); false stops
static void test_js_slow() {
    auto d = parse_html("");
    js::Page pg;
    pg.doc = d.get();
    pg.url = "https://example.com/";
    int called = 0;
    pg.slow = [&] { return ++called < 3; };
    js::Engine e(pg);
    std::string err;
    e.run("var x = 0; for (var i = 0; i < 20000000; i++) x += i;", "slow.js", &err);
    CHECK(called == 3, "slow is called during a long loop");
    CHECK(has(err, "stopped") && !has(err, "memory"), ("and false stops the script: " + err).c_str());
    called = -1000;
    js::Engine e2(pg);
    err.clear();
    e2.run("var y = 0; for (var i = 0; i < 2000000; i++) y += i;", "slow2.js", &err);
    CHECK(err.empty() && called > -1000, ("true lets it go on: " + err + " " + std::to_string(called)).c_str());
}

static void test_js_generators() {
    std::string o = run_js("", R"(
        function* g() { yield 1; yield* [2, 3]; const x = yield; yield x === undefined ? 4 : 0; return 9; }
        console.log([...g()].join(","));
        const it = g(); console.log(it.next().value, it.next().value, JSON.stringify(it.next()));
        for (const v of g()) if (v > 2) { console.log("for", v); break; }
        function* forever() { let i = 0; for (;;) yield i++; }
        const f = forever(); console.log("endless", f.next().value, f.next().value);
        const o = { *items() { yield "a"; }, n: 1 }; class C { *[Symbol.iterator]() { yield "c"; } }
        console.log([...o.items()].join(), [...new C()].join(), typeof g().next);
        const b = new Blob(["ab", "cd"], {type: "Text/Plain"}); console.log("blob", b.size, b.type, b.slice(1, 3).size);
        b.text().then(t => console.log("blob text", t));
    )");
    const char *want[] = {"1,2,3,,4", "1 2 {\"value\":3,\"done\":false}", "for 3", "endless 0 1", "a c function", "blob 4 text/plain 2", "blob text abcd"};
    for (auto w : want) CHECK(has(o, w), (std::string("generators: ") + w + "\n--- got:\n" + o).c_str());
}

// generators and async functions that really stop (each on a stack of its own), and the garbage collector meanwhile
static void test_js_coroutines() {
    std::string o = run_js("", R"(
        const log = console.log;
        function* talk() { const a = yield "first"; log("got", a); const b = yield a * 2; return a + b; }
        const t = talk(); log(JSON.stringify(t.next("lost")), JSON.stringify(t.next(5)), JSON.stringify(t.next(1)), JSON.stringify(t.next()));
        function* fin() { try { yield 1; yield 2; } finally { log("finally ran"); } }
        const f = fin(); f.next(); log("return", JSON.stringify(f.return(7)), JSON.stringify(f.next()));
        function* catcher() { try { yield 1; } catch (e) { log("caught inside", e); yield 2; } }
        const c = catcher(); c.next(); log("throw", c.throw("boom").value);
        function* nat() { let i = 0; while (true) yield i++; }
        const take = (it, n) => { const out = []; for (const v of it) { if (out.length >= n) break; out.push(v); } return out; };
        log("take", take(nat(), 5).join());
        function* inner() { const x = yield "i1"; return "ret" + x; }
        function* outer() { const r = yield* inner(); yield r; }
        const d = outer(); log("deleg", d.next().value, d.next("X").value);
        let side = 0; function* lazy() { side++; yield side; }
        const l = lazy(); log("lazy before next", side); l.next(); log("lazy after", side);
        const order = [];
        async function a1() { order.push("a1 start"); await null; order.push("a1 after await"); return "A"; }
        async function a2() { order.push("a2 start"); const v = await a1(); order.push("a2 got " + v); }
        a2(); order.push("sync end");
        queueMicrotask(() => order.push("microtask"));
        setTimeout(() => log("order", order.join(" | ")), 0);
        async function failing() { await 1; throw new Error("late"); }
        failing().catch(e => log("rejected after await", e.message));
        async function loop() { let s = 0; for (const x of [1, 2, 3]) s += await Promise.resolve(x); return s; }
        loop().then(v => log("awaited loop", v));
        async function args(a, b) { return a + await b + (await new Promise(r => r(100))); }
        args(1, Promise.resolve(10)).then(v => log("args", v));
        const many = []; for (let i = 0; i < 400; i++) many.push((async (k) => { await null; return k; })(i));
        Promise.all(many).then(v => log("many", v.length, v[399]));
        function* deep(n) { if (n > 0) yield* deep(n - 1); yield n; }
        log("deep", [...deep(30)].length);
    )");
    const char *want[] = {"got 5", "{\"value\":\"first\",\"done\":false} {\"value\":10,\"done\":false} {\"value\":6,\"done\":true} {\"done\":true}",
                          "finally ran", "return {\"value\":7,\"done\":true} {\"done\":true}", "caught inside boom", "throw 2", "take 0,1,2,3,4",
                          "deleg i1 retX", "lazy before next 0", "lazy after 1", "rejected after await late", "awaited loop 6", "args 111", "many 400 399", "deep 31"};
    for (auto w : want) CHECK(has(o, w), (std::string("coroutines: ") + w + "\n--- got:\n" + o).c_str());
    CHECK(has(o, "order a2 start | a1 start | sync end | a1 after await"), (std::string("an async body runs at once until its first await\n") + o).c_str());
    // the garbage collector while bodies are stopped: what only their stacks hold stays alive
    auto d = parse_html("");
    js::Page pg;
    pg.doc = d.get();
    pg.url = "https://example.com/";
    std::string out;
    pg.log = [&](const std::string &x) { out += x + "\n"; };
    js::Engine e(pg);
    e.run(R"(
        function* keep() { const big = { list: [1, 2, 3], name: "kept" }; let s = "s" + Math.random(); yield 1; yield big.name + big.list.length; }
        var g = keep(); g.next();
        var resolveLater; var p = new Promise(r => resolveLater = r);
        (async () => { const obj = { v: "alive" }; const arr = [obj]; const got = await p; console.log("after gc", arr[0].v, got.w); })();
        // promises no script holds any more: only the C++ of a resolve and of a then still points at them
        var later = [];
        (async () => { const got = await new Promise(r => later.push(r)); return "dropped " + got; })().then(v => console.log("chain", v));
        new Promise(r => later.push(r)).finally(() => console.log("finally after gc"));
    )", "t.js");
    for (int i = 0; i < 3; i++) {
        e.run("for (let i = 0; i < 2000; i++) ({ junk: [i] });", "junk.js");
        e.collect();
    }
    e.run("console.log('gen after gc', g.next().value); g.next(); resolveLater({ w: 'sent' }); later[0]('ok'); later[1]();", "t2.js");
    e.run_timers(e.now() + 1000);
    CHECK(has(out, "gen after gc kept3") && has(out, "after gc alive sent"), (std::string("values held by stopped bodies survive the collector\n") + out).c_str());
    CHECK(has(out, "chain dropped ok") && has(out, "finally after gc"), (std::string("promises only a resolve points at survive the collector\n") + out).c_str());
    CHECK(e.coroutines() == 0, "finished bodies free their stacks");
}

// bytes: ArrayBuffer, typed arrays, DataView, TextEncoder/TextDecoder, crypto; and a big script
static void test_js_binary() {
    std::string o = run_js("", R"(
        const log = console.log;
        const u = new Uint8Array([1, 2, 300, -1]);
        log("u8", u.length, u[2], u[3], u.join("-"), Array.isArray(u), u instanceof Uint8Array, Object.prototype.toString.call(u));
        const b = new ArrayBuffer(8); const v32 = new Uint32Array(b); v32[0] = 0xdeadbeef; const v8 = new Uint8Array(b);
        log("shared", v8[0].toString(16), v8[3].toString(16), b.byteLength, v8.buffer === b, ArrayBuffer.isView(v8), ArrayBuffer.isView(b));
        const sub = v8.subarray(1, 3); sub[0] = 7; log("subarray", v8[1], sub.length, sub.byteOffset);
        const sl = v8.slice(0, 2); sl[0] = 9; log("slice copies", v8[0] !== 9, sl.length);
        const c = new Uint8ClampedArray([300, -5, 1.5, 2.5]); log("clamped", c.join());
        const f = new Float32Array([1.5, 0.1]); log("float", f[0], Math.abs(f[1] - 0.1) < 1e-6, new Float64Array(2).BYTES_PER_ELEMENT);
        const i16 = Int16Array.from([1, 2, 3], x => x * -1000); log("from", i16.join(), Int8Array.of(127, 128).join());
        log("methods", u.map(x => x * 2).join(), [...u.filter(x => x > 1)].join(), u.indexOf(44), u.includes(2), u.reduce((a, x) => a + x, 0),
            new Uint8Array([3, 1, 2]).sort().join(), u.at(-1), new Uint16Array(3).fill(5).join());
        const t = new Uint8Array(4); t.set([9, 8], 1); log("set", t.join(), [...t.entries()].length, Object.keys(t).join());
        const dv = new DataView(new ArrayBuffer(8)); dv.setUint16(0, 0x1234); dv.setUint16(2, 0x1234, true); dv.setFloat64(0, 2.5);
        log("dataview", dv.getFloat64(0), dv.getUint8(0), new DataView(new ArrayBuffer(4)).byteLength);
        const dv2 = new DataView(new ArrayBuffer(4)); dv2.setUint16(0, 0x1234); dv2.setUint16(2, 0x1234, true);
        log("endian", dv2.getUint8(0).toString(16), dv2.getUint8(2).toString(16), dv2.getInt16(0, false));
        const enc = new TextEncoder().encode("héllo €"); log("encode", enc.length, enc[1], enc.constructor.name);
        log("decode", new TextDecoder().decode(enc), new TextDecoder("utf-8").decode(enc.buffer), new TextDecoder().decode(new Uint8Array([0x68, 0xff, 0x69])));
        try { new TextDecoder("utf-8", {fatal: true}).decode(new Uint8Array([0xff])); } catch (e) { log("fatal", e.name); }
        const r = crypto.getRandomValues(new Uint8Array(32)); log("random", r.length, r.some(x => x !== 0), /^[0-9a-f-]{36}$/.test(crypto.randomUUID()));
        try { new Uint8Array(new ArrayBuffer(3), 1, 4); } catch (e) { log("range", e.name); }
        log("json", JSON.stringify(new Uint8Array([1, 2])));
    )");
    const char *want[] = {"u8 4 44 255 1-2-44-255 false true [object Uint8Array]", "shared ef de 8 true true false", "subarray 7 2 1", "slice copies true 2",
                          "clamped 255,0,2,2", "float 1.5 true 8", "from -1000,-2000,-3000 127,-128", "methods 2,4,88,254 2,44,255 2 true 302 1,2,3 255 5,5,5",
                          "set 0,9,8,0 4 0,1,2,3", "dataview 2.5 64 4", "endian 12 34 4660", "encode 10 195 Uint8Array",
                          "decode héllo € héllo € h\xEF\xBF\xBDi", "fatal TypeError", "random 32 true true", "range RangeError", "json {\"0\":1,\"1\":2}"};
    for (auto w : want) CHECK(has(o, w), (std::string("bytes: ") + w + "\n--- got:\n" + o).c_str());
    // a / after the } of a block starts a regular expression; after the } of an object it divides; escaped names
    o = run_js("", R"(
        function f(n) { try { n = n + ""; } catch (e) {} /\.(css|js)$/.test(n) && console.log("regex after block", n); }
        f("a.js");
        var o = {a: 4}, x = {a: 8}.a / 2; console.log("division after object", x);
        var \u0061bc = 5; console.log("escaped name", abc);
    )");
    for (auto w : {"regex after block a.js", "division after object 4", "escaped name 5"}) CHECK(has(o, w), (std::string("lexer: ") + w + "\n--- got:\n" + o).c_str());
    // a big script (about 5 MB, the size of the bundles of big sites) parses and runs
    std::string big = "var total = 0;\n";
    while (big.size() < 5u << 20) big += "total += (function (a, b) { return a + b * 2; })(1, 2);\n";
    big += "console.log('big ran', total > 0);";
    std::string err;
    o = run_js("", big, &err);
    CHECK(has(o, "big ran true"), (std::string("a 5 MB script runs: ") + err).c_str());
}

static void test_js() {
    stage = "js open";
    test_js_open();
    stage = "js binary";
    test_js_binary();
    stage = "js generators";
    test_js_generators();
    test_js_arguments();
    test_js_slow();
    stage = "js coroutines";
    test_js_coroutines();
    stage = "js restricted";
    test_js_restricted();
    stage = "js full";
    test_js_full();
    stage = "js language";
    std::string o = run_js("", R"(
        var log = console.log;
        log(1 + 2, "a" + 1, 0.1 + 0.2, typeof null, typeof nada);
        function fib(n) { return n < 2 ? n : fib(n - 1) + fib(n - 2); }
        log(fib(15));
        let fs = []; for (let i = 0; i < 3; i++) fs.push(x => x + i); log(fs.map(f => f(10)).join(","));
        const {a, b: {c: [, s]}, ...rest} = {a: 5, b: {c: [7, 8]}, z: 1}; log(a, s, JSON.stringify(rest));
        class A { constructor(n) { this.n = n; } hi() { return "hi " + this.n; } }
        class B extends A { hi() { return super.hi() + "!"; } }
        log(new B("x").hi(), new B(1) instanceof A);
        log("2024-01-05".replace(/(\d+)-(\d+)-(\d+)/, "$3/$2/$1"), /a(?<n>b+)/.exec("xabbb").groups.n);
        try { null.x; } catch (e) { log(e instanceof TypeError); }
        log([..."héllo"].length, Math.max(...[1, 5, 3]), [5, 1, 10].sort((x, y) => x - y).join());
        log(JSON.stringify({k: [1, "é", null]}), JSON.parse('{"x":[1,2]}').x[1]);
        log(o?.p?.q, new Map([[1, "m"]]).get(1), new Set([1, 1, 2]).size, `t${1 + 1}`);
        Promise.resolve(1).then(v => log("promise", v));
        setTimeout(() => log("timeout"), 5);
        log("sync");
        var o;
    )");
    const char *want[] = {"3 a1 0.30000000000000004 object undefined", "610", "10,11,12", "5 8 {\"z\":1}", "hi x! true", "05/01/2024 bbb", "true",
                          "5 5 1,5,10", "{\"k\":[1,\"é\",null]} 2", "undefined m 2 t2", "sync\npromise 1\ntimeout"};
    for (auto w : want) CHECK(has(o, w), (std::string("JS output: ") + w + "\n--- got:\n" + o).c_str());

    o = run_js("<body><div id=a class='x y'><p>one</p><p>two</p></div><button id=b onclick=\"console.log('inline')\">b</button>", R"(
        var a = document.getElementById("a");
        console.log(a.tagName, a.children.length, a.querySelectorAll("p")[1].textContent, a.classList.contains("y"));
        var p = document.createElement("p"); p.textContent = "three"; a.appendChild(p);
        console.log(a.innerHTML);
        a.style.backgroundColor = "red"; console.log(a.getAttribute("style"));
        document.getElementById("b").click();
        document.getElementById("b").addEventListener("click", function (e) { e.preventDefault(); console.log("listener"); });
        document.getElementById("b").click();
        console.log(location.hostname, document.cookie === "", navigator.platform, screen.width);
    )");
    CHECK(has(o, "DIV 2 two true"), "DOM reading");
    CHECK(has(o, "<p>one</p><p>two</p><p>three</p>"), "DOM changes");
    CHECK(has(o, "background-color: red;"), "style writes the attribute");
    CHECK(has(o, "inline\ninline\nlistener"), "inline handlers and listeners");
    CHECK(has(o, "example.com true Win32 1000"), "location and the Tor Browser fingerprint");

    // nothing that sends or stores
    o = run_js("", R"(
        const q = new URLSearchParams("?a=1&b=dois+tres&a=4&c=%C3%A7");
        console.log("usp", q.get("a"), q.getAll("a").join("|"), q.get("b"), q.get("c"), q.has("z"), q.get("z"));
        q.set("a", "x"); q.append("d", "e f"); q.delete("b");
        console.log("str", q.toString(), [...q.keys()].join(","));
        const u = new URL("https://ex.org/p?k=v&n=2");
        console.log("url", u.searchParams.get("k"), u.searchParams.get("n"), u.hostname, String(new URLSearchParams({x: 1, y: "z"})));
        console.log("cs", document.currentScript === null);
    )");
    for (auto w : {"usp 1 1|4 dois tres ç false null", "str a=x&c=%C3%A7&d=e+f a,c,d", "url v 2 ex.org x=1&y=z", "cs true"})
        CHECK(has(o, w), (std::string("URLSearchParams: ") + w + "\n--- got:\n" + o).c_str());
    o = run_js("", "console.log(typeof fetch, typeof XMLHttpRequest, typeof WebSocket, typeof localStorage, typeof indexedDB, navigator.sendBeacon('x'))");
    CHECK(has(o, "undefined undefined undefined undefined undefined false"), "no network or storage for scripts");

    // limits
    std::string err;
    js::Limits lim;
    lim.steps = 2000000;
    run_js("", "while (true) {}", &err, lim);
    CHECK(has(err, "steps"), "endless loop stopped");
    run_js("", "var a = []; while (true) a.push('xxxxxxxxxxxxxxxx' + a.length);", &err);
    CHECK(has(err, "memory"), "memory limit");
    o = run_js("", "function r(n) { return r(n + 1); } try { r(0); } catch (e) { console.log(e.name); }");
    CHECK(has(o, "RangeError"), "deep recursion is an error, not a crash");
    o = run_js("", "var s = 0; for (var i = 0; i < 300000; i++) { s += i; } console.log(s);");
    CHECK(has(o, "44999850000"), "long loops with blocks do not run out of memory");
    run_js("", "var x = (", &err);
    CHECK(has(err, "SyntaxError"), "syntax errors reported");
}

// ---------------- broken and random input ----------------

// constructions of the login pages of Microsoft, Yahoo and Apple that the engine broke on
static void test_js_sites() {
    std::string err, o = run_js("", "console.log(1..toString(2), 1.5.toFixed(1), (2).toString())", &err);
    CHECK(has(o, "1 1.5 2"), ("1..toString: " + o + err).c_str());
    o = run_js("<a id=x href=/y data-k=v>a</a>", R"(
        function f() {} f.j = 1;
        var a = document.getElementById('x').attributes;
        console.log('keys', Object.keys(f).join(','), 'attrs', a.length, a[0].name, a.getNamedItem('data-k').value);
    )", &err);
    CHECK(has(o, "keys j attrs 3 id v"), ("function keys and attributes: " + o + err).c_str());
    o = run_js("", "var z = 5, n = 0; function h() { return z } function deep(k) { n = k; if (k < 400) deep(k + 1) } deep(0); console.log('top var', h(), n);", &err);
    CHECK(has(o, "top var 5 400"), ("top-level var seen by functions, 400 calls deep: " + o + err).c_str());
    o = run_js("", "var r = (function () { var o = function (a) { return a * 2 }, m = {}; m.f = function (e) { return o(e) }; var f2 = function g(k) { return k ? g(k - 1) + 1 : 0 }; return m.f(21) + ' ' + f2(3) + ' [' + m.f.name + ']' })(); console.log('names', r);", &err);
    CHECK(has(o, "names 42 3 []"), ("inferred names do not bind: " + o + err).c_str());
    o = run_js("", "var d = new DOMException('no', 'AbortError'); console.log('dom', d.name, d.message, d.code, d instanceof DOMException, d instanceof Error, typeof DOMException.prototype);", &err);
    CHECK(has(o, "dom AbortError no 20 true true object"), ("DOMException: " + o + err).c_str());
    o = run_js("<div id=r><p>a<b>b</b></p><!--c--><i>d</i></div>", R"(
        var w = document.createTreeWalker(document.getElementById('r'), NodeFilter.SHOW_ELEMENT), names = [];
        while (w.nextNode()) names.push(w.currentNode.tagName);
        var t = document.createTreeWalker(document.getElementById('r'), NodeFilter.SHOW_TEXT), texts = [];
        while (t.nextNode()) texts.push(t.currentNode.nodeValue);
        console.log('walk', names.join(','), texts.join(''), document.implementation.hasFeature('x'));
    )", &err);
    CHECK(has(o, "walk P,B,I abd true"), ("TreeWalker: " + o + err).c_str());
    o = run_js("", "function mi(e) { return (e = { t: e }).next = e } var x = mi(5), a = [1, 2], i = 0; a[i++] += 10; console.log('order', x.next === x, x.t, a.join(','), i);", &err);
    CHECK(has(o, "order true 5 11,2 1"), ("assignment order: " + o + err).c_str());
    o = run_js("", "console.log('class', /(a[^]*)/.exec('xa\\nb')[1].length, /[]/.test('a'), /[^]/.test('\\n'));", &err);
    CHECK(has(o, "class 3 false true"), ("regex [^] and []: " + o + err).c_str());
    o = run_js("", R"(
        class A { constructor() { this.a = 1 } }
        function B() {}
        var b = Reflect.construct(A, [], B);
        console.log('reflect', b.a, b instanceof B, Reflect.has({ x: 1 }, 'x'), Reflect.ownKeys({ p: 1, q: 2 }).join(''), Reflect.apply(Math.max, null, [1, 3]));
        console.log('intl', new Intl.NumberFormat('en-US').format(1234567.891), Intl.NumberFormat('pt-BR', { style: 'currency', currency: 'BRL' }).format(12.5),
            new Intl.PluralRules('en').select(1), new Intl.DateTimeFormat('en-US').format(new Date(2026, 0, 15)), typeof Intl.DateTimeFormat().resolvedOptions().timeZone);
    )", &err);
    CHECK(has(o, "reflect 1 true true pq 3"), ("Reflect: " + o + err).c_str());
    CHECK(has(o, "intl 1,234,567.891 R$\u00a012,50 one 1/15/2026 string"), ("Intl: " + o + err).c_str());
    o = run_js("", R"(
        var S = Symbol.iterator, m = new Map([[1, 'a']]), it = m.keys(), o = { x: 1 };
        o[S] = 5;
        var step = [1, 2].values(); step.next();
        console.log('iter', typeof [][S], typeof m[S], typeof new Set()[S], typeof 'x'[S], it.next().value, it.next().done,
            step.next().value, Object.keys(o).join(), [...'ab'].join('-'), Array.from(m.values()).join(), Object.getOwnPropertySymbols(o).length);
    )", &err);
    CHECK(has(o, "iter function function function function 1 true 2 x a-b a 1"), ("iterators: " + o + err).c_str());
    o = run_js("<input id=i><div id=d>t</div><iframe id=f></iframe>", R"(
        var i = document.getElementById('i'), d = document.getElementById('d');
        console.log('classes', i instanceof HTMLInputElement, d instanceof HTMLInputElement, d instanceof HTMLElement, d.firstChild instanceof Text,
            d.firstChild instanceof Element, document.getElementById('f') instanceof HTMLIFrameElement, document.querySelectorAll('div') instanceof NodeList,
            typeof HTMLElement.prototype.appendChild, d instanceof Node);
    )", &err);
    CHECK(has(o, "classes true false true true false true true function true"), ("element classes: " + o + err).c_str());
    o = run_js("", R"(
        var seen = [], p = new Proxy({ a: 1 }, { get: function (t, k) { seen.push(k); return k in t ? t[k] : 'made-' + String(k) } });
        var f = new Proxy(function (x) { return x + 1 }, { apply: function (t, self, args) { return t(args[0]) * 10 } });
        var plain = new Proxy({ q: 2 }, {}), c = new Proxy(function () { this.z = 3 }, {});
        var motion = new Proxy(function () {}, { get: function (_, key) { return 'motion.' + key } });
        plain.r = 4;
        console.log('proxy', p.a, p.div, f(1), plain.q, plain.r, 'q' in plain, Object.keys(plain).join(''), new c().z, typeof f, motion.div, seen.join());
    )", &err);
    CHECK(has(o, "proxy 1 made-div 20 2 4 true qr 3 function motion.div a,div"), ("Proxy: " + o + err).c_str());
    o = run_js("", R"(
        var rs = new ReadableStream({ start: function (c) { c.enqueue('a'); setTimeout(function () { c.enqueue('b'); c.close(); }, 0); } });
        var r = rs.getReader(), got = [];
        (function step() { r.read().then(function (x) { if (x.done) { var ac = new AbortController(); ac.abort();
            console.log('stream', got.join(''), ac.signal.aborted, structuredClone({ m: new Map([[1, 2]]) }).m.get(1), typeof Symbol.prototype); return; } got.push(x.value); step(); }); })();
    )", &err);
    CHECK(has(o, "stream ab true 2 object"), ("ReadableStream, AbortController, structuredClone: " + o + err).c_str());
    o = run_js("", R"(
        var slow = new Promise(function (ok) { setTimeout(function () { ok('s') }, 5) }), bad = Promise.reject('x');
        Promise.all([1, slow, Promise.resolve(3)]).then(function (r) {
            return Promise.allSettled([slow, bad]).then(function (s) {
                return Promise.race([slow, new Promise(function () {})]).then(function (w) {
                    return Promise.any([bad, slow]).then(function (y) {
                        return Promise.any([bad]).catch(function (e) { console.log('combine', r.join(''), s[0].status + s[1].reason, w, y, e.errors.length) });
                    });
                });
            });
        });
    )", &err);
    CHECK(has(o, "combine 1s3 fulfilledx s s 1"), ("Promise.all, allSettled, race, any: " + o + err).c_str());
    o = run_js("<canvas id=c></canvas><p id=p title=t>x</p>", R"(
        var c = document.getElementById('c'), g = c.getContext('2d'), p = document.getElementById('p');
        p.removeAttributeNode(p.getAttributeNode('title'));
        console.log('canvas', typeof g.fillRect, g.measureText('abc').width > 0, c.getContext('webgl'), p.hasAttribute('title'), c.toDataURL().slice(0, 5));
    )", &err);
    CHECK(has(o, "canvas function true null false data:"), ("canvas and attribute nodes: " + o + err).c_str());
    o = run_js("<p id=p a=1 b=2 c=3>x</p>", R"(
        var p = document.getElementById('p'), t = p.attributes, n = 0;
        var before = t.length, names = Array.from(t).map(function (a) { return a.name }).join('');
        for (; t.length && n < 10; n++) p.removeAttributeNode(t[0]);
        console.log('live', before, names, t.length, n, p.attributes === t);
    )", &err);
    CHECK(has(o, "live 4 idabc 0 4 true"), ("live attributes: " + o + err).c_str());
    o = run_js("", "var e = new TypeError('bad'), o = {}; Error.captureStackTrace(o); console.log('stack', e.stack.trim().split('\\n')[0], typeof o.stack, Object.keys(e).length, JSON.stringify(e));", &err);
    CHECK(has(o, "stack TypeError: bad string 0 {}"), ("Error.stack: " + o + err).c_str());
    o = run_js("", "var s = Symbol('k'), f = Symbol.for('react.element'); console.log('sym', typeof s, typeof Symbol.iterator, s.description, String(f), s.toString(), Symbol.keyFor(f), Object(s) instanceof Symbol, typeof f === 'string');", &err);
    CHECK(has(o, "sym symbol symbol k Symbol(react.element) Symbol(k) react.element true false"), ("symbols: " + o + err).c_str());
    o = run_js("<html><head><meta charset=utf-8><noscript><link rel=stylesheet href=x.css><meta http-equiv=refresh content=0></noscript><script>var q=1</script><link rel=icon href=i><noscript><img src=p.gif></noscript></head><body><p>x</p></body></html>",
               "console.log('noscript', Array.from(document.head.childNodes).map(function(n){return n.nodeName}).join(','), Array.from(document.body.childNodes).map(function(n){return n.nodeName}).join(','), document.head.querySelector('noscript').childNodes.length);", &err);
    CHECK(has(o, "noscript META,NOSCRIPT,SCRIPT,LINK,NOSCRIPT NOSCRIPT,P 2"), ("noscript in head: " + o + err).c_str());
    // what leaves a <noscript> of the head (text after a <br>) stays inside a <noscript> in the body: hidden with scripts
    o = run_js("<html><head><noscript><meta http-equiv=refresh content=0>Needs JS.<br><br>To find out more.</noscript><title>t</title></head><body><p>x</p></body></html>",
               "console.log('nsbody', document.body.firstChild.nodeName, document.body.firstChild.textContent, document.title);", &err);
    CHECK(has(o, "nsbody NOSCRIPT To find out more. t"), ("noscript text in head: " + o + err).c_str());
    // shadow DOM (Next.js route announcer): attachShadow gives a fragment kept as shadowRoot
    o = run_js("<p>x</p>", "var h=document.createElement('x-a'),r=h.attachShadow({mode:'open'});r.appendChild(document.createElement('div'));document.body.appendChild(h);"
               "console.log('shadow', h.shadowRoot===r, r.host===h, r.childNodes.length, document.createElement('b').shadowRoot);", &err);
    CHECK(has(o, "shadow true true 1 null"), ("attachShadow: " + o + err).c_str());
    // U+0000 is a real character in JS strings (random bytes through fromCharCode, then btoa)
    o = run_js("<p>x</p>", "var z=String.fromCharCode(0,65);console.log('nul', z.length, z.charCodeAt(0), btoa(z), atob('AEE=').charCodeAt(0), '\\0'.charCodeAt(0), '\\u0000'.length);", &err);
    CHECK(has(o, "nul 2 0 AEE= 0 0 1"), ("NUL char: " + o + err).c_str());
    // legacy RegExp.$1 (Detectizr on the Apple sign-in page)
    o = run_js("<p>x</p>", "var ok=/firefox\\/([\\d.]+)/.test('mozilla firefox/140.0 x');console.log('legacy', ok, RegExp.$1, RegExp.lastMatch, /(z)/.test('a'), RegExp.$1);", &err);
    CHECK(has(o, "legacy true 140.0 firefox/140.0 false 140.0"), ("RegExp.$1: " + o + err).c_str());
    // a string that starts with "@@" (Redux's "@@redux/INIT...") stays a string; symbols stay symbols
    o = run_js("<p>x</p>", "var t='@@redux/INIT'+'x',o={};o[t]=1;o[Symbol.iterator]=2;console.log('atat', typeof t, t.split('/')[0], Object.keys(o).join(), typeof Symbol.iterator, String(Symbol('d')), Symbol.for('k').description, Object.getOwnPropertySymbols(o).length);", &err);
    CHECK(has(o, "atat string @@redux @@redux/INITx symbol Symbol(d) k 1"), ("@@ strings: " + o + err).c_str());
    // Array.from and Object.fromEntries take any iterable (generators, iterators of the page)
    o = run_js("<p>x</p>", "function* g(){yield ['a',1];yield ['b',2];}var it={[Symbol.iterator]:function(){var i=0;return {next:function(){return i<2?{value:i++,done:false}:{done:true}}}}};"
               "console.log('iter', JSON.stringify(Object.fromEntries(g())), Array.from(it).join(), Array.from(g(), function(p){return p[0]}).join());", &err);
    CHECK(has(o, "iter {\"a\":1,\"b\":2} 0,1 a,b"), ("iterables: " + o + err).c_str());
    // DOMParser and document.implementation make documents of their own, outside the page (DOMPurify)
    o = run_js("<p id=p>x</p>", "var n=new DOMParser().parseFromString('<html><head><title>T</title></head><body><b id=q>hi</b><img src=x onerror=boom()></body></html>','text/html');"
               "var h=document.implementation.createHTMLDocument('');h.body.innerHTML='<i>z</i>';var x=document.implementation.createDocument('http://www.w3.org/1999/xhtml','template',null);"
               "console.log('parsed', n.nodeType, n.body.innerHTML.indexOf('<b id=\"q\">hi</b>')==0, n.getElementById('q').textContent, n.querySelector('title').textContent, n.documentElement.tagName,"
               "h.body.textContent, h===document, x.documentElement.tagName, document.body.innerHTML.indexOf('hi'), document.getElementById('q'), document.getElementById('p').id);", &err);
    CHECK(has(o, "parsed 9 true hi T HTML z false TEMPLATE -1 null p"), ("DOMParser: " + o + err).c_str());
    // CSSOM: insertRule on <style>.sheet ends up in the text of the element (so Véu draws it); setAttributeNS
    o = run_js("<p>x</p>", "var st=document.createElement('style');st.textContent='a{color:red}';document.head.appendChild(st);var sh=st.sheet;"
               "sh.insertRule('.b{color:blue}',0);sh.insertRule('.c{margin:0}',1);sh.deleteRule(0);var e=document.createElement('svg');e.setAttributeNS('http://www.w3.org/1999/xlink','xlink:href','#i');"
               "console.log('cssom', sh===st.sheet, sh.cssRules.length, st.textContent.replace(/\\n/g,'|'), document.styleSheets.length, document.createElement('div').sheet, e.getAttribute('xlink:href'), e.getAttributeNS('http://www.w3.org/1999/xlink','href'));", &err);
    CHECK(has(o, "cssom true 1 a{color:red}|.c{margin:0} 1 undefined #i #i"), ("CSSOM: " + o + err).c_str());
    // for...in on an array: its items and what the page added, not Array.prototype.push; hasOwnProperty of arrays
    o = run_js("<p>x</p>", "var g=[5,6];g.extra=1;Array.prototype.mine=function(){};var k=[];for(var e in g)k.push(e);delete Array.prototype.mine;var k2=[];for(var e in {a:1})k2.push(e);"
               "console.log('forin', k.join(), k2.join(), g.hasOwnProperty('push'), g.hasOwnProperty('1'), g.hasOwnProperty('2'), g.hasOwnProperty('length'), Object.hasOwn(g,'extra'));", &err);
    CHECK(has(o, "forin 0,1,extra,mine a false true false true true"), ("for...in on arrays: " + o + err).c_str());
}

// what the login pages of the Email needed (Outlook, the iCloud frame of Apple), one check each
static void test_js_logins() {
    std::string err, o;
    // a function called without an object: window in sloppy code, undefined in strict code (knockout: this.ko)
    o = run_js("", "var who = function () { return this === window }; var st = function () { 'use strict'; return this }; console.log('this', who(), st() === undefined);", &err);
    CHECK(has(o, "this true true"), ("sloppy this: " + o + err).c_str());
    o = run_js("", "var o = {a: 1, f: function () { return this.a }}; with (o) { a = 2; var r = f(); } console.log('with', o.a, r, typeof a);", &err);
    CHECK(has(o, "with 2 2 undefined"), ("with: " + o + err).c_str());
    o = run_js("", "var p = {k: 7}, o = {}; o.__proto__ = p; var q = Object.create(null); console.log('proto', o.k, Object.getPrototypeOf(o) === p, o.__proto__ === p, q.__proto__);", &err);
    CHECK(has(o, "proto 7 true true undefined"), ("__proto__: " + o + err).c_str());
    o = run_js("", "var a = []; Object.defineProperty(a, 0, {value: 'x', writable: true, enumerable: true, configurable: true}); console.log('defidx', a.length, a[0], [].concat(a).join());", &err);
    CHECK(has(o, "defidx 1 x x"), ("defineProperty on an index: " + o + err).c_str());
    o = run_js("", "var h = Array(3); h[1] = 5; var k = []; for (var i in h) k.push(i); var c = Array(2).concat([7]); console.log('holes', h.length, 0 in h, 1 in h, k.join(), c.length, c[2], c.hasOwnProperty(0), [, 1].length);", &err);
    CHECK(has(o, "holes 3 false true 1 3 7 false 2"), ("holes: " + o + err).c_str());
    // properties made not enumerable, and the old getters (core-js, Closure of Apple)
    o = run_js("", "Object.defineProperty(Object.prototype, 'zz', {value: 1, writable: true, configurable: true}); var k = []; for (var i in {a: 1}) k.push(i); delete Object.prototype.zz;"
               "var x = {}; Object.defineProperty(x, 'h', {value: 2}); x.__defineGetter__('g', function () { return 3 }); var c = Object.create({}, {n: {value: 4}, e: {value: 5, enumerable: true}});"
               "console.log('enum', k.join(), Object.keys(x).join(), x.h, x.g, typeof x.__lookupGetter__('g'), Object.keys(c).join(), c.n, JSON.stringify(c), x.propertyIsEnumerable('h'), ({a: 1}).propertyIsEnumerable('a'));", &err);
    CHECK(has(o, "enum a g 2 3 function e 4 {\"e\":5} false true"), ("not enumerable: " + o + err).c_str());
    // the methods of arrays work on array-likes (arguments, {length}), as in the browsers
    o = run_js("", "var al = {length: 2, 0: 'a', 1: 'b'}; function f() { return Array.prototype.slice.call(arguments, 1) } var pushed = {length: 0}; Array.prototype.push.call(pushed, 9);"
               "console.log('alike', Array.prototype.join.call(al, '-'), f(1, 2, 3).join(), Array.prototype.map.call(al, function (x) { return x + x }).join(), pushed.length, pushed[0]);"
               "try { Array.prototype.slice.call(null) } catch (e) { console.log('nullthis', e.name) }", &err);
    CHECK(has(o, "alike a-b 2,3 aa,bb 1 9") && has(o, "nullthis TypeError"), ("array-likes: " + o + err).c_str());
    o = run_js("", "console.log('exp', (123456).toExponential(2), (0.00015).toExponential(), (5).toExponential(0), [3, 1, 2].toSorted().join(), [1, 2].with(0, 9).join(), [1, 2, 3].findLast(function (x) { return x < 3 }));", &err);
    CHECK(has(o, "exp 1.23e+5 1.5e-4 5e+0 1,2,3 9,2 2"), ("toExponential and the new Array methods: " + o + err).c_str());
    // split of the standard (limit as ToUint32, empty matches): core-js replaces it otherwise, and breaks can.js
    o = run_js("", "console.log('split', JSON.stringify(' change'.split(/\\s+/g)), 'test'.split(/(?:)/, -1).length, JSON.stringify('abbc'.split(/(b)*/)), JSON.stringify('a1b2'.split(/(\\d)/, 3)), ''.split(/.?/).length, 'ab'.split(/(?:ab)*/).length);", &err);
    CHECK(has(o, "split [\"\",\"change\"] 4 [\"a\",\"b\",\"c\"] [\"a\",\"1\",\"b\"] 0 2"), ("split: " + o + err).c_str());
    // the parts of a link, comparing nodes, the value of a button, no animations to wait for
    o = run_js("<a id=a href='https://x.example.com:8080/p/q?s=1#h'>l</a><div id=d><i id=i></i></div><input id=b type=button>", R"(
        var a = document.getElementById('a'), d = document.getElementById('d'), i = document.getElementById('i'), b = document.getElementById('b');
        b.value = 'Next';
        console.log('parts', a.protocol, a.host, a.hostname, a.port, a.pathname, a.search, a.hash, a.origin,
                    d.compareDocumentPosition(i) & Node.DOCUMENT_POSITION_CONTAINED_BY ? 'in' : 'out', b.getAttribute('value'),
                    typeof d.style.animationName, typeof d.style.transition, typeof d.style.color);
    )", &err);
    CHECK(has(o, "parts https: x.example.com:8080 x.example.com 8080 /p/q ?s=1 #h https://x.example.com:8080 in Next undefined undefined string"), ("links, nodes, buttons: " + o + err).c_str());
    // MutationObserver: what changes in the page, after the script
    o = run_js("<div id=r></div>", R"(
        var seen = [], r = document.getElementById('r');
        var mo = new MutationObserver(function (list) { list.forEach(function (m) { seen.push(m.type + ':' + (m.attributeName || m.addedNodes.length)) }) });
        mo.observe(r, {childList: true, attributes: true, subtree: true});
        r.appendChild(document.createElement('p')); r.setAttribute('data-x', '1');
        console.log('mo now', seen.length);
        setTimeout(function () { console.log('mo later', seen.join()); mo.disconnect(); r.appendChild(document.createElement('b')); setTimeout(function () { console.log('mo off', seen.length) }, 0) }, 0);
    )", &err);
    CHECK(has(o, "mo now 0") && has(o, "mo later childList:1,attributes:data-x") && has(o, "mo off 2"), ("MutationObserver: " + o + err).c_str());
    // postMessage to the window itself, and MessageChannel
    o = run_js("", R"(
        window.addEventListener('message', function (e) { console.log('msg', JSON.stringify(e.data), e.origin, e.source === window) });
        window.postMessage({k: [1, 2]}, '*');
        var ch = new MessageChannel(); ch.port2.onmessage = function (e) { console.log('port', e.data) }; ch.port1.postMessage('oi');
        console.log('sync first');
    )", &err);
    CHECK(has(o, "sync first\n") && has(o, "msg {\"k\":[1,2]} https://example.com true") && has(o, "port oi"), ("postMessage: " + o + err).c_str());
    // the fragment changes the address without loading, then hashchange; pushState changes it too
    o = run_js("", R"(
        window.addEventListener('hashchange', function (e) { console.log('hc', location.hash, e.newURL.slice(-3)) });
        location.hash = '!signin'; console.log('hash', location.hash);
        history.pushState({}, '', '/a/b?x=1'); console.log('push', location.pathname, location.search);
    )", &err);
    CHECK(has(o, "hash #!signin") && has(o, "push /a/b ?x=1") && has(o, "hc  "), ("location.hash and pushState: " + o + err).c_str());
    // the symbols of an object go with Object.assign, {...o} and defineProperties (Fluent UI keeps the element
    // of a slot under a symbol: without it login.live.com is React error #130)
    o = run_js("", "var s = Symbol.for('fui.slotElementType'), a = {x: 1}; a[s] = 'div'; var d = Object.defineProperties({}, Object.getOwnPropertyDescriptors(a));"
               "console.log('syms', Object.assign({}, a)[s], ({...a})[s], d[s], d.x, ({...a}).hasOwnProperty(s));", &err);
    CHECK(has(o, "syms div div div 1 true"), ("symbols copied: " + o + err).c_str());
    o = run_js("", "console.log('ready', document.readyState);", &err);
    CHECK(has(o, "ready complete"), ("readyState after the load: " + o + err).c_str());
}

static void test_fuzz() {
    std::mt19937 rng(12345);
    const char *seeds[] = {"<html><body><table><tr><td><p>a<b>b<i>c</table><form><input><select><option>x</select></form>",
                           "<div style=\"width:50%;margin:-5px;padding:1e9px;font-size:-3px\"><span>x</span><img width=99999 height=99999></div>",
                           "<ul><li><ol><li><dl><dt>a<dd>b</dl></ol></ul><pre>\t\tcode</pre><svg><foo/></svg>&#0;&#xD800;&bogus;"};
    std::string alphabet = "<>/=\"' abcdeiptrlmhsvx&#;:{}()[]-.0123456789\n\t%!";
    for (int round = 0; round < 300; round++) {
        std::string s = seeds[round % 3];
        for (int k = 0; k < 20; k++) {
            size_t at = rng() % (s.size() + 1);
            if (rng() % 2) s.insert(at, 1, alphabet[rng() % alphabet.size()]);
            else if (!s.empty()) s.erase(at % s.size(), 1);
        }
        auto d = parse_html(s);
        std::vector<Sheet> sh;
        MediaEnv env;
        sh.push_back(parse_css(s, env));
        std::vector<const Sheet *> sp{&sh[0]};
        apply_styles(*d, sp, env);
        LayoutConfig c;
        layout(*d, c);
        dump_text(*d, 40);
        Image im;
        decode_image(s, im);
    }
    // random bytes behind real image headers
    const char *heads[] = {"\x89PNG\r\n\x1a\n", "\xff\xd8\xff", "GIF89a"};
    for (int round = 0; round < 300; round++) {
        std::string s = heads[round % 3];
        size_t n = rng() % 400;
        for (size_t k = 0; k < n; k++) s += (char)(rng() & 0xff);
        Image im;
        decode_image(s, im);
    }
    // scripts made of random tokens
    const char *tokens[] = {"var", "x", "=", "(", ")", "{", "}", "[", "]", ";", "1", "'s'", "+", "function", "f", "return", "if", "for", "while",
                            "=>", ",", ".", "new", "class", "a", "?.", "...", "`t${", "}`", "/re/g", "try", "catch", "throw", "null", "this"};
    js::Limits lim;
    lim.steps = 100000;
    for (int round = 0; round < 300; round++) {
        std::string code;
        for (int k = 0; k < 40; k++) code += std::string(tokens[rng() % (sizeof tokens / sizeof *tokens)]) + " ";
        run_js("<p>x</p>", code, nullptr, lim);
    }
    CHECK(true, "fuzzing ended without crashing");
}

int main(int argc, char **argv) {
    on_crash();
    stage = "html";
    test_html();
    stage = "css and layout";
    test_css_layout();
    test_layout_positioned();
    stage = "images";
    if (argc > 1) test_images(argv[1]);
    if (argc > 2) test_webp(argv[2]);
    stage = "svg and backgrounds";
    test_svg_and_backgrounds();
    stage = "urls and cookies";
    test_urls_cookies();
    stage = "http";
    test_http();
    test_js();
    test_js_sites();
    test_js_logins();
    stage = "fuzz";
    test_fuzz();
    printf("web: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
