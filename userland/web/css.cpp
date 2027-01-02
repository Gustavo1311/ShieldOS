// Véu: CSS parser, selector matching and the cascade.
#include "css.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <unordered_map>

namespace web {

namespace {

bool sp(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f'; }

std::string strip_comments(const std::string &s) {
    std::string o;
    o.reserve(s.size());
    for (size_t i = 0; i < s.size();) {
        if (s[i] == '/' && i + 1 < s.size() && s[i + 1] == '*') {
            size_t e = s.find("*/", i + 2);
            i = e == std::string::npos ? s.size() : e + 2;
            o += ' ';
        } else if (s[i] == '"' || s[i] == '\'') {
            char q = s[i];
            o += s[i++];
            while (i < s.size() && s[i] != q) {
                if (s[i] == '\\' && i + 1 < s.size()) o += s[i++];
                o += s[i++];
            }
            if (i < s.size()) o += s[i++];
        } else o += s[i++];
    }
    return o;
}

// index of the matching close of the bracket at "open", skipping strings
size_t match_close(const std::string &s, size_t open) {
    char a = s[open], b = a == '{' ? '}' : a == '(' ? ')' : ']';
    int depth = 0;
    for (size_t i = open; i < s.size(); i++) {
        char c = s[i];
        if (c == '"' || c == '\'') {
            for (i++; i < s.size() && s[i] != c; i++)
                if (s[i] == '\\') i++;
            continue;
        }
        if (c == a) depth++;
        else if (c == b && --depth == 0) return i;
    }
    return s.size();
}

// splits at the separator outside brackets and strings
std::vector<std::string> split_top(const std::string &s, char sep) {
    std::vector<std::string> r;
    int depth = 0;
    size_t start = 0;
    for (size_t i = 0; i < s.size(); i++) {
        char c = s[i];
        if (c == '"' || c == '\'') {
            for (i++; i < s.size() && s[i] != c; i++)
                if (s[i] == '\\') i++;
            continue;
        }
        if (c == '(' || c == '[') depth++;
        else if ((c == ')' || c == ']') && depth > 0) depth--;
        else if (c == sep && depth == 0) {
            r.push_back(s.substr(start, i - start));
            start = i + 1;
        }
    }
    r.push_back(s.substr(start));
    return r;
}

// words of a value, keeping functions like rgb(1, 2, 3) together
std::vector<std::string> words(const std::string &s) {
    std::vector<std::string> r;
    size_t i = 0;
    while (i < s.size()) {
        while (i < s.size() && (sp(s[i]) || s[i] == ',')) {
            if (s[i] == ',') r.push_back(",");
            i++;
        }
        if (i >= s.size()) break;
        size_t j = i;
        while (j < s.size() && !sp(s[j]) && s[j] != ',') {
            if (s[j] == '(') {
                j = match_close(s, j) + 1;
                continue;
            }
            if (s[j] == '"' || s[j] == '\'') {
                char q = s[j];
                j++;
                while (j < s.size() && s[j] != q) j++;
                j++;
                continue;
            }
            j++;
        }
        if (j > s.size()) j = s.size();
        r.push_back(s.substr(i, j - i));
        i = j;
    }
    return r;
}

struct Named {
    const char *name;
    uint32_t rgb;
};
const Named COLORS[] = {
    {"aliceblue", 0xF0F8FF}, {"antiquewhite", 0xFAEBD7}, {"aqua", 0x00FFFF}, {"aquamarine", 0x7FFFD4}, {"azure", 0xF0FFFF}, {"beige", 0xF5F5DC},
    {"bisque", 0xFFE4C4}, {"black", 0x000000}, {"blanchedalmond", 0xFFEBCD}, {"blue", 0x0000FF}, {"blueviolet", 0x8A2BE2}, {"brown", 0xA52A2A},
    {"burlywood", 0xDEB887}, {"cadetblue", 0x5F9EA0}, {"chartreuse", 0x7FFF00}, {"chocolate", 0xD2691E}, {"coral", 0xFF7F50}, {"cornflowerblue", 0x6495ED},
    {"cornsilk", 0xFFF8DC}, {"crimson", 0xDC143C}, {"cyan", 0x00FFFF}, {"darkblue", 0x00008B}, {"darkcyan", 0x008B8B}, {"darkgoldenrod", 0xB8860B},
    {"darkgray", 0xA9A9A9}, {"darkgreen", 0x006400}, {"darkgrey", 0xA9A9A9}, {"darkkhaki", 0xBDB76B}, {"darkmagenta", 0x8B008B}, {"darkolivegreen", 0x556B2F},
    {"darkorange", 0xFF8C00}, {"darkorchid", 0x9932CC}, {"darkred", 0x8B0000}, {"darksalmon", 0xE9967A}, {"darkseagreen", 0x8FBC8F}, {"darkslateblue", 0x483D8B},
    {"darkslategray", 0x2F4F4F}, {"darkslategrey", 0x2F4F4F}, {"darkturquoise", 0x00CED1}, {"darkviolet", 0x9400D3}, {"deeppink", 0xFF1493},
    {"deepskyblue", 0x00BFFF}, {"dimgray", 0x696969}, {"dimgrey", 0x696969}, {"dodgerblue", 0x1E90FF}, {"firebrick", 0xB22222}, {"floralwhite", 0xFFFAF0},
    {"forestgreen", 0x228B22}, {"fuchsia", 0xFF00FF}, {"gainsboro", 0xDCDCDC}, {"ghostwhite", 0xF8F8FF}, {"gold", 0xFFD700}, {"goldenrod", 0xDAA520},
    {"gray", 0x808080}, {"green", 0x008000}, {"greenyellow", 0xADFF2F}, {"grey", 0x808080}, {"honeydew", 0xF0FFF0}, {"hotpink", 0xFF69B4},
    {"indianred", 0xCD5C5C}, {"indigo", 0x4B0082}, {"ivory", 0xFFFFF0}, {"khaki", 0xF0E68C}, {"lavender", 0xE6E6FA}, {"lavenderblush", 0xFFF0F5},
    {"lawngreen", 0x7CFC00}, {"lemonchiffon", 0xFFFACD}, {"lightblue", 0xADD8E6}, {"lightcoral", 0xF08080}, {"lightcyan", 0xE0FFFF},
    {"lightgoldenrodyellow", 0xFAFAD2}, {"lightgray", 0xD3D3D3}, {"lightgreen", 0x90EE90}, {"lightgrey", 0xD3D3D3}, {"lightpink", 0xFFB6C1},
    {"lightsalmon", 0xFFA07A}, {"lightseagreen", 0x20B2AA}, {"lightskyblue", 0x87CEFA}, {"lightslategray", 0x778899}, {"lightslategrey", 0x778899},
    {"lightsteelblue", 0xB0C4DE}, {"lightyellow", 0xFFFFE0}, {"lime", 0x00FF00}, {"limegreen", 0x32CD32}, {"linen", 0xFAF0E6}, {"magenta", 0xFF00FF},
    {"maroon", 0x800000}, {"mediumaquamarine", 0x66CDAA}, {"mediumblue", 0x0000CD}, {"mediumorchid", 0xBA55D3}, {"mediumpurple", 0x9370DB},
    {"mediumseagreen", 0x3CB371}, {"mediumslateblue", 0x7B68EE}, {"mediumspringgreen", 0x00FA9A}, {"mediumturquoise", 0x48D1CC},
    {"mediumvioletred", 0xC71585}, {"midnightblue", 0x191970}, {"mintcream", 0xF5FFFA}, {"mistyrose", 0xFFE4E1}, {"moccasin", 0xFFE4B5},
    {"navajowhite", 0xFFDEAD}, {"navy", 0x000080}, {"oldlace", 0xFDF5E6}, {"olive", 0x808000}, {"olivedrab", 0x6B8E23}, {"orange", 0xFFA500},
    {"orangered", 0xFF4500}, {"orchid", 0xDA70D6}, {"palegoldenrod", 0xEEE8AA}, {"palegreen", 0x98FB98}, {"paleturquoise", 0xAFEEEE},
    {"palevioletred", 0xDB7093}, {"papayawhip", 0xFFEFD5}, {"peachpuff", 0xFFDAB9}, {"peru", 0xCD853F}, {"pink", 0xFFC0CB}, {"plum", 0xDDA0DD},
    {"powderblue", 0xB0E0E6}, {"purple", 0x800080}, {"rebeccapurple", 0x663399}, {"red", 0xFF0000}, {"rosybrown", 0xBC8F8F}, {"royalblue", 0x4169E1},
    {"saddlebrown", 0x8B4513}, {"salmon", 0xFA8072}, {"sandybrown", 0xF4A460}, {"seagreen", 0x2E8B57}, {"seashell", 0xFFF5EE}, {"sienna", 0xA0522D},
    {"silver", 0xC0C0C0}, {"skyblue", 0x87CEEB}, {"slateblue", 0x6A5ACD}, {"slategray", 0x708090}, {"slategrey", 0x708090}, {"snow", 0xFFFAFA},
    {"springgreen", 0x00FF7F}, {"steelblue", 0x4682B4}, {"tan", 0xD2B48C}, {"teal", 0x008080}, {"thistle", 0xD8BFD8}, {"tomato", 0xFF6347},
    {"turquoise", 0x40E0D0}, {"violet", 0xEE82EE}, {"wheat", 0xF5DEB3}, {"white", 0xFFFFFF}, {"whitesmoke", 0xF5F5F5}, {"yellow", 0xFFFF00},
    {"yellowgreen", 0x9ACD32},
};

float num(const std::string &s, size_t &i) {
    size_t j = i;
    if (j < s.size() && (s[j] == '+' || s[j] == '-')) j++;
    while (j < s.size() && (isdigit((unsigned char)s[j]) || s[j] == '.')) j++;
    if (j < s.size() && (s[j] == 'e' || s[j] == 'E') && j + 1 < s.size() && (isdigit((unsigned char)s[j + 1]) || s[j + 1] == '-')) {
        j += 2;
        while (j < s.size() && isdigit((unsigned char)s[j])) j++;
    }
    float v = (float)atof(s.substr(i, j - i).c_str());
    i = j;
    return v;
}

float hue2rgb(float p, float q, float t) {
    if (t < 0) t += 1;
    if (t > 1) t -= 1;
    if (t < 1.f / 6) return p + (q - p) * 6 * t;
    if (t < 1.f / 2) return q;
    if (t < 2.f / 3) return p + (q - p) * (2.f / 3 - t) * 6;
    return p;
}

struct Ctx {
    float fs = 16, root = 16, vw = 400, vh = 800;
};

// one length: 12px, 1.5em, 50%, calc(100% - 2em); false when it is not a length
bool length(const std::string &v0, const Ctx &c, Length &out, bool unitless_px = false) {
    std::string v = lower(trim(v0));
    if (v == "auto") {
        out = Length::Auto();
        return true;
    }
    if (v.compare(0, 5, "calc(") == 0 || v.compare(0, 4, "min(") == 0 || v.compare(0, 4, "max(") == 0 || v.compare(0, 6, "clamp(") == 0) {
        bool is_calc = v[1] == 'a' && v[0] == 'c' && v[2] == 'l' && v[3] == 'c';
        std::string inner = v.substr(v.find('(') + 1);
        if (!inner.empty() && inner.back() == ')') inner.pop_back();
        if (!is_calc) {
            // min(), max() and clamp(): the first length is close enough for the layout
            auto parts = split_top(inner, ',');
            size_t pick = v[0] == 'c' && parts.size() == 3 ? 1 : 0;
            if (v.compare(0, 4, "min(") == 0) {
                // min(100%, 600px): the absolute one is what keeps lines short on wide pages
                for (size_t k = 0; k < parts.size(); k++)
                    if (parts[k].find('%') == std::string::npos) pick = k;
            }
            return length(parts[pick], c, out, unitless_px);
        }
        // a sum of terms; products and divisions by plain numbers
        Length acc;
        auto tw = words(inner);
        int sign = 1;
        for (size_t k = 0; k < tw.size(); k++) {
            const std::string &t = tw[k];
            if (t == "+") sign = 1;
            else if (t == "-") sign = -1;
            else if (t == "*" || t == "/") {
                if (k + 1 >= tw.size()) return false;
                float f = (float)atof(tw[++k].c_str());
                if (t == "/") f = f == 0 ? 1 : 1 / f;
                acc.px *= f;
                acc.pct *= f;
            } else {
                Length l;
                if (t[0] == '(') {
                    if (!length("calc" + t, c, l)) return false;
                } else if (!length(t, c, l, true)) return false;
                acc.px += sign * l.px;
                acc.pct += sign * l.pct;
                sign = 1;
            }
        }
        out = acc;
        return true;
    }
    size_t i = 0;
    if (v.empty() || !(isdigit((unsigned char)v[0]) || v[0] == '.' || v[0] == '-' || v[0] == '+')) return false;
    float n = num(v, i);
    std::string u = v.substr(i);
    Length l;
    if (u == "px") l.px = n;
    else if (u == "%") l.pct = n;
    else if (u == "em") l.px = n * c.fs;
    else if (u == "rem") l.px = n * c.root;
    else if (u == "ex" || u == "ch") l.px = n * c.fs * 0.5f;
    else if (u == "pt") l.px = n * 4 / 3;
    else if (u == "pc") l.px = n * 16;
    else if (u == "in") l.px = n * 96;
    else if (u == "cm") l.px = n * 96 / 2.54f;
    else if (u == "mm") l.px = n * 96 / 25.4f;
    else if (u == "q") l.px = n * 96 / 101.6f;
    else if (u == "vw" || u == "vi") l.px = n * c.vw / 100;
    else if (u == "vh" || u == "vb" || u == "dvh" || u == "svh" || u == "lvh") l.px = n * c.vh / 100;
    else if (u == "vmin") l.px = n * std::min(c.vw, c.vh) / 100;
    else if (u == "vmax") l.px = n * std::max(c.vw, c.vh) / 100;
    else if (u.empty() && (n == 0 || unitless_px)) l.px = n;
    else return false;
    if (!std::isfinite(l.px) || !std::isfinite(l.pct)) return false;
    l.px = std::max(-100000.f, std::min(100000.f, l.px));
    out = l;
    return true;
}

// ---------------- selectors ----------------

bool ident_char(char c) { return isalnum((unsigned char)c) || c == '-' || c == '_' || (unsigned char)c >= 0x80 || c == '\\'; }

std::string read_ident(const std::string &s, size_t &i) {
    std::string r;
    while (i < s.size() && ident_char(s[i])) {
        if (s[i] == '\\' && i + 1 < s.size()) {
            i++;
            if (isxdigit((unsigned char)s[i])) {  // \31 is "1"
                size_t j = i;
                while (j < s.size() && j - i < 6 && isxdigit((unsigned char)s[j])) j++;
                append_utf8(r, (uint32_t)strtoul(s.substr(i, j - i).c_str(), nullptr, 16));
                i = j;
                if (i < s.size() && s[i] == ' ') i++;
                continue;
            }
        }
        r += s[i++];
    }
    return r;
}

bool parse_nth(std::string a, int &A, int &B) {
    a = lower(trim(a));
    if (a == "odd") {
        A = 2, B = 1;
        return true;
    }
    if (a == "even") {
        A = 2, B = 0;
        return true;
    }
    a.erase(std::remove(a.begin(), a.end(), ' '), a.end());
    size_t n = a.find('n');
    if (n == std::string::npos) {
        A = 0;
        B = atoi(a.c_str());
        return true;
    }
    std::string pa = a.substr(0, n), pb = a.substr(n + 1);
    A = pa.empty() || pa == "+" ? 1 : pa == "-" ? -1 : atoi(pa.c_str());
    B = pb.empty() ? 0 : atoi(pb.c_str());
    return true;
}

bool parse_compound(const std::string &s, size_t &i, Selector::Part &p, uint32_t &spec) {
    bool any = false;
    while (i < s.size()) {
        char c = s[i];
        if (c == '*') {
            i++;
            any = true;
        } else if (c == '#') {
            i++;
            p.id = read_ident(s, i);
            spec += 1 << 16;
            any = true;
        } else if (c == '.') {
            i++;
            p.classes.push_back(read_ident(s, i));
            spec += 1 << 8;
            any = true;
        } else if (c == '[') {
            size_t e = match_close(s, i);
            std::string in = s.substr(i + 1, e - i - 1);
            i = e + 1;
            Selector::Attr a;
            size_t op = in.find_first_of("=~^$*|");
            if (op == std::string::npos) a.name = lower(trim(in));
            else {
                a.name = lower(trim(in.substr(0, op)));
                a.op = in[op] == '=' ? '=' : in[op];
                size_t val = in.find('=', op) + 1;
                std::string v = trim(in.substr(val));
                if (v.size() > 1 && (v.back() == 'i' || v.back() == 's') && sp(v[v.size() - 2])) v = trim(v.substr(0, v.size() - 1));
                if (v.size() >= 2 && (v[0] == '"' || v[0] == '\'')) v = v.substr(1, v.size() - 2);
                a.value = v;
            }
            p.attrs.push_back(a);
            spec += 1 << 8;
            any = true;
        } else if (c == ':') {
            i++;
            bool element = i < s.size() && s[i] == ':';
            if (element) i++;
            std::string name = lower(read_ident(s, i)), arg;
            if (i < s.size() && s[i] == '(') {
                size_t e = match_close(s, i);
                arg = s.substr(i + 1, e - i - 1);
                i = e + 1;
            }
            if (element || name == "before" || name == "after" || name == "first-line" || name == "first-letter" || name == "selection" ||
                name == "placeholder" || name == "marker") {
                p.never = true;
                spec += 1;
            } else if (name == "not") {
                for (auto &x : split_top(arg, ',')) {
                    auto sub = parse_selector(x);
                    if (sub) {
                        p.nots.push_back(sub);
                        spec += sub->specificity;
                    }
                }
            } else if (name == "is" || name == "where" || name == "matches" || name == "-webkit-any") {
                // only one inner selector is kept: the first one that is a single compound
                auto list = split_top(arg, ',');
                std::shared_ptr<Selector> sub = list.empty() ? nullptr : parse_selector(list[0]);
                if (sub && sub->parts.size() == 1) {
                    auto &q = sub->parts[0];
                    if (!q.tag.empty()) p.tag = q.tag;
                    if (!q.id.empty()) p.id = q.id;
                    for (auto &x : q.classes) p.classes.push_back(x);
                    for (auto &x : q.attrs) p.attrs.push_back(x);
                    if (name != "where") spec += sub->specificity;
                } else p.never = true;
            } else if (name == "nth-child" || name == "nth-of-type") {
                int A, B;
                parse_nth(arg, A, B);
                p.nth.emplace_back(A, B);
                if (name == "nth-of-type") p.pseudo.push_back("of-type");
                spec += 1 << 8;
            } else if (name == "link" || name == "any-link" || name == "first-child" || name == "last-child" || name == "only-child" || name == "root" ||
                       name == "empty" || name == "checked" || name == "disabled" || name == "enabled" || name == "first-of-type" || name == "last-of-type") {
                p.pseudo.push_back(name);
                spec += 1 << 8;
            } else {
                p.never = true;  // :hover, :focus, :visited... never true in a page nobody points at
                spec += 1 << 8;
            }
            any = true;
        } else if (ident_char(c)) {
            p.tag = lower(read_ident(s, i));
            spec += 1;
            any = true;
        } else break;
    }
    return any;
}

}  // namespace

float ComputedStyle::line() const {
    if (line_factor > 0) return line_factor * font_size;
    if (line_height > 0) return line_height;
    return font_size * 1.25f;
}

std::shared_ptr<Selector> parse_selector(const std::string &text) {
    std::string s = trim(text);
    if (s.empty()) return nullptr;
    auto sel = std::make_shared<Selector>();
    size_t i = 0;
    char comb = 0;
    while (i < s.size()) {
        Selector::Part p;
        p.comb = sel->parts.empty() ? 0 : comb;
        if (!parse_compound(s, i, p, sel->specificity)) return nullptr;
        sel->parts.push_back(std::move(p));
        if (sel->parts.size() > 32) return nullptr;
        bool ws = false;
        while (i < s.size() && sp(s[i])) {
            i++;
            ws = true;
        }
        if (i >= s.size()) break;
        if (s[i] == '>' || s[i] == '+' || s[i] == '~') {
            comb = s[i++];
            while (i < s.size() && sp(s[i])) i++;
        } else if (ws) comb = ' ';
        else return nullptr;
    }
    return sel->parts.empty() ? nullptr : sel;
}

namespace {

bool attr_match(const Selector::Attr &a, const Node *n) {
    const std::string *v = n->attr(a.name);
    if (!v) return false;
    const std::string &x = *v, &y = a.value;
    switch (a.op) {
        case 0: return true;
        case '=': return x == y || (a.name == "type" && lower(x) == lower(y));
        case '~': {
            for (auto &w : split_ws(x))
                if (w == y) return true;
            return false;
        }
        case '^': return !y.empty() && x.compare(0, y.size(), y) == 0;
        case '$': return !y.empty() && x.size() >= y.size() && x.compare(x.size() - y.size(), y.size(), y) == 0;
        case '*': return !y.empty() && x.find(y) != std::string::npos;
        case '|': return x == y || (x.size() > y.size() && x.compare(0, y.size(), y) == 0 && x[y.size()] == '-');
    }
    return false;
}

int index_of(const Node *n, bool of_type, bool from_end) {
    if (!n->parent) return 1;
    int k = 0;
    auto &kids = n->parent->kids;
    if (!from_end) {
        for (Node *s : kids) {
            if (s->type != NodeType::Element || (of_type && s->tag != n->tag)) continue;
            k++;
            if (s == n) return k;
        }
    } else {
        for (size_t i = kids.size(); i-- > 0;) {
            Node *s = kids[i];
            if (s->type != NodeType::Element || (of_type && s->tag != n->tag)) continue;
            k++;
            if (s == n) return k;
        }
    }
    return k;
}

bool part_match(const Selector::Part &p, const Node *n) {
    if (n->type != NodeType::Element || p.never) return false;
    if (!p.tag.empty() && p.tag != n->tag) return false;
    if (!p.id.empty() && n->get("id") != p.id) return false;
    for (auto &c : p.classes)
        if (!n->has_class(c)) return false;
    for (auto &a : p.attrs)
        if (!attr_match(a, n)) return false;
    bool of_type = false;
    for (auto &ps : p.pseudo) {
        if (ps == "of-type") {
            of_type = true;
            continue;
        }
        if (ps == "link" || ps == "any-link") {
            if (!((n->tag == "a" || n->tag == "area") && n->has("href"))) return false;
        } else if (ps == "first-child") {
            if (index_of(n, false, false) != 1) return false;
        } else if (ps == "last-child") {
            if (index_of(n, false, true) != 1) return false;
        } else if (ps == "only-child") {
            if (index_of(n, false, false) != 1 || index_of(n, false, true) != 1) return false;
        } else if (ps == "first-of-type") {
            if (index_of(n, true, false) != 1) return false;
        } else if (ps == "last-of-type") {
            if (index_of(n, true, true) != 1) return false;
        } else if (ps == "root") {
            if (n->tag != "html") return false;
        } else if (ps == "empty") {
            for (Node *k : n->kids)
                if (k->type == NodeType::Element || (k->type == NodeType::Text && !k->text.empty())) return false;
        } else if (ps == "checked") {
            if (!n->checked && !(n->tag == "option" && n->has("selected"))) return false;
        } else if (ps == "disabled") {
            if (!n->has("disabled")) return false;
        } else if (ps == "enabled") {
            if (n->has("disabled")) return false;
        }
    }
    for (auto &nt : p.nth) {
        int idx = index_of(n, of_type, false), A = nt.first, B = nt.second;
        if (A == 0) {
            if (idx != B) return false;
        } else if ((idx - B) % A != 0 || (idx - B) / A < 0) return false;
    }
    for (auto &x : p.nots)
        if (matches(*x, n)) return false;
    return true;
}

const Node *prev_element(const Node *n) {
    if (!n->parent) return nullptr;
    const Node *prev = nullptr;
    for (Node *s : n->parent->kids) {
        if (s == n) return prev;
        if (s->type == NodeType::Element) prev = s;
    }
    return nullptr;
}

bool match_from(const Selector &s, int k, const Node *n) {
    if (!part_match(s.parts[(size_t)k], n)) return false;
    if (k == 0) return true;
    char comb = s.parts[(size_t)k].comb;
    if (comb == '>') return n->parent && match_from(s, k - 1, n->parent);
    if (comb == '+') {
        const Node *p = prev_element(n);
        return p && match_from(s, k - 1, p);
    }
    if (comb == '~') {
        for (const Node *p = prev_element(n); p; p = prev_element(p))
            if (match_from(s, k - 1, p)) return true;
        return false;
    }
    for (const Node *p = n->parent; p && p->type == NodeType::Element; p = p->parent)
        if (match_from(s, k - 1, p)) return true;
    return false;
}

bool media_ok(const std::string &q0, const MediaEnv &env) {
    std::string q = lower(trim(q0));
    if (q.empty()) return true;
    for (auto &alt : split_top(q, ',')) {
        std::string a = trim(alt);
        bool neg = false;
        if (a.compare(0, 4, "not ") == 0) {
            neg = true;
            a = a.substr(4);
        }
        if (a.compare(0, 5, "only ") == 0) a = a.substr(5);
        bool ok = true;
        size_t i = 0;
        while (i < a.size() && ok) {
            while (i < a.size() && sp(a[i])) i++;
            if (i >= a.size()) break;
            if (a[i] == '(') {
                size_t e = match_close(a, i);
                std::string f = a.substr(i + 1, e - i - 1);
                i = e + 1;
                size_t colon = f.find(':');
                std::string name = trim(f.substr(0, colon)), val = colon == std::string::npos ? "" : trim(f.substr(colon + 1));
                Ctx c;
                Length l;
                float px = length(val, c, l) ? l.px : 0;
                if (name == "max-width") ok = env.width <= px;
                else if (name == "min-width") ok = env.width >= px;
                else if (name == "max-height") ok = env.height <= px;
                else if (name == "min-height") ok = env.height >= px;
                else if (name == "orientation") ok = val == (env.width > env.height ? "landscape" : "portrait");
                else if (name == "prefers-color-scheme") ok = val == "light";
                else if (name == "prefers-reduced-motion") ok = val == "reduce";
                else if (name == "hover" || name == "any-hover") ok = val == "none";
                else if (name == "pointer" || name == "any-pointer") ok = val == "coarse";
                else if (name == "min-resolution" || name == "max-resolution" || name == "-webkit-min-device-pixel-ratio") ok = true;
                else if (name.find("width") != std::string::npos && name.find("device") != std::string::npos)
                    ok = name.compare(0, 3, "max") == 0 ? env.width <= px : env.width >= px;
                else ok = false;
                if (f.find('<') != std::string::npos || f.find('>') != std::string::npos) {
                    // range syntax: (width <= 600px), (400px < width)
                    std::string g = f;
                    bool le = g.find("<=") != std::string::npos, ge = g.find(">=") != std::string::npos;
                    size_t opi = g.find_first_of("<>");
                    std::string left = trim(g.substr(0, opi)), right = trim(g.substr(g.find_first_not_of("<>=", opi)));
                    bool width_left = left == "width";
                    Length lv;
                    if (length(width_left ? right : left, c, lv)) {
                        float w = env.width, v = lv.px;
                        bool less = g[opi] == '<';
                        if (!width_left) less = !less;
                        ok = less ? (le || ge ? w <= v : w < v) : (le || ge ? w >= v : w > v);
                    }
                }
            } else {
                size_t j = i;
                while (j < a.size() && !sp(a[j]) && a[j] != '(') j++;
                std::string w = a.substr(i, j - i);
                i = j;
                if (w == "and") continue;
                if (w == "print" || w == "speech" || w == "tv" || w == "projection" || w == "handheld" || w == "aural" || w == "braille" || w == "embossed") ok = false;
                else if (w != "screen" && w != "all") ok = false;
            }
        }
        if (ok != neg) return true;
    }
    return false;
}

void parse_into(const std::string &s, size_t from, size_t to, const MediaEnv &env, Sheet &sheet, std::vector<std::string> *imports, int depth) {
    size_t i = from;
    while (i < to) {
        while (i < to && (sp(s[i]) || s[i] == ';')) i++;
        if (i >= to) break;
        if (s.compare(i, 4, "<!--") == 0) {
            i += 4;
            continue;
        }
        if (s.compare(i, 3, "-->") == 0) {
            i += 3;
            continue;
        }
        if (s[i] == '@') {
            size_t j = i + 1;
            while (j < to && ident_char(s[j])) j++;
            std::string at = lower(s.substr(i + 1, j - i - 1));
            size_t brace = j, semi = j;
            while (brace < to && s[brace] != '{' && s[brace] != ';') brace++;
            semi = brace;
            if (brace >= to) break;
            if (s[brace] == ';') {
                if (at == "import" && imports) {
                    std::string p = trim(s.substr(j, semi - j));
                    std::string url;
                    if (p.compare(0, 4, "url(") == 0) url = p.substr(4, p.find(')') - 4);
                    else url = p;
                    url = trim(url.substr(0, url.find_first_of(" ", url[0] == '"' || url[0] == '\'' ? url.find(url[0], 1) : 0)));
                    if (url.size() >= 2 && (url[0] == '"' || url[0] == '\'')) url = url.substr(1, url.find(url[0], 1) - 1);
                    std::string media = trim(p.substr(std::min(p.size(), p.find_last_of(")\"'") + 1)));
                    if (media_ok(media, env) && imports->size() < 16) imports->push_back(url);
                }
                i = semi + 1;
                continue;
            }
            size_t close = match_close(s, brace);
            if (close > to) close = to;
            if (depth < 8) {
                if (at == "media" && media_ok(s.substr(j, brace - j), env)) parse_into(s, brace + 1, close, env, sheet, nullptr, depth + 1);
                else if (at == "supports" || at == "layer" || at == "container" || at == "document" || at == "-moz-document")
                    parse_into(s, brace + 1, close, env, sheet, nullptr, depth + 1);
            }
            i = close + 1;
            continue;
        }
        size_t brace = i;
        while (brace < to && s[brace] != '{') {
            if (s[brace] == '"' || s[brace] == '\'') {
                char q = s[brace++];
                while (brace < to && s[brace] != q) brace++;
            }
            brace++;
        }
        if (brace >= to) break;
        size_t close = match_close(s, brace);
        if (close > to) close = to;
        Rule r;
        for (auto &x : split_top(s.substr(i, brace - i), ',')) {
            auto sel = parse_selector(x);
            if (sel) r.selectors.push_back(sel);
        }
        std::string block = s.substr(brace + 1, close - brace - 1);
        // nested rules (CSS nesting) are dropped; the declarations around them stay
        if (block.find('{') != std::string::npos) {
            std::string flat;
            for (size_t k = 0; k < block.size(); k++) {
                if (block[k] == '{') {
                    size_t e = match_close(block, k);
                    size_t back = flat.find_last_of(";");
                    flat = back == std::string::npos ? std::string() : flat.substr(0, back + 1);
                    k = e;
                    continue;
                }
                flat += block[k];
            }
            block = flat;
        }
        r.decls = parse_decls(block);
        if (!r.selectors.empty() && !r.decls.empty() && sheet.rules.size() < 50000) {
            r.order = sheet.rules.size();
            sheet.rules.push_back(std::move(r));
        }
        i = close + 1;
    }
}

}  // namespace

bool matches(const Selector &s, const Node *n) { return !s.parts.empty() && match_from(s, (int)s.parts.size() - 1, n); }

std::vector<Decl> parse_decls(const std::string &block) {
    std::vector<Decl> r;
    for (auto &d : split_top(block, ';')) {
        size_t colon = d.find(':');
        if (colon == std::string::npos) continue;
        Decl x;
        x.prop = trim(d.substr(0, colon));
        if (x.prop.compare(0, 2, "--") != 0) x.prop = lower(x.prop);
        x.value = trim(d.substr(colon + 1));
        size_t bang = x.value.rfind('!');
        if (bang != std::string::npos && lower(trim(x.value.substr(bang + 1))) == "important") {
            x.important = true;
            x.value = trim(x.value.substr(0, bang));
        }
        if (!x.prop.empty() && r.size() < 1000) r.push_back(std::move(x));
    }
    return r;
}

Sheet parse_css(const std::string &css, const MediaEnv &env, std::vector<std::string> *imports) {
    Sheet sh;
    std::string s = strip_comments(css.size() > (4u << 20) ? css.substr(0, 4u << 20) : css);
    parse_into(s, 0, s.size(), env, sh, imports, 0);
    return sh;
}

// light-dark(a, b): pages are white paper here, so the light one
std::string light_dark(const std::string &v) {
    size_t at = lower(v).find("light-dark(");
    if (at == std::string::npos) return v;
    size_t i = at + 11, depth = 0, comma = std::string::npos, end = std::string::npos;
    for (; i < v.size(); i++) {
        if (v[i] == '(') depth++;
        else if (v[i] == ')') {
            if (depth == 0) {
                end = i;
                break;
            }
            depth--;
        } else if (v[i] == ',' && depth == 0 && comma == std::string::npos) comma = i;
    }
    if (end == std::string::npos || comma == std::string::npos) return v;
    return light_dark(v.substr(0, at) + trim(v.substr(at + 11, comma - at - 11)) + v.substr(end + 1));
}

bool parse_color(const std::string &v0, uint32_t &out, uint32_t current) {
    std::string v = lower(trim(v0));
    if (v.empty()) return false;
    if (v == "transparent") {
        out = 0;
        return true;
    }
    if (v == "currentcolor") {
        out = current;
        return true;
    }
    if (v[0] == '#') {
        std::string h = v.substr(1);
        for (char c : h)
            if (!isxdigit((unsigned char)c)) return false;
        auto hx = [&](size_t i, size_t n) { return (uint32_t)strtoul(h.substr(i, n).c_str(), nullptr, 16); };
        uint32_t r, g, b, a = 255;
        if (h.size() == 3 || h.size() == 4) {
            r = hx(0, 1) * 17, g = hx(1, 1) * 17, b = hx(2, 1) * 17;
            if (h.size() == 4) a = hx(3, 1) * 17;
        } else if (h.size() == 6 || h.size() == 8) {
            r = hx(0, 2), g = hx(2, 2), b = hx(4, 2);
            if (h.size() == 8) a = hx(6, 2);
        } else return false;
        out = a << 24 | r << 16 | g << 8 | b;
        return true;
    }
    size_t paren = v.find('(');
    if (paren != std::string::npos) {
        std::string fn = v.substr(0, paren), in = v.substr(paren + 1);
        if (!in.empty() && in.back() == ')') in.pop_back();
        for (char &c : in)
            if (c == ',' || c == '/') c = ' ';
        auto w = split_ws(in);
        if (w.size() < 3) return false;
        auto comp = [&](const std::string &x, float scale) {
            size_t i = 0;
            float n = num(x, i);
            if (i < x.size() && x[i] == '%') return n * scale / 100;
            return n;
        };
        float a = w.size() > 3 ? comp(w[3], 1) : 1;
        if (w.size() > 3 && w[3].find('%') == std::string::npos && a > 1) a = 1;
        a = std::max(0.f, std::min(1.f, a));
        float r, g, b;
        if (fn == "rgb" || fn == "rgba") {
            r = comp(w[0], 255), g = comp(w[1], 255), b = comp(w[2], 255);
        } else if (fn == "hsl" || fn == "hsla") {
            size_t i = 0;
            float hh = num(w[0], i);
            if (w[0].find("turn") != std::string::npos) hh *= 360;
            hh = std::fmod(std::fmod(hh, 360) + 360, 360) / 360;
            float s = comp(w[1], 1), l = comp(w[2], 1);
            if (w[1].find('%') != std::string::npos) s = std::min(1.f, std::max(0.f, s));
            if (w[2].find('%') != std::string::npos) l = std::min(1.f, std::max(0.f, l));
            if (s == 0) r = g = b = l * 255;
            else {
                float q = l < 0.5f ? l * (1 + s) : l + s - l * s, p = 2 * l - q;
                r = hue2rgb(p, q, hh + 1.f / 3) * 255, g = hue2rgb(p, q, hh) * 255, b = hue2rgb(p, q, hh - 1.f / 3) * 255;
            }
        } else return false;
        auto cl = [](float x) { return (uint32_t)std::max(0.f, std::min(255.f, x + 0.5f)); };
        out = cl(a * 255) << 24 | cl(r) << 16 | cl(g) << 8 | cl(b);
        return true;
    }
    const Named *lo = COLORS, *hi = COLORS + sizeof COLORS / sizeof COLORS[0];
    auto it = std::lower_bound(lo, hi, v, [](const Named &n, const std::string &k) { return strcmp(n.name, k.c_str()) < 0; });
    if (it != hi && v == it->name) {
        out = 0xFF000000 | it->rgb;
        return true;
    }
    // system colors
    if (v == "canvas" || v == "window" || v == "field" || v == "buttonface") {
        out = 0xFFFFFFFF;
        return true;
    }
    if (v == "canvastext" || v == "windowtext" || v == "fieldtext" || v == "buttontext") {
        out = 0xFF000000;
        return true;
    }
    if (v == "linktext") {
        out = 0xFF0B57D0;
        return true;
    }
    return false;
}

const Sheet &default_sheet() {
    static const Sheet sheet = parse_css(R"CSS(
html, address, blockquote, body, dd, div, dl, dt, fieldset, form, frame, frameset, h1, h2, h3, h4, h5, h6, noframes, ol, p, ul, center, dir, hr,
menu, pre, article, aside, footer, header, hgroup, main, nav, section, figure, figcaption, details, summary, legend, dialog, search, address, listing,
xmp, plaintext, optgroup { display: block }
li { display: list-item }
head, script, style, link, meta, title, template, base, area, datalist, param, source, track, noembed, noframes, rp, math, map, [hidden],
input[type=hidden], dialog:not([open]), slot { display: none }
table { display: table; border-collapse: separate }
tr { display: table-row }
td, th { display: table-cell; padding: 2px 4px; vertical-align: middle }
thead, tbody, tfoot { display: table-row-group }
caption { display: table-caption; text-align: center }
col, colgroup { display: table-column }
th { font-weight: bold; text-align: center }
body { margin: 8px; line-height: 1.4 }
p, dl, multicol { margin: 1em 0 }
blockquote, figure { margin: 1em 20px }
h1 { font-size: 2em; margin: .67em 0; font-weight: bold; line-height: 1.2 }
h2 { font-size: 1.5em; margin: .83em 0; font-weight: bold; line-height: 1.2 }
h3 { font-size: 1.17em; margin: 1em 0; font-weight: bold; line-height: 1.25 }
h4 { margin: 1.33em 0; font-weight: bold }
h5 { font-size: .83em; margin: 1.67em 0; font-weight: bold }
h6 { font-size: .67em; margin: 2.33em 0; font-weight: bold }
ul, menu, dir { margin: 1em 0; padding-left: 28px; list-style-type: disc }
ol { margin: 1em 0; padding-left: 28px; list-style-type: decimal }
ul ul, ol ul, menu ul { list-style-type: circle }
ul ul ul, ul ol ul, ol ul ul { list-style-type: square }
ul ul, ul ol, ol ul, ol ol { margin-top: 0; margin-bottom: 0 }
dd { margin-left: 28px }
b, strong { font-weight: bold }
i, em, cite, var, dfn, address { font-style: italic }
u, ins { text-decoration: underline }
s, strike, del { text-decoration: line-through }
a:link { color: #0b57d0; text-decoration: underline }
code, kbd, samp, tt, pre, listing, xmp, plaintext { font-family: monospace }
pre, listing, xmp, plaintext { white-space: pre; margin: 1em 0 }
textarea { white-space: pre-wrap }
small { font-size: smaller }
big { font-size: larger }
sub { vertical-align: sub; font-size: smaller }
sup { vertical-align: super; font-size: smaller }
hr { border-top: 1px solid #999; margin: .5em 0 }
center { text-align: center }
mark { background-color: yellow; color: black }
img, input, select, textarea, button, video, iframe, canvas, object, embed, audio, meter, progress { display: inline-block }
button { padding: 2px 8px; border: 1px solid #767676; background-color: #efefef; text-align: center }
fieldset { margin: 0 2px; padding: .35em .75em .625em; border: 2px solid #c0c0c0 }
legend { padding: 0 2px }
nobr { white-space: nowrap }
summary { font-weight: bold }
abbr[title], acronym[title] { text-decoration: underline }
ruby { display: inline }
rt { font-size: 50% }
)CSS",
                                         MediaEnv());
    return sheet;
}

// ---------------- cascade ----------------

namespace {

struct Applier {
    const MediaEnv &env;
    float root_fs = 16;

    std::string subst(const std::string &v, const ComputedStyle &s, int depth = 0) {
        size_t p = v.find("var(");
        if (p == std::string::npos || depth > 8) return v;
        size_t e = match_close(v, p + 3);
        std::string in = v.substr(p + 4, e - p - 4);
        auto parts = split_top(in, ',');
        std::string name = trim(parts[0]), rep;
        bool found = false;
        if (s.vars) {
            auto it = s.vars->find(name);
            if (it != s.vars->end()) {
                rep = it->second;
                found = true;
            }
        }
        if (!found && parts.size() > 1) rep = trim(in.substr(in.find(',') + 1));
        std::string out = v.substr(0, p) + subst(rep, s, depth + 1) + (e < v.size() ? v.substr(e + 1) : "");
        return subst(out, s, depth + 1);
    }

    Ctx ctx(const ComputedStyle &s) const {
        Ctx c;
        c.fs = s.font_size;
        c.root = root_fs;
        c.vw = env.width;
        c.vh = env.height;
        return c;
    }

    static Family family(const std::string &v) {
        std::string f = lower(v);
        if (f.find("mono") != std::string::npos || f.find("courier") != std::string::npos || f.find("consolas") != std::string::npos ||
            f.find("menlo") != std::string::npos || f.find("monaco") != std::string::npos)
            return Family::Mono;
        auto list = split_top(f, ',');
        for (auto &x : list) {
            std::string n = trim(x);
            if (n.size() >= 2 && (n[0] == '"' || n[0] == '\'')) n = n.substr(1, n.size() - 2);
            if (n == "sans-serif" || n.find("sans") != std::string::npos || n.find("arial") != std::string::npos || n.find("helvetica") != std::string::npos ||
                n.find("verdana") != std::string::npos || n.find("roboto") != std::string::npos || n == "system-ui" || n.find("segoe") != std::string::npos ||
                n.find("-apple-system") != std::string::npos || n.find("tahoma") != std::string::npos)
                return Family::Sans;
            if (n == "serif" || n.find("times") != std::string::npos || n.find("georgia") != std::string::npos || n.find("garamond") != std::string::npos ||
                n.find("cambria") != std::string::npos || n.find("palatino") != std::string::npos || n.find("book") != std::string::npos)
                return Family::Serif;
        }
        return Family::Sans;
    }

    bool font_size(const std::string &v, ComputedStyle &s, const ComputedStyle &parent) {
        static const struct {
            const char *k;
            float px;
        } keys[] = {{"xx-small", 9}, {"x-small", 10}, {"small", 13}, {"medium", 16}, {"large", 18}, {"x-large", 24}, {"xx-large", 32}, {"xxx-large", 48}};
        std::string l = lower(v);
        for (auto &k : keys)
            if (l == k.k) {
                s.font_size = k.px;
                return true;
            }
        if (l == "smaller") {
            s.font_size = parent.font_size / 1.2f;
            return true;
        }
        if (l == "larger") {
            s.font_size = parent.font_size * 1.2f;
            return true;
        }
        Ctx c = ctx(parent);
        Length len;
        if (!length(v, c, len)) return false;
        float px = len.px + len.pct * parent.font_size / 100;
        if (px < 0) return false;
        s.font_size = std::min(px, 200.f);
        return true;
    }

    void line_height(const std::string &v, ComputedStyle &s) {
        std::string l = lower(trim(v));
        if (l == "normal") {
            s.line_height = -1, s.line_factor = 0;
            return;
        }
        size_t i = 0;
        float n = num(l, i);
        if (i == l.size() && i > 0) {
            s.line_factor = std::max(0.f, std::min(n, 10.f));
            s.line_height = -1;
            return;
        }
        Length len;
        if (length(l, ctx(s), len)) {
            s.line_height = std::max(0.f, std::min(len.px + len.pct * s.font_size / 100, 500.f));
            s.line_factor = 0;
        }
    }

    bool weight(const std::string &v, ComputedStyle &s, const ComputedStyle &parent) {
        std::string l = lower(v);
        if (l == "bold" || l == "bolder") s.bold = true;
        else if (l == "normal" || l == "lighter") s.bold = false;
        else if (!l.empty() && isdigit((unsigned char)l[0])) s.bold = atoi(l.c_str()) >= 600;
        else return false;
        return true;
    }

    void box4(const std::string &v, Length out[4], const ComputedStyle &s, bool allow_auto) {
        auto w = words(v);
        std::vector<Length> l;
        for (auto &x : w) {
            if (x == ",") continue;
            Length len;
            if (!length(x, ctx(s), len) || (len.autom && !allow_auto)) return;
            l.push_back(len);
        }
        if (l.empty() || l.size() > 4) return;
        if (l.size() == 1) out[0] = out[1] = out[2] = out[3] = l[0];
        else if (l.size() == 2) out[0] = out[2] = l[0], out[1] = out[3] = l[1];
        else if (l.size() == 3) out[0] = l[0], out[1] = out[3] = l[1], out[2] = l[2];
        else out[0] = l[0], out[1] = l[1], out[2] = l[2], out[3] = l[3];
    }

    void border_side(const std::string &v, ComputedStyle &s, int side) {
        float width = 3;  // "medium"
        bool on = true, width_set = false;
        uint32_t color = s.color;
        for (auto &x : words(v)) {
            std::string l = lower(x);
            Length len;
            uint32_t c;
            if (l == "none" || l == "hidden") on = false;
            else if (l == "solid" || l == "dashed" || l == "dotted" || l == "double" || l == "groove" || l == "ridge" || l == "inset" || l == "outset") on = true;
            else if (l == "thin") width = 1, width_set = true;
            else if (l == "medium") width = 3, width_set = true;
            else if (l == "thick") width = 5, width_set = true;
            else if (length(l, ctx(s), len)) width = len.px, width_set = true;
            else if (parse_color(l, c, s.color)) color = c;
        }
        (void)width_set;
        for (int k = 0; k < 4; k++) {
            if (side >= 0 && k != side) continue;
            s.border_on[k] = on;
            s.border[k] = on ? std::max(0.f, std::min(width, 50.f)) : 0;
            s.border_color[k] = color;
        }
    }

    static void reset_bg(ComputedStyle &s) {
        s.bg_image.clear();
        s.bg_pos[0] = s.bg_pos[1] = Length();
        s.bg_size = 0;
        s.bg_w = s.bg_h = Length::Auto();
        s.bg_rx = s.bg_ry = true;
    }

    // the address inside url(...) (quotes off); "" for none, gradients and the rest
    static std::string css_url(const std::string &v) {
        size_t a = lower(v).find("url(");
        if (a == std::string::npos) return "";
        size_t b = match_close(v, a + 3);
        if (b == std::string::npos || b <= a + 4) return "";
        std::string u = trim(v.substr(a + 4, b - a - 4));
        if (u.size() >= 2 && (u[0] == '"' || u[0] == '\'') && u.back() == u[0]) u = u.substr(1, u.size() - 2);
        return trim(u);
    }

    // "right 10px top", "center", "50% 0", "-20px -40px"
    void bg_position(ComputedStyle &s, const std::vector<std::string> &w) {
        Length out[2];
        out[0].pct = out[1].pct = 0;
        int axis_next = 0;
        bool set[2] = {false, false};
        for (size_t i = 0; i < w.size() && i < 4; i++) {
            const std::string &x = w[i];
            int axis;
            Length l;
            if (x == "left" || x == "right") axis = 0, l.pct = x == "left" ? 0 : 100;
            else if (x == "top" || x == "bottom") axis = 1, l.pct = x == "top" ? 0 : 100;
            else if (x == "center") axis = set[0] ? 1 : axis_next, l.pct = 50;
            else if (length(x, ctx(s), l)) {
                // an offset after a keyword: "right 10px" is 10px from the right
                if (i > 0 && (w[i - 1] == "right" || w[i - 1] == "bottom")) {
                    int a = w[i - 1] == "right" ? 0 : 1;
                    out[a].pct = 100;
                    out[a].px = -l.px;
                    continue;
                }
                if (i > 0 && (w[i - 1] == "left" || w[i - 1] == "top")) {
                    out[w[i - 1] == "left" ? 0 : 1].px = l.px;
                    continue;
                }
                axis = set[0] ? 1 : 0;
            } else continue;
            out[axis] = l;
            set[axis] = true;
            axis_next = axis == 0 ? 1 : 0;
        }
        if (set[0] && !set[1] && w.size() == 1) out[1].pct = 50;  // "left": centered down
        if (set[1] && !set[0] && w.size() == 1) out[0].pct = 50;
        s.bg_pos[0] = out[0];
        s.bg_pos[1] = out[1];
    }

    void bg_sizes(ComputedStyle &s, const std::vector<std::string> &w) {
        if (w.empty()) return;
        if (w[0] == "cover") s.bg_size = 1;
        else if (w[0] == "contain") s.bg_size = 2;
        else {
            Length a = Length::Auto(), b = Length::Auto();
            if (!length(w[0], ctx(s), a)) return;
            if (w.size() > 1 && !length(w[1], ctx(s), b)) b = Length::Auto();
            s.bg_size = a.autom && b.autom ? 0 : 3;
            s.bg_w = a;
            s.bg_h = b;
        }
    }

    void apply(ComputedStyle &s, const ComputedStyle &parent, const std::string &prop, const std::string &value0) {
        std::string value = value0.find("var(") != std::string::npos ? trim(subst(value0, s)) : value0;
        value = light_dark(value);
        std::string v = lower(value);
        if (v.empty()) return;
        static const ComputedStyle initial;
        bool inherit = v == "inherit", init = v == "initial" || v == "revert" || v == "revert-layer";
        if (v == "unset") {
            static const char *inherited[] = {"color", "font-size", "font-weight", "font-style", "font-family", "line-height", "text-align", "white-space",
                                              "list-style-type", "text-transform", "visibility"};
            inherit = false;
            for (auto x : inherited) inherit |= prop == x;
            init = !inherit;
        }
        Length len;
        uint32_t c;
        if (prop == "display") {
            if (inherit) s.display = parent.display;
            else if (init) s.display = Display::Inline;
            else if (v == "none") s.display = Display::None;
            else if (v == "block" || v == "flex" || v == "grid" || v == "flow-root" || v == "-webkit-box" || v == "-webkit-flex" || v == "-ms-flexbox" || v == "run-in")
                s.display = Display::Block;
            else if (v == "inline") s.display = Display::Inline;
            else if (v == "inline-block" || v == "inline-flex" || v == "inline-grid" || v == "inline-table" || v == "-webkit-inline-box") s.display = Display::InlineBlock;
            else if (v == "list-item") s.display = Display::ListItem;
            else if (v == "table") s.display = Display::Table;
            else if (v == "table-row") s.display = Display::TableRow;
            else if (v == "table-cell") s.display = Display::TableCell;
            else if (v == "table-row-group" || v == "table-header-group" || v == "table-footer-group") s.display = Display::TableGroup;
            else if (v == "table-caption") s.display = Display::TableCaption;
            else if (v == "table-column" || v == "table-column-group") s.display = Display::TableColumn;
            else if (v == "contents") s.display = Display::Inline;
        } else if (prop == "color") {
            if (inherit) s.color = parent.color;
            else if (init) s.color = 0xFF000000;
            else if (parse_color(value, c, parent.color)) s.color = c;
        } else if (prop == "background-color") {
            if (init) s.background = 0;
            else if (parse_color(value, c, s.color)) s.background = c;
        } else if (prop == "background") {
            s.background = 0;
            reset_bg(s);
            if (init || inherit) return;
            auto layers = split_top(value, ',');  // several layers: the last one has the color, the first is on top
            for (auto &x : words(layers.back()))
                if (parse_color(x, c, s.color)) s.background = c;
            for (auto &layer : layers) {
                std::string u = css_url(layer);
                if (u.empty()) continue;
                s.bg_image = u;
                std::vector<std::string> pos, size;
                bool after_slash = false;
                for (auto &x0 : words(layer)) {
                    std::string x = lower(x0);
                    size_t sl = x.find('/');
                    if (x.compare(0, 4, "url(") != 0 && sl != std::string::npos) {  // "center/cover", "0 0/20px"
                        if (sl > 0) pos.push_back(x.substr(0, sl));
                        after_slash = true;
                        if (sl + 1 < x.size()) size.push_back(x.substr(sl + 1));
                        continue;
                    }
                    if (x.compare(0, 4, "url(") == 0 || parse_color(x, c, s.color)) continue;
                    if (x == "no-repeat") s.bg_rx = s.bg_ry = false;
                    else if (x == "repeat-x") s.bg_ry = false;
                    else if (x == "repeat-y") s.bg_rx = false;
                    else if (x == "repeat" || x == "space" || x == "round") s.bg_rx = s.bg_ry = true;
                    else if (after_slash) size.push_back(x);
                    else if (x == "left" || x == "right" || x == "top" || x == "bottom" || x == "center" || length(x, ctx(s), len)) pos.push_back(x);
                }
                bg_position(s, pos);
                bg_sizes(s, size);
                break;  // the top layer only
            }
        } else if (prop == "background-image") {
            s.bg_image = init ? "" : css_url(split_top(value, ',')[0]);
        } else if (prop == "background-position") {
            if (init) s.bg_pos[0] = s.bg_pos[1] = Length();
            else bg_position(s, words(lower(split_top(value, ',')[0])));
        } else if (prop == "background-position-x" || prop == "background-position-y") {
            std::vector<std::string> w = words(lower(value));
            if (!w.empty()) {
                Length l;
                std::string x = w[0];
                if (x == "left" || x == "top") l.pct = 0;
                else if (x == "center") l.pct = 50;
                else if (x == "right" || x == "bottom") l.pct = 100;
                else if (!length(x, ctx(s), l)) return;
                s.bg_pos[prop == "background-position-x" ? 0 : 1] = l;
            }
        } else if (prop == "background-size") {
            if (init) s.bg_size = 0, s.bg_w = s.bg_h = Length::Auto();
            else bg_sizes(s, words(lower(split_top(value, ',')[0])));
        } else if (prop == "background-repeat") {
            std::string x = lower(trim(split_top(value, ',')[0]));
            s.bg_rx = s.bg_ry = true;
            if (x == "no-repeat" || x == "no-repeat no-repeat") s.bg_rx = s.bg_ry = false;
            else if (x == "repeat-x" || x == "repeat no-repeat") s.bg_ry = false;
            else if (x == "repeat-y" || x == "no-repeat repeat") s.bg_rx = false;
        } else if (prop == "font-size") {
            if (inherit || init) s.font_size = inherit ? parent.font_size : 16;
            else font_size(value, s, parent);
        } else if (prop == "font-weight") {
            if (inherit || init) s.bold = inherit && parent.bold;
            else weight(value, s, parent);
        } else if (prop == "font-style") {
            s.italic = !init && (inherit ? parent.italic : (v == "italic" || v.compare(0, 7, "oblique") == 0));
        } else if (prop == "font-family") {
            if (inherit || init) s.family = inherit ? parent.family : Family::Sans;
            else s.family = family(value);
        } else if (prop == "font") {
            // [style] [weight] size[/line-height] family
            auto w = words(value);
            if (w.size() == 1 && (v == "inherit" || v == "initial")) return;
            size_t k = 0;
            s.bold = false;
            s.italic = false;
            for (; k < w.size(); k++) {
                std::string l = lower(w[k]);
                if (l == "italic" || l == "oblique") s.italic = true;
                else if (l == "normal" || l == "small-caps") continue;
                else if (weight(l, s, parent) && !(isdigit((unsigned char)l[0]) && l.size() > 3 && !isdigit((unsigned char)l[3]))) continue;
                else break;
            }
            if (k >= w.size()) return;
            std::string size = w[k], lh;
            size_t slash = size.find('/');
            if (slash != std::string::npos) {
                lh = size.substr(slash + 1);
                size = size.substr(0, slash);
            } else if (k + 1 < w.size() && w[k + 1][0] == '/') {
                lh = w[k + 1].substr(1);
                k++;
                if (lh.empty() && k + 1 < w.size()) lh = w[++k];
            }
            if (!font_size(size, s, parent)) return;
            if (!lh.empty()) line_height(lh, s);
            else s.line_height = -1, s.line_factor = 0;
            std::string fam;
            for (k++; k < w.size(); k++) fam += w[k] + " ";
            if (!fam.empty()) s.family = family(fam);
        } else if (prop == "line-height") {
            if (inherit) s.line_height = parent.line_height, s.line_factor = parent.line_factor;
            else if (init) s.line_height = -1, s.line_factor = 0;
            else line_height(value, s);
        } else if (prop == "text-align") {
            if (inherit) s.align = parent.align;
            else if (v == "center" || v == "-webkit-center" || v == "-moz-center") s.align = Align::Center;
            else if (v == "right" || v == "end" || v == "-webkit-right") s.align = Align::Right;
            else if (v == "justify") s.align = Align::Justify;
            else s.align = Align::Left;
        } else if (prop == "text-decoration" || prop == "text-decoration-line") {
            s.underline = v.find("underline") != std::string::npos;
            s.strike = v.find("line-through") != std::string::npos;
        } else if (prop == "text-transform") {
            s.transform = inherit ? parent.transform : v == "uppercase" ? Transform::Upper : v == "lowercase" ? Transform::Lower : v == "capitalize" ? Transform::Capitalize : Transform::None;
        } else if (prop == "white-space" || prop == "white-space-collapse" || prop == "text-wrap") {
            if (prop == "text-wrap") {
                if (v == "nowrap") s.white = Space::NoWrap;
                return;
            }
            if (inherit) s.white = parent.white;
            else if (v == "pre") s.white = Space::Pre;
            else if (v == "nowrap") s.white = Space::NoWrap;
            else if (v == "pre-wrap" || v == "break-spaces" || v == "preserve") s.white = Space::PreWrap;
            else if (v == "pre-line" || v == "preserve-breaks") s.white = Space::PreLine;
            else s.white = Space::Normal;
        } else if (prop == "list-style-type" || prop == "list-style") {
            ListStyle ls = s.list;
            for (auto &x : words(v)) {
                if (x == "none") ls = ListStyle::None;
                else if (x == "disc") ls = ListStyle::Disc;
                else if (x == "circle") ls = ListStyle::Circle;
                else if (x == "square") ls = ListStyle::Square;
                else if (x == "decimal" || x == "decimal-leading-zero") ls = ListStyle::Decimal;
                else if (x == "lower-alpha" || x == "lower-latin") ls = ListStyle::LowerAlpha;
                else if (x == "upper-alpha" || x == "upper-latin") ls = ListStyle::UpperAlpha;
                else if (x == "lower-roman") ls = ListStyle::LowerRoman;
                else if (x == "upper-roman") ls = ListStyle::UpperRoman;
                else if (x == "inherit") ls = parent.list;
            }
            s.list = ls;
        } else if (prop == "visibility") {
            s.hidden = inherit ? parent.hidden : (v == "hidden" || v == "collapse");
        } else if (prop == "vertical-align") {
            s.valign = v == "top" || v == "text-top" ? VAlign::Top : v == "middle" ? VAlign::Middle : v == "bottom" || v == "text-bottom" ? VAlign::Bottom
                       : v == "sub" ? VAlign::Sub : v == "super" ? VAlign::Super : VAlign::Baseline;
        } else if (prop == "margin") {
            if (init) box4("0", s.margin, s, true);
            else box4(value, s.margin, s, true);
        } else if (prop == "padding") {
            box4(init ? "0" : value, s.padding, s, false);
        } else if (prop.compare(0, 7, "margin-") == 0 || prop.compare(0, 8, "padding-") == 0) {
            bool m = prop[0] == 'm';
            std::string side = prop.substr(m ? 7 : 8);
            Length *arr = m ? s.margin : s.padding;
            Length l = Length::Px(0);
            if (!init && !length(value, ctx(s), l)) return;
            if (!m && l.autom) return;
            if (side == "top" || side == "block-start") arr[0] = l;
            else if (side == "right" || side == "inline-end") arr[1] = l;
            else if (side == "bottom" || side == "block-end") arr[2] = l;
            else if (side == "left" || side == "inline-start") arr[3] = l;
            else if (side == "block") arr[0] = arr[2] = l;
            else if (side == "inline") arr[1] = arr[3] = l;
        } else if (prop.compare(0, 6, "border") == 0 && (s.border_set = true, false)) {  // the page drew the border itself (or took it away)
        } else if (prop == "border") {
            border_side(value, s, -1);
        } else if (prop == "border-top" || prop == "border-right" || prop == "border-bottom" || prop == "border-left") {
            int side = prop == "border-top" ? 0 : prop == "border-right" ? 1 : prop == "border-bottom" ? 2 : 3;
            border_side(value, s, side);
        } else if (prop == "border-width" || prop == "border-style" || prop == "border-color") {
            auto w = words(value);
            std::vector<std::string> vals;
            for (auto &x : w)
                if (x != ",") vals.push_back(x);
            if (vals.empty() || vals.size() > 4) return;
            std::string four[4];
            if (vals.size() == 1) four[0] = four[1] = four[2] = four[3] = vals[0];
            else if (vals.size() == 2) four[0] = four[2] = vals[0], four[1] = four[3] = vals[1];
            else if (vals.size() == 3) four[0] = vals[0], four[1] = four[3] = vals[1], four[2] = vals[2];
            else for (int k = 0; k < 4; k++) four[k] = vals[(size_t)k];
            for (int k = 0; k < 4; k++) {
                std::string l = lower(four[k]);
                if (prop == "border-width") {
                    if (l == "thin") s.border[k] = 1;
                    else if (l == "medium") s.border[k] = 3;
                    else if (l == "thick") s.border[k] = 5;
                    else if (length(l, ctx(s), len)) s.border[k] = std::max(0.f, std::min(len.px, 50.f));
                } else if (prop == "border-style") {
                    s.border_on[k] = l != "none" && l != "hidden";
                } else if (parse_color(l, c, s.color)) s.border_color[k] = c;
            }
        } else if (prop.compare(0, 7, "border-") == 0 && (prop.find("-width") != std::string::npos || prop.find("-style") != std::string::npos || prop.find("-color") != std::string::npos)) {
            std::string side = prop.substr(7, prop.rfind('-') - 7), what = prop.substr(prop.rfind('-') + 1);
            int k = side == "top" ? 0 : side == "right" ? 1 : side == "bottom" ? 2 : side == "left" ? 3 : -1;
            if (k < 0) return;
            if (what == "width") {
                if (v == "thin") s.border[k] = 1;
                else if (v == "medium") s.border[k] = 3;
                else if (v == "thick") s.border[k] = 5;
                else if (length(v, ctx(s), len)) s.border[k] = std::max(0.f, std::min(len.px, 50.f));
            } else if (what == "style") s.border_on[k] = v != "none" && v != "hidden";
            else if (parse_color(v, c, s.color)) s.border_color[k] = c;
        } else if (prop == "width" || prop == "height" || prop == "max-width" || prop == "min-height" || prop == "min-width" || prop == "inline-size" ||
                   prop == "max-inline-size") {
            Length l = Length::Auto();
            if (!init && v != "none" && v != "fit-content" && v != "max-content" && v != "min-content" && v != "-webkit-fill-available" && v != "stretch" &&
                !length(value, ctx(s), l))
                return;
            if (prop == "width" || prop == "inline-size") s.width = l;
            else if (prop == "height") s.height = l;
            else if (prop == "max-width" || prop == "max-inline-size") s.max_width = l;
            else if (prop == "min-height") s.min_height = l;
            else s.min_width = l;
        } else if (prop == "border-radius") {
            Length l;
            std::string first = words(value).empty() ? "" : words(value)[0];
            first = first.substr(0, first.find('/'));
            if (init) s.radius = Length();
            else if (length(first, ctx(s), l) && !l.autom) s.radius = l;
        } else if (prop == "float") {
            s.floated = v == "left" || v == "right" || v == "inline-start" || v == "inline-end";
        } else if (prop == "box-sizing") {
            s.border_box = inherit ? parent.border_box : v == "border-box";
        } else if (prop == "align-items") {
            s.center_items = v == "center";
        } else if (prop == "position") {
            s.position = v == "relative" ? Position::Relative : v == "absolute" ? Position::Absolute : v == "fixed" ? Position::Fixed : Position::Static;
        } else if (prop == "top" || prop == "right" || prop == "bottom" || prop == "left") {
            int k = prop == "top" ? 0 : prop == "right" ? 1 : prop == "bottom" ? 2 : 3;
            Length l;
            if (init) s.inset[k] = Length::Auto();
            else if (length(value, ctx(s), l)) s.inset[k] = l;
        } else if (prop == "inset") {
            if (init) box4("auto", s.inset, s, true);
            else box4(value, s.inset, s, true);
        } else if (prop == "z-index") {
            s.z = v == "auto" ? 0 : atoi(v.c_str());
        } else if (prop == "opacity") {
            float o = (float)atof(v.c_str());
            if (!v.empty() && v.back() == '%') o /= 100;
            s.faded = !init && !inherit && o <= 0.01f && (isdigit((unsigned char)v[0]) || v[0] == '.');
        } else if (prop == "transform") {
            // only what moves a box or makes it nothing: translate, and a scale of 0
            s.shift[0] = s.shift[1] = Length();
            size_t at = 0;
            while (at < v.size()) {
                size_t open = v.find('(', at);
                if (open == std::string::npos) break;
                size_t close = v.find(')', open);
                if (close == std::string::npos) break;
                std::string fn = trim(v.substr(at, open - at));
                std::vector<std::string> args;
                std::string inside = v.substr(open + 1, close - open - 1);
                for (size_t a = 0; a <= inside.size();) {
                    size_t e = inside.find(',', a);
                    if (e == std::string::npos) e = inside.size();
                    args.push_back(trim(inside.substr(a, e - a)));
                    a = e + 1;
                }
                at = close + 1;
                Length l;
                auto arg = [&](size_t i, int axis) {
                    if (i < args.size() && length(args[i], ctx(s), l, false) && !l.autom) {
                        s.shift[axis].px += l.px;
                        s.shift[axis].pct += l.pct;
                    }
                };
                if (fn == "translate" || fn == "translate3d") {
                    if (args.size() == 1 && args[0].find(' ') != std::string::npos) args = words(args[0]);
                    arg(0, 0), arg(1, 1);
                } else if (fn == "translatex") arg(0, 0);
                else if (fn == "translatey") arg(0, 1);
                else if (fn == "scale" || fn == "scalex" || fn == "scaley" || fn == "scale3d") {
                    for (auto &a : args)
                        if (!a.empty() && atof(a.c_str()) == 0 && (isdigit((unsigned char)a[0]) || a[0] == '.')) s.hidden = true;
                } else if (fn == "matrix" && args.size() == 6) {
                    if (atof(args[0].c_str()) == 0 && atof(args[3].c_str()) == 0) s.hidden = true;
                    s.shift[0].px += (float)atof(args[4].c_str());
                    s.shift[1].px += (float)atof(args[5].c_str());
                }
            }
        }
    }
};

struct Entry {
    const Selector *sel;
    const Rule *rule;
    uint32_t spec;
    size_t order;
};

struct Index {
    std::unordered_map<std::string, std::vector<Entry>> ids, classes, tags;
    std::vector<Entry> any;
    void add(const Rule &r, size_t base) {
        for (auto &sp : r.selectors) {
            const Selector::Part &p = sp->parts.back();
            if (p.never) continue;
            Entry e{sp.get(), &r, sp->specificity, base + r.order};
            if (!p.id.empty()) ids[p.id].push_back(e);
            else if (!p.classes.empty()) classes[p.classes[0]].push_back(e);
            else if (!p.tag.empty()) tags[p.tag].push_back(e);
            else any.push_back(e);
        }
    }
};

// presentational attributes of old pages (bgcolor, width, align, <font>) as the weakest author rules
std::vector<Decl> hints(const Node *n) {
    std::vector<Decl> d;
    auto add = [&](const char *p, const std::string &v) { d.push_back(Decl{p, v, false}); };
    auto px = [](const std::string &v) {
        std::string t = trim(v);
        if (!t.empty() && t.back() != '%' && isdigit((unsigned char)t.back())) return t + "px";
        return t;
    };
    const std::string &t = n->tag;
    if (n->has("bgcolor")) add("background-color", n->get("bgcolor"));
    if (n->has("background") && false) add("background", "");
    if (t == "font") {
        if (n->has("color")) add("color", n->get("color"));
        if (n->has("face")) add("font-family", n->get("face"));
        if (n->has("size")) {
            std::string s = trim(n->get("size"));
            int k = atoi(s.c_str());
            if (!s.empty() && (s[0] == '+' || s[0] == '-')) k += 3;
            static const char *sizes[] = {"x-small", "x-small", "small", "medium", "large", "x-large", "xx-large", "xxx-large"};
            add("font-size", sizes[std::max(1, std::min(7, k))]);
        }
    }
    if (t == "body" && n->has("text")) add("color", n->get("text"));
    if (t == "svg") {  // the size of an inline drawing, unless it is a percentage
        for (const char *k : {"width", "height"}) {
            std::string v = n->get(k);
            if (!v.empty() && v.find('%') == std::string::npos) add(k, px(v));
        }
    }
    if ((t == "td" || t == "th" || t == "table" || t == "img" || t == "col" || t == "hr" || t == "iframe" || t == "video" || t == "canvas" || t == "embed" ||
         t == "object" || t == "input") &&
        n->has("width"))
        add("width", px(n->get("width")));
    if ((t == "td" || t == "th" || t == "img" || t == "tr" || t == "iframe" || t == "video" || t == "canvas" || t == "embed" || t == "object") && n->has("height"))
        add("height", px(n->get("height")));
    if (n->has("align")) {
        std::string a = lower(n->get("align"));
        if (t == "table" || t == "img") {
            if (a == "center" && t == "table") add("margin", "0 auto");
        } else if (a == "center" || a == "middle") add("text-align", "center");
        else if (a == "right" || a == "left" || a == "justify") add("text-align", a);
    }
    if ((t == "td" || t == "th" || t == "tr") && n->has("valign")) add("vertical-align", lower(n->get("valign")));
    if (t == "td" || t == "th") {
        if (n->has("nowrap")) add("white-space", "nowrap");
        // cellpadding and border of the table
        for (const Node *p = n->parent; p; p = p->parent)
            if (p->is("table")) {
                if (p->has("cellpadding")) add("padding", px(p->get("cellpadding")));
                if (p->has("border") && atoi(p->get("border").c_str()) > 0) add("border", "1px solid #808080");
                break;
            }
    }
    if (t == "table" && n->has("border")) {
        int b = atoi(n->get("border").c_str());
        if (b > 0) add("border", std::to_string(b) + "px solid #808080");
    }
    if (t == "hr" && n->has("noshade")) add("border-top", "2px solid #808080");
    if (t == "ol" && n->has("type")) {
        std::string ty = n->get("type");
        add("list-style-type", ty == "a" ? "lower-alpha" : ty == "A" ? "upper-alpha" : ty == "i" ? "lower-roman" : ty == "I" ? "upper-roman" : "decimal");
    }
    if (t == "ul" && n->has("type")) add("list-style-type", lower(n->get("type")));
    if ((t == "a" || t == "area") && !n->has("href")) {
    }
    return d;
}

}  // namespace

void apply_styles(Document &doc, const std::vector<const Sheet *> &sheets, const MediaEnv &env) {
    Index ua, author;
    for (auto &r : default_sheet().rules) ua.add(r, 0);
    size_t base = 0;
    for (const Sheet *sh : sheets) {
        for (auto &r : sh->rules) author.add(r, base);
        base += sh->rules.size() + 1;
    }
    Applier ap{env};
    auto root_style = std::make_shared<ComputedStyle>();
    root_style->display = Display::Block;
    std::vector<Entry> found;
    std::vector<std::pair<const Decl *, std::pair<int, size_t>>> todo;  // decl, (level, order)

    std::function<void(Node *, const ComputedStyle &, bool)> visit = [&](Node *n, const ComputedStyle &parent, bool parent_flex) {
        for (Node *k : n->kids) {
            if (k->type != NodeType::Element) continue;
            auto st = std::make_shared<ComputedStyle>();
            ComputedStyle &s = *st;
            // inherited properties
            s.color = parent.color;
            s.font_size = parent.font_size;
            s.line_height = parent.line_height;
            s.line_factor = parent.line_factor;
            s.bold = parent.bold;
            s.italic = parent.italic;
            s.hidden = parent.hidden;
            s.invisible = parent.invisible;
            s.family = parent.family;
            s.align = parent.align;
            s.white = parent.white;
            s.list = parent.list;
            s.transform = parent.transform;
            s.vars = parent.vars;
            for (int i = 0; i < 4; i++) s.border_color[i] = parent.color;
            // matching rules
            found.clear();
            auto collect = [&](Index &ix, int level) {
                auto scan = [&](const std::vector<Entry> &v) {
                    for (auto &e : v)
                        if (matches(*e.sel, k)) {
                            Entry x = e;
                            x.order += (size_t)level << 40;
                            found.push_back(x);
                        }
                };
                const std::string &id = k->get("id");
                if (!id.empty()) {
                    auto it = ix.ids.find(id);
                    if (it != ix.ids.end()) scan(it->second);
                }
                if (const std::string *cl = k->attr("class"))
                    for (auto &c : split_ws(*cl)) {
                        auto it = ix.classes.find(c);
                        if (it != ix.classes.end()) scan(it->second);
                    }
                auto it = ix.tags.find(k->tag);
                if (it != ix.tags.end()) scan(it->second);
                scan(ix.any);
            };
            collect(ua, 0);
            collect(author, 1);
            std::sort(found.begin(), found.end(), [](const Entry &a, const Entry &b) {
                if ((a.order >> 40) != (b.order >> 40)) return (a.order >> 40) < (b.order >> 40);
                if (a.spec != b.spec) return a.spec < b.spec;
                return a.order < b.order;
            });
            // the same rule can match twice (a, a.x): keep one
            found.erase(std::unique(found.begin(), found.end(), [](const Entry &a, const Entry &b) { return a.rule == b.rule; }), found.end());
            todo.clear();
            // levels: 0 user agent, 1 hints, 2 author, 3 inline; +10 when important (inline important wins over all)
            size_t ord = 0;
            for (auto &e : found)
                for (auto &d : e.rule->decls) todo.push_back({&d, {(e.order >> 40 ? 2 : 0) + (d.important ? 10 : 0), ord++}});
            std::vector<Decl> h = hints(k), inl;
            for (auto &d : h) todo.push_back({&d, {1, ord++}});
            if (const std::string *style = k->attr("style")) {
                inl = parse_decls(*style);
                for (auto &d : inl) todo.push_back({&d, {3 + (d.important ? 10 : 0), ord++}});
            }
            std::stable_sort(todo.begin(), todo.end(), [](const std::pair<const Decl *, std::pair<int, size_t>> &a, const std::pair<const Decl *, std::pair<int, size_t>> &b) {
                return a.second < b.second;
            });
            // custom properties first, so var() sees them all
            bool copied = false;
            for (auto &t : todo) {
                const Decl &d = *t.first;
                if (d.prop.compare(0, 2, "--") != 0) continue;
                if (!copied) {
                    s.vars = s.vars ? std::make_shared<std::map<std::string, std::string>>(*s.vars) : std::make_shared<std::map<std::string, std::string>>();
                    copied = true;
                }
                if (s.vars->size() < 2000) (*s.vars)[d.prop] = d.value.size() > 4096 ? d.value.substr(0, 4096) : d.value;
            }
            // font-size before everything that uses em
            for (auto &t : todo)
                if (t.first->prop == "font-size" || t.first->prop == "font") ap.apply(s, parent, t.first->prop, t.first->value);
            for (auto &t : todo) {
                const Decl &d = *t.first;
                if (d.prop.compare(0, 2, "--") == 0 || d.prop == "font-size") continue;
                ap.apply(s, parent, d.prop, d.value);
            }
            if (k->is("html")) ap.root_fs = s.font_size;
            // things the cascade alone does not decide
            if (k->is("center") || (k->is("div") && lower(k->get("align")) == "center")) s.center_block = true;
            if (parent_flex && (s.display == Display::Inline)) s.display = Display::Block;
            if (s.floated && s.display == Display::Inline) s.display = Display::Block;
            if (k->is("input") && lower(k->get("type")) == "hidden") s.display = Display::None;
            // content kept away from the screen (skip links, screen reader text): hidden here too
            bool positioned = false;
            float left = 0, top = 0;
            bool clipped = false, overflow_hidden = false;
            for (auto &t : todo) {
                const Decl &d = *t.first;
                std::string v = lower(d.value);
                if (d.prop == "position") positioned = v == "absolute" || v == "fixed";
                else if (d.prop == "left" || d.prop == "top" || d.prop == "right") {
                    Ctx c;
                    Length l;
                    if (length(v, c, l) && l.px < -900) (d.prop == "top" ? top : left) = l.px;
                    if (length(v, c, l) && l.pct <= -90) left = -1000;
                } else if (d.prop == "clip" && v.find("rect(") != std::string::npos) {
                    std::string in = v.substr(v.find('(') + 1);
                    clipped = atof(in.c_str()) == 0 && (in.find("0 0 0 0") != std::string::npos || in.find("0,0,0,0") != std::string::npos ||
                                                       in.find("1px, 1px, 1px, 1px") != std::string::npos || in.find("1px 1px 1px 1px") != std::string::npos);
                } else if (d.prop == "clip-path" && (v.find("inset(50%") != std::string::npos || v.find("inset(100%") != std::string::npos)) clipped = true;
                else if (d.prop == "overflow") overflow_hidden = v == "hidden" || v == "clip";
                else if (d.prop == "transform" && (v.find("-100%") != std::string::npos || v.find("-999") != std::string::npos)) s.positioned_away = positioned || s.positioned_away;
            }
            float w = s.width.autom ? 100 : s.width.px, hh = s.height.autom ? 100 : s.height.px;
            if ((positioned && (left < -900 || top < -900)) || clipped || (overflow_hidden && !s.width.autom && !s.height.autom && w <= 1 && hh <= 1 && s.width.pct == 0))
                s.positioned_away = true;
            if (s.positioned_away) s.display = Display::None;
            // opacity 0 is kept where it hides for good: out of the flow (a loading bar, a label in waiting) and on
            // fields and pictures (the checkbox under the page's own drawing). In the flow it is mostly a fade-in
            // that scrolling starts, and that never comes here: drawn
            static const char *replaced[] = {"input", "img", "svg", "select", "textarea", "button", "iframe", "video", "canvas"};
            bool atomic_tag = false;
            for (auto t : replaced) atomic_tag |= k->tag == t;
            if (s.faded && (s.position == Position::Absolute || s.position == Position::Fixed || atomic_tag)) s.invisible = true;
            k->style = st;
            bool flex = false;
            for (auto &t : todo)
                if (t.first->prop == "display") {
                    std::string v = lower(ap.subst(t.first->value, s));
                    flex = v.find("flex") != std::string::npos || v.find("grid") != std::string::npos || v == "-webkit-box";
                }
            if (!flex) s.center_items = false;
            visit(k, s, flex);
        }
    };
    visit(doc.root, *root_style, false);
}

}  // namespace web
