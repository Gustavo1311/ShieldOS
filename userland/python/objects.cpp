// Shield OS - Python: strings by character, the table of dict and set, numbers and the formatting of values
// (format(), str.format, f-strings and the % operator).
#include "core.h"

#include <climits>
#include <cmath>
#include <cstring>

namespace py {

// ================= strings =================

bool StrO::is_ascii() const {
    if (ascii < 0) {
        ascii = 1;
        for (unsigned char c : s)
            if (c >= 0x80) {
                ascii = 0;
                break;
            }
    }
    return ascii == 1;
}

size_t StrO::chars() const {
    if (is_ascii()) return s.size();
    if (offs.empty() && !s.empty()) {
        size_t i = 0;
        uint32_t cp;
        while (i < s.size()) {
            offs.push_back((uint32_t)i);
            utf8_next(s, i, cp);
        }
    }
    return offs.size();
}

std::string StrO::at(size_t i) const { return sub(i, i + 1); }

std::string StrO::sub(size_t from, size_t to) const {
    size_t n = chars();
    if (to > n) to = n;
    if (from >= to) return "";
    if (is_ascii()) return s.substr(from, to - from);
    size_t a = offs[from], b = to < n ? offs[to] : s.size();
    return s.substr(a, b - a);
}

// ================= dict and set =================

size_t Dict::find(Interp &in, const V &key, int64_t h) const {
    auto r = index.equal_range(h);
    for (auto it = r.first; it != r.second; ++it) {
        const Entry &e = items[it->second];
        if (e.k && (e.k == key || in.eq(e.k, key))) return it->second;
    }
    return SIZE_MAX;
}

V Dict::get(Interp &in, const V &key) const {
    if (!live) {
        in.hash(key);  // an unhashable key is an error even in an empty dict
        return nullptr;
    }
    size_t i = find(in, key, in.hash(key));
    return i == SIZE_MAX ? nullptr : (items[i].v ? items[i].v : in.None);
}

void Dict::set(Interp &in, const V &key, const V &val) {
    int64_t h = in.hash(key);
    size_t i = find(in, key, h);
    if (i != SIZE_MAX) {
        items[i].v = val;
        return;
    }
    items.push_back({key, val, h});
    index.emplace(h, items.size() - 1);
    live++;
}

bool Dict::erase(Interp &in, const V &key) {
    int64_t h = in.hash(key);
    size_t i = find(in, key, h);
    if (i == SIZE_MAX) return false;
    auto r = index.equal_range(h);
    for (auto it = r.first; it != r.second; ++it)
        if (it->second == i) {
            index.erase(it);
            break;
        }
    items[i].k = nullptr;
    items[i].v = nullptr;
    live--;
    if (items.size() > 32 && live * 2 < items.size()) compact();
    return true;
}

void Dict::clear() {
    items.clear();
    index.clear();
    live = 0;
}

void Dict::compact() {
    std::vector<Entry> kept;
    kept.reserve(live);
    index.clear();
    for (auto &e : items)
        if (e.k) {
            kept.push_back(e);
            index.emplace(e.h, kept.size() - 1);
        }
    items.swap(kept);
}

std::vector<std::pair<V, V>> Dict::entries() const {
    std::vector<std::pair<V, V>> out;
    out.reserve(live);
    for (auto &e : items)
        if (e.k) out.push_back({e.k, e.v});
    return out;
}

int64_t RangeO::len() const {
    if (step > 0 && start < stop) return (int64_t)(((uint64_t)stop - (uint64_t)start - 1) / (uint64_t)step + 1);
    if (step < 0 && start > stop) return (int64_t)(((uint64_t)start - (uint64_t)stop - 1) / ((uint64_t)0 - (uint64_t)step) + 1);
    return 0;
}

V Args::kwarg(const std::string &name) {
    for (size_t i = 0; i < kw.size(); i++)
        if (kw[i].first == name) {
            V v = kw[i].second;
            kw.erase(kw.begin() + (long)i);
            return v;
        }
    return nullptr;
}

V ClassO::lookup(const std::string &n) const {
    for (ClassO *c : mro) {
        auto it = c->dict.find(n);
        if (it != c->dict.end()) return it->second;
    }
    return nullptr;
}

bool ClassO::is_sub(const ClassO *other) const {
    for (ClassO *c : mro)
        if (c == other) return true;
    return false;
}

// ================= numbers =================

std::string int_str(int64_t v) { return std::to_string(v); }

std::string float_repr(double d) {
    if (std::isnan(d)) return "nan";
    if (std::isinf(d)) return d > 0 ? "inf" : "-inf";
    if (d == 0) return std::signbit(d) ? "-0.0" : "0.0";
    char buf[64];
    for (int prec = 1; prec <= 17; prec++) {
        snprintf(buf, sizeof buf, "%.*e", prec - 1, d);
        if (strtod(buf, nullptr) == d) break;
    }
    // buf: [-]d.ddde[+-]xx
    std::string b = buf, sign, digits;
    size_t i = 0;
    if (b[0] == '-') sign = "-", i = 1;
    size_t e = b.find('e');
    for (size_t k = i; k < e; k++)
        if (b[k] != '.') digits += b[k];
    int exp = atoi(b.c_str() + e + 1);
    while (digits.size() > 1 && digits.back() == '0') digits.pop_back();
    if (exp >= -5 + 1 && exp < 16) {
        std::string o;
        if (exp >= 0) {
            std::string ip = digits.substr(0, std::min(digits.size(), (size_t)exp + 1));
            while ((int)ip.size() < exp + 1) ip += '0';
            std::string fp = (int)digits.size() > exp + 1 ? digits.substr(exp + 1) : "0";
            o = ip + "." + fp;
        } else
            o = "0." + std::string(-exp - 1, '0') + digits;
        return sign + o;
    }
    std::string m = digits.substr(0, 1) + (digits.size() > 1 ? "." + digits.substr(1) : "");
    char ex[16];
    snprintf(ex, sizeof ex, "e%c%02d", exp < 0 ? '-' : '+', exp < 0 ? -exp : exp);
    return sign + m + ex;
}

bool parse_int(const std::string &s, int base, int64_t &out, bool &overflow) {
    overflow = false;
    if (s.empty()) return false;
    uint64_t v = 0;
    for (char c : s) {
        int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'z' ? c - 'a' + 10 : c >= 'A' && c <= 'Z' ? c - 'A' + 10 : 99;
        if (d >= base) return false;
        if (v > ((uint64_t)INT64_MAX - d) / base) {
            overflow = true;
            return false;
        }
        v = v * base + d;
    }
    out = (int64_t)v;
    return true;
}

bool parse_float(const std::string &in, double &out) {
    std::string s;
    for (size_t i = 0; i < in.size(); i++) {
        char c = in[i];
        if (c == '_') {
            if (i == 0 || i + 1 >= in.size() || !isdigit((unsigned char)in[i - 1]) || !isdigit((unsigned char)in[i + 1])) return false;
            continue;
        }
        s += c;
    }
    size_t a = 0, b = s.size();
    while (a < b && isspace((unsigned char)s[a])) a++;
    while (b > a && isspace((unsigned char)s[b - 1])) b--;
    s = s.substr(a, b - a);
    if (s.empty()) return false;
    std::string l;
    for (char c : s) l += (char)tolower(c);
    std::string body = l[0] == '+' || l[0] == '-' ? l.substr(1) : l;
    double sign = l[0] == '-' ? -1 : 1;
    if (body == "inf" || body == "infinity") return out = sign * INFINITY, true;
    if (body == "nan") return out = NAN, true;
    for (char c : body)
        if (!isdigit((unsigned char)c) && c != '.' && c != 'e' && c != '+' && c != '-') return false;
    char *end = nullptr;
    out = strtod(s.c_str(), &end);
    return end && *end == 0 && end != s.c_str();
}

int64_t floordiv_int(int64_t a, int64_t b) {
    int64_t q = a / b;
    if ((a % b != 0) && ((a < 0) != (b < 0))) q--;
    return q;
}

int64_t mod_int(int64_t a, int64_t b) {
    int64_t r = a % b;
    if (r != 0 && ((r < 0) != (b < 0))) r += b;
    return r;
}

double mod_float(double a, double b) {
    double r = std::fmod(a, b);
    if (r != 0) {
        if ((r < 0) != (b < 0)) r += b;
    } else
        r = std::copysign(0.0, b);
    return r;
}

// ================= repr of strings =================

std::string quote_str(const std::string &s) {
    char q = '\'';
    if (s.find('\'') != std::string::npos && s.find('"') == std::string::npos) q = '"';
    std::string o(1, q);
    for (unsigned char c : s) {
        if (c == (unsigned char)q || c == '\\') o += '\\', o += (char)c;
        else if (c == '\n') o += "\\n";
        else if (c == '\r') o += "\\r";
        else if (c == '\t') o += "\\t";
        else if (c < 0x20 || c == 0x7f) {
            char b[8];
            snprintf(b, sizeof b, "\\x%02x", c);
            o += b;
        } else
            o += (char)c;
    }
    return o + q;
}

// ================= the format specification: [[fill]align][sign][#][0][width][,_][.precision][type] =================

namespace {

struct Spec {
    std::string fill = " ";
    char align = 0, sign = '-', group = 0, type = 0;
    bool alt = false, zero = false;
    int width = -1, prec = -1;
};

size_t chars_of(const std::string &s) {
    size_t n = 0;
    for (unsigned char c : s)
        if ((c & 0xC0) != 0x80) n++;
    return n;
}

Spec parse_spec(Interp &in, const std::string &s) {
    Spec sp;
    size_t i = 0;
    // a fill character (it may be any character) before an alignment
    size_t j = 0;
    uint32_t cp;
    if (utf8_next(s, j, cp) && j < s.size() && strchr("<>=^", s[j])) {
        sp.fill = s.substr(0, j);
        sp.align = s[j];
        i = j + 1;
    } else if (!s.empty() && strchr("<>=^", s[0])) {
        sp.align = s[0];
        i = 1;
    }
    if (i < s.size() && strchr("+- ", s[i])) sp.sign = s[i++];
    if (i < s.size() && s[i] == 'z') i++;
    if (i < s.size() && s[i] == '#') sp.alt = true, i++;
    if (i < s.size() && s[i] == '0') {
        sp.zero = true;
        i++;
    }
    if (i < s.size() && isdigit((unsigned char)s[i])) {
        sp.width = 0;
        while (i < s.size() && isdigit((unsigned char)s[i])) sp.width = sp.width * 10 + (s[i++] - '0');
    }
    if (i < s.size() && (s[i] == ',' || s[i] == '_')) sp.group = s[i++];
    if (i < s.size() && s[i] == '.') {
        i++;
        if (i >= s.size() || !isdigit((unsigned char)s[i])) in.raise("ValueError", "Format specifier missing precision");
        sp.prec = 0;
        while (i < s.size() && isdigit((unsigned char)s[i])) sp.prec = sp.prec * 10 + (s[i++] - '0');
    }
    if (i < s.size()) sp.type = s[i++];
    if (i < s.size()) in.raise("ValueError", "Invalid format specifier '" + s + "'");
    if (sp.zero && !sp.align) {
        sp.fill = "0";
        sp.align = '=';
    }
    return sp;
}

std::string group_digits(const std::string &digits, char g, int every = 3) {
    if (!g) return digits;
    std::string o;
    int n = (int)digits.size();
    for (int i = 0; i < n; i++) {
        if (i && (n - i) % every == 0) o += g;
        o += digits[i];
    }
    return o;
}

// sign, prefix (0x) and body, laid out in the width
std::string place(const Spec &sp, const std::string &sign, const std::string &body, char def_align) {
    char align = sp.align ? sp.align : def_align;
    std::string all = sign + body;
    int w = sp.width;
    int n = (int)chars_of(all);
    if (w <= n) return all;
    int padn = w - n;
    std::string pad;
    for (int k = 0; k < padn; k++) pad += sp.fill;
    if (align == '<') return all + pad;
    if (align == '>') return pad + all;
    if (align == '=') return sign + pad + body;
    std::string l, r;
    for (int k = 0; k < padn / 2; k++) l += sp.fill;
    for (int k = 0; k < padn - padn / 2; k++) r += sp.fill;
    return l + all + r;
}

std::string sign_of(const Spec &sp, bool negative) { return negative ? "-" : sp.sign == '+' ? "+" : sp.sign == ' ' ? " " : ""; }

std::string fmt_int(Interp &in, const Spec &sp, int64_t v) {
    bool neg = v < 0;
    uint64_t m = neg ? (uint64_t)0 - (uint64_t)v : (uint64_t)v;
    std::string digits, prefix;
    char t = sp.type ? sp.type : 'd';
    if (t == 'c') {
        if (v < 0 || v > 0x10FFFF) in.raise("OverflowError", "%c arg not in range(0x110000)");
        Spec s2 = sp;
        return place(s2, "", utf8_encode((uint32_t)v), '<');
    }
    int base = t == 'b' ? 2 : t == 'o' ? 8 : (t == 'x' || t == 'X') ? 16 : 10;
    if (t != 'd' && t != 'n' && base == 10) in.raise("ValueError", std::string("Unknown format code '") + t + "' for object of type 'int'");
    if (m == 0) digits = "0";
    while (m) {
        int d = (int)(m % base);
        digits.insert(digits.begin(), (char)(d < 10 ? '0' + d : (t == 'X' ? 'A' : 'a') + d - 10));
        m /= base;
    }
    if (sp.alt && base != 10) prefix = base == 2 ? "0b" : base == 8 ? "0o" : t == 'X' ? "0X" : "0x";
    digits = group_digits(digits, sp.group, base == 10 ? 3 : 4);
    return place(sp, sign_of(sp, neg) + prefix, digits, '>');
}

std::string fmt_float(const Spec &sp, double v) {
    char t = sp.type;
    bool neg = std::signbit(v) && !std::isnan(v);
    double a = std::fabs(v);
    std::string body;
    if (std::isinf(a) || std::isnan(a)) {
        body = std::isnan(a) ? "nan" : "inf";
        if (t == 'E' || t == 'F' || t == 'G') for (auto &c : body) c = (char)toupper(c);
        if (t == '%') body += "%";
        Spec s2 = sp;
        if (s2.fill == "0" && s2.align == '=' && s2.zero) s2.fill = " ";
        return place(s2, sign_of(sp, neg), body, '>');
    }
    char buf[512];
    if (!t) {
        if (sp.prec < 0) body = float_repr(a);
        else {
            snprintf(buf, sizeof buf, "%.*g", sp.prec == 0 ? 1 : sp.prec, a);
            body = buf;
            if (body.find_first_of(".e") == std::string::npos) body += ".0";
        }
    } else if (t == 'f' || t == 'F' || t == '%') {
        double x = t == '%' ? a * 100 : a;
        snprintf(buf, sizeof buf, "%.*f", sp.prec < 0 ? 6 : sp.prec, x);
        body = buf;
        if (sp.alt && body.find('.') == std::string::npos) body += ".";
        if (t == '%') body += "%";
    } else if (t == 'e' || t == 'E') {
        snprintf(buf, sizeof buf, t == 'e' ? "%.*e" : "%.*E", sp.prec < 0 ? 6 : sp.prec, a);
        body = buf;
    } else if (t == 'g' || t == 'G' || t == 'n') {
        snprintf(buf, sizeof buf, sp.alt ? (t == 'G' ? "%#.*G" : "%#.*g") : (t == 'G' ? "%.*G" : "%.*g"), sp.prec < 0 ? 6 : sp.prec == 0 ? 1 : sp.prec, a);
        body = buf;
    }
    if (sp.group) {
        size_t end = body.find_first_of(".eE%");
        std::string ip = body.substr(0, end), rest = end == std::string::npos ? "" : body.substr(end);
        bool digits_only = !ip.empty() && ip.find_first_not_of("0123456789") == std::string::npos;
        if (digits_only) body = group_digits(ip, sp.group) + rest;
    }
    return place(sp, sign_of(sp, neg), body, '>');
}

}  // namespace

std::string format_spec(Interp &in, const V &v, const std::string &spec) {
    if (spec.empty()) return in.str(v);
    Spec sp = parse_spec(in, spec);
    switch (v->t) {
        case T::Int: case T::Bool: {
            int64_t x = v->t == T::Bool ? (int64_t)((BoolO *)v.get())->v : ival(v);
            if (sp.type && strchr("eEfFgG%", sp.type)) return fmt_float(sp, (double)x);
            if (sp.type == 's') in.raise("ValueError", "Unknown format code 's' for object of type '" + in.type_name(v) + "'");
            return fmt_int(in, sp, x);
        }
        case T::Float:
            if (sp.type && !strchr("eEfFgGn%", sp.type))
                in.raise("ValueError", std::string("Unknown format code '") + sp.type + "' for object of type 'float'");
            return fmt_float(sp, fval(v));
        default: {
            if (sp.type && sp.type != 's') {
                in.raise("ValueError", std::string("Unknown format code '") + sp.type + "' for object of type '" + in.type_name(v) + "'");
            }
            if (sp.sign != '-' ) in.raise("ValueError", "Sign not allowed in string format specifier");
            std::string s = in.str(v);
            if (sp.prec >= 0) {
                StrO tmp(s);
                s = tmp.sub(0, sp.prec);
            }
            if (sp.align == '=') in.raise("ValueError", "'=' alignment not allowed in string format specifier");
            return place(sp, "", s, '<');
        }
    }
}

// ================= "%s and %d" % (a, b) =================

std::string percent_format(Interp &in, const std::string &f, const V &args) {
    std::vector<V> list;
    V mapping;
    if (args->t == T::Tuple) list = tval(args);
    else if (args->t == T::Dict) mapping = args, list.push_back(args);
    else list.push_back(args);
    size_t next = 0;
    bool used_mapping = false;
    std::string o;
    auto take = [&]() -> V {
        if (next >= list.size()) in.type_error("not enough arguments for format string");
        return list[next++];
    };
    for (size_t i = 0; i < f.size(); i++) {
        if (f[i] != '%') {
            o += f[i];
            continue;
        }
        if (++i >= f.size()) in.raise("ValueError", "incomplete format");
        V val;
        if (f[i] == '(') {
            size_t e = f.find(')', i);
            if (e == std::string::npos) in.raise("ValueError", "incomplete format key");
            if (!mapping) in.type_error("format requires a mapping");
            val = in.getitem(mapping, in.mk_str(f.substr(i + 1, e - i - 1)));
            used_mapping = true;
            i = e + 1;
        }
        std::string flags;
        while (i < f.size() && strchr("-+ #0", f[i])) flags += f[i++];
        std::string width, prec;
        if (i < f.size() && f[i] == '*') {
            width = std::to_string(in.to_int(take()));
            i++;
        } else
            while (i < f.size() && isdigit((unsigned char)f[i])) width += f[i++];
        if (i < f.size() && f[i] == '.') {
            i++;
            prec = "0";
            if (i < f.size() && f[i] == '*') {
                prec = std::to_string(in.to_int(take()));
                i++;
            } else {
                std::string d;
                while (i < f.size() && isdigit((unsigned char)f[i])) d += f[i++];
                if (!d.empty()) prec = d;
            }
        }
        while (i < f.size() && strchr("hlL", f[i])) i++;
        if (i >= f.size()) in.raise("ValueError", "incomplete format");
        char t = f[i];
        if (t == '%') {
            o += '%';
            continue;
        }
        if (!val) val = take();
        std::string spec;
        bool left = flags.find('-') != std::string::npos;
        if (left) spec += "<";
        if (flags.find('+') != std::string::npos) spec += "+";
        else if (flags.find(' ') != std::string::npos) spec += " ";
        if (flags.find('#') != std::string::npos) spec += "#";
        if (flags.find('0') != std::string::npos && !left && strchr("diuoxXeEfFgG", t)) spec += "0";
        spec += width;
        switch (t) {
            case 's': case 'r': case 'a': {
                std::string s = t == 's' ? in.str(val) : in.repr(val);
                if (!prec.empty()) s = StrO(s).sub(0, (size_t)atoi(prec.c_str()));
                o += format_spec(in, in.mk_str(s), (left ? "<" : ">") + width);
                break;
            }
            case 'd': case 'i': case 'u': {
                if (!in.is_num(val)) in.type_error(std::string("%") + t + " format: a real number is required, not " + in.type_name(val));
                int64_t x = val->t == T::Float ? (int64_t)fval(val) : in.to_int(val);
                o += format_spec(in, in.mk_int(x), spec + "d");
                break;
            }
            case 'o': case 'x': case 'X':
                if (val->t != T::Int && val->t != T::Bool) in.type_error(std::string("%") + t + " format: an integer is required, not " + in.type_name(val));
                o += format_spec(in, val, spec + t);
                break;
            case 'e': case 'E': case 'f': case 'F': case 'g': case 'G':
                if (!in.is_num(val)) in.type_error("must be real number, not " + in.type_name(val));
                o += format_spec(in, in.mk_float(in.to_float(val)), spec + (prec.empty() ? "" : "." + prec) + t);
                break;
            case 'c': {
                std::string ch = val->t == T::Str ? sval(val) : utf8_encode((uint32_t)in.to_int(val));
                o += format_spec(in, in.mk_str(ch), (left ? "<" : ">") + width);
                break;
            }
            default: {
                char b[64];
                snprintf(b, sizeof b, "unsupported format character '%c' (0x%x) at index %zu", t, (unsigned)(unsigned char)t, i);
                in.raise("ValueError", b);
            }
        }
    }
    if (!used_mapping && next < list.size() && !(mapping && list.size() == 1)) in.type_error("not all arguments converted during string formatting");
    return o;
}

// ================= "{} {name:>5}".format(...) =================

std::string str_format(Interp &in, const std::string &f, Args &a) {
    std::string o;
    int auto_n = 0;
    bool manual = false, automatic = false;
    for (size_t i = 0; i < f.size(); i++) {
        char c = f[i];
        if (c == '}') {
            if (i + 1 < f.size() && f[i + 1] == '}') {
                o += '}';
                i++;
                continue;
            }
            in.raise("ValueError", "Single '}' encountered in format string");
        }
        if (c != '{') {
            o += c;
            continue;
        }
        if (i + 1 < f.size() && f[i + 1] == '{') {
            o += '{';
            i++;
            continue;
        }
        // the field, up to the } that closes it (the specification may have {} inside)
        size_t j = i + 1;
        int depth = 1;
        for (; j < f.size(); j++) {
            if (f[j] == '{') depth++;
            else if (f[j] == '}' && --depth == 0) break;
        }
        if (j >= f.size()) in.raise("ValueError", "expected '}' before end of string");
        std::string field = f.substr(i + 1, j - i - 1);
        i = j;
        std::string spec, conv;
        size_t colon = std::string::npos, bang = std::string::npos;
        int d = 0;
        for (size_t k = 0; k < field.size(); k++) {
            if (field[k] == '[') d++;
            else if (field[k] == ']') d--;
            else if (d == 0 && field[k] == '!' && bang == std::string::npos && colon == std::string::npos) bang = k;
            else if (d == 0 && field[k] == ':' && colon == std::string::npos) {
                colon = k;
                break;
            }
        }
        if (colon != std::string::npos) spec = field.substr(colon + 1), field = field.substr(0, colon);
        if (bang != std::string::npos) conv = field.substr(bang + 1), field = field.substr(0, bang);
        if (spec.find('{') != std::string::npos) spec = str_format(in, spec, a);
        // the name: a number, a name or nothing, then .attr and [key]
        size_t k = 0;
        while (k < field.size() && field[k] != '.' && field[k] != '[') k++;
        std::string first = field.substr(0, k);
        V val;
        if (first.empty()) {
            if (manual) in.raise("ValueError", "cannot switch from manual field specification to automatic field numbering");
            automatic = true;
            if (auto_n >= (int)a.pos.size()) in.raise("IndexError", "Replacement index " + std::to_string(auto_n) + " out of range for positional args tuple");
            val = a.pos[auto_n++];
        } else if (isdigit((unsigned char)first[0])) {
            if (automatic) in.raise("ValueError", "cannot switch from automatic field numbering to manual field specification");
            manual = true;
            size_t n = (size_t)atoll(first.c_str());
            if (n >= a.pos.size()) in.raise("IndexError", "Replacement index " + first + " out of range for positional args tuple");
            val = a.pos[n];
        } else {
            for (auto &kv : a.kw)
                if (kv.first == first) val = kv.second;
            if (!val) in.raise("KeyError", quote_str(first));
        }
        while (k < field.size()) {
            if (field[k] == '.') {
                size_t e = k + 1;
                while (e < field.size() && field[e] != '.' && field[e] != '[') e++;
                val = in.getattr(val, field.substr(k + 1, e - k - 1));
                k = e;
            } else {
                size_t e = field.find(']', k);
                if (e == std::string::npos) in.raise("ValueError", "Missing ']' in format string");
                std::string key = field.substr(k + 1, e - k - 1);
                bool num = !key.empty() && key.find_first_not_of("0123456789") == std::string::npos;
                val = in.getitem(val, num ? in.mk_int(atoll(key.c_str())) : in.mk_str(key));
                k = e + 1;
            }
        }
        if (conv == "r" || conv == "a") val = in.mk_str(in.repr(val));
        else if (conv == "s") val = in.mk_str(in.str(val));
        else if (!conv.empty()) in.raise("ValueError", "Unknown conversion specifier " + conv);
        o += in.format(val, spec);
    }
    return o;
}

}  // namespace py
