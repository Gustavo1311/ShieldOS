// Shield OS - Python: the built-in types and functions (print, len, int, str...), the methods of str, list,
// dict and set, the exceptions and the files of open().
#include "core.h"

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstring>

namespace py {

namespace {

// ---- arguments

void nargs(Interp &in, Args &a, size_t lo, size_t hi, const char *name) {
    if (a.pos.size() < lo || a.pos.size() > hi) {
        std::string want = lo == hi ? std::to_string(lo) : hi == SIZE_MAX ? "at least " + std::to_string(lo) : "from " + std::to_string(lo) + " to " + std::to_string(hi);
        in.type_error(std::string(name) + "() takes " + want + " argument" + (hi == 1 && lo == 1 ? "" : "s") + " (" + std::to_string(a.pos.size()) + " given)");
    }
}

// a method: self and then lo..hi arguments
void margs(Interp &in, Args &a, size_t lo, size_t hi, const char *name) {
    if (a.pos.size() < lo + 1 || a.pos.size() > hi + 1) {
        std::string want = lo == hi ? std::to_string(lo) : hi == SIZE_MAX ? "at least " + std::to_string(lo) : "from " + std::to_string(lo) + " to " + std::to_string(hi);
        in.type_error(std::string(name) + "() takes " + want + " argument" + (hi == 1 && lo == 1 ? "" : "s") + " (" + std::to_string(a.pos.size() - 1) + " given)");
    }
}

void no_kw(Interp &in, Args &a, const char *name) {
    if (!a.kw.empty()) in.type_error(std::string(name) + "() got an unexpected keyword argument '" + a.kw[0].first + "'");
}

// the argument i (counting self), or the keyword one, or empty
V opt(Args &a, size_t i, const char *kw = nullptr) {
    if (kw)
        if (V v = a.kwarg(kw)) return v;
    return i < a.pos.size() ? a.pos[i] : nullptr;
}

const std::string &need_str(Interp &in, const V &v, const char *what) {
    if (v->t != T::Str) in.type_error(std::string(what) + " must be str, not " + in.type_name(v));
    return sval(v);
}

// ---- characters

uint32_t cp_upper(uint32_t c) {
    if (c >= 'a' && c <= 'z') return c - 32;
    if (c < 0x80) return c;
    if ((c >= 0xE0 && c <= 0xFE && c != 0xF7)) return c - 32;
    if (c == 0xFF) return 0x178;
    if (c >= 0x100 && c <= 0x17F && c != 0x130 && c != 0x131 && c != 0x138 && c != 0x149 && c != 0x17F) {
        bool odd_lower = !((c >= 0x139 && c <= 0x148) || (c >= 0x179 && c <= 0x17E));
        if (odd_lower ? (c & 1) : !(c & 1)) return c - 1;
        return c;
    }
    if (c >= 0x3B1 && c <= 0x3C9 && c != 0x3C2) return c - 32;
    if (c == 0x3C2) return 0x3A3;
    if (c >= 0x430 && c <= 0x44F) return c - 32;
    if (c >= 0x450 && c <= 0x45F) return c - 80;
    return c;
}

uint32_t cp_lower(uint32_t c) {
    if (c >= 'A' && c <= 'Z') return c + 32;
    if (c < 0x80) return c;
    if (c >= 0xC0 && c <= 0xDE && c != 0xD7) return c + 32;
    if (c == 0x178) return 0xFF;
    if (c >= 0x100 && c <= 0x17F && c != 0x130 && c != 0x131 && c != 0x138 && c != 0x149 && c != 0x17F) {
        bool odd_lower = !((c >= 0x139 && c <= 0x148) || (c >= 0x179 && c <= 0x17E));
        if (odd_lower ? !(c & 1) : (c & 1)) return c + 1;
        return c;
    }
    if (c >= 0x391 && c <= 0x3A9) return c + 32;
    if (c >= 0x410 && c <= 0x42F) return c + 32;
    if (c >= 0x400 && c <= 0x40F) return c + 80;
    return c;
}

bool cp_alpha(uint32_t c) {
    if (c < 0x80) return isalpha((int)c) != 0;
    if (c == 0xD7 || c == 0xF7) return false;
    return (c >= 0xC0 && c <= 0x24F) || (c >= 0x370 && c <= 0x3FF) || (c >= 0x400 && c <= 0x4FF) || c >= 0x4E00 || c == 0xAA || c == 0xBA || c == 0xB5;
}
bool cp_space(uint32_t c) { return c == ' ' || (c >= 9 && c <= 13) || c == 0x1C || c == 0x1D || c == 0x1E || c == 0x1F || c == 0x85 || c == 0xA0 || c == 0x2028 || c == 0x2029 || c == 0x3000 || (c >= 0x2000 && c <= 0x200A); }
bool cp_digit(uint32_t c) { return c >= '0' && c <= '9'; }
bool cp_upper_p(uint32_t c) { return cp_lower(c) != c; }
bool cp_lower_p(uint32_t c) { return cp_upper(c) != c || c == 0xDF; }

std::vector<uint32_t> cps(const std::string &s) {
    std::vector<uint32_t> o;
    size_t i = 0;
    uint32_t c;
    while (utf8_next(s, i, c)) o.push_back(c);
    return o;
}

std::string map_cps(const std::string &s, uint32_t (*f)(uint32_t)) {
    std::string o;
    size_t i = 0;
    uint32_t c;
    while (utf8_next(s, i, c)) o += utf8_encode(f(c));
    return o;
}

// the number of characters before a byte offset
int64_t char_index(const std::string &s, size_t byte) {
    int64_t n = 0;
    for (size_t i = 0; i < byte && i < s.size(); i++)
        if (((unsigned char)s[i] & 0xC0) != 0x80) n++;
    return n;
}

// the byte offset of a character index (start/end arguments, negatives from the end)
size_t byte_index(Interp &in, const V &self, const V &v, bool is_end) {
    auto *s = (StrO *)self.get();
    int64_t n = (int64_t)s->chars();
    if (!v || v->t == T::None) return is_end ? s->s.size() : 0;
    int64_t i = in.to_int(v, "slice indices must be integers or None or have an __index__ method");
    if (i < 0) i += n;
    if (i < 0) i = 0;
    if (i >= n) return s->s.size();
    if (s->is_ascii()) return (size_t)i;
    s->chars();
    return s->offs[i];
}

bool in_chars(const std::vector<uint32_t> &set, uint32_t c) { return std::find(set.begin(), set.end(), c) != set.end(); }

std::string strip(const std::string &s, const V &chars, int side, Interp &in) {
    auto c = cps(s);
    std::vector<uint32_t> set;
    bool ws = !chars || chars->t == T::None;
    if (!ws) set = cps(need_str(in, chars, "strip arg"));
    auto drop = [&](uint32_t x) { return ws ? cp_space(x) : in_chars(set, x); };
    size_t a = 0, b = c.size();
    if (side & 1)
        while (a < b && drop(c[a])) a++;
    if (side & 2)
        while (b > a && drop(c[b - 1])) b--;
    std::string o;
    for (size_t i = a; i < b; i++) o += utf8_encode(c[i]);
    return o;
}

V split_ws(Interp &in, const std::string &s, int64_t maxsplit, bool right) {
    auto c = cps(s);
    std::vector<std::string> parts;
    if (!right) {
        size_t i = 0;
        while (i < c.size()) {
            while (i < c.size() && cp_space(c[i])) i++;
            if (i >= c.size()) break;
            if (maxsplit >= 0 && (int64_t)parts.size() == maxsplit) {
                size_t e = c.size();
                while (e > i && cp_space(c[e - 1])) e--;
                std::string rest;
                for (size_t k = i; k < e; k++) rest += utf8_encode(c[k]);
                parts.push_back(rest);
                break;
            }
            std::string w;
            while (i < c.size() && !cp_space(c[i])) w += utf8_encode(c[i++]);
            parts.push_back(w);
        }
    } else {
        int64_t i = (int64_t)c.size() - 1;
        std::vector<std::string> rev;
        while (i >= 0) {
            while (i >= 0 && cp_space(c[i])) i--;
            if (i < 0) break;
            if (maxsplit >= 0 && (int64_t)rev.size() == maxsplit) {
                int64_t b = 0;
                while (b <= i && cp_space(c[b])) b++;
                std::string rest;
                for (int64_t k = b; k <= i; k++) rest += utf8_encode(c[k]);
                rev.push_back(rest);
                break;
            }
            int64_t e = i;
            while (i >= 0 && !cp_space(c[i])) i--;
            std::string w;
            for (int64_t k = i + 1; k <= e; k++) w += utf8_encode(c[k]);
            rev.push_back(w);
        }
        parts.assign(rev.rbegin(), rev.rend());
    }
    std::vector<V> o;
    for (auto &p : parts) o.push_back(in.mk_str(p));
    return in.mk_list(o);
}

V split_sep(Interp &in, const std::string &s, const std::string &sep, int64_t maxsplit, bool right) {
    if (sep.empty()) in.raise("ValueError", "empty separator");
    std::vector<std::string> parts;
    if (!right) {
        size_t a = 0;
        for (;;) {
            size_t b = s.find(sep, a);
            if (b == std::string::npos || (maxsplit >= 0 && (int64_t)parts.size() == maxsplit)) {
                parts.push_back(s.substr(a));
                break;
            }
            parts.push_back(s.substr(a, b - a));
            a = b + sep.size();
        }
    } else {
        size_t end = s.size();
        std::vector<std::string> rev;
        for (;;) {
            if (maxsplit >= 0 && (int64_t)rev.size() == maxsplit) {
                rev.push_back(s.substr(0, end));
                break;
            }
            if (end < sep.size()) {
                rev.push_back(s.substr(0, end));
                break;
            }
            size_t b = s.rfind(sep, end - sep.size());
            if (b == std::string::npos) {
                rev.push_back(s.substr(0, end));
                break;
            }
            rev.push_back(s.substr(b + sep.size(), end - b - sep.size()));
            end = b;
        }
        parts.assign(rev.rbegin(), rev.rend());
    }
    std::vector<V> o;
    for (auto &p : parts) o.push_back(in.mk_str(p));
    return in.mk_list(o);
}

std::string pad_to(Interp &in, const V &self, const std::vector<V> &rest, int how) {
    const std::string &s = sval(self);
    int64_t w = in.to_int(rest[0]);
    std::string fill = rest.size() > 1 ? need_str(in, rest[1], "fill character") : " ";
    if (StrO(fill).chars() != 1) in.type_error("The fill character must be exactly one character long");
    int64_t n = (int64_t)((StrO *)self.get())->chars();
    if (w <= n) return s;
    int64_t padn = w - n, left = how == 0 ? 0 : how == 1 ? padn : padn / 2 + (padn & w & 1);
    std::string l, r;
    for (int64_t i = 0; i < left; i++) l += fill;
    for (int64_t i = 0; i < padn - left; i++) r += fill;
    return l + s + r;
}

int64_t find_in(Interp &in, Args &a, bool reverse, bool must) {
    const std::string &s = sval(a.pos[0]);
    const std::string &sub = need_str(in, a.pos[1], "must be str, not");
    size_t from = byte_index(in, a.pos[0], a.pos.size() > 2 ? a.pos[2] : nullptr, false);
    size_t to = byte_index(in, a.pos[0], a.pos.size() > 3 ? a.pos[3] : nullptr, true);
    size_t r = std::string::npos;
    if (from <= to && to - from >= sub.size()) {
        if (!reverse) {
            r = s.find(sub, from);
            if (r != std::string::npos && r + sub.size() > to) r = std::string::npos;
        } else {
            r = s.rfind(sub, to - sub.size());
            if (r != std::string::npos && r < from) r = std::string::npos;
        }
    }
    if (r == std::string::npos) {
        if (must) in.raise("ValueError", "substring not found");
        return -1;
    }
    return char_index(s, r);
}

V sorted_list(Interp &in, std::vector<V> xs, const V &key, bool reverse) {
    std::vector<std::pair<V, V>> pairs;
    pairs.reserve(xs.size());
    for (auto &x : xs) pairs.push_back({key && key->t != T::None ? in.call(key, {x}) : x, x});
    std::stable_sort(pairs.begin(), pairs.end(), [&](const std::pair<V, V> &p, const std::pair<V, V> &q) {
        return reverse ? in.less(q.first, p.first) : in.less(p.first, q.first);
    });
    std::vector<V> o;
    o.reserve(pairs.size());
    for (auto &p : pairs) o.push_back(p.second);
    return in.mk_list(o);
}

V int_from(Interp &in, const V &x, const V &basev) {
    if (basev) {
        if (x->t != T::Str) in.type_error("int() can't convert non-string with explicit base");
    }
    switch (x->t) {
        case T::Int: return x;
        case T::Bool: return in.mk_int(in.to_int(x));
        case T::Float: {
            double d = fval(x);
            if (std::isnan(d)) in.raise("ValueError", "cannot convert float NaN to integer");
            if (std::isinf(d)) in.raise("OverflowError", "cannot convert float infinity to integer");
            if (std::fabs(d) >= 9.223372036854775807e18) in.raise("OverflowError", "integer too large (this Python has no big integers)");
            return in.mk_int((int64_t)d);
        }
        case T::Str: {
            int64_t base = basev ? in.to_int(basev) : 10;
            if (base != 0 && (base < 2 || base > 36)) in.raise("ValueError", "int() base must be >= 2 and <= 36, or 0");
            std::string s = sval(x);
            size_t a = 0, b = s.size();
            while (a < b && isspace((unsigned char)s[a])) a++;
            while (b > a && isspace((unsigned char)s[b - 1])) b--;
            std::string t = s.substr(a, b - a);
            bool neg = false;
            if (!t.empty() && (t[0] == '+' || t[0] == '-')) neg = t[0] == '-', t = t.substr(1);
            auto bad = [&]() { in.raise("ValueError", "invalid literal for int() with base " + std::to_string(base) + ": " + quote_str(s)); };
            if (t.size() > 1 && t[0] == '0' && strchr("xXoObB", t[1])) {
                int pb = tolower(t[1]) == 'x' ? 16 : tolower(t[1]) == 'o' ? 8 : 2;
                if (base == 0 || base == pb) {
                    base = pb;
                    t = t.substr(2);
                    if (!t.empty() && t[0] == '_') t = t.substr(1);
                }
            }
            if (base == 0) {
                if (t.size() > 1 && t[0] == '0' && t.find_first_not_of("0_") != std::string::npos) bad();
                base = 10;
            }
            std::string d;
            for (size_t i = 0; i < t.size(); i++) {
                if (t[i] == '_') {
                    if (i == 0 || i + 1 >= t.size() || t[i + 1] == '_') bad();
                    continue;
                }
                d += t[i];
            }
            int64_t v;
            bool over;
            if (!parse_int(d, (int)base, v, over)) {
                if (over) in.raise("OverflowError", "integer too large (this Python has no big integers)");
                bad();
            }
            return in.mk_int(neg ? -v : v);
        }
        case T::Instance:
            if (V f = in.special(x, "__int__")) return in.call(f);
            if (V f = in.special(x, "__index__")) return in.call(f);
            if (V f = in.special(x, "__trunc__")) return in.call(f);
            break;
        default: break;
    }
    in.type_error("int() argument must be a string, a bytes-like object or a real number, not '" + in.type_name(x) + "'");
}

V dict_from(Interp &in, const V &d, const V &src) {
    if (!src) return d;
    if (src->t == T::Dict) {
        for (auto &e : dval(src).entries()) dval(d).set(in, e.first, e.second);
        return d;
    }
    if (src->t == T::Instance && in.getattr_opt(src, "keys")) {
        for (auto &k : in.to_vec(in.call_method(src, "keys"))) dval(d).set(in, k, in.getitem(src, k));
        return d;
    }
    size_t n = 0;
    for (auto &item : in.to_vec(src)) {
        std::vector<V> kv;
        if (item->t == T::Tuple || item->t == T::List) kv = in.to_vec(item);
        else if (item->t == T::Str || item->t == T::Instance || item->t == T::Iter) kv = in.to_vec(item);
        else in.type_error("cannot convert dictionary update sequence element #" + std::to_string(n) + " to a sequence");
        if (kv.size() != 2)
            in.raise("ValueError", "dictionary update sequence element #" + std::to_string(n) + " has length " + std::to_string(kv.size()) + "; 2 is required");
        dval(d).set(in, kv[0], kv[1]);
        n++;
    }
    return d;
}

V minmax(Interp &in, Args &a, bool max, const char *name) {
    V key = a.kwarg("key"), def = a.kwarg("default");
    no_kw(in, a, name);
    std::vector<V> xs;
    if (a.pos.size() == 1) xs = in.to_vec(a.pos[0]);
    else if (a.pos.empty()) in.type_error(std::string(name) + " expected at least 1 argument, got 0");
    else {
        if (def) in.type_error(std::string("Cannot specify a default for ") + name + "() with multiple positional arguments");
        xs = a.pos;
    }
    if (xs.empty()) {
        if (def) return def;
        in.raise("ValueError", std::string(name) + "() iterable argument is empty");
    }
    V best = xs[0], bk = key && key->t != T::None ? in.call(key, {best}) : best;
    for (size_t i = 1; i < xs.size(); i++) {
        V k = key && key->t != T::None ? in.call(key, {xs[i]}) : xs[i];
        if (max ? in.less(bk, k) : in.less(k, bk)) best = xs[i], bk = k;
    }
    return best;
}

std::string base_str(Interp &in, const V &v, int base, const char *prefix) {
    int64_t x = in.to_int(v);
    bool neg = x < 0;
    uint64_t m = neg ? (uint64_t)0 - (uint64_t)x : (uint64_t)x;
    std::string d;
    if (!m) d = "0";
    while (m) {
        int r = (int)(m % base);
        d.insert(d.begin(), (char)(r < 10 ? '0' + r : 'a' + r - 10));
        m /= base;
    }
    return (neg ? "-" : "") + std::string(prefix) + d;
}

// a value that runs code: eval() and exec()
V run_code(Interp &in, Args &a, bool is_eval) {
    const char *name = is_eval ? "eval" : "exec";
    if (a.pos.empty()) in.type_error(std::string(name) + "() missing required argument 'source' (pos 1)");
    const std::string &src = need_str(in, a.pos[0], (std::string(name) + "() arg 1").c_str());
    V g = a.pos.size() > 1 ? a.pos[1] : a.kwarg("globals");
    V l = a.pos.size() > 2 ? a.pos[2] : a.kwarg("locals");
    Frame fr;
    std::shared_ptr<Scope> tmp;
    if (g && g->t != T::None) {
        if (g->t != T::Dict) in.type_error(std::string(name) + "() globals must be a dict, not " + in.type_name(g));
        tmp = std::make_shared<Scope>();
        tmp->module_name = "__main__";
        for (auto &e : dval(g).entries())
            if (e.first->t == T::Str) tmp->vars[sval(e.first)] = e.second;
        if (l && l->t == T::Dict)
            for (auto &e : dval(l).entries())
                if (e.first->t == T::Str) tmp->vars[sval(e.first)] = e.second;
        fr.scope = fr.globals = tmp;
    } else if (!in.frames.empty()) {
        Frame *caller = in.frames.back();
        fr.scope = caller->scope;
        fr.globals = caller->globals;
        fr.code = caller->code && !caller->code->is_class ? nullptr : caller->code;
        fr.fn = caller->fn;
    } else {
        tmp = std::make_shared<Scope>();
        fr.scope = fr.globals = tmp;
    }
    fr.file = "<string>";
    fr.name = "<module>";
    V result = in.None;
    try {
        if (is_eval) result = in.eval(parse_expression(src, "<string>", 1, in).get(), fr);
        else {
            auto body = parse_module(src, "<string>", in);
            in.exec_block(body, fr);
        }
    } catch (SyntaxErr &e) {
        V x = in.mk_exc("SyntaxError", e.msg);
        auto *i = (InstO *)x.get();
        i->attrs["msg"] = in.mk_str(e.msg);
        i->attrs["filename"] = in.mk_str("<string>");
        i->attrs["lineno"] = in.mk_int(e.line);
        i->attrs["offset"] = in.mk_int(e.col);
        throw PyErr{x};
    }
    if (tmp && g && g->t == T::Dict)
        for (auto &kv : tmp->vars) dval(l && l->t == T::Dict ? l : g).set(in, in.mk_str(kv.first), kv.second);
    return result;
}

}  // namespace

// ================= files =================

V Interp::new_file(const std::string &path, const std::string &mode) {
    std::string m = mode;
    if (m.find('+') != std::string::npos) raise("ValueError", "this Python does not support '+' file modes yet");
    char kind = 0;
    for (char c : m) {
        if (strchr("rwax", c)) {
            if (kind) raise("ValueError", "must have exactly one of create/read/write/append mode");
            kind = c;
        } else if (c != 'b' && c != 't')
            raise("ValueError", "invalid mode: '" + mode + "'");
    }
    if (!kind) raise("ValueError", "Must have exactly one of create/read/write/append mode and at most one plus");
    auto f = std::make_shared<FileO>();
    f->path = path;
    f->mode = mode;
    f->host = &host;
    bool dir = false;
    int64_t size = 0;
    int st = host.stat(path, dir, size);
    if (st >= 0 && dir) os_error(EISDIR, path);
    if (kind == 'r') {
        int r = host.read_file(path, f->data);
        if (r < 0) os_error(r, path);
        f->reading = true;
    } else {
        if (kind == 'x' && st >= 0) os_error(EEXIST, path);
        int r = host.write_file(path, "", kind == 'a');
        if (r < 0) os_error(r, path);
        f->writing = true;
        open_files.push_back(f);
    }
    return f;
}

void Interp::close_file(FileO *f) {
    if (f->closed) return;
    if (f->writing && !f->pending.empty()) {
        int r = host.write_file(f->path, f->pending, true);
        f->pending.clear();
        if (r < 0) {
            f->closed = true;
            os_error(r, f->path);
        }
    }
    f->closed = true;
    open_files.erase(std::remove_if(open_files.begin(), open_files.end(),
                                    [f](const std::weak_ptr<FileO> &w) { return w.expired() || w.lock().get() == f; }),
                     open_files.end());
}

// ================= the types and the exceptions =================

void Interp::init_types() {
    auto mk = [&](const char *name, T bt, V *slot, std::vector<V> bases = {}) {
        V c = mk_class(name, bases, bt);
        ((ClassO *)c.get())->dict["__module__"] = mk_str("builtins");
        *slot = c;
        return c;
    };
    mk("object", T::Instance, &t_object);
    ((ClassO *)t_object.get())->dict["__init__"] = mk_builtin("__init__", [](Interp &in, Args &) { return in.None; });
    mk("type", T::Class, &t_type);
    mk("int", T::Int, &t_int);
    mk("bool", T::Bool, &t_bool, {t_int});
    mk("float", T::Float, &t_float);
    mk("str", T::Str, &t_str);
    mk("list", T::List, &t_list);
    mk("tuple", T::Tuple, &t_tuple);
    mk("dict", T::Dict, &t_dict);
    mk("set", T::Set, &t_set);
    mk("NoneType", T::None, &t_none);
    mk("range", T::Range, &t_range);
    mk("slice", T::Slice, &t_slice);
    mk("function", T::Func, &t_function);
    mk("builtin_function_or_method", T::Builtin, &t_builtin);
    mk("method", T::Method, &t_method);
    mk("module", T::Module, &t_module);
    mk("iterator", T::Iter, &t_iter);
    mk("property", T::Property, &t_property);
    mk("staticmethod", T::StaticMethod, &t_staticmethod);
    mk("classmethod", T::ClassMethod, &t_classmethod);
    mk("TextIOWrapper", T::File, &t_file);
    mk("super", T::Super, &t_super);
    mk("dict_view", T::View, &t_view);
    mk("NotImplementedType", T::NotImpl, &t_notimpl);
    mk("ellipsis", T::Ellipsis, &t_ellipsis);
    for (auto *c : {&t_object, &t_type, &t_int, &t_bool, &t_float, &t_str, &t_list, &t_tuple, &t_dict, &t_set, &t_range, &t_slice,
                    &t_property, &t_staticmethod, &t_classmethod, &t_super})
        builtins[((ClassO *)c->get())->name] = *c;
    builtins["frozenset"] = t_set;

    // the exceptions
    auto ex = [&](const char *name, const char *base) {
        V c = mk_class(name, {base ? exc[base] : t_object});
        auto *k = (ClassO *)c.get();
        k->exc = true;
        k->dict["__module__"] = mk_str("builtins");
        exc[name] = c;
        builtins[name] = c;
        return c;
    };
    V base = ex("BaseException", nullptr);
    auto *bk = (ClassO *)base.get();
    bk->dict["__init__"] = mk_builtin("__init__", [](Interp &in, Args &a) {
        if (a.pos.empty()) in.type_error("__init__ needs self");
        auto *self = (InstO *)a.pos[0].get();
        self->attrs["args"] = in.mk_tuple(std::vector<V>(a.pos.begin() + 1, a.pos.end()));
        return in.None;
    });
    bk->dict["__str__"] = mk_builtin("__str__", [](Interp &in, Args &a) {
        auto *self = (InstO *)a.pos[0].get();
        V args = self->attrs.count("args") ? self->attrs["args"] : in.empty_tuple;
        if (args->t != T::Tuple) return in.mk_str(in.str(args));
        auto &xs = tval(args);
        if (xs.empty()) return in.mk_str("");
        if (xs.size() == 1) return in.mk_str(in.isinstance(a.pos[0], in.exc["KeyError"]) ? in.repr(xs[0]) : in.str(xs[0]));
        return in.mk_str(in.repr(args));
    });
    bk->dict["__repr__"] = mk_builtin("__repr__", [](Interp &in, Args &a) {
        auto *self = (InstO *)a.pos[0].get();
        V args = self->attrs.count("args") ? self->attrs["args"] : in.empty_tuple;
        std::string n = self->klass()->name;
        if (args->t == T::Tuple && tval(args).size() == 1) return in.mk_str(n + "(" + in.repr(tval(args)[0]) + ")");
        return in.mk_str(n + in.repr(args));
    });
    bk->dict["with_traceback"] = mk_builtin("with_traceback", [](Interp &, Args &a) { return a.pos[0]; });
    bk->dict["add_note"] = mk_builtin("add_note", [](Interp &in, Args &) { return in.None; });
    ex("SystemExit", "BaseException");
    ex("KeyboardInterrupt", "BaseException");
    ex("GeneratorExit", "BaseException");
    ex("Exception", "BaseException");
    ex("ArithmeticError", "Exception");
    ex("ZeroDivisionError", "ArithmeticError");
    ex("OverflowError", "ArithmeticError");
    ex("FloatingPointError", "ArithmeticError");
    ex("AssertionError", "Exception");
    ex("AttributeError", "Exception");
    ex("BufferError", "Exception");
    ex("EOFError", "Exception");
    ex("ImportError", "Exception");
    ex("ModuleNotFoundError", "ImportError");
    ex("LookupError", "Exception");
    ex("IndexError", "LookupError");
    ex("KeyError", "LookupError");
    ex("MemoryError", "Exception");
    ex("NameError", "Exception");
    ex("UnboundLocalError", "NameError");
    ex("OSError", "Exception");
    builtins["IOError"] = builtins["EnvironmentError"] = exc["OSError"];
    exc["IOError"] = exc["OSError"];
    ex("FileNotFoundError", "OSError");
    ex("FileExistsError", "OSError");
    ex("PermissionError", "OSError");
    ex("IsADirectoryError", "OSError");
    ex("NotADirectoryError", "OSError");
    ex("TimeoutError", "OSError");
    ex("InterruptedError", "OSError");
    ex("ConnectionError", "OSError");
    ex("RuntimeError", "Exception");
    ex("RecursionError", "RuntimeError");
    ex("NotImplementedError", "RuntimeError");
    ex("StopIteration", "Exception");
    ex("SyntaxError", "Exception");
    ex("IndentationError", "SyntaxError");
    ex("TabError", "IndentationError");
    ex("SystemError", "Exception");
    ex("TypeError", "Exception");
    ex("ValueError", "Exception");
    ex("UnicodeError", "ValueError");
    ex("UnicodeDecodeError", "UnicodeError");
    ex("UnicodeEncodeError", "UnicodeError");
    ex("Warning", "Exception");
    ex("UserWarning", "Warning");
    ex("DeprecationWarning", "Warning");
    ex("RuntimeWarning", "Warning");
    ex("SyntaxWarning", "Warning");
}

// ================= the methods of the built-in types =================

void Interp::init_methods() {
    auto &S = methods[(int)T::Str];
    auto &L = methods[(int)T::List];
    auto &Tu = methods[(int)T::Tuple];
    auto &D = methods[(int)T::Dict];
    auto &St = methods[(int)T::Set];
    auto &I = methods[(int)T::Int];
    auto &F = methods[(int)T::Float];
    auto &Fi = methods[(int)T::File];
    auto &R = methods[(int)T::Range];
    auto &It = methods[(int)T::Iter];

    // ---- str
    S["upper"] = [](Interp &in, Args &a) {
        margs(in, a, 0, 0, "upper");
        std::string o;
        for (uint32_t c : cps(sval(a.pos[0]))) o += c == 0xDF ? "SS" : utf8_encode(cp_upper(c));
        return in.mk_str(o);
    };
    S["lower"] = [](Interp &in, Args &a) { margs(in, a, 0, 0, "lower"); return in.mk_str(map_cps(sval(a.pos[0]), cp_lower)); };
    S["casefold"] = S["lower"];
    S["swapcase"] = [](Interp &in, Args &a) {
        return in.mk_str(map_cps(sval(a.pos[0]), [](uint32_t c) { return cp_upper_p(c) ? cp_lower(c) : cp_upper(c); }));
    };
    S["capitalize"] = [](Interp &in, Args &a) {
        auto c = cps(sval(a.pos[0]));
        std::string o;
        for (size_t i = 0; i < c.size(); i++) o += utf8_encode(i == 0 ? cp_upper(c[i]) : cp_lower(c[i]));
        return in.mk_str(o);
    };
    S["title"] = [](Interp &in, Args &a) {
        auto c = cps(sval(a.pos[0]));
        std::string o;
        bool prev = false;
        for (uint32_t x : c) {
            bool letter = cp_alpha(x);
            o += utf8_encode(letter ? (prev ? cp_lower(x) : cp_upper(x)) : x);
            prev = letter || cp_digit(x) || x == '\'';
            if (x == '\'') prev = true;
        }
        return in.mk_str(o);
    };
    auto pred = [](bool (*p)(uint32_t), bool cased) {
        return [p, cased](Interp &in, Args &a) -> V {
            auto c = cps(sval(a.pos[0]));
            if (c.empty()) return in.False;
            bool any = false;
            for (uint32_t x : c) {
                if (cased) {
                    if (cp_upper_p(x) || cp_lower_p(x)) {
                        if (!p(x)) return in.False;
                        any = true;
                    }
                } else if (!p(x))
                    return in.False;
            }
            return in.mk_bool(cased ? any : true);
        };
    };
    S["isdigit"] = pred(cp_digit, false);
    S["isdecimal"] = S["isdigit"];
    S["isnumeric"] = pred([](uint32_t c) { return cp_digit(c) || c == 0xB2 || c == 0xB3 || c == 0xB9 || (c >= 0xBC && c <= 0xBE); }, false);
    S["isalpha"] = pred(cp_alpha, false);
    S["isalnum"] = pred([](uint32_t c) { return cp_alpha(c) || cp_digit(c); }, false);
    S["isspace"] = pred(cp_space, false);
    S["isupper"] = pred(cp_upper_p, true);
    S["islower"] = pred(cp_lower_p, true);
    S["isascii"] = [](Interp &in, Args &a) { return in.mk_bool(((StrO *)a.pos[0].get())->is_ascii()); };
    S["isprintable"] = [](Interp &in, Args &a) {
        for (uint32_t c : cps(sval(a.pos[0])))
            if (c < 0x20 || c == 0x7F || (c >= 0x80 && c < 0xA0)) return in.False;
        return in.True;
    };
    S["isidentifier"] = [](Interp &in, Args &a) {
        auto c = cps(sval(a.pos[0]));
        if (c.empty() || cp_digit(c[0])) return in.False;
        for (uint32_t x : c)
            if (!(cp_alpha(x) || cp_digit(x) || x == '_')) return in.False;
        return in.True;
    };
    S["istitle"] = [](Interp &in, Args &a) {
        bool prev = false, any = false;
        for (uint32_t x : cps(sval(a.pos[0]))) {
            if (cp_upper_p(x)) {
                if (prev) return in.False;
                prev = any = true;
            } else if (cp_lower_p(x)) {
                if (!prev) return in.False;
            } else
                prev = false;
        }
        return in.mk_bool(any);
    };
    S["strip"] = [](Interp &in, Args &a) { margs(in, a, 0, 1, "strip"); return in.mk_str(strip(sval(a.pos[0]), opt(a, 1), 3, in)); };
    S["lstrip"] = [](Interp &in, Args &a) { margs(in, a, 0, 1, "lstrip"); return in.mk_str(strip(sval(a.pos[0]), opt(a, 1), 1, in)); };
    S["rstrip"] = [](Interp &in, Args &a) { margs(in, a, 0, 1, "rstrip"); return in.mk_str(strip(sval(a.pos[0]), opt(a, 1), 2, in)); };
    auto splitter = [](bool right) {
        return [right](Interp &in, Args &a) -> V {
            V sep = opt(a, 1, "sep"), mx = opt(a, 2, "maxsplit");
            int64_t maxsplit = mx ? in.to_int(mx) : -1;
            if (!sep || sep->t == T::None) return split_ws(in, sval(a.pos[0]), maxsplit, right);
            return split_sep(in, sval(a.pos[0]), need_str(in, sep, "sep"), maxsplit, right);
        };
    };
    S["split"] = splitter(false);
    S["rsplit"] = splitter(true);
    S["splitlines"] = [](Interp &in, Args &a) {
        V ke = opt(a, 1, "keepends");
        bool keep = ke && in.truthy(ke);
        const std::string &s = sval(a.pos[0]);
        std::vector<V> o;
        size_t start = 0, i = 0;
        while (i < s.size()) {
            char c = s[i];
            if (c == '\n' || c == '\r' || c == '\v' || c == '\f' || c == '\x1c' || c == '\x1d' || c == '\x1e') {
                size_t e = i + ((c == '\r' && i + 1 < s.size() && s[i + 1] == '\n') ? 2 : 1);
                o.push_back(in.mk_str(s.substr(start, (keep ? e : i) - start)));
                start = i = e;
            } else
                i++;
        }
        if (start < s.size()) o.push_back(in.mk_str(s.substr(start)));
        return in.mk_list(o);
    };
    S["join"] = [](Interp &in, Args &a) {
        margs(in, a, 1, 1, "join");
        const std::string &sep = sval(a.pos[0]);
        std::string o;
        size_t i = 0;
        for (auto &x : in.to_vec(a.pos[1])) {
            if (x->t != T::Str) in.type_error("sequence item " + std::to_string(i) + ": expected str instance, " + in.type_name(x) + " found");
            if (i++) o += sep;
            o += sval(x);
        }
        return in.mk_str(o);
    };
    S["replace"] = [](Interp &in, Args &a) {
        margs(in, a, 2, 3, "replace");
        const std::string &s = sval(a.pos[0]);
        const std::string &old = need_str(in, a.pos[1], "replace() argument 1");
        const std::string &nw = need_str(in, a.pos[2], "replace() argument 2");
        int64_t count = a.pos.size() > 3 ? in.to_int(a.pos[3]) : -1;
        std::string o;
        if (old.empty()) {
            int64_t n = 0;
            size_t i = 0;
            uint32_t cp;
            if (count != 0) o += nw, n++;
            while (i < s.size()) {
                size_t b = i;
                utf8_next(s, i, cp);
                o += s.substr(b, i - b);
                if (count < 0 || n < count) o += nw, n++;
            }
            return in.mk_str(o);
        }
        size_t a0 = 0;
        int64_t n = 0;
        for (;;) {
            size_t b = s.find(old, a0);
            if (b == std::string::npos || (count >= 0 && n >= count)) break;
            o += s.substr(a0, b - a0) + nw;
            a0 = b + old.size();
            n++;
        }
        o += s.substr(a0);
        return in.mk_str(o);
    };
    S["find"] = [](Interp &in, Args &a) { margs(in, a, 1, 3, "find"); return in.mk_int(find_in(in, a, false, false)); };
    S["rfind"] = [](Interp &in, Args &a) { margs(in, a, 1, 3, "rfind"); return in.mk_int(find_in(in, a, true, false)); };
    S["index"] = [](Interp &in, Args &a) { margs(in, a, 1, 3, "index"); return in.mk_int(find_in(in, a, false, true)); };
    S["rindex"] = [](Interp &in, Args &a) { margs(in, a, 1, 3, "rindex"); return in.mk_int(find_in(in, a, true, true)); };
    S["count"] = [](Interp &in, Args &a) {
        margs(in, a, 1, 3, "count");
        const std::string &s = sval(a.pos[0]);
        const std::string &sub = need_str(in, a.pos[1], "must be str, not");
        size_t from = byte_index(in, a.pos[0], a.pos.size() > 2 ? a.pos[2] : nullptr, false);
        size_t to = byte_index(in, a.pos[0], a.pos.size() > 3 ? a.pos[3] : nullptr, true);
        if (from > to) return in.mk_int(0);
        std::string part = s.substr(from, to - from);
        if (sub.empty()) return in.mk_int((int64_t)StrO(part).chars() + 1);
        int64_t n = 0;
        for (size_t i = part.find(sub); i != std::string::npos; i = part.find(sub, i + sub.size())) n++;
        return in.mk_int(n);
    };
    auto affix = [](bool end) {
        return [end](Interp &in, Args &a) -> V {
            margs(in, a, 1, 3, end ? "endswith" : "startswith");
            const std::string &s = sval(a.pos[0]);
            size_t from = byte_index(in, a.pos[0], a.pos.size() > 2 ? a.pos[2] : nullptr, false);
            size_t to = byte_index(in, a.pos[0], a.pos.size() > 3 ? a.pos[3] : nullptr, true);
            std::string part = from <= to ? s.substr(from, to - from) : "";
            std::vector<V> cands = a.pos[1]->t == T::Tuple ? tval(a.pos[1]) : std::vector<V>{a.pos[1]};
            for (auto &c : cands) {
                if (c->t != T::Str)
                    in.type_error(std::string(end ? "endswith" : "startswith") + " first arg must be str or a tuple of str, not " + in.type_name(c));
                const std::string &x = sval(c);
                if (x.size() <= part.size() && (end ? part.compare(part.size() - x.size(), x.size(), x) == 0 : part.compare(0, x.size(), x) == 0))
                    return in.True;
            }
            return in.False;
        };
    };
    S["startswith"] = affix(false);
    S["endswith"] = affix(true);
    S["ljust"] = [](Interp &in, Args &a) { margs(in, a, 1, 2, "ljust"); return in.mk_str(pad_to(in, a.pos[0], {a.pos.begin() + 1, a.pos.end()}, 0)); };
    S["rjust"] = [](Interp &in, Args &a) { margs(in, a, 1, 2, "rjust"); return in.mk_str(pad_to(in, a.pos[0], {a.pos.begin() + 1, a.pos.end()}, 1)); };
    S["center"] = [](Interp &in, Args &a) { margs(in, a, 1, 2, "center"); return in.mk_str(pad_to(in, a.pos[0], {a.pos.begin() + 1, a.pos.end()}, 2)); };
    S["zfill"] = [](Interp &in, Args &a) {
        margs(in, a, 1, 1, "zfill");
        std::string s = sval(a.pos[0]);
        int64_t w = in.to_int(a.pos[1]), n = (int64_t)((StrO *)a.pos[0].get())->chars();
        if (w <= n) return in.mk_str(s);
        std::string sign;
        if (!s.empty() && (s[0] == '+' || s[0] == '-')) sign = s.substr(0, 1), s = s.substr(1);
        return in.mk_str(sign + std::string(w - n, '0') + s);
    };
    S["format"] = [](Interp &in, Args &a) {
        std::string f = sval(a.pos[0]);
        a.pos.erase(a.pos.begin());
        return in.mk_str(str_format(in, f, a));
    };
    S["format_map"] = [](Interp &in, Args &a) {
        margs(in, a, 1, 1, "format_map");
        Args b;
        if (a.pos[1]->t != T::Dict) in.type_error("format_map() argument must be a dict");
        for (auto &e : dval(a.pos[1]).entries())
            if (e.first->t == T::Str) b.kw.push_back({sval(e.first), e.second});
        return in.mk_str(str_format(in, sval(a.pos[0]), b));
    };
    auto part = [](bool right) {
        return [right](Interp &in, Args &a) -> V {
            margs(in, a, 1, 1, right ? "rpartition" : "partition");
            const std::string &s = sval(a.pos[0]);
            const std::string &sep = need_str(in, a.pos[1], "partition() argument");
            if (sep.empty()) in.raise("ValueError", "empty separator");
            size_t i = right ? s.rfind(sep) : s.find(sep);
            if (i == std::string::npos)
                return right ? in.mk_tuple({in.mk_str(""), in.mk_str(""), a.pos[0]}) : in.mk_tuple({a.pos[0], in.mk_str(""), in.mk_str("")});
            return in.mk_tuple({in.mk_str(s.substr(0, i)), a.pos[1], in.mk_str(s.substr(i + sep.size()))});
        };
    };
    S["partition"] = part(false);
    S["rpartition"] = part(true);
    S["removeprefix"] = [](Interp &in, Args &a) {
        margs(in, a, 1, 1, "removeprefix");
        const std::string &s = sval(a.pos[0]), &p = need_str(in, a.pos[1], "removeprefix() argument");
        return s.compare(0, p.size(), p) == 0 ? in.mk_str(s.substr(p.size())) : a.pos[0];
    };
    S["removesuffix"] = [](Interp &in, Args &a) {
        margs(in, a, 1, 1, "removesuffix");
        const std::string &s = sval(a.pos[0]), &p = need_str(in, a.pos[1], "removesuffix() argument");
        return !p.empty() && s.size() >= p.size() && s.compare(s.size() - p.size(), p.size(), p) == 0 ? in.mk_str(s.substr(0, s.size() - p.size())) : a.pos[0];
    };
    S["expandtabs"] = [](Interp &in, Args &a) {
        int64_t ts = a.pos.size() > 1 ? in.to_int(a.pos[1]) : 8;
        std::string o;
        int64_t col = 0;
        for (uint32_t c : cps(sval(a.pos[0]))) {
            if (c == '\t') {
                int64_t n = ts > 0 ? ts - col % ts : 0;
                o += std::string(n, ' ');
                col += n;
            } else {
                o += utf8_encode(c);
                col = c == '\n' || c == '\r' ? 0 : col + 1;
            }
        }
        return in.mk_str(o);
    };
    S["encode"] = [](Interp &, Args &a) { return a.pos[0]; };  // no bytes yet: the text itself (UTF-8)
    S["maketrans"] = [](Interp &in, Args &a) {
        // str.maketrans(x[, y[, z]]): here the first argument is x (it is called on the class)
        V d = in.mk_dict();
        if (a.pos.size() == 1) {
            if (a.pos[0]->t != T::Dict) in.type_error("if you give only one argument to maketrans it must be a dict");
            for (auto &e : dval(a.pos[0]).entries()) {
                V k = e.first->t == T::Str ? in.mk_int(cps(sval(e.first))[0]) : e.first;
                dval(d).set(in, k, e.second);
            }
            return d;
        }
        auto x = cps(need_str(in, a.pos[0], "maketrans() argument 1")), y = cps(need_str(in, a.pos[1], "maketrans() argument 2"));
        if (x.size() != y.size()) in.raise("ValueError", "the first two maketrans arguments must have equal length");
        for (size_t i = 0; i < x.size(); i++) dval(d).set(in, in.mk_int(x[i]), in.mk_int(y[i]));
        if (a.pos.size() > 2)
            for (uint32_t c : cps(need_str(in, a.pos[2], "maketrans() argument 3"))) dval(d).set(in, in.mk_int(c), in.None);
        return d;
    };
    S["translate"] = [](Interp &in, Args &a) {
        margs(in, a, 1, 1, "translate");
        std::string o;
        for (uint32_t c : cps(sval(a.pos[0]))) {
            V r;
            try {
                r = in.getitem(a.pos[1], in.mk_int(c));
            } catch (PyErr &e) {
                if (!in.isinstance(e.exc, in.exc["LookupError"])) throw;
                o += utf8_encode(c);
                continue;
            }
            if (r->t == T::None) continue;
            if (r->t == T::Str) o += sval(r);
            else o += utf8_encode((uint32_t)in.to_int(r));
        }
        return in.mk_str(o);
    };

    // ---- list
    L["append"] = [](Interp &in, Args &a) { margs(in, a, 1, 1, "append"); lval(a.pos[0]).push_back(a.pos[1]); return in.None; };
    L["extend"] = [](Interp &in, Args &a) {
        margs(in, a, 1, 1, "extend");
        auto add = in.to_vec(a.pos[1]);
        lval(a.pos[0]).insert(lval(a.pos[0]).end(), add.begin(), add.end());
        return in.None;
    };
    L["insert"] = [](Interp &in, Args &a) {
        margs(in, a, 2, 2, "insert");
        auto &xs = lval(a.pos[0]);
        int64_t i = in.to_int(a.pos[1]), n = (int64_t)xs.size();
        if (i < 0) i = std::max<int64_t>(0, i + n);
        if (i > n) i = n;
        xs.insert(xs.begin() + i, a.pos[2]);
        return in.None;
    };
    L["pop"] = [](Interp &in, Args &a) {
        margs(in, a, 0, 1, "pop");
        auto &xs = lval(a.pos[0]);
        if (xs.empty()) in.raise("IndexError", "pop from empty list");
        int64_t i = a.pos.size() > 1 ? in.to_int(a.pos[1]) : -1, n = (int64_t)xs.size();
        if (i < 0) i += n;
        if (i < 0 || i >= n) in.raise("IndexError", "pop index out of range");
        V v = xs[i];
        xs.erase(xs.begin() + i);
        return v;
    };
    L["remove"] = [](Interp &in, Args &a) {
        margs(in, a, 1, 1, "remove");
        auto &xs = lval(a.pos[0]);
        for (size_t i = 0; i < xs.size(); i++)
            if (in.eq(xs[i], a.pos[1])) {
                xs.erase(xs.begin() + (long)i);
                return in.None;
            }
        in.raise("ValueError", "list.remove(x): x not in list");
    };
    auto seq_index = [](const char *what) {
        return [what](Interp &in, Args &a) -> V {
            margs(in, a, 1, 3, "index");
            auto &xs = a.pos[0]->t == T::List ? lval(a.pos[0]) : tval(a.pos[0]);
            int64_t n = (int64_t)xs.size();
            int64_t from = a.pos.size() > 2 ? in.to_int(a.pos[2]) : 0, to = a.pos.size() > 3 ? in.to_int(a.pos[3]) : n;
            if (from < 0) from = std::max<int64_t>(0, from + n);
            if (to < 0) to += n;
            for (int64_t i = from; i < std::min(to, n); i++)
                if (in.eq(xs[i], a.pos[1])) return in.mk_int(i);
            in.raise("ValueError", std::string(what) + ".index(x): x not in " + what);
        };
    };
    L["index"] = seq_index("list");
    Tu["index"] = seq_index("tuple");
    auto seq_count = [](Interp &in, Args &a) {
        margs(in, a, 1, 1, "count");
        auto &xs = a.pos[0]->t == T::List ? lval(a.pos[0]) : tval(a.pos[0]);
        int64_t n = 0;
        for (auto &x : xs) n += in.eq(x, a.pos[1]);
        return in.mk_int(n);
    };
    L["count"] = seq_count;
    Tu["count"] = seq_count;
    L["sort"] = [](Interp &in, Args &a) {
        V key = a.kwarg("key"), rev = a.kwarg("reverse");
        no_kw(in, a, "sort");
        margs(in, a, 0, 0, "sort");
        V r = sorted_list(in, lval(a.pos[0]), key, rev && in.truthy(rev));
        lval(a.pos[0]) = lval(r);
        return in.None;
    };
    L["reverse"] = [](Interp &in, Args &a) { std::reverse(lval(a.pos[0]).begin(), lval(a.pos[0]).end()); return in.None; };
    L["clear"] = [](Interp &in, Args &a) { lval(a.pos[0]).clear(); return in.None; };
    L["copy"] = [](Interp &in, Args &a) { return in.mk_list(lval(a.pos[0])); };

    // ---- dict
    D["keys"] = [](Interp &, Args &a) -> V { return std::make_shared<ViewO>(a.pos[0], 0); };
    D["values"] = [](Interp &, Args &a) -> V { return std::make_shared<ViewO>(a.pos[0], 1); };
    D["items"] = [](Interp &, Args &a) -> V { return std::make_shared<ViewO>(a.pos[0], 2); };
    D["get"] = [](Interp &in, Args &a) {
        margs(in, a, 1, 2, "get");
        V v = dval(a.pos[0]).get(in, a.pos[1]);
        return v ? v : a.pos.size() > 2 ? a.pos[2] : in.None;
    };
    D["pop"] = [](Interp &in, Args &a) {
        margs(in, a, 1, 2, "pop");
        V v = dval(a.pos[0]).get(in, a.pos[1]);
        if (v) {
            dval(a.pos[0]).erase(in, a.pos[1]);
            return v;
        }
        if (a.pos.size() > 2) return a.pos[2];
        throw PyErr{in.mk_exc(in.exc["KeyError"], {a.pos[1]})};
    };
    D["popitem"] = [](Interp &in, Args &a) {
        auto &d = dval(a.pos[0]);
        if (!d.size()) in.raise("KeyError", "'popitem(): dictionary is empty'");
        auto all = d.entries();
        auto last = all.back();
        d.erase(in, last.first);
        return in.mk_tuple({last.first, last.second});
    };
    D["setdefault"] = [](Interp &in, Args &a) {
        margs(in, a, 1, 2, "setdefault");
        V v = dval(a.pos[0]).get(in, a.pos[1]);
        if (v) return v;
        V def = a.pos.size() > 2 ? a.pos[2] : in.None;
        dval(a.pos[0]).set(in, a.pos[1], def);
        return def;
    };
    D["update"] = [](Interp &in, Args &a) {
        margs(in, a, 0, 1, "update");
        dict_from(in, a.pos[0], a.pos.size() > 1 ? a.pos[1] : nullptr);
        for (auto &kv : a.kw) dval(a.pos[0]).set(in, in.mk_str(kv.first), kv.second);
        return in.None;
    };
    D["clear"] = [](Interp &in, Args &a) { dval(a.pos[0]).clear(); return in.None; };
    D["copy"] = [](Interp &in, Args &a) {
        V d = in.mk_dict();
        dval(d) = dval(a.pos[0]);
        return d;
    };
    D["fromkeys"] = [](Interp &in, Args &a) {
        // dict.fromkeys(keys[, value]): called on the class, so the keys come first
        size_t at = !a.pos.empty() && a.pos[0]->t == T::Dict && a.pos.size() >= 2 ? 1 : 0;
        if (a.pos.size() <= at) in.type_error("fromkeys expected at least 1 argument, got 0");
        V d = in.mk_dict();
        V val = a.pos.size() > at + 1 ? a.pos[at + 1] : in.None;
        for (auto &k : in.to_vec(a.pos[at])) dval(d).set(in, k, val);
        return d;
    };

    // ---- set
    St["add"] = [](Interp &in, Args &a) { margs(in, a, 1, 1, "add"); setval(a.pos[0]).set(in, a.pos[1], in.None); return in.None; };
    St["remove"] = [](Interp &in, Args &a) {
        margs(in, a, 1, 1, "remove");
        if (!setval(a.pos[0]).erase(in, a.pos[1])) throw PyErr{in.mk_exc(in.exc["KeyError"], {a.pos[1]})};
        return in.None;
    };
    St["discard"] = [](Interp &in, Args &a) { margs(in, a, 1, 1, "discard"); setval(a.pos[0]).erase(in, a.pos[1]); return in.None; };
    St["pop"] = [](Interp &in, Args &a) {
        auto &s = setval(a.pos[0]);
        if (!s.size()) in.raise("KeyError", "'pop from an empty set'");
        V k = s.entries().front().first;
        s.erase(in, k);
        return k;
    };
    St["clear"] = [](Interp &in, Args &a) { setval(a.pos[0]).clear(); return in.None; };
    St["copy"] = [](Interp &in, Args &a) {
        V s = in.mk_set();
        setval(s) = setval(a.pos[0]);
        return s;
    };
    auto as_set = [](Interp &in, const V &v) {
        if (v->t == T::Set) return v;
        V s = in.mk_set();
        for (auto &x : in.to_vec(v)) setval(s).set(in, x, in.None);
        return s;
    };
    auto set_op = [as_set](int op, bool update) {
        return [as_set, op, update](Interp &in, Args &a) -> V {
            V r = a.pos[0];
            if (!update) {
                r = in.mk_set();
                setval(r) = setval(a.pos[0]);
            }
            for (size_t i = 1; i < a.pos.size(); i++) {
                V x = in.binop(op, r, as_set(in, a.pos[i]));
                setval(r) = setval(x);
            }
            return update ? in.None : r;
        };
    };
    St["union"] = set_op(O_OR, false);
    St["intersection"] = set_op(O_AND, false);
    St["difference"] = set_op(O_SUB, false);
    St["symmetric_difference"] = set_op(O_XOR, false);
    St["update"] = set_op(O_OR, true);
    St["intersection_update"] = set_op(O_AND, true);
    St["difference_update"] = set_op(O_SUB, true);
    St["symmetric_difference_update"] = set_op(O_XOR, true);
    St["issubset"] = [as_set](Interp &in, Args &a) { margs(in, a, 1, 1, "issubset"); return in.compare(O_LE, a.pos[0], as_set(in, a.pos[1])); };
    St["issuperset"] = [as_set](Interp &in, Args &a) { margs(in, a, 1, 1, "issuperset"); return in.compare(O_GE, a.pos[0], as_set(in, a.pos[1])); };
    St["isdisjoint"] = [as_set](Interp &in, Args &a) {
        margs(in, a, 1, 1, "isdisjoint");
        V o = as_set(in, a.pos[1]);
        for (auto &e : setval(a.pos[0]).entries())
            if (setval(o).has(in, e.first)) return in.False;
        return in.True;
    };

    // ---- numbers
    I["bit_length"] = [](Interp &in, Args &a) {
        int64_t x = in.to_int(a.pos[0]);
        uint64_t m = x < 0 ? (uint64_t)0 - (uint64_t)x : (uint64_t)x;
        int n = 0;
        while (m) n++, m >>= 1;
        return in.mk_int(n);
    };
    I["bit_count"] = [](Interp &in, Args &a) {
        int64_t x = in.to_int(a.pos[0]);
        uint64_t m = x < 0 ? (uint64_t)0 - (uint64_t)x : (uint64_t)x;
        return in.mk_int(__builtin_popcountll(m));
    };
    I["conjugate"] = [](Interp &in, Args &a) { return in.mk_int(in.to_int(a.pos[0])); };
    I["is_integer"] = [](Interp &in, Args &) { return in.True; };
    I["__index__"] = I["conjugate"];
    F["is_integer"] = [](Interp &in, Args &a) { double d = fval(a.pos[0]); return in.mk_bool(std::isfinite(d) && std::floor(d) == d); };
    F["conjugate"] = [](Interp &, Args &a) { return a.pos[0]; };
    F["as_integer_ratio"] = [](Interp &in, Args &a) {
        double d = fval(a.pos[0]);
        if (!std::isfinite(d)) in.raise(std::isnan(d) ? "ValueError" : "OverflowError", "cannot convert to integer ratio");
        int64_t den = 1;
        while (std::floor(d) != d && den < ((int64_t)1 << 52)) d *= 2, den *= 2;
        if (std::fabs(d) >= 9.2e18) in.raise("OverflowError", "integer too large (this Python has no big integers)");
        int64_t num = (int64_t)d;
        while (den > 1 && num % 2 == 0) num /= 2, den /= 2;
        return in.mk_tuple({in.mk_int(num), in.mk_int(den)});
    };

    // ---- range and iterators
    R["count"] = [](Interp &in, Args &a) { return in.mk_int(in.contains(a.pos[0], a.pos[1]) ? 1 : 0); };
    R["index"] = [](Interp &in, Args &a) {
        auto *r = (RangeO *)a.pos[0].get();
        if (!in.contains(a.pos[0], a.pos[1])) in.raise("ValueError", in.repr(a.pos[1]) + " is not in range");
        return in.mk_int((in.to_int(a.pos[1]) - r->start) / r->step);
    };
    It["__next__"] = [](Interp &in, Args &a) {
        V v;
        if (!in.next(a.pos[0], v)) in.raise("StopIteration", "");
        return v;
    };
    It["__iter__"] = [](Interp &, Args &a) { return a.pos[0]; };

    // ---- files
    auto open_for = [](Interp &in, const V &self, bool read) -> FileO * {
        auto *f = (FileO *)self.get();
        if (f->closed) in.raise("ValueError", "I/O operation on closed file.");
        if (read && !f->reading) in.raise("OSError", "File not open for reading");
        if (!read && !f->writing) in.raise("OSError", "File not open for writing");
        return f;
    };
    Fi["read"] = [open_for](Interp &in, Args &a) {
        FileO *f = open_for(in, a.pos[0], true);
        int64_t n = a.pos.size() > 1 && a.pos[1]->t != T::None ? in.to_int(a.pos[1]) : -1;
        if (n < 0) {
            std::string s = f->data.substr(std::min(f->pos, f->data.size()));
            f->pos = f->data.size();
            return in.mk_str(s);
        }
        std::string rest = f->data.substr(std::min(f->pos, f->data.size()));
        std::string s = StrO(rest).sub(0, (size_t)n);
        f->pos += s.size();
        return in.mk_str(s);
    };
    Fi["readline"] = [open_for](Interp &in, Args &a) {
        FileO *f = open_for(in, a.pos[0], true);
        if (f->pos >= f->data.size()) return in.mk_str("");
        size_t e = f->data.find('\n', f->pos);
        e = e == std::string::npos ? f->data.size() : e + 1;
        std::string s = f->data.substr(f->pos, e - f->pos);
        f->pos = e;
        return in.mk_str(s);
    };
    Fi["readlines"] = [open_for](Interp &in, Args &a) {
        FileO *f = open_for(in, a.pos[0], true);
        std::vector<V> o;
        while (f->pos < f->data.size()) {
            size_t e = f->data.find('\n', f->pos);
            e = e == std::string::npos ? f->data.size() : e + 1;
            o.push_back(in.mk_str(f->data.substr(f->pos, e - f->pos)));
            f->pos = e;
        }
        return in.mk_list(o);
    };
    Fi["write"] = [open_for](Interp &in, Args &a) {
        margs(in, a, 1, 1, "write");
        FileO *f = open_for(in, a.pos[0], false);
        if (a.pos[1]->t != T::Str) in.type_error("write() argument must be str, not " + in.type_name(a.pos[1]));
        f->pending += sval(a.pos[1]);
        if (f->pending.size() > 65536) {
            int r = in.host.write_file(f->path, f->pending, true);
            f->pending.clear();
            if (r < 0) in.os_error(r, f->path);
        }
        return in.mk_int((int64_t)((StrO *)a.pos[1].get())->chars());
    };
    Fi["writelines"] = [open_for](Interp &in, Args &a) {
        FileO *f = open_for(in, a.pos[0], false);
        for (auto &x : in.to_vec(a.pos[1])) {
            if (x->t != T::Str) in.type_error("write() argument must be str, not " + in.type_name(x));
            f->pending += sval(x);
        }
        return in.None;
    };
    Fi["flush"] = [](Interp &in, Args &a) {
        auto *f = (FileO *)a.pos[0].get();
        if (f->writing && !f->pending.empty() && !f->closed) {
            int r = in.host.write_file(f->path, f->pending, true);
            f->pending.clear();
            if (r < 0) in.os_error(r, f->path);
        }
        return in.None;
    };
    Fi["close"] = [](Interp &in, Args &a) { in.close_file((FileO *)a.pos[0].get()); return in.None; };
    Fi["__enter__"] = [](Interp &, Args &a) { return a.pos[0]; };
    Fi["__exit__"] = [](Interp &in, Args &a) { in.close_file((FileO *)a.pos[0].get()); return in.False; };
    Fi["seek"] = [](Interp &in, Args &a) {
        auto *f = (FileO *)a.pos[0].get();
        int64_t p = in.to_int(a.pos.at(1));
        if (f->reading) f->pos = (size_t)std::max<int64_t>(0, std::min<int64_t>(p, (int64_t)f->data.size()));
        return in.mk_int(p);
    };
    Fi["tell"] = [](Interp &in, Args &a) {
        auto *f = (FileO *)a.pos[0].get();
        return in.mk_int(f->reading ? (int64_t)f->pos : (int64_t)f->pending.size());
    };
    Fi["readable"] = [](Interp &in, Args &a) { return in.mk_bool(((FileO *)a.pos[0].get())->reading); };
    Fi["writable"] = [](Interp &in, Args &a) { return in.mk_bool(((FileO *)a.pos[0].get())->writing); };
}

// ================= the built-in functions =================

void Interp::init_builtins() {
    auto def = [&](const char *name, Native fn) { builtins[name] = mk_builtin(name, std::move(fn)); };
    auto ctor = [&](V &cls, Native fn) { ((ClassO *)cls.get())->ctor = std::move(fn); };

    builtins["None"] = None;
    builtins["NotImplemented"] = NotImpl;
    builtins["Ellipsis"] = Ellipsis;
    builtins["__name__"] = mk_str("builtins");

    def("print", [](Interp &in, Args &a) {
        V sep = a.kwarg("sep"), end = a.kwarg("end"), file = a.kwarg("file"), fl = a.kwarg("flush");
        no_kw(in, a, "print");
        std::string s = sep && sep->t != T::None ? need_str(in, sep, "sep") : " ";
        std::string e = end && end->t != T::None ? need_str(in, end, "end") : "\n";
        std::string o;
        for (size_t i = 0; i < a.pos.size(); i++) o += (i ? s : "") + in.str(a.pos[i]);
        o += e;
        if (file && file->t != T::None) {
            in.call_method(file, "write", {in.mk_str(o)});
            if (fl && in.truthy(fl)) in.call_method(file, "flush");
        } else {
            in.out(o);
            if (fl && in.truthy(fl)) in.flush();
        }
        return in.None;
    });
    def("input", [](Interp &in, Args &a) {
        nargs(in, a, 0, 1, "input");
        if (!a.pos.empty()) in.out(in.str(a.pos[0]));
        in.flush();
        std::string line;
        if (!in.host.read_line(line)) in.raise("EOFError", "EOF when reading a line");
        if (!line.empty() && line.back() == '\r') line.pop_back();
        return in.mk_str(line);
    });
    def("len", [](Interp &in, Args &a) { nargs(in, a, 1, 1, "len"); return in.mk_int(in.len(a.pos[0])); });
    def("abs", [](Interp &in, Args &a) {
        nargs(in, a, 1, 1, "abs");
        V x = a.pos[0];
        if (x->t == T::Float) return in.mk_float(std::fabs(fval(x)));
        if (x->t == T::Int || x->t == T::Bool) {
            int64_t v = in.to_int(x);
            if (v == INT64_MIN) in.raise("OverflowError", "integer too large (this Python has no big integers)");
            return in.mk_int(v < 0 ? -v : v);
        }
        if (V f = in.special(x, "__abs__")) return in.call(f);
        in.type_error("bad operand type for abs(): '" + in.type_name(x) + "'");
    });
    def("all", [](Interp &in, Args &a) {
        nargs(in, a, 1, 1, "all");
        V it = in.iter(a.pos[0]), x;
        while (in.next(it, x))
            if (!in.truthy(x)) return in.False;
        return in.True;
    });
    def("any", [](Interp &in, Args &a) {
        nargs(in, a, 1, 1, "any");
        V it = in.iter(a.pos[0]), x;
        while (in.next(it, x))
            if (in.truthy(x)) return in.True;
        return in.False;
    });
    def("bin", [](Interp &in, Args &a) { nargs(in, a, 1, 1, "bin"); return in.mk_str(base_str(in, a.pos[0], 2, "0b")); });
    def("oct", [](Interp &in, Args &a) { nargs(in, a, 1, 1, "oct"); return in.mk_str(base_str(in, a.pos[0], 8, "0o")); });
    def("hex", [](Interp &in, Args &a) { nargs(in, a, 1, 1, "hex"); return in.mk_str(base_str(in, a.pos[0], 16, "0x")); });
    def("callable", [](Interp &in, Args &a) {
        nargs(in, a, 1, 1, "callable");
        V x = a.pos[0];
        return in.mk_bool(x->t == T::Func || x->t == T::Builtin || x->t == T::Class || x->t == T::Method ||
                          (x->t == T::Instance && in.special(x, "__call__")));
    });
    def("chr", [](Interp &in, Args &a) {
        nargs(in, a, 1, 1, "chr");
        int64_t c = in.to_int(a.pos[0]);
        if (c < 0 || c > 0x10FFFF) in.raise("ValueError", "chr() arg not in range(0x110000)");
        return in.mk_str(utf8_encode((uint32_t)c));
    });
    def("ord", [](Interp &in, Args &a) {
        nargs(in, a, 1, 1, "ord");
        if (a.pos[0]->t != T::Str) in.type_error("ord() expected string of length 1, but " + in.type_name(a.pos[0]) + " found");
        auto c = cps(sval(a.pos[0]));
        if (c.size() != 1) in.type_error("ord() expected a character, but string of length " + std::to_string(c.size()) + " found");
        return in.mk_int(c[0]);
    });
    def("divmod", [](Interp &in, Args &a) {
        nargs(in, a, 2, 2, "divmod");
        return in.mk_tuple({in.binop(O_FLOORDIV, a.pos[0], a.pos[1]), in.binop(O_MOD, a.pos[0], a.pos[1])});
    });
    def("enumerate", [](Interp &in, Args &a) {
        V st = a.kwarg("start");
        nargs(in, a, 1, 2, "enumerate");
        int64_t i = st ? in.to_int(st) : a.pos.size() > 1 ? in.to_int(a.pos[1]) : 0;
        V it = in.iter(a.pos[0]);
        return in.mk_iter([it, i](Interp &in, V &out) mutable {
            V x;
            if (!in.next(it, x)) return false;
            out = in.mk_tuple({in.mk_int(i++), x});
            return true;
        }, "enumerate");
    });
    def("filter", [](Interp &in, Args &a) {
        nargs(in, a, 2, 2, "filter");
        V f = a.pos[0], it = in.iter(a.pos[1]);
        return in.mk_iter([f, it](Interp &in, V &out) {
            V x;
            while (in.next(it, x))
                if (f->t == T::None ? in.truthy(x) : in.truthy(in.call(f, {x}))) {
                    out = x;
                    return true;
                }
            return false;
        }, "filter");
    });
    def("map", [](Interp &in, Args &a) {
        if (a.pos.size() < 2) in.type_error("map() must have at least two arguments.");
        V f = a.pos[0];
        std::vector<V> its;
        for (size_t i = 1; i < a.pos.size(); i++) its.push_back(in.iter(a.pos[i]));
        return in.mk_iter([f, its](Interp &in, V &out) {
            std::vector<V> args;
            for (auto &it : its) {
                V x;
                if (!in.next(it, x)) return false;
                args.push_back(x);
            }
            out = in.call(f, args);
            return true;
        }, "map");
    });
    def("zip", [](Interp &in, Args &a) {
        V strict = a.kwarg("strict");
        no_kw(in, a, "zip");
        std::vector<V> its;
        for (auto &p : a.pos) its.push_back(in.iter(p));
        bool s = strict && in.truthy(strict);
        return in.mk_iter([its, s](Interp &in, V &out) {
            if (its.empty()) return false;
            std::vector<V> xs;
            for (size_t k = 0; k < its.size(); k++) {
                V x;
                if (!in.next(its[k], x)) {
                    if (s && k > 0) in.raise("ValueError", "zip() argument " + std::to_string(k + 1) + " is shorter than argument 1");
                    if (s && k == 0)
                        for (size_t j = 1; j < its.size(); j++) {
                            V y;
                            if (in.next(its[j], y)) in.raise("ValueError", "zip() argument " + std::to_string(j + 1) + " is longer than argument 1");
                        }
                    return false;
                }
                xs.push_back(x);
            }
            out = in.mk_tuple(xs);
            return true;
        }, "zip");
    });
    def("reversed", [](Interp &in, Args &a) {
        nargs(in, a, 1, 1, "reversed");
        V x = a.pos[0];
        if (V f = in.special(x, "__reversed__")) return in.call(f);
        if (x->t == T::Dict || x->t == T::View || x->t == T::List || x->t == T::Tuple || x->t == T::Str || x->t == T::Range || x->t == T::Instance) {
            std::vector<V> xs;
            if (x->t == T::Instance) {
                int64_t n = in.len(x);
                for (int64_t i = n - 1; i >= 0; i--) xs.push_back(in.getitem(x, in.mk_int(i)));
            } else {
                xs = in.to_vec(x);
                std::reverse(xs.begin(), xs.end());
            }
            size_t i = 0;
            return in.mk_iter([xs, i](Interp &, V &out) mutable {
                if (i >= xs.size()) return false;
                out = xs[i++];
                return true;
            }, "reversed");
        }
        in.type_error("'" + in.type_name(x) + "' object is not reversible");
    });
    def("sorted", [](Interp &in, Args &a) {
        V key = a.kwarg("key"), rev = a.kwarg("reverse");
        no_kw(in, a, "sorted");
        nargs(in, a, 1, 1, "sorted");
        return sorted_list(in, in.to_vec(a.pos[0]), key, rev && in.truthy(rev));
    });
    def("sum", [](Interp &in, Args &a) {
        V start = a.kwarg("start");
        nargs(in, a, 1, 2, "sum");
        V acc = start ? start : a.pos.size() > 1 ? a.pos[1] : in.mk_int(0);
        if (acc->t == T::Str) in.type_error("sum() can't sum strings [use ''.join(seq) instead]");
        V it = in.iter(a.pos[0]), x;
        // a float total is added with care (like Python, for the usual cases)
        while (in.next(it, x)) acc = in.binop(O_ADD, acc, x);
        return acc;
    });
    def("min", [](Interp &in, Args &a) { return minmax(in, a, false, "min"); });
    def("max", [](Interp &in, Args &a) { return minmax(in, a, true, "max"); });
    def("getattr", [](Interp &in, Args &a) {
        nargs(in, a, 2, 3, "getattr");
        const std::string &n = need_str(in, a.pos[1], "attribute name");
        if (a.pos.size() == 3) {
            V v = in.getattr_opt(a.pos[0], n);
            return v ? v : a.pos[2];
        }
        return in.getattr(a.pos[0], n);
    });
    def("setattr", [](Interp &in, Args &a) {
        nargs(in, a, 3, 3, "setattr");
        in.setattr(a.pos[0], need_str(in, a.pos[1], "attribute name"), a.pos[2]);
        return in.None;
    });
    def("delattr", [](Interp &in, Args &a) {
        nargs(in, a, 2, 2, "delattr");
        in.delattr(a.pos[0], need_str(in, a.pos[1], "attribute name"));
        return in.None;
    });
    def("hasattr", [](Interp &in, Args &a) {
        nargs(in, a, 2, 2, "hasattr");
        try {
            return in.mk_bool((bool)in.getattr_opt(a.pos[0], need_str(in, a.pos[1], "attribute name")));
        } catch (PyErr &e) {
            if (in.isinstance(e.exc, in.exc["AttributeError"])) return in.False;
            throw;
        }
    });
    def("hash", [](Interp &in, Args &a) { nargs(in, a, 1, 1, "hash"); return in.mk_int(in.hash(a.pos[0])); });
    def("id", [](Interp &in, Args &a) { nargs(in, a, 1, 1, "id"); return in.mk_int((int64_t)(uintptr_t)a.pos[0].get()); });
    def("isinstance", [](Interp &in, Args &a) { nargs(in, a, 2, 2, "isinstance"); return in.mk_bool(in.isinstance(a.pos[0], a.pos[1])); });
    def("issubclass", [](Interp &in, Args &a) {
        nargs(in, a, 2, 2, "issubclass");
        if (a.pos[0]->t != T::Class) in.type_error("issubclass() arg 1 must be a class");
        std::vector<V> cands = a.pos[1]->t == T::Tuple ? tval(a.pos[1]) : std::vector<V>{a.pos[1]};
        for (auto &c : cands) {
            if (c->t != T::Class) in.type_error("issubclass() arg 2 must be a class, a tuple of classes, or a union");
            if (((ClassO *)a.pos[0].get())->is_sub((ClassO *)c.get())) return in.True;
        }
        return in.False;
    });
    def("iter", [](Interp &in, Args &a) {
        nargs(in, a, 1, 2, "iter");
        if (a.pos.size() == 1) return in.iter(a.pos[0]);
        V f = a.pos[0], sentinel = a.pos[1];
        return in.mk_iter([f, sentinel](Interp &in, V &out) {
            out = in.call(f);
            return !in.eq(out, sentinel);
        }, "callable_iterator");
    });
    def("next", [](Interp &in, Args &a) {
        nargs(in, a, 1, 2, "next");
        V v;
        if (a.pos[0]->t != T::Iter && !in.special(a.pos[0], "__next__")) in.type_error("'" + in.type_name(a.pos[0]) + "' object is not an iterator");
        if (in.next(a.pos[0], v)) return v;
        if (a.pos.size() > 1) return a.pos[1];
        in.raise("StopIteration", "");
    });
    def("open", [](Interp &in, Args &a) {
        V mode = opt(a, 1, "mode");
        a.kwarg("encoding");
        a.kwarg("newline");
        a.kwarg("errors");
        V file = opt(a, 0, "file");
        if (!file) in.type_error("open() missing required argument 'file' (pos 1)");
        return in.new_file(need_str(in, file, "open() argument 'file'"), mode ? need_str(in, mode, "open() argument 'mode'") : "r");
    });
    def("pow", [](Interp &in, Args &a) {
        nargs(in, a, 2, 3, "pow");
        if (a.pos.size() == 3 && a.pos[2]->t != T::None) {
            int64_t b = in.to_int(a.pos[0]), e = in.to_int(a.pos[1]), m = in.to_int(a.pos[2]);
            if (m == 0) in.raise("ValueError", "pow() 3rd argument cannot be 0");
            if (e < 0) in.raise("ValueError", "pow() with a negative exponent and a modulus is not supported by this Python");
            // without 128-bit numbers (32-bit ARM has none): products by doubling, all below |m|
            uint64_t um = m < 0 ? (uint64_t)0 - (uint64_t)m : (uint64_t)m;
            auto mulmod = [um](uint64_t x, uint64_t y) {
                uint64_t r = 0;
                x %= um;
                while (y) {
                    if (y & 1) r = r >= um - x ? r - (um - x) : r + x;
                    x = x >= um - x ? x - (um - x) : x + x;
                    y >>= 1;
                }
                return r;
            };
            int64_t bm = mod_int(b, (int64_t)um == INT64_MIN ? INT64_MIN : (int64_t)um);
            uint64_t r = 1 % um, x = (uint64_t)bm % um;
            while (e > 0) {
                if (e & 1) r = mulmod(r, x);
                x = mulmod(x, x);
                e >>= 1;
            }
            // the sign of the modulus, like Python
            if (m < 0 && r != 0) return in.mk_int((int64_t)(r - um));
            return in.mk_int((int64_t)r);
        }
        return in.binop(O_POW, a.pos[0], a.pos[1]);
    });
    def("repr", [](Interp &in, Args &a) { nargs(in, a, 1, 1, "repr"); return in.mk_str(in.repr(a.pos[0])); });
    def("ascii", [](Interp &in, Args &a) {
        nargs(in, a, 1, 1, "ascii");
        std::string r = in.repr(a.pos[0]), o;
        size_t i = 0;
        uint32_t c;
        while (utf8_next(r, i, c)) {
            if (c < 0x80) o += (char)c;
            else {
                char b[16];
                snprintf(b, sizeof b, c < 0x100 ? "\\x%02x" : c < 0x10000 ? "\\u%04x" : "\\U%08x", c);
                o += b;
            }
        }
        return in.mk_str(o);
    });
    def("round", [](Interp &in, Args &a) {
        V nd = opt(a, 1, "ndigits");
        nargs(in, a, 1, 2, "round");
        V x = a.pos[0];
        if (x->t == T::Instance)
            if (V f = in.special(x, "__round__")) return nd ? in.call(f, {nd}) : in.call(f);
        if (x->t == T::Int || x->t == T::Bool) {
            if (!nd || nd->t == T::None) return in.mk_int(in.to_int(x));
            int64_t n = in.to_int(nd), v = in.to_int(x);
            if (n >= 0) return in.mk_int(v);
            int64_t p = 1;
            for (int64_t k = 0; k < -n && p <= INT64_MAX / 10; k++) p *= 10;
            int64_t q = floordiv_int(v, p), r = v - q * p;
            if (r * 2 > p || (r * 2 == p && (q & 1))) q++;
            return in.mk_int(q * p);
        }
        double d = in.to_float(x);
        if (!nd || nd->t == T::None) {
            if (std::isnan(d)) in.raise("ValueError", "cannot convert float NaN to integer");
            if (std::isinf(d)) in.raise("OverflowError", "cannot convert float infinity to integer");
            double r = std::nearbyint(d);
            if (std::fabs(r) >= 9.2e18) in.raise("OverflowError", "integer too large (this Python has no big integers)");
            return in.mk_int((int64_t)r);
        }
        int64_t n = in.to_int(nd);
        if (!std::isfinite(d)) return in.mk_float(d);
        if (n > 300) return in.mk_float(d);
        if (n < -300) return in.mk_float(0.0 * d);
        char buf[512];
        if (n >= 0) {
            snprintf(buf, sizeof buf, "%.*f", (int)n, d);
            return in.mk_float(strtod(buf, nullptr));
        }
        double p = std::pow(10.0, (double)-n);
        return in.mk_float(std::nearbyint(d / p) * p);
    });
    def("format", [](Interp &in, Args &a) {
        nargs(in, a, 1, 2, "format");
        return in.mk_str(in.format(a.pos[0], a.pos.size() > 1 ? need_str(in, a.pos[1], "format() argument 2") : ""));
    });
    def("vars", [](Interp &in, Args &a) {
        nargs(in, a, 0, 1, "vars");
        if (a.pos.empty()) {
            V d = in.mk_dict();
            if (!in.frames.empty())
                for (auto &kv : in.frames.back()->scope->vars) dval(d).set(in, in.mk_str(kv.first), kv.second);
            return d;
        }
        V d = in.getattr_opt(a.pos[0], "__dict__");
        if (!d) in.type_error("vars() argument must have __dict__ attribute");
        return d;
    });
    def("dir", [](Interp &in, Args &a) {
        nargs(in, a, 0, 1, "dir");
        std::vector<std::string> names;
        if (a.pos.empty()) {
            if (!in.frames.empty())
                for (auto &kv : in.frames.back()->scope->vars) names.push_back(kv.first);
        } else {
            V x = a.pos[0];
            if (x->t == T::Module)
                for (auto &kv : ((ModuleO *)x.get())->scope->vars) names.push_back(kv.first);
            if (x->t == T::Instance)
                for (auto &kv : ((InstO *)x.get())->attrs) names.push_back(kv.first);
            ClassO *c = x->t == T::Class ? (ClassO *)x.get() : x->t == T::Module ? nullptr : in.cls_of(x);
            if (c)
                for (ClassO *k : c->mro) {
                    for (auto &kv : k->dict) names.push_back(kv.first);
                    auto tm = in.methods.find((int)k->builtin);
                    if (k->builtin != T::Instance && tm != in.methods.end())
                        for (auto &kv : tm->second) names.push_back(kv.first);
                }
        }
        std::sort(names.begin(), names.end());
        names.erase(std::unique(names.begin(), names.end()), names.end());
        std::vector<V> o;
        for (auto &n : names) o.push_back(in.mk_str(n));
        return in.mk_list(o);
    });
    def("globals", [](Interp &in, Args &) {
        V d = in.mk_dict();
        if (!in.frames.empty())
            for (auto &kv : in.frames.back()->globals->vars) dval(d).set(in, in.mk_str(kv.first), kv.second);
        return d;
    });
    def("locals", [](Interp &in, Args &) {
        V d = in.mk_dict();
        if (!in.frames.empty())
            for (auto &kv : in.frames.back()->scope->vars) dval(d).set(in, in.mk_str(kv.first), kv.second);
        return d;
    });
    def("eval", [](Interp &in, Args &a) { return run_code(in, a, true); });
    def("exec", [](Interp &in, Args &a) { run_code(in, a, false); return in.None; });
    auto quit = [](Interp &in, Args &a) -> V {
        V e = in.mk_exc(in.exc["SystemExit"], a.pos);
        if (!a.pos.empty()) ((InstO *)e.get())->attrs["code"] = a.pos[0];
        throw PyErr{e};
    };
    def("exit", quit);
    def("quit", quit);
    def("help", [](Interp &in, Args &a) {
        if (a.pos.empty()) in.out("This is the Python of Shield OS, written from scratch. See: man python\n");
        else in.out(in.repr(a.pos[0]) + "\n");
        return in.None;
    });
    auto no_bytes = [](Interp &in, Args &) -> V { in.raise("NotImplementedError", "bytes are not supported by this Python yet"); };
    def("bytes", no_bytes);
    def("bytearray", no_bytes);
    def("memoryview", no_bytes);
    def("complex", [](Interp &in, Args &) -> V { in.raise("NotImplementedError", "complex numbers are not supported by this Python"); });

    // ---- the types, called
    ctor(t_object, [](Interp &in, Args &a) -> V {
        if (!a.pos.empty() || !a.kw.empty()) in.type_error("object() takes no arguments");
        return std::make_shared<InstO>(in.t_object);
    });
    ctor(t_type, [](Interp &in, Args &a) -> V {
        if (a.pos.size() == 1) return in.type_of(a.pos[0]);
        if (a.pos.size() != 3) in.type_error("type() takes 1 or 3 arguments");
        const std::string &name = need_str(in, a.pos[0], "type.__new__() argument 1");
        std::vector<V> bases = in.to_vec(a.pos[1]);
        V cls = in.mk_class(name, bases);
        auto *c = (ClassO *)cls.get();
        c->dict["__module__"] = in.mk_str("__main__");
        if (a.pos[2]->t != T::Dict) in.type_error("type.__new__() argument 3 must be dict");
        for (auto &e : dval(a.pos[2]).entries())
            if (e.first->t == T::Str) {
                c->dict[sval(e.first)] = e.second;
                if (e.second->t == T::Func) ((FuncO *)e.second.get())->owner = cls;
            }
        return cls;
    });
    ctor(t_int, [](Interp &in, Args &a) -> V {
        V base = a.kwarg("base");
        no_kw(in, a, "int");
        nargs(in, a, 0, 2, "int");
        if (a.pos.size() == 2) base = a.pos[1];
        if (a.pos.empty()) return in.mk_int(0);
        return int_from(in, a.pos[0], base);
    });
    ctor(t_bool, [](Interp &in, Args &a) -> V {
        nargs(in, a, 0, 1, "bool");
        return in.mk_bool(!a.pos.empty() && in.truthy(a.pos[0]));
    });
    ctor(t_float, [](Interp &in, Args &a) -> V {
        nargs(in, a, 0, 1, "float");
        if (a.pos.empty()) return in.mk_float(0);
        V x = a.pos[0];
        if (x->t == T::Str) {
            double d;
            if (!parse_float(sval(x), d)) in.raise("ValueError", "could not convert string to float: " + quote_str(sval(x)));
            return in.mk_float(d);
        }
        if (x->t == T::Instance || in.is_num(x)) return in.mk_float(in.to_float(x));
        in.type_error("float() argument must be a string or a real number, not '" + in.type_name(x) + "'");
    });
    ctor(t_str, [](Interp &in, Args &a) -> V {
        V obj = opt(a, 0, "object");
        a.kwarg("encoding");
        a.kwarg("errors");
        if (!obj) return in.mk_str("");
        return obj->t == T::Str ? obj : in.mk_str(in.str(obj));
    });
    ctor(t_list, [](Interp &in, Args &a) -> V {
        nargs(in, a, 0, 1, "list");
        return in.mk_list(a.pos.empty() ? std::vector<V>{} : in.to_vec(a.pos[0]));
    });
    ctor(t_tuple, [](Interp &in, Args &a) -> V {
        nargs(in, a, 0, 1, "tuple");
        if (!a.pos.empty() && a.pos[0]->t == T::Tuple) return a.pos[0];
        return in.mk_tuple(a.pos.empty() ? std::vector<V>{} : in.to_vec(a.pos[0]));
    });
    ctor(t_dict, [](Interp &in, Args &a) -> V {
        nargs(in, a, 0, 1, "dict");
        V d = in.mk_dict();
        dict_from(in, d, a.pos.empty() ? nullptr : a.pos[0]);
        for (auto &kv : a.kw) dval(d).set(in, in.mk_str(kv.first), kv.second);
        return d;
    });
    ctor(t_set, [](Interp &in, Args &a) -> V {
        nargs(in, a, 0, 1, "set");
        V s = in.mk_set();
        if (!a.pos.empty())
            for (auto &x : in.to_vec(a.pos[0])) setval(s).set(in, x, in.None);
        return s;
    });
    ctor(t_range, [](Interp &in, Args &a) -> V {
        nargs(in, a, 1, 3, "range");
        int64_t start = 0, stop, step = 1;
        if (a.pos.size() == 1) stop = in.to_int(a.pos[0]);
        else {
            start = in.to_int(a.pos[0]);
            stop = in.to_int(a.pos[1]);
            if (a.pos.size() == 3) step = in.to_int(a.pos[2]);
        }
        if (step == 0) in.raise("ValueError", "range() arg 3 must not be zero");
        return std::make_shared<RangeO>(start, stop, step);
    });
    ctor(t_slice, [](Interp &in, Args &a) -> V {
        nargs(in, a, 1, 3, "slice");
        if (a.pos.size() == 1) return std::make_shared<SliceO>(in.None, a.pos[0], in.None);
        return std::make_shared<SliceO>(a.pos[0], a.pos[1], a.pos.size() > 2 ? a.pos[2] : in.None);
    });
    ctor(t_property, [](Interp &in, Args &a) -> V {
        auto p = std::make_shared<PropertyO>();
        p->fget = opt(a, 0, "fget");
        p->fset = opt(a, 1, "fset");
        p->fdel = opt(a, 2, "fdel");
        a.kwarg("doc");
        (void)in;
        return p;
    });
    ctor(t_staticmethod, [](Interp &in, Args &a) -> V {
        nargs(in, a, 1, 1, "staticmethod");
        return std::make_shared<WrapO>(T::StaticMethod, a.pos[0]);
    });
    ctor(t_classmethod, [](Interp &in, Args &a) -> V {
        nargs(in, a, 1, 1, "classmethod");
        return std::make_shared<WrapO>(T::ClassMethod, a.pos[0]);
    });
    ctor(t_super, [](Interp &in, Args &a) -> V {
        if (a.pos.size() == 2) return std::make_shared<SuperO>(a.pos[0], a.pos[1]);
        if (!a.pos.empty()) in.type_error("super() takes 0 or 2 arguments");
        Frame *f = in.frames.empty() ? nullptr : in.frames.back();
        V owner = f && f->fn ? f->fn->owner.lock() : nullptr;
        if (!owner) in.raise("RuntimeError", "super(): __class__ cell not found");
        if (!f->self_arg) in.raise("RuntimeError", "super(): no arguments");
        return std::make_shared<SuperO>(owner, f->self_arg);
    });
}

}  // namespace py
