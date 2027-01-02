// Véu: block and inline layout, lists, tables, form fields and images.
// Simplifications made on purpose for a phone screen: nothing is wider than the screen (widths are clamped
// and long words break), floats follow the normal flow, and flex or grid containers stack their items.
// position: absolute and fixed leave the flow: each one is placed once its containing block (the nearest
// positioned ancestor, an inline-block, or the page for fixed) has its size, by its top/right/bottom/left or where
// it would have been; z-index below 0 goes under the content. relative moves the box and keeps its room;
// transform only translates. opacity 0 draws nothing and keeps the room and the taps.
#include "layout.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <unordered_map>
#include <unordered_set>

namespace web {

// ---------------- metrics ----------------

Metrics::Metrics() {
    // estimates close to Roboto, Noto Serif and Droid Sans Mono, until the screen sends the real ones
    static const char *narrow = "il.,:;'|!`", *thin = "fjtrI ()[]{}\"-", *wide = "mwMW@%", *caps = "ABCDEFGHJKLNOPQRSTUVXYZ&#";
    for (uint32_t cp = FIRST; cp <= LAST; cp++) {
        float s;
        char c = cp < 128 ? (char)cp : 0;
        if (c && strchr(narrow, c)) s = 24;
        else if (c && strchr(thin, c)) s = 33;
        else if (c && strchr(wide, c)) s = 84;
        else if (c && strchr(caps, c)) s = 64;
        else if (c >= '0' && c <= '9') s = 56;
        else if (c) s = 54;
        else s = 56;  // accented letters and others
        if (cp == ' ') s = 25;
        for (int b = 0; b < 2; b++) {
            w[(int)Family::Sans][b][cp - FIRST] = s * (b ? 1.06f : 1);
            w[(int)Family::Serif][b][cp - FIRST] = s * (b ? 1.08f : 1.02f);
            w[(int)Family::Mono][b][cp - FIRST] = 60;
        }
    }
}

float Metrics::width(uint32_t cp, Family f, bool bold, float size) const {
    if (cp >= FIRST && cp <= LAST) return w[(int)f][bold][cp - FIRST] * size / 100;
    if (cp == '\t') return w[(int)f][bold][0] * 8 * size / 100;
    if (cp < FIRST) return 0;
    if (cp >= 0x0300 && cp < 0x0370) return 0;  // combining marks
    if (cp == 0x200B || cp == 0x200C || cp == 0x200D || cp == 0xFEFF || cp == 0xAD) return 0;
    if ((cp >= 0x1100 && cp <= 0x115F) || (cp >= 0x2E80 && cp <= 0xA4CF) || (cp >= 0xAC00 && cp <= 0xD7A3) || (cp >= 0xF900 && cp <= 0xFAFF) ||
        (cp >= 0xFE30 && cp <= 0xFE4F) || (cp >= 0xFF00 && cp <= 0xFF60) || (cp >= 0x1F300 && cp <= 0x1FAFF))
        return size;  // CJK and emoji: one em
    return (f == Family::Mono ? 60 : 56) * size / 100;
}

float Metrics::width(const std::string &s, Family f, bool bold, float size) const {
    float t = 0;
    for (size_t i = 0; i < s.size();) {
        unsigned char c = (unsigned char)s[i];
        if (c >= 0x20 && c < 0x80) {
            t += w[(int)f][bold][c - FIRST];
            i++;
            continue;
        }
        uint32_t cp = next_utf8(s, i);
        t += width(cp, f, bold, 100);
    }
    return t * size / 100;
}

bool Metrics::load(const std::string &text) {
    size_t pos = 0;
    int sets = 0;
    while (pos < text.size()) {
        size_t e = text.find('\n', pos);
        std::string line = text.substr(pos, e == std::string::npos ? std::string::npos : e - pos);
        pos = e == std::string::npos ? text.size() : e + 1;
        auto f = split_ws(line);
        if (f.size() != 2 + (LAST - FIRST + 1)) continue;
        int fam = atoi(f[0].c_str()), bold = atoi(f[1].c_str());
        if (fam < 0 || fam > 2 || bold < 0 || bold > 1) continue;
        for (uint32_t k = 0; k <= LAST - FIRST; k++) {
            float v = (float)atof(f[k + 2].c_str());
            if (v >= 0 && v < 400) w[fam][bold][k] = v;
        }
        sets++;
    }
    if (sets) measured = true;
    return sets > 0;
}

// ---------------- helpers ----------------

// the checkbox (or radio) of the <label> around n, when it is checked and not shown itself
static bool hidden_check_on(const Node *n) {
    const Node *label = n->parent;
    for (int k = 0; label && k < 3 && !label->is("label"); k++) label = label->parent;
    if (!label || !label->is("label")) return false;
    const Node *box = nullptr;
    std::function<void(const Node *)> find = [&](const Node *x) {
        for (const Node *c : x->kids) {
            if (box) return;
            if (c->is("input")) {
                std::string t;
                for (char ch : c->get("type")) t += (char)tolower((unsigned char)ch);
                if (t == "checkbox" || t == "radio") box = c;
            } else find(c);
        }
    };
    find(label);
    if (!box || !box->checked) return false;
    return !box->style || box->style->display == Display::None || box->style->hidden;
}

bool is_atomic(const Node *n) {
    if (n->type != NodeType::Element) return false;
    static const char *tags[] = {"img", "svg", "input", "select", "textarea", "button", "iframe", "video", "audio", "embed", "object", "canvas", "meter", "progress", "frame"};
    for (auto t : tags)
        if (n->tag == t) return true;
    return n->style && n->style->display == Display::InlineBlock;
}

std::string apply_transform(const std::string &s, Transform t) {
    if (t == Transform::None) return s;
    std::string o;
    bool start = true;
    for (size_t i = 0; i < s.size();) {
        size_t a = i;
        uint32_t cp = next_utf8(s, i);
        bool up = t == Transform::Upper || (t == Transform::Capitalize && start);
        bool letter = (cp >= 'a' && cp <= 'z') || (cp >= 'A' && cp <= 'Z') || (cp >= 0xC0 && cp <= 0x24F);
        if (up) {
            if (cp >= 'a' && cp <= 'z') cp -= 32;
            else if ((cp >= 0xE0 && cp <= 0xFE && cp != 0xF7)) cp -= 32;
        } else if (t == Transform::Lower) {
            if (cp >= 'A' && cp <= 'Z') cp += 32;
            else if (cp >= 0xC0 && cp <= 0xDE && cp != 0xD7) cp += 32;
        }
        if (t == Transform::Capitalize) start = !letter && !(cp >= '0' && cp <= '9') && cp != '\'';
        (void)a;
        append_utf8(o, cp);
    }
    return o;
}

static std::string roman(int n, bool upper) {
    if (n <= 0 || n >= 4000) return std::to_string(n);
    static const int v[] = {1000, 900, 500, 400, 100, 90, 50, 40, 10, 9, 5, 4, 1};
    static const char *s[] = {"m", "cm", "d", "cd", "c", "xc", "l", "xl", "x", "ix", "v", "iv", "i"};
    std::string r;
    for (int i = 0; i < 13; i++)
        while (n >= v[i]) {
            r += s[i];
            n -= v[i];
        }
    if (upper)
        for (char &c : r) c = (char)toupper(c);
    return r;
}

std::string list_marker(ListStyle ls, int index) {
    switch (ls) {
        case ListStyle::Disc: return "\xE2\x80\xA2";      // •
        case ListStyle::Circle: return "\xE2\x97\xA6";    // ◦
        case ListStyle::Square: return "\xE2\x96\xAA";    // ▪
        case ListStyle::Decimal: return std::to_string(index) + ".";
        case ListStyle::LowerAlpha:
        case ListStyle::UpperAlpha: {
            std::string r;
            int n = std::max(1, index);
            while (n > 0) {
                n--;
                r.insert(r.begin(), (char)((ls == ListStyle::LowerAlpha ? 'a' : 'A') + n % 26));
                n /= 26;
            }
            return r + ".";
        }
        case ListStyle::LowerRoman: return roman(index, false) + ".";
        case ListStyle::UpperRoman: return roman(index, true) + ".";
        case ListStyle::None: return "";
    }
    return "";
}

namespace {

bool clickable(const Node *n) {
    if (n->type != NodeType::Element) return false;
    return (n->tag == "a" && n->has("href")) || n->tag == "button" || n->tag == "label" || n->tag == "summary" || n->tag == "area";
}

struct BoxOut {
    float h = 0;
    int bg = -1;
    int border[4] = {-1, -1, -1, -1};
};

struct Piece {
    enum K : uint8_t { Word, Space, Break, Atomic, Anchor } k = Word;  // Anchor: where an absolute would have been
    std::string text;
    const ComputedStyle *st = nullptr;
    Node *link = nullptr, *deco = nullptr;
    float w = 0;
    // atomic: what it drew at the origin
    float aw = 0, ah = 0, mt = 0, mb = 0, ml = 0, mr = 0;
    std::vector<Op> ops;
    std::vector<Hit> hits;
    Node *node = nullptr;
};

class Engine {
public:
    Engine(Document &d, const LayoutConfig &c, LayoutResult &r) : doc(d), cfg(c), res(r), m(*c.metrics) {
        out = &res.ops;
        hits = &res.hits;
    }

    void run() {
        Node *html = doc.html();
        if (!html || !html->style) return;
        float vw = cfg.width;
        // the background of body covers the page, like browsers do
        Node *body = doc.body();
        uint32_t bg = html->style->background;
        if (!(bg >> 24) && body && body->style) bg = body->style->background;
        int bgi = -1;
        if (bg >> 24) {
            bgi = (int)out->size();
            Op o;
            o.kind = Op::Rect;
            o.w = vw;
            o.color = bg;
            out->push_back(o);
        }
        // the absolutes and fixed ones allowed out of the flow (the first MAX_ABSOLUTE: the rest stays in it)
        std::function<void(Node *)> find = [&](Node *n) {
            for (Node *k : n->kids) {
                if (k->type != NodeType::Element || !k->style || k->style->display == Display::None) continue;
                Position ps = k->style->position;
                if ((ps == Position::Absolute || ps == Position::Fixed) && !k->is("body") && abs_ok.size() < MAX_ABSOLUTE) abs_ok.insert(k);
                find(k);
            }
        };
        find(html);
        frames_abs.emplace_back();
        size_t under = out->size(), under_hits = hits->size();
        float h = block_child(html, 0, 0, vw);
        res.height = std::max(h, 1.f);
        res.width = vw;
        std::vector<Pending> page = std::move(frames_abs.back());
        frames_abs.pop_back();
        if (!page.empty()) {
            place_abs(page, 0, 0, vw, std::max(res.height, cfg.height), under, under_hits);
            // a page made of absolutes (Microsoft's login) is as tall as what they draw
            float bottom = res.height;
            for (const Op &o : *out) bottom = std::max(bottom, o.kind == Op::Text ? o.y + o.size * 0.3f : o.y + o.h);
            res.height = std::min(std::max(res.height, bottom), 200000.f);
        }
        if (bgi >= 0) (*out)[(size_t)bgi].h = res.height;
    }

private:
    Document &doc;
    const LayoutConfig &cfg;
    LayoutResult &res;
    const Metrics &m;
    std::vector<Op> *out;
    std::vector<Hit> *hits;
    std::unordered_map<const Node *, bool> block_memo;
    int depth = 0, measuring = 0;
    static const size_t MAX_ABSOLUTE = 2000;
    std::unordered_set<const Node *> abs_ok;  // out of the flow
    struct Pending {
        Node *n;
        float sx, sy;  // where it would have been in the flow (its static position)
    };
    // the absolutes waiting for their containing block, one list per containing block being laid out
    std::vector<std::vector<Pending>> frames_abs;

    bool out_of_flow(const Node *n) const { return !abs_ok.empty() && abs_ok.count(n); }

    void defer(Node *n, float sx, float sy) {
        if (measuring || frames_abs.empty()) return;
        if (n->style->position == Position::Fixed) frames_abs.front().push_back(Pending{n, sx, sy});
        else frames_abs.back().push_back(Pending{n, sx, sy});
    }

    // lays out and places the absolutes of a containing block whose padding box is (cx, cy, cw, ch); those with a
    // negative z-index go in at under (ops) and under_hits, under the content
    // overflowed: the content of the block took more than the room it kept (its min-height) for what it pins at the
    // bottom; those then go under it, not over it (the text here is a little taller than in the browsers)
    size_t place_abs(std::vector<Pending> &list, float cx, float cy, float cw, float ch, size_t under, size_t under_hits, bool overflowed = false) {
        size_t went_under = 0;
        for (auto &pd : list) {
            if (full()) break;
            Node *n = pd.n;
            const ComputedStyle &s = *n->style;
            bool hl = !s.inset[3].autom, hr = !s.inset[1].autom, ht = !s.inset[0].autom, hb = !s.inset[2].autom;
            float L = s.inset[3].of(cw), R = s.inset[1].of(cw), T = s.inset[0].of(ch), B = s.inset[2].of(ch);
            float ml = s.margin[3].of(cw), mr = s.margin[1].of(cw), mt = s.margin[0].of(cw), mb = s.margin[2].of(cw);
            float vw = cfg.width;
            float w;
            if (!s.width.autom) {
                w = s.width.of(cw);
                float pads = std::max(0.f, s.padding[1].of(cw)) + std::max(0.f, s.padding[3].of(cw)) + (s.border_on[1] ? s.border[1] : 0) + (s.border_on[3] ? s.border[3] : 0);
                if (w + 0.5f < pads + 1 && w > 0) w += pads;
            } else if (hl && hr) w = cw - L - R - ml - mr;
            else {
                float a, b;
                intrinsic(n, a, b);
                a = std::max(0.f, a - std::max(0.f, ml) - std::max(0.f, mr));
                b = std::max(0.f, b - std::max(0.f, ml) - std::max(0.f, mr));
                float avail = std::max(a, cw - (hl ? L : 0) - (hr ? R : 0));
                w = std::min(std::max(a, std::min(avail, b)), std::max(avail, 1.f));
            }
            if (!s.max_width.autom) w = std::min(w, s.max_width.of(cw));
            if (!s.min_width.autom) w = std::max(w, s.min_width.of(cw));
            w = std::max(0.f, std::min(w, vw));
            std::vector<Op> mine;
            std::vector<Hit> my_hits;
            float h;
            if (is_atomic(n) && !n->is("button") && s.display != Display::InlineBlock) {
                // a picture, field or frame: drawn as on a line, in the width it gets
                Piece p;
                atomic(n, hl && hr ? w + std::max(0.f, ml) + std::max(0.f, mr) : cw, p);
                w = p.aw;
                h = p.ah;
                mine = std::move(p.ops);
                my_hits = std::move(p.hits);
            } else {
                std::vector<Op> *saved_out = out;
                std::vector<Hit> *saved_hits = hits;
                out = &mine;
                hits = &my_hits;
                BoxOut bo = box(n, 0, 0, w, w);
                h = bo.h;
                if (!s.height.autom && s.height.pct > 0) h = std::max(h, s.height.of(ch));
                else if (s.height.autom && ht && hb) h = std::max(h, ch - T - B - mt - mb);
                if (h != bo.h) stretch(bo, 0, h);
                out = saved_out;
                hits = saved_hits;
                if (n->is("button")) my_hits.push_back(Hit{0, 0, w, h, n});
            }
            float x = hl ? cx + L + ml : hr ? cx + cw - R - mr - w : pd.sx + ml;
            float y = ht ? cy + T + mt : hb ? cy + ch - B - mb - h : pd.sy + mt;
            if (overflowed && hb && !ht) y = std::max(y, pd.sy + mt);
            // both sides given and auto margins: in the middle of them (left: 0; right: 0; margin: auto)
            if (hl && hr && s.margin[3].autom && s.margin[1].autom) x = cx + L + std::max(0.f, (cw - L - R - w) / 2);
            if (ht && hb && s.margin[0].autom && s.margin[2].autom) y = cy + T + std::max(0.f, (ch - T - B - h) / 2);
            x += s.shift[0].of(w);
            y += s.shift[1].of(h);
            if (x + w > vw) x = vw - w;  // nothing goes off the page
            if (x < 0) x = 0;
            for (Op &o : mine) o.x += x, o.y += y;
            for (Hit &hh : my_hits) hh.x += x, hh.y += y;
            if (s.z < 0) {
                size_t at = std::min(under, out->size()), hat = std::min(under_hits, hits->size());
                out->insert(out->begin() + (long)at, mine.begin(), mine.end());
                hits->insert(hits->begin() + (long)hat, my_hits.begin(), my_hits.end());
                under = at + mine.size();
                under_hits = hat + my_hits.size();
                went_under += mine.size();
            } else {
                out->insert(out->end(), mine.begin(), mine.end());
                hits->insert(hits->end(), my_hits.begin(), my_hits.end());
            }
        }
        return went_under;
    }

    bool full() {
        if (res.ops.size() + out->size() > 400000) res.truncated = true;
        return res.truncated;
    }

    static float fs_of(const Node *n) { return n && n->style ? n->style->font_size : 16; }

    bool displayed(const Node *n) const { return n->type == NodeType::Text || (n->type == NodeType::Element && n->style && n->style->display != Display::None); }

    bool block_level(const Node *n) {
        if (n->type != NodeType::Element || !n->style) return false;
        Display d = n->style->display;
        if (d == Display::None || d == Display::InlineBlock) return false;
        if (d != Display::Inline) return true;
        if (is_atomic(n)) return false;
        auto it = block_memo.find(n);
        if (it != block_memo.end()) return it->second;
        bool b = false;
        for (Node *k : n->kids)
            if (!out_of_flow(k) && block_level(k)) {
                b = true;
                break;
            }
        block_memo[n] = b;
        return b;
    }

    // ---------- block flow ----------

    // lays out the block-level element at its margin top; returns the height of its margin box
    float block_child(Node *n, float x, float y, float cbw) {
        const ComputedStyle &s = *n->style;
        float mt = s.margin[0].of(cbw), mb = s.margin[2].of(cbw);
        BoxOut b = box(n, x, y + mt, cbw, -1);
        return mt + b.h + mb;
    }

    float flow(Node *n, float cx, float cy, float cw) {
        float cursor = cy, prev_mb = 0;
        std::vector<Node *> run, below;  // below: block absolutes met among text, placed under its lines
        bool first = true;
        auto flush = [&]() {
            if (run.empty()) return;
            float h = inline_run(run, n, cx, cursor + prev_mb, cw);
            if (h > 0) {
                cursor += prev_mb + h;
                prev_mb = 0;
                first = false;
            }
            run.clear();
            for (Node *b : below) defer(b, cx, cursor);
            below.clear();
        };
        for (Node *k : n->kids) {
            if (full()) break;
            if (!displayed(k)) continue;
            if (out_of_flow(k)) {
                Display d = k->style->display;
                bool inline_box = d == Display::Inline || d == Display::InlineBlock;
                if (!run.empty() && inline_box) run.push_back(k);  // among text: where it would have been on its line
                else if (!run.empty()) below.push_back(k);         // a block: under the lines, which it does not break
                else defer(k, cx, cursor + (first ? 0 : prev_mb));
                continue;
            }
            if (!block_level(k)) {
                run.push_back(k);
                continue;
            }
            flush();
            if (is_atomic(k) && k->tag != "button" && k->style->display != Display::Table) {
                // a field, picture or drawing made a block: itself, alone on its line (centered by auto margins)
                float ox = 0, w2 = cw;
                if (k->style->margin[3].autom && k->style->margin[1].autom) {
                    Piece p;
                    measuring++;
                    atomic(k, cw, p);
                    measuring--;
                    if (p.aw > 0 && p.aw < cw) ox = (cw - p.aw) / 2, w2 = p.aw;
                }
                run.push_back(k);
                float h = inline_run(run, n, cx + ox, cursor + prev_mb, w2);
                run.clear();
                if (h > 0) {
                    cursor += prev_mb + h;
                    prev_mb = 0;
                    first = false;
                }
                continue;
            }
            const ComputedStyle &s = *k->style;
            float mt = s.margin[0].of(cw), mb = s.margin[2].of(cw);
            float gap = first ? mt : (mt >= 0 && prev_mb >= 0 ? std::max(mt, prev_mb) : mt + prev_mb);
            if (s.display == Display::TableColumn) continue;
            BoxOut b = box(k, cx, cursor + gap, cw, -1);
            cursor += gap + b.h;
            prev_mb = mb;
            first = false;
        }
        flush();
        return cursor + prev_mb - cy;
    }

    void rect(float x, float y, float w, float h, uint32_t color) {
        Op o;
        o.kind = Op::Rect;
        o.x = x, o.y = y, o.w = w, o.h = h;
        o.color = color;
        out->push_back(o);
    }

    // force_w >= 0: border-box width decided by the table
    BoxOut box(Node *n, float x, float y, float cbw, float force_w) {
        BoxOut r;
        const ComputedStyle &s = *n->style;
        if (++depth > (int)MAX_DEPTH) {
            depth--;
            return r;
        }
        float ml = s.margin[3].of(cbw), mr = s.margin[1].of(cbw);
        float bl = s.border_on[3] ? s.border[3] : 0, br = s.border_on[1] ? s.border[1] : 0, bt = s.border_on[0] ? s.border[0] : 0,
              bb = s.border_on[2] ? s.border[2] : 0;
        float pl = std::max(0.f, s.padding[3].of(cbw)), pr = std::max(0.f, s.padding[1].of(cbw)), pt = std::max(0.f, s.padding[0].of(cbw)),
              pb = std::max(0.f, s.padding[2].of(cbw));
        float avail = std::max(0.f, cbw - std::max(0.f, ml) - std::max(0.f, mr));
        float w;
        if (force_w >= 0) {
            w = force_w;
            ml = 0;
        } else {
            w = s.width.autom ? avail : s.width.of(cbw);
            if (!s.width.autom && w + 0.5f < pl + pr + bl + br + 1 && w > 0) w = pl + pr + bl + br + w;  // content-box width smaller than the padding
            if (!s.max_width.autom) w = std::min(w, s.max_width.of(cbw));
            if (!s.min_width.autom) w = std::max(w, s.min_width.of(cbw));
            if (s.display == Display::Table && s.width.autom) w = avail;  // decided by the table itself
            w = std::max(std::min(w, avail), std::min(avail, bl + br + pl + pr));
            if (w < avail - 0.5f) {
                bool la = s.margin[3].autom, ra = s.margin[1].autom;
                bool center = (la && ra) || (n->parent && n->parent->style && n->parent->style->center_block);
                if (center) ml = (cbw - w) / 2;
                else if (la && !ra) ml = cbw - w - std::max(0.f, mr);
            }
            if (ml < 0 && x + ml < 0) ml = -x;  // nothing goes off the left of the page
        }
        float bx = x + ml;
        // a containing block of absolutes: they wait for its size
        bool holds = s.position != Position::Static;
        size_t o0 = out->size(), h0 = hits->size();
        if (holds) frames_abs.emplace_back();
        if (s.display == Display::Table) {
            r = table(n, bx, y, w, force_w >= 0 || !s.width.autom);
            if (holds) close_block(r, n, bx, y, w, o0, h0, o0 + (r.bg >= 0 ? 1 : 0), h0);
            depth--;
            return r;
        }
        bool drawn = !s.hidden && !s.invisible;
        bool paint = drawn && ((s.background >> 24) || bt + bb + bl + br > 0);
        if (paint && (s.background >> 24)) {
            r.bg = (int)out->size();
            rect(bx, y, w, 0, s.background);
        }
        int bgimg = -1;  // the picture of the background, over its color, once the height is known
        if (drawn && !s.bg_image.empty() && cfg.background && !measuring) {
            bgimg = (int)out->size();
            Op o;
            o.kind = Op::Image;
            out->push_back(o);
        }
        float cx = bx + bl + pl, cw = std::max(0.f, w - bl - br - pl - pr), cy = y + bt + pt;
        size_t content_at = out->size(), content_hits = hits->size();
        float content;
        if (s.display == Display::TableRow || s.display == Display::TableGroup) content = flow(n, cx, cy, cw);
        else content = flow(n, cx, cy, cw);
        if (s.display == Display::ListItem && s.list != ListStyle::None && drawn) marker(n, cx, cy);
        float h = bt + pt + content + pb + bb;
        if (!s.height.autom && s.height.pct == 0) h = std::max(h, s.height.px);
        if (!s.min_height.autom && s.min_height.pct == 0) h = std::max(h, s.min_height.px);
        if (n->tag == "hr" && h < 1 && bt == 0) h = 0;
        if (s.center_items && !s.height.autom && s.height.pct == 0) {  // align-items: center in a fixed height
            float dy = (h - bt - pt - pb - bb - content) / 2;
            if (dy > 0.5f) {
                for (size_t i = content_at; i < out->size(); i++) (*out)[i].y += dy;
                for (size_t i = content_hits; i < hits->size(); i++) (*hits)[i].y += dy;
            }
        }
        r.h = h;
        if (bgimg >= 0) {
            float iw = std::max(0.f, w - bl - br), ih = std::max(0.f, h - bt - bb);
            ImageInfo ii = iw >= 1 && ih >= 1 ? cfg.background(n, iw, ih) : ImageInfo();
            Op &o = (*out)[(size_t)bgimg];
            o.x = bx + bl, o.y = y + bt, o.w = iw, o.h = ih;
            o.id = ii.loaded ? ii.id : -1;
        }
        if (r.bg >= 0) {
            Op &bg = (*out)[(size_t)r.bg];
            bg.h = h;
            float side = std::min(w, h);
            bg.radius = std::min(side / 2, s.radius.pct > 0 ? side * s.radius.pct / 100 : s.radius.px);
        }
        if (drawn) {
            float sides[4][4] = {{bx, y, w, bt}, {bx + w - br, y, br, h}, {bx, y + h - bb, w, bb}, {bx, y, bl, h}};
            for (int k = 0; k < 4; k++) {
                float bw = k % 2 ? sides[k][2] : sides[k][3];
                if (!s.border_on[k] || bw <= 0 || !(s.border_color[k] >> 24)) continue;
                r.border[k] = (int)out->size();
                rect(sides[k][0], sides[k][1], sides[k][2], sides[k][3], s.border_color[k]);
            }
        }
        if (holds) close_block(r, n, bx, y, w, o0, h0, content_at, content_hits);
        depth--;
        return r;
    }

    // the end of a positioned box: its absolutes are placed in its padding box, then a relative one moves
    void close_block(BoxOut &r, Node *n, float bx, float y, float w, size_t o0, size_t h0, size_t content_at, size_t content_hits) {
        const ComputedStyle &s = *n->style;
        std::vector<Pending> list = std::move(frames_abs.back());
        frames_abs.pop_back();
        float bl = s.border_on[3] ? s.border[3] : 0, br = s.border_on[1] ? s.border[1] : 0, bt = s.border_on[0] ? s.border[0] : 0,
              bb = s.border_on[2] ? s.border[2] : 0;
        if (!list.empty()) {
            bool overflowed = s.height.autom && !s.min_height.autom && s.min_height.pct == 0 && r.h > s.min_height.px + 1;
            size_t under = place_abs(list, bx + bl, y + bt, std::max(0.f, w - bl - br), std::max(0.f, r.h - bt - bb), content_at, content_hits, overflowed);
            // the ones put under the content moved the borders drawn after it
            for (int k = 0; k < 4; k++)
                if (r.border[k] >= (int)content_at) r.border[k] += (int)under;
        }
        if (s.position == Position::Relative) {
            float dx = !s.inset[3].autom ? s.inset[3].of(w) : !s.inset[1].autom ? -s.inset[1].of(w) : 0;
            float dy = !s.inset[0].autom ? s.inset[0].px : !s.inset[2].autom ? -s.inset[2].px : 0;
            dx += s.shift[0].of(w);
            dy += s.shift[1].of(r.h);
            if (std::fabs(dx) > 0.01f || std::fabs(dy) > 0.01f) {
                for (size_t i = o0; i < out->size(); i++) (*out)[i].x += dx, (*out)[i].y += dy;
                for (size_t i = h0; i < hits->size(); i++) (*hits)[i].x += dx, (*hits)[i].y += dy;
            }
        }
    }

    void stretch(BoxOut &b, float y, float h) {
        if (b.bg >= 0) (*out)[(size_t)b.bg].h = h;
        if (b.border[1] >= 0) (*out)[(size_t)b.border[1]].h = h;
        if (b.border[3] >= 0) (*out)[(size_t)b.border[3]].h = h;
        if (b.border[2] >= 0) (*out)[(size_t)b.border[2]].y = y + h - (*out)[(size_t)b.border[2]].h;
        b.h = h;
    }

    void marker(Node *n, float cx, float cy) {
        const ComputedStyle &s = *n->style;
        int index = 1;
        if (n->parent) {
            Node *p = n->parent;
            bool reversed = p->has("reversed");
            int start = p->has("start") ? atoi(p->get("start").c_str()) : 1;
            int count = 0, mine = 0;
            for (Node *k : p->kids)
                if (k->type == NodeType::Element && k->style && k->style->display == Display::ListItem) {
                    count++;
                    if (k == n) mine = count;
                }
            index = reversed ? (p->has("start") ? start : count) - mine + 1 : start + mine - 1;
        }
        if (n->has("value")) index = atoi(n->get("value").c_str());
        std::string t = list_marker(s.list, index);
        if (t.empty()) return;
        bool bullet = s.list == ListStyle::Disc || s.list == ListStyle::Circle || s.list == ListStyle::Square;
        float size = s.font_size * (bullet ? 1.1f : 1);
        float w = m.width(t, s.family, s.bold, size);
        float lh = s.line();
        Op o;
        o.kind = Op::Text;
        o.x = cx - w - s.font_size * 0.45f;
        if (o.x < 0) o.x = 0;
        o.y = cy + (lh - s.font_size) / 2 + s.font_size * 0.8f;
        o.size = size;
        o.color = s.color;
        o.family = s.family;
        o.flags = s.bold ? 1 : 0;
        o.text = t;
        o.w = w;
        out->push_back(o);
    }

    // ---------- intrinsic widths (tables and shrink-to-fit) ----------

    void intrinsic(Node *n, float &mn, float &mx, int d = 0) {
        mn = mx = 0;
        if (d > 64) return;
        if (n->type == NodeType::Text) {
            const ComputedStyle *st = n->parent && n->parent->style ? n->parent->style.get() : nullptr;
            if (!st) return;
            std::string t = apply_transform(n->text, st->transform);
            bool keep = st->white == Space::Pre || st->white == Space::NoWrap;
            float total = 0, word = 0, longest = 0;
            for (size_t i = 0; i < t.size();) {
                uint32_t cp = next_utf8(t, i);
                bool ws = cp == ' ' || cp == '\n' || cp == '\t' || cp == '\r';
                float cw = m.width(ws ? ' ' : cp, st->family, st->bold, st->font_size);
                total += cw;
                if (ws && !keep) {
                    longest = std::max(longest, word);
                    word = 0;
                } else word += cw;
            }
            longest = std::max(longest, word);
            mn = keep ? total : longest;
            mx = total;
            return;
        }
        if (n->type != NodeType::Element || !n->style || n->style->display == Display::None) return;
        const ComputedStyle &s = *n->style;
        float extra = s.padding[1].px + s.padding[3].px + std::max(0.f, s.margin[1].px) + std::max(0.f, s.margin[3].px) + (s.border_on[1] ? s.border[1] : 0) +
                      (s.border_on[3] ? s.border[3] : 0);
        if (!s.width.autom && s.width.pct == 0 && !(n->tag == "td" || n->tag == "th")) {
            mn = mx = s.width.px + (s.width.px > extra ? 0 : extra);
            return;
        }
        if (is_atomic(n) && n->tag != "button" && s.display != Display::InlineBlock) {
            Piece p;
            measuring++;
            atomic(n, 100000, p);
            measuring--;
            mn = mx = p.aw + p.ml + p.mr;
            return;
        }
        if (s.display == Display::Table) {
            // the sum of its columns
            float a = 0, b = 0;
            for_rows(n, [&](std::vector<Node *> &row) {
                float ra = 0, rb = 0;
                for (Node *c : row) {
                    float x, y;
                    intrinsic(c, x, y, d + 1);
                    ra += x + 2;
                    rb += y + 2;
                }
                a = std::max(a, ra);
                b = std::max(b, rb);
            });
            mn = a + extra;
            mx = b + extra;
            return;
        }
        float line_max = 0, best_max = 0, best_min = 0;
        for (Node *k : n->kids) {
            if (out_of_flow(k)) continue;
            float a, b;
            intrinsic(k, a, b, d + 1);
            best_min = std::max(best_min, a);
            if (block_level(k) || k->is("br")) {
                best_max = std::max(best_max, line_max);
                best_max = std::max(best_max, b);
                line_max = 0;
            } else line_max += b;
        }
        best_max = std::max(best_max, line_max);
        mn = best_min + extra;
        mx = best_max + extra;
        if (!s.max_width.autom && s.max_width.pct == 0) mx = std::min(mx, std::max(mn, s.max_width.px));
    }

    // ---------- tables ----------

    template <class F>
    void for_rows(Node *t, F &&f) {
        std::vector<Node *> loose;
        auto row_of = [&](Node *tr) {
            std::vector<Node *> cells;
            for (Node *c : tr->kids)
                if (c->type == NodeType::Element && c->style && c->style->display != Display::None) cells.push_back(c);
            if (!cells.empty()) f(cells);
        };
        for (Node *k : t->kids) {
            if (k->type != NodeType::Element || !k->style) continue;
            Display d = k->style->display;
            if (d == Display::None || d == Display::TableCaption || d == Display::TableColumn) continue;
            if (d == Display::TableGroup) {
                for (Node *r : k->kids)
                    if (r->type == NodeType::Element && r->style && r->style->display != Display::None) row_of(r);
            } else if (d == Display::TableRow || k->tag == "tr") row_of(k);
            else loose.push_back(k);
        }
        if (!loose.empty()) f(loose);  // cells without a row (div with display: table-cell) form one
    }

    BoxOut table(Node *t, float x, float y, float w, bool fixed_width) {
        BoxOut r;
        const ComputedStyle &s = *t->style;
        float spacing = t->has("cellspacing") ? std::max(0.f, (float)atof(t->get("cellspacing").c_str())) : (t->tag == "table" ? 2.f : 0.f);
        spacing = std::min(spacing, 20.f);
        float bt = s.border_on[0] ? s.border[0] : 0, bb = s.border_on[2] ? s.border[2] : 0, bl = s.border_on[3] ? s.border[3] : 0, brr = s.border_on[1] ? s.border[1] : 0;
        float pl = s.padding[3].of(w), pr = s.padding[1].of(w), pt = s.padding[0].of(w), pb = s.padding[2].of(w);
        std::vector<std::vector<Node *>> rows;
        for_rows(t, [&](std::vector<Node *> &row) { rows.push_back(row); });
        std::vector<Node *> captions;
        for (Node *k : t->kids)
            if (k->type == NodeType::Element && k->style && k->style->display == Display::TableCaption) captions.push_back(k);
        auto span = [](Node *c) { return std::max(1, std::min(64, atoi(c->get("colspan").c_str()))); };
        size_t ncol = 0;
        for (auto &row : rows) {
            size_t n = 0;
            for (Node *c : row) n += (size_t)span(c);
            ncol = std::max(ncol, n);
        }
        ncol = std::min<size_t>(ncol, 256);
        if (s.hidden) {
        }
        if (s.background >> 24) {
            r.bg = (int)out->size();
            rect(x, y, w, 0, s.background);
        }
        float cy = y + bt + pt;
        float inner = std::max(0.f, w - bl - brr - pl - pr);
        for (Node *c : captions) cy += block_child(c, x + bl + pl, cy, inner);
        if (ncol > 0) {
            std::vector<float> mn(ncol, 0), mx(ncol, 0);
            for (auto &row : rows) {
                size_t col = 0;
                for (Node *c : row) {
                    if (col >= ncol) break;
                    size_t sp = std::min((size_t)span(c), ncol - col);
                    float a, b;
                    intrinsic(c, a, b);
                    const ComputedStyle &cs = *c->style;
                    if (!cs.width.autom && cs.width.pct == 0) b = std::max(a, cs.width.px);
                    for (size_t k = col; k < col + sp; k++) {
                        mn[k] = std::max(mn[k], a / (float)sp);
                        mx[k] = std::max(mx[k], b / (float)sp);
                    }
                    col += sp;
                }
            }
            float avail = std::max(0.f, inner - spacing * (float)(ncol + 1));
            float smin = 0, smax = 0;
            for (size_t k = 0; k < ncol; k++) {
                mx[k] = std::max(mx[k], mn[k]);
                smin += mn[k];
                smax += mx[k];
            }
            std::vector<float> cols(ncol);
            if (smax <= avail) {
                for (size_t k = 0; k < ncol; k++) cols[k] = mx[k] + (fixed_width && smax > 0 ? (avail - smax) * mx[k] / smax : fixed_width ? (avail - smax) / (float)ncol : 0);
            } else if (smin <= avail) {
                float flex = smax - smin;
                for (size_t k = 0; k < ncol; k++) cols[k] = mn[k] + (flex > 0 ? (avail - smin) * (mx[k] - mn[k]) / flex : 0);
            } else {
                for (size_t k = 0; k < ncol; k++) cols[k] = smin > 0 ? mn[k] * avail / smin : avail / (float)ncol;
            }
            float used = spacing * (float)(ncol + 1);
            for (float c : cols) used += c;
            if (!fixed_width) w = std::min(w, used + bl + brr + pl + pr);
            float x0 = x + bl + pl;
            for (auto &row : rows) {
                cy += spacing;
                size_t col = 0;
                float cx = x0 + spacing, rh = 0;
                struct Cell {
                    BoxOut b;
                    size_t from, to, hfrom, hto;
                    float y;
                    VAlign va;
                };
                std::vector<Cell> placed;
                // the background of the row
                Node *tr = row[0]->parent;
                int row_bg = -1;
                if (tr && tr->style && (tr->style->background >> 24) && tr != t) {
                    row_bg = (int)out->size();
                    rect(x0, cy, used - spacing * 2 > 0 ? used - spacing : used, 0, tr->style->background);
                }
                for (Node *c : row) {
                    if (col >= ncol || full()) break;
                    size_t sp = std::min((size_t)span(c), ncol - col);
                    float cw = 0;
                    for (size_t k = col; k < col + sp; k++) cw += cols[k];
                    cw += spacing * (float)(sp - 1);
                    Cell cell;
                    cell.from = out->size();
                    cell.hfrom = hits->size();
                    cell.y = cy;
                    cell.va = c->style->valign;
                    cell.b = box(c, cx, cy, cw, cw);
                    cell.to = out->size();
                    cell.hto = hits->size();
                    rh = std::max(rh, cell.b.h);
                    placed.push_back(cell);
                    cx += cw + spacing;
                    col += sp;
                }
                for (auto &cell : placed) {
                    float dy = cell.va == VAlign::Middle || cell.va == VAlign::Baseline ? (rh - cell.b.h) / 2 : cell.va == VAlign::Bottom ? rh - cell.b.h : 0;
                    if (cell.va == VAlign::Baseline) dy = 0;
                    // the cell (background and borders) fills the row; its content moves
                    BoxOut b = cell.b;
                    if (dy > 0.5f) shift(cell.from, cell.to, cell.hfrom, cell.hto, dy, b);
                    stretch(b, cell.y, rh);
                }
                if (row_bg >= 0) (*out)[(size_t)row_bg].h = rh;
                cy += rh;
            }
            cy += spacing;
        }
        float h = cy - y + pb + bb;
        if (!s.height.autom && s.height.pct == 0) h = std::max(h, s.height.px);
        r.h = h;
        if (r.bg >= 0) {
            (*out)[(size_t)r.bg].h = h;
            (*out)[(size_t)r.bg].w = w;
        }
        if (!s.hidden) {
            float sides[4][4] = {{x, y, w, bt}, {x + w - brr, y, brr, h}, {x, y + h - bb, w, bb}, {x, y, bl, h}};
            for (int k = 0; k < 4; k++) {
                float bw = k % 2 ? sides[k][2] : sides[k][3];
                if (!s.border_on[k] || bw <= 0 || !(s.border_color[k] >> 24)) continue;
                r.border[k] = (int)out->size();
                rect(sides[k][0], sides[k][1], sides[k][2], sides[k][3], s.border_color[k]);
            }
        }
        return r;
    }

    // moves the content drawn in [from, to) except the box's own background and borders
    void shift(size_t from, size_t to, size_t hfrom, size_t hto, float dy, const BoxOut &keep) {
        for (size_t i = from; i < to && i < out->size(); i++) {
            bool own = (int)i == keep.bg;
            for (int k = 0; k < 4; k++) own |= (int)i == keep.border[k];
            if (!own) (*out)[i].y += dy;
        }
        for (size_t i = hfrom; i < hto && i < hits->size(); i++) (*hits)[i].y += dy;
    }

    // ---------- atomic inline boxes ----------

    void text_op(std::vector<Op> &o, float x, float baseline, const std::string &t, const ComputedStyle &s, float size, uint32_t color) {
        Op op;
        op.kind = Op::Text;
        op.x = x;
        op.y = baseline;
        op.text = t;
        op.size = size;
        op.color = color;
        op.family = s.family;
        op.flags = (uint8_t)((s.bold ? 1 : 0) | (s.italic ? 2 : 0));
        op.w = m.width(t, s.family, s.bold, size);
        o.push_back(op);
    }

    std::string fit(const std::string &t, const ComputedStyle &s, float size, float w) {
        if (m.width(t, s.family, s.bold, size) <= w) return t;
        std::string r;
        float used = m.width("\xE2\x80\xA6", s.family, s.bold, size);
        for (size_t i = 0; i < t.size();) {
            size_t a = i;
            uint32_t cp = next_utf8(t, i);
            used += m.width(cp, s.family, s.bold, size);
            if (used > w) break;
            r.append(t, a, i - a);
        }
        return r + "\xE2\x80\xA6";
    }

    void framed(std::vector<Op> &o, float w, float h, uint32_t bg, uint32_t border) {
        Op b;
        b.kind = Op::Rect;
        b.w = w, b.h = h, b.color = bg;
        if (bg >> 24) o.push_back(b);
        Op e = b;
        e.color = border;
        e.h = 1;
        o.push_back(e);
        e.y = h - 1;
        o.push_back(e);
        e.y = 0;
        e.w = 1;
        e.h = h;
        o.push_back(e);
        e.x = w - 1;
        o.push_back(e);
    }

    float size_from(const Length &l, float cw, float fallback) { return l.autom ? fallback : l.of(cw); }

    // opacity 0: its room and its taps, nothing drawn (a checkbox of the page over the input, like Yahoo's)
    void atomic(Node *n, float cw, Piece &p) {
        atomic_drawn(n, cw, p);
        if (n->style->invisible) p.ops.clear();
    }

    void atomic_drawn(Node *n, float cw, Piece &p) {
        const ComputedStyle &s = *n->style;
        p.k = Piece::Atomic;
        p.node = n;
        p.st = n->style.get();
        p.ml = std::max(0.f, s.margin[3].of(cw));
        p.mr = std::max(0.f, s.margin[1].of(cw));
        p.mt = std::max(0.f, s.margin[0].of(cw));
        p.mb = std::max(0.f, s.margin[2].of(cw));
        float avail = std::max(1.f, cw - p.ml - p.mr);
        const std::string &t = n->tag;
        float fs = s.font_size;
        if (t == "img" || t == "svg") {
            ImageInfo info = cfg.image ? cfg.image(n) : ImageInfo();
            if (t == "svg" && !info.loaded) {  // a drawing that drew nothing takes no room
                p.aw = p.ah = 0;
                return;
            }
            float w = -1, h = -1;
            if (!s.width.autom) w = s.width.of(cw);
            if (!s.height.autom && s.height.pct == 0) h = s.height.px;
            if (info.loaded && info.width > 0 && info.height > 0) {
                float ratio = (float)info.height / (float)info.width;
                if (w < 0 && h < 0) w = (float)info.width, h = (float)info.height;
                else if (w < 0) w = h / ratio;
                else if (h < 0) h = w * ratio;
                if (!s.max_width.autom) {
                    float mw = s.max_width.of(cw);
                    if (w > mw) h = h * mw / w, w = mw;
                }
                if (w > avail) h = h * avail / w, w = avail;
                p.aw = w, p.ah = h;
                if (w <= 2 && h <= 2) {
                    p.aw = p.ah = 0;  // tracking pixel
                    return;
                }
                Op o;
                o.kind = Op::Image;
                o.w = w, o.h = h;
                o.id = info.id;
                if (!s.hidden) p.ops.push_back(o);
                // a picture that is the face of a hidden checkbox (<label><input type=checkbox hidden><img>, like the
                // challenges of "choose the squares"): when it is checked, a blue frame and a blue check say so
                if (!s.hidden && hidden_check_on(n)) {
                    const uint32_t blue = 0xFF1A73E8;
                    Op f;
                    f.kind = Op::Rect, f.color = blue;
                    float b = std::max(3.f, std::min(w, h) * 0.04f);
                    f.x = 0, f.y = 0, f.w = w, f.h = b, p.ops.push_back(f);
                    f.y = h - b, p.ops.push_back(f);
                    f.y = 0, f.w = b, f.h = h, p.ops.push_back(f);
                    f.x = w - b, p.ops.push_back(f);
                    float q = std::max(18.f, std::min(w, h) * 0.22f);
                    f.x = w - q - b - 2, f.y = b + 2, f.w = q, f.h = q, f.radius = 3, p.ops.push_back(f);
                    text_op(p.ops, f.x + q * 0.18f, f.y + q * 0.8f, "\xE2\x9C\x93", s, q * 0.8f, 0xFFFFFFFF);
                }
            } else {
                if ((w >= 0 && w <= 2) || (h >= 0 && h <= 2)) {
                    p.aw = p.ah = 0;
                    return;
                }
                std::string alt = trim(n->get("alt"));
                bool nowhere = t == "img" && trim(n->get("src")).empty() && trim(n->get("srcset")).empty() && trim(n->get("data-src")).empty() &&
                               trim(n->get("data-srcset")).empty() && !(n->parent && n->parent->is("picture"));
                if (nowhere) {  // a picture with no address (filled in by a script later): nothing, or its alt as text
                    if (alt.empty() || s.hidden) {
                        p.aw = p.ah = 0;
                        return;
                    }
                    p.aw = std::min(avail, m.width(alt, s.family, s.bold, fs));
                    p.ah = s.line();
                    text_op(p.ops, 0, (p.ah - fs) / 2 + fs * 0.8f, fit(alt, s, fs, p.aw + 1), s, fs, s.color);
                    p.hits.push_back(Hit{0, 0, p.aw, p.ah, n});
                    return;
                }
                std::string label = alt.empty() ? cfg.image_label : alt;
                float tw = m.width(label, s.family, false, fs * 0.85f) + 16;
                if (w < 0 && h < 0) {
                    w = std::min(avail, std::max(tw, 48.f));
                    h = std::max(s.line() * 1.4f, 28.f);
                } else if (w < 0) w = std::min(avail, std::max(tw, 48.f));
                else if (h < 0) h = std::max(s.line() * 1.4f, 28.f);
                if (w > avail) h = h * avail / w, w = avail;
                h = std::max(h, std::min(28.f, h * 4));
                p.aw = w, p.ah = h;
                if (s.hidden) return;
                framed(p.ops, w, h, 0xFFEEF1F5, 0xFFB8C0CC);
                if (h >= fs) text_op(p.ops, 8, std::min(h / 2 + fs * 0.3f, h - 4), fit(label, s, fs * 0.85f, w - 12), s, fs * 0.85f, 0xFF4A5568);
            }
            Hit hh{0, 0, p.aw, p.ah, n};
            p.hits.push_back(hh);
            return;
        }
        if (t == "input" || t == "select" || t == "textarea") {
            std::string type = t == "input" ? lower(n->get("type")) : t;
            if (type.empty()) type = "text";
            float h = std::max(fs * 1.9f, 30.f), w;
            Op field;
            field.kind = Op::Field;
            field.kind2 = type;
            if (type == "checkbox" || type == "radio") {
                w = h = std::max(16.f, fs);
                p.aw = w, p.ah = h;
                if (s.hidden) return;
                framed(p.ops, w, h, 0xFFFFFFFF, 0xFF767676);
                if (n->checked) {
                    Op dot;
                    dot.kind = Op::Rect;
                    dot.x = w * 0.25f, dot.y = h * 0.25f, dot.w = w * 0.5f, dot.h = h * 0.5f, dot.color = 0xFF0B57D0;
                    p.ops.push_back(dot);
                }
                p.hits.push_back(Hit{0, 0, w, h, n});
                return;
            }
            bool button = type == "submit" || type == "button" || type == "reset" || type == "image";
            if (button) {
                std::string label = n->has("value") ? n->get("value") : type == "reset" ? "Reset" : type == "image" ? n->get("alt") : "Submit";
                if (type == "submit" && !n->has("value")) label = "Enviar";
                w = std::min(avail, m.width(label, s.family, s.bold, fs) + 24);
                if (!s.width.autom) w = std::min(avail, s.width.of(cw));
                p.aw = w, p.ah = h;
                if (s.hidden) return;
                bool icon = trim(label).empty() && !s.bg_image.empty();  // a button that is only its picture (a magnifier...)
                uint32_t bg = (s.background >> 24) ? s.background : 0xFFE8EAED;
                if (!icon) framed(p.ops, w, h, bg, 0xFF8A8F98);
                else if (s.background >> 24) framed(p.ops, w, h, s.background, s.background);
                if (!s.bg_image.empty() && cfg.background && !measuring) {
                    ImageInfo bi = cfg.background(n, w, h);
                    if (bi.loaded) {
                        Op o;
                        o.kind = Op::Image;
                        o.w = w, o.h = h, o.id = bi.id;
                        p.ops.push_back(o);
                    }
                }
                text_op(p.ops, std::max(4.f, (w - m.width(fit(label, s, fs, w - 8), s.family, s.bold, fs)) / 2), h / 2 + fs * 0.35f, fit(label, s, fs, w - 8), s, fs, s.color);
                p.hits.push_back(Hit{0, 0, w, h, n});
                return;
            }
            if (t == "textarea") {
                int rows = std::max(2, std::min(40, n->has("rows") ? atoi(n->get("rows").c_str()) : 3));
                int cols = std::max(4, std::min(200, n->has("cols") ? atoi(n->get("cols").c_str()) : 30));
                h = s.line() * (float)rows + 8;
                w = (float)cols * fs * 0.55f;
            } else if (t == "select") {
                w = 0;
                for (Node *o : n->kids)
                    if (o->is("option")) w = std::max(w, m.width(trim(o->text_content()), s.family, false, fs));
                    else if (o->is("optgroup"))
                        for (Node *q : o->kids)
                            if (q->is("option")) w = std::max(w, m.width(trim(q->text_content()), s.family, false, fs));
                w += 36;
            } else {
                int size = n->has("size") ? atoi(n->get("size").c_str()) : 20;
                w = (float)std::max(2, std::min(size, 80)) * fs * 0.55f;
            }
            if (!s.width.autom) w = s.width.of(cw);
            float pv = std::max(0.f, s.padding[0].of(cw)) + std::max(0.f, s.padding[2].of(cw));
            // a height of the page counts without its padding (Google's field: 28 + 13 + 13, in its 56 of outline)
            if (!s.height.autom && s.height.pct == 0) h = std::max(h * 0.6f, s.height.px + (!s.border_box && s.height.px > pv ? pv : 0));
            w = std::max(40.f, std::min(w, avail));
            p.aw = w, p.ah = h;
            if (s.hidden) return;
            // the page's own look: its border, or none (drawn around it by the page), and its background
            bool own = s.border_set && t != "select";
            if (!own) framed(p.ops, w, h, 0xFFFFFFFF, 0xFF8A8F98);
            else if (s.background >> 24) framed(p.ops, w, h, s.background, s.background);
            std::string shown, value = n->value;
            if (t == "select") {
                std::vector<std::string> opts;
                int sel = -1, k = 0;
                walk(n, [&](Node *o) {
                    if (o->is("option")) {
                        opts.push_back(trim(o->text_content()));
                        if (sel < 0 && (o->has("selected"))) sel = k;
                        k++;
                        return false;
                    }
                    return true;
                });
                if (!n->value.empty()) sel = atoi(n->value.c_str());
                if (sel < 0 || sel >= (int)opts.size()) sel = 0;
                shown = opts.empty() ? "" : opts[(size_t)sel];
                std::string list;
                for (auto &o : opts) list += o + "\x1d";
                field.text = std::to_string(sel) + "\x1d" + list;
                text_op(p.ops, w - 18, h / 2 + fs * 0.35f, "\xE2\x96\xBE", s, fs, 0xFF4A5568);
            } else {
                if (type == "password") {
                    shown.clear();
                    size_t chars = 0;
                    for (size_t i = 0; i < value.size();) {
                        next_utf8(value, i);
                        chars++;
                    }
                    for (size_t k = 0; k < chars && k < 64; k++) shown += "\xE2\x80\xA2";
                } else shown = value;
                std::string label = n->get("placeholder");
                if (label.empty()) label = n->get("aria-label");
                if (label.empty()) label = n->get("title");
                if (label.empty()) label = n->get("name");
                field.text = label + "\x1d" + value;
            }
            uint32_t color = s.color;
            if (shown.empty() && t != "select") {
                shown = n->get("placeholder");
                color = 0xFF80868B;
            }
            if (t == "textarea") {
                // a few lines of the text
                float y = 4;
                size_t a = 0;
                while (a <= shown.size() && y + s.line() <= h) {
                    size_t e = shown.find('\n', a);
                    std::string ln = shown.substr(a, e == std::string::npos ? std::string::npos : e - a);
                    text_op(p.ops, 6, y + (s.line() - fs) / 2 + fs * 0.8f, fit(ln, s, fs, w - 12), s, fs, color);
                    y += s.line();
                    if (e == std::string::npos) break;
                    a = e + 1;
                }
            } else if (!shown.empty())
                text_op(p.ops, 6, h / 2 + fs * 0.35f, fit(shown, s, fs, w - (t == "select" ? 26 : 12)), s, fs, color);
            field.w = w, field.h = h;
            field.id = measuring ? -1 : (int)res.fields.size();
            if (!measuring) res.fields.push_back(n);
            p.ops.push_back(field);
            p.hits.push_back(Hit{0, 0, w, h, n});
            return;
        }
        if (t == "iframe" || t == "video" || t == "audio" || t == "embed" || t == "object" || t == "canvas" || t == "frame") {
            float w = size_from(s.width, cw, t == "audio" ? 300 : 300), h = s.height.autom || s.height.pct ? (t == "audio" ? 40 : 150) : s.height.px;
            if (w <= 2 || h <= 2) {
                p.aw = p.ah = 0;  // invisible frames are trackers
                return;
            }
            if (w > avail) h = h * avail / w, w = avail;
            h = std::max(h, 32.f);
            const LayoutResult *fr = (t == "iframe" || t == "frame") && cfg.frame && !s.hidden ? cfg.frame(n) : nullptr;
            // the page inside does not scroll by itself here: the frame is as tall as it (login widgets ask the
            // page around them for that height anyway)
            if (fr) h = std::max(h, std::min(fr->height, 8000.f));
            p.aw = w, p.ah = h;
            if (s.hidden) return;
            if (fr) {
                // the page of the frame, cut to its box; its taps go to it through the box
                for (const Op &o : fr->ops) {
                    Op c = o;
                    if (c.kind == Op::Text) {
                        if (c.y > h || c.y - c.size < 0) continue;
                    } else {
                        if (c.y >= h || c.y + c.h <= 0) continue;
                        if (c.y + c.h > h) {
                            if (c.kind != Op::Rect) continue;
                            c.h = h - c.y;
                        }
                    }
                    if (c.x >= w) continue;
                    if (c.kind == Op::Field) c.id = -1;  // a field of the other page
                    p.ops.push_back(std::move(c));
                }
                p.hits.push_back(Hit{0, 0, w, h, n});
                return;
            }
            if ((t == "iframe" || t == "frame") && !n->has("srcdoc")) {
                std::string src = n->get("src");
                size_t b = src.find_first_not_of(" \t\n");
                src = b == std::string::npos ? "" : src.substr(b);
                if (src.empty() || src.compare(0, 6, "about:") == 0 || src.compare(0, 11, "javascript:") == 0) return;  // blank, not blocked
            }
            if ((t == "iframe" || t == "frame") && cfg.frame_coming && cfg.frame_coming(n)) {  // loads right after the page shows
                std::string wait = fit(cfg.frame_wait, s, fs * 0.85f, w - 12);
                float tw = m.width(wait, s.family, s.bold, fs * 0.85f);
                text_op(p.ops, std::max(6.f, (w - tw) / 2), std::min(h / 2 + fs * 0.3f, h - 4), wait, s, fs * 0.85f, 0xFF8A8F98);
                p.hits.push_back(Hit{0, 0, w, h, n});
                return;
            }
            framed(p.ops, w, h, 0xFFF1F3F4, 0xFFB8C0CC);
            char label[160];
            snprintf(label, sizeof label, cfg.frame_label.c_str(), t.c_str());
            text_op(p.ops, 8, std::min(h / 2 + fs * 0.3f, h - 4), fit(label, s, fs * 0.85f, w - 12), s, fs * 0.85f, 0xFF4A5568);
            if (t == "iframe" || t == "frame") p.hits.push_back(Hit{0, 0, w, h, n});
            return;
        }
        if (t == "meter" || t == "progress") {
            float w = std::min(avail, 160.f), h = 12;
            p.aw = w, p.ah = h;
            if (s.hidden) return;
            framed(p.ops, w, h, 0xFFE8EAED, 0xFF8A8F98);
            float maxv = n->has("max") ? (float)atof(n->get("max").c_str()) : 1, val = (float)atof(n->get("value").c_str());
            if (maxv > 0) {
                Op f;
                f.kind = Op::Rect;
                f.x = 1, f.y = 1, f.h = h - 2, f.w = std::max(0.f, std::min(1.f, val / maxv)) * (w - 2), f.color = 0xFF0B57D0;
                p.ops.push_back(f);
            }
            return;
        }
        // inline-block and <button>: a block that shrinks to its content
        float a, b;
        intrinsic(n, a, b);
        float extra_m = p.ml + p.mr;
        a = std::max(0.f, a - extra_m);
        b = std::max(0.f, b - extra_m);
        float w = s.width.autom ? std::min(std::max(a, std::min(avail, b)), avail) : std::min(avail, s.width.of(cw));
        if (s.width.autom && !s.max_width.autom) w = std::min(w, s.max_width.of(cw));
        // the box is laid out at the origin and placed with its line
        std::vector<Op> mine;
        std::vector<Hit> my_hits;
        std::vector<Op> *saved_out = out;
        std::vector<Hit> *saved_hits = hits;
        out = &mine;
        hits = &my_hits;
        // the absolutes inside it with no positioned box in between are placed in it (its drawing moves with its line)
        frames_abs.emplace_back();
        BoxOut bo = box(n, 0, 0, w, w);
        std::vector<Pending> inside = std::move(frames_abs.back());
        frames_abs.pop_back();
        if (!inside.empty()) place_abs(inside, 0, 0, w, bo.h, 0, 0);
        out = saved_out;
        hits = saved_hits;
        p.ops = std::move(mine);
        p.hits = std::move(my_hits);
        p.aw = w, p.ah = bo.h;
        if (n->tag == "button") p.hits.push_back(Hit{0, 0, w, bo.h, n});
    }

    // ---------- inline formatting ----------

    void gather(Node *n, Node *link, Node *deco, std::vector<Piece> &ps, float cw, bool &space_before, int d) {
        if (d > (int)MAX_DEPTH || ps.size() > 200000) return;
        if (n->type == NodeType::Text) {
            const ComputedStyle *st = n->parent->style.get();
            if (!st) return;
            std::string t = apply_transform(n->text, st->transform);
            bool keep_spaces = st->white == Space::Pre || st->white == Space::PreWrap;
            bool keep_lines = keep_spaces || st->white == Space::PreLine;
            std::string word;
            auto flush_word = [&]() {
                if (word.empty()) return;
                Piece p;
                p.k = Piece::Word;
                p.text = word;
                p.st = st;
                p.link = link;
                p.deco = deco;
                p.w = m.width(word, st->family, st->bold, st->font_size);
                ps.push_back(std::move(p));
                word.clear();
                space_before = false;
            };
            for (size_t i = 0; i < t.size();) {
                size_t a = i;
                uint32_t cp = next_utf8(t, i);
                if (cp == '\r') continue;
                if (cp == '\n' && keep_lines) {
                    flush_word();
                    Piece p;
                    p.k = Piece::Break;
                    p.st = st;
                    ps.push_back(std::move(p));
                    space_before = true;
                    continue;
                }
                bool ws = cp == ' ' || cp == '\t' || cp == '\n' || cp == '\f';
                if (ws) {
                    flush_word();
                    if (keep_spaces) {
                        Piece p;
                        p.k = Piece::Word;
                        p.text = cp == '\t' ? "        " : " ";
                        p.st = st;
                        p.link = link;
                        p.deco = deco;
                        p.w = m.width(p.text, st->family, st->bold, st->font_size);
                        ps.push_back(std::move(p));
                    } else if (!space_before) {
                        Piece p;
                        p.k = Piece::Space;
                        p.text = " ";
                        p.st = st;
                        p.link = link;
                        p.deco = deco;
                        p.w = m.width(' ', st->family, st->bold, st->font_size);
                        ps.push_back(std::move(p));
                        space_before = true;
                    }
                    continue;
                }
                if (cp == 0xA0) {  // no-break space joins words
                    word += ' ';
                    continue;
                }
                // CJK characters can break between any two
                bool cjk = (cp >= 0x2E80 && cp <= 0x9FFF) || (cp >= 0xAC00 && cp <= 0xD7A3) || (cp >= 0xF900 && cp <= 0xFAFF);
                if (cjk) flush_word();
                word.append(t, a, i - a);
                if (cjk || cp == '-' || cp == 0x2014 || cp == '/') {
                    if (cp == '/' && word.size() < 3) continue;
                    flush_word();
                }
            }
            flush_word();
            return;
        }
        if (n->type != NodeType::Element || !n->style || n->style->display == Display::None) return;
        if (out_of_flow(n)) {
            Piece p;
            p.k = Piece::Anchor;
            p.node = n;
            p.st = n->style.get();
            ps.push_back(std::move(p));
            return;
        }
        if (n->is("br")) {
            Piece p;
            p.k = Piece::Break;
            p.st = n->style.get();
            ps.push_back(std::move(p));
            space_before = true;
            return;
        }
        if (is_atomic(n)) {
            Piece p;
            p.link = link;
            atomic(n, cw, p);
            p.link = clickable(n) ? n : link;
            if (p.aw > 0 || p.ah > 0) {
                ps.push_back(std::move(p));
                space_before = false;
            }
            return;
        }
        Node *l = clickable(n) ? n : link;
        Node *dc = (n->style->background >> 24) ? n : deco;
        for (Node *k : n->kids) gather(k, l, dc, ps, cw, space_before, d + 1);
    }

    struct Placed {
        size_t piece;
        float x, w;
        std::string text;
    };

    float inline_run(const std::vector<Node *> &nodes, Node *container, float cx, float cy, float cw) {
        std::vector<Piece> ps;
        bool space_before = true;
        for (Node *n : nodes) gather(n, nullptr, nullptr, ps, cw, space_before, 0);
        // inline elements whose parent is a link still belong to it
        Node *outer_link = nullptr;
        for (Node *p = container; p; p = p->parent)
            if (clickable(p)) {
                outer_link = p;
                break;
            }
        if (outer_link)
            for (auto &p : ps)
                if (!p.link) p.link = outer_link;
        bool any = false;
        for (auto &p : ps) any |= p.k != Piece::Space && p.k != Piece::Anchor;
        if (!any) {
            for (auto &p : ps)
                if (p.k == Piece::Anchor) defer(p.node, cx, cy);
            return 0;
        }
        const ComputedStyle &bs = *container->style;
        float y = cy;
        std::vector<Placed> line;
        float x = 0;
        int pending_space = -1;
        auto finish = [&](bool forced_empty) {
            // drop trailing spaces
            while (!line.empty() && ps[line.back().piece].k == Piece::Space) line.pop_back();
            bool only_anchors = !line.empty();
            for (auto &pl : line) only_anchors &= ps[pl.piece].k == Piece::Anchor;
            if (only_anchors) {  // nothing to show on this line: the absolutes wait where it starts
                for (auto &pl : line) defer(ps[pl.piece].node, cx + pl.x, y);
                line.clear();
            }
            if (line.empty()) {
                if (forced_empty) y += bs.line();
                x = 0;
                pending_space = -1;
                return;
            }
            float above = 0, below = 0;
            for (auto &pl : line) {
                const Piece &p = ps[pl.piece];
                if (p.k == Piece::Anchor) continue;
                if (p.k == Piece::Atomic) {
                    float h = p.ah + p.mt + p.mb;
                    VAlign va = p.st ? p.st->valign : VAlign::Baseline;
                    if (va == VAlign::Middle) {
                        above = std::max(above, h / 2 + bs.font_size * 0.3f);
                        below = std::max(below, h / 2 - bs.font_size * 0.3f);
                    } else above = std::max(above, h);
                } else {
                    float lh = p.st->line(), fs = p.st->font_size;
                    float a = (lh - fs) / 2 + fs * 0.8f;
                    above = std::max(above, a);
                    below = std::max(below, lh - a);
                }
            }
            // the strut: a line is never shorter than the block's own line height
            float sa = (bs.line() - bs.font_size) / 2 + bs.font_size * 0.8f;
            above = std::max(above, sa);
            below = std::max(below, bs.line() - sa);
            float width = line.back().x + line.back().w;
            float off = 0;
            if (bs.align == Align::Center) off = std::max(0.f, (cw - width) / 2);
            else if (bs.align == Align::Right) off = std::max(0.f, cw - width);
            float baseline = y + above;
            long last_text = -1, last_hit = -1;
            const Piece *last_piece = nullptr;
            for (auto &pl : line) {
                const Piece &p = ps[pl.piece];
                float px = cx + off + pl.x;
                if (p.k == Piece::Anchor) {
                    defer(p.node, px, y);
                    continue;
                }
                if (p.k == Piece::Atomic) {
                    float top = (p.st && p.st->valign == VAlign::Middle) ? baseline - bs.font_size * 0.3f - (p.ah + p.mt + p.mb) / 2 + p.mt
                                : (p.st && p.st->valign == VAlign::Top) ? y + p.mt : baseline - p.ah - p.mb;
                    float ax = px + p.ml;
                    for (Op o : p.ops) {
                        o.x += ax;
                        o.y += top;
                        out->push_back(o);
                    }
                    for (Hit h : p.hits) {
                        h.x += ax;
                        h.y += top;
                        hits->push_back(h);
                    }
                    if (p.link && p.link != p.node) hits->push_back(Hit{ax, top, p.aw, p.ah, p.link});
                    last_text = -1;
                    last_hit = -1;
                    continue;
                }
                const ComputedStyle &st = *p.st;
                float shift = st.valign == VAlign::Sub ? st.font_size * 0.3f : st.valign == VAlign::Super ? -st.font_size * 0.45f : 0;
                if (p.deco && !st.hidden && !st.invisible) {
                    const ComputedStyle &ds = *p.deco->style;
                    rect(px, baseline - st.font_size * 0.95f + shift, pl.w, st.font_size * 1.25f, ds.background);
                    last_text = -1;
                }
                if (!st.hidden && !st.invisible) {
                    uint8_t flags = (uint8_t)((st.bold ? 1 : 0) | (st.italic ? 2 : 0) | (st.underline || (p.link && p.link->is("a") && underline_of(p)) ? 4 : 0) | (st.strike ? 8 : 0));
                    Op *lt = last_text >= 0 ? &(*out)[(size_t)last_text] : nullptr;
                    if (lt && last_piece && last_piece->st->font_size == st.font_size && lt->color == st.color && lt->flags == flags &&
                        lt->family == st.family && last_piece->link == p.link && last_piece->st->valign == st.valign && std::fabs(lt->x + lt->w - px) < 0.5f) {
                        lt->text += pl.text;
                        lt->w += pl.w;
                    } else {
                        Op o;
                        o.kind = Op::Text;
                        o.x = px;
                        o.y = baseline + shift;
                        o.w = pl.w;
                        o.text = pl.text;
                        o.size = st.font_size;
                        o.color = st.color;
                        o.family = st.family;
                        o.flags = flags;
                        out->push_back(o);
                        last_text = (long)out->size() - 1;
                    }
                    last_piece = &p;
                }
                if (p.link) {
                    float top = y, h = above + below;
                    Hit *lh = last_hit >= 0 ? &(*hits)[(size_t)last_hit] : nullptr;
                    if (lh && lh->node == p.link && std::fabs(lh->x + lh->w - px) < 1) lh->w += pl.w;
                    else {
                        hits->push_back(Hit{px, top, pl.w, h, p.link});
                        last_hit = (long)hits->size() - 1;
                    }
                } else last_hit = -1;
            }
            y += above + below;
            line.clear();
            x = 0;
            pending_space = -1;
        };
        for (size_t i = 0; i < ps.size(); i++) {
            Piece &p = ps[i];
            if (full()) break;
            if (p.k == Piece::Break) {
                finish(true);
                continue;
            }
            if (p.k == Piece::Space) {
                if (!line.empty()) pending_space = (int)i;
                continue;
            }
            if (p.k == Piece::Anchor) {
                line.push_back(Placed{i, x, 0, std::string()});
                continue;
            }
            float w = p.k == Piece::Atomic ? p.aw + p.ml + p.mr : p.w;
            float sw = pending_space >= 0 ? ps[(size_t)pending_space].w : 0;
            bool nowrap = p.st && p.st->white == Space::NoWrap && p.k != Piece::Atomic;
            if (!line.empty() && x + sw + w > cw + 0.01f && !(nowrap && x + sw + w <= cw * 1.0f)) finish(false), sw = 0;
            if (line.empty()) sw = 0;
            if (sw > 0) {
                line.push_back(Placed{(size_t)pending_space, x, sw, " "});
                x += sw;
            }
            pending_space = -1;
            if (p.k == Piece::Word && w > cw + 0.01f && cw > 0) {  // (a box as wide as its word: not broken by rounding)
                // a word longer than the line: broken anywhere
                std::string part;
                float pw = 0;
                for (size_t k = 0; k < p.text.size();) {
                    size_t a = k;
                    uint32_t cp = next_utf8(p.text, k);
                    float c = m.width(cp, p.st->family, p.st->bold, p.st->font_size);
                    if (x + pw + c > cw && !part.empty()) {
                        line.push_back(Placed{i, x, pw, part});
                        finish(false);
                        part.clear();
                        pw = 0;
                    }
                    part.append(p.text, a, k - a);
                    pw += c;
                }
                if (!part.empty()) {
                    line.push_back(Placed{i, x, pw, part});
                    x += pw;
                }
                continue;
            }
            line.push_back(Placed{i, x, w, p.k == Piece::Word ? p.text : std::string()});
            x += w;
        }
        finish(false);
        return y - cy;
    }

    bool underline_of(const Piece &p) {
        return p.st->underline;  // links are underlined by the default style sheet, and pages may remove it
    }
};

}  // namespace

LayoutResult layout(Document &doc, const LayoutConfig &cfg) {
    LayoutResult r;
    Metrics fallback;
    LayoutConfig c = cfg;
    if (!c.metrics) c.metrics = &fallback;
    Engine e(doc, c, r);
    e.run();
    return r;
}

}  // namespace web
