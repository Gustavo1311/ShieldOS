// Shield OS - Python: what every object answers (str, repr, hash, ==, <, +, attributes, items, calls, iteration).
#include "core.h"

#include <algorithm>
#include <cerrno>
#include <climits>
#include <cmath>
#include <cstring>
#include <pthread.h>

namespace py {

// ================= making objects =================

V Interp::mk_int(int64_t v) {
    if (v >= -5 && v <= 256) return small_ints[v + 5];
    return std::make_shared<IntO>(v);
}

V Interp::mk_str(std::string s) {
    if (s.empty() && empty_str) return empty_str;
    return std::make_shared<StrO>(std::move(s));
}

V Interp::mk_tuple(std::vector<V> v) {
    if (v.empty() && empty_tuple) return empty_tuple;
    return std::make_shared<TupleO>(std::move(v));
}

V Interp::mk_class(const std::string &name, std::vector<V> bases, T builtin) {
    auto c = std::make_shared<ClassO>();
    c->name = name;
    c->builtin = builtin;
    if (bases.empty() && t_object) bases.push_back(t_object);
    c->bases = bases;
    // the order of the bases (C3); falls back to depth first when the bases do not agree
    std::vector<std::vector<ClassO *>> seqs;
    for (auto &b : bases) seqs.push_back(((ClassO *)b.get())->mro);
    std::vector<ClassO *> direct;
    for (auto &b : bases) direct.push_back((ClassO *)b.get());
    seqs.push_back(direct);
    c->mro.push_back(c.get());
    for (;;) {
        bool any = false;
        for (auto &s : seqs) any |= !s.empty();
        if (!any) break;
        ClassO *pick = nullptr;
        for (auto &s : seqs) {
            if (s.empty()) continue;
            ClassO *cand = s[0];
            bool in_tail = false;
            for (auto &o : seqs)
                for (size_t k = 1; k < o.size(); k++) in_tail |= o[k] == cand;
            if (!in_tail) {
                pick = cand;
                break;
            }
        }
        if (!pick) type_error("Cannot create a consistent method resolution order (MRO) for bases");
        c->mro.push_back(pick);
        for (auto &s : seqs)
            if (!s.empty() && s[0] == pick) s.erase(s.begin());
    }
    for (auto &b : bases) c->exc |= ((ClassO *)b.get())->exc;
    return c;
}

V Interp::mk_exc(const std::string &cls, const std::string &msg) {
    auto it = exc.find(cls);
    V c = it != exc.end() ? it->second : exc["Exception"];
    std::vector<V> args;
    if (!msg.empty()) args.push_back(mk_str(msg));
    return mk_exc(c, args);
}

V Interp::mk_exc(const V &cls, std::vector<V> args) {
    auto i = std::make_shared<InstO>(cls);
    i->attrs["args"] = mk_tuple(std::move(args));
    return i;
}

// ================= errors =================

void Interp::raise(const std::string &cls, const std::string &msg) { throw PyErr{mk_exc(cls, msg)}; }

void Interp::raise_v(const V &e) {
    if (e->t == T::Class && ((ClassO *)e.get())->exc) throw PyErr{call(e)};
    if (e->t == T::Instance && ((InstO *)e.get())->klass()->exc) throw PyErr{e};
    type_error("exceptions must derive from BaseException");
}

void Interp::os_error(int err, const std::string &path) {
    if (err < 0) err = -err;
    std::string cls = "OSError", text;
    switch (err) {
        case ENOENT: cls = "FileNotFoundError", text = "No such file or directory"; break;
        case EEXIST: cls = "FileExistsError", text = "File exists"; break;
        case EACCES: case EPERM: cls = "PermissionError", text = "Permission denied"; break;
        case EISDIR: cls = "IsADirectoryError", text = "Is a directory"; break;
        case ENOTDIR: cls = "NotADirectoryError", text = "Not a directory"; break;
        case ENOTEMPTY: text = "Directory not empty"; break;
        case ENOSPC: text = "No space left on device"; break;
        case EROFS: text = "Read-only file system"; break;
        case EINVAL: text = "Invalid argument"; break;
        default: text = strerror(err);
    }
    std::string msg = "[Errno " + std::to_string(err) + "] " + text + (path.empty() ? "" : ": " + quote_str(path));
    V e = mk_exc(cls, msg);
    auto *i = (InstO *)e.get();
    i->attrs["errno"] = mk_int(err);
    i->attrs["strerror"] = mk_str(text);
    i->attrs["filename"] = path.empty() ? None : mk_str(path);
    throw PyErr{e};
}

bool Interp::matches(const V &e, const V &cls) {
    if (cls->t == T::Tuple) {
        for (auto &c : tval(cls))
            if (matches(e, c)) return true;
        return false;
    }
    if (cls->t != T::Class || !((ClassO *)cls.get())->exc) type_error("catching classes that do not inherit from BaseException is not allowed");
    return isinstance(e, cls);
}

void Interp::check_stack() {
    char probe;
    // the limit leaves room below it to make the exception and unwind
    if (stack_limit && &probe < stack_limit) raise("RecursionError", "maximum recursion depth exceeded");
}

// ================= types =================

V Interp::type_of(const V &v) {
    switch (v->t) {
        case T::None: return t_none;
        case T::Bool: return t_bool;
        case T::Int: return t_int;
        case T::Float: return t_float;
        case T::Str: return t_str;
        case T::List: return t_list;
        case T::Tuple: return t_tuple;
        case T::Dict: return t_dict;
        case T::Set: return t_set;
        case T::Range: return t_range;
        case T::Slice: return t_slice;
        case T::Func: return t_function;
        case T::Builtin: return t_builtin;
        case T::Class: return t_type;
        case T::Instance: return ((InstO *)v.get())->cls;
        case T::Method: return t_method;
        case T::Module: return t_module;
        case T::Iter: return t_iter;
        case T::Property: return t_property;
        case T::StaticMethod: return t_staticmethod;
        case T::ClassMethod: return t_classmethod;
        case T::File: return t_file;
        case T::Super: return t_super;
        case T::View: return t_view;
        case T::NotImpl: return t_notimpl;
        case T::Ellipsis: return t_ellipsis;
    }
    return t_object;
}

std::string Interp::type_name(const V &v) {
    if (v->t == T::Iter) return ((IterO *)v.get())->kind();
    if (v->t == T::View) return ((ViewO *)v.get())->kind == 0 ? "dict_keys" : ((ViewO *)v.get())->kind == 1 ? "dict_values" : "dict_items";
    return cls_of(v)->name;
}

bool Interp::isinstance(const V &v, const V &cls) {
    if (cls->t == T::Tuple) {
        for (auto &c : tval(cls))
            if (isinstance(v, c)) return true;
        return false;
    }
    if (cls->t != T::Class) type_error("isinstance() arg 2 must be a type, a tuple of types, or a union");
    return cls_of(v)->is_sub((ClassO *)cls.get());
}

V Interp::bind(const V &attr, const V &obj) {
    switch (attr->t) {
        case T::Func: case T::Builtin: return std::make_shared<MethodO>(attr, obj);
        case T::StaticMethod: return ((WrapO *)attr.get())->f;
        case T::ClassMethod: return std::make_shared<MethodO>(((WrapO *)attr.get())->f, obj->t == T::Class ? obj : type_of(obj));
        case T::Property: {
            auto *p = (PropertyO *)attr.get();
            if (!p->fget || p->fget->t == T::None) raise("AttributeError", "property of '" + type_name(obj) + "' object has no getter");
            return call(p->fget, {obj});
        }
        default: return attr;
    }
}

V Interp::special(const V &obj, const std::string &name) {
    if (obj->t != T::Instance) return nullptr;
    V f = ((InstO *)obj.get())->klass()->lookup(name);
    if (!f) return nullptr;
    return bind(f, obj);
}

// ================= truth, str and repr =================

bool Interp::truthy(const V &v) {
    switch (v->t) {
        case T::None: return false;
        case T::Bool: return ((BoolO *)v.get())->v;
        case T::Int: return ival(v) != 0;
        case T::Float: return fval(v) != 0;
        case T::Str: return !sval(v).empty();
        case T::List: return !lval(v).empty();
        case T::Tuple: return !tval(v).empty();
        case T::Dict: return dval(v).size() > 0;
        case T::Set: return setval(v).size() > 0;
        case T::Range: return ((RangeO *)v.get())->len() > 0;
        case T::View: return len(v) > 0;
        case T::Instance: {
            if (V f = special(v, "__bool__")) {
                V r = call(f);
                if (r->t != T::Bool) type_error("__bool__ should return bool, returned " + type_name(r));
                return ((BoolO *)r.get())->v;
            }
            if (V f = special(v, "__len__")) return to_int(call(f)) != 0;
            return true;
        }
        default: return true;
    }
}

static std::string addr(const void *p) {
    char b[32];
    snprintf(b, sizeof b, "0x%llx", (unsigned long long)(uintptr_t)p);
    return b;
}

std::string Interp::str(const V &v) {
    switch (v->t) {
        case T::Str: return sval(v);
        case T::Int: return int_str(ival(v));
        case T::Float: return float_repr(fval(v));
        case T::Bool: return ((BoolO *)v.get())->v ? "True" : "False";
        case T::None: return "None";
        case T::Instance: {
            if (V f = special(v, "__str__")) {
                V r = call(f);
                if (r->t != T::Str) type_error("__str__ returned non-string (type " + type_name(r) + ")");
                return sval(r);
            }
            return repr(v);
        }
        default: return repr(v);
    }
}

std::string Interp::repr(const V &v) {
    switch (v->t) {
        case T::Str: return quote_str(sval(v));
        case T::None: case T::Int: case T::Float: case T::Bool: return str(v);
        case T::NotImpl: return "NotImplemented";
        case T::Ellipsis: return "Ellipsis";
        case T::List: case T::Tuple: case T::Set: case T::Dict: case T::View: {
            if (repr_busy.count(v.get())) return v->t == T::List ? "[...]" : v->t == T::Dict ? "{...}" : "(...)";
            repr_busy.insert(v.get());
            struct Done {
                Interp *in;
                const Obj *o;
                ~Done() { in->repr_busy.erase(o); }
            } done{this, v.get()};
            std::string o;
            auto join = [&](const std::vector<V> &xs) {
                std::string s;
                for (size_t i = 0; i < xs.size(); i++) s += (i ? ", " : "") + repr(xs[i]);
                return s;
            };
            if (v->t == T::List) return "[" + join(lval(v)) + "]";
            if (v->t == T::Tuple) {
                auto &xs = tval(v);
                return "(" + join(xs) + (xs.size() == 1 ? ",)" : ")");
            }
            if (v->t == T::Set) {
                if (!setval(v).size()) return "set()";
                std::vector<V> ks;
                for (auto &e : setval(v).entries()) ks.push_back(e.first);
                return "{" + join(ks) + "}";
            }
            if (v->t == T::View) {
                auto *w = (ViewO *)v.get();
                std::vector<V> xs;
                for (auto &e : dval(w->dict).entries()) xs.push_back(w->kind == 0 ? e.first : w->kind == 1 ? e.second : mk_tuple({e.first, e.second}));
                return type_name(v) + "([" + join(xs) + "])";
            }
            std::string s = "{";
            bool first = true;
            for (auto &e : dval(v).entries()) {
                s += (first ? "" : ", ") + repr(e.first) + ": " + repr(e.second);
                first = false;
            }
            return s + "}";
        }
        case T::Range: {
            auto *r = (RangeO *)v.get();
            return "range(" + int_str(r->start) + ", " + int_str(r->stop) + (r->step != 1 ? ", " + int_str(r->step) : "") + ")";
        }
        case T::Slice: {
            auto *s = (SliceO *)v.get();
            return "slice(" + repr(s->start) + ", " + repr(s->stop) + ", " + repr(s->step) + ")";
        }
        case T::Func: return "<function " + ((FuncO *)v.get())->qualname + " at " + addr(v.get()) + ">";
        case T::Builtin: {
            auto *b = (BuiltinO *)v.get();
            if (b->self) return "<built-in method " + b->name + " of " + type_name(b->self) + " object at " + addr(b->self.get()) + ">";
            return "<built-in function " + b->name + ">";
        }
        case T::Class: {
            auto *c = (ClassO *)v.get();
            auto m = c->dict.find("__module__");
            std::string mod = m != c->dict.end() && m->second->t == T::Str && sval(m->second) != "builtins" ? sval(m->second) + "." : "";
            return "<class '" + mod + c->name + "'>";
        }
        case T::Method: {
            auto *m = (MethodO *)v.get();
            std::string n = m->fn->t == T::Func ? ((FuncO *)m->fn.get())->qualname : m->fn->t == T::Builtin ? ((BuiltinO *)m->fn.get())->name : "?";
            return "<bound method " + n + " of " + repr(m->self) + ">";
        }
        case T::Module: return "<module '" + ((ModuleO *)v.get())->name + "'>";
        case T::Iter: return "<" + type_name(v) + " object at " + addr(v.get()) + ">";
        case T::File: {
            auto *f = (FileO *)v.get();
            return "<_io.TextIOWrapper name=" + quote_str(f->path) + " mode=" + quote_str(f->mode) + " encoding='UTF-8'>";
        }
        case T::Instance: {
            if (V f = special(v, "__repr__")) {
                V r = call(f);
                if (r->t != T::Str) type_error("__repr__ returned non-string (type " + type_name(r) + ")");
                return sval(r);
            }
            auto *c = ((InstO *)v.get())->klass();
            auto m = c->dict.find("__module__");
            std::string mod = m != c->dict.end() && m->second->t == T::Str ? sval(m->second) + "." : "";
            return "<" + mod + c->name + " object at " + addr(v.get()) + ">";
        }
        default: return "<" + type_name(v) + " object at " + addr(v.get()) + ">";
    }
}

std::string Interp::format(const V &v, const std::string &spec) {
    if (v->t == T::Instance) {
        if (V f = special(v, "__format__")) {
            V r = call(f, {mk_str(spec)});
            if (r->t != T::Str) type_error("__format__ must return a str, not " + type_name(r));
            return sval(r);
        }
        if (!spec.empty() && !cls_of(v)->exc) type_error("unsupported format string passed to " + type_name(v) + ".__format__");
    }
    return format_spec(*this, v, spec);
}

// ================= hash and equality =================

int64_t Interp::hash(const V &v) {
    switch (v->t) {
        case T::None: return 0x5f3759df;
        case T::Bool: return ((BoolO *)v.get())->v;
        case T::Int: return ival(v);
        case T::Float: {
            double d = fval(v);
            if (std::floor(d) == d && std::fabs(d) < 9.2e18) return (int64_t)d;
            return (int64_t)std::hash<double>()(d);
        }
        case T::Str: return (int64_t)std::hash<std::string>()(sval(v));
        case T::Tuple: {
            uint64_t h = 0x345678;
            for (auto &x : tval(v)) h = (h ^ (uint64_t)hash(x)) * 1000003ULL;
            return (int64_t)(h ^ tval(v).size());
        }
        case T::Range: {
            auto *r = (RangeO *)v.get();
            return (int64_t)((uint64_t)r->start * 31 + (uint64_t)r->stop * 17 + (uint64_t)r->step);
        }
        case T::List: case T::Dict: case T::Set: case T::Slice: case T::View: type_error("unhashable type: '" + type_name(v) + "'");
        case T::Instance: {
            ClassO *c = ((InstO *)v.get())->klass();
            V h = c->lookup("__hash__");
            if (h && h->t == T::None) type_error("unhashable type: '" + c->name + "'");
            if (h) return to_int(call(bind(h, v)));
            if (c->lookup("__eq__")) type_error("unhashable type: '" + c->name + "'");
            return (int64_t)(uintptr_t)v.get();
        }
        default: return (int64_t)(uintptr_t)v.get();
    }
}

bool Interp::eq(const V &a, const V &b) {
    if (a == b) return true;
    return truthy(compare(O_EQ, a, b));
}

static int cmp_num(double a, double b) { return a < b ? -1 : a > b ? 1 : 0; }

static const char *op_text(int op) {
    switch (op) {
        case O_ADD: return "+";
        case O_SUB: return "-";
        case O_MUL: return "*";
        case O_DIV: return "/";
        case O_FLOORDIV: return "//";
        case O_MOD: return "%";
        case O_POW: return "** or pow()";
        case O_MATMUL: return "@";
        case O_LSHIFT: return "<<";
        case O_RSHIFT: return ">>";
        case O_AND: return "&";
        case O_OR: return "|";
        case O_XOR: return "^";
        case O_LT: return "<";
        case O_GT: return ">";
        case O_LE: return "<=";
        case O_GE: return ">=";
        case O_EQ: return "==";
        case O_NE: return "!=";
    }
    return "?";
}

static const char *dunder(int op, bool reflected) {
    switch (op) {
        case O_ADD: return reflected ? "__radd__" : "__add__";
        case O_SUB: return reflected ? "__rsub__" : "__sub__";
        case O_MUL: return reflected ? "__rmul__" : "__mul__";
        case O_DIV: return reflected ? "__rtruediv__" : "__truediv__";
        case O_FLOORDIV: return reflected ? "__rfloordiv__" : "__floordiv__";
        case O_MOD: return reflected ? "__rmod__" : "__mod__";
        case O_POW: return reflected ? "__rpow__" : "__pow__";
        case O_MATMUL: return reflected ? "__rmatmul__" : "__matmul__";
        case O_LSHIFT: return reflected ? "__rlshift__" : "__lshift__";
        case O_RSHIFT: return reflected ? "__rrshift__" : "__rshift__";
        case O_AND: return reflected ? "__rand__" : "__and__";
        case O_OR: return reflected ? "__ror__" : "__or__";
        case O_XOR: return reflected ? "__rxor__" : "__xor__";
        case O_LT: return reflected ? "__gt__" : "__lt__";
        case O_GT: return reflected ? "__lt__" : "__gt__";
        case O_LE: return reflected ? "__ge__" : "__le__";
        case O_GE: return reflected ? "__le__" : "__ge__";
        case O_EQ: return "__eq__";
        case O_NE: return "__ne__";
    }
    return "";
}

static const char *idunder(int op) {
    switch (op) {
        case O_ADD: return "__iadd__";
        case O_SUB: return "__isub__";
        case O_MUL: return "__imul__";
        case O_DIV: return "__itruediv__";
        case O_FLOORDIV: return "__ifloordiv__";
        case O_MOD: return "__imod__";
        case O_POW: return "__ipow__";
        case O_LSHIFT: return "__ilshift__";
        case O_RSHIFT: return "__irshift__";
        case O_AND: return "__iand__";
        case O_OR: return "__ior__";
        case O_XOR: return "__ixor__";
    }
    return "";
}

V Interp::compare(int op, const V &a, const V &b) {
    if (op == O_IS) return mk_bool(a == b || (a->t == T::None && b->t == T::None));
    if (op == O_ISNOT) return mk_bool(!(a == b || (a->t == T::None && b->t == T::None)));
    if (op == O_IN) return mk_bool(contains(b, a));
    if (op == O_NOTIN) return mk_bool(!contains(b, a));
    // the methods of classes first: the one of the right side when it is a subclass of the left one
    if (a->t == T::Instance || b->t == T::Instance) {
        bool right_first = b->t == T::Instance && a->t == T::Instance && cls_of(b) != cls_of(a) && cls_of(b)->is_sub(cls_of(a));
        for (int k = 0; k < 2; k++) {
            bool use_b = (k == 0) == right_first;
            const V &self = use_b ? b : a, &other = use_b ? a : b;
            if (V f = special(self, dunder(op, use_b))) {
                V r = call(f, {other});
                if (r->t != T::NotImpl) return r;
            }
        }
        if (op == O_NE && a->t == T::Instance) {
            if (V f = special(a, "__eq__")) {
                V r = call(f, {b});
                if (r->t != T::NotImpl) return mk_bool(!truthy(r));
            }
        }
        if (op == O_EQ) return mk_bool(a == b);
        if (op == O_NE) return mk_bool(a != b);
    }
    int c = 0;
    bool ordered = false;  // c is meaningful for < and >
    if (is_num(a) && is_num(b)) {
        if (a->t != T::Float && b->t != T::Float) {
            int64_t x = to_int(a), y = to_int(b);
            c = x < y ? -1 : x > y ? 1 : 0;
        } else {
            double x = to_float(a), y = to_float(b);
            if (std::isnan(x) || std::isnan(y)) return mk_bool(op == O_NE);
            c = cmp_num(x, y);
        }
        ordered = true;
    } else if (a->t == T::Str && b->t == T::Str) {
        int r = sval(a).compare(sval(b));
        c = r < 0 ? -1 : r > 0 ? 1 : 0;
        ordered = true;
    } else if ((a->t == T::List && b->t == T::List) || (a->t == T::Tuple && b->t == T::Tuple)) {
        auto &x = a->t == T::List ? lval(a) : tval(a);
        auto &y = b->t == T::List ? lval(b) : tval(b);
        size_t i = 0;
        for (; i < x.size() && i < y.size(); i++) {
            if (eq(x[i], y[i])) continue;
            if (op == O_EQ) return False;
            if (op == O_NE) return True;
            return compare(op, x[i], y[i]);
        }
        c = x.size() < y.size() ? -1 : x.size() > y.size() ? 1 : 0;
        ordered = true;
    } else if (a->t == T::Dict && b->t == T::Dict) {
        bool same = dval(a).size() == dval(b).size();
        if (same)
            for (auto &e : dval(a).entries()) {
                V o = dval(b).get(*this, e.first);
                if (!o || !eq(e.second, o)) {
                    same = false;
                    break;
                }
            }
        if (op == O_EQ) return mk_bool(same);
        if (op == O_NE) return mk_bool(!same);
    } else if (a->t == T::Set && b->t == T::Set) {
        auto subset = [&](const V &x, const V &y) {
            for (auto &e : setval(x).entries())
                if (!setval(y).has(*this, e.first)) return false;
            return true;
        };
        size_t n = setval(a).size(), m = setval(b).size();
        switch (op) {
            case O_EQ: return mk_bool(n == m && subset(a, b));
            case O_NE: return mk_bool(!(n == m && subset(a, b)));
            case O_LE: return mk_bool(subset(a, b));
            case O_LT: return mk_bool(n < m && subset(a, b));
            case O_GE: return mk_bool(subset(b, a));
            case O_GT: return mk_bool(n > m && subset(b, a));
        }
    } else if (a->t == T::Range && b->t == T::Range) {
        auto *x = (RangeO *)a.get(), *y = (RangeO *)b.get();
        int64_t n = x->len();
        bool same = n == y->len() && (n == 0 || (x->start == y->start && (n == 1 || x->step == y->step)));
        if (op == O_EQ) return mk_bool(same);
        if (op == O_NE) return mk_bool(!same);
    } else if (a->t == T::View && b->t == T::View && ((ViewO *)a.get())->kind != 1 && ((ViewO *)b.get())->kind != 1) {
        V sa = mk_set(), sb = mk_set();
        for (auto &x : to_vec(a)) setval(sa).set(*this, x, None);
        for (auto &x : to_vec(b)) setval(sb).set(*this, x, None);
        return compare(op, sa, sb);
    }
    if (ordered) {
        switch (op) {
            case O_LT: return mk_bool(c < 0);
            case O_GT: return mk_bool(c > 0);
            case O_LE: return mk_bool(c <= 0);
            case O_GE: return mk_bool(c >= 0);
            case O_EQ: return mk_bool(c == 0);
            case O_NE: return mk_bool(c != 0);
        }
    }
    if (op == O_EQ) return mk_bool(a == b);
    if (op == O_NE) return mk_bool(a != b);
    type_error(std::string("'") + op_text(op) + "' not supported between instances of '" + type_name(a) + "' and '" + type_name(b) + "'");
}

// ================= arithmetic =================

static V repeat(Interp &in, const V &seq, int64_t n) {
    if (n < 0) n = 0;
    size_t size = seq->t == T::Str ? sval(seq).size() : seq->t == T::List ? lval(seq).size() : tval(seq).size();
    if (size && (uint64_t)n > (1ULL << 31) / size) in.raise("MemoryError", "");
    if (seq->t == T::Str) {
        std::string o;
        o.reserve(size * n);
        for (int64_t i = 0; i < n; i++) o += sval(seq);
        return in.mk_str(o);
    }
    auto &xs = seq->t == T::List ? lval(seq) : tval(seq);
    std::vector<V> o;
    o.reserve(xs.size() * n);
    for (int64_t i = 0; i < n; i++) o.insert(o.end(), xs.begin(), xs.end());
    return seq->t == T::List ? in.mk_list(o) : in.mk_tuple(o);
}

static int64_t ipow(Interp &in, int64_t base, int64_t e) {
    int64_t r = 1;
    while (e > 0) {
        if (e & 1)
            if (__builtin_mul_overflow(r, base, &r)) in.raise("OverflowError", "integer too large (this Python has no big integers)");
        e >>= 1;
        if (e && __builtin_mul_overflow(base, base, &base)) in.raise("OverflowError", "integer too large (this Python has no big integers)");
    }
    return r;
}

V Interp::binop(int op, const V &a, const V &b, bool inplace) {
    if (inplace) {
        if (a->t == T::Instance)
            if (V f = special(a, idunder(op))) {
                V r = call(f, {b});
                if (r->t != T::NotImpl) return r;
            }
        if (a->t == T::List && op == O_ADD) {
            std::vector<V> add = to_vec(b);
            lval(a).insert(lval(a).end(), add.begin(), add.end());
            return a;
        }
        if (a->t == T::List && op == O_MUL) {
            V r = repeat(*this, a, to_int(b));
            lval(a) = lval(r);
            return a;
        }
        if (a->t == T::Set && b->t == T::Set && (op == O_OR || op == O_AND || op == O_SUB || op == O_XOR)) {
            V r = binop(op, a, b);
            setval(a) = setval(r);
            return a;
        }
        if (a->t == T::Dict && op == O_OR) {
            for (auto &e : (b->t == T::Dict ? dval(b).entries() : std::vector<std::pair<V, V>>())) dval(a).set(*this, e.first, e.second);
            if (b->t != T::Dict) type_error("unsupported operand type(s) for |=: 'dict' and '" + type_name(b) + "'");
            return a;
        }
    }
    if (a->t == T::Instance || b->t == T::Instance) {
        bool right_first = b->t == T::Instance && a->t == T::Instance && cls_of(b) != cls_of(a) && cls_of(b)->is_sub(cls_of(a));
        for (int k = 0; k < 2; k++) {
            bool use_b = (k == 0) == right_first;
            const V &self = use_b ? b : a, &other = use_b ? a : b;
            if (use_b && a->t == T::Instance && b->t == T::Instance && cls_of(a) == cls_of(b)) continue;
            if (V f = special(self, dunder(op, use_b))) {
                V r = call(f, {other});
                if (r->t != T::NotImpl) return r;
            }
        }
    }
    bool ai = a->t == T::Int || a->t == T::Bool, bi = b->t == T::Int || b->t == T::Bool;
    if (ai && bi) {
        int64_t x = to_int(a), y = to_int(b), r = 0;
        const char *big = "integer too large (this Python has no big integers)";
        switch (op) {
            case O_ADD: if (__builtin_add_overflow(x, y, &r)) raise("OverflowError", big); return mk_int(r);
            case O_SUB: if (__builtin_sub_overflow(x, y, &r)) raise("OverflowError", big); return mk_int(r);
            case O_MUL: if (__builtin_mul_overflow(x, y, &r)) raise("OverflowError", big); return mk_int(r);
            case O_DIV:
                if (y == 0) raise("ZeroDivisionError", "division by zero");
                return mk_float((double)x / (double)y);
            case O_FLOORDIV: case O_MOD:
                if (y == 0) raise("ZeroDivisionError", "integer division or modulo by zero");
                if (x == INT64_MIN && y == -1) {
                    if (op == O_MOD) return mk_int(0);
                    raise("OverflowError", big);
                }
                return mk_int(op == O_FLOORDIV ? floordiv_int(x, y) : mod_int(x, y));
            case O_POW:
                if (y < 0) {
                    if (x == 0) raise("ZeroDivisionError", "0.0 cannot be raised to a negative power");
                    return mk_float(std::pow((double)x, (double)y));
                }
                return mk_int(ipow(*this, x, y));
            case O_LSHIFT:
                if (y < 0) raise("ValueError", "negative shift count");
                if (x == 0) return mk_int(0);
                if (y >= 63 || (x > 0 ? x > (INT64_MAX >> y) : x < (INT64_MIN >> y))) raise("OverflowError", big);
                return mk_int((int64_t)((uint64_t)x << y));
            case O_RSHIFT:
                if (y < 0) raise("ValueError", "negative shift count");
                return mk_int(y >= 64 ? (x < 0 ? -1 : 0) : x >> y);
            case O_AND: return a->t == T::Bool && b->t == T::Bool ? mk_bool(x & y) : mk_int(x & y);
            case O_OR: return a->t == T::Bool && b->t == T::Bool ? mk_bool(x | y) : mk_int(x | y);
            case O_XOR: return a->t == T::Bool && b->t == T::Bool ? mk_bool(x ^ y) : mk_int(x ^ y);
        }
    }
    if (is_num(a) && is_num(b) && op != O_LSHIFT && op != O_RSHIFT && op != O_AND && op != O_OR && op != O_XOR && op != O_MATMUL) {
        double x = to_float(a), y = to_float(b);
        switch (op) {
            case O_ADD: return mk_float(x + y);
            case O_SUB: return mk_float(x - y);
            case O_MUL: return mk_float(x * y);
            case O_DIV:
                if (y == 0) raise("ZeroDivisionError", "float division by zero");
                return mk_float(x / y);
            case O_FLOORDIV: case O_MOD: {
                if (y == 0) raise("ZeroDivisionError", op == O_MOD ? "float modulo" : "float floor division by zero");
                double m = mod_float(x, y);
                if (op == O_MOD) return mk_float(m);
                double d = (x - m) / y;
                return mk_float(d == 0 ? std::copysign(0.0, x / y) : std::round(d));
            }
            case O_POW: {
                if (x == 0 && y < 0) raise("ZeroDivisionError", "0.0 cannot be raised to a negative power");
                if (x < 0 && std::floor(y) != y) raise("ValueError", "a negative number cannot be raised to a fractional power (this Python has no complex numbers)");
                double r = std::pow(x, y);
                if (std::isinf(r) && std::isfinite(x) && std::isfinite(y)) raise("OverflowError", "(34, 'Numerical result out of range')");
                return mk_float(r);
            }
        }
    }
    switch (a->t) {
        case T::Str:
            if (op == O_ADD) {
                if (b->t != T::Str) type_error("can only concatenate str (not \"" + type_name(b) + "\") to str");
                return mk_str(sval(a) + sval(b));
            }
            if (op == O_MUL && bi) return repeat(*this, a, to_int(b));
            if (op == O_MOD) return mk_str(percent_format(*this, sval(a), b));
            break;
        case T::List: case T::Tuple:
            if (op == O_ADD) {
                if (b->t != a->t)
                    type_error("can only concatenate " + type_name(a) + " (not \"" + type_name(b) + "\") to " + type_name(a));
                auto &x = a->t == T::List ? lval(a) : tval(a);
                auto &y = b->t == T::List ? lval(b) : tval(b);
                std::vector<V> o(x);
                o.insert(o.end(), y.begin(), y.end());
                return a->t == T::List ? mk_list(o) : mk_tuple(o);
            }
            if (op == O_MUL && bi) return repeat(*this, a, to_int(b));
            break;
        case T::Int: case T::Bool:
            if (op == O_MUL && (b->t == T::Str || b->t == T::List || b->t == T::Tuple)) return repeat(*this, b, to_int(a));
            break;
        case T::Set:
            if (b->t == T::Set && (op == O_OR || op == O_AND || op == O_SUB || op == O_XOR)) {
                V r = mk_set();
                auto &x = setval(a), &y = setval(b), &o = setval(r);
                if (op == O_OR) {
                    for (auto &e : x.entries()) o.set(*this, e.first, None);
                    for (auto &e : y.entries()) o.set(*this, e.first, None);
                } else if (op == O_AND) {
                    for (auto &e : x.entries())
                        if (y.has(*this, e.first)) o.set(*this, e.first, None);
                } else if (op == O_SUB) {
                    for (auto &e : x.entries())
                        if (!y.has(*this, e.first)) o.set(*this, e.first, None);
                } else {
                    for (auto &e : x.entries())
                        if (!y.has(*this, e.first)) o.set(*this, e.first, None);
                    for (auto &e : y.entries())
                        if (!x.has(*this, e.first)) o.set(*this, e.first, None);
                }
                return r;
            }
            break;
        case T::Dict:
            if (op == O_OR && b->t == T::Dict) {
                V r = mk_dict();
                for (auto &e : dval(a).entries()) dval(r).set(*this, e.first, e.second);
                for (auto &e : dval(b).entries()) dval(r).set(*this, e.first, e.second);
                return r;
            }
            break;
        case T::View:
            if (b->t == T::View || b->t == T::Set) {
                V sa = mk_set(), sb = mk_set();
                for (auto &x : to_vec(a)) setval(sa).set(*this, x, None);
                for (auto &x : to_vec(b)) setval(sb).set(*this, x, None);
                return binop(op, sa, sb);
            }
            break;
        default: break;
    }
    type_error(std::string("unsupported operand type(s) for ") + op_text(op) + (inplace ? "=" : "") + ": '" + type_name(a) + "' and '" + type_name(b) + "'");
}

V Interp::unop(int op, const V &a) {
    if (op == O_NOT) return mk_bool(!truthy(a));
    if (a->t == T::Instance) {
        const char *n = op == O_NEG ? "__neg__" : op == O_POS ? "__pos__" : "__invert__";
        if (V f = special(a, n)) return call(f);
    }
    if (a->t == T::Int || a->t == T::Bool) {
        int64_t x = to_int(a);
        if (op == O_NEG) {
            if (x == INT64_MIN) raise("OverflowError", "integer too large (this Python has no big integers)");
            return mk_int(-x);
        }
        if (op == O_POS) return mk_int(x);
        return mk_int(~x);
    }
    if (a->t == T::Float) {
        if (op == O_NEG) return mk_float(-fval(a));
        if (op == O_POS) return a;
    }
    type_error(std::string("bad operand type for unary ") + (op == O_NEG ? "-" : op == O_POS ? "+" : "~") + ": '" + type_name(a) + "'");
}

// ================= attributes =================

V Interp::getattr_opt(const V &obj, const std::string &name) {
    switch (obj->t) {
        case T::Instance: {
            auto *o = (InstO *)obj.get();
            ClassO *c = o->klass();
            V cattr = c->lookup(name);
            if (cattr && cattr->t == T::Property) return bind(cattr, obj);
            auto it = o->attrs.find(name);
            if (it != o->attrs.end()) return it->second;
            if (cattr) return bind(cattr, obj);
            if (name == "__class__") return o->cls;
            if (name == "__dict__") {
                V d = mk_dict();
                for (auto &kv : o->attrs) dval(d).set(*this, mk_str(kv.first), kv.second);
                return d;
            }
            if (c->exc && name == "__traceback__") return None;
            if (V ga = c->lookup("__getattr__")) {
                try {
                    return call(bind(ga, obj), {mk_str(name)});
                } catch (PyErr &e) {
                    if (isinstance(e.exc, exc["AttributeError"])) return nullptr;
                    throw;
                }
            }
            return nullptr;
        }
        case T::Class: {
            auto *c = (ClassO *)obj.get();
            V v = c->lookup(name);
            if (v) {
                if (v->t == T::StaticMethod) return ((WrapO *)v.get())->f;
                if (v->t == T::ClassMethod) return std::make_shared<MethodO>(((WrapO *)v.get())->f, obj);
                return v;
            }
            if (name == "__name__" || name == "__qualname__") return mk_str(c->name);
            if (name == "__bases__") {
                std::vector<V> b(c->bases);
                return mk_tuple(b);
            }
            if (name == "__mro__") {
                std::vector<V> m;
                for (auto *k : c->mro) m.push_back(k == c ? obj : nullptr);
                // the classes of the mro are kept alive by their subclasses: find them through the bases
                std::vector<V> all{obj};
                for (size_t i = 0; i < all.size(); i++)
                    for (auto &b : ((ClassO *)all[i].get())->bases) all.push_back(b);
                for (size_t i = 0; i < m.size(); i++)
                    for (auto &a : all)
                        if (a.get() == c->mro[i]) m[i] = a;
                return mk_tuple(m);
            }
            if (name == "__doc__") return None;
            if (name == "__dict__") {
                V d = mk_dict();
                for (auto &kv : c->dict) dval(d).set(*this, mk_str(kv.first), kv.second);
                return d;
            }
            // the methods of the built-in types, taking self first: str.upper("a"), dict.fromkeys(...)
            for (ClassO *k : c->mro) {
                if (k->builtin == T::Instance) continue;
                auto tm = methods.find((int)k->builtin);
                if (tm == methods.end()) continue;
                auto m = tm->second.find(name);
                if (m == tm->second.end()) continue;
                if (name == "fromkeys" && k->builtin == T::Dict) return mk_builtin("fromkeys", [f = m->second](Interp &in, Args &a) { return f(in, a); });
                return mk_builtin(name, [f = m->second, cname = k->name, name](Interp &in, Args &a) {
                    if (a.pos.empty()) in.type_error("unbound method " + cname + "." + name + "() needs an argument");
                    return f(in, a);  // self is the first argument, as the methods take it
                });
            }
            return nullptr;
        }
        case T::Module: {
            auto *m = (ModuleO *)obj.get();
            auto it = m->scope->vars.find(name);
            if (it != m->scope->vars.end()) return it->second;
            if (name == "__name__") return mk_str(m->name);
            if (name == "__dict__") {
                V d = mk_dict();
                for (auto &kv : m->scope->vars) dval(d).set(*this, mk_str(kv.first), kv.second);
                return d;
            }
            return nullptr;
        }
        case T::Func: {
            auto *f = (FuncO *)obj.get();
            auto it = f->attrs.find(name);
            if (it != f->attrs.end()) return it->second;
            if (name == "__name__") return mk_str(f->name);
            if (name == "__qualname__") return mk_str(f->qualname);
            if (name == "__module__") return mk_str(f->globals->module_name);
            if (name == "__doc__") {
                auto &body = f->info->body;
                if (!body.empty() && body[0]->k == K::ExprS && body[0]->a->k == K::Const && body[0]->a->v->t == T::Str) return body[0]->a->v;
                return None;
            }
            if (name == "__defaults__") return f->defaults.empty() ? None : mk_tuple(f->defaults);
            return nullptr;
        }
        case T::Builtin:
            if (name == "__name__" || name == "__qualname__") return mk_str(((BuiltinO *)obj.get())->name);
            if (name == "__self__") return ((BuiltinO *)obj.get())->self ? ((BuiltinO *)obj.get())->self : None;
            if (name == "__doc__") return None;
            return nullptr;
        case T::Method: {
            auto *m = (MethodO *)obj.get();
            if (name == "__self__") return m->self;
            if (name == "__func__") return m->fn;
            return getattr_opt(m->fn, name);
        }
        case T::Super: {
            auto *s = (SuperO *)obj.get();
            ClassO *start = (ClassO *)s->cls.get();
            ClassO *of = s->obj->t == T::Class ? (ClassO *)s->obj.get() : cls_of(s->obj);
            bool after = false;
            for (ClassO *k : of->mro) {
                if (!after) {
                    after = k == start;
                    continue;
                }
                auto it = k->dict.find(name);
                if (it != k->dict.end()) {
                    V v = it->second;
                    if (s->obj->t == T::Class) {
                        if (v->t == T::ClassMethod) return std::make_shared<MethodO>(((WrapO *)v.get())->f, s->obj);
                        if (v->t == T::StaticMethod) return ((WrapO *)v.get())->f;
                        return v;
                    }
                    return bind(v, s->obj);
                }
            }
            return nullptr;
        }
        case T::Property: {
            auto *p = (PropertyO *)obj.get();
            if (name == "fget") return p->fget ? p->fget : None;
            if (name == "fset") return p->fset ? p->fset : None;
            if (name == "setter" || name == "getter" || name == "deleter") {
                V self = obj;
                return mk_builtin(name, [self, name](Interp &in, Args &a) -> V {
                    if (a.pos.size() != 1) in.type_error(name + "() takes exactly one argument");
                    auto *old = (PropertyO *)self.get();
                    auto np = std::make_shared<PropertyO>();
                    np->fget = old->fget, np->fset = old->fset, np->fdel = old->fdel;
                    (name == "setter" ? np->fset : name == "getter" ? np->fget : np->fdel) = a.pos[0];
                    return np;
                });
            }
            return nullptr;
        }
        case T::Range: {
            auto *r = (RangeO *)obj.get();
            if (name == "start") return mk_int(r->start);
            if (name == "stop") return mk_int(r->stop);
            if (name == "step") return mk_int(r->step);
            break;
        }
        case T::Slice: {
            auto *s = (SliceO *)obj.get();
            if (name == "start") return s->start;
            if (name == "stop") return s->stop;
            if (name == "step") return s->step;
            break;
        }
        case T::Int: case T::Bool:
            if (name == "real" || name == "numerator") return mk_int(to_int(obj));
            if (name == "imag") return mk_int(0);
            if (name == "denominator") return mk_int(1);
            break;
        case T::Float:
            if (name == "real") return obj;
            if (name == "imag") return mk_float(0);
            break;
        case T::File:
            if (name == "name") return mk_str(((FileO *)obj.get())->path);
            if (name == "mode") return mk_str(((FileO *)obj.get())->mode);
            if (name == "closed") return mk_bool(((FileO *)obj.get())->closed);
            break;
        default: break;
    }
    if (name == "__class__") return type_of(obj);
    // the methods of the built-in types
    T t = obj->t == T::Bool ? T::Int : obj->t;
    auto tm = methods.find((int)t);
    if (tm != methods.end()) {
        auto m = tm->second.find(name);
        if (m != tm->second.end()) return mk_builtin(name, m->second, obj);
    }
    if (name == "__doc__") return None;
    return nullptr;
}

V Interp::getattr(const V &obj, const std::string &name) {
    V v = getattr_opt(obj, name);
    if (v) return v;
    if (obj->t == T::Module) raise("AttributeError", "module '" + ((ModuleO *)obj.get())->name + "' has no attribute '" + name + "'");
    if (obj->t == T::Class) raise("AttributeError", "type object '" + ((ClassO *)obj.get())->name + "' has no attribute '" + name + "'");
    raise("AttributeError", "'" + type_name(obj) + "' object has no attribute '" + name + "'");
}

void Interp::setattr(const V &obj, const std::string &name, const V &val) {
    switch (obj->t) {
        case T::Instance: {
            auto *o = (InstO *)obj.get();
            ClassO *c = o->klass();
            V cattr = c->lookup(name);
            if (cattr && cattr->t == T::Property) {
                auto *p = (PropertyO *)cattr.get();
                if (!p->fset || p->fset->t == T::None) raise("AttributeError", "property '" + name + "' of '" + c->name + "' object has no setter");
                call(p->fset, {obj, val});
                return;
            }
            if (V sa = c->lookup("__setattr__")) {
                if (sa->t != T::Builtin) {
                    call(bind(sa, obj), {mk_str(name), val});
                    return;
                }
            }
            o->attrs[name] = val;
            return;
        }
        case T::Class: ((ClassO *)obj.get())->dict[name] = val; return;
        case T::Module: ((ModuleO *)obj.get())->scope->vars[name] = val; return;
        case T::Func: ((FuncO *)obj.get())->attrs[name] = val; return;
        default: break;
    }
    if (getattr_opt(obj, name)) raise("AttributeError", "'" + type_name(obj) + "' object attribute '" + name + "' is read-only");
    raise("AttributeError", "'" + type_name(obj) + "' object has no attribute '" + name + "'");
}

void Interp::delattr(const V &obj, const std::string &name) {
    switch (obj->t) {
        case T::Instance: {
            auto *o = (InstO *)obj.get();
            V cattr = o->klass()->lookup(name);
            if (cattr && cattr->t == T::Property) {
                auto *p = (PropertyO *)cattr.get();
                if (!p->fdel || p->fdel->t == T::None) raise("AttributeError", "property '" + name + "' of '" + o->klass()->name + "' object has no deleter");
                call(p->fdel, {obj});
                return;
            }
            if (o->attrs.erase(name)) return;
            break;
        }
        case T::Class:
            if (((ClassO *)obj.get())->dict.erase(name)) return;
            break;
        case T::Module:
            if (((ModuleO *)obj.get())->scope->vars.erase(name)) return;
            break;
        case T::Func:
            if (((FuncO *)obj.get())->attrs.erase(name)) return;
            break;
        default: break;
    }
    raise("AttributeError", "'" + type_name(obj) + "' object has no attribute '" + name + "'");
}

// ================= items =================

void Interp::slice_indices(const SliceO *s, int64_t n, int64_t &start, int64_t &stop, int64_t &step) {
    step = s->step->t == T::None ? 1 : to_int(s->step, "slice indices must be integers or None or have an __index__ method");
    if (step == 0) raise("ValueError", "slice step cannot be zero");
    int64_t lo = step < 0 ? -1 : 0, hi = step < 0 ? n - 1 : n;
    auto fix = [&](const V &v, int64_t def) {
        if (v->t == T::None) return def;
        int64_t x = to_int(v, "slice indices must be integers or None or have an __index__ method");
        if (x < 0) {
            x += n;
            if (x < lo) x = lo;
        } else if (x > hi)
            x = hi;
        return x;
    };
    start = fix(s->start, step < 0 ? hi : lo);
    stop = fix(s->stop, step < 0 ? lo : hi);
}

static std::vector<int64_t> slice_positions(Interp &in, const SliceO *s, int64_t n) {
    int64_t a, b, st;
    in.slice_indices(s, n, a, b, st);
    std::vector<int64_t> out;
    if (st > 0)
        for (int64_t i = a; i < b; i += st) out.push_back(i);
    else
        for (int64_t i = a; i > b; i += st) out.push_back(i);
    return out;
}

static int64_t index_of(Interp &in, const V &key, int64_t n, const char *what) {
    int64_t i = in.to_int(key, (std::string(what) + " indices must be integers or slices, not " + in.type_name(key)).c_str());
    if (i < 0) i += n;
    if (i < 0 || i >= n) in.raise("IndexError", std::string(what) + " index out of range");
    return i;
}

V Interp::getitem(const V &obj, const V &key) {
    switch (obj->t) {
        case T::List: case T::Tuple: {
            auto &xs = obj->t == T::List ? lval(obj) : tval(obj);
            const char *what = obj->t == T::List ? "list" : "tuple";
            if (key->t == T::Slice) {
                std::vector<V> o;
                for (int64_t i : slice_positions(*this, (SliceO *)key.get(), (int64_t)xs.size())) o.push_back(xs[i]);
                return obj->t == T::List ? mk_list(o) : mk_tuple(o);
            }
            return xs[index_of(*this, key, (int64_t)xs.size(), what)];
        }
        case T::Str: {
            auto *s = (StrO *)obj.get();
            int64_t n = (int64_t)s->chars();
            if (key->t == T::Slice) {
                int64_t a, b, st;
                slice_indices((SliceO *)key.get(), n, a, b, st);
                if (st == 1) return mk_str(s->sub(a, b > a ? b : a));
                std::string o;
                for (int64_t i : slice_positions(*this, (SliceO *)key.get(), n)) o += s->at(i);
                return mk_str(o);
            }
            if (key->t != T::Int && key->t != T::Bool && key->t != T::Instance) type_error("string indices must be integers, not '" + type_name(key) + "'");
            return mk_str(s->at(index_of(*this, key, n, "string")));
        }
        case T::Dict: {
            V v = dval(obj).get(*this, key);
            if (!v) throw PyErr{mk_exc(exc["KeyError"], {key})};
            return v;
        }
        case T::Range: {
            auto *r = (RangeO *)obj.get();
            int64_t n = r->len();
            if (key->t == T::Slice) {
                int64_t a, b, st;
                slice_indices((SliceO *)key.get(), n, a, b, st);
                return std::make_shared<RangeO>(r->start + a * r->step, r->start + b * r->step, r->step * st);
            }
            return mk_int(r->start + index_of(*this, key, n, "range object") * r->step);
        }
        case T::Instance:
            if (V f = special(obj, "__getitem__")) return call(f, {key});
            break;
        case T::Class: {
            auto *c = (ClassO *)obj.get();
            if (V f = c->lookup("__class_getitem__")) return call(bind(f, obj), {key});
            if (c->builtin != T::Instance) return obj;  // list[int]: only for type hints
            break;
        }
        default: break;
    }
    type_error("'" + type_name(obj) + "' object is not subscriptable");
}

void Interp::setitem(const V &obj, const V &key, const V &val) {
    switch (obj->t) {
        case T::List: {
            auto &xs = lval(obj);
            if (key->t == T::Slice) {
                auto *s = (SliceO *)key.get();
                std::vector<V> add = to_vec(val);
                int64_t a, b, st;
                slice_indices(s, (int64_t)xs.size(), a, b, st);
                if (st == 1) {
                    if (b < a) b = a;
                    xs.erase(xs.begin() + a, xs.begin() + b);
                    xs.insert(xs.begin() + a, add.begin(), add.end());
                    return;
                }
                auto pos = slice_positions(*this, s, (int64_t)xs.size());
                if (pos.size() != add.size())
                    raise("ValueError", "attempt to assign sequence of size " + std::to_string(add.size()) + " to extended slice of size " + std::to_string(pos.size()));
                for (size_t i = 0; i < pos.size(); i++) xs[pos[i]] = add[i];
                return;
            }
            xs[index_of(*this, key, (int64_t)xs.size(), "list assignment")] = val;
            return;
        }
        case T::Dict: dval(obj).set(*this, key, val); return;
        case T::Instance:
            if (V f = special(obj, "__setitem__")) {
                call(f, {key, val});
                return;
            }
            break;
        default: break;
    }
    type_error("'" + type_name(obj) + "' object does not support item assignment");
}

void Interp::delitem(const V &obj, const V &key) {
    switch (obj->t) {
        case T::List: {
            auto &xs = lval(obj);
            if (key->t == T::Slice) {
                auto pos = slice_positions(*this, (SliceO *)key.get(), (int64_t)xs.size());
                std::sort(pos.begin(), pos.end());
                for (size_t i = pos.size(); i-- > 0;) xs.erase(xs.begin() + pos[i]);
                return;
            }
            xs.erase(xs.begin() + index_of(*this, key, (int64_t)xs.size(), "list assignment"));
            return;
        }
        case T::Dict:
            if (!dval(obj).erase(*this, key)) throw PyErr{mk_exc(exc["KeyError"], {key})};
            return;
        case T::Instance:
            if (V f = special(obj, "__delitem__")) {
                call(f, {key});
                return;
            }
            break;
        default: break;
    }
    type_error("'" + type_name(obj) + "' object doesn't support item deletion");
}

// ================= calls =================

V Interp::call(const V &f, std::vector<V> pos) {
    Args a(std::move(pos));
    return call(f, a);
}

V Interp::call_method(const V &obj, const std::string &name, std::vector<V> pos) { return call(getattr(obj, name), std::move(pos)); }

V Interp::call(const V &f, Args &a) {
    switch (f->t) {
        case T::Func: return call_function((FuncO *)f.get(), a, f);
        case T::Builtin: {
            auto *b = (BuiltinO *)f.get();
            check_stack();
            if (b->self) a.pos.insert(a.pos.begin(), b->self);
            return b->fn(*this, a);
        }
        case T::Method: {
            auto *m = (MethodO *)f.get();
            a.pos.insert(a.pos.begin(), m->self);
            return call(m->fn, a);
        }
        case T::Class: {
            auto *c = (ClassO *)f.get();
            if (c->ctor) return c->ctor(*this, a);
            if (c->builtin != T::Instance) {
                // a class made from a built-in type: the constructor of the first built-in base
                for (ClassO *k : c->mro)
                    if (k->ctor) return k->ctor(*this, a);
            }
            V inst = std::make_shared<InstO>(f);
            if (V init = c->lookup("__init__")) {
                V r = call(bind(init, inst), a);
                if (r->t != T::None) type_error("__init__() should return None, not '" + type_name(r) + "'");
            } else if (!a.pos.empty() || !a.kw.empty())
                type_error(c->name + "() takes no arguments");
            return inst;
        }
        case T::Instance:
            if (V c = special(f, "__call__")) return call(c, a);
            break;
        case T::StaticMethod: return call(((WrapO *)f.get())->f, a);
        default: break;
    }
    type_error("'" + type_name(f) + "' object is not callable");
}

// ================= iteration =================

namespace {

struct FnIter : IterO {
    std::function<bool(Interp &, V &)> f;
    const char *k;
    bool done = false;
    FnIter(std::function<bool(Interp &, V &)> f, const char *k) : f(std::move(f)), k(k) {}
    bool next(Interp &in, V &out) override {
        if (done) return false;
        if (f(in, out)) return true;
        done = true;
        f = nullptr;
        return false;
    }
    const char *kind() const override { return k; }
};

}  // namespace

V Interp::mk_iter(std::function<bool(Interp &, V &)> next, const char *kind) { return std::make_shared<FnIter>(std::move(next), kind); }

V Interp::iter(const V &v) {
    switch (v->t) {
        case T::Iter: return v;
        case T::List: {
            size_t i = 0;
            return mk_iter([v, i](Interp &, V &out) mutable {
                auto &xs = lval(v);
                if (i >= xs.size()) return false;
                out = xs[i++];
                return true;
            }, "list_iterator");
        }
        case T::Tuple: {
            size_t i = 0;
            return mk_iter([v, i](Interp &, V &out) mutable {
                auto &xs = tval(v);
                if (i >= xs.size()) return false;
                out = xs[i++];
                return true;
            }, "tuple_iterator");
        }
        case T::Str: {
            size_t i = 0;
            return mk_iter([v, i](Interp &in, V &out) mutable {
                const std::string &s = sval(v);
                if (i >= s.size()) return false;
                size_t a = i;
                uint32_t cp;
                utf8_next(s, i, cp);
                out = in.mk_str(s.substr(a, i - a));
                return true;
            }, "str_iterator");
        }
        case T::Dict: case T::Set: case T::View: {
            int kind = v->t == T::View ? ((ViewO *)v.get())->kind : 0;
            const Dict &d = v->t == T::Dict ? dval(v) : v->t == T::Set ? setval(v) : dval(((ViewO *)v.get())->dict);
            V owner = v->t == T::View ? ((ViewO *)v.get())->dict : v;
            size_t i = 0, size = d.size();
            const char *name = v->t == T::Set ? "set_iterator" : kind == 0 ? "dict_keyiterator" : kind == 1 ? "dict_valueiterator" : "dict_itemiterator";
            return mk_iter([owner, &d, i, size, kind](Interp &in, V &out) mutable {
                if (d.size() != size) in.raise("RuntimeError", "dictionary changed size during iteration");
                while (i < d.items.size() && !d.items[i].k) i++;
                if (i >= d.items.size()) return false;
                auto &e = d.items[i++];
                out = kind == 0 ? e.k : kind == 1 ? e.v : in.mk_tuple({e.k, e.v});
                return true;
            }, name);
        }
        case T::Range: {
            auto *r = (RangeO *)v.get();
            int64_t cur = r->start, step = r->step, left = r->len();
            return mk_iter([v, cur, step, left](Interp &in, V &out) mutable {
                if (left <= 0) return false;
                out = in.mk_int(cur);
                cur += step;
                left--;
                return true;
            }, "range_iterator");
        }
        case T::File: {
            return mk_iter([v](Interp &in, V &out) {
                V line = in.call_method(v, "readline");
                if (sval(line).empty()) return false;
                out = line;
                return true;
            }, "file_iterator");
        }
        case T::Instance: {
            if (V f = special(v, "__iter__")) {
                V it = call(f);
                if (it->t == T::Iter) return it;
                if (!special(it, "__next__")) type_error("iter() returned non-iterator of type '" + type_name(it) + "'");
                return it;
            }
            if (V g = special(v, "__getitem__")) {
                int64_t i = 0;
                return mk_iter([g, i](Interp &in, V &out) mutable {
                    try {
                        out = in.call(g, {in.mk_int(i++)});
                        return true;
                    } catch (PyErr &e) {
                        if (in.isinstance(e.exc, in.exc["IndexError"]) || in.isinstance(e.exc, in.exc["StopIteration"])) return false;
                        throw;
                    }
                }, "iterator");
            }
            break;
        }
        default: break;
    }
    type_error("'" + type_name(v) + "' object is not iterable");
}

bool Interp::next(const V &it, V &out) {
    if (it->t == T::Iter) return ((IterO *)it.get())->next(*this, out);
    V f = special(it, "__next__");
    if (!f) type_error("'" + type_name(it) + "' object is not an iterator");
    try {
        out = call(f);
        return true;
    } catch (PyErr &e) {
        if (isinstance(e.exc, exc["StopIteration"])) return false;
        throw;
    }
}

std::vector<V> Interp::to_vec(const V &v) {
    if (v->t == T::List) return lval(v);
    if (v->t == T::Tuple) return tval(v);
    std::vector<V> out;
    V it = iter(v), x;
    while (next(it, x)) {
        out.push_back(x);
        if ((out.size() & 1023) == 0 && host.interrupted()) raise("KeyboardInterrupt", "");
    }
    return out;
}

int64_t Interp::len(const V &v) {
    switch (v->t) {
        case T::Str: return (int64_t)((StrO *)v.get())->chars();
        case T::List: return (int64_t)lval(v).size();
        case T::Tuple: return (int64_t)tval(v).size();
        case T::Dict: return (int64_t)dval(v).size();
        case T::Set: return (int64_t)setval(v).size();
        case T::Range: return ((RangeO *)v.get())->len();
        case T::View: return (int64_t)dval(((ViewO *)v.get())->dict).size();
        case T::Instance:
            if (V f = special(v, "__len__")) {
                int64_t n = to_int(call(f));
                if (n < 0) raise("ValueError", "__len__() should return >= 0");
                return n;
            }
            break;
        default: break;
    }
    type_error("object of type '" + type_name(v) + "' has no len()");
}

bool Interp::contains(const V &c, const V &x) {
    switch (c->t) {
        case T::List: case T::Tuple: {
            auto &xs = c->t == T::List ? lval(c) : tval(c);
            for (size_t i = 0; i < xs.size(); i++)
                if (eq(xs[i], x)) return true;
            return false;
        }
        case T::Str:
            if (x->t != T::Str) type_error("'in <string>' requires string as left operand, not " + type_name(x));
            return sval(c).find(sval(x)) != std::string::npos;
        case T::Dict: return dval(c).has(*this, x);
        case T::Set: return setval(c).has(*this, x);
        case T::Range: {
            auto *r = (RangeO *)c.get();
            if (x->t == T::Int || x->t == T::Bool || (x->t == T::Float && std::floor(fval(x)) == fval(x))) {
                int64_t v = x->t == T::Float ? (int64_t)fval(x) : to_int(x);
                if (r->step > 0 ? (v < r->start || v >= r->stop) : (v > r->start || v <= r->stop)) return false;
                return (v - r->start) % r->step == 0;
            }
            return false;
        }
        case T::View: {
            auto *w = (ViewO *)c.get();
            if (w->kind == 0) return dval(w->dict).has(*this, x);
            if (w->kind == 2) {
                if (x->t != T::Tuple || tval(x).size() != 2) return false;
                V v = dval(w->dict).get(*this, tval(x)[0]);
                return v && eq(v, tval(x)[1]);
            }
            break;
        }
        case T::Instance:
            if (V f = special(c, "__contains__")) return truthy(call(f, {x}));
            break;
        default: break;
    }
    if (c->t != T::Instance && c->t != T::Iter && c->t != T::View && c->t != T::File) type_error("argument of type '" + type_name(c) + "' is not iterable");
    V it = iter(c), y;
    while (next(it, y))
        if (eq(y, x)) return true;
    return false;
}

int64_t Interp::to_int(const V &v, const char *what) {
    if (v->t == T::Int) return ival(v);
    if (v->t == T::Bool) return ((BoolO *)v.get())->v;
    if (v->t == T::Instance)
        if (V f = special(v, "__index__")) return to_int(call(f));
    if (what) type_error(what);
    type_error("'" + type_name(v) + "' object cannot be interpreted as an integer");
}

double Interp::to_float(const V &v) {
    if (v->t == T::Float) return fval(v);
    if (v->t == T::Int) return (double)ival(v);
    if (v->t == T::Bool) return ((BoolO *)v.get())->v;
    if (v->t == T::Instance) {
        if (V f = special(v, "__float__")) return to_float(call(f));
        if (V f = special(v, "__index__")) return (double)to_int(call(f));
    }
    type_error("must be real number, not " + type_name(v));
}

// ================= output =================

void Interp::out(const std::string &s) {
    out_buf += s;
    if (out_buf.size() > 8192 || s.find('\n') != std::string::npos) flush();
}

void Interp::flush() {
    if (out_buf.empty()) return;
    host.write_out(out_buf);
    out_buf.clear();
}

}  // namespace py
