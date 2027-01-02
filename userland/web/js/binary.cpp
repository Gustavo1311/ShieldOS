// Véu: bytes for scripts. ArrayBuffer, the typed arrays (Int8Array ... Float64Array), DataView, TextEncoder and
// TextDecoder (UTF-8) and crypto.getRandomValues. The bytes of a buffer are shared by every view made on it.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#if defined(__BIONIC__) || defined(__APPLE__)
#include <stdlib.h>
#define VEU_ARC4 1
#elif defined(__GLIBC__) && defined(__GLIBC_PREREQ)
#if __GLIBC_PREREQ(2, 36)
#define VEU_ARC4 1
#endif
#endif

#include "js.h"

namespace web {
namespace js {

namespace {

const char *const TYPED_NAMES[] = {"", "Int8Array", "Uint8Array", "Uint8ClampedArray", "Int16Array", "Uint16Array",
                                   "Int32Array", "Uint32Array", "Float32Array", "Float64Array"};
const uint32_t TYPED_SIZE[] = {1, 1, 1, 1, 2, 2, 4, 4, 4, 8};
const uint32_t MAX_BYTES = 256u << 20;  // one buffer: enough for any page, not enough to take the phone's memory

Value arg(std::vector<Value> &a, size_t i) { return i < a.size() ? a[i] : Value(); }

void random_bytes(uint8_t *p, size_t n) {
#ifdef VEU_ARC4
    arc4random_buf(p, n);
#else
    FILE *f = fopen("/dev/urandom", "rb");
    size_t got = f ? fread(p, 1, n, f) : 0;
    if (f) fclose(f);
    if (got != n) abort();  // no randomness: better to stop than to give predictable "random" bytes
#endif
}

bool index_of(const std::string &k, size_t &i) {
    if (k.empty() || k.size() > 10) return false;
    for (char c : k)
        if (c < '0' || c > '9') return false;
    if (k.size() > 1 && k[0] == '0') return false;
    i = (size_t)strtoul(k.c_str(), nullptr, 10);
    return true;
}

// ToIntegerOrInfinity, then a relative index of a list of n (negative counts from the end), clamped to 0..n
long rel(Engine &E, const Value &v, long n, long dflt) {
    if (v.undef()) return dflt;
    double d = E.to_number(v);
    if (std::isnan(d)) return 0;
    d = std::trunc(d);
    if (d < 0) d = std::max(0.0, n + d);
    return (long)std::min(d, (double)n);
}

}  // namespace

double typed_read(const Obj *o, size_t i) {
    const uint8_t *p = o->xr().bytes->data() + o->offset + i * TYPED_SIZE[o->elem];
    switch (o->elem) {
        case T_I8: return (double)(int8_t)*p;
        case T_U8:
        case T_U8C: return (double)*p;
        case T_I16: { int16_t x; memcpy(&x, p, 2); return x; }
        case T_U16: { uint16_t x; memcpy(&x, p, 2); return x; }
        case T_I32: { int32_t x; memcpy(&x, p, 4); return x; }
        case T_U32: { uint32_t x; memcpy(&x, p, 4); return x; }
        case T_F32: { float x; memcpy(&x, p, 4); return x; }
        case T_F64: { double x; memcpy(&x, p, 8); return x; }
        default: return 0;
    }
}

void typed_write(Obj *o, size_t i, double d) {
    uint8_t *p = o->x().bytes->data() + o->offset + i * TYPED_SIZE[o->elem];
    uint32_t u = to_u32(d);
    switch (o->elem) {
        case T_I8:
        case T_U8: *p = (uint8_t)u; break;
        case T_U8C: {  // clamped, rounded half to even
            double c = std::isnan(d) ? 0 : std::min(255.0, std::max(0.0, d));
            *p = (uint8_t)std::nearbyint(c);
            break;
        }
        case T_I16:
        case T_U16: { uint16_t x = (uint16_t)u; memcpy(p, &x, 2); break; }
        case T_I32:
        case T_U32: memcpy(p, &u, 4); break;
        case T_F32: { float x = (float)d; memcpy(p, &x, 4); break; }
        case T_F64: memcpy(p, &d, 8); break;
        default: break;
    }
}

static Obj *make_buffer(Engine &E, size_t n) {
    if (n > MAX_BYTES) E.throw_error("RangeError", "Array buffer allocation failed");
    Obj *b = E.make(Kind::Buffer, E.buffer_proto);
    b->x().bytes = std::make_shared<std::vector<uint8_t>>(n);
    b->length = (uint32_t)n;
    E.account(n);
    return b;
}

static Obj *make_view(Engine &E, uint8_t kind, Obj *buffer, uint32_t offset, uint32_t length) {
    Obj *t = E.make(Kind::Typed, E.typed_protos[kind]);
    t->elem = kind;
    t->x().bytes = buffer->x().bytes;
    t->offset = offset;
    t->length = length;
    t->props["__buffer"] = Value(buffer);  // not in "order": not one of its keys
    return t;
}

// a new typed array of n items (zeros)
Obj *make_typed(Engine &E, uint8_t kind, size_t n) {
    if (n > MAX_BYTES / TYPED_SIZE[kind]) E.throw_error("RangeError", "Invalid typed array length");
    return make_view(E, kind, make_buffer(E, n * TYPED_SIZE[kind]), 0, (uint32_t)n);
}

static Obj *typed_of(Engine &E, const Value &s) {
    if (!s.obj() || s.o->kind != Kind::Typed) E.throw_error("TypeError", "this is not a typed array");
    return s.o;
}

// the bytes a script handed over (an ArrayBuffer, a typed array or a DataView)
static bool bytes_of(const Value &v, const uint8_t *&p, size_t &n) {
    if (!v.obj() || !v.o->xr().bytes) return false;
    Obj *o = v.o;
    p = o->x().bytes->data() + o->offset;
    n = o->kind == Kind::Typed ? (size_t)o->length * TYPED_SIZE[o->elem] : o->length;
    return true;
}

// ----- the hooks of Engine::get, set, has and keys -----

bool binary_get(Engine &E, Obj *o, const std::string &key, Value &out) {
    (void)E;
    if (o->kind == Kind::Typed) {
        size_t i;
        if (index_of(key, i)) {
            out = i < o->length ? Value(typed_read(o, i)) : Value();
            return true;
        }
        if (key == "length") out = Value((double)o->length);
        else if (key == "byteLength") out = Value((double)o->length * TYPED_SIZE[o->elem]);
        else if (key == "byteOffset") out = Value((double)o->offset);
        else if (key == "buffer") out = o->props["__buffer"];
        else return false;
        return true;
    }
    if (key == "byteLength") {
        out = Value((double)o->length);
        return true;
    }
    if (o->kind == Kind::DataView) {
        if (key == "byteOffset") out = Value((double)o->offset);
        else if (key == "buffer") out = o->props["__buffer"];
        else return false;
        return true;
    }
    return false;
}

bool binary_set(Engine &E, Obj *o, const std::string &key, const Value &v) {
    size_t i;
    if (o->kind != Kind::Typed || !index_of(key, i)) return false;
    double d = E.to_number(v);
    if (i < o->length) typed_write(o, i, d);
    return true;  // out of range: dropped, as in browsers
}

std::vector<Value> typed_items(const Obj *o) {
    std::vector<Value> v;
    v.reserve(o->length);
    for (size_t i = 0; i < o->length; i++) v.push_back(Value(typed_read(o, i)));
    return v;
}

// ----- the constructors and their prototypes -----

void setup_binary(Engine &E) {
    auto fn = [&E](Obj *target, const std::string &name, int len, Native f) {
        Obj *o = E.make_function(name, std::move(f), len);
        E.define(target, name, Value(o));
        return o;
    };

    // ArrayBuffer
    E.buffer_proto = E.make(Kind::Plain, E.object_proto);
    Obj *BufC = E.make_function("ArrayBuffer", [](Engine &E2, Value, std::vector<Value> &a) -> Value {
        double n = E2.to_number(arg(a, 0));
        if (std::isnan(n)) n = 0;
        if (n < 0) E2.throw_error("RangeError", "Invalid array buffer length");
        return Value(make_buffer(E2, (size_t)n));
    }, 1);
    E.define(BufC, "prototype", Value(E.buffer_proto));
    E.define(E.buffer_proto, "constructor", Value(BufC));
    E.define(E.global, "ArrayBuffer", Value(BufC));
    fn(BufC, "isView", 1, [](Engine &, Value, std::vector<Value> &a) -> Value {
        Value v = arg(a, 0);
        return Value(v.obj() && (v.o->kind == Kind::Typed || v.o->kind == Kind::DataView));
    });
    fn(E.buffer_proto, "slice", 2, [](Engine &E2, Value s, std::vector<Value> &a) -> Value {
        if (!s.obj() || s.o->kind != Kind::Buffer) E2.throw_error("TypeError", "this is not an ArrayBuffer");
        long n = s.o->length, b = rel(E2, arg(a, 0), n, 0), e = rel(E2, arg(a, 1), n, n);
        Obj *r = make_buffer(E2, (size_t)std::max(0L, e - b));
        if (e > b) memcpy(r->x().bytes->data(), s.o->x().bytes->data() + b, (size_t)(e - b));
        return Value(r);
    });
    E.define(E.buffer_proto, SYM_MARK "toStringTag", Value("ArrayBuffer"));

    // %TypedArray%.prototype: what every typed array has
    Obj *base = E.make(Kind::Plain, E.object_proto);
    fn(base, "set", 1, [](Engine &E2, Value s, std::vector<Value> &a) -> Value {
        Obj *t = typed_of(E2, s);
        long at = (long)E2.to_number(arg(a, 1));
        if (at < 0) E2.throw_error("RangeError", "offset is out of bounds");
        Value src = arg(a, 0);
        std::vector<double> items;
        if (src.obj() && src.o->kind == Kind::Typed) {
            for (size_t i = 0; i < src.o->length; i++) items.push_back(typed_read(src.o, i));
        } else if (src.obj()) {
            long n = (long)E2.to_number(E2.get(src, "length"));
            for (long i = 0; i < n && i < (long)MAX_BYTES; i++) items.push_back(E2.to_number(E2.get(src, std::to_string(i))));
        }
        if ((size_t)at + items.size() > t->length) E2.throw_error("RangeError", "offset is out of bounds");
        for (size_t i = 0; i < items.size(); i++) typed_write(t, (size_t)at + i, items[i]);
        return Value();
    });
    fn(base, "subarray", 2, [](Engine &E2, Value s, std::vector<Value> &a) -> Value {
        Obj *t = typed_of(E2, s);
        long n = t->length, b = rel(E2, arg(a, 0), n, 0), e = rel(E2, arg(a, 1), n, n);
        Obj *buf = t->props["__buffer"].o;
        return Value(make_view(E2, t->elem, buf, t->offset + (uint32_t)b * TYPED_SIZE[t->elem], (uint32_t)std::max(0L, e - b)));
    });
    fn(base, "slice", 2, [](Engine &E2, Value s, std::vector<Value> &a) -> Value {
        Obj *t = typed_of(E2, s);
        long n = t->length, b = rel(E2, arg(a, 0), n, 0), e = rel(E2, arg(a, 1), n, n);
        Obj *r = make_typed(E2, t->elem, (size_t)std::max(0L, e - b));
        if (e > b) memcpy(r->x().bytes->data(), t->x().bytes->data() + t->offset + (size_t)b * TYPED_SIZE[t->elem], (size_t)(e - b) * TYPED_SIZE[t->elem]);
        return Value(r);
    });
    fn(base, "fill", 1, [](Engine &E2, Value s, std::vector<Value> &a) -> Value {
        Obj *t = typed_of(E2, s);
        double v = E2.to_number(arg(a, 0));
        long n = t->length, b = rel(E2, arg(a, 1), n, 0), e = rel(E2, arg(a, 2), n, n);
        for (long i = b; i < e; i++) typed_write(t, (size_t)i, v);
        return s;
    });
    fn(base, "reverse", 0, [](Engine &E2, Value s, std::vector<Value> &) -> Value {
        Obj *t = typed_of(E2, s);
        for (size_t i = 0, j = t->length ? t->length - 1 : 0; i < j; i++, j--) {
            double x = typed_read(t, i);
            typed_write(t, i, typed_read(t, j));
            typed_write(t, j, x);
        }
        return s;
    });
    fn(base, "copyWithin", 2, [](Engine &E2, Value s, std::vector<Value> &a) -> Value {
        Obj *t = typed_of(E2, s);
        long n = t->length, to = rel(E2, arg(a, 0), n, 0), b = rel(E2, arg(a, 1), n, 0), e = rel(E2, arg(a, 2), n, n);
        long count = std::min(e - b, n - to);
        if (count > 0) {
            uint32_t z = TYPED_SIZE[t->elem];
            uint8_t *p = t->x().bytes->data() + t->offset;
            memmove(p + (size_t)to * z, p + (size_t)b * z, (size_t)count * z);
        }
        return s;
    });
    fn(base, "sort", 1, [](Engine &E2, Value s, std::vector<Value> &a) -> Value {
        Obj *t = typed_of(E2, s);
        std::vector<double> v;
        for (size_t i = 0; i < t->length; i++) v.push_back(typed_read(t, i));
        Value cmp = arg(a, 0);
        if (E2.callable(cmp))
            std::stable_sort(v.begin(), v.end(), [&](double x, double y) { return E2.to_number(E2.call(cmp, Value(), {Value(x), Value(y)})) < 0; });
        else
            std::stable_sort(v.begin(), v.end(), [](double x, double y) { return std::isnan(y) ? !std::isnan(x) : x < y; });
        for (size_t i = 0; i < v.size(); i++) typed_write(t, i, v[i]);
        return s;
    });
    fn(base, "at", 1, [](Engine &E2, Value s, std::vector<Value> &a) -> Value {
        Obj *t = typed_of(E2, s);
        double d = std::trunc(E2.to_number(arg(a, 0)));
        if (std::isnan(d)) d = 0;
        if (d < 0) d += t->length;
        return d < 0 || d >= t->length ? Value() : Value(typed_read(t, (size_t)d));
    });
    fn(base, "join", 1, [](Engine &E2, Value s, std::vector<Value> &a) -> Value {
        Obj *t = typed_of(E2, s);
        std::string sep = arg(a, 0).undef() ? "," : E2.to_string(arg(a, 0)), out;
        for (size_t i = 0; i < t->length; i++) {
            if (i) out += sep;
            out += E2.to_string(Value(typed_read(t, i)));
        }
        return Value(out);
    });
    fn(base, "toString", 0, [](Engine &E2, Value s, std::vector<Value> &) -> Value { return E2.call(E2.get(s, "join"), s, {}); });
    for (const char *name : {"indexOf", "lastIndexOf", "includes"}) {
        std::string nm = name;
        fn(base, name, 1, [nm](Engine &E2, Value s, std::vector<Value> &a) -> Value {
            Obj *t = typed_of(E2, s);
            double want = E2.to_number(arg(a, 0));
            long n = t->length;
            if (nm == "lastIndexOf") {
                for (long i = n - 1; i >= 0; i--)
                    if (typed_read(t, (size_t)i) == want) return Value((double)i);
                return Value(-1.0);
            }
            for (long i = rel(E2, arg(a, 1), n, 0); i < n; i++) {
                double x = typed_read(t, (size_t)i);
                if (x == want || (nm == "includes" && std::isnan(x) && std::isnan(want))) return nm == "includes" ? Value(true) : Value((double)i);
            }
            return nm == "includes" ? Value(false) : Value(-1.0);
        });
    }
    // the ones with a callback: (value, index, the array)
    enum Each { FOR_EACH, MAP, FILTER, EVERY, SOME, FIND, FIND_INDEX, FIND_LAST, FIND_LAST_INDEX };
    const std::pair<const char *, Each> each[] = {{"forEach", FOR_EACH}, {"map", MAP}, {"filter", FILTER}, {"every", EVERY}, {"some", SOME},
                                                  {"find", FIND}, {"findIndex", FIND_INDEX}, {"findLast", FIND_LAST}, {"findLastIndex", FIND_LAST_INDEX}};
    for (auto &x : each) {
        Each kind = x.second;
        fn(base, x.first, 1, [kind](Engine &E2, Value s, std::vector<Value> &a) -> Value {
            Obj *t = typed_of(E2, s);
            Value f = arg(a, 0), self = arg(a, 1);
            if (!E2.callable(f)) E2.throw_error("TypeError", "callback is not a function");
            size_t n = t->length;
            Obj *out = kind == MAP ? make_typed(E2, t->elem, n) : nullptr;
            std::vector<double> kept;
            bool back = kind == FIND_LAST || kind == FIND_LAST_INDEX;
            for (size_t k = 0; k < n; k++) {
                size_t i = back ? n - 1 - k : k;
                if (i >= t->length) continue;
                double v = typed_read(t, i);
                Value r = E2.call(f, self, {Value(v), Value((double)i), s});
                switch (kind) {
                    case MAP: typed_write(out, i, E2.to_number(r)); break;
                    case FILTER:
                        if (E2.truthy(r)) kept.push_back(v);
                        break;
                    case EVERY:
                        if (!E2.truthy(r)) return Value(false);
                        break;
                    case SOME:
                        if (E2.truthy(r)) return Value(true);
                        break;
                    case FIND:
                    case FIND_LAST:
                        if (E2.truthy(r)) return Value(v);
                        break;
                    case FIND_INDEX:
                    case FIND_LAST_INDEX:
                        if (E2.truthy(r)) return Value((double)i);
                        break;
                    default: break;
                }
            }
            switch (kind) {
                case MAP: return Value(out);
                case FILTER: {
                    Obj *r = make_typed(E2, t->elem, kept.size());
                    for (size_t i = 0; i < kept.size(); i++) typed_write(r, i, kept[i]);
                    return Value(r);
                }
                case EVERY: return Value(true);
                case SOME: return Value(false);
                case FIND_INDEX:
                case FIND_LAST_INDEX: return Value(-1.0);
                default: return Value();
            }
        });
    }
    for (const char *name : {"reduce", "reduceRight"}) {
        bool right = std::string(name) == "reduceRight";
        fn(base, name, 1, [right](Engine &E2, Value s, std::vector<Value> &a) -> Value {
            Obj *t = typed_of(E2, s);
            Value f = arg(a, 0);
            if (!E2.callable(f)) E2.throw_error("TypeError", "callback is not a function");
            long n = t->length, k = 0;
            Value acc;
            if (a.size() > 1) acc = a[1];
            else {
                if (!n) E2.throw_error("TypeError", "Reduce of empty array with no initial value");
                acc = Value(typed_read(t, right ? (size_t)n - 1 : 0));
                k = 1;
            }
            for (; k < n; k++) {
                size_t i = right ? (size_t)(n - 1 - k) : (size_t)k;
                acc = E2.call(f, Value(), {acc, Value(typed_read(t, i)), Value((double)i), s});
            }
            return acc;
        });
    }
    // iterators: through an array of the items (what an array gives for values(), keys() and entries())
    for (const char *name : {"values", "keys", "entries", SYM_MARK "iterator"}) {
        std::string nm = name == std::string(SYM_MARK "iterator") ? "values" : name;
        fn(base, name, 0, [nm](Engine &E2, Value s, std::vector<Value> &) -> Value {
            Obj *t = typed_of(E2, s);
            Value arr(E2.make_array(typed_items(t)));
            return E2.call(E2.get(arr, nm), arr, {});
        });
    }

    // each typed array: its constructor, its prototype (over %TypedArray%.prototype), from(), of()
    for (uint8_t k = T_I8; k <= T_F64; k++) {
        Obj *proto = E.make(Kind::Plain, base);
        E.typed_protos[k] = proto;
        Obj *C = E.make_function(TYPED_NAMES[k], [k](Engine &E2, Value, std::vector<Value> &a) -> Value {
            Value x = arg(a, 0);
            uint32_t z = TYPED_SIZE[k];
            if (x.obj() && x.o->kind == Kind::Buffer) {  // a view on that buffer
                double off = E2.to_number(arg(a, 1));
                if (std::isnan(off)) off = 0;
                if (off < 0 || off > x.o->length || (uint32_t)off % z) E2.throw_error("RangeError", std::string("start offset of ") + TYPED_NAMES[k] + " should be a multiple of " + std::to_string(z));
                uint32_t start = (uint32_t)off;
                uint32_t len;
                if (arg(a, 2).undef()) {
                    if ((x.o->length - start) % z) E2.throw_error("RangeError", std::string("byte length of ") + TYPED_NAMES[k] + " should be a multiple of " + std::to_string(z));
                    len = (x.o->length - start) / z;
                } else {
                    double l = E2.to_number(arg(a, 2));
                    if (!(l >= 0) || start + l * z > x.o->length) E2.throw_error("RangeError", "Invalid typed array length");
                    len = (uint32_t)l;
                }
                return Value(make_view(E2, k, x.o, start, len));
            }
            if (x.obj() && x.o->kind == Kind::Typed) {  // a copy, item by item
                Obj *t = make_typed(E2, k, x.o->length);
                for (size_t i = 0; i < x.o->length; i++) typed_write(t, i, typed_read(x.o, i));
                return Value(t);
            }
            if (x.obj()) {  // an array, an array-like or an iterable
                std::vector<Value> items;
                if (x.o->kind == Kind::Array) items = x.o->arr;
                else {
                    Value from = E2.get(E2.get(Value(E2.global), "Array"), "from");
                    Value arr = E2.call(from, Value(), {x});
                    if (arr.obj()) items = arr.o->arr;
                }
                Obj *t = make_typed(E2, k, items.size());
                for (size_t i = 0; i < items.size(); i++) typed_write(t, i, E2.to_number(items[i]));
                return Value(t);
            }
            double n = x.undef() ? 0 : E2.to_number(x);
            if (std::isnan(n)) n = 0;
            if (n < 0 || n != std::trunc(n)) E2.throw_error("RangeError", "Invalid typed array length: " + E2.to_string(x));
            return Value(make_typed(E2, k, (size_t)n));
        }, 3);
        E.define(C, "prototype", Value(proto));
        E.define(proto, "constructor", Value(C));
        E.define(C, "BYTES_PER_ELEMENT", Value((double)TYPED_SIZE[k]));
        E.define(proto, "BYTES_PER_ELEMENT", Value((double)TYPED_SIZE[k]));
        E.define(proto, SYM_MARK "toStringTag", Value(TYPED_NAMES[k]));
        E.define(E.global, TYPED_NAMES[k], Value(C));
        fn(C, "from", 1, [C](Engine &E2, Value, std::vector<Value> &a) -> Value {
            Value from = E2.get(E2.get(Value(E2.global), "Array"), "from");
            std::vector<Value> args = {arg(a, 0)};
            if (a.size() > 1) args.push_back(a[1]);
            Value arr = E2.call(from, Value(), args);
            return E2.construct(Value(C), {arr});
        });
        fn(C, "of", 0, [C](Engine &E2, Value, std::vector<Value> &a) -> Value { return E2.construct(Value(C), {Value(E2.make_array(a))}); });
    }

    // DataView
    E.dataview_proto = E.make(Kind::Plain, E.object_proto);
    Obj *DVC = E.make_function("DataView", [](Engine &E2, Value, std::vector<Value> &a) -> Value {
        Value b = arg(a, 0);
        if (!b.obj() || b.o->kind != Kind::Buffer) E2.throw_error("TypeError", "First argument to DataView constructor must be an ArrayBuffer");
        double off = E2.to_number(arg(a, 1));
        if (std::isnan(off)) off = 0;
        if (off < 0 || off > b.o->length) E2.throw_error("RangeError", "Start offset is outside the bounds of the buffer");
        double len = arg(a, 2).undef() ? b.o->length - off : E2.to_number(arg(a, 2));
        if (!(len >= 0) || off + len > b.o->length) E2.throw_error("RangeError", "Invalid DataView length");
        Obj *d = E2.make(Kind::DataView, E2.dataview_proto);
        d->x().bytes = b.o->x().bytes;
        d->offset = (uint32_t)off;
        d->length = (uint32_t)len;
        d->props["__buffer"] = b;
        return Value(d);
    }, 1);
    E.define(DVC, "prototype", Value(E.dataview_proto));
    E.define(E.dataview_proto, "constructor", Value(DVC));
    E.define(E.global, "DataView", Value(DVC));
    struct Acc {
        const char *name;
        uint8_t kind;
    };
    const Acc accs[] = {{"Int8", T_I8}, {"Uint8", T_U8}, {"Int16", T_I16}, {"Uint16", T_U16}, {"Int32", T_I32}, {"Uint32", T_U32}, {"Float32", T_F32}, {"Float64", T_F64}};
    for (auto &acc : accs) {
        uint8_t k = acc.kind;
        auto place = [k](Engine &E2, const Value &s, const Value &at, size_t &pos) -> Obj * {
            if (!s.obj() || s.o->kind != Kind::DataView) E2.throw_error("TypeError", "this is not a DataView");
            double i = E2.to_number(at);
            if (std::isnan(i)) i = 0;
            if (i < 0 || i + TYPED_SIZE[k] > s.o->length) E2.throw_error("RangeError", "Offset is outside the bounds of the DataView");
            pos = s.o->offset + (size_t)i;
            return s.o;
        };
        // through a one-item view of the same kind; big endian unless asked otherwise (the bytes are swapped around it)
        fn(E.dataview_proto, std::string("get") + acc.name, 1, [k, place](Engine &E2, Value s, std::vector<Value> &a) -> Value {
            size_t pos;
            Obj *d = place(E2, s, arg(a, 0), pos);
            uint8_t tmp[8];
            uint32_t z = TYPED_SIZE[k];
            memcpy(tmp, d->x().bytes->data() + pos, z);
            if (!E2.truthy(arg(a, 1)))
                for (uint32_t i = 0; i < z / 2; i++) std::swap(tmp[i], tmp[z - 1 - i]);
            Obj one;
            one.elem = k;
            one.x().bytes = std::make_shared<std::vector<uint8_t>>(tmp, tmp + z);
            return Value(typed_read(&one, 0));
        });
        fn(E.dataview_proto, std::string("set") + acc.name, 2, [k, place](Engine &E2, Value s, std::vector<Value> &a) -> Value {
            size_t pos;
            Obj *d = place(E2, s, arg(a, 0), pos);
            uint32_t z = TYPED_SIZE[k];
            Obj one;
            one.elem = k;
            one.x().bytes = std::make_shared<std::vector<uint8_t>>(z);
            typed_write(&one, 0, E2.to_number(arg(a, 1)));
            uint8_t *tmp = one.x().bytes->data();
            if (!E2.truthy(arg(a, 2)))
                for (uint32_t i = 0; i < z / 2; i++) std::swap(tmp[i], tmp[z - 1 - i]);
            memcpy(d->x().bytes->data() + pos, tmp, z);
            return Value();
        });
    }

    // TextEncoder and TextDecoder: UTF-8 (the strings of this engine already are)
    Obj *enc_proto = E.make(Kind::Plain, E.object_proto);
    Obj *EncC = E.make_function("TextEncoder", [enc_proto](Engine &E2, Value, std::vector<Value> &) -> Value { return Value(E2.make(Kind::Plain, enc_proto)); });
    EncC->x().keep.push_back(Value(enc_proto));
    E.define(EncC, "prototype", Value(enc_proto));
    E.define(enc_proto, "constructor", Value(EncC));
    E.define(enc_proto, "encoding", Value("utf-8"));
    E.define(E.global, "TextEncoder", Value(EncC));
    fn(enc_proto, "encode", 1, [](Engine &E2, Value, std::vector<Value> &a) -> Value {
        std::string s = arg(a, 0).undef() ? "" : E2.to_string(arg(a, 0));
        Obj *t = make_typed(E2, T_U8, s.size());
        if (!s.empty()) memcpy(t->x().bytes->data(), s.data(), s.size());
        return Value(t);
    });
    fn(enc_proto, "encodeInto", 2, [](Engine &E2, Value, std::vector<Value> &a) -> Value {
        std::string s = E2.to_string(arg(a, 0));
        Value dst = arg(a, 1);
        if (!dst.obj() || dst.o->kind != Kind::Typed || dst.o->elem != T_U8) E2.throw_error("TypeError", "The destination must be a Uint8Array");
        size_t room = dst.o->length, n = 0, chars = 0;
        // whole characters only
        while (n < s.size()) {
            unsigned char c = (unsigned char)s[n];
            size_t len = c < 0x80 ? 1 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4;
            if (n + len > room || n + len > s.size()) break;
            n += len;
            chars += len == 4 ? 2 : 1;
        }
        memcpy(dst.o->x().bytes->data() + dst.o->offset, s.data(), n);
        Obj *r = E2.make();
        E2.define(r, "read", Value((double)chars));
        E2.define(r, "written", Value((double)n));
        return Value(r);
    });
    Obj *dec_proto = E.make(Kind::Plain, E.object_proto);
    Obj *DecC = E.make_function("TextDecoder", [dec_proto](Engine &E2, Value, std::vector<Value> &a) -> Value {
        std::string label = arg(a, 0).undef() ? "utf-8" : E2.to_string(arg(a, 0));
        for (auto &c : label) c = (char)tolower((unsigned char)c);
        if (label != "utf-8" && label != "utf8" && label != "unicode-1-1-utf-8")
            E2.throw_error("RangeError", "The encoding label provided ('" + label + "') is not supported here: only utf-8");
        Obj *d = E2.make(Kind::Plain, dec_proto);
        E2.define(d, "encoding", Value("utf-8"));
        E2.define(d, "fatal", Value(arg(a, 1).obj() && E2.truthy(E2.get(arg(a, 1), "fatal"))));
        return Value(d);
    });
    DecC->x().keep.push_back(Value(dec_proto));
    E.define(DecC, "prototype", Value(dec_proto));
    E.define(dec_proto, "constructor", Value(DecC));
    E.define(E.global, "TextDecoder", Value(DecC));
    fn(dec_proto, "decode", 1, [](Engine &E2, Value s, std::vector<Value> &a) -> Value {
        const uint8_t *p = nullptr;
        size_t n = 0;
        if (arg(a, 0).undef()) return Value("");
        if (!bytes_of(arg(a, 0), p, n)) E2.throw_error("TypeError", "The provided value is not of type '(ArrayBuffer or ArrayBufferView)'");
        if (n >= 3 && p[0] == 0xEF && p[1] == 0xBB && p[2] == 0xBF) p += 3, n -= 3;  // the byte order mark
        bool fatal = s.obj() && E2.truthy(E2.get(s, "fatal"));
        std::string out;
        out.reserve(n);
        for (size_t i = 0; i < n;) {  // invalid sequences become U+FFFD (or an error with fatal)
            unsigned char c = p[i];
            size_t len = c < 0x80 ? 1 : (c >= 0xC2 && c < 0xE0) ? 2 : (c >= 0xE0 && c < 0xF0) ? 3 : (c >= 0xF0 && c < 0xF5) ? 4 : 0;
            bool ok = len && i + len <= n;
            for (size_t j = 1; ok && j < len; j++) ok = (p[i + j] & 0xC0) == 0x80;
            if (ok && len == 3 && ((c == 0xE0 && p[i + 1] < 0xA0) || (c == 0xED && p[i + 1] >= 0xA0))) ok = false;
            if (ok && len == 4 && ((c == 0xF0 && p[i + 1] < 0x90) || (c == 0xF4 && p[i + 1] >= 0x90))) ok = false;
            if (!ok) {
                if (fatal) E2.throw_error("TypeError", "The encoded data was not valid for encoding utf-8");
                out += "\xEF\xBF\xBD";
                i++;
                continue;
            }
            out.append((const char *)p + i, len);
            i += len;
        }
        E2.account(out.size());
        return Value(out);
    });

    // crypto: random bytes and identifiers (no crypto.subtle)
    Obj *crypto = E.make();
    E.define(E.global, "crypto", Value(crypto));
    fn(crypto, "getRandomValues", 1, [](Engine &E2, Value, std::vector<Value> &a) -> Value {
        Value t = arg(a, 0);
        if (!t.obj() || t.o->kind != Kind::Typed || t.o->elem == T_F32 || t.o->elem == T_F64)
            E2.throw_error("TypeMismatchError", "The data provided is not an integer typed array");
        size_t n = (size_t)t.o->length * TYPED_SIZE[t.o->elem];
        if (n > 65536) E2.throw_error("QuotaExceededError", "The requested length exceeds 65536 bytes");
        random_bytes(t.o->x().bytes->data() + t.o->offset, n);
        return t;
    });
    fn(crypto, "randomUUID", 0, [](Engine &, Value, std::vector<Value> &) -> Value {
        uint8_t b[16];
        random_bytes(b, 16);
        b[6] = (uint8_t)((b[6] & 0x0F) | 0x40);
        b[8] = (uint8_t)((b[8] & 0x3F) | 0x80);
        char out[37];
        snprintf(out, sizeof out, "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x", b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7], b[8], b[9], b[10],
                 b[11], b[12], b[13], b[14], b[15]);
        return Value(out);
    });
}

}  // namespace js
}  // namespace web
