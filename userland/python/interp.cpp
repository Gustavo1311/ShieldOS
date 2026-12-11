// Shield OS - Python: running the syntax tree (expressions, statements, functions, classes, imports), the
// tracebacks and the interactive mode.
#include "core.h"

#include <algorithm>
#include <stdexcept>
#include <cerrno>
#include <cstring>
#include <pthread.h>

namespace py {

// ================= the interpreter =================

Interp::Interp(Host &h, const std::vector<std::string> &av) : host(h), argv(av) {
    None = std::make_shared<SimpleO>(T::None);
    NotImpl = std::make_shared<SimpleO>(T::NotImpl);
    Ellipsis = std::make_shared<SimpleO>(T::Ellipsis);
    True = std::make_shared<BoolO>(true);
    False = std::make_shared<BoolO>(false);
    for (int i = 0; i < 262; i++) small_ints[i] = std::make_shared<IntO>(i - 5);
    empty_str = std::make_shared<StrO>("");
    empty_tuple = std::make_shared<TupleO>();
    rng.seed(host.random_seed());
    // the end of the stack of this thread, with room below the limit to unwind
    pthread_attr_t at;
    if (pthread_getattr_np(pthread_self(), &at) == 0) {
        void *base = nullptr;
        size_t size = 0;
        if (pthread_attr_getstack(&at, &base, &size) == 0 && base && size) {
            size_t margin = std::max<size_t>(64 * 1024, std::min<size_t>(512 * 1024, size / 4));
            stack_limit = (char *)base + margin;
        }
        pthread_attr_destroy(&at);
    }
    init_types();
    init_methods();
    init_builtins();
}

Interp::~Interp() {
    // the objects point at each other (classes, functions and their scopes): break the cycles we know of
    for (auto &m : modules)
        if (m.second->t == T::Module) ((ModuleO *)m.second.get())->scope->vars.clear();
    modules.clear();
}

// ================= names =================

static const FuncInfo *code_of(Frame &f) { return f.code; }

V Interp::lookup(const std::string &name, Frame &f, Node *at) {
    const FuncInfo *c = code_of(f);
    if (c && !c->is_class) {
        if (c->globals.count(name)) {
            auto it = f.globals->vars.find(name);
            if (it != f.globals->vars.end()) return it->second;
            goto builtin;
        }
        if (c->locals.count(name)) {
            auto it = f.scope->vars.find(name);
            if (it != f.scope->vars.end()) return it->second;
            raise("UnboundLocalError", "cannot access local variable '" + name + "' where it is not associated with a value");
        }
    }
    for (Scope *s = f.scope.get(); s; s = s->parent.get()) {
        auto it = s->vars.find(name);
        if (it != s->vars.end()) return it->second;
    }
builtin:
    auto b = builtins.find(name);
    if (b != builtins.end()) return b->second;
    (void)at;
    raise("NameError", "name '" + name + "' is not defined");
}

static Scope *nonlocal_scope(Frame &f, const std::string &name) {
    for (Scope *s = f.scope->parent.get(); s && s != f.globals.get(); s = s->parent.get())
        if (s->code && !s->is_class && (s->code->locals.count(name) || s->vars.count(name))) return s;
    return nullptr;
}

void Interp::store(const std::string &name, const V &val, Frame &f) {
    if (const FuncInfo *c = code_of(f)) {
        if (c->globals.count(name)) {
            f.globals->vars[name] = val;
            return;
        }
        if (c->nonlocals.count(name)) {
            Scope *s = nonlocal_scope(f, name);
            if (!s) raise("SyntaxError", "no binding for nonlocal '" + name + "' found");
            s->vars[name] = val;
            return;
        }
    }
    f.scope->vars[name] = val;
}

void Interp::erase_name(const std::string &name, Frame &f) {
    Scope *s = f.scope.get();
    if (const FuncInfo *c = code_of(f)) {
        if (c->globals.count(name)) s = f.globals.get();
        else if (c->nonlocals.count(name)) s = nonlocal_scope(f, name);
    }
    if (!s || !s->vars.erase(name)) raise("NameError", "name '" + name + "' is not defined");
}

// ================= expressions =================

static V make_slice(Interp &in, Node *n, Frame &f) {
    V a = n->a ? in.eval(n->a.get(), f) : in.None;
    V b = n->b ? in.eval(n->b.get(), f) : in.None;
    V c = n->c ? in.eval(n->c.get(), f) : in.None;
    return std::make_shared<SliceO>(a, b, c);
}

static void elements(Interp &in, const std::vector<NP> &xs, Frame &f, std::vector<V> &out) {
    for (auto &x : xs) {
        if (x->k == K::Starred) {
            auto more = in.to_vec(in.eval(x->a.get(), f));
            out.insert(out.end(), more.begin(), more.end());
        } else
            out.push_back(in.eval(x.get(), f));
    }
}

V Interp::eval(Node *n, Frame &f) {
    switch (n->k) {
        case K::Const: return n->v;
        case K::Name: return lookup(n->s, f, n);
        case K::Attr: return getattr(eval(n->a.get(), f), n->s);
        case K::Subscript: {
            V obj = eval(n->a.get(), f);
            V key = n->b->k == K::Slice ? make_slice(*this, n->b.get(), f) : eval(n->b.get(), f);
            return getitem(obj, key);
        }
        case K::Slice: return make_slice(*this, n, f);
        case K::Call: {
            V fn = eval(n->a.get(), f);
            Args a;
            elements(*this, n->xs, f, a.pos);
            for (size_t i = 0; i < n->ys.size(); i++) {
                V v = eval(n->ys[i].get(), f);
                if (n->names[i].empty()) {
                    if (v->t != T::Dict) {
                        if (v->t == T::Instance && getattr_opt(v, "keys")) {
                            for (auto &k : to_vec(call_method(v, "keys"))) {
                                if (k->t != T::Str) type_error("keywords must be strings");
                                a.kw.push_back({sval(k), getitem(v, k)});
                            }
                            continue;
                        }
                        type_error("argument after ** must be a mapping, not " + type_name(v));
                    }
                    for (auto &e : dval(v).entries()) {
                        if (e.first->t != T::Str) type_error("keywords must be strings");
                        for (auto &k : a.kw)
                            if (k.first == sval(e.first)) type_error("got multiple values for keyword argument '" + sval(e.first) + "'");
                        a.kw.push_back({sval(e.first), e.second});
                    }
                } else
                    a.kw.push_back({n->names[i], v});
            }
            f.line = n->line;
            return call(fn, a);
        }
        case K::BinOp: {
            V a = eval(n->a.get(), f);
            V b = eval(n->b.get(), f);
            return binop(n->op, a, b);
        }
        case K::UnaryOp: return unop(n->op, eval(n->a.get(), f));
        case K::BoolOp: {
            V v;
            for (auto &x : n->xs) {
                v = eval(x.get(), f);
                bool t = truthy(v);
                if (n->op == O_LAND ? !t : t) return v;
            }
            return v;
        }
        case K::Compare: {
            V left = eval(n->a.get(), f), r;
            for (size_t i = 0; i < n->xs.size(); i++) {
                V right = eval(n->xs[i].get(), f);
                r = compare(n->ops[i], left, right);
                if (i + 1 < n->xs.size() && !truthy(r)) return r;
                left = right;
            }
            return r;
        }
        case K::IfExp: return truthy(eval(n->a.get(), f)) ? eval(n->b.get(), f) : eval(n->c.get(), f);
        case K::Lambda: return make_function(n, n->fn, f, "<lambda>");
        case K::List: {
            std::vector<V> v;
            elements(*this, n->xs, f, v);
            return mk_list(std::move(v));
        }
        case K::Tuple: {
            std::vector<V> v;
            elements(*this, n->xs, f, v);
            return mk_tuple(std::move(v));
        }
        case K::Set: {
            std::vector<V> v;
            elements(*this, n->xs, f, v);
            V s = mk_set();
            for (auto &x : v) setval(s).set(*this, x, None);
            return s;
        }
        case K::Dict: {
            V d = mk_dict();
            for (size_t i = 0; i < n->xs.size(); i++) {
                if (!n->xs[i]) {
                    V m = eval(n->ys[i].get(), f);
                    if (m->t != T::Dict) type_error("'" + type_name(m) + "' object is not a mapping");
                    for (auto &e : dval(m).entries()) dval(d).set(*this, e.first, e.second);
                    continue;
                }
                V k = eval(n->xs[i].get(), f);
                V v = eval(n->ys[i].get(), f);
                dval(d).set(*this, k, v);
            }
            return d;
        }
        case K::ListComp: case K::SetComp: case K::DictComp: case K::GenExp: return comprehension(n, f);
        case K::FStr: {
            std::string o;
            for (auto &part : n->xs) {
                if (part->k == K::Const) {
                    o += sval(part->v);
                    continue;
                }
                V v = eval(part->a.get(), f);
                if (part->op == 'r' || part->op == 'a') v = mk_str(repr(v));
                else if (part->op == 's') v = mk_str(str(v));
                std::string spec = part->b ? sval(eval(part->b.get(), f)) : "";
                o += format(v, spec);
            }
            return mk_str(o);
        }
        case K::Starred: type_error("can't use starred expression here");
        case K::NamedExpr: {
            V v = eval(n->a.get(), f);
            Scope *s = f.scope.get();
            while (s->is_comp && s->parent) s = s->parent.get();
            if (s == f.scope.get()) store(n->s, v, f);
            else s->vars[n->s] = v;
            return v;
        }
        default: break;
    }
    raise("SystemError", "unknown expression");
}

void Interp::assign(Node *t, const V &val, Frame &f) {
    switch (t->k) {
        case K::Name: store(t->s, val, f); return;
        case K::Attr: setattr(eval(t->a.get(), f), t->s, val); return;
        case K::Subscript: {
            V obj = eval(t->a.get(), f);
            V key = t->b->k == K::Slice ? make_slice(*this, t->b.get(), f) : eval(t->b.get(), f);
            setitem(obj, key, val);
            return;
        }
        case K::Tuple: case K::List: {
            std::vector<V> items;
            if (val->t == T::List || val->t == T::Tuple) items = val->t == T::List ? lval(val) : tval(val);
            else {
                if (val->t != T::Instance && val->t != T::Iter && val->t != T::Str && val->t != T::Dict && val->t != T::Set &&
                    val->t != T::Range && val->t != T::View && val->t != T::File)
                    type_error("cannot unpack non-iterable " + type_name(val) + " object");
                items = to_vec(val);
            }
            size_t n = t->xs.size();
            int star = -1;
            for (size_t i = 0; i < n; i++)
                if (t->xs[i]->k == K::Starred) star = (int)i;
            if (star < 0) {
                if (items.size() > n) raise("ValueError", "too many values to unpack (expected " + std::to_string(n) + ")");
                if (items.size() < n)
                    raise("ValueError", "not enough values to unpack (expected " + std::to_string(n) + ", got " + std::to_string(items.size()) + ")");
                for (size_t i = 0; i < n; i++) assign(t->xs[i].get(), items[i], f);
                return;
            }
            if (items.size() < n - 1)
                raise("ValueError", "not enough values to unpack (expected at least " + std::to_string(n - 1) + ", got " + std::to_string(items.size()) + ")");
            size_t after = n - star - 1;
            for (int i = 0; i < star; i++) assign(t->xs[i].get(), items[i], f);
            std::vector<V> mid(items.begin() + star, items.end() - after);
            assign(t->xs[star]->a.get(), mk_list(mid), f);
            for (size_t i = 0; i < after; i++) assign(t->xs[star + 1 + i].get(), items[items.size() - after + i], f);
            return;
        }
        case K::Starred: raise("SyntaxError", "starred assignment target must be in a list or tuple");
        default: raise("SyntaxError", "cannot assign to expression");
    }
}

V Interp::comprehension(Node *n, Frame &f) {
    auto scope = std::make_shared<Scope>();
    scope->parent = f.scope->is_class ? f.scope->parent : f.scope;
    scope->code = n->fn.get();
    scope->is_comp = true;
    Frame cf;
    cf.scope = scope;
    cf.globals = f.globals;
    cf.code = n->fn.get();
    cf.fn = f.fn;
    cf.self_arg = f.self_arg;
    cf.file = f.file;
    cf.name = f.name;
    cf.line = f.line;
    V first = eval(n->xs[0]->b.get(), f);
    V out = n->k == K::SetComp ? mk_set() : n->k == K::DictComp ? mk_dict() : mk_list();
    size_t count = 0;
    std::function<void(size_t, const V &)> gen = [&](size_t i, const V &iterable) {
        Node *g = n->xs[i].get();
        V it = iter(iterable), x;
        while (next(it, x)) {
            if ((++count & 4095) == 0 && host.interrupted()) raise("KeyboardInterrupt", "");
            assign(g->a.get(), x, cf);
            bool ok = true;
            for (auto &c : g->xs)
                if (!truthy(eval(c.get(), cf))) {
                    ok = false;
                    break;
                }
            if (!ok) continue;
            if (i + 1 < n->xs.size()) {
                gen(i + 1, eval(n->xs[i + 1]->b.get(), cf));
                continue;
            }
            if (n->k == K::DictComp) {
                V k = eval(n->a.get(), cf);
                dval(out).set(*this, k, eval(n->b.get(), cf));
            } else if (n->k == K::SetComp)
                setval(out).set(*this, eval(n->a.get(), cf), None);
            else
                lval(out).push_back(eval(n->a.get(), cf));
        }
    };
    gen(0, first);
    if (n->k == K::GenExp) {
        // computed at once (this Python has no generators): an iterator over the values
        size_t i = 0;
        return mk_iter([out, i](Interp &, V &v) mutable {
            auto &xs = lval(out);
            if (i >= xs.size()) return false;
            v = xs[i++];
            return true;
        }, "generator");
    }
    return out;
}

// ================= functions and classes =================

V Interp::make_function(Node *n, const std::shared_ptr<FuncInfo> &info, Frame &f, const std::string &name) {
    auto fn = std::make_shared<FuncO>();
    fn->info = info;
    fn->name = name;
    if (f.code && f.code->is_class) fn->qualname = f.name + "." + name;
    else if (f.fn && f.code && !f.code->is_comp) fn->qualname = f.fn->qualname + ".<locals>." + name;
    else if (f.fn) fn->qualname = f.fn->qualname + ".<locals>." + name;
    else fn->qualname = name;
    fn->defaults.resize(info->n_normal);
    for (size_t i = 0; i < info->params.size(); i++) {
        auto &p = info->params[i];
        if (!p.def) continue;
        V v = eval(p.def.get(), f);
        if (p.kind == P_NORMAL) fn->defaults[i] = v;
        else fn->kwdefaults[p.name] = v;
    }
    fn->closure = f.scope->is_class ? f.scope->parent : f.scope;
    fn->globals = f.globals;
    if (f.scope->is_class) fn->owner = f.scope->klass;
    else if (f.fn) fn->owner = f.fn->owner;
    (void)n;
    return fn;
}

V Interp::call_function(FuncO *fn, Args &a, const V &fnref) {
    check_stack();
    if (depth >= max_depth) raise("RecursionError", "maximum recursion depth exceeded");
    if ((depth & 15) == 0 && host.interrupted()) raise("KeyboardInterrupt", "");
    FuncInfo &info = *fn->info;
    auto scope = std::make_shared<Scope>();
    scope->parent = fn->closure;
    scope->code = &info;
    auto &vars = scope->vars;
    const std::string &fname = fn->name;
    size_t np = (size_t)info.n_normal;
    // positional arguments
    size_t given = a.pos.size();
    for (size_t i = 0; i < std::min(given, np); i++) vars[info.params[i].name] = a.pos[i];
    if (given > np) {
        if (info.star < 0) {
            size_t least = 0;
            for (size_t i = 0; i < np; i++)
                if (!fn->defaults[i]) least++;
            std::string want = least == np ? std::to_string(np) : "from " + std::to_string(least) + " to " + std::to_string(np);
            type_error(fname + "() takes " + want + " positional argument" + (np == 1 && least == np ? "" : "s") + " but " +
                       std::to_string(given) + (given == 1 ? " was" : " were") + " given");
        }
        vars[info.params[info.star].name] = mk_tuple(std::vector<V>(a.pos.begin() + np, a.pos.end()));
    } else if (info.star >= 0)
        vars[info.params[info.star].name] = empty_tuple;
    V extra;
    if (info.dstar >= 0) {
        extra = mk_dict();
        vars[info.params[info.dstar].name] = extra;
    }
    for (auto &kv : a.kw) {
        int found = -1;
        for (size_t i = 0; i < info.params.size(); i++)
            if ((info.params[i].kind == P_NORMAL || info.params[i].kind == P_KWONLY) && info.params[i].name == kv.first) found = (int)i;
        if (found < 0) {
            if (!extra) type_error(fname + "() got an unexpected keyword argument '" + kv.first + "'");
            dval(extra).set(*this, mk_str(kv.first), kv.second);
            continue;
        }
        if (vars.count(kv.first)) type_error(fname + "() got multiple values for argument '" + kv.first + "'");
        vars[kv.first] = kv.second;
    }
    // defaults, and what is missing
    std::vector<std::string> missing;
    for (size_t i = 0; i < np; i++) {
        const std::string &pn = info.params[i].name;
        if (vars.count(pn)) continue;
        if (fn->defaults[i]) vars[pn] = fn->defaults[i];
        else missing.push_back(pn);
    }
    auto complain = [&](const char *kind) {
        std::string list;
        for (size_t i = 0; i < missing.size(); i++)
            list += (i ? (i + 1 == missing.size() ? (missing.size() > 2 ? ", and " : " and ") : ", ") : "") + quote_str(missing[i]);
        type_error(fname + "() missing " + std::to_string(missing.size()) + " required " + kind + " argument" + (missing.size() > 1 ? "s" : "") + ": " + list);
    };
    if (!missing.empty()) complain("positional");
    for (auto &p : info.params) {
        if (p.kind != P_KWONLY || vars.count(p.name)) continue;
        auto d = fn->kwdefaults.find(p.name);
        if (d != fn->kwdefaults.end()) vars[p.name] = d->second;
        else missing.push_back(p.name);
    }
    if (!missing.empty()) complain("keyword-only");

    Frame fr;
    fr.scope = scope;
    fr.globals = fn->globals;
    fr.code = &info;
    fr.fn = fn;
    if (np > 0 || info.star >= 0) {
        auto it = vars.find(np > 0 ? info.params[0].name : info.params[info.star].name);
        if (it != vars.end()) fr.self_arg = np > 0 ? it->second : (tval(it->second).empty() ? nullptr : tval(it->second)[0]);
    }
    fr.file = info.filename;
    fr.name = info.name;
    fr.line = info.line;
    frames.push_back(&fr);
    depth++;
    struct Pop {
        Interp *in;
        ~Pop() {
            in->frames.pop_back();
            in->depth--;
        }
    } pop{this};
    (void)fnref;
    try {
        if (info.is_lambda) return eval(info.expr.get(), fr);
        Flow r = exec_block(info.body, fr);
        return r == F_RETURN ? fr.ret : None;
    } catch (PyErr &e) {
        if (e.exc->t == T::Instance) ((InstO *)e.exc.get())->tb.push_back({fr.file, fr.name, fr.line});
        throw;
    }
}

V Interp::make_class(Node *n, Frame &f) {
    std::vector<V> bases;
    elements(*this, n->xs, f, bases);
    for (size_t i = 0; i < n->names.size(); i++)
        if (n->names[i] == "metaclass") type_error("metaclasses are not supported by this Python");
    for (auto &b : bases) {
        if (b->t != T::Class) type_error("bases must be types");
        auto *bc = (ClassO *)b.get();
        if (bc->builtin != T::Instance && bc != t_object.get())
            type_error("this Python cannot make subclasses of the built-in type '" + bc->name + "' yet");
    }
    V cls = mk_class(n->s, bases);
    auto *c = (ClassO *)cls.get();
    c->dict["__module__"] = mk_str(f.globals->module_name);
    auto scope = std::make_shared<Scope>();
    scope->is_class = true;
    scope->parent = f.scope->is_class ? f.scope->parent : f.scope;
    scope->code = n->fn.get();
    scope->klass = cls;
    scope->vars["__module__"] = c->dict["__module__"];
    scope->vars["__qualname__"] = mk_str(n->s);
    Frame cf;
    cf.scope = scope;
    cf.globals = f.globals;
    cf.code = n->fn.get();
    cf.fn = f.fn;
    cf.file = f.file;
    cf.name = n->s;
    cf.line = n->line;
    frames.push_back(&cf);
    struct Pop {
        Interp *in;
        ~Pop() { in->frames.pop_back(); }
    } pop{this};
    try {
        exec_block(n->fn->body, cf);
    } catch (PyErr &e) {
        if (e.exc->t == T::Instance) ((InstO *)e.exc.get())->tb.push_back({cf.file, n->s, cf.line});
        throw;
    }
    for (auto &kv : scope->vars) c->dict[kv.first] = kv.second;
    if (V init_sub = c->mro.size() > 1 ? c->mro[1]->dict.count("__init_subclass__") ? c->mro[1]->dict["__init_subclass__"] : nullptr : nullptr) {
        if (init_sub->t == T::ClassMethod) call(std::make_shared<MethodO>(((WrapO *)init_sub.get())->f, cls));
    }
    return cls;
}

// ================= statements =================

Flow Interp::exec_block(const std::vector<NP> &body, Frame &f) {
    for (auto &s : body) {
        Flow r = exec(s.get(), f);
        if (r != F_NORMAL) return r;
    }
    return F_NORMAL;
}

static void del_target(Interp &in, Node *t, Frame &f) {
    switch (t->k) {
        case K::Name: in.erase_name(t->s, f); return;
        case K::Attr: in.delattr(in.eval(t->a.get(), f), t->s); return;
        case K::Subscript: {
            V obj = in.eval(t->a.get(), f);
            V key = t->b->k == K::Slice ? make_slice(in, t->b.get(), f) : in.eval(t->b.get(), f);
            in.delitem(obj, key);
            return;
        }
        case K::Tuple: case K::List:
            for (auto &x : t->xs) del_target(in, x.get(), f);
            return;
        default: in.raise("SyntaxError", "cannot delete expression");
    }
}

static Flow with_items(Interp &in, Node *n, size_t i, Frame &f) {
    if (i == n->ys.size()) return in.exec_block(n->xs, f);
    Node *it = n->ys[i].get();
    V mgr = in.eval(it->a.get(), f);
    V enter = in.getattr_opt(mgr, "__enter__"), exitf = in.getattr_opt(mgr, "__exit__");
    if (!enter || !exitf) in.type_error("'" + in.type_name(mgr) + "' object does not support the context manager protocol");
    V v = in.call(enter);
    if (it->b) in.assign(it->b.get(), v, f);
    Flow r;
    try {
        r = with_items(in, n, i + 1, f);
    } catch (PyErr &e) {
        V sup = in.call(exitf, {in.type_of(e.exc), e.exc, in.None});
        if (in.truthy(sup)) return F_NORMAL;
        throw;
    }
    in.call(exitf, {in.None, in.None, in.None});
    return r;
}

static Flow exec_try(Interp &in, Node *n, Frame &f) {
    Flow r = F_NORMAL;
    std::exception_ptr pending;
    try {
        bool raised = false;
        try {
            r = in.exec_block(n->xs, f);
        } catch (PyErr &e) {
            raised = true;
            Node *h = nullptr;
            for (auto &cand : n->ys) {
                if (!cand->a || in.matches(e.exc, in.eval(cand->a.get(), f))) {
                    h = cand.get();
                    break;
                }
            }
            if (!h) throw;
            V caught = e.exc;
            if (!h->s.empty()) in.store(h->s, caught, f);
            in.handling.push_back(caught);
            struct Pop {
                Interp *in;
                ~Pop() { in->handling.pop_back(); }
            } pop{&in};
            try {
                r = in.exec_block(h->xs, f);
            } catch (PyErr &e2) {
                if (e2.exc != caught && e2.exc->t == T::Instance && !((InstO *)e2.exc.get())->attrs.count("__context__"))
                    ((InstO *)e2.exc.get())->attrs["__context__"] = caught;
                if (!h->s.empty()) f.scope->vars.erase(h->s);
                throw;
            }
            if (!h->s.empty()) f.scope->vars.erase(h->s);
        }
        if (!raised && r == F_NORMAL && !n->zs.empty()) r = in.exec_block(n->zs, f);
    } catch (...) {
        if (n->ws.empty()) throw;
        pending = std::current_exception();
    }
    if (!n->ws.empty()) {
        V saved = f.ret;
        Flow fr = in.exec_block(n->ws, f);
        if (fr != F_NORMAL) return fr;  // return or break in finally: the exception is dropped
        f.ret = saved;
        if (pending) std::rethrow_exception(pending);
    }
    return r;
}

Flow Interp::exec(Node *n, Frame &f) {
    f.line = n->line;
    switch (n->k) {
        case K::ExprS: eval(n->a.get(), f); return F_NORMAL;
        case K::Assign: {
            V v = eval(n->a.get(), f);
            for (auto &t : n->xs) assign(t.get(), v, f);
            return F_NORMAL;
        }
        case K::AugAssign: {
            Node *t = n->a.get();
            if (t->k == K::Name) {
                V cur = lookup(t->s, f, t);
                V v = eval(n->b.get(), f);
                store(t->s, binop(n->op, cur, v, true), f);
            } else if (t->k == K::Attr) {
                V obj = eval(t->a.get(), f);
                V cur = getattr(obj, t->s);
                V v = eval(n->b.get(), f);
                setattr(obj, t->s, binop(n->op, cur, v, true));
            } else {
                V obj = eval(t->a.get(), f);
                V key = t->b->k == K::Slice ? make_slice(*this, t->b.get(), f) : eval(t->b.get(), f);
                V cur = getitem(obj, key);
                V v = eval(n->b.get(), f);
                setitem(obj, key, binop(n->op, cur, v, true));
            }
            return F_NORMAL;
        }
        case K::AnnAssign:
            if (n->b) assign(n->a.get(), eval(n->b.get(), f), f);
            return F_NORMAL;
        case K::If:
            if (truthy(eval(n->a.get(), f))) return exec_block(n->xs, f);
            return exec_block(n->ys, f);
        case K::While: {
            unsigned count = 0;
            while (truthy(eval(n->a.get(), f))) {
                if ((++count & 1023) == 0 && host.interrupted()) raise("KeyboardInterrupt", "");
                Flow r = exec_block(n->xs, f);
                if (r == F_BREAK) return F_NORMAL;
                if (r == F_RETURN) return r;
                f.line = n->line;
            }
            return exec_block(n->ys, f);
        }
        case K::For: {
            V it = iter(eval(n->b.get(), f)), x;
            unsigned count = 0;
            while (next(it, x)) {
                if ((++count & 1023) == 0 && host.interrupted()) raise("KeyboardInterrupt", "");
                assign(n->a.get(), x, f);
                Flow r = exec_block(n->xs, f);
                if (r == F_BREAK) return F_NORMAL;
                if (r == F_RETURN) return r;
                f.line = n->line;
            }
            return exec_block(n->ys, f);
        }
        case K::Break: return F_BREAK;
        case K::Continue: return F_CONTINUE;
        case K::Pass: case K::Global: case K::Nonlocal: return F_NORMAL;
        case K::Return:
            f.ret = n->a ? eval(n->a.get(), f) : None;
            return F_RETURN;
        case K::FuncDef: {
            std::vector<V> decorators;
            for (auto &d : n->zs) decorators.push_back(eval(d.get(), f));
            V fn = make_function(n, n->fn, f, n->s);
            for (size_t i = decorators.size(); i-- > 0;) fn = call(decorators[i], {fn});
            store(n->s, fn, f);
            return F_NORMAL;
        }
        case K::ClassDef: {
            std::vector<V> decorators;
            for (auto &d : n->zs) decorators.push_back(eval(d.get(), f));
            V cls = make_class(n, f);
            for (size_t i = decorators.size(); i-- > 0;) cls = call(decorators[i], {cls});
            store(n->s, cls, f);
            return F_NORMAL;
        }
        case K::Try: return exec_try(*this, n, f);
        case K::Raise: {
            if (!n->a) {
                if (handling.empty()) raise("RuntimeError", "No active exception to reraise");
                throw PyErr{handling.back()};
            }
            V e = eval(n->a.get(), f);
            if (e->t == T::Class && ((ClassO *)e.get())->exc) e = call(e);
            if (e->t != T::Instance || !((InstO *)e.get())->klass()->exc) type_error("exceptions must derive from BaseException");
            if (n->b) {
                V cause = eval(n->b.get(), f);
                if (cause->t == T::Class) cause = call(cause);
                ((InstO *)e.get())->attrs["__cause__"] = cause;
            }
            if (!handling.empty() && handling.back() != e && !((InstO *)e.get())->attrs.count("__context__"))
                ((InstO *)e.get())->attrs["__context__"] = handling.back();
            throw PyErr{e};
        }
        case K::With: return with_items(*this, n, 0, f);
        case K::Import:
            for (size_t i = 0; i < n->names.size(); i++) {
                const std::string &full = n->names[i];
                V m = import(full, n->line);
                if (!n->alias[i].empty()) store(n->alias[i], m, f);
                else store(full.substr(0, full.find('.')), import(full.substr(0, full.find('.')), n->line), f);
            }
            return F_NORMAL;
        case K::ImportFrom: {
            std::string mname = n->s;
            if (mname.empty()) raise("ImportError", "attempted relative import with no known parent package");
            V m = import(mname, n->line);
            for (size_t i = 0; i < n->names.size(); i++) {
                const std::string &nm = n->names[i];
                if (nm == "*") {
                    if (m->t != T::Module) continue;
                    V all = getattr_opt(m, "__all__");
                    if (all) {
                        for (auto &x : to_vec(all)) store(sval(x), getattr(m, sval(x)), f);
                    } else
                        for (auto &kv : ((ModuleO *)m.get())->scope->vars)
                            if (kv.first[0] != '_') store(kv.first, kv.second, f);
                    continue;
                }
                V v = getattr_opt(m, nm);
                if (!v) {
                    try {
                        v = import(mname + "." + nm, n->line);
                    } catch (PyErr &) {
                        raise("ImportError", "cannot import name '" + nm + "' from '" + mname + "'");
                    }
                }
                store(n->alias[i].empty() ? nm : n->alias[i], v, f);
            }
            return F_NORMAL;
        }
        case K::Assert:
            if (!truthy(eval(n->a.get(), f))) {
                if (n->b) throw PyErr{mk_exc(exc["AssertionError"], {eval(n->b.get(), f)})};
                raise("AssertionError", "");
            }
            return F_NORMAL;
        case K::Del:
            for (auto &t : n->xs) del_target(*this, t.get(), f);
            return F_NORMAL;
        default: break;
    }
    raise("SystemError", "unknown statement");
}

// ================= modules =================

static V syntax_error(Interp &in, const SyntaxErr &e) {
    V x = in.mk_exc("SyntaxError", e.msg);
    auto *i = (InstO *)x.get();
    i->attrs["msg"] = in.mk_str(e.msg);
    i->attrs["filename"] = in.mk_str(e.filename);
    i->attrs["lineno"] = in.mk_int(e.line);
    i->attrs["offset"] = in.mk_int(e.col);
    if (e.msg.find("indent") != std::string::npos) i->cls = in.exc["IndentationError"];
    return x;
}

static std::vector<std::string> lines_of(const std::string &src) {
    std::vector<std::string> out;
    size_t a = 0;
    for (;;) {
        size_t b = src.find('\n', a);
        out.push_back(src.substr(a, b == std::string::npos ? std::string::npos : b - a));
        if (b == std::string::npos) break;
        a = b + 1;
    }
    return out;
}

V Interp::run_module_code(const std::vector<NP> &body, const std::shared_ptr<ModuleO> &mod, const std::string &file) {
    Frame fr;
    fr.scope = mod->scope;
    fr.globals = mod->scope;
    fr.file = file;
    fr.name = "<module>";
    frames.push_back(&fr);
    struct Pop {
        Interp *in;
        ~Pop() { in->frames.pop_back(); }
    } pop{this};
    try {
        exec_block(body, fr);
    } catch (PyErr &e) {
        if (e.exc->t == T::Instance) ((InstO *)e.exc.get())->tb.push_back({fr.file, "<module>", fr.line});
        throw;
    }
    return mod;
}

V Interp::import(const std::string &name, int line) {
    (void)line;
    auto have = modules.find(name);
    if (have != modules.end()) return have->second;
    // a package's module: import the package first, then look in its folder
    std::vector<std::string> dirs;
    std::string leaf = name;
    V parent;
    size_t dot = name.rfind('.');
    if (dot != std::string::npos) {
        parent = import(name.substr(0, dot), line);
        leaf = name.substr(dot + 1);
        if (V a = getattr_opt(parent, leaf)) {
            if (a->t == T::Module) return a;
        }
        V path = getattr_opt(parent, "__path__");
        if (path && path->t == T::List)
            for (auto &p : lval(path)) dirs.push_back(sval(p));
    } else {
        if (V b = builtin_module(name)) {
            modules[name] = b;
            return b;
        }
        if (!script_dir.empty()) dirs.push_back(script_dir);
        std::string cwd = host.getcwd();
        if (cwd != script_dir) dirs.push_back(cwd);
        // sys.path: what the program added
        auto sys = modules.find("sys");
        if (sys != modules.end())
            if (V p = getattr_opt(sys->second, "path"))
                if (p->t == T::List)
                    for (auto &x : lval(p))
                        if (x->t == T::Str && std::find(dirs.begin(), dirs.end(), sval(x)) == dirs.end()) dirs.push_back(sval(x));
    }
    for (auto &d : dirs) {
        std::string base = d.empty() || d == "." ? leaf : d + "/" + leaf;
        std::string src, file = base + ".py";
        bool package = false;
        if (host.read_file(file, src) < 0) {
            file = base + "/__init__.py";
            if (host.read_file(file, src) < 0) continue;
            package = true;
        }
        auto mod = std::make_shared<ModuleO>(name);
        mod->scope->vars["__name__"] = mk_str(name);
        mod->scope->vars["__file__"] = mk_str(file);
        if (package) mod->scope->vars["__path__"] = mk_list({mk_str(base)});
        sources[file] = lines_of(src);
        std::vector<NP> body;
        try {
            body = parse_module(src, file, *this);
        } catch (SyntaxErr &e) {
            throw PyErr{syntax_error(*this, e)};
        }
        modules[name] = mod;
        try {
            run_module_code(body, mod, file);
        } catch (...) {
            modules.erase(name);
            throw;
        }
        if (parent) setattr(parent, leaf, mod);
        return mod;
    }
    V e = mk_exc("ModuleNotFoundError", "No module named " + quote_str(name));
    ((InstO *)e.get())->attrs["name"] = mk_str(name);
    throw PyErr{e};
}

// ================= errors on the screen =================

std::string Interp::exc_line(const V &e) {
    ClassO *c = cls_of(e);
    std::string name = c->name;
    auto m = c->dict.find("__module__");
    if (m != c->dict.end() && m->second->t == T::Str && sval(m->second) != "builtins") name = sval(m->second) + "." + name;
    std::string msg;
    try {
        msg = str(e);
    } catch (PyErr &) {
        msg = "<exception str() failed>";
    }
    return msg.empty() ? name : name + ": " + msg;
}

void Interp::print_exception(const V &e) {
    flush();
    std::string o;
    auto source_line = [&](const std::string &file, int line) -> std::string {
        auto s = sources.find(file);
        if (s == sources.end() || line < 1 || line > (int)s->second.size()) return "";
        std::string l = s->second[line - 1];
        size_t a = l.find_first_not_of(" \t");
        if (a == std::string::npos) return "";
        while (!l.empty() && (l.back() == '\r' || l.back() == ' ')) l.pop_back();
        return l.substr(a);
    };
    std::function<void(const V &, int)> one = [&](const V &x, int level) {
        if (x->t != T::Instance) return;
        auto *i = (InstO *)x.get();
        if (level < 8) {
            auto cause = i->attrs.find("__cause__");
            auto ctx = i->attrs.find("__context__");
            if (cause != i->attrs.end() && cause->second->t == T::Instance) {
                one(cause->second, level + 1);
                o += "\nThe above exception was the direct cause of the following exception:\n\n";
            } else if (ctx != i->attrs.end() && ctx->second->t == T::Instance) {
                one(ctx->second, level + 1);
                o += "\nDuring handling of the above exception, another exception occurred:\n\n";
            }
        }
        if (!i->tb.empty()) {
            o += "Traceback (most recent call last):\n";
            for (size_t k = i->tb.size(); k-- > 0;) {
                auto &t = i->tb[k];
                o += "  File \"" + t.file + "\", line " + std::to_string(t.line) + ", in " + t.func + "\n";
                std::string l = source_line(t.file, t.line);
                if (!l.empty()) o += "    " + l + "\n";
            }
        }
        if (isinstance(x, exc["SyntaxError"]) && i->attrs.count("lineno")) {
            std::string file = i->attrs.count("filename") ? str(i->attrs["filename"]) : "<string>";
            int line = (int)to_int(i->attrs["lineno"]);
            o += "  File \"" + file + "\", line " + std::to_string(line) + "\n";
            auto s = sources.find(file);
            if (s != sources.end() && line >= 1 && line <= (int)s->second.size()) {
                std::string l = s->second[line - 1];
                size_t a = l.find_first_not_of(" \t");
                if (a != std::string::npos) {
                    while (!l.empty() && (l.back() == '\r' || l.back() == ' ')) l.pop_back();
                    int col = i->attrs.count("offset") ? (int)to_int(i->attrs["offset"]) : 0;
                    o += "    " + l.substr(a) + "\n";
                    if (col > (int)a) o += "    " + std::string(col - 1 - a, ' ') + "^\n";
                }
            }
            std::string msg = i->attrs.count("msg") ? str(i->attrs["msg"]) : str(x);
            o += cls_of(x)->name + ": " + msg + "\n";
            return;
        }
        o += exc_line(x) + "\n";
    };
    one(e, 0);
    host.write_err(o);
}

int Interp::exit_code(const V &e) {
    auto *i = (InstO *)e.get();
    V args = i->attrs.count("code") ? mk_tuple({i->attrs["code"]}) : i->attrs["args"];
    if (!args || args->t != T::Tuple || tval(args).empty()) return 0;
    V c = tval(args)[0];
    if (c->t == T::None) return 0;
    if (c->t == T::Int || c->t == T::Bool) return (int)(to_int(c) & 0xff);
    flush();
    host.write_err(str(c) + "\n");
    return 1;
}

// ================= the program =================

Python::Python(Host &host, const std::vector<std::string> &argv) : in(new Interp(host, argv)) {}

Python::~Python() = default;

static std::shared_ptr<ModuleO> main_module(Interp &in, const std::string &file) {
    auto mod = std::make_shared<ModuleO>("__main__");
    mod->scope->vars["__name__"] = in.mk_str("__main__");
    mod->scope->vars["__file__"] = in.mk_str(file);
    mod->scope->vars["__builtins__"] = in.builtin_module("builtins");
    in.modules["__main__"] = mod;
    return mod;
}

static int finish(Interp &in) {
    for (auto &w : std::vector<std::weak_ptr<FileO>>(in.open_files))
        if (auto f = w.lock()) in.close_file(f.get());
    in.open_files.clear();
    in.flush();
    return 0;
}

// runs code and shows what went wrong as Python does; answers the exit code
static int guarded(Interp &in, const std::function<void()> &run) {
    try {
        run();
        return 0;
    } catch (PyErr &e) {
        in.flush();
        if (in.isinstance(e.exc, in.exc["SystemExit"])) return in.exit_code(e.exc);
        in.print_exception(e.exc);
    } catch (SyntaxErr &e) {
        in.print_exception(syntax_error(in, e));
    } catch (std::bad_alloc &) {
        in.flush();
        in.host.write_err("MemoryError\n");
    } catch (std::length_error &) {
        in.flush();
        in.host.write_err("MemoryError\n");
    }
    return 1;
}

int Python::run_source(const std::string &source, const std::string &filename) {
    Interp &i = *in;
    i.sources[filename] = lines_of(source);
    auto mod = main_module(i, filename);
    int code = guarded(i, [&] {
        std::vector<NP> body;
        try {
            body = parse_module(source, filename, i);
        } catch (SyntaxErr &e) {
            throw PyErr{syntax_error(i, e)};
        }
        i.run_module_code(body, mod, filename);
    });
    int c2 = guarded(i, [&] { finish(i); });
    return code ? code : c2;
}

int Python::run_file(const std::string &path) {
    Interp &i = *in;
    std::string src;
    int r = i.host.read_file(path, src);
    if (r < 0) {
        i.host.write_err("python: can't open file " + quote_str(path) + ": [Errno " + std::to_string(-r) + "] " +
                         (r == -ENOENT ? "No such file or directory" : r == -EISDIR ? "Is a directory" : strerror(-r)) + "\n");
        return 2;
    }
    size_t slash = path.rfind('/');
    i.script_dir = slash == std::string::npos ? "" : slash == 0 ? "/" : path.substr(0, slash);
    if (i.script_dir.empty()) i.script_dir = i.host.getcwd();
    if (src.compare(0, 3, "\xEF\xBB\xBF") == 0) src = src.substr(3);
    return run_source(src, path);
}

static std::string strip_comment(const std::string &l) {
    // the end of a line without its comment (good enough to see a ':' that opens a block)
    char quote = 0;
    for (size_t k = 0; k < l.size(); k++) {
        char c = l[k];
        if (quote) {
            if (c == '\\') k++;
            else if (c == quote) quote = 0;
        } else if (c == '\'' || c == '"')
            quote = c;
        else if (c == '#')
            return l.substr(0, k);
    }
    return l;
}

static bool opens_block(const std::string &line) {
    std::string l = strip_comment(line);
    while (!l.empty() && isspace((unsigned char)l.back())) l.pop_back();
    size_t a = l.find_first_not_of(" \t");
    return (!l.empty() && l.back() == ':') || (a != std::string::npos && l[a] == '@');
}

int Python::repl() {
    Interp &i = *in;
    i.script_dir = i.host.getcwd();
    auto mod = main_module(i, "<stdin>");
    mod->scope->vars.erase("__file__");
    for (;;) {
        i.flush();
        i.host.write_out(">>> ");
        std::string line;
        if (!i.host.read_line(line)) {
            i.host.write_out("\n");
            break;
        }
        if (line.find_first_not_of(" \t\r") == std::string::npos) continue;
        std::string src = line;
        bool block = opens_block(line), eof = false;
        std::vector<NP> body;
        bool ok = false;
        for (;;) {
            if (!block) {
                try {
                    body = parse_module(src + "\n", "<stdin>", i);
                    ok = true;
                    break;
                } catch (SyntaxErr &e) {
                    if (!e.incomplete || eof) {
                        i.sources["<stdin>"] = lines_of(src);
                        i.print_exception(syntax_error(i, e));
                        break;
                    }
                }
            }
            i.host.write_out("... ");
            std::string more;
            if (!i.host.read_line(more)) {
                i.host.write_out("\n");
                eof = true;
                more = "";
            }
            if (block && (eof || more.find_first_not_of(" \t\r") == std::string::npos)) {
                try {
                    body = parse_module(src + "\n", "<stdin>", i);
                    ok = true;
                } catch (SyntaxErr &e) {
                    i.sources["<stdin>"] = lines_of(src);
                    i.print_exception(syntax_error(i, e));
                }
                break;
            }
            if (eof) {
                block = false;
                continue;
            }
            src += "\n" + more;
            if (opens_block(more)) block = true;
        }
        if (ok) {
            i.sources["<stdin>"] = lines_of(src);
            bool exited = false;
            int code = 0;
            try {
                if (body.size() == 1 && body[0]->k == K::ExprS) {
                    Frame fr;
                    fr.scope = fr.globals = mod->scope;
                    fr.file = "<stdin>";
                    fr.name = "<module>";
                    fr.line = body[0]->line;
                    i.frames.push_back(&fr);
                    struct Pop {
                        Interp *in;
                        ~Pop() { in->frames.pop_back(); }
                    } pop{&i};
                    V v;
                    try {
                        v = i.eval(body[0]->a.get(), fr);
                    } catch (PyErr &e) {
                        if (e.exc->t == T::Instance) ((InstO *)e.exc.get())->tb.push_back({"<stdin>", "<module>", fr.line});
                        throw;
                    }
                    if (v->t != T::None) {
                        i.out(i.repr(v) + "\n");
                        i.builtins["_"] = v;
                    }
                } else
                    i.run_module_code(body, mod, "<stdin>");
            } catch (PyErr &e) {
                i.flush();
                if (i.isinstance(e.exc, i.exc["SystemExit"])) {
                    exited = true;
                    code = i.exit_code(e.exc);
                } else
                    i.print_exception(e.exc);
            } catch (SyntaxErr &e) {
                i.print_exception(syntax_error(i, e));
            } catch (std::bad_alloc &) {
                i.flush();
                i.host.write_err("MemoryError\n");
            }
            i.flush();
            if (exited) {
                guarded(i, [&] { finish(i); });
                return code;
            }
        }
        if (eof) break;
    }
    guarded(i, [&] { finish(i); });
    return 0;
}

}  // namespace py
