// Véu: the standard objects of JavaScript (Object, Array, String, Number, Math, JSON, Date, RegExp, Map, Set,
// Promise, errors) and the global functions.
#include <set>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <ctime>

#include "js.h"
#include "../net.h"

namespace web {
namespace js {

namespace {

// ----- strings: indexes count characters (code points), close to UTF-16 for almost all text -----
// (ASCII, most of the text of the pages, is counted byte by byte right here: these run for every charAt and slice)
size_t ulen(const std::string &s) {
    size_t n = 0;
    for (size_t i = 0; i < s.size();) {
        if ((unsigned char)s[i] < 0x80) {
            i++, n++;
            continue;
        }
        uint32_t cp = next_utf8(s, i);
        n += cp >= 0x10000 ? 2 : 1;
    }
    return n;
}
size_t byte_at(const std::string &s, size_t idx) {
    size_t i = 0, n = 0;
    while (i < s.size() && n < idx) {
        if ((unsigned char)s[i] < 0x80) {
            i++, n++;
            continue;
        }
        uint32_t cp = next_utf8(s, i);
        n += cp >= 0x10000 ? 2 : 1;
    }
    return i;
}
size_t index_of_byte(const std::string &s, size_t b) {
    size_t i = 0, n = 0;
    while (i < s.size() && i < b) {
        if ((unsigned char)s[i] < 0x80) {
            i++, n++;
            continue;
        }
        uint32_t cp = next_utf8(s, i);
        n += cp >= 0x10000 ? 2 : 1;
    }
    return n;
}
std::string usub(const std::string &s, size_t a, size_t b) {
    if (b <= a) return "";
    size_t x = byte_at(s, a), y = x;  // the end counted on from the start, not again from the beginning
    for (size_t n = a; y < s.size() && n < b;) {
        if ((unsigned char)s[y] < 0x80) {
            y++, n++;
            continue;
        }
        uint32_t cp = next_utf8(s, y);
        n += cp >= 0x10000 ? 2 : 1;
    }
    return s.substr(x, y - x);
}

double arg_num(Engine &E, std::vector<Value> &a, size_t i, double def = NAN) { return i < a.size() && !a[i].undef() ? E.to_number(a[i]) : def; }
Value arg(std::vector<Value> &a, size_t i) { return i < a.size() ? a[i] : Value(); }

long rel_index(double v, long len, long def) {
    if (std::isnan(v)) return def;
    if (v < 0) return std::max(0L, len + to_long(std::ceil(v)));
    return std::min(len, (long)v);
}

std::string to_radix(double v, int radix) {
    if (radix == 10 || std::isnan(v) || std::isinf(v)) {
        char b[64];
        snprintf(b, sizeof b, "%.17g", v);
        return b;
    }
    bool neg = v < 0;
    double ip = std::floor(std::fabs(v)), fp = std::fabs(v) - ip;
    std::string s;
    const char *digits = "0123456789abcdefghijklmnopqrstuvwxyz";
    if (ip == 0) s = "0";
    while (ip > 0 && s.size() < 1100) {
        double q = std::floor(ip / radix);
        s.insert(s.begin(), digits[(int)(ip - q * radix)]);
        ip = q;
    }
    if (fp > 0) {
        s += '.';
        for (int k = 0; k < 20 && fp > 0; k++) {
            fp *= radix;
            int d = (int)fp;
            s += digits[d];
            fp -= d;
        }
    }
    return (neg ? "-" : "") + s;
}

// ----- dates (always UTC: the time zone of the phone would identify it) -----
long long days_from_civil(long long y, unsigned m, unsigned d) {
    y -= m <= 2;
    long long era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400);
    unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (long long)doe - 719468;
}
void civil_from_days(long long z, long long &y, unsigned &m, unsigned &d) {
    z += 719468;
    long long era = (z >= 0 ? z : z - 146096) / 146097;
    unsigned doe = (unsigned)(z - era * 146097);
    unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    y = (long long)yoe + era * 400;
    unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    unsigned mp = (5 * doy + 2) / 153;
    d = doy - (153 * mp + 2) / 5 + 1;
    m = mp < 10 ? mp + 3 : mp - 9;
    y += m <= 2;
}
struct Parts {
    long long y;
    unsigned mo, d, h, mi, s, ms, wd;
};
Parts split_time(double t) {
    Parts p;
    long long ms = (long long)std::floor(t);
    long long days = ms >= 0 ? ms / 86400000 : (ms - 86399999) / 86400000;
    long long rem = ms - days * 86400000;
    civil_from_days(days, p.y, p.mo, p.d);
    p.h = (unsigned)(rem / 3600000);
    p.mi = (unsigned)(rem / 60000 % 60);
    p.s = (unsigned)(rem / 1000 % 60);
    p.ms = (unsigned)(rem % 1000);
    p.wd = (unsigned)(((days % 7) + 11) % 7);
    return p;
}
double make_time(double y, double mo, double d, double h, double mi, double s, double ms) {
    if (!std::isfinite(y) || !std::isfinite(mo)) return NAN;
    double ym = y + std::floor(mo / 12);
    double mn = std::fmod(mo, 12);
    if (mn < 0) mn += 12;
    double days = (double)days_from_civil((long long)ym, (unsigned)mn + 1, 1) + d - 1;
    return days * 86400000 + h * 3600000 + mi * 60000 + s * 1000 + ms;
}
double parse_date(const std::string &s0) {
    std::string s = trim(s0);
    int y = 0, mo = 1, d = 1, h = 0, mi = 0, sec = 0, ms = 0;
    char tz[16] = "";
    int n = sscanf(s.c_str(), "%d-%d-%dT%d:%d:%d.%d%15s", &y, &mo, &d, &h, &mi, &sec, &ms, tz);
    if (n >= 1 && s.size() >= 4 && isdigit((unsigned char)s[0]) && isdigit((unsigned char)s[3])) {
        if (n < 7) {
            n = sscanf(s.c_str(), "%d-%d-%d%*c%d:%d:%d", &y, &mo, &d, &h, &mi, &sec);
            ms = 0;
        }
        double t = make_time(y, mo - 1, d, h, mi, sec, ms);
        size_t plus = s.find_last_of("+-");
        if (plus != std::string::npos && plus > 10 && s.find(':', plus) != std::string::npos) {
            int oh = 0, om = 0;
            sscanf(s.c_str() + plus + 1, "%d:%d", &oh, &om);
            double off = (oh * 60 + om) * 60000.0;
            t += s[plus] == '+' ? -off : off;
        }
        return t;
    }
    // "Jan 2, 2020", "2 January 2020 10:00"
    static const char *months[] = {"jan", "feb", "mar", "apr", "may", "jun", "jul", "aug", "sep", "oct", "nov", "dec"};
    std::string l = lower(s);
    int month = -1;
    for (int k = 0; k < 12; k++)
        if (l.find(months[k]) != std::string::npos) month = k;
    if (month < 0) return NAN;
    std::vector<int> nums;
    for (size_t i = 0; i < l.size();) {
        if (isdigit((unsigned char)l[i])) {
            nums.push_back(atoi(l.c_str() + i));
            while (i < l.size() && isdigit((unsigned char)l[i])) i++;
        } else i++;
    }
    if (nums.size() < 2) return NAN;
    int day = nums[0] > 31 ? nums[1] : nums[0], year = nums[0] > 31 ? nums[0] : nums[1];
    int hh = nums.size() > 2 ? nums[2] : 0, mm = nums.size() > 3 ? nums[3] : 0, ss = nums.size() > 4 ? nums[4] : 0;
    return make_time(year, month, day, hh, mm, ss, 0);
}
double now_ms() {
    using namespace std::chrono;
    double t = (double)duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
    return std::floor(t / 100) * 100;  // 100 ms precision, like Tor Browser: fine clocks help fingerprinting
}

std::string iso(double t) {
    if (std::isnan(t)) return "Invalid Date";
    Parts p = split_time(t);
    char b[64];
    snprintf(b, sizeof b, "%04lld-%02u-%02uT%02u:%02u:%02u.%03uZ", p.y, p.mo, p.d, p.h, p.mi, p.s, p.ms);
    return b;
}

}  // namespace

// ================= JSON =================

namespace {

class JsonParser {
public:
    JsonParser(Engine &e, const std::string &s) : E(e), src(s) {}
    Value run() {
        Value v = value(0);
        ws();
        if (i != src.size()) E.throw_error("SyntaxError", "unexpected text after JSON");
        return v;
    }

private:
    Engine &E;
    const std::string &src;
    size_t i = 0;
    void ws() {
        while (i < src.size() && (src[i] == ' ' || src[i] == '\t' || src[i] == '\n' || src[i] == '\r')) i++;
    }
    [[noreturn]] void bad() { E.throw_error("SyntaxError", "bad JSON at position " + std::to_string(i)); }
    std::string str() {
        i++;
        std::string o;
        while (i < src.size() && src[i] != '"') {
            char c = src[i++];
            if (c == '\\') {
                if (i >= src.size()) bad();
                char e = src[i++];
                switch (e) {
                    case 'n': o += '\n'; break;
                    case 't': o += '\t'; break;
                    case 'r': o += '\r'; break;
                    case 'b': o += '\b'; break;
                    case 'f': o += '\f'; break;
                    case 'u': {
                        if (i + 4 > src.size()) bad();
                        uint32_t v = (uint32_t)strtoul(src.substr(i, 4).c_str(), nullptr, 16);
                        i += 4;
                        if (v >= 0xD800 && v < 0xDC00 && i + 6 <= src.size() && src[i] == '\\' && src[i + 1] == 'u') {
                            uint32_t lo = (uint32_t)strtoul(src.substr(i + 2, 4).c_str(), nullptr, 16);
                            if (lo >= 0xDC00 && lo < 0xE000) {
                                v = 0x10000 + ((v - 0xD800) << 10) + (lo - 0xDC00);
                                i += 6;
                            }
                        }
                        js_utf8(o, v);
                        break;
                    }
                    default: o += e;
                }
            } else o += c;
        }
        if (i >= src.size()) bad();
        i++;
        return o;
    }
    Value value(int depth) {
        if (depth > 500) bad();
        ws();
        if (i >= src.size()) bad();
        char c = src[i];
        E.step();
        if (c == '{') {
            i++;
            Obj *o = E.make();
            ws();
            if (i < src.size() && src[i] == '}') {
                i++;
                return Value(o);
            }
            for (;;) {
                ws();
                if (i >= src.size() || src[i] != '"') bad();
                std::string k = str();
                ws();
                if (i >= src.size() || src[i] != ':') bad();
                i++;
                E.define(o, k, value(depth + 1));
                ws();
                if (i < src.size() && src[i] == ',') {
                    i++;
                    continue;
                }
                if (i < src.size() && src[i] == '}') {
                    i++;
                    return Value(o);
                }
                bad();
            }
        }
        if (c == '[') {
            i++;
            Obj *a = E.make_array();
            ws();
            if (i < src.size() && src[i] == ']') {
                i++;
                return Value(a);
            }
            for (;;) {
                a->arr.push_back(value(depth + 1));
                E.account(24);
                ws();
                if (i < src.size() && src[i] == ',') {
                    i++;
                    continue;
                }
                if (i < src.size() && src[i] == ']') {
                    i++;
                    return Value(a);
                }
                bad();
            }
        }
        if (c == '"') {
            std::string s = str();
            E.account(s.size());
            return Value(s);
        }
        if (src.compare(i, 4, "true") == 0) {
            i += 4;
            return Value(true);
        }
        if (src.compare(i, 5, "false") == 0) {
            i += 5;
            return Value(false);
        }
        if (src.compare(i, 4, "null") == 0) {
            i += 4;
            return Value::null();
        }
        if (c == '-' || isdigit((unsigned char)c)) {
            size_t s = i;
            if (src[i] == '-') i++;
            while (i < src.size() && (isdigit((unsigned char)src[i]) || src[i] == '.' || src[i] == 'e' || src[i] == 'E' || src[i] == '+' || src[i] == '-')) i++;
            return Value(strtod(src.substr(s, i - s).c_str(), nullptr));
        }
        bad();
    }
};

std::string quote(const std::string &s) {
    std::string o = "\"";
    for (unsigned char c : s) {
        switch (c) {
            case '"': o += "\\\""; break;
            case '\\': o += "\\\\"; break;
            case '\n': o += "\\n"; break;
            case '\r': o += "\\r"; break;
            case '\t': o += "\\t"; break;
            case '\b': o += "\\b"; break;
            case '\f': o += "\\f"; break;
            default:
                if (c < 0x20) {
                    char b[8];
                    snprintf(b, sizeof b, "\\u%04x", c);
                    o += b;
                } else o += (char)c;
        }
    }
    return o + "\"";
}

}  // namespace

Value Engine::parse_json(const std::string &text) {
    JsonParser p(*this, text);
    return p.run();
}

std::string Engine::json(const Value &v0, const std::string &indent) {
    std::vector<Obj *> stack;
    std::function<bool(const Value &, const std::string &, std::string &)> ser = [&](const Value &v1, const std::string &pad, std::string &out) -> bool {
        step();
        Value v = v1;
        if (v.obj()) {
            Value tj = get(v, "toJSON");
            if (callable(tj)) v = call(tj, v, {});
        }
        switch (v.t) {
            case Value::Undef: return false;
            case Value::Null: out += "null"; return true;
            case Value::Bool: out += v.b ? "true" : "false"; return true;
            case Value::Num: out += std::isfinite(v.n) ? to_string(v) : "null"; return true;
            case Value::Str: out += quote(v.str()); return true;
            case Value::Object: break;
        }
        Obj *o = v.o;
        if (o->kind == Kind::Function) return false;
        if (std::find(stack.begin(), stack.end(), o) != stack.end()) throw_error("TypeError", "converting circular structure to JSON");
        if (stack.size() > 500) throw_error("RangeError", "JSON too deep");
        stack.push_back(o);
        std::string inner = pad + indent;
        std::string nl = indent.empty() ? "" : "\n";
        if (o->kind == Kind::Array) {
            out += "[";
            for (size_t i = 0; i < o->arr.size(); i++) {
                if (i) out += ",";
                out += nl + inner;
                if (!ser(o->arr[i], inner, out)) out += "null";
            }
            if (!o->arr.empty()) out += nl + pad;
            out += "]";
        } else {
            out += "{";
            bool first = true;
            for (auto &k : keys(o)) {
                std::string part;
                if (!ser(get(v, k), inner, part)) continue;
                if (!first) out += ",";
                first = false;
                out += nl + inner + quote(k) + (indent.empty() ? ":" : ": ") + part;
            }
            if (!first) out += nl + pad;
            out += "}";
        }
        stack.pop_back();
        if (out.size() > (32u << 20)) throw Abort{"memory"};
        return true;
    };
    std::string out;
    if (!ser(v0, "", out)) return "";
    return out;
}

// ================= setup =================

void setup_binary(Engine &E);  // js/binary.cpp

void Engine::setup_builtins() {
    object_proto = new Obj();
    objs.push_back(object_proto);
    function_proto = make(Kind::Function, object_proto);
    array_proto = make(Kind::Array, object_proto);
    string_proto = make(Kind::Plain, object_proto);
    number_proto = make(Kind::Plain, object_proto);
    boolean_proto = make(Kind::Plain, object_proto);
    error_proto = make(Kind::Plain, object_proto);
    regexp_proto = make(Kind::Plain, object_proto);
    date_proto = make(Kind::Plain, object_proto);
    map_proto = make(Kind::Plain, object_proto);
    set_proto = make(Kind::Plain, object_proto);
    global = make(Kind::Plain, object_proto);

    auto fn = [&](Obj *target, const std::string &name, int len, Native f) {
        Obj *o = make_function(name, std::move(f), len);
        define(target, name, Value(o));
        return o;
    };
    auto ctor = [&](const std::string &name, Obj *proto, int len, Native f) {
        Obj *c = make_function(name, std::move(f), len);
        define(c, "prototype", Value(proto));
        define(proto, "constructor", Value(c));
        define(global, name, Value(c));
        return c;
    };
    auto self_obj = [](Engine &E, const Value &s) { return E.to_object(s); };
    auto prim = [](Engine &E, const Value &s) -> Value {
        if (s.obj()) {
            auto it = s.o->props.find("__value");
            if (it != s.o->props.end()) return it->second;
            if (s.o->kind == Kind::Date) return Value(s.o->num);
        }
        return s;
    };

    define(global, "window", Value(global));
    define(global, "self", Value(global));
    define(global, "globalThis", Value(global));
    define(global, "NaN", Value(NAN));
    define(global, "Infinity", Value(INFINITY));
    define(global, "undefined", Value());

    // ----- Object -----
    Obj *Object = ctor("Object", object_proto, 1, [](Engine &E, Value, std::vector<Value> &a) -> Value {
        if (a.empty() || a[0].nullish()) return Value(E.make());
        return Value(E.to_object(a[0]));
    });
    fn(Object, "keys", 1, [](Engine &E, Value, std::vector<Value> &a) {
        std::vector<Value> r;
        if (!a.empty() && a[0].obj())
            for (auto &k : E.keys(a[0].o)) r.push_back(Value(k));
        else if (!a.empty() && a[0].t == Value::Str)
            for (size_t i = 0; i < ulen(a[0].str()); i++) r.push_back(Value(std::to_string(i)));
        return Value(E.make_array(r));
    });
    fn(Object, "values", 1, [](Engine &E, Value, std::vector<Value> &a) {
        std::vector<Value> r;
        if (!a.empty() && a[0].obj())
            for (auto &k : E.keys(a[0].o)) r.push_back(E.get(a[0], k));
        return Value(E.make_array(r));
    });
    fn(Object, "entries", 1, [](Engine &E, Value, std::vector<Value> &a) {
        std::vector<Value> r;
        if (!a.empty() && a[0].obj())
            for (auto &k : E.keys(a[0].o)) r.push_back(Value(E.make_array({Value(k), E.get(a[0], k)})));
        return Value(E.make_array(r));
    });
    fn(Object, "fromEntries", 1, [](Engine &E, Value, std::vector<Value> &a) {
        Obj *o = E.make();
        if (!a.empty() && a[0].obj()) {
            if (a[0].o->kind == Kind::Map) {
                std::vector<Value> items = a[0].o->arr;
                for (size_t i = 0; i + 1 < items.size(); i += 2) E.define(o, E.to_string(items[i]), items[i + 1]);
            } else
                for (auto &e : E.iterate(a[0])) E.define(o, E.to_string(E.get(e, "0")), E.get(e, "1"));
        }
        return Value(o);
    });
    fn(Object, "assign", 2, [](Engine &E, Value, std::vector<Value> &a) {
        if (a.empty()) E.throw_error("TypeError", "Object.assign needs a target");
        Obj *t = E.to_object(a[0]);
        for (size_t i = 1; i < a.size(); i++)
            if (a[i].obj())
                for (auto &k : E.copy_keys(a[i].o)) E.set(Value(t), k, E.get(a[i], k));
        return Value(t);
    });
    fn(Object, "create", 2, [](Engine &E, Value, std::vector<Value> &a) {
        Obj *o = E.make(Kind::Plain, nullptr);
        o->proto = !a.empty() && a[0].obj() ? a[0].o : nullptr;
        if (a.size() > 1 && a[1].obj()) {  // the descriptors, as Object.defineProperties (getters, not enumerable)
            std::vector<Value> b{Value(o), a[1]};
            E.call(E.get(E.get(Value(E.global), "Object"), "defineProperties"), Value(), b);
        }
        return Value(o);
    });
    fn(Object, "getPrototypeOf", 1, [](Engine &E, Value, std::vector<Value> &a) -> Value {
        if (a.empty()) return Value::null();
        if (a[0].t == Value::Str) return Value(E.string_proto);
        if (!a[0].obj()) return Value::null();
        return a[0].o->proto ? Value(a[0].o->proto) : Value::null();
    });
    {  // Proxy: an object (or function) whose reads, writes, calls... go through the traps of a handler
        auto make_proxy = [](Engine &E, std::vector<Value> &a) -> Obj * {
            if (a.size() < 2 || !a[0].obj() || !a[1].obj()) E.throw_error("TypeError", "Cannot create proxy with a non-object as target or handler");
            Obj *t = a[0].o;
            Obj *p = E.make(t->kind == Kind::Function ? Kind::Function : Kind::Plain, t->proto);
            p->target = t;
            p->handler = a[1].o;
            p->name = t->name;
            return p;
        };
        Obj *Proxy = make_function("Proxy", [make_proxy](Engine &E, Value s, std::vector<Value> &a) -> Value {
            if (!s.undef()) E.throw_error("TypeError", "Constructor Proxy requires 'new'");
            return Value(make_proxy(E, a));
        }, 2);
        define(global, "Proxy", Value(Proxy));
        fn(Proxy, "revocable", 2, [make_proxy](Engine &E, Value, std::vector<Value> &a) -> Value {
            Obj *p = make_proxy(E, a), *r = E.make();
            E.define(r, "proxy", Value(p));
            Obj *revoke = E.make_function("revoke", [](Engine &, Value, std::vector<Value> &) -> Value {
                return Value();
            }, 0);
            revoke->x().keep.push_back(Value(p));
            E.define(r, "revoke", Value(revoke));
            return Value(r);
        });
    }
    {  // Reflect.construct here (new.target); the rest of Reflect in JavaScript (Engine::Engine, veu:dom)
        Obj *Reflect = make();
        define(global, "Reflect", Value(Reflect));
        fn(Reflect, "construct", 2, [](Engine &E, Value, std::vector<Value> &a) -> Value {
            Value f = arg(a, 0), nt = a.size() > 2 ? a[2] : f;
            if (!E.callable(f) || !E.callable(nt)) E.throw_error("TypeError", "Reflect.construct needs constructors");
            std::vector<Value> args;
            Value list = arg(a, 1);
            if (list.obj()) {
                double n = E.to_number(E.get(list, "length"));
                for (long i = 0; i < to_long(n) && i < 100000; i++) args.push_back(E.get(list, std::to_string(i)));
            }
            return E.construct(f, args, nt);
        });
    }
    fn(Object, "setPrototypeOf", 2, [](Engine &E, Value, std::vector<Value> &a) -> Value {
        if (a.size() > 1 && a[0].obj()) a[0].o->proto = a[1].obj() ? a[1].o : nullptr;
        return arg(a, 0);
    });
    auto define_property = [](Engine &E, Obj *o, const std::string &k, const Value &d) {
        Value get = E.get(d, "get"), set = E.get(d, "set");
        bool had = o->props.count(k) > 0;
        size_t ix;
        if (!((o->kind == Kind::Array || o->kind == Kind::Arguments) && index_key(k, ix))) {
            if (E.has(d, "enumerable")) o->hide(k, !E.truthy(E.get(d, "enumerable")));
            else if (!had) o->hide(k, true);  // new, and enumerable not said: not enumerable, as in the browsers
        }
        if (E.callable(get) || E.callable(set)) {
            Obj *acc = E.make(Kind::Accessor, nullptr);
            if (E.callable(get)) acc->x().getter = get.o;
            if (E.callable(set)) acc->x().setter = set.o;
            E.define(o, k, Value(acc));
        } else if (size_t i; (o->kind == Kind::Array || o->kind == Kind::Arguments) && index_key(k, i)) {
            E.set(Value(o), k, E.get(d, "value"));  // an item of an array (core-js concat, slice...): in its list
        } else if (E.has(d, "value") || !E.has(Value(o), k)) E.define(o, k, E.get(d, "value"));
    };
    fn(Object, "defineProperty", 3, [define_property](Engine &E, Value, std::vector<Value> &a) -> Value {
        if (a.size() < 3 || !a[0].obj()) E.throw_error("TypeError", "Object.defineProperty called on non-object");
        Obj *o = a[0].o;
        for (; o->handler; o = o->target) {  // Proxy
            Value trap = E.get(Value(o->handler), "defineProperty");
            if (E.callable(trap)) {
                E.call(trap, Value(o->handler), {Value(o->target), Value(E.to_string(a[1])), a[2]});
                return a[0];
            }
        }
        define_property(E, o, E.to_string(a[1]), a[2]);
        return a[0];
    });
    fn(Object, "defineProperties", 2, [define_property](Engine &E, Value, std::vector<Value> &a) -> Value {
        if (a.size() < 2 || !a[0].obj() || !a[1].obj()) return arg(a, 0);
        for (auto &k : E.copy_keys(a[1].o)) define_property(E, a[0].o, k, E.get(a[1], k));  // symbols too (Babel's spread)
        return a[0];
    });
    fn(Object, "getOwnPropertyNames", 1, [](Engine &E, Value, std::vector<Value> &a) {
        std::vector<Value> r;
        if (!a.empty() && a[0].obj())
            for (auto &k : E.keys(a[0].o, false))
                if (k.compare(0, 3, SYM_MARK) != 0) r.push_back(Value(k));
        return Value(E.make_array(r));
    });
    fn(Object, "getOwnPropertySymbols", 1, [](Engine &E, Value, std::vector<Value> &a) {  // the keys of symbols (SYM_MARK "...")
        std::vector<Value> r;
        if (!a.empty() && a[0].obj())
            for (auto &k : a[0].o->order)
                if (k.compare(0, 3, SYM_MARK) == 0) r.push_back(Value(k));
        return Value(E.make_array(r));
    });
    fn(Object, "getOwnPropertyDescriptor", 2, [](Engine &E, Value, std::vector<Value> &a) -> Value {
        if (a.size() < 2 || !a[0].obj()) return Value();
        std::string k = E.to_string(a[1]);
        if (a[0].o->handler) {  // Proxy: its trap, or the target's own
            Obj *p = a[0].o;
            Value trap = E.get(Value(p->handler), "getOwnPropertyDescriptor");
            if (E.callable(trap)) return E.call(trap, Value(p->handler), {Value(p->target), Value(k)});
            std::vector<Value> b{Value(p->target), Value(k)};
            return E.call(E.get(E.get(Value(E.global), "Object"), "getOwnPropertyDescriptor"), Value(), b);
        }
        if (!a[0].o->props.count(k) && !(a[0].o->kind == Kind::Array && E.has(a[0], k))) return Value();
        Obj *d = E.make();
        Value v = a[0].o->props.count(k) ? a[0].o->props[k] : E.get(a[0], k);
        if (v.obj() && v.o->kind == Kind::Accessor) {
            E.define(d, "get", v.o->xr().getter ? Value(v.o->xr().getter) : Value());
            E.define(d, "set", v.o->xr().setter ? Value(v.o->xr().setter) : Value());
        } else {
            E.define(d, "value", v);
            E.define(d, "writable", Value(true));
        }
        // not enumerable: made so, or a built-in method (native, or of the engine's JavaScript)
        bool builtin = v.obj() && (v.o->xr().native || v.o->prelude) && (a[0].o->kind == Kind::Function || a[0].o == E.global || !a[0].o->proto || a[0].o->props.count("constructor"));
        E.define(d, "enumerable", Value(!a[0].o->is_hidden(k) && !builtin));
        E.define(d, "configurable", Value(true));
        return Value(d);
    });
    fn(Object, "freeze", 1, [](Engine &, Value, std::vector<Value> &a) -> Value {
        if (!a.empty() && a[0].obj()) a[0].o->frozen = true;
        return arg(a, 0);
    });
    fn(Object, "isFrozen", 1, [](Engine &, Value, std::vector<Value> &a) -> Value { return Value(!a.empty() && (!a[0].obj() || a[0].o->frozen)); });
    fn(Object, "seal", 1, [](Engine &, Value, std::vector<Value> &a) -> Value { return arg(a, 0); });
    fn(Object, "preventExtensions", 1, [](Engine &, Value, std::vector<Value> &a) -> Value { return arg(a, 0); });
    fn(Object, "is", 2, [](Engine &E, Value, std::vector<Value> &a) -> Value {
        Value x = arg(a, 0), y = arg(a, 1);
        if (x.t == Value::Num && y.t == Value::Num) {
            if (std::isnan(x.n) && std::isnan(y.n)) return Value(true);
            if (x.n == 0 && y.n == 0) return Value(std::signbit(x.n) == std::signbit(y.n));
        }
        return Value(E.strict_equal(x, y));
    });
    fn(object_proto, "hasOwnProperty", 1, [](Engine &E, Value s, std::vector<Value> &a) -> Value {
        if (!s.obj()) return Value(false);
        std::string k = E.to_string(arg(a, 0));
        if (s.o->handler) {  // Proxy: getOwnPropertyDescriptor says
            std::vector<Value> b{s, Value(k)};
            return Value(!E.call(E.get(E.get(Value(E.global), "Object"), "getOwnPropertyDescriptor"), Value(), b).undef());
        }
        if (s.o->kind == Kind::Array || s.o->kind == Kind::Arguments) {  // its items and length, not what it inherits
            size_t idx;
            if (k == "length" || (index_key(k, idx) && idx < s.o->arr.size() && !s.o->arr[idx].is_hole())) return Value(true);
        }
        return Value(s.o->props.count(k) > 0);
    });
    fn(Object, "hasOwn", 2, [](Engine &E, Value, std::vector<Value> &a) -> Value {
        if (a.empty() || !a[0].obj()) return Value(false);
        std::string k = E.to_string(arg(a, 1));
        std::vector<Value> b{arg(a, 1)};
        return E.call(E.get(Value(E.object_proto), "hasOwnProperty"), a[0], b);
    });
    fn(object_proto, "isPrototypeOf", 1, [](Engine &, Value s, std::vector<Value> &a) -> Value {
        if (!s.obj() || a.empty() || !a[0].obj()) return Value(false);
        for (Obj *o = a[0].o->proto; o; o = o->proto)
            if (o == s.o) return Value(true);
        return Value(false);
    });
    fn(object_proto, "propertyIsEnumerable", 1, [](Engine &E, Value s, std::vector<Value> &a) -> Value {
        if (!s.obj()) return Value(false);
        std::string k = E.to_string(arg(a, 0));
        for (auto &x : E.keys(s.o)) if (x == k) return Value(true);
        return Value(false);
    });
    fn(object_proto, "toString", 0, [](Engine &E, Value s, std::vector<Value> &) -> Value {
        if (s.undef()) return Value("[object Undefined]");
        if (s.t == Value::Null) return Value("[object Null]");
        if (s.obj()) {
            switch (s.o->kind) {
                case Kind::Array: return Value("[object Array]");
                case Kind::Function: return Value("[object Function]");
                case Kind::Error: return Value("[object Error]");
                case Kind::Date: return Value("[object Date]");
                case Kind::RegExp: return Value("[object RegExp]");
                case Kind::Arguments: return Value("[object Arguments]");
                default: break;
            }
            if (s.o == E.global) return Value("[object Window]");
            Value tag = E.get(s, SYM_MARK "toStringTag");  // Symbol.toStringTag (typed arrays, generators, classes of the page)
            if (tag.t == Value::Str) return Value("[object " + tag.str() + "]");
        }
        if (s.t == Value::Str) return Value("[object String]");
        if (s.t == Value::Num) return Value("[object Number]");
        if (s.t == Value::Bool) return Value("[object Boolean]");
        return Value("[object Object]");
    });
    {  // __proto__: the prototype, read and changed (knockout makes its observables so)
        Obj *acc = make(Kind::Accessor, nullptr);
        acc->x().getter = make_function("__proto__", [](Engine &E, Value s, std::vector<Value> &) -> Value {
            if (!s.obj()) return Value();
            return s.o->proto ? Value(s.o->proto) : Value::null();
        });
        acc->x().setter = make_function("__proto__", [](Engine &, Value s, std::vector<Value> &a) -> Value {
            if (!s.obj() || a.empty() || s.o->frozen) return Value();
            if (a[0].t == Value::Null) s.o->proto = nullptr;
            else if (a[0].obj()) {
                for (Obj *p = a[0].o; p; p = p->proto)
                    if (p == s.o) return Value();  // no cycles
                s.o->proto = a[0].o;
            }
            return Value();
        });
        define(object_proto, "__proto__", Value(acc));
    }
    fn(object_proto, "toLocaleString", 0, [](Engine &E, Value s, std::vector<Value> &) -> Value { return Value(E.to_string(s)); });
    fn(object_proto, "valueOf", 0, [prim](Engine &E, Value s, std::vector<Value> &) -> Value { return prim(E, s); });

    // ----- Function -----
    Obj *Function = ctor("Function", function_proto, 1, [](Engine &E, Value, std::vector<Value> &a) -> Value {
        // JavaScript com restrição: code that builds code is how trackers hide
        if (E.page.restricted) E.throw_error("EvalError", "new Function() is not allowed in Véu");
        std::string params, body = a.empty() ? "" : E.to_string(a.back());
        for (size_t i = 0; i + 1 < a.size(); i++) params += (i ? "," : "") + E.to_string(a[i]);
        return E.eval_code("(function anonymous(" + params + "\n) {\n" + body + "\n})");
    });
    (void)Function;
    function_proto->x().native = [](Engine &, Value, std::vector<Value> &) { return Value(); };
    fn(function_proto, "call", 1, [](Engine &E, Value s, std::vector<Value> &a) {
        Value self = arg(a, 0);
        std::vector<Value> rest(a.size() > 1 ? a.begin() + 1 : a.end(), a.end());
        return E.call(s, self, rest);
    });
    fn(function_proto, "apply", 2, [](Engine &E, Value s, std::vector<Value> &a) {
        std::vector<Value> rest;
        if (a.size() > 1 && a[1].obj()) {
            if (a[1].o->kind == Kind::Array || a[1].o->kind == Kind::Arguments) rest = a[1].o->arr;
            else {
                long n = to_long(E.to_number(E.get(a[1], "length")));
                for (long i = 0; i < n && i < 100000; i++) rest.push_back(E.get(a[1], std::to_string(i)));
            }
        }
        return E.call(s, arg(a, 0), rest);
    });
    fn(function_proto, "bind", 1, [](Engine &E, Value s, std::vector<Value> &a) {
        if (!E.callable(s)) E.throw_error("TypeError", "bind called on a non-function");
        Obj *b = E.make(Kind::Function, E.function_proto);
        b->target = s.o;
        b->x().has_bound = true;
        b->x().bound_this = arg(a, 0);
        b->x().bound_args.assign(a.size() > 1 ? a.begin() + 1 : a.end(), a.end());
        b->name = "bound " + s.o->name;
        b->props["prototype"] = E.get(s, "prototype");
        b->order.push_back("prototype");
        return Value(b);
    });
    fn(function_proto, "toString", 0, [](Engine &E, Value s, std::vector<Value> &) -> Value {
        return Value("function " + (s.obj() ? s.o->name : std::string()) + "() { [code] }");
    });

    // ----- errors -----
    auto error_ctor = [&](const std::string &name, Obj *proto) {
        Obj *c = ctor(name, proto, 1, [name](Engine &E, Value, std::vector<Value> &a) -> Value {
            Value e = E.make_error(name, a.empty() || a[0].undef() ? "" : E.to_string(a[0]));
            if (a.size() > 1 && a[1].obj() && E.has(a[1], "cause")) E.define(e.o, "cause", E.get(a[1], "cause"));
            return e;
        });
        define(proto, "name", Value(name));
        define(proto, "message", Value(""));
        return c;
    };
    Obj *ErrorC = error_ctor("Error", error_proto);
    fn(ErrorC, "captureStackTrace", 1, [](Engine &E, Value, std::vector<Value> &a) -> Value {  // V8's: gives any object a stack
        if (!a.empty() && a[0].obj()) {
            std::string m = E.to_string(E.get(a[0], "message")), n = E.to_string(E.get(a[0], "name"));
            E.define(a[0].o, "stack", Value((n == "undefined" ? "Error" : n) + (m == "undefined" || m.empty() ? "" : ": " + m) + "\n    at <anonymous>"));
        }
        return Value();
    });
    define(ErrorC, "stackTraceLimit", Value(10.0));
    fn(error_proto, "toString", 0, [](Engine &E, Value s, std::vector<Value> &) -> Value {
        std::string n = E.to_string(E.get(s, "name")), m = E.to_string(E.get(s, "message"));
        return Value(m.empty() ? n : n + ": " + m);
    });
    for (const char *n : {"TypeError", "RangeError", "SyntaxError", "ReferenceError", "EvalError", "URIError"}) {
        Obj *p = make(Kind::Plain, error_proto);
        Obj *c = error_ctor(n, p);
        c->proto = get(Value(global), "Error").o;
    }
    {  // DOMException(message, name): what the DOM throws; polyfills (core-js) extend it
        Obj *p = make(Kind::Plain, error_proto);
        ctor("DOMException", p, 0, [](Engine &E, Value, std::vector<Value> &a) -> Value {
            std::string name = a.size() > 1 && !a[1].undef() ? E.to_string(a[1]) : "Error";
            Value e = E.make_error(name, a.empty() || a[0].undef() ? "" : E.to_string(a[0]));
            static const char *codes[] = {"", "IndexSizeError", "", "HierarchyRequestError", "WrongDocumentError", "InvalidCharacterError", "",
                                          "NoModificationAllowedError", "NotFoundError", "NotSupportedError", "", "InvalidStateError", "SyntaxError",
                                          "InvalidModificationError", "NamespaceError", "InvalidAccessError", "", "TypeMismatchError", "SecurityError",
                                          "NetworkError", "AbortError", "URLMismatchError", "QuotaExceededError", "TimeoutError", "InvalidNodeTypeError",
                                          "DataCloneError"};
            double code = 0;
            for (int i = 1; i < 26; i++)
                if (name == codes[i]) code = i;
            E.define(e.o, "name", Value(name));
            E.define(e.o, "code", Value(code));
            if (Value proto = E.get(E.get(Value(E.global), "DOMException"), "prototype"); proto.obj()) e.o->proto = proto.o;
            return e;
        });
        define(p, "name", Value("Error"));
        define(p, "message", Value(""));
        define(p, "code", Value(0.0));
    }

    // ----- Array -----
    Obj *Array = ctor("Array", array_proto, 1, [](Engine &E, Value, std::vector<Value> &a) -> Value {
        if (a.size() == 1 && a[0].t == Value::Num) {
            if (a[0].n < 0 || a[0].n > 10000000 || std::floor(a[0].n) != a[0].n) E.throw_error("RangeError", "invalid array length");
            Obj *r = E.make_array();
            r->arr.resize((size_t)std::max(0L, to_long(a[0].n)), Value::hole());
            E.account(r->arr.size() * 24);
            return Value(r);
        }
        return Value(E.make_array(a));
    });
    fn(Array, "isArray", 1, [](Engine &, Value, std::vector<Value> &a) -> Value { return Value(!a.empty() && a[0].obj() && a[0].o->kind == Kind::Array); });
    fn(Array, "of", 0, [](Engine &E, Value, std::vector<Value> &a) -> Value { return Value(E.make_array(a)); });
    fn(Array, "from", 1, [](Engine &E, Value, std::vector<Value> &a) -> Value {
        std::vector<Value> items;
        Value src = arg(a, 0);
        if (src.t == Value::Str) {
            const std::string &s = src.str();
            for (size_t i = 0; i < s.size();) {
                size_t b = i;
                next_utf8(s, i);
                items.push_back(Value(s.substr(b, i - b)));
            }
        } else if (src.obj()) {
            Obj *o = src.o;
            if (o->kind == Kind::Array || o->kind == Kind::Arguments || o->kind == Kind::Set) items = o->arr;
            else if (o->kind == Kind::Map)
                for (size_t i = 0; i + 1 < o->arr.size(); i += 2) items.push_back(Value(E.make_array({o->arr[i], o->arr[i + 1]})));
            else if (E.callable(E.get(src, SYM_MARK "iterator"))) items = E.iterate(src);  // generators, Headers, iterators
            else {
                long n = to_long(E.to_number(E.get(src, "length")));
                if (n > 10000000) E.throw_error("RangeError", "too long");
                for (long i = 0; i < n; i++) items.push_back(E.get(src, std::to_string(i)));
            }
        }
        if (a.size() > 1 && E.callable(a[1]))
            for (size_t i = 0; i < items.size(); i++) items[i] = E.call(a[1], Value(), {items[i], Value((double)i)});
        return Value(E.make_array(items));
    });
    auto arr_of = [](Engine &E, const Value &s) -> Obj * {
        if (!s.obj() || (s.o->kind != Kind::Array && s.o->kind != Kind::Arguments)) E.throw_error("TypeError", "not an array");
        return s.o;
    };
    fn(array_proto, "push", 1, [arr_of](Engine &E, Value s, std::vector<Value> &a) {
        Obj *o = arr_of(E, s);
        if (o->arr.size() + a.size() > 10000000) E.throw_error("RangeError", "array too large");
        for (auto &v : a) o->arr.push_back(v);
        E.account(a.size() * 24);
        return Value((double)o->arr.size());
    });
    fn(array_proto, "pop", 0, [arr_of](Engine &E, Value s, std::vector<Value> &) {
        Obj *o = arr_of(E, s);
        if (o->arr.empty()) return Value();
        Value v = o->arr.back();
        o->arr.pop_back();
        return v;
    });
    fn(array_proto, "shift", 0, [arr_of](Engine &E, Value s, std::vector<Value> &) {
        Obj *o = arr_of(E, s);
        if (o->arr.empty()) return Value();
        Value v = o->arr.front();
        o->arr.erase(o->arr.begin());
        return v;
    });
    fn(array_proto, "unshift", 1, [arr_of](Engine &E, Value s, std::vector<Value> &a) {
        Obj *o = arr_of(E, s);
        o->arr.insert(o->arr.begin(), a.begin(), a.end());
        return Value((double)o->arr.size());
    });
    fn(array_proto, "slice", 2, [arr_of](Engine &E, Value s, std::vector<Value> &a) {
        Obj *o = arr_of(E, s);
        long n = (long)o->arr.size(), b = rel_index(arg_num(E, a, 0, 0), n, 0), e = rel_index(arg_num(E, a, 1, (double)n), n, n);
        std::vector<Value> r;
        for (long i = b; i < e; i++) r.push_back(o->arr[(size_t)i]);
        return Value(E.make_array(r));
    });
    fn(array_proto, "splice", 2, [arr_of](Engine &E, Value s, std::vector<Value> &a) {
        Obj *o = arr_of(E, s);
        long n = (long)o->arr.size(), b = rel_index(arg_num(E, a, 0, 0), n, 0);
        long del = a.size() < 2 ? n - b : std::max(0L, std::min(n - b, to_long(arg_num(E, a, 1, 0))));
        std::vector<Value> removed(o->arr.begin() + b, o->arr.begin() + b + del);
        o->arr.erase(o->arr.begin() + b, o->arr.begin() + b + del);
        if (a.size() > 2) o->arr.insert(o->arr.begin() + b, a.begin() + 2, a.end());
        return Value(E.make_array(removed));
    });
    fn(array_proto, "concat", 1, [arr_of](Engine &E, Value s, std::vector<Value> &a) {
        Obj *o = arr_of(E, s);
        std::vector<Value> r = o->arr;
        for (auto &v : a) {
            if (v.obj() && v.o->kind == Kind::Array) r.insert(r.end(), v.o->arr.begin(), v.o->arr.end());
            else r.push_back(v);
        }
        return Value(E.make_array(r));
    });
    fn(array_proto, "join", 1, [arr_of](Engine &E, Value s, std::vector<Value> &a) {
        Obj *o = arr_of(E, s);
        std::string sep = a.empty() || a[0].undef() ? "," : E.to_string(a[0]), r;
        for (size_t i = 0; i < o->arr.size(); i++) {
            if (i) r += sep;
            if (!o->arr[i].nullish()) r += E.to_string(o->arr[i]);
            if (r.size() > (16u << 20)) throw Abort{"memory"};
        }
        E.account(r.size());
        return Value(r);
    });
    fn(array_proto, "toString", 0, [](Engine &E, Value s, std::vector<Value> &) -> Value {
        return E.call(E.get(s, "join"), s, {});
    });
    fn(array_proto, "reverse", 0, [arr_of](Engine &E, Value s, std::vector<Value> &) {
        Obj *o = arr_of(E, s);
        std::reverse(o->arr.begin(), o->arr.end());
        return s;
    });
    auto search = [arr_of](bool last, bool includes) {
        return [=](Engine &E, Value s, std::vector<Value> &a) -> Value {
            Obj *o = arr_of(E, s);
            Value x = arg(a, 0);
            long n = (long)o->arr.size();
            if (!last) {
                for (long i = rel_index(arg_num(E, a, 1, 0), n, 0); i < n; i++) {
                    const Value &y = o->arr[(size_t)i];
                    bool eq = includes && x.t == Value::Num && y.t == Value::Num && std::isnan(x.n) && std::isnan(y.n) ? true : E.strict_equal(x, y);
                    if (eq) return includes ? Value(true) : Value((double)i);
                }
            } else {
                for (long i = n - 1; i >= 0; i--)
                    if (E.strict_equal(x, o->arr[(size_t)i])) return Value((double)i);
            }
            return includes ? Value(false) : Value(-1.0);
        };
    };
    fn(array_proto, "indexOf", 1, search(false, false));
    fn(array_proto, "lastIndexOf", 1, search(true, false));
    fn(array_proto, "includes", 1, search(false, true));
    // callbacks: forEach, map, filter, some, every, find, findIndex, findLast, findLastIndex, flatMap
    auto each = [arr_of](int mode) {
        return [=](Engine &E, Value s, std::vector<Value> &a) -> Value {
            Obj *o = s.obj() && s.o->kind != Kind::Array && s.o->kind != Kind::Arguments ? nullptr : arr_of(E, s);
            std::vector<Value> items;
            if (o) items = o->arr;
            else {
                long n = to_long(E.to_number(E.get(s, "length")));
                for (long i = 0; i < n && i < 10000000; i++) items.push_back(E.get(s, std::to_string(i)));
            }
            Value f = arg(a, 0), self = arg(a, 1);
            if (!E.callable(f)) E.throw_error("TypeError", "callback is not a function");
            std::vector<Value> out;
            size_t n = items.size();
            for (size_t k = 0; k < n; k++) {
                size_t i = mode >= 7 && mode <= 8 ? n - 1 - k : k;
                Value r = E.call(f, self, {items[i], Value((double)i), s});
                switch (mode) {
                    case 1: out.push_back(r); break;
                    case 2:
                        if (E.truthy(r)) out.push_back(items[i]);
                        break;
                    case 3:
                        if (E.truthy(r)) return Value(true);
                        break;
                    case 4:
                        if (!E.truthy(r)) return Value(false);
                        break;
                    case 5:
                    case 7:
                        if (E.truthy(r)) return items[i];
                        break;
                    case 6:
                    case 8:
                        if (E.truthy(r)) return Value((double)i);
                        break;
                    case 9:
                        if (r.obj() && r.o->kind == Kind::Array) out.insert(out.end(), r.o->arr.begin(), r.o->arr.end());
                        else out.push_back(r);
                        break;
                }
            }
            switch (mode) {
                case 1:
                case 2:
                case 9: return Value(E.make_array(out));
                case 3: return Value(false);
                case 4: return Value(true);
                case 6:
                case 8: return Value(-1.0);
                default: return Value();
            }
        };
    };
    fn(array_proto, "forEach", 1, each(0));
    fn(array_proto, "map", 1, each(1));
    fn(array_proto, "filter", 1, each(2));
    fn(array_proto, "some", 1, each(3));
    fn(array_proto, "every", 1, each(4));
    fn(array_proto, "find", 1, each(5));
    fn(array_proto, "findIndex", 1, each(6));
    fn(array_proto, "findLast", 1, each(7));
    fn(array_proto, "findLastIndex", 1, each(8));
    fn(array_proto, "flatMap", 1, each(9));
    auto reduce = [arr_of](bool right) {
        return [=](Engine &E, Value s, std::vector<Value> &a) -> Value {
            Obj *o = arr_of(E, s);
            Value f = arg(a, 0);
            if (!E.callable(f)) E.throw_error("TypeError", "callback is not a function");
            std::vector<Value> items = o->arr;
            if (right) std::reverse(items.begin(), items.end());
            size_t i = 0;
            Value acc;
            if (a.size() > 1) acc = a[1];
            else {
                if (items.empty()) E.throw_error("TypeError", "reduce of empty array with no initial value");
                acc = items[0];
                i = 1;
            }
            for (; i < items.size(); i++) acc = E.call(f, Value(), {acc, items[i], Value((double)(right ? items.size() - 1 - i : i)), s});
            return acc;
        };
    };
    fn(array_proto, "reduce", 1, reduce(false));
    fn(array_proto, "reduceRight", 1, reduce(true));
    fn(array_proto, "sort", 1, [arr_of](Engine &E, Value s, std::vector<Value> &a) {
        Obj *o = arr_of(E, s);
        Value f = arg(a, 0);
        std::vector<Value> items = o->arr;
        std::stable_sort(items.begin(), items.end(), [&](const Value &x, const Value &y) {
            if (x.undef()) return false;
            if (y.undef()) return true;
            if (E.callable(f)) return E.to_number(E.call(f, Value(), {x, y})) < 0;
            return E.to_string(x) < E.to_string(y);
        });
        o->arr = items;
        return s;
    });
    fn(array_proto, "fill", 1, [arr_of](Engine &E, Value s, std::vector<Value> &a) {
        Obj *o = arr_of(E, s);
        long n = (long)o->arr.size(), b = rel_index(arg_num(E, a, 1, 0), n, 0), e = rel_index(arg_num(E, a, 2, (double)n), n, n);
        for (long i = b; i < e; i++) o->arr[(size_t)i] = arg(a, 0);
        return s;
    });
    fn(array_proto, "flat", 0, [arr_of](Engine &E, Value s, std::vector<Value> &a) {
        Obj *o = arr_of(E, s);
        double dd = arg_num(E, a, 0, 1); int depth = std::isnan(dd) ? 0 : (int)to_long(std::max(0.0, std::min(dd, 100.0)));
        std::function<void(const std::vector<Value> &, int, std::vector<Value> &)> go = [&](const std::vector<Value> &in, int d, std::vector<Value> &out) {
            for (auto &v : in) {
                if (d > 0 && v.obj() && v.o->kind == Kind::Array) go(v.o->arr, d - 1, out);
                else out.push_back(v);
            }
        };
        std::vector<Value> out;
        go(o->arr, std::min(depth, 100), out);
        return Value(E.make_array(out));
    });
    fn(array_proto, "at", 1, [arr_of](Engine &E, Value s, std::vector<Value> &a) -> Value {
        Obj *o = arr_of(E, s);
        long n = (long)o->arr.size(), i = to_long(arg_num(E, a, 0, 0));
        if (i < 0) i += n;
        return i >= 0 && i < n ? o->arr[(size_t)i] : Value();
    });
    // the iterators of keys(), values() and entries(): the items, taken once (for...of and spread read them at
    // once), with next() for the pages that step through them; num: the next one
    list_iter_proto = make();
    fn(list_iter_proto, "next", 0, [](Engine &E, Value s, std::vector<Value> &) -> Value {
        Obj *r = E.make();
        if (s.obj() && s.o->kind == Kind::Array && s.o->num < (double)s.o->arr.size()) {
            E.define(r, "value", s.o->arr[(size_t)s.o->num]);
            s.o->num += 1;
            E.define(r, "done", Value(false));
        } else {
            E.define(r, "value", Value());
            E.define(r, "done", Value(true));
        }
        return Value(r);
    });
    fn(list_iter_proto, SYM_MARK "iterator", 0, [](Engine &, Value s, std::vector<Value> &) -> Value { return s; });
    define(list_iter_proto, SYM_MARK "toStringTag", Value("Array Iterator"));
    auto list_iter = [arr_of](int what) {
        return [=](Engine &E, Value s, std::vector<Value> &) -> Value {
            Obj *o = arr_of(E, s);
            std::vector<Value> r;
            for (size_t i = 0; i < o->arr.size(); i++)
                r.push_back(what == 0 ? Value((double)i) : what == 1 ? o->arr[i] : Value(E.make_array({Value((double)i), o->arr[i]})));
            Obj *it = E.make_array(r);
            it->proto = E.list_iter_proto;
            return Value(it);
        };
    };
    fn(array_proto, "keys", 0, list_iter(0));
    fn(array_proto, "values", 0, list_iter(1));
    fn(array_proto, "entries", 0, list_iter(2));
    fn(array_proto, SYM_MARK "iterator", 0, list_iter(1));
    // the methods of arrays also work on what looks like one (arguments, NodeList, {length: 2, 0: a, 1: b},
    // strings, jQuery objects), as in JavaScript: a copy goes to the method, and what it changed comes back
    for (auto &kv : array_proto->props) {
        if (!kv.second.obj() || kv.second.o->kind != Kind::Function || !kv.second.o->xr().native || kv.first == "constructor") continue;
        const std::string name = kv.first;
        static const std::set<std::string> changes = {"push", "pop", "shift", "unshift", "splice", "sort", "reverse", "fill", "copyWithin"};
        bool writes = changes.count(name) > 0, concat = name == "concat";
        Native inner = kv.second.o->x().native;
        kv.second.o->x().native = [inner, writes, concat, name](Engine &E, Value s, std::vector<Value> &a) -> Value {
            if (s.obj() && (s.o->kind == Kind::Array || s.o->kind == Kind::Arguments)) return inner(E, s, a);
            if (s.nullish()) E.throw_error("TypeError", "Array.prototype." + name + " called on null or undefined");
            if (concat) {  // the object is one item, not spread
                Obj *one = E.make_array();
                one->arr.push_back(s);
                return inner(E, Value(one), a);
            }
            double len = E.to_number(E.get(s, "length"));
            size_t n = std::isnan(len) || len <= 0 ? 0 : (size_t)std::min(len, 10000000.0);
            // {length: 2 ** 32} (core-js tests the limits so): not copied item by item
            if (len > 1000000) E.throw_error("RangeError", "array-like object too long");
            Obj *copy = E.make_array();
            copy->arr.reserve(n);
            E.account(n * 24);
            for (size_t i = 0; i < n; i++) {
                std::string k = std::to_string(i);
                copy->arr.push_back(s.t == Value::Str || E.has(s, k) ? E.get(s, k) : Value::hole());
            }
            Value r = inner(E, Value(copy), a);
            if (writes && s.obj()) {
                for (size_t i = 0; i < copy->arr.size(); i++)
                    if (copy->arr[i].is_hole()) E.remove(s.o, std::to_string(i));
                    else E.set(s, std::to_string(i), copy->arr[i]);
                for (size_t i = copy->arr.size(); i < n; i++) E.remove(s.o, std::to_string(i));
                E.set(s, "length", Value((double)copy->arr.size()));
                if (r.obj() && r.o == copy) r = s;  // sort, reverse, fill: the object itself
            }
            return r;
        };
    }

    // ----- String -----
    Obj *String = ctor("String", string_proto, 1, [](Engine &E, Value, std::vector<Value> &a) -> Value {
        if (!a.empty() && is_symbol(a[0])) return Value("Symbol(" + symbol_description(a[0].str()) + ")");
        return Value(a.empty() ? std::string() : E.to_string(a[0]));
    });
    fn(String, "fromCharCode", 1, [](Engine &E, Value, std::vector<Value> &a) {
        std::string s;
        for (size_t i = 0; i < a.size(); i++) {
            uint32_t c = to_u32(E.to_number(a[i])) & 0xFFFF;
            if (c >= 0xD800 && c < 0xDC00 && i + 1 < a.size()) {
                uint32_t lo = to_u32(E.to_number(a[i + 1])) & 0xFFFF;
                if (lo >= 0xDC00 && lo < 0xE000) {
                    js_utf8(s, 0x10000 + ((c - 0xD800) << 10) + (lo - 0xDC00));
                    i++;
                    continue;
                }
            }
            js_utf8(s, c);
        }
        return Value(s);
    });
    fn(String, "fromCodePoint", 1, [](Engine &E, Value, std::vector<Value> &a) {
        std::string s;
        for (auto &v : a) js_utf8(s, to_u32(E.to_number(v)));
        return Value(s);
    });
    auto sv = [prim](Engine &E, const Value &s) {
        Value p = prim(E, s);
        if (p.nullish()) E.throw_error("TypeError", "String method called on null or undefined");
        return E.to_string(p);
    };
    fn(string_proto, "toString", 0, [sv](Engine &E, Value s, std::vector<Value> &) { return Value(sv(E, s)); });
    fn(string_proto, "valueOf", 0, [sv](Engine &E, Value s, std::vector<Value> &) { return Value(sv(E, s)); });
    fn(string_proto, SYM_MARK "iterator", 0, [sv](Engine &E, Value s, std::vector<Value> &) -> Value {  // by code point
        std::string str = sv(E, s);
        std::vector<Value> r;
        for (size_t i = 0; i < str.size();) {
            size_t b = i;
            next_utf8(str, i);
            r.push_back(Value(str.substr(b, i - b)));
        }
        Obj *it = E.make_array(r);
        it->proto = E.list_iter_proto;
        return Value(it);
    });
    fn(string_proto, "charAt", 1, [sv](Engine &E, Value s, std::vector<Value> &a) {
        std::string x = sv(E, s);
        double i = arg_num(E, a, 0, 0);
        if (i < 0 || std::isnan(i)) i = i < 0 ? -1 : 0;
        return Value(i < 0 ? std::string() : usub(x, (size_t)to_long(i), (size_t)to_long(i) + 1));
    });
    fn(string_proto, "charCodeAt", 1, [sv](Engine &E, Value s, std::vector<Value> &a) -> Value {
        std::string x = sv(E, s);
        double i = arg_num(E, a, 0, 0);
        if (std::isnan(i)) i = 0;
        if (i < 0) return Value(NAN);
        size_t b = byte_at(x, (size_t)to_long(i));
        if (b >= x.size()) return Value(NAN);
        uint32_t cp = next_utf8(x, b);
        return Value((double)(cp >= 0x10000 ? 0xD800 + ((cp - 0x10000) >> 10) : cp));
    });
    fn(string_proto, "codePointAt", 1, [sv](Engine &E, Value s, std::vector<Value> &a) -> Value {
        std::string x = sv(E, s);
        size_t b = byte_at(x, (size_t)std::max(0L, to_long(std::max(0.0, arg_num(E, a, 0, 0)))));
        if (b >= x.size()) return Value();
        return Value((double)next_utf8(x, b));
    });
    fn(string_proto, "indexOf", 1, [sv](Engine &E, Value s, std::vector<Value> &a) {
        std::string x = sv(E, s), y = E.to_string(arg(a, 0));
        size_t from = byte_at(x, (size_t)std::max(0L, to_long(std::max(0.0, arg_num(E, a, 1, 0)))));
        size_t p = x.find(y, from);
        return Value(p == std::string::npos ? -1.0 : (double)index_of_byte(x, p));
    });
    fn(string_proto, "lastIndexOf", 1, [sv](Engine &E, Value s, std::vector<Value> &a) {
        std::string x = sv(E, s), y = E.to_string(arg(a, 0));
        size_t p = x.rfind(y);
        return Value(p == std::string::npos ? -1.0 : (double)index_of_byte(x, p));
    });
    fn(string_proto, "includes", 1, [sv](Engine &E, Value s, std::vector<Value> &a) { return Value(sv(E, s).find(E.to_string(arg(a, 0))) != std::string::npos); });
    fn(string_proto, "startsWith", 1, [sv](Engine &E, Value s, std::vector<Value> &a) {
        std::string x = sv(E, s), y = E.to_string(arg(a, 0));
        size_t from = byte_at(x, (size_t)std::max(0L, to_long(std::max(0.0, arg_num(E, a, 1, 0)))));
        return Value(x.compare(from, y.size(), y) == 0);
    });
    fn(string_proto, "endsWith", 1, [sv](Engine &E, Value s, std::vector<Value> &a) {
        std::string x = sv(E, s), y = E.to_string(arg(a, 0));
        if (a.size() > 1 && !a[1].undef()) x = x.substr(0, byte_at(x, (size_t)std::max(0L, to_long(std::max(0.0, E.to_number(a[1]))))));
        return Value(x.size() >= y.size() && x.compare(x.size() - y.size(), y.size(), y) == 0);
    });
    fn(string_proto, "slice", 2, [sv](Engine &E, Value s, std::vector<Value> &a) {
        std::string x = sv(E, s);
        long n = (long)ulen(x), b = rel_index(arg_num(E, a, 0, 0), n, 0), e = rel_index(arg_num(E, a, 1, (double)n), n, n);
        return Value(usub(x, (size_t)b, (size_t)e));
    });
    fn(string_proto, "substring", 2, [sv](Engine &E, Value s, std::vector<Value> &a) {
        std::string x = sv(E, s);
        double n = (double)ulen(x), b = arg_num(E, a, 0, 0), e = arg_num(E, a, 1, n);
        if (std::isnan(b)) b = 0;
        if (std::isnan(e)) e = 0;
        b = std::max(0.0, std::min(b, n));
        e = std::max(0.0, std::min(e, n));
        if (b > e) std::swap(b, e);
        return Value(usub(x, (size_t)b, (size_t)e));
    });
    fn(string_proto, "substr", 2, [sv](Engine &E, Value s, std::vector<Value> &a) {
        std::string x = sv(E, s);
        long n = (long)ulen(x), b = rel_index(arg_num(E, a, 0, 0), n, 0);
        double len = arg_num(E, a, 1, (double)n);
        long e = std::min(n, b + std::max(0L, to_long(len)));
        return Value(usub(x, (size_t)b, (size_t)e));
    });
    fn(string_proto, "toUpperCase", 0, [sv](Engine &E, Value s, std::vector<Value> &) {
        std::string x = sv(E, s), o;
        for (size_t i = 0; i < x.size();) {
            uint32_t c = next_utf8(x, i);
            if (c >= 'a' && c <= 'z') c -= 32;
            else if (c >= 0xE0 && c <= 0xFE && c != 0xF7) c -= 32;
            js_utf8(o, c);
        }
        return Value(o);
    });
    fn(string_proto, "toLowerCase", 0, [sv](Engine &E, Value s, std::vector<Value> &) {
        std::string x = sv(E, s), o;
        for (size_t i = 0; i < x.size();) {
            uint32_t c = next_utf8(x, i);
            if (c >= 'A' && c <= 'Z') c += 32;
            else if (c >= 0xC0 && c <= 0xDE && c != 0xD7) c += 32;
            js_utf8(o, c);
        }
        return Value(o);
    });
    define(string_proto, "toLocaleUpperCase", get(Value(string_proto), "toUpperCase"));
    define(string_proto, "toLocaleLowerCase", get(Value(string_proto), "toLowerCase"));
    auto trimmer = [sv](int side) {
        return [=](Engine &E, Value s, std::vector<Value> &) {
            std::string x = sv(E, s);
            const char *ws = " \t\n\r\f\v";
            size_t a = side & 1 ? x.find_first_not_of(ws) : 0, b = side & 2 ? x.find_last_not_of(ws) : x.size() - 1;
            // no-break spaces too
            if (a == std::string::npos) return Value("");
            while ((side & 1) && x.compare(a, 2, "\xC2\xA0") == 0) a += 2;
            while ((side & 2) && b >= 1 && x.compare(b - 1, 2, "\xC2\xA0") == 0) b -= 2;
            if (b == std::string::npos || b < a) return Value("");
            return Value(x.substr(a, b - a + 1));
        };
    };
    fn(string_proto, "trim", 0, trimmer(3));
    fn(string_proto, "trimStart", 0, trimmer(1));
    fn(string_proto, "trimEnd", 0, trimmer(2));
    define(string_proto, "trimLeft", get(Value(string_proto), "trimStart"));
    define(string_proto, "trimRight", get(Value(string_proto), "trimEnd"));
    fn(string_proto, "padStart", 2, [sv](Engine &E, Value s, std::vector<Value> &a) {
        std::string x = sv(E, s), pad = a.size() > 1 && !a[1].undef() ? E.to_string(a[1]) : " ";
        size_t want = (size_t)std::max(0L, to_long(std::max(0.0, std::min(arg_num(E, a, 0, 0), 1e6)))), have = ulen(x);
        std::string pre;
        while (have < want && !pad.empty()) {
            pre += pad;
            have += ulen(pad);
        }
        if (have > want) pre = usub(pre, 0, ulen(pre) - (have - want));
        return Value(pre + x);
    });
    fn(string_proto, "padEnd", 2, [sv](Engine &E, Value s, std::vector<Value> &a) {
        std::string x = sv(E, s), pad = a.size() > 1 && !a[1].undef() ? E.to_string(a[1]) : " ";
        size_t want = (size_t)std::max(0L, to_long(std::max(0.0, std::min(arg_num(E, a, 0, 0), 1e6)))), have = ulen(x);
        std::string post;
        while (have < want && !pad.empty()) {
            post += pad;
            have += ulen(pad);
        }
        if (have > want) post = usub(post, 0, ulen(post) - (have - want));
        return Value(x + post);
    });
    fn(string_proto, "repeat", 1, [sv](Engine &E, Value s, std::vector<Value> &a) {
        std::string x = sv(E, s), o;
        double n = arg_num(E, a, 0, 0);
        if (n < 0 || std::isinf(n)) E.throw_error("RangeError", "invalid count");
        if (x.size() * n > 16e6) throw Abort{"memory"};
        for (long i = 0; i < (long)n; i++) o += x;
        E.account(o.size());
        return Value(o);
    });
    fn(string_proto, "concat", 1, [sv](Engine &E, Value s, std::vector<Value> &a) {
        std::string x = sv(E, s);
        for (auto &v : a) x += E.to_string(v);
        return Value(x);
    });
    fn(string_proto, "at", 1, [sv](Engine &E, Value s, std::vector<Value> &a) -> Value {
        std::string x = sv(E, s);
        long n = (long)ulen(x), i = to_long(arg_num(E, a, 0, 0));
        if (i < 0) i += n;
        if (i < 0 || i >= n) return Value();
        return Value(usub(x, (size_t)i, (size_t)i + 1));
    });
    fn(string_proto, "localeCompare", 1, [sv](Engine &E, Value s, std::vector<Value> &a) {
        std::string x = sv(E, s), y = E.to_string(arg(a, 0));
        return Value(x < y ? -1.0 : x == y ? 0.0 : 1.0);
    });
    fn(string_proto, "normalize", 0, [sv](Engine &E, Value s, std::vector<Value> &) { return Value(sv(E, s)); });
    fn(string_proto, "split", 2, [sv](Engine &E, Value s, std::vector<Value> &a) {
        std::string x = sv(E, s);
        std::vector<Value> r;
        size_t limit = 4294967295u;  // ToUint32 of the limit, as the standard: -1 is no limit
        if (a.size() > 1 && !a[1].undef()) {
            double n = E.to_number(a[1]);
            if (std::isnan(n) || std::isinf(n)) n = 0;
            n = std::fmod(std::trunc(n), 4294967296.0);
            if (n < 0) n += 4294967296.0;
            limit = (size_t)n;
        }
        if (limit == 0) return Value(E.make_array(r));
        Value sep = arg(a, 0);
        if (sep.undef()) {
            r.push_back(Value(x));
        } else if (sep.obj() && sep.o->kind == Kind::RegExp) {
            // the standard's SplitMatcher: from q, the next match; an empty one where the last piece ended moves
            // one character on. The leftmost match from q is the first q where a match anchored there succeeds
            Regex copy = *sep.o->x().re;
            copy.sticky = false;
            long budget = 1000000;
            std::vector<long> caps;
            if (x.empty()) {
                if (!regex_exec(copy, x, 0, caps, &budget)) r.push_back(Value(x));
                return Value(E.make_array(r));
            }
            size_t p = 0, q = 0;
            while (q < x.size()) {
                if (!regex_exec(copy, x, q, caps, &budget)) break;
                size_t ms = (size_t)caps[0], me = (size_t)caps[1];
                if (ms >= x.size()) break;
                if (me == p || (me == ms && ms < q)) {  // empty, where the last piece ended: one character on
                    q = ms;
                    next_utf8(x, q);
                    continue;
                }
                r.push_back(Value(x.substr(p, ms - p)));
                if (r.size() >= limit) return Value(E.make_array(r));
                for (size_t g = 1; g * 2 + 1 < caps.size(); g++) {
                    r.push_back(caps[g * 2] < 0 ? Value() : Value(x.substr((size_t)caps[g * 2], (size_t)(caps[g * 2 + 1] - caps[g * 2]))));
                    if (r.size() >= limit) return Value(E.make_array(r));
                }
                p = me;
                q = me > ms ? me : ms;
                if (me == ms) next_utf8(x, q);  // an empty match: the next one starts after it
            }
            r.push_back(Value(x.substr(std::min(p, x.size()))));
        } else {
            std::string sp = E.to_string(sep);
            if (sp.empty()) {
                for (size_t i = 0; i < x.size() && r.size() < limit;) {
                    size_t b = i;
                    next_utf8(x, i);
                    r.push_back(Value(x.substr(b, i - b)));
                }
            } else {
                size_t i = 0;
                for (;;) {
                    if (r.size() >= limit) break;
                    size_t e = x.find(sp, i);
                    if (e == std::string::npos) {
                        r.push_back(Value(x.substr(i)));
                        break;
                    }
                    r.push_back(Value(x.substr(i, e - i)));
                    i = e + sp.size();
                }
            }
        }
        E.account(r.size() * 48);
        return Value(E.make_array(r));
    });
    // replace, replaceAll, match, matchAll, search: also with regular expressions
    auto expand = [](const std::string &rep, const std::string &x, const std::vector<long> &caps, const Regex *re) {
        std::string o;
        for (size_t i = 0; i < rep.size(); i++) {
            if (rep[i] != '$' || i + 1 >= rep.size()) {
                o += rep[i];
                continue;
            }
            char c = rep[i + 1];
            if (c == '$') {
                o += '$';
                i++;
            } else if (c == '&') {
                o += x.substr((size_t)caps[0], (size_t)(caps[1] - caps[0]));
                i++;
            } else if (c == '`') {
                o += x.substr(0, (size_t)caps[0]);
                i++;
            } else if (c == '\'') {
                o += x.substr((size_t)caps[1]);
                i++;
            } else if (isdigit((unsigned char)c)) {
                size_t g = (size_t)(c - '0'), used = 1;
                if (i + 2 < rep.size() && isdigit((unsigned char)rep[i + 2]) && (g * 10 + (size_t)(rep[i + 2] - '0')) * 2 + 1 < caps.size()) {
                    g = g * 10 + (size_t)(rep[i + 2] - '0');
                    used = 2;
                }
                if (g > 0 && g * 2 + 1 < caps.size()) {
                    if (caps[g * 2] >= 0) o += x.substr((size_t)caps[g * 2], (size_t)(caps[g * 2 + 1] - caps[g * 2]));
                    i += used;
                } else o += '$';
            } else if (c == '<' && re) {
                size_t e = rep.find('>', i);
                std::string name = rep.substr(i + 2, e - i - 2);
                for (size_t k = 0; k < re->names.size(); k++)
                    if (re->names[k] == name && caps[(k + 1) * 2] >= 0) o += x.substr((size_t)caps[(k + 1) * 2], (size_t)(caps[(k + 1) * 2 + 1] - caps[(k + 1) * 2]));
                i = e;
            } else o += '$';
        }
        return o;
    };
    auto replacer = [sv, expand](bool all) {
        return [=](Engine &E, Value s, std::vector<Value> &a) -> Value {
            std::string x = sv(E, s);
            Value pat = arg(a, 0), rep = arg(a, 1);
            bool fn_rep = E.callable(rep);
            std::string rs = fn_rep ? "" : E.to_string(rep);
            std::string out;
            size_t last = 0;
            auto one = [&](const std::vector<long> &caps, const Regex *re) {
                out += x.substr(last, (size_t)caps[0] - last);
                if (fn_rep) {
                    std::vector<Value> args;
                    for (size_t g = 0; g * 2 + 1 < caps.size(); g++)
                        args.push_back(caps[g * 2] < 0 ? Value() : Value(x.substr((size_t)caps[g * 2], (size_t)(caps[g * 2 + 1] - caps[g * 2]))));
                    args.push_back(Value((double)index_of_byte(x, (size_t)caps[0])));
                    args.push_back(Value(x));
                    out += E.to_string(E.call(rep, Value(), args));
                } else out += expand(rs, x, caps, re);
                last = (size_t)caps[1];
            };
            if (pat.obj() && pat.o->kind == Kind::RegExp) {
                const Regex &re = *pat.o->x().re;
                bool global = re.global || all;
                size_t pos = 0;
                long budget = 2000000;
                std::vector<long> caps;
                while (pos <= x.size()) {
                    if (!regex_exec(re, x, pos, caps, &budget)) break;
                    one(caps, &re);
                    if (!global) break;
                    pos = caps[1] > caps[0] ? (size_t)caps[1] : (size_t)caps[1] + 1;
                    if (caps[1] == caps[0] && (size_t)caps[1] < x.size()) {
                        size_t q = (size_t)caps[1];
                        next_utf8(x, q);
                        out += x.substr(last, q - last);
                        last = q;
                        pos = q;
                    }
                    E.step(16);
                }
                if (re.global) pat.o->num = 0;
            } else {
                std::string p = E.to_string(pat);
                size_t pos = 0;
                for (;;) {
                    size_t e = x.find(p, pos);
                    if (e == std::string::npos) break;
                    std::vector<long> caps{(long)e, (long)(e + p.size())};
                    one(caps, nullptr);
                    if (!all) break;
                    pos = p.empty() ? e + 1 : e + p.size();
                    if (pos > x.size()) break;
                    E.step(4);
                }
            }
            out += x.substr(std::min(last, x.size()));
            E.account(out.size());
            return Value(out);
        };
    };
    fn(string_proto, "replace", 2, replacer(false));
    fn(string_proto, "replaceAll", 2, replacer(true));
    fn(string_proto, "search", 1, [sv](Engine &E, Value s, std::vector<Value> &a) -> Value {
        std::string x = sv(E, s);
        Value re = arg(a, 0);
        if (!(re.obj() && re.o->kind == Kind::RegExp)) re = E.construct(E.get(Value(E.global), "RegExp"), {re});
        long budget = 1000000;
        std::vector<long> caps;
        if (!regex_exec(*re.o->x().re, x, 0, caps, &budget)) return Value(-1.0);
        return Value((double)index_of_byte(x, (size_t)caps[0]));
    });
    fn(string_proto, "match", 1, [sv](Engine &E, Value s, std::vector<Value> &a) -> Value {
        std::string x = sv(E, s);
        Value re = arg(a, 0);
        if (!(re.obj() && re.o->kind == Kind::RegExp)) re = E.construct(E.get(Value(E.global), "RegExp"), {re});
        if (!re.o->x().re->global) return E.call(E.get(re, "exec"), re, {Value(x)});
        std::vector<Value> r;
        size_t pos = 0;
        long budget = 2000000;
        std::vector<long> caps;
        while (pos <= x.size() && regex_exec(*re.o->x().re, x, pos, caps, &budget)) {
            r.push_back(Value(x.substr((size_t)caps[0], (size_t)(caps[1] - caps[0]))));
            pos = caps[1] > caps[0] ? (size_t)caps[1] : (size_t)caps[1] + 1;
        }
        if (r.empty()) return Value::null();
        return Value(E.make_array(r));
    });
    fn(string_proto, "matchAll", 1, [sv](Engine &E, Value s, std::vector<Value> &a) -> Value {
        std::string x = sv(E, s);
        Value re = arg(a, 0);
        if (!(re.obj() && re.o->kind == Kind::RegExp)) re = E.construct(E.get(Value(E.global), "RegExp"), {re, Value("g")});
        std::vector<Value> r;
        re.o->num = 0;
        Value exec = E.get(re, "exec");
        for (int k = 0; k < 100000; k++) {
            Value m = E.call(exec, re, {Value(x)});
            if (m.nullish()) break;
            r.push_back(m);
            if (!re.o->x().re->global) break;
        }
        return Value(E.make_array(r));
    });
    fn(string_proto, "anchor", 1, [sv](Engine &E, Value s, std::vector<Value> &) { return Value(sv(E, s)); });

    // ----- Number and Boolean -----
    Obj *Number = ctor("Number", number_proto, 1, [](Engine &E, Value, std::vector<Value> &a) -> Value { return Value(a.empty() ? 0.0 : E.to_number(a[0])); });
    define(Number, "MAX_SAFE_INTEGER", Value(9007199254740991.0));
    define(Number, "MIN_SAFE_INTEGER", Value(-9007199254740991.0));
    define(Number, "EPSILON", Value(2.220446049250313e-16));
    define(Number, "MAX_VALUE", Value(1.7976931348623157e308));
    define(Number, "MIN_VALUE", Value(5e-324));
    define(Number, "POSITIVE_INFINITY", Value(INFINITY));
    define(Number, "NEGATIVE_INFINITY", Value(-INFINITY));
    define(Number, "NaN", Value(NAN));
    fn(Number, "isInteger", 1, [](Engine &, Value, std::vector<Value> &a) -> Value {
        return Value(!a.empty() && a[0].t == Value::Num && std::isfinite(a[0].n) && std::floor(a[0].n) == a[0].n);
    });
    fn(Number, "isSafeInteger", 1, [](Engine &, Value, std::vector<Value> &a) -> Value {
        return Value(!a.empty() && a[0].t == Value::Num && std::isfinite(a[0].n) && std::floor(a[0].n) == a[0].n && std::fabs(a[0].n) <= 9007199254740991.0);
    });
    fn(Number, "isFinite", 1, [](Engine &, Value, std::vector<Value> &a) -> Value { return Value(!a.empty() && a[0].t == Value::Num && std::isfinite(a[0].n)); });
    fn(Number, "isNaN", 1, [](Engine &, Value, std::vector<Value> &a) -> Value { return Value(!a.empty() && a[0].t == Value::Num && std::isnan(a[0].n)); });
    auto nv = [prim](Engine &E, const Value &s) { return E.to_number(prim(E, s)); };
    fn(number_proto, "toString", 1, [nv](Engine &E, Value s, std::vector<Value> &a) -> Value {
        double v = nv(E, s);
        int radix = (int)to_long(arg_num(E, a, 0, 10));
        if (radix < 2 || radix > 36) E.throw_error("RangeError", "radix must be between 2 and 36");
        if (radix == 10) return Value(E.to_string(Value(v)));
        return Value(to_radix(v, radix));
    });
    fn(number_proto, "toFixed", 1, [nv](Engine &E, Value s, std::vector<Value> &a) -> Value {
        double v = nv(E, s);
        int d = (int)to_long(arg_num(E, a, 0, 0));
        if (d < 0 || d > 100) E.throw_error("RangeError", "toFixed() digits out of range");
        if (!std::isfinite(v) || std::fabs(v) >= 1e21) return Value(E.to_string(Value(v)));
        char b[160];
        snprintf(b, sizeof b, "%.*f", d, v);
        return Value(std::string(b));
    });
    fn(number_proto, "toExponential", 1, [nv](Engine &E, Value s, std::vector<Value> &a) -> Value {
        double v = nv(E, s);
        bool shortest = a.empty() || a[0].undef();
        double f = shortest ? 0 : E.to_number(a[0]);
        if (std::isnan(f)) f = 0;
        f = std::trunc(f);
        if (!std::isfinite(v)) return Value(E.to_string(Value(v)));
        if (f < 0 || f > 100) E.throw_error("RangeError", "toExponential() argument must be between 0 and 100");
        char b[160];
        if (shortest) {  // as many digits as the number needs
            for (int p = 0; p <= 17; p++) {
                snprintf(b, sizeof b, "%.*e", p, v);
                if (strtod(b, nullptr) == v) break;
            }
        } else snprintf(b, sizeof b, "%.*e", (int)f, v);
        std::string r = b;
        size_t e = r.find('e');
        if (e == std::string::npos) return Value(r);
        std::string mant = r.substr(0, e), ex = r.substr(e + 1);
        char sign = ex[0] == '-' ? '-' : '+';
        size_t d = ex.find_first_not_of("+-0");
        return Value(mant + "e" + sign + (d == std::string::npos ? "0" : ex.substr(d)));
    });
    fn(number_proto, "toPrecision", 1, [nv](Engine &E, Value s, std::vector<Value> &a) -> Value {
        double v = nv(E, s);
        if (a.empty() || a[0].undef()) return Value(E.to_string(Value(v)));
        int p = (int)to_long(E.to_number(a[0]));
        if (p < 1 || p > 100) E.throw_error("RangeError", "toPrecision() argument out of range");
        char b[160];
        snprintf(b, sizeof b, "%.*g", p, v);
        std::string r = b;
        if (r.find('e') == std::string::npos && r.find('.') == std::string::npos) {
            int digits = 0;
            for (char c : r) digits += isdigit((unsigned char)c) ? 1 : 0;
            if (digits < p) {
                r += '.';
                r += std::string((size_t)(p - digits), '0');
            }
        }
        return Value(r);
    });
    fn(number_proto, "toLocaleString", 0, [nv](Engine &E, Value s, std::vector<Value> &) -> Value {
        double v = nv(E, s);
        // en-US grouping, the same for everybody
        char b[64];
        snprintf(b, sizeof b, "%.3f", v);
        std::string r = b;
        while (r.find('.') != std::string::npos && (r.back() == '0' || r.back() == '.')) {
            bool dot = r.back() == '.';
            r.pop_back();
            if (dot) break;
        }
        size_t dot = r.find('.'), end = dot == std::string::npos ? r.size() : dot;
        size_t start = r[0] == '-' ? 1 : 0;
        for (long i = (long)end - 3; i > (long)start; i -= 3) r.insert((size_t)i, ",");
        return Value(r);
    });
    fn(number_proto, "valueOf", 0, [nv](Engine &E, Value s, std::vector<Value> &) { return Value(nv(E, s)); });
    ctor("Boolean", boolean_proto, 1, [](Engine &E, Value, std::vector<Value> &a) -> Value { return Value(!a.empty() && E.truthy(a[0])); });
    fn(boolean_proto, "toString", 0, [prim](Engine &E, Value s, std::vector<Value> &) { return Value(E.truthy(prim(E, s)) ? "true" : "false"); });
    fn(boolean_proto, "valueOf", 0, [prim](Engine &E, Value s, std::vector<Value> &) { return Value(E.truthy(prim(E, s))); });

    // ----- globals -----
    fn(global, "parseInt", 2, [](Engine &E, Value, std::vector<Value> &a) -> Value {
        std::string s = trim(E.to_string(arg(a, 0)));
        int radix = (int)to_long(arg_num(E, a, 1, 0));
        bool neg = false;
        size_t i = 0;
        if (i < s.size() && (s[i] == '-' || s[i] == '+')) neg = s[i++] == '-';
        if ((radix == 0 || radix == 16) && s.compare(i, 2, "0x") == 0) {
            radix = 16;
            i += 2;
        } else if ((radix == 0 || radix == 16) && s.compare(i, 2, "0X") == 0) {
            radix = 16;
            i += 2;
        }
        if (radix == 0) radix = 10;
        if (radix < 2 || radix > 36) return Value(NAN);
        double v = 0;
        bool any = false;
        for (; i < s.size(); i++) {
            int d = isdigit((unsigned char)s[i]) ? s[i] - '0' : isalpha((unsigned char)s[i]) ? tolower(s[i]) - 'a' + 10 : 99;
            if (d >= radix) break;
            v = v * radix + d;
            any = true;
        }
        if (!any) return Value(NAN);
        return Value(neg ? -v : v);
    });
    fn(global, "parseFloat", 1, [](Engine &E, Value, std::vector<Value> &a) -> Value {
        std::string s = trim(E.to_string(arg(a, 0)));
        if (s.compare(0, 8, "Infinity") == 0 || s.compare(0, 9, "+Infinity") == 0) return Value(INFINITY);
        if (s.compare(0, 9, "-Infinity") == 0) return Value(-INFINITY);
        char *end;
        double v = strtod(s.c_str(), &end);
        if (end == s.c_str() || s.compare(0, 2, "0x") == 0) return Value(s.compare(0, 2, "0x") == 0 ? 0.0 : NAN);
        return Value(v);
    });
    define(Number, "parseFloat", get(Value(global), "parseFloat"));
    define(Number, "parseInt", get(Value(global), "parseInt"));
    fn(global, "isNaN", 1, [](Engine &E, Value, std::vector<Value> &a) -> Value { return Value(std::isnan(E.to_number(arg(a, 0)))); });
    fn(global, "isFinite", 1, [](Engine &E, Value, std::vector<Value> &a) -> Value { return Value(std::isfinite(E.to_number(arg(a, 0)))); });
    fn(global, "encodeURIComponent", 1, [](Engine &E, Value, std::vector<Value> &a) {
        std::string s = E.to_string(arg(a, 0)), o;
        static const char *hex = "0123456789ABCDEF";
        for (unsigned char c : s) {
            if (isalnum(c) || strchr("-_.!~*'()", c)) o += (char)c;
            else {
                o += '%';
                o += hex[c >> 4];
                o += hex[c & 15];
            }
        }
        return Value(o);
    });
    fn(global, "encodeURI", 1, [](Engine &E, Value, std::vector<Value> &a) {
        std::string s = E.to_string(arg(a, 0)), o;
        static const char *hex = "0123456789ABCDEF";
        for (unsigned char c : s) {
            if (isalnum(c) || strchr("-_.!~*'();/?:@&=+$,#", c)) o += (char)c;
            else {
                o += '%';
                o += hex[c >> 4];
                o += hex[c & 15];
            }
        }
        return Value(o);
    });
    fn(global, "decodeURIComponent", 1, [](Engine &E, Value, std::vector<Value> &a) { return Value(url_decode(E.to_string(arg(a, 0)), false)); });
    fn(global, "decodeURI", 1, [](Engine &E, Value, std::vector<Value> &a) { return Value(url_decode(E.to_string(arg(a, 0)), false)); });
    fn(global, "escape", 1, [](Engine &E, Value, std::vector<Value> &a) { return Value(url_encode(E.to_string(arg(a, 0)), false)); });
    fn(global, "unescape", 1, [](Engine &E, Value, std::vector<Value> &a) { return Value(url_decode(E.to_string(arg(a, 0)), false)); });
    fn(global, "btoa", 1, [](Engine &E, Value, std::vector<Value> &a) {
        std::string s = E.to_string(arg(a, 0)), latin;
        for (size_t i = 0; i < s.size();) {
            uint32_t c = next_utf8(s, i);
            if (c > 255) E.throw_error("InvalidCharacterError", "btoa: character out of range");
            latin += (char)c;
        }
        return Value(base64_encode(latin));
    });
    fn(global, "atob", 1, [](Engine &E, Value, std::vector<Value> &a) {
        std::string raw = base64_decode(E.to_string(arg(a, 0))), o;
        for (unsigned char c : raw) js_utf8(o, c);
        return Value(o);
    });
    fn(global, "eval", 1, [](Engine &E, Value, std::vector<Value> &a) -> Value {
        if (a.empty() || a[0].t != Value::Str) return arg(a, 0);
        // JavaScript com restrição: code that builds code is how trackers hide
        if (E.page.restricted) E.throw_error("EvalError", "eval is not allowed in Véu");
        return E.eval_code(a[0].str());
    });

    // ----- Math -----
    Obj *M = make();
    define(global, "Math", Value(M));
    define(M, "PI", Value(M_PI));
    define(M, "E", Value(M_E));
    define(M, "LN2", Value(M_LN2));
    define(M, "LN10", Value(M_LN10));
    define(M, "LOG2E", Value(M_LOG2E));
    define(M, "LOG10E", Value(M_LOG10E));
    define(M, "SQRT2", Value(M_SQRT2));
    define(M, "SQRT1_2", Value(M_SQRT1_2));
    auto m1 = [&](const char *name, double (*f)(double)) {
        fn(M, name, 1, [f](Engine &E, Value, std::vector<Value> &a) { return Value(f(arg_num(E, a, 0))); });
    };
    m1("abs", std::fabs);
    m1("floor", std::floor);
    m1("ceil", std::ceil);
    m1("sqrt", std::sqrt);
    m1("cbrt", std::cbrt);
    m1("sin", std::sin);
    m1("cos", std::cos);
    m1("tan", std::tan);
    m1("asin", std::asin);
    m1("acos", std::acos);
    m1("atan", std::atan);
    m1("sinh", std::sinh);
    m1("cosh", std::cosh);
    m1("tanh", std::tanh);
    m1("asinh", std::asinh);
    m1("acosh", std::acosh);
    m1("atanh", std::atanh);
    m1("log", std::log);
    m1("log2", std::log2);
    m1("log10", std::log10);
    m1("log1p", std::log1p);
    m1("exp", std::exp);
    m1("expm1", std::expm1);
    m1("trunc", std::trunc);
    fn(M, "round", 1, [](Engine &E, Value, std::vector<Value> &a) { return Value(std::floor(arg_num(E, a, 0) + 0.5)); });
    fn(M, "sign", 1, [](Engine &E, Value, std::vector<Value> &a) {
        double v = arg_num(E, a, 0);
        return Value(std::isnan(v) ? NAN : v > 0 ? 1.0 : v < 0 ? -1.0 : v);
    });
    fn(M, "fround", 1, [](Engine &E, Value, std::vector<Value> &a) { return Value((double)(float)arg_num(E, a, 0)); });
    fn(M, "atan2", 2, [](Engine &E, Value, std::vector<Value> &a) { return Value(std::atan2(arg_num(E, a, 0), arg_num(E, a, 1))); });
    fn(M, "pow", 2, [](Engine &E, Value, std::vector<Value> &a) { return Value(std::pow(arg_num(E, a, 0), arg_num(E, a, 1))); });
    fn(M, "hypot", 2, [](Engine &E, Value, std::vector<Value> &a) {
        double s = 0;
        for (auto &v : a) s += E.to_number(v) * E.to_number(v);
        return Value(std::sqrt(s));
    });
    fn(M, "max", 2, [](Engine &E, Value, std::vector<Value> &a) {
        double r = -INFINITY;
        for (auto &v : a) {
            double x = E.to_number(v);
            if (std::isnan(x)) return Value(NAN);
            r = std::max(r, x);
        }
        return Value(r);
    });
    fn(M, "min", 2, [](Engine &E, Value, std::vector<Value> &a) {
        double r = INFINITY;
        for (auto &v : a) {
            double x = E.to_number(v);
            if (std::isnan(x)) return Value(NAN);
            r = std::min(r, x);
        }
        return Value(r);
    });
    fn(M, "random", 0, [](Engine &, Value, std::vector<Value> &) {
        static uint64_t state = (uint64_t)std::chrono::steady_clock::now().time_since_epoch().count() * 6364136223846793005ULL + 1442695040888963407ULL;
        state ^= state << 13;
        state ^= state >> 7;
        state ^= state << 17;
        return Value((double)(state >> 11) / 9007199254740992.0);
    });
    fn(M, "clz32", 1, [](Engine &E, Value, std::vector<Value> &a) {
        uint32_t v = (uint32_t)(int64_t)to_u32(arg_num(E, a, 0, 0));
        int n = 0;
        while (n < 32 && !(v & (0x80000000u >> n))) n++;
        return Value((double)n);
    });
    fn(M, "imul", 2, [](Engine &E, Value, std::vector<Value> &a) {
        return Value((double)(int32_t)((uint32_t)(int64_t)to_u32(arg_num(E, a, 0, 0)) * (uint32_t)(int64_t)to_u32(arg_num(E, a, 1, 0))));
    });

    // ----- JSON -----
    Obj *J = make();
    define(global, "JSON", Value(J));
    fn(J, "parse", 2, [](Engine &E, Value, std::vector<Value> &a) {
        Value v = E.parse_json(E.to_string(arg(a, 0)));
        if (a.size() > 1 && E.callable(a[1])) {
            std::function<Value(const Value &, const std::string &, const Value &)> walk = [&](const Value &holder, const std::string &key, const Value &val) -> Value {
                if (val.obj()) {
                    if (val.o->kind == Kind::Array)
                        for (size_t i = 0; i < val.o->arr.size(); i++) val.o->arr[i] = walk(val, std::to_string(i), val.o->arr[i]);
                    else
                        for (auto &k : E.keys(val.o)) {
                            Value nv = walk(val, k, E.get(val, k));
                            if (nv.undef()) E.remove(val.o, k);
                            else E.define(val.o, k, nv);
                        }
                }
                return E.call(a[1], holder, {Value(key), val});
            };
            Obj *root = E.make();
            E.define(root, "", v);
            return walk(Value(root), "", v);
        }
        return v;
    });
    fn(J, "stringify", 3, [](Engine &E, Value, std::vector<Value> &a) -> Value {
        std::string indent;
        if (a.size() > 2) {
            if (a[2].t == Value::Num) indent = std::string((size_t)std::max(0L, to_long(std::max(0.0, std::min(10.0, a[2].n)))), ' ');
            else if (a[2].t == Value::Str) indent = a[2].str().substr(0, 10);
        }
        Value v = arg(a, 0);
        if (v.undef() || E.callable(v)) return Value();
        std::string s = E.json(v, indent);
        E.account(s.size());
        return Value(s);
    });

    // ----- Date -----
    Obj *Date = ctor("Date", date_proto, 7, [](Engine &E, Value self, std::vector<Value> &a) -> Value {
        if (!self.undef()) return Value(iso(now_ms()));  // Date() called as a function
        Obj *d = E.make(Kind::Date, E.date_proto);
        if (a.empty()) d->num = E.page.restricted ? std::floor(now_ms() / 1000) * 1000 : now_ms();
        else if (a.size() == 1) {
            Value p = a[0].obj() && a[0].o->kind == Kind::Date ? Value(a[0].o->num) : E.to_primitive(a[0]);
            d->num = p.t == Value::Str ? parse_date(p.str()) : E.to_number(p);
        } else
            d->num = make_time(E.to_number(a[0]), E.to_number(a[1]), arg_num(E, a, 2, 1), arg_num(E, a, 3, 0), arg_num(E, a, 4, 0), arg_num(E, a, 5, 0),
                               arg_num(E, a, 6, 0));
        if (std::isfinite(d->num)) d->num = std::trunc(d->num);
        return Value(d);
    });
    fn(Date, "now", 0, [](Engine &E, Value, std::vector<Value> &) {  // restricted: only the second
        return Value(E.page.restricted ? std::floor(now_ms() / 1000) * 1000 : now_ms());
    });
    fn(Date, "parse", 1, [](Engine &E, Value, std::vector<Value> &a) { return Value(parse_date(E.to_string(arg(a, 0)))); });
    fn(Date, "UTC", 7, [](Engine &E, Value, std::vector<Value> &a) {
        return Value(make_time(arg_num(E, a, 0), arg_num(E, a, 1, 0), arg_num(E, a, 2, 1), arg_num(E, a, 3, 0), arg_num(E, a, 4, 0), arg_num(E, a, 5, 0), arg_num(E, a, 6, 0)));
    });
    auto dget = [&](const char *name, int what) {
        fn(date_proto, name, 0, [what](Engine &E, Value s, std::vector<Value> &) -> Value {
            if (!s.obj() || s.o->kind != Kind::Date) E.throw_error("TypeError", "not a Date");
            double t = s.o->num;
            if (std::isnan(t)) return Value(NAN);
            Parts p = split_time(t);
            switch (what) {
                case 0: return Value((double)p.y);
                case 1: return Value((double)p.mo - 1);
                case 2: return Value((double)p.d);
                case 3: return Value((double)p.wd);
                case 4: return Value((double)p.h);
                case 5: return Value((double)p.mi);
                case 6: return Value((double)p.s);
                case 7: return Value((double)p.ms);
                case 8: return Value(t);
                case 9: return Value(0.0);
            }
            return Value();
        });
    };
    const char *getters[][2] = {{"getFullYear", "getUTCFullYear"}, {"getMonth", "getUTCMonth"}, {"getDate", "getUTCDate"}, {"getDay", "getUTCDay"},
                                {"getHours", "getUTCHours"},       {"getMinutes", "getUTCMinutes"}, {"getSeconds", "getUTCSeconds"}, {"getMilliseconds", "getUTCMilliseconds"}};
    for (int k = 0; k < 8; k++) {
        dget(getters[k][0], k);
        dget(getters[k][1], k);
    }
    dget("getTime", 8);
    dget("valueOf", 8);
    dget("getTimezoneOffset", 9);
    dget("getYear", 0);
    auto dset = [&](const char *name, int what) {
        fn(date_proto, name, 1, [what](Engine &E, Value s, std::vector<Value> &a) -> Value {
            if (!s.obj() || s.o->kind != Kind::Date) E.throw_error("TypeError", "not a Date");
            if (what == 8) {
                s.o->num = arg_num(E, a, 0);
                return Value(s.o->num);
            }
            Parts p = split_time(std::isnan(s.o->num) ? 0 : s.o->num);
            double f[7] = {(double)p.y, (double)p.mo - 1, (double)p.d, (double)p.h, (double)p.mi, (double)p.s, (double)p.ms};
            for (size_t i = 0; i < a.size() && what + (int)i < 7; i++) f[what + (int)i] = E.to_number(a[i]);
            s.o->num = make_time(f[0], f[1], f[2], f[3], f[4], f[5], f[6]);
            return Value(s.o->num);
        });
    };
    const char *setters[][2] = {{"setFullYear", "setUTCFullYear"}, {"setMonth", "setUTCMonth"}, {"setDate", "setUTCDate"}, {nullptr, nullptr},
                                {"setHours", "setUTCHours"},       {"setMinutes", "setUTCMinutes"}, {"setSeconds", "setUTCSeconds"}, {"setMilliseconds", "setUTCMilliseconds"}};
    for (int k = 0; k < 8; k++) {
        if (!setters[k][0]) continue;
        int idx = k > 3 ? k - 1 : k;
        dset(setters[k][0], idx);
        dset(setters[k][1], idx);
    }
    dset("setTime", 8);
    auto dstr = [&](const char *name, int what) {
        fn(date_proto, name, 0, [what](Engine &E, Value s, std::vector<Value> &) -> Value {
            if (!s.obj() || s.o->kind != Kind::Date) E.throw_error("TypeError", "not a Date");
            double t = s.o->num;
            if (std::isnan(t)) {
                if (what == 0) E.throw_error("RangeError", "Invalid time value");
                return Value("Invalid Date");
            }
            Parts p = split_time(t);
            static const char *days[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"}, *mons[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                                                                                     "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
            char b[96];
            switch (what) {
                case 0: return Value(iso(t));
                case 1: snprintf(b, sizeof b, "%s %s %02u %04lld %02u:%02u:%02u GMT+0000 (Coordinated Universal Time)", days[p.wd], mons[p.mo - 1], p.d, p.y, p.h, p.mi, p.s); break;
                case 2: snprintf(b, sizeof b, "%s %s %02u %04lld", days[p.wd], mons[p.mo - 1], p.d, p.y); break;
                case 3: snprintf(b, sizeof b, "%02u:%02u:%02u GMT+0000 (Coordinated Universal Time)", p.h, p.mi, p.s); break;
                case 4: snprintf(b, sizeof b, "%u/%u/%lld, %u:%02u:%02u %s", p.mo, p.d, p.y, p.h % 12 ? p.h % 12 : 12, p.mi, p.s, p.h < 12 ? "AM" : "PM"); break;
                case 5: snprintf(b, sizeof b, "%u/%u/%lld", p.mo, p.d, p.y); break;
                case 6: snprintf(b, sizeof b, "%u:%02u:%02u %s", p.h % 12 ? p.h % 12 : 12, p.mi, p.s, p.h < 12 ? "AM" : "PM"); break;
                case 7: snprintf(b, sizeof b, "%s, %02u %s %04lld %02u:%02u:%02u GMT", days[p.wd], p.d, mons[p.mo - 1], p.y, p.h, p.mi, p.s); break;
            }
            return Value(std::string(b));
        });
    };
    dstr("toISOString", 0);
    dstr("toJSON", 0);
    dstr("toString", 1);
    dstr("toDateString", 2);
    dstr("toTimeString", 3);
    dstr("toLocaleString", 4);
    dstr("toLocaleDateString", 5);
    dstr("toLocaleTimeString", 6);
    dstr("toUTCString", 7);
    dstr("toGMTString", 7);

    // ----- RegExp -----
    Obj *RegExp = ctor("RegExp", regexp_proto, 2, [](Engine &E, Value, std::vector<Value> &a) -> Value {
        std::string src, flags = a.size() > 1 && !a[1].undef() ? E.to_string(a[1]) : "";
        if (!a.empty() && a[0].obj() && a[0].o->kind == Kind::RegExp) {
            src = a[0].o->x().re->source;
            if (a.size() < 2 || a[1].undef()) flags = a[0].o->x().re->flags;
        } else src = a.empty() || a[0].undef() ? "(?:)" : E.to_string(a[0]);
        std::string err;
        auto re = compile_regex(src, flags, &err);
        if (!re) E.throw_error("SyntaxError", "Invalid regular expression: /" + src + "/: " + err);
        Obj *o = E.make(Kind::RegExp, E.regexp_proto);
        o->x().re = re;
        return Value(o);
    });
    // legacy RegExp.$1 … $9 and lastMatch: the groups of the last successful exec (old libraries read them)
    for (int k = 1; k <= 9; k++) define(RegExp, "$" + std::to_string(k), Value(std::string()));
    define(RegExp, "lastMatch", Value(std::string()));
    define(RegExp, "input", Value(std::string()));
    auto re_of = [](Engine &E, const Value &s) -> Obj * {
        if (!s.obj() || s.o->kind != Kind::RegExp) E.throw_error("TypeError", "not a RegExp");
        return s.o;
    };
    fn(regexp_proto, "exec", 1, [re_of, RegExp](Engine &E, Value s, std::vector<Value> &a) -> Value {
        Obj *o = re_of(E, s);
        std::string x = E.to_string(arg(a, 0));
        const Regex &re = *o->x().re;
        size_t from = re.global || re.sticky ? byte_at(x, (size_t)std::max(0L, to_long(std::max(0.0, o->num)))) : 0;
        if (from > x.size()) {
            o->num = 0;
            return Value::null();
        }
        long budget = 1000000;
        std::vector<long> caps;
        if (!regex_exec(re, x, from, caps, &budget)) {
            if (re.global || re.sticky) o->num = 0;
            return Value::null();
        }
        std::vector<Value> items;
        for (size_t g = 0; g * 2 + 1 < caps.size(); g++)
            items.push_back(caps[g * 2] < 0 ? Value() : Value(x.substr((size_t)caps[g * 2], (size_t)(caps[g * 2 + 1] - caps[g * 2]))));
        Obj *m = E.make_array(items);
        E.define(m, "index", Value((double)index_of_byte(x, (size_t)caps[0])));
        E.define(m, "input", Value(x));
        bool named = false;
        for (auto &n : re.names) named |= !n.empty();
        if (named) {
            Obj *groups = E.make();
            for (size_t k = 0; k < re.names.size(); k++)
                if (!re.names[k].empty()) E.define(groups, re.names[k], items[k + 1]);
            E.define(m, "groups", Value(groups));
        } else E.define(m, "groups", Value());
        if (re.global || re.sticky) o->num = (double)index_of_byte(x, (size_t)caps[1]) + (caps[1] == caps[0] ? 1 : 0);
        for (size_t k = 1; k <= 9; k++)
            E.define(RegExp, "$" + std::to_string(k), k < items.size() && !items[k].undef() ? items[k] : Value(std::string()));
        E.define(RegExp, "lastMatch", items[0]);
        E.define(RegExp, "input", Value(x));
        return Value(m);
    });
    fn(regexp_proto, "test", 1, [](Engine &E, Value s, std::vector<Value> &a) -> Value {
        return Value(!E.call(E.get(s, "exec"), s, a).nullish());
    });
    fn(regexp_proto, "toString", 0, [re_of](Engine &E, Value s, std::vector<Value> &) -> Value {
        Obj *o = re_of(E, s);
        return Value("/" + o->x().re->source + "/" + o->x().re->flags);
    });
    {
        Obj *acc;
        auto re_prop = [&](const char *name, std::function<Value(Obj *)> f) {
            acc = make(Kind::Accessor, nullptr);
            acc->x().getter = make_function(name, [f](Engine &E, Value s, std::vector<Value> &) -> Value {
                if (!s.obj() || s.o->kind != Kind::RegExp) return Value();
                return f(s.o);
            });
            define(regexp_proto, name, Value(acc));
        };
        re_prop("source", [](Obj *o) { return Value(o->x().re->source); });
        re_prop("flags", [](Obj *o) { return Value(o->x().re->flags); });
        re_prop("global", [](Obj *o) { return Value(o->x().re->global); });
        re_prop("ignoreCase", [](Obj *o) { return Value(o->x().re->icase); });
        re_prop("multiline", [](Obj *o) { return Value(o->x().re->multiline); });
        re_prop("sticky", [](Obj *o) { return Value(o->x().re->sticky); });
        acc = make(Kind::Accessor, nullptr);
        acc->x().getter = make_function("lastIndex", [](Engine &, Value s, std::vector<Value> &) -> Value { return s.obj() ? Value(s.o->num) : Value(); });
        acc->x().setter = make_function("lastIndex", [](Engine &E, Value s, std::vector<Value> &a) -> Value {
            if (s.obj()) s.o->num = arg_num(E, a, 0, 0);
            return Value();
        });
        define(regexp_proto, "lastIndex", Value(acc));
    }

    // ----- Map and Set (keys compared like ===, NaN equal to itself) -----
    auto same_key = [](Engine &E, const Value &a, const Value &b) {
        if (a.t == Value::Num && b.t == Value::Num && std::isnan(a.n) && std::isnan(b.n)) return true;
        return E.strict_equal(a, b);
    };
    Obj *MapC = ctor("Map", map_proto, 0, [](Engine &E, Value, std::vector<Value> &a) -> Value {
        Obj *m = E.make(Kind::Map, E.map_proto);
        if (!a.empty() && a[0].obj()) {
            Value set = E.get(Value(m), "set");
            std::vector<Value> items = a[0].o->kind == Kind::Map ? std::vector<Value>() : a[0].o->arr;
            if (a[0].o->kind == Kind::Map) m->arr = a[0].o->arr;
            for (auto &e : items) E.call(set, Value(m), {E.get(e, "0"), E.get(e, "1")});
        }
        return Value(m);
    });
    (void)MapC;
    auto map_of = [](Engine &E, const Value &s, Kind k) -> Obj * {
        if (!s.obj() || s.o->kind != k) E.throw_error("TypeError", "incompatible receiver");
        return s.o;
    };
    fn(map_proto, "get", 1, [map_of, same_key](Engine &E, Value s, std::vector<Value> &a) -> Value {
        Obj *m = map_of(E, s, Kind::Map);
        for (size_t i = 0; i + 1 < m->arr.size(); i += 2)
            if (same_key(E, m->arr[i], arg(a, 0))) return m->arr[i + 1];
        return Value();
    });
    fn(map_proto, "set", 2, [map_of, same_key](Engine &E, Value s, std::vector<Value> &a) -> Value {
        Obj *m = map_of(E, s, Kind::Map);
        for (size_t i = 0; i + 1 < m->arr.size(); i += 2)
            if (same_key(E, m->arr[i], arg(a, 0))) {
                m->arr[i + 1] = arg(a, 1);
                return s;
            }
        m->arr.push_back(arg(a, 0));
        m->arr.push_back(arg(a, 1));
        E.account(48);
        return s;
    });
    fn(map_proto, "has", 1, [map_of, same_key](Engine &E, Value s, std::vector<Value> &a) -> Value {
        Obj *m = map_of(E, s, Kind::Map);
        for (size_t i = 0; i + 1 < m->arr.size(); i += 2)
            if (same_key(E, m->arr[i], arg(a, 0))) return Value(true);
        return Value(false);
    });
    fn(map_proto, "delete", 1, [map_of, same_key](Engine &E, Value s, std::vector<Value> &a) -> Value {
        Obj *m = map_of(E, s, Kind::Map);
        for (size_t i = 0; i + 1 < m->arr.size(); i += 2)
            if (same_key(E, m->arr[i], arg(a, 0))) {
                m->arr.erase(m->arr.begin() + (long)i, m->arr.begin() + (long)i + 2);
                return Value(true);
            }
        return Value(false);
    });
    fn(map_proto, "clear", 0, [map_of](Engine &E, Value s, std::vector<Value> &) -> Value {
        map_of(E, s, Kind::Map)->arr.clear();
        return Value();
    });
    fn(map_proto, "forEach", 1, [map_of](Engine &E, Value s, std::vector<Value> &a) -> Value {
        Obj *m = map_of(E, s, Kind::Map);
        std::vector<Value> items = m->arr;
        for (size_t i = 0; i + 1 < items.size(); i += 2) E.call(arg(a, 0), arg(a, 1), {items[i + 1], items[i], s});
        return Value();
    });
    auto map_list = [map_of](int what) {
        return [=](Engine &E, Value s, std::vector<Value> &) -> Value {
            Obj *m = map_of(E, s, Kind::Map);
            std::vector<Value> r;
            for (size_t i = 0; i + 1 < m->arr.size(); i += 2) r.push_back(what == 0 ? m->arr[i] : what == 1 ? m->arr[i + 1] : Value(E.make_array({m->arr[i], m->arr[i + 1]})));
            Obj *it = E.make_array(r);
            it->proto = E.list_iter_proto;
            return Value(it);
        };
    };
    fn(map_proto, "keys", 0, map_list(0));
    fn(map_proto, "values", 0, map_list(1));
    fn(map_proto, "entries", 0, map_list(2));
    fn(map_proto, SYM_MARK "iterator", 0, map_list(2));
    ctor("Set", set_proto, 0, [same_key](Engine &E, Value, std::vector<Value> &a) -> Value {
        Obj *st = E.make(Kind::Set, E.set_proto);
        if (!a.empty() && !a[0].nullish()) {
            std::vector<Value> items;
            if (a[0].t == Value::Str) {
                const std::string &s = a[0].str();
                for (size_t i = 0; i < s.size();) {
                    size_t b = i;
                    next_utf8(s, i);
                    items.push_back(Value(s.substr(b, i - b)));
                }
            } else if (a[0].obj()) items = a[0].o->arr;
            for (auto &v : items) {
                bool dup = false;
                for (auto &x : st->arr) dup |= same_key(E, x, v);
                if (!dup) st->arr.push_back(v);
            }
        }
        return Value(st);
    });
    fn(set_proto, "add", 1, [map_of, same_key](Engine &E, Value s, std::vector<Value> &a) -> Value {
        Obj *st = map_of(E, s, Kind::Set);
        for (auto &x : st->arr)
            if (same_key(E, x, arg(a, 0))) return s;
        st->arr.push_back(arg(a, 0));
        E.account(24);
        return s;
    });
    fn(set_proto, "has", 1, [map_of, same_key](Engine &E, Value s, std::vector<Value> &a) -> Value {
        Obj *st = map_of(E, s, Kind::Set);
        for (auto &x : st->arr)
            if (same_key(E, x, arg(a, 0))) return Value(true);
        return Value(false);
    });
    fn(set_proto, "delete", 1, [map_of, same_key](Engine &E, Value s, std::vector<Value> &a) -> Value {
        Obj *st = map_of(E, s, Kind::Set);
        for (size_t i = 0; i < st->arr.size(); i++)
            if (same_key(E, st->arr[i], arg(a, 0))) {
                st->arr.erase(st->arr.begin() + (long)i);
                return Value(true);
            }
        return Value(false);
    });
    fn(set_proto, "clear", 0, [map_of](Engine &E, Value s, std::vector<Value> &) -> Value {
        map_of(E, s, Kind::Set)->arr.clear();
        return Value();
    });
    fn(set_proto, "forEach", 1, [map_of](Engine &E, Value s, std::vector<Value> &a) -> Value {
        std::vector<Value> items = map_of(E, s, Kind::Set)->arr;
        for (auto &v : items) E.call(arg(a, 0), arg(a, 1), {v, v, s});
        return Value();
    });
    auto set_list = [map_of](bool pairs) {
        return [=](Engine &E, Value s, std::vector<Value> &) -> Value {
            std::vector<Value> r;
            for (auto &v : map_of(E, s, Kind::Set)->arr) r.push_back(pairs ? Value(E.make_array({v, v})) : v);
            Obj *it = E.make_array(r);
            it->proto = E.list_iter_proto;
            return Value(it);
        };
    };
    fn(set_proto, "values", 0, set_list(false));
    fn(set_proto, "keys", 0, set_list(false));
    fn(set_proto, "entries", 0, set_list(true));
    fn(set_proto, SYM_MARK "iterator", 0, set_list(false));
    // WeakMap and WeakSet behave like Map and Set here
    define(global, "WeakMap", get(Value(global), "Map"));
    define(global, "WeakSet", get(Value(global), "Set"));

    // ----- Symbol (only what pages test for) -----
    Obj *Sym = make_function("Symbol", [](Engine &E, Value, std::vector<Value> &a) -> Value {
        static long n = 0;
        return Value(SYM_MARK "symbol:" + (a.empty() ? std::string() : E.to_string(a[0])) + ":" + std::to_string(++n));
    });
    define(global, "Symbol", Value(Sym));
    {  // symbols are strings that start with SYM_MARK here: their prototype only for what pages test ("x in Symbol.prototype")
        Obj *sp = make();
        symbol_proto = sp;
        define(Sym, "prototype", Value(sp));
        define(sp, "constructor", Value(Sym));
        define(sp, SYM_MARK "toStringTag", Value("Symbol"));
        fn(sp, "toString", 0, [](Engine &E, Value s, std::vector<Value> &) -> Value { return Value("Symbol(" + (is_symbol(s) ? symbol_description(s.str()) : E.to_string(s)) + ")"); });
        fn(sp, "valueOf", 0, [](Engine &, Value s, std::vector<Value> &) -> Value { return s; });
        fn(Sym, "keyFor", 1, [](Engine &, Value, std::vector<Value> &a) -> Value {
            if (!a.empty() && is_symbol(a[0]) && a[0].str().compare(0, 14, SYM_MARK "symbol.for:") == 0) return Value(a[0].str().substr(14));
            return Value();
        });
    }
    define(Sym, "iterator", Value(SYM_MARK "iterator"));
    define(Sym, "asyncIterator", Value(SYM_MARK "asyncIterator"));
    define(Sym, "toStringTag", Value(SYM_MARK "toStringTag"));
    define(Sym, "hasInstance", Value(SYM_MARK "hasInstance"));
    for (const char *w : {"toPrimitive", "species", "match", "matchAll", "replace", "search", "split", "unscopables", "isConcatSpreadable"})
        define(Sym, w, Value(std::string(SYM_MARK) + w));
    fn(Sym, "for", 1, [](Engine &E, Value, std::vector<Value> &a) { return Value(SYM_MARK "symbol.for:" + E.to_string(arg(a, 0))); });

    // ----- Promise: callbacks run as timers of 0 ms, after the current script -----
    Obj *promise_proto = make();
    auto settle = std::make_shared<std::function<void(Engine &, Obj *, bool, const Value &)>>();
    auto run_callbacks = std::make_shared<std::function<void(Engine &, Obj *)>>();
    *run_callbacks = [](Engine &E, Obj *p) {
        // props: __state (0 pending, 1 fulfilled, 2 rejected), __value, __cbs (array of [onFul, onRej, child])
        Value cbs = p->props["__cbs"];
        if (!cbs.obj() || cbs.o->arr.empty()) return;
        std::vector<Value> list = cbs.o->arr;
        cbs.o->arr.clear();
        Value state = p->props["__state"], value = p->props["__value"];
        for (auto &c : list) {
            Timer t;
            t.id = E.next_timer++;
            t.at = E.now();
            t.every = 0;
            t.fn = c;
            t.args = {state, value};
            E.timers.push_back(t);
        }
    };
    *settle = [run_callbacks, settle](Engine &E, Obj *p, bool ok, const Value &v) {
        if (E.to_number(p->props["__state"]) != 0) return;
        // a promise resolved with another promise follows it
        if (ok && v.obj() && v.o != p) {
            Value then = E.get(v, "then");
            if (E.callable(then)) {
                Obj *res = E.make_function("", [p, settle](Engine &E2, Value, std::vector<Value> &a) {
                    (*settle)(E2, p, true, arg(a, 0));
                    return Value();
                });
                Obj *rej = E.make_function("", [p, settle](Engine &E2, Value, std::vector<Value> &a) {
                    (*settle)(E2, p, false, arg(a, 0));
                    return Value();
                });
                res->x().keep.push_back(Value(p));
                rej->x().keep.push_back(Value(p));
                try {
                    E.call(then, v, {Value(res), Value(rej)});
                } catch (Thrown &t) {
                    (*settle)(E, p, false, t.v);
                }
                return;
            }
        }
        p->props["__state"] = Value(ok ? 1.0 : 2.0);
        p->props["__value"] = v;
        (*run_callbacks)(E, p);
    };
    auto new_promise = [promise_proto](Engine &E) {
        Obj *p = E.make(Kind::Plain, promise_proto);
        p->props["__state"] = Value(0.0);
        p->props["__value"] = Value();
        p->props["__cbs"] = Value(E.make_array());
        return p;
    };
    Obj *PromiseC = ctor("Promise", promise_proto, 1, [new_promise, settle](Engine &E, Value, std::vector<Value> &a) -> Value {
        Obj *p = new_promise(E);
        Obj *res = E.make_function("resolve", [p, settle](Engine &E2, Value, std::vector<Value> &x) {
            (*settle)(E2, p, true, arg(x, 0));
            return Value();
        });
        Obj *rej = E.make_function("reject", [p, settle](Engine &E2, Value, std::vector<Value> &x) {
            (*settle)(E2, p, false, arg(x, 0));
            return Value();
        });
        res->x().keep.push_back(Value(p));
        rej->x().keep.push_back(Value(p));
        if (a.empty() || !E.callable(a[0])) E.throw_error("TypeError", "Promise resolver is not a function");
        try {
            E.call(a[0], Value(), {Value(res), Value(rej)});
        } catch (Thrown &t) {
            (*settle)(E, p, false, t.v);
        }
        return Value(p);
    });
    fn(promise_proto, "then", 2, [new_promise, settle, run_callbacks](Engine &E, Value s, std::vector<Value> &a) -> Value {
        if (!s.obj()) E.throw_error("TypeError", "not a promise");
        Obj *child = new_promise(E);
        Value on_ok = arg(a, 0), on_err = arg(a, 1);
        Obj *cb = E.make_function("", [child, on_ok, on_err, settle](Engine &E2, Value, std::vector<Value> &x) -> Value {
            bool ok = E2.to_number(arg(x, 0)) == 1;
            Value v = arg(x, 1), h = ok ? on_ok : on_err;
            if (!E2.callable(h)) {
                (*settle)(E2, child, ok, v);
                return Value();
            }
            try {
                (*settle)(E2, child, true, E2.call(h, Value(), {v}));
            } catch (Thrown &t) {
                (*settle)(E2, child, false, t.v);
            }
            return Value();
        });
        cb->x().keep = {Value(child), on_ok, on_err};
        Value cbs = s.o->props["__cbs"];
        if (cbs.obj()) cbs.o->arr.push_back(Value(cb));
        if (E.to_number(s.o->props["__state"]) != 0) (*run_callbacks)(E, s.o);
        return Value(child);
    });
    fn(promise_proto, "catch", 1, [](Engine &E, Value s, std::vector<Value> &a) -> Value { return E.call(E.get(s, "then"), s, {Value(), arg(a, 0)}); });
    fn(promise_proto, "finally", 1, [](Engine &E, Value s, std::vector<Value> &a) -> Value {
        Value f = arg(a, 0);
        Obj *both = E.make_function("", [f](Engine &E2, Value, std::vector<Value> &x) -> Value {
            if (E2.callable(f)) E2.call(f, Value(), {});
            return arg(x, 0);
        });
        both->x().keep.push_back(f);
        return E.call(E.get(s, "then"), s, {Value(both), Value(both)});
    });
    fn(PromiseC, "resolve", 1, [new_promise, settle](Engine &E, Value, std::vector<Value> &a) -> Value {
        Obj *p = new_promise(E);
        (*settle)(E, p, true, arg(a, 0));
        return Value(p);
    });
    fn(PromiseC, "reject", 1, [new_promise, settle](Engine &E, Value, std::vector<Value> &a) -> Value {
        Obj *p = new_promise(E);
        (*settle)(E, p, false, arg(a, 0));
        return Value(p);
    });
    // all, allSettled, race and any. What the callbacks need (the promise, the results) goes in their keep: the
    // garbage collector does not look inside C++ closures
    auto combine = [new_promise, settle](int mode) {  // 0 all, 1 allSettled, 2 race, 3 any
        return [=](Engine &E, Value, std::vector<Value> &a) -> Value {
            Obj *p = new_promise(E);
            std::vector<Value> items;
            if (!a.empty() && a[0].obj()) {
                if (a[0].o->kind == Kind::Array || a[0].o->kind == Kind::Set) items = a[0].o->arr;
                else items = E.get(E.get(Value(E.global), "Array"), "from").obj() ? E.call(E.get(E.get(Value(E.global), "Array"), "from"), Value(), {a[0]}).o->arr : items;
            }
            Obj *results = E.make_array();
            results->arr.resize(items.size());
            auto left = std::make_shared<size_t>(items.size());
            auto finish = [=](Engine &E2) {  // every one settled
                if (mode == 3) {
                    Value err = E2.make_error("AggregateError", "All promises were rejected");
                    E2.define(err.o, "errors", Value(results));
                    (*settle)(E2, p, false, err);
                } else (*settle)(E2, p, true, Value(results));
            };
            if (items.empty()) {
                if (mode != 2) finish(E);
                return Value(p);
            }
            for (size_t i = 0; i < items.size(); i++) {
                Value pr = items[i];
                if (!(pr.obj() && E.callable(E.get(pr, "then")))) {  // a plain value: a promise resolved with it
                    Obj *q = new_promise(E);
                    (*settle)(E, q, true, pr);
                    pr = Value(q);
                }
                Obj *ok = E.make_function("", [=](Engine &E2, Value, std::vector<Value> &x) {
                    Value v = arg(x, 0);
                    if (mode == 2 || mode == 3) {
                        (*settle)(E2, p, true, v);
                        return Value();
                    }
                    if (mode == 1) {
                        Obj *r = E2.make();
                        E2.define(r, "status", Value("fulfilled"));
                        E2.define(r, "value", v);
                        v = Value(r);
                    }
                    results->arr[i] = v;
                    if (--*left == 0) finish(E2);
                    return Value();
                });
                Obj *bad = E.make_function("", [=](Engine &E2, Value, std::vector<Value> &x) {
                    Value v = arg(x, 0);
                    if (mode == 0 || mode == 2) {
                        (*settle)(E2, p, false, v);
                        return Value();
                    }
                    if (mode == 1) {
                        Obj *r = E2.make();
                        E2.define(r, "status", Value("rejected"));
                        E2.define(r, "reason", v);
                        v = Value(r);
                    }
                    results->arr[i] = v;
                    if (--*left == 0) finish(E2);
                    return Value();
                });
                ok->x().keep = {Value(p), Value(results)};
                bad->x().keep = {Value(p), Value(results)};
                E.call(E.get(pr, "then"), pr, {Value(ok), Value(bad)});
            }
            return Value(p);
        };
    };
    fn(PromiseC, "all", 1, combine(0));
    fn(PromiseC, "allSettled", 1, combine(1));
    fn(PromiseC, "race", 1, combine(2));
    fn(PromiseC, "any", 1, combine(3));
    fn(global, "queueMicrotask", 1, [](Engine &E, Value, std::vector<Value> &a) -> Value {
        Timer t;
        t.id = E.next_timer++;
        t.at = E.now();
        t.every = 0;
        t.fn = arg(a, 0);
        E.timers.push_back(t);
        return Value();
    });

    // ----- console -----
    Obj *console = make();
    define(global, "console", Value(console));
    for (const char *name : {"log", "info", "warn", "error", "debug", "trace"}) {
        fn(console, name, 0, [](Engine &E, Value, std::vector<Value> &a) -> Value {
            std::string line;
            for (size_t i = 0; i < a.size(); i++) {
                if (i) line += ' ';
                if (a[i].obj() && a[i].o->kind != Kind::Function && a[i].o->kind != Kind::Error && a[i].o->kind != Kind::Dom) {
                    try {
                        line += E.json(a[i]);
                    } catch (Thrown &) {
                        line += "[object]";
                    }
                } else line += E.to_string(a[i]);
            }
            if (E.page.log) E.page.log(line.size() > 2000 ? line.substr(0, 2000) : line);
            return Value();
        });
    }
    for (const char *name : {"group", "groupEnd", "groupCollapsed", "time", "timeEnd", "assert", "table", "count", "dir"})
        fn(console, name, 0, [](Engine &, Value, std::vector<Value> &) { return Value(); });

    setup_binary(*this);  // ArrayBuffer, typed arrays, DataView, TextEncoder/TextDecoder, crypto

    (void)self_obj;
}

}  // namespace js
}  // namespace web
