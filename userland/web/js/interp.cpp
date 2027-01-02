// Véu: the JavaScript interpreter (tree walking) and the engine's core: values, objects, calls, garbage collection.
#include <pthread.h>
#include <cstdio>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <exception>
#include <unordered_set>

#include "js.h"

namespace web {
namespace js {

namespace {

long long wall_ms() {
    using namespace std::chrono;
    return (long long)duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

std::string num_str(double d) {
    if (std::isnan(d)) return "NaN";
    if (std::isinf(d)) return d < 0 ? "-Infinity" : "Infinity";
    if (d == 0) return "0";
    if (std::floor(d) == d && std::fabs(d) < 1e21) {
        char b[64];
        snprintf(b, sizeof b, "%.0f", d);
        return b;
    }
    char b[64];
    for (int prec = 1; prec <= 17; prec++) {
        snprintf(b, sizeof b, "%.*g", prec, d);
        if (strtod(b, nullptr) == d) break;
    }
    std::string s = b;
    // 1e+21 -> 1e+21 (same as JavaScript); 1e-7 -> 1e-7
    size_t e = s.find('e');
    if (e != std::string::npos) {
        std::string mant = s.substr(0, e), ex = s.substr(e + 1);
        int x = atoi(ex.c_str());
        s = mant + "e" + (x >= 0 ? "+" : "-") + std::to_string(std::abs(x));
    }
    return s;
}

enum class Flow { Normal, Break, Continue, Return };

}  // namespace

// the interpreter: one per call to run/dispatch, sharing the engine
// the generator running now: where its yields go (generators run to the end when called)
static thread_local std::vector<Value> *gen_out = nullptr;
struct GenFull {};  // enough yields: the rest of an endless generator is not run
const size_t MAX_YIELDS = 10000;

// what the next call of a function does with its body (set just before calling call_closure): run it here, as the
// body of an async function (or of a generator) that already has its promise (or its iterator)
static thread_local bool now_async = false, now_gen = false;

// ---------- coroutines: generators and async functions that stop at yield and await ----------
// Each body runs on a stack of its own (js/coro.cpp switches stacks on the same thread). Only one runs at a time:
// whoever resumes it waits until it yields, awaits or ends. While stopped, the garbage collector looks at its stack
// word by word for objects and environments (a conservative scan), at the heap vectors its frames pinned (Pin) and at
// its own list of environments.
#if defined(__LP64__) || defined(_LP64)
const size_t CORO_STACK = 4 * 1024 * 1024, CORO_MAX = 256;  // reserved, not used: pages come when touched
const long CORO_DEPTH = 3584 * 1024;
#else
const size_t CORO_STACK = 512 * 1024, CORO_MAX = 96;    // 32 bits: less address space
const long CORO_DEPTH = 300 * 1024;
#endif

struct GenReturn {  // gen.return(v): unwinds the body from its yield
    Value v;
};

struct Coro {
    Engine *E = nullptr;
    char *stack = nullptr;
    void *sp = nullptr, *back = nullptr;  // its stack while stopped; the one that resumed it, while it runs
    enum State : uint8_t { Fresh, Running, Stopped, Finished } state = Fresh;
    bool generator = false;
    std::exception_ptr exc;  // what the body threw
    Value fn, self, ret, out, in, resolve, reject;  // the function, this, returned, yielded, sent; the async promise
    std::vector<Value> args;
    int mode = 0;            // how it was resumed: 0 next(in), 1 throw(in), 2 return(in)
    Env *body_env = nullptr; // the environment of its function: yield and await there stop this coroutine
    std::vector<Env *> envs; // its own environments (Scopes frees them in order on this stack)
    std::vector<std::vector<Value> *> pins;
    const char *saved_base = nullptr;
    long saved_limit = 0;
    std::vector<Env *> *saved_list = nullptr;
    Coro *saved_running = nullptr;
};

// heap vectors of values that a frame keeps across a yield or an await (the arguments of a call being evaluated, the
// items of a for...of): the stack scan does not see inside them
struct Pin {
    Coro *c;
    std::vector<Value> *v;
    Pin(Engine &E, std::vector<Value> *vec) : c(E.running), v(vec) {
        if (c) c->pins.push_back(v);
    }
    ~Pin() {
        if (c && !c->pins.empty() && c->pins.back() == v) c->pins.pop_back();
    }
};

struct CoroRun {
    static void main(void *p) {
        Coro *c = (Coro *)p;
        try {
            body(c);
        } catch (...) {
            c->exc = std::current_exception();
        }
        c->state = Coro::Finished;
        coro_switch(&c->sp, c->back);  // never comes back here
        abort();
    }
    static void body(Coro *c);  // after Interp

    static Coro *make(Engine &E, bool generator) {
        if (!coro_supported() || E.coros.size() >= CORO_MAX) return nullptr;
        char *st = (char *)malloc(CORO_STACK);
        if (!st) return nullptr;
        Coro *c = new Coro();
        c->E = &E;
        c->stack = st;
        c->generator = generator;
        E.coros.push_back(c);
        E.account(4096);
        return c;
    }

    // runs it until it yields, awaits or ends
    static void resume(Engine &E, Coro *c) {
        if (c->state == Coro::Fresh) c->sp = coro_first_sp(c->stack, CORO_STACK, &CoroRun::main, c);
        c->saved_base = E.stack_base;
        c->saved_limit = E.stack_limit;
        c->saved_list = E.env_list;
        c->saved_running = E.running;
        E.stack_base = c->stack + CORO_STACK;
        E.stack_limit = CORO_DEPTH;
        E.env_list = &c->envs;
        E.running = c;
        c->state = Coro::Running;
        coro_switch(&c->back, c->sp);
        E.stack_base = c->saved_base;
        E.stack_limit = c->saved_limit;
        E.env_list = c->saved_list;
        E.running = c->saved_running;
    }

    // from inside: back to whoever resumed it
    static void stop(Coro *c) {
        c->state = Coro::Stopped;
        coro_switch(&c->sp, c->back);
    }

    // a finished one: its environments that closures keep go to the engine; the stack is freed
    static void free(Engine &E, Coro *c) {
        for (Env *e : c->envs) E.envs.push_back(e);
        c->envs.clear();
        E.coros.erase(std::remove(E.coros.begin(), E.coros.end(), c), E.coros.end());
        ::free(c->stack);
        delete c;
    }
};

std::vector<Value> typed_items(const Obj *o);  // js/binary.cpp

// js_report: the source of an expression, roughly ("a.b.c()"), to find where a minified script breaks
static std::string describe(const Ast *n, int depth = 0) {
    if (!n || depth > 6) return "…";
    switch (n->type) {
        case Ast::Ident: return n->s;
        case Ast::This: return "this";
        case Ast::Str: return "\"" + n->s.substr(0, 20) + "\"";
        case Ast::Member: return describe(n->k[0].get(), depth + 1) + "." + n->s;
        case Ast::Index: return describe(n->k[0].get(), depth + 1) + "[" + describe(n->k[1].get(), depth + 1) + "]";
        case Ast::Call: return describe(n->k[0].get(), depth + 1) + "()";
        default: return "…";
    }
}

static thread_local int last_stmt_pos = 0;
class Interp;

class Interp {
public:
    explicit Interp(Engine &e) : E(e) {}

    Value ret;
    std::string label;

    // ---------- environments ----------

    Value *lookup(Env *env, const std::string &name) {
        for (Env *e = env; e; e = e->parent) {
            auto it = e->vars.find(name);
            if (it != e->vars.end()) return &it->second;
        }
        return nullptr;
    }

    // with (obj): the scope whose object has the name, before the one that declares it
    Env *with_scope(Env *env, const std::string &name) {
        for (Env *e = env; e; e = e->parent) {
            if (e->with && E.has(Value(e->with), name)) return e;
            if (e->vars.count(name)) return nullptr;
        }
        return nullptr;
    }

    Value get_var(Env *env, const std::string &name) {
        if (E.any_with)
            if (Env *w = with_scope(env, name)) return E.get(Value(w->with), name);
        if (Value *v = lookup(env, name)) return *v;
        // the global object holds window, document and everything declared with var at the top
        auto it = E.global->props.find(name);
        if (it != E.global->props.end()) {
            if (it->second.obj() && it->second.o->kind == Kind::Accessor) return E.get(Value(E.global), name);
            return it->second;
        }
        if (name == "undefined") return Value();
        if (name == "NaN") return Value(NAN);
        if (name == "Infinity") return Value(INFINITY);
        E.throw_error("ReferenceError", name + " is not defined");
    }

    void set_var(Env *env, const std::string &name, const Value &v) {
        if (E.any_with)
            if (Env *w = with_scope(env, name)) {
                E.set(Value(w->with), name, v);
                return;
            }
        if (Value *p = lookup(env, name)) {
            *p = v;
            return;
        }
        E.set(Value(E.global), name, v);
    }

    Value this_of(Env *env) {
        for (Env *e = env; e; e = e->parent)
            if (e->has_this) return e->this_val;
        return Value(E.global);
    }

    Env *function_env(Env *env) {
        for (Env *e = env; e; e = e->parent)
            if (e->function_scope) return e;
        return E.top;
    }

    // var and function declarations are hoisted to the top of their function
    void hoist(const Ast *n, Env *env, bool top) {
        if (!n) return;
        switch (n->type) {
            case Ast::Var:
                if (n->kind == 0)
                    for (auto &pair : n->k) declare_names(pair->k[0].get(), env);
                return;
            case Ast::FuncDecl:
                if (!top) return;
                env->vars[n->s] = make_closure(n, env);
                return;
            case Ast::Func:
            case Ast::Arrow:
            case Ast::Class:
            case Ast::ClassDecl: return;
            case Ast::Program:
                for (auto &c : n->k) hoist(c.get(), env, top);
                return;
            case Ast::Block:
                for (auto &c : n->k) hoist(c.get(), env, false);
                return;
            case Ast::If:
            case Ast::For:
            case Ast::ForIn:
            case Ast::ForOf:
            case Ast::While:
            case Ast::DoWhile:
            case Ast::Try:
            case Ast::Labeled:
            case Ast::With:
            case Ast::Switch:
            case Ast::Case:
                for (auto &c : n->k) hoist(c.get(), env, false);
                return;
            default: return;
        }
    }

    void declare_names(const Ast *pat, Env *env) {
        switch (pat->type) {
            case Ast::Ident:
                if (!env->vars.count(pat->s)) env->vars[pat->s] = Value();
                return;
            case Ast::AssignPat: declare_names(pat->k[0].get(), env); return;
            case Ast::RestElem: declare_names(pat->k[0].get(), env); return;
            case Ast::ArrayPat:
                for (auto &c : pat->k)
                    if (c->type != Ast::Hole) declare_names(c.get(), env);
                return;
            case Ast::ObjectPat:
                for (auto &c : pat->k) declare_names(c->type == Ast::Prop ? c->k.back().get() : c.get(), env);
                return;
            default: return;
        }
    }

    // block-level function declarations
    void hoist_block(const std::vector<std::unique_ptr<Ast>> &body, Env *env) {
        for (auto &s : body)
            if (s->type == Ast::FuncDecl) env->vars[s->s] = make_closure(s.get(), env);
    }

    // ---------- binding patterns ----------

    void bind(const Ast *pat, const Value &v, Env *env, int mode) {
        // mode: 0 var (assign to the hoisted one), 1 let/const/param (define here), 2 plain assignment
        E.step();
        switch (pat->type) {
            case Ast::Ident:
                if (mode == 1) env->vars[pat->s] = v;
                else set_var(env, pat->s, v);
                return;
            case Ast::Member:
            case Ast::Index: {
                Value o = eval(pat->k[0].get(), env);
                std::string key = pat->type == Ast::Member ? pat->s : E.to_string(eval(pat->k[1].get(), env));
                E.set(o, key, v);
                return;
            }
            case Ast::AssignPat: {
                Value x = v;
                if (x.undef() && pat->k.size() > 1) x = eval(pat->k[1].get(), env);
                bind(pat->k[0].get(), x, env, mode);
                return;
            }
            case Ast::ArrayPat: {
                std::vector<Value> items = iterate(v);
                size_t i = 0;
                for (auto &c : pat->k) {
                    if (c->type == Ast::Hole) {
                        i++;
                        continue;
                    }
                    if (c->type == Ast::RestElem) {
                        std::vector<Value> rest(items.begin() + (long)std::min(i, items.size()), items.end());
                        bind(c->k[0].get(), Value(E.make_array(rest)), env, mode);
                        return;
                    }
                    bind(c.get(), i < items.size() ? items[i] : Value(), env, mode);
                    i++;
                }
                return;
            }
            case Ast::ObjectPat: {
                if (v.nullish()) E.throw_error("TypeError", "cannot destructure " + E.to_string(v) + (E.trace_caught > 0 ? " [" + describe(pat) + " @" + std::to_string(pat->pos) + "]" : ""));
                std::vector<std::string> used;
                for (auto &c : pat->k) {
                    if (c->type == Ast::RestElem) {
                        Obj *rest = E.make();
                        if (v.obj())
                            for (auto &key : E.keys(v.o))
                                if (std::find(used.begin(), used.end(), key) == used.end()) E.define(rest, key, E.get(v, key));
                        bind(c->k[0].get(), Value(rest), env, mode);
                        continue;
                    }
                    std::string key = c->flag ? E.to_string(eval(c->k[0].get(), env)) : c->k[0]->s;
                    used.push_back(key);
                    bind(c->k[1].get(), E.get(v, key), env, mode);
                }
                return;
            }
            default: E.throw_error("SyntaxError", "invalid assignment target");
        }
    }

    std::vector<Value> iterate(const Value &v) {
        std::vector<Value> out;
        if (v.t == Value::Str) {
            const std::string &s = v.str();
            for (size_t i = 0; i < s.size();) {
                size_t a = i;
                next_utf8(s, i);
                out.push_back(Value(s.substr(a, i - a)));
            }
            return out;
        }
        if (!v.obj()) E.throw_error("TypeError", E.to_string(v) + " is not iterable");
        Obj *o = v.o;
        if (o->kind == Kind::Array || o->kind == Kind::Arguments || o->kind == Kind::Set) return o->arr;
        if (o->kind == Kind::Typed) return typed_items(o);
        if (o->kind == Kind::Map) {
            for (size_t i = 0; i + 1 < o->arr.size(); i += 2) out.push_back(Value(E.make_array({o->arr[i], o->arr[i + 1]})));
            return out;
        }
        // [Symbol.iterator]() of the page (classes, generators as methods)
        Value make_it = E.get(v, SYM_MARK "iterator");
        if (E.callable(make_it)) {
            Value it = E.call(make_it, v, {});
            if (it.obj() && it.o != o) return iterate(it);
        }
        // NodeList and other array-likes
        Value len = E.get(v, "length");
        if (len.t == Value::Num) {
            long n = to_long(len.n);
            for (long i = 0; i < n && i < 10000000; i++) out.push_back(E.get(v, std::to_string(i)));
            return out;
        }
        // an object with next(): iterators written by the page
        Value next = E.get(v, "next");
        if (E.callable(next)) {
            for (int i = 0; i < 1000000; i++) {
                Value r = E.call(next, v, {});
                if (E.truthy(E.get(r, "done"))) break;
                out.push_back(E.get(r, "value"));
            }
            return out;
        }
        E.throw_error("TypeError", "object is not iterable");
    }

    // ---------- facts about the code ----------

    enum { LEXICAL = 1, ARGUMENTS = 2, ARGS_STAY = 4 };

    // whether the arguments object of a function never leaves its call: every "arguments" in it is read as
    // arguments.length, arguments[i], typeof arguments, ...arguments, f.apply(x, arguments) or
    // Array.prototype.slice.call(arguments), and nothing can reach it by name (eval, with, an arrow function that
    // reads it). Then the object is used again after the call.
    static bool args_stay(const Ast *n, const Ast *parent, size_t at) {
        if (n->type == Ast::Ident) {
            if (n->s == "eval") return false;
            if (n->s != "arguments") return true;
            if (!parent) return false;
            switch (parent->type) {
            case Ast::Member: return at == 0;
            case Ast::Index: return at == 0;
            case Ast::Spread: return true;
            case Ast::Unary: return parent->s == "typeof";
            case Ast::Call: {
                const Ast *c = parent->k[0].get();
                if (c->type != Ast::Member) return false;
                if (c->s == "apply") return at == 2;
                if (c->s == "call" && at == 1 && c->k[0]->type == Ast::Member && c->k[0]->s == "slice") {
                    const Ast *o = c->k[0]->k[0].get();
                    return (o->type == Ast::Array && o->k.empty()) ||
                           (o->type == Ast::Member && o->s == "prototype" && o->k[0]->type == Ast::Ident && o->k[0]->s == "Array");
                }
                return false;
            }
            default: return false;
            }
        }
        if (n->type == Ast::With) return false;
        if (n->type == Ast::Func || n->type == Ast::FuncDecl || n->type == Ast::Class || n->type == Ast::ClassDecl) return true;
        if (n->type == Ast::Arrow && uses_arguments(n)) return false;
        for (size_t i = 0; i < n->k.size(); i++)
            if (n->k[i] && !args_stay(n->k[i].get(), n, i)) return false;
        return true;
    }

    static bool uses_arguments(const Ast *n) {
        if (n->type == Ast::Ident && n->s == "arguments") return true;
        if (n->type == Ast::Func || n->type == Ast::FuncDecl || n->type == Ast::Class || n->type == Ast::ClassDecl) return false;
        for (auto &c : n->k)
            if (c && uses_arguments(c.get())) return true;
        return false;
    }

    uint8_t info_of(const Ast *n) {
        auto it = E.info.find(n);
        if (it != E.info.end()) return it->second;
        uint8_t v = 0;
        if (n->type == Ast::Func || n->type == Ast::FuncDecl || n->type == Ast::Arrow) {
            for (auto &c : n->k)
                if (c && uses_arguments(c.get())) v |= ARGUMENTS;
            if ((v & ARGUMENTS) && n->type != Ast::Arrow && !n->async_fn && !n->generator) {
                bool stay = true;
                for (size_t i = 0; i < n->k.size() && stay; i++)
                    if (n->k[i] && !args_stay(n->k[i].get(), n, i)) stay = false;
                if (stay) v |= ARGS_STAY;
            }
        } else {
            for (auto &c : n->k)
                if (c && ((c->type == Ast::Var && c->kind != 0) || c->type == Ast::ClassDecl || c->type == Ast::FuncDecl)) v |= LEXICAL;
        }
        E.info[n] = v;
        return v;
    }

    static void capture(Env *e) {
        for (; e && !e->captured; e = e->parent) e->captured = true;
    }

    // frees the scopes a call made, unless a closure kept them
    struct Scopes {
        Engine &E;
        size_t from;
        std::vector<Env *> &list;  // the engine's, or the one of the coroutine this frame runs in
        Scopes(Engine &e) : E(e), from(e.env_list->size()), list(*e.env_list) {}
        ~Scopes() {
            size_t kept = from;
            for (size_t i = from; i < list.size(); i++) {
                Env *x = list[i];
                if (x->captured) list[kept++] = x;
                else {
                    delete x;
                    E.memory = E.memory > 96 ? E.memory - 96 : 0;
                }
            }
            list.resize(kept);
        }
    };

    // ---------- functions ----------

    Obj *make_closure(const Ast *f, Env *env) {
        capture(env);
        Obj *o = E.make(Kind::Function, E.function_proto);
        o->fn = f;
        o->scope = env;
        o->arrow = f->type == Ast::Arrow;
        o->name = f->s;
        if (o->arrow) {
            o->x().bound_this = this_of(env);
            o->x().has_bound = false;
        } else {
            Obj *proto = E.make();
            E.define(proto, "constructor", Value(o));
            o->props["prototype"] = Value(proto);
            o->order.push_back("prototype");
        }
        int len = 0;
        if (!f->k.empty() && f->k[0]->type == Ast::ArrayPat)
            for (auto &p : f->k[0]->k)
                if (p->type != Ast::AssignPat && p->type != Ast::RestElem) len++;
        o->num = len;
        return o;
    }

    // ---------- generators and async functions on their own stack ----------

    static thread_local bool body_next;  // the next environment made is the body of the coroutine running now

    Obj *generator_proto() {
        if (E.generator_proto) return E.generator_proto;
        Obj *p = E.make(Kind::Plain, E.object_proto);
        E.generator_proto = p;
        E.define(p, "next", Value(E.make_function("next", [](Engine &E2, Value s, std::vector<Value> &a) -> Value {
            return gen_resume(E2, s, 0, a.empty() ? Value() : a[0]);
        }, 1)));
        E.define(p, "return", Value(E.make_function("return", [](Engine &E2, Value s, std::vector<Value> &a) -> Value {
            return gen_resume(E2, s, 2, a.empty() ? Value() : a[0]);
        }, 1)));
        E.define(p, "throw", Value(E.make_function("throw", [](Engine &E2, Value s, std::vector<Value> &a) -> Value {
            return gen_resume(E2, s, 1, a.empty() ? Value() : a[0]);
        }, 1)));
        E.define(p, SYM_MARK "iterator", Value(E.make_function("[Symbol.iterator]", [](Engine &, Value s, std::vector<Value> &) -> Value { return s; })));
        E.define(p, SYM_MARK "toStringTag", Value("Generator"));
        return p;
    }

    static Value iter_result(Engine &E, const Value &v, bool done) {
        Obj *r = E.make();
        E.define(r, "value", v);
        E.define(r, "done", Value(done));
        return Value(r);
    }

    // next(v) (mode 0), throw(v) (1) or return(v) (2) of a generator
    static Value gen_resume(Engine &E, const Value &self, int mode, const Value &v) {
        if (!self.obj() || !self.o->props.count("__gfn")) E.throw_error("TypeError", "next method called on an incompatible receiver");
        Obj *g = self.o;
        if (E.truthy(g->props["__gdone"])) {
            if (mode == 1) throw Thrown{v};
            return iter_result(E, mode == 2 ? v : Value(), true);
        }
        auto eager = g->props.find("__geager");
        if (eager != g->props.end()) {  // ran the old way: what it yielded, in order
            if (mode != 0) {
                g->props["__gdone"] = Value(true);
                if (mode == 1) throw Thrown{v};
                return iter_result(E, v, true);
            }
            Obj *arr = eager->second.o;
            size_t i = (size_t)E.to_number(g->props["__gi"]);
            if (i >= arr->arr.size()) {
                g->props["__gdone"] = Value(true);
                return iter_result(E, Value(), true);
            }
            g->props["__gi"] = Value((double)(i + 1));
            return iter_result(E, arr->arr[i], false);
        }
        Coro *c = g->xr().coro;
        if (!c) {
            if (mode != 0) {  // never started: it just ends
                g->props["__gdone"] = Value(true);
                if (mode == 1) throw Thrown{v};
                return iter_result(E, v, true);
            }
            c = CoroRun::make(E, true);
            if (!c) {
                // too many stopped at once: the body runs to the end now, and next() gives what it yielded
                std::vector<Value> got;
                std::vector<Value> *was = gen_out;
                gen_out = &got;
                now_gen = true;
                try {
                    Interp in(E);
                    std::vector<Value> args = g->props["__gargs"].obj() ? g->props["__gargs"].o->arr : std::vector<Value>();
                    in.call_closure(g->props["__gfn"].o, g->props["__gself"], args, Value());
                } catch (GenFull &) {
                } catch (...) {
                    gen_out = was;
                    now_gen = false;
                    g->props["__gdone"] = Value(true);
                    throw;
                }
                gen_out = was;
                g->props["__geager"] = Value(E.make_array(got));
                g->props["__gi"] = Value(0.0);
                return gen_resume(E, self, 0, v);
            }
            g->x().coro = c;
            c->fn = g->props["__gfn"];
            c->self = g->props["__gself"];
            if (g->props["__gargs"].obj()) c->args = g->props["__gargs"].o->arr;
        } else if (c->state == Coro::Running) {
            E.throw_error("TypeError", "Generator is already running");
        }
        c->mode = mode;
        c->in = v;
        CoroRun::resume(E, c);
        if (c->state != Coro::Finished) return iter_result(E, c->out, false);
        std::exception_ptr ex = c->exc;
        Value r = c->ret;
        g->x().coro = nullptr;
        g->props["__gdone"] = Value(true);
        CoroRun::free(E, c);
        if (ex) std::rethrow_exception(ex);
        return iter_result(E, r, true);
    }

    // an async function on a stack of its own: false when there is none to give (it runs the old way then)
    bool async_coroutine(Obj *fo, const Value &self, std::vector<Value> &args, Value &promise) {
        Coro *c = CoroRun::make(E, false);
        if (!c) return false;
        Value P = E.get(Value(E.global), "Promise");
        auto done = std::make_shared<std::pair<Value, Value>>();
        Obj *exec = E.make_function("", [done](Engine &, Value, std::vector<Value> &x) -> Value {
            done->first = x.size() > 0 ? x[0] : Value();
            done->second = x.size() > 1 ? x[1] : Value();
            return Value();
        });
        promise = E.construct(P, {Value(exec)});
        c->fn = Value(fo);
        c->self = self;
        c->args = args;
        c->resolve = done->first;
        c->reject = done->second;
        CoroRun::resume(E, c);
        async_after(E, c);
        return true;
    }

    // after an async coroutine ran a while: when it ended, its promise takes what the body answered
    static void async_after(Engine &E, Coro *c) {
        if (c->state != Coro::Finished) return;  // stopped at an await: what it waits for resumes it
        std::exception_ptr ex = c->exc;
        Value resolve = c->resolve, r = c->ret;
        CoroRun::free(E, c);
        if (ex) std::rethrow_exception(ex);  // the page went over its limits (a throw of the page rejected r already)
        E.call(resolve, Value(), {r});
    }

    // await inside the body of an async coroutine: stops it until the promise settles
    Value await_stop(Coro *c, const Value &v) {
        Value p = v;
        if (!v.obj() || !v.o->props.count("__state")) p = E.resolve_promise(v);  // values and other thenables
        Obj *ok = E.make_function("", [c](Engine &E2, Value, std::vector<Value> &x) -> Value {
            c->mode = 0;
            c->in = x.empty() ? Value() : x[0];
            CoroRun::resume(E2, c);
            async_after(E2, c);
            return Value();
        });
        Obj *bad = E.make_function("", [c](Engine &E2, Value, std::vector<Value> &x) -> Value {
            c->mode = 1;
            c->in = x.empty() ? Value() : x[0];
            CoroRun::resume(E2, c);
            async_after(E2, c);
            return Value();
        });
        E.call(E.get(p, "then"), p, {Value(ok), Value(bad)});
        CoroRun::stop(c);
        if (c->mode == 1) throw Thrown{c->in};
        return c->in;
    }

    // yield inside the body of a generator coroutine: stops it until next(), throw() or return()
    Value yield_stop(Coro *c, const Value &v) {
        c->out = v;
        CoroRun::stop(c);
        if (c->mode == 1) throw Thrown{c->in};
        if (c->mode == 2) throw GenReturn{c->in};
        return c->in;
    }

    // yield*: what another iterator gives, one by one; its last value is the value of the yield*
    Value yield_star(Coro *c, const Value &src) {
        Value it;
        if (src.obj()) {
            Value mk = E.get(src, SYM_MARK "iterator");
            if (E.callable(mk)) it = E.call(mk, src, {});
        }
        Value next = it.obj() ? E.get(it, "next") : Value();
        if (!E.callable(next)) {  // strings, arrays and the like
            std::vector<Value> items = iterate(src);
            Pin pin(E, &items);
            for (auto &x : items) yield_stop(c, x);
            return Value();
        }
        Value sent;
        for (;;) {
            Value r = E.call(next, it, {sent});
            if (E.truthy(E.get(r, "done"))) return E.get(r, "value");
            c->out = E.get(r, "value");
            CoroRun::stop(c);
            if (c->mode == 1) {
                Value th = E.get(it, "throw");
                if (!E.callable(th)) throw Thrown{c->in};
                Value rr = E.call(th, it, {c->in});
                if (E.truthy(E.get(rr, "done"))) return E.get(rr, "value");
                sent = Value();
                continue;
            }
            if (c->mode == 2) {
                Value rt = E.get(it, "return");
                if (E.callable(rt)) E.call(rt, it, {c->in});
                throw GenReturn{c->in};
            }
            sent = c->in;
        }
    }

    Flow for_of_lazy(const Ast *n, Env *env, const Value &it, const Value &next, const std::string &my_label) {
        const Ast *target = n->k[0].get();
        bool lexical = target->type == Ast::Var && target->kind != 0;
        auto close = [&] {
            Value rt = E.get(it, "return");
            if (E.callable(rt)) E.call(rt, it, {});
        };
        for (long i = 0;; i++) {
            Value r = E.call(next, it, {});
            if (!r.obj()) E.throw_error("TypeError", "Iterator result " + E.to_string(r) + " is not an object");
            if (E.truthy(E.get(r, "done"))) break;
            Value item = E.get(r, "value");
            Env *iter = lexical ? E.new_env(env) : env;
            bool stop = false;
            Flow f;
            try {
                if (target->type == Ast::Var) bind(target->k[0]->k[0].get(), item, iter, target->kind == 0 ? 0 : 1);
                else bind(target, item, iter, 2);
                f = exec(n->k[2].get(), iter);
            } catch (Thrown &) {
                try {
                    close();
                } catch (Thrown &) {
                }
                throw;
            }
            if (loop_flow(f, my_label, stop)) {
                close();
                return f;
            }
            if (stop) {
                close();
                break;
            }
        }
        return Flow::Normal;
    }

    Value call_closure(Obj *fo, const Value &self, std::vector<Value> &args, const Value &new_target) {
        const Ast *f = fo->fn;
        if (f->async_fn && !now_async) {
            // on a stack of its own: the body runs now until its first await, and goes on when what it waits for settles
            Value p;
            if (!f->generator && async_coroutine(fo, self, args, p)) return p;
            // too many stopped at once (or a processor without the stack switch): the old way, the body runs right
            // after the current script, where an await waits until the promise settles
            Value P = E.get(Value(E.global), "Promise");
            auto done = std::make_shared<std::pair<Value, Value>>();
            Obj *exec = E.make_function("", [done](Engine &, Value, std::vector<Value> &x) -> Value {
                done->first = x.size() > 0 ? x[0] : Value();
                done->second = x.size() > 1 ? x[1] : Value();
                return Value();
            });
            Value promise = E.construct(P, {Value(exec)});
            Obj *body = E.make_function("", [](Engine &E2, Value, std::vector<Value> &x) -> Value {
                // x: the function, this, resolve, the arguments
                std::vector<Value> rest(x.begin() + 3, x.end());
                now_async = true;
                Value r;
                Interp in(E2);
                r = in.call_closure(x[0].o, x[1], rest, Value());  // a promise: resolved or rejected by the body
                E2.call(x[2], Value(), {r});
                return Value();
            });
            Engine::Timer t;
            t.id = E.next_timer++;
            t.at = E.now();
            t.every = 0;
            t.fn = Value(body);
            t.args = {Value(fo), self, done->first};
            t.args.insert(t.args.end(), args.begin(), args.end());
            E.timers.push_back(t);
            return promise;
        }
        now_async = false;
        if (f->generator && !now_gen && !f->async_fn && coro_supported()) {
            // a generator that stops at each yield: its body starts at the first next()
            Obj *g = E.make(Kind::Plain, generator_proto());
            g->props["__gfn"] = Value(fo);
            g->props["__gself"] = self;
            g->props["__gargs"] = Value(E.make_array(args));
            return Value(g);
        }
        if (f->generator && !now_gen) {
            // async generators: the body runs now, and the iterator gives what it yielded
            std::vector<Value> got;
            std::vector<Value> *was = gen_out;
            gen_out = &got;
            now_gen = true;
            try {
                call_closure(fo, self, args, new_target);
            } catch (GenFull &) {
            } catch (...) {
                gen_out = was;
                throw;
            }
            gen_out = was;
            Obj *it = E.make_array(got);
            it->props["__i"] = Value(0.0);
            Obj *next = E.make_function("next", [](Engine &E2, Value s, std::vector<Value> &) -> Value {
                Obj *r = E2.make();
                if (!s.obj()) return Value(r);
                size_t i = (size_t)E2.to_number(s.o->props["__i"]);
                bool done = i >= s.o->arr.size();
                E2.define(r, "value", done ? Value() : s.o->arr[i]);
                E2.define(r, "done", Value(done));
                if (!done) s.o->props["__i"] = Value((double)(i + 1));
                return Value(r);
            });
            E.define(it, "next", Value(next));
            Obj *ret = E.make_function("return", [](Engine &E2, Value s, std::vector<Value> &x) -> Value {
                if (s.obj()) s.o->props["__i"] = Value((double)s.o->arr.size());
                Obj *r = E2.make();
                E2.define(r, "value", x.empty() ? Value() : x[0]);
                E2.define(r, "done", Value(true));
                return Value(r);
            });
            E.define(it, "return", Value(ret));
            E.define(it, "throw", Value(E.make_function("throw", [](Engine &, Value, std::vector<Value> &x) -> Value { throw Thrown{x.empty() ? Value() : x[0]}; })));
            E.define(it, SYM_MARK "iterator", Value(E.make_function("", [](Engine &, Value s, std::vector<Value> &) -> Value { return s; })));
            return Value(it);
        }
        now_gen = false;
        Scopes scopes(E);
        // the arguments object of a call that keeps it to itself: given back when the call ends
        struct SpareArgs {
            Engine &E;
            Env *env = nullptr;
            Obj *o = nullptr;
            ~SpareArgs() {
                if (!o) return;
                env->vars.erase("arguments");
                o->arr.clear();
                o->props.clear();
                o->order.clear();
                o->hidden.reset();
                o->ex.reset();
                o->frozen = false;
                o->proto = E.object_proto;
                if (E.spare_args.size() < 64) E.spare_args.push_back(o);
            }
        } spare{E};
        Env *env = E.new_env(fo->scope);
        env->function_scope = true;
        env->func = fo;
        env->new_target = new_target;
        if (body_next) {  // the body of the coroutine running now: its yields and awaits stop it
            body_next = false;
            if (E.running) E.running->body_env = env;
        }
        if (!fo->arrow) {
            env->has_this = true;
            // not strict: a call without an object (f(), f.call(null)) gets window, as in the browsers
            env->this_val = !f->strict && (self.t == Value::Undef || self.t == Value::Null) ? Value(E.global) : self;
            uint8_t fi = info_of(f);
            if (fi & ARGUMENTS) {
                Obj *argo;
                if ((fi & ARGS_STAY) && !E.spare_args.empty()) {
                    argo = E.spare_args.back();
                    E.spare_args.pop_back();
                } else argo = E.make(Kind::Arguments, E.object_proto);
                argo->arr = args;
                env->vars["arguments"] = Value(argo);
                if (fi & ARGS_STAY) {
                    spare.env = env;
                    spare.o = argo;
                }
            }
        }
        // a named function expression sees itself by its name; a name only given by "o = function () {}" does not
        // (it would hide the outer o: webpack's "o = Object.defineProperty; ... = function (e, t) { o(...) }")
        if (!f->s.empty() && f->type == Ast::Func && !fo->xr().home) env->vars.emplace(f->s, Value(fo));
        // parameters
        const Ast *ps = f->k[0].get();
        size_t i = 0;
        for (auto &p : ps->k) {
            if (p->type == Ast::RestElem) {
                std::vector<Value> rest(args.begin() + (long)std::min(i, args.size()), args.end());
                bind(p->k[0].get(), Value(E.make_array(rest)), env, 1);
                break;
            }
            bind(p.get(), i < args.size() ? args[i] : Value(), env, 1);
            i++;
        }
        const Ast *body = f->k[1].get();
        if (f->async_fn) {  // an async function answers a promise, also when it throws
            try {
                Value r;
                if (f->type == Ast::Arrow && f->flag) r = eval(body, env);
                else {
                    hoist(body, env, false);
                    hoist_block(body->k, env);
                    if (exec_list(body->k, env) == Flow::Return) r = ret;
                    ret = Value();
                }
                return E.resolve_promise(r);
            } catch (Thrown &t) {
                return E.reject_promise(t.v);
            }
        }
        if (f->type == Ast::Arrow && f->flag) return eval(body, env);
        hoist(body, env, false);
        hoist_block(body->k, env);
        Flow fl = exec_list(body->k, env);
        if (fl == Flow::Return) {
            Value r = ret;
            ret = Value();
            return r;
        }
        return Value();
    }

    // ---------- statements ----------

    Flow exec_list(const std::vector<std::unique_ptr<Ast>> &list, Env *env) {
        for (auto &s : list) {
            Flow f = exec(s.get(), env);
            if (f != Flow::Normal) return f;
        }
        return Flow::Normal;
    }

    bool loop_flow(Flow f, const std::string &my_label, bool &stop) {
        // true when the loop must leave with f
        if (f == Flow::Break) {
            if (label.empty() || label == my_label) {
                label.clear();
                stop = true;
                return false;
            }
            return true;
        }
        if (f == Flow::Continue) {
            if (label.empty() || label == my_label) {
                label.clear();
                return false;
            }
            return true;
        }
        return f == Flow::Return;
    }

    Flow exec(const Ast *n, Env *env, const std::string &my_label = "") {
        if (E.trace_caught > 0) last_stmt_pos = n->pos;  // js_report: where a runaway loop is
        E.step();
        switch (n->type) {
            case Ast::ExprStmt: eval(n->k[0].get(), env); return Flow::Normal;
            case Ast::Empty: return Flow::Normal;
            case Ast::FuncDecl: return Flow::Normal;  // hoisted
            case Ast::Var:
                for (auto &pair : n->k) {
                    const Ast *target = pair->k[0].get();
                    if (pair->k.size() > 1) {
                        Value v = eval(pair->k[1].get(), env);
                        if (target->type == Ast::Ident && v.obj() && v.o->kind == Kind::Function && v.o->name.empty() && !v.o->is_class) v.o->name = target->s;
                        bind(target, v, env, n->kind == 0 ? 0 : 1);
                    } else if (n->kind != 0) bind(target, Value(), env, 1);
                }
                return Flow::Normal;
            case Ast::ClassDecl: env->vars[n->s] = make_class(n, env); return Flow::Normal;
            case Ast::Block: {
                if (!(info_of(n) & LEXICAL)) return exec_list(n->k, env);
                Env *b = E.new_env(env);
                hoist_block(n->k, b);
                return exec_list(n->k, b);
            }
            case Ast::If:
                if (E.truthy(eval(n->k[0].get(), env))) return exec(n->k[1].get(), env);
                if (n->k.size() > 2) return exec(n->k[2].get(), env);
                return Flow::Normal;
            case Ast::While:
                while (E.truthy(eval(n->k[0].get(), env))) {
                    bool stop = false;
                    Flow f = exec(n->k[1].get(), env);
                    if (loop_flow(f, my_label, stop)) return f;
                    if (stop) break;
                }
                return Flow::Normal;
            case Ast::DoWhile:
                do {
                    bool stop = false;
                    Flow f = exec(n->k[0].get(), env);
                    if (loop_flow(f, my_label, stop)) return f;
                    if (stop) break;
                } while (E.truthy(eval(n->k[1].get(), env)));
                return Flow::Normal;
            case Ast::For: {
                Env *loop = E.new_env(env);
                const Ast *init = n->k[0].get();
                bool per_iteration = init->type == Ast::Var && init->kind != 0;
                if (init->type != Ast::Empty) exec(init, loop);
                for (;;) {
                    if (n->k[1]->type != Ast::Empty && !E.truthy(eval(n->k[1].get(), loop))) break;
                    Env *iter = loop;
                    if (per_iteration) {  // each turn has its own copy of let variables, for closures made inside
                        iter = E.new_env(env);
                        iter->vars = loop->vars;
                    }
                    bool stop = false;
                    Flow f = exec(n->k[3].get(), iter);
                    if (per_iteration) loop->vars = iter->vars;
                    if (loop_flow(f, my_label, stop)) return f;
                    if (stop) break;
                    if (n->k[2]->type != Ast::Empty) eval(n->k[2].get(), loop);
                }
                return Flow::Normal;
            }
            case Ast::ForIn:
            case Ast::ForOf: {
                Value src = eval(n->k[1].get(), env);
                if (n->type == Ast::ForOf && src.obj() && (src.o->props.count("__gfn") || src.o->kind == Kind::Plain || src.o->kind == Kind::Function)) {
                    // an iterator (a generator, or one written by the page): item by item, so an endless one can stop at
                    // a break, and return() is called when the loop leaves early
                    Value it = src, mk = E.get(src, SYM_MARK "iterator");
                    if (E.callable(mk)) it = E.call(mk, src, {});
                    Value next = it.obj() ? E.get(it, "next") : Value();
                    if (E.callable(next)) return for_of_lazy(n, env, it, next, my_label);
                }
                std::vector<Value> items;
                Pin pin(E, &items);  // the body may await: the items stay alive
                if (n->type == Ast::ForOf) items = iterate(src);
                else if (src.obj()) {
                    std::vector<std::string> seen;
                    for (Obj *o = src.o; o && seen.size() < 1000000; o = o->proto) {
                        // the built-in methods of the language (Array.prototype.push...) are not enumerable; what a
                        // page adds to those prototypes is
                        bool builtin = o != src.o && (o == E.object_proto || o == E.function_proto || o == E.array_proto || o == E.string_proto ||
                                                      o == E.number_proto || o == E.boolean_proto || o == E.error_proto || o == E.regexp_proto ||
                                                      o == E.date_proto || o == E.map_proto || o == E.set_proto || o == E.list_iter_proto ||
                                                      o == E.symbol_proto || o == E.generator_proto);
                        for (auto &k : E.keys(o)) {
                            if (builtin) {
                                auto it = o->props.find(k);
                                if (it != o->props.end() && it->second.obj() && (it->second.o->xr().native || it->second.o->prelude || it->second.o->kind == Kind::Accessor)) continue;
                            }
                            if (std::find(seen.begin(), seen.end(), k) == seen.end()) {
                                seen.push_back(k);
                                items.push_back(Value(k));
                            }
                        }
                        if (o == E.object_proto) break;
                    }
                } else if (src.t == Value::Str)
                    for (size_t i = 0; i < src.str().size(); i++) items.push_back(Value(std::to_string(i)));
                const Ast *target = n->k[0].get();
                bool lexical = target->type == Ast::Var && target->kind != 0;
                for (auto &item : items) {
                    Env *iter = lexical ? E.new_env(env) : env;
                    if (target->type == Ast::Var) bind(target->k[0]->k[0].get(), item, iter, target->kind == 0 ? 0 : 1);
                    else bind(target, item, iter, 2);
                    bool stop = false;
                    Flow f = exec(n->k[2].get(), iter);
                    if (loop_flow(f, my_label, stop)) return f;
                    if (stop) break;
                }
                return Flow::Normal;
            }
            case Ast::With: {
                Value o = eval(n->k[0].get(), env);
                if (o.t == Value::Undef || o.t == Value::Null) E.throw_error("TypeError", "with needs an object");
                Env *w = E.new_env(env);
                w->with = o.obj() ? o.o : E.to_object(o);
                E.any_with = true;
                return exec(n->k[1].get(), w);
            }
            case Ast::Labeled: {
                Flow f = exec(n->k[0].get(), env, n->s);
                if (f == Flow::Break && label == n->s) {
                    label.clear();
                    return Flow::Normal;
                }
                return f;
            }
            case Ast::Break: label = n->s; return Flow::Break;
            case Ast::Continue: label = n->s; return Flow::Continue;
            case Ast::Return: ret = n->k.empty() ? Value() : eval(n->k[0].get(), env); return Flow::Return;
            case Ast::Throw: throw Thrown{eval(n->k[0].get(), env)};
            case Ast::Try: {
                Flow f = Flow::Normal;
                bool has_catch = n->k[2]->type != Ast::Empty;
                try {
                    f = exec(n->k[0].get(), env);
                } catch (GenReturn &) {  // gen.return(): the finally block still runs
                    if (n->k.size() > 3) {
                        Flow ff = exec(n->k[3].get(), env);
                        if (ff != Flow::Normal) return ff;
                    }
                    throw;
                } catch (Thrown &t) {
                    if (!has_catch) {
                        if (n->k.size() > 3) {
                            Flow ff = exec(n->k[3].get(), env);
                            if (ff != Flow::Normal) return ff;
                        }
                        throw;
                    }
                    if (E.trace_caught > 0 && E.page.log) {  // js_report: what the scripts caught and hid
                        E.trace_caught--;
                        Value st = t.v.obj() ? E.get(t.v, "stack") : Value();
                        (void)st;
                        E.page.log("caught: " + E.to_string(t.v).substr(0, 200) + " @" + std::to_string(last_stmt_pos));
                    }
                    Env *c = E.new_env(env);
                    if (n->k[1]->type != Ast::Empty) bind(n->k[1].get(), t.v, c, 1);
                    try {
                        f = exec(n->k[2].get(), c);
                    } catch (Thrown &) {
                        if (n->k.size() > 3) {
                            Flow ff = exec(n->k[3].get(), env);
                            if (ff != Flow::Normal) return ff;
                        }
                        throw;
                    }
                }
                if (n->k.size() > 3) {
                    Value saved = ret;
                    Flow ff = exec(n->k[3].get(), env);
                    if (ff != Flow::Normal) return ff;
                    ret = saved;
                }
                return f;
            }
            case Ast::Switch: {
                Value v = eval(n->k[0].get(), env);
                Env *b = E.new_env(env);
                int start = -1, def = -1;
                for (size_t i = 1; i < n->k.size(); i++) {
                    const Ast *c = n->k[i].get();
                    if (c->flag) {
                        def = (int)i;
                        continue;
                    }
                    if (E.strict_equal(v, eval(c->k[1].get(), b))) {
                        start = (int)i;
                        break;
                    }
                }
                if (start < 0) start = def;
                if (start < 0) return Flow::Normal;
                for (size_t i = (size_t)start; i < n->k.size(); i++) {
                    Flow f = exec_list(n->k[i]->k[0]->k, b);
                    if (f == Flow::Break && (label.empty() || label == my_label)) {
                        label.clear();
                        return Flow::Normal;
                    }
                    if (f != Flow::Normal) return f;
                }
                return Flow::Normal;
            }
            default: eval(n, env); return Flow::Normal;
        }
    }

    // ---------- classes ----------

    Value make_class(const Ast *n, Env *env) {
        Value parent;
        bool derived = n->k[0]->type != Ast::Empty;
        if (derived) {
            parent = eval(n->k[0].get(), env);
            if (!parent.nullish() && !E.callable(parent)) E.throw_error("TypeError", "class extends a value that is not a constructor");
        }
        Env *cenv = E.new_env(env);
        // the constructor
        const Ast *ctor = nullptr;
        for (size_t i = 1; i < n->k.size(); i++) {
            const Ast *m = n->k[i].get();
            if (m->kind == 4 && !m->flag && m->k[0]->s == "constructor") ctor = m->k[1].get();
        }
        Obj *cls = E.make(Kind::Function, derived && parent.obj() ? parent.o : E.function_proto);
        cls->is_class = true;
        cls->derived = derived;
        cls->name = n->s;
        cls->fn = ctor;
        cls->scope = cenv;
        capture(cenv);
        cls->x().fields = n;
        Obj *proto = E.make(Kind::Plain, derived ? (parent.obj() ? E.get(parent, "prototype").o : nullptr) : E.object_proto);
        if (derived && parent.obj()) cls->target = parent.o;
        E.define(proto, "constructor", Value(cls));
        cls->props["prototype"] = Value(proto);
        cls->order.push_back("prototype");
        if (!n->s.empty()) cenv->vars[n->s] = Value(cls);
        for (size_t i = 1; i < n->k.size(); i++) {
            const Ast *m = n->k[i].get();
            bool is_static = m->kind >= 10;
            int kind = m->kind % 10;
            if (m->kind == 20) {  // static block
                Obj *f = make_closure(m->k[1].get(), cenv);
                std::vector<Value> none;
                f->x().home = cls;
                call_closure(f, Value(cls), none, Value());
                continue;
            }
            if (kind == 1) {  // fields
                if (is_static) {
                    std::string key = m->flag ? E.to_string(eval(m->k[0].get(), cenv)) : m->k[0]->s;
                    Env *fe = E.new_env(cenv);
                    fe->has_this = true;
                    fe->this_val = Value(cls);
                    fe->function_scope = true;
                    E.define(cls, key, m->k[1]->type == Ast::Empty ? Value() : eval(m->k[1].get(), fe));
                }
                continue;
            }
            if (kind == 4 && !m->flag && m->k[0]->s == "constructor" && !is_static) continue;
            std::string key = m->flag ? E.to_string(eval(m->k[0].get(), cenv)) : m->k[0]->s;
            Obj *target = is_static ? cls : proto;
            Obj *f = make_closure(m->k[1].get(), cenv);
            f->x().home = target;
            f->name = key;
            if (kind == 2 || kind == 3) accessor(target, key, f, kind == 2);
            else E.define(target, key, Value(f));
        }
        return Value(cls);
    }

    void accessor(Obj *target, const std::string &key, Obj *f, bool getter) {
        auto it = target->props.find(key);
        Obj *acc;
        if (it != target->props.end() && it->second.obj() && it->second.o->kind == Kind::Accessor) acc = it->second.o;
        else {
            acc = E.make(Kind::Accessor, nullptr);
            E.define(target, key, Value(acc));
        }
        (getter ? acc->x().getter : acc->x().setter) = f;
    }

    // runs the field initializers of a class on a new instance
    void init_fields(Obj *cls, const Value &self) {
        const Ast *n = cls->xr().fields;
        if (!n) return;
        for (size_t i = 1; i < n->k.size(); i++) {
            const Ast *m = n->k[i].get();
            if (m->kind != 1) continue;
            Env *fe = E.new_env(cls->scope);
            fe->has_this = true;
            fe->this_val = self;
            fe->function_scope = true;
            std::string key = m->flag ? E.to_string(eval(m->k[0].get(), fe)) : m->k[0]->s;
            E.set(self, key, m->k[1]->type == Ast::Empty ? Value() : eval(m->k[1].get(), fe));
        }
    }

    Value construct_class(Obj *cls, std::vector<Value> &args, const Value &new_target) {
        Value self;
        Obj *nt = new_target.obj() ? new_target.o : cls;
        if (!cls->derived) {
            Value proto = E.get(Value(nt), "prototype");
            self = Value(E.make(Kind::Plain, proto.obj() ? proto.o : E.object_proto));
            init_fields(cls, self);
        }
        if (!cls->fn) {
            // implicit constructor: passes everything to the parent
            if (cls->derived) {
                if (!cls->target) E.throw_error("TypeError", "class has no parent");
                self = E.construct(Value(cls->target), args, Value(nt));
                init_fields(cls, self);
            }
            return self;
        }
        Scopes scopes(E);
        Env *env = E.new_env(cls->scope);
        env->function_scope = true;
        env->has_this = true;
        env->this_val = self;
        env->func = cls;
        env->new_target = Value(nt);
        if (info_of(cls->fn) & ARGUMENTS) {
            Obj *argo = E.make(Kind::Arguments, E.object_proto);
            argo->arr = args;
            env->vars["arguments"] = Value(argo);
        }
        const Ast *f = cls->fn;
        size_t i = 0;
        for (auto &p : f->k[0]->k) {
            if (p->type == Ast::RestElem) {
                std::vector<Value> rest(args.begin() + (long)std::min(i, args.size()), args.end());
                bind(p->k[0].get(), Value(E.make_array(rest)), env, 1);
                break;
            }
            bind(p.get(), i < args.size() ? args[i] : Value(), env, 1);
            i++;
        }
        const Ast *body = f->k[1].get();
        hoist(body, env, false);
        hoist_block(body->k, env);
        Flow fl = exec_list(body->k, env);
        if (fl == Flow::Return && ret.obj()) {
            Value r = ret;
            ret = Value();
            return r;
        }
        ret = Value();
        return env->this_val;
    }

    // ---------- expressions ----------

    std::vector<Value> args_of(const Ast *call, size_t from, Env *env) {
        std::vector<Value> a;
        Pin pin(E, &a);  // an argument may await: the ones before it stay alive
        for (size_t i = from; i < call->k.size(); i++) {
            const Ast *x = call->k[i].get();
            if (x->type == Ast::Spread) {
                for (auto &v : iterate(eval(x->k[0].get(), env))) a.push_back(v);
            } else a.push_back(eval(x, env));
        }
        return a;
    }

    struct Short {};  // optional chain stopped at null or undefined

    Value member_base(const Ast *n, Env *env) {
        Value o = eval(n->k[0].get(), env);
        if (n->flag && o.nullish()) throw Short{};
        return o;
    }

    Obj *super_home(Env *env) {
        for (Env *e = env; e; e = e->parent)
            if (e->func && !e->func->arrow) return e->func->xr().home ? e->func->xr().home : (e->func->is_class ? e->func : nullptr);
        return nullptr;
    }

    Value super_get(Env *env, const std::string &key) {
        Obj *home = super_home(env);
        if (!home || !home->proto) {
            // in a constructor: the parent's prototype
            for (Env *e = env; e; e = e->parent)
                if (e->func && e->func->is_class && e->func->target) return E.get(E.get(Value(e->func->target), "prototype"), key);
            return Value();
        }
        Obj *start = home->proto;
        // getters run with the current this
        for (Obj *o = start; o; o = o->proto) {
            auto it = o->props.find(key);
            if (it != o->props.end()) {
                if (it->second.obj() && it->second.o->kind == Kind::Accessor)
                    return it->second.o->xr().getter ? E.call(Value(it->second.o->xr().getter), this_of(env), {}) : Value();
                return it->second;
            }
        }
        return Value();
    }

    Value eval(const Ast *n, Env *env) {
        E.step();
        switch (n->type) {
            case Ast::Num: return Value(n->n);
            case Ast::Str: return Value(n->s);
            case Ast::Template: {
                std::string s;
                for (size_t i = 0; i < n->k.size(); i++) s += i % 2 == 0 ? n->k[i]->s : E.to_string(eval(n->k[i].get(), env));
                E.account(s.size());
                return Value(s);
            }
            case Ast::TaggedTemplate: {
                Value tag = eval(n->k[0].get(), env);
                const Ast *t = n->k[1].get();
                std::vector<Value> strings, args;
                for (size_t i = 0; i < t->k.size(); i++) {
                    if (i % 2 == 0) strings.push_back(Value(t->k[i]->s));
                    else args.push_back(eval(t->k[i].get(), env));
                }
                Obj *arr = E.make_array(strings);
                E.define(arr, "raw", Value(E.make_array(strings)));
                args.insert(args.begin(), Value(arr));
                return E.call(tag, Value(), args);
            }
            case Ast::Regex: {
                std::vector<Value> a{Value(n->s), Value(n->k[0]->s)};
                return E.construct(E.get(Value(E.global), "RegExp"), a);
            }
            case Ast::Ident: {
                const std::string &s = n->s;
                if (s == "null") return Value::null();
                if (s == "true") return Value(true);
                if (s == "false") return Value(false);
                if (s == "undefined") {
                    if (Value *v = lookup(env, s)) return *v;
                    return Value();
                }
                if (s == "new.target") {
                    for (Env *e = env; e; e = e->parent)
                        if (e->function_scope && e->func && !e->func->arrow) return e->new_target;
                    return Value();
                }
                return get_var(env, s);
            }
            case Ast::This: return this_of(env);
            case Ast::Super: return super_get(env, "constructor");
            case Ast::Array: {
                Obj *a = E.make_array();
                for (auto &c : n->k) {
                    if (c->type == Ast::Hole) a->arr.push_back(Value::hole());
                    else if (c->type == Ast::Spread)
                        for (auto &v : iterate(eval(c->k[0].get(), env))) a->arr.push_back(v);
                    else a->arr.push_back(eval(c.get(), env));
                }
                E.account(a->arr.size() * 16);
                return Value(a);
            }
            case Ast::Object: {
                Obj *o = E.make();
                for (auto &c : n->k) {
                    if (c->type == Ast::Spread) {
                        Value src = eval(c->k[0].get(), env);
                        if (src.obj())
                            for (auto &key : E.copy_keys(src.o)) E.define(o, key, E.get(src, key));
                        else if (src.t == Value::Str) {
                            size_t i = 0;
                            for (auto &ch : iterate(src)) E.define(o, std::to_string(i++), ch);
                        }
                        continue;
                    }
                    std::string key = c->flag ? E.to_string(eval(c->k[0].get(), env)) : c->k[0]->s;
                    if (c->kind == 2 || c->kind == 3) {
                        Obj *f = make_closure(c->k[1].get(), env);
                        f->x().home = o;
                        accessor(o, key, f, c->kind == 2);
                        continue;
                    }
                    Value v = eval(c->k[1].get(), env);
                    if (v.obj() && v.o->kind == Kind::Function) {
                        if (c->kind == 4) v.o->x().home = o;
                        if (v.o->name.empty() && !v.o->is_class) v.o->name = key;
                    }
                    if (key == "__proto__" && !c->flag) {
                        if (v.obj() || v.t == Value::Null) o->proto = v.o;
                        continue;
                    }
                    E.define(o, key, v);
                }
                return Value(o);
            }
            case Ast::Func:
            case Ast::Arrow: return Value(make_closure(n, env));
            case Ast::Class: return make_class(n, env);
            case Ast::Member:
            case Ast::Index: {
                if (n->k[0]->type == Ast::Super) return super_get(env, n->type == Ast::Member ? n->s : E.to_string(eval(n->k[1].get(), env)));
                Value o = member_base(n, env);
                std::string key = n->type == Ast::Member ? n->s : key_of(eval(n->k[1].get(), env));
                if (o.nullish())
                    E.throw_error("TypeError", "cannot read properties of " + E.to_string(o) + " (reading '" + key + "')" + (E.trace_caught > 0 ? " [" + describe(n->k[0].get()) + " @" + std::to_string(n->pos) + "]" : ""));
                return E.get(o, key);
            }
            case Ast::OptChain:
                try {
                    return eval(n->k[0].get(), env);
                } catch (Short &) {
                    return Value();
                }
            case Ast::Call: return call(n, env);
            case Ast::New: {
                Value f = eval(n->k[0].get(), env);
                std::vector<Value> a = args_of(n, 1, env);
                return E.construct(f, a);
            }
            case Ast::Unary: {
                const std::string &op = n->s;
                if (op == "yield") {
                    Coro *c = E.running;
                    if (c && c->generator && function_env(env) == c->body_env) {
                        Value v = n->k.empty() ? Value() : eval(n->k[0].get(), env);
                        return n->kind == 1 ? yield_star(c, v) : yield_stop(c, v);
                    }
                    if (!gen_out) return Value();
                    Value v = n->k.empty() ? Value() : eval(n->k[0].get(), env);
                    if (n->kind == 1)
                        for (auto &x : iterate(v)) gen_out->push_back(x);
                    else gen_out->push_back(v);
                    if (gen_out->size() >= MAX_YIELDS) throw GenFull{};
                    return Value();  // what next(x) sends is not known here
                }
                if (op == "await") {
                    Value v = eval(n->k[0].get(), env);
                    Coro *c = E.running;
                    if (c && !c->generator && function_env(env) == c->body_env) return await_stop(c, v);
                    // elsewhere (the top of a module, the old way): runs what is due until the promise settles
                    if (!v.obj() || !v.o->props.count("__state")) {
                        if (v.obj() && E.callable(E.get(v, "then"))) v = E.resolve_promise(v);  // another thenable: through a promise
                        else return v;
                    }
                    E.settle(v.o);
                    double st = E.to_number(v.o->props["__state"]);
                    if (st == 2) throw Thrown{v.o->props["__value"]};
                    return st == 1 ? v.o->props["__value"] : Value();
                }
                if (op == "typeof") {
                    if (n->k[0]->type == Ast::Ident && !lookup(env, n->k[0]->s) && !E.global->props.count(n->k[0]->s) && !(E.any_with && with_scope(env, n->k[0]->s))) {
                        const std::string &s = n->k[0]->s;
                        if (s == "undefined") return Value("undefined");
                        if (s != "null" && s != "true" && s != "false" && s != "NaN" && s != "Infinity") return Value("undefined");
                    }
                    return Value(E.type_of(eval(n->k[0].get(), env)));
                }
                if (op == "delete") {
                    const Ast *t = n->k[0].get();
                    if (t->type == Ast::Member || t->type == Ast::Index) {
                        Value o = eval(t->k[0].get(), env);
                        std::string key = t->type == Ast::Member ? t->s : key_of(eval(t->k[1].get(), env));
                        if (o.obj()) return Value(E.remove(o.o, key));
                    }
                    return Value(true);
                }
                Value v = eval(n->k[0].get(), env);
                if (op == "!") return Value(!E.truthy(v));
                if (op == "-") return Value(-E.to_number(v));
                if (op == "+") return Value(E.to_number(v));
                if (op == "~") return Value((double)~to_int32(E.to_number(v)));
                if (op == "void") return Value();
                return Value();
            }
            case Ast::Update: {
                const Ast *t = n->k[0].get();
                double old = E.to_number(eval(t, env));
                double nv = n->s == "++" ? old + 1 : old - 1;
                assign_to(t, Value(nv), env);
                return Value(n->flag ? nv : old);
            }
            case Ast::Binary: {
                Value a = eval(n->k[0].get(), env);
                Value b = eval(n->k[1].get(), env);
                if (E.trace_caught > 0 && n->s == "in" && !b.obj())
                    E.throw_error("TypeError", "cannot use 'in' on " + E.to_string(b) + " [" + describe(n->k[1].get()) + " @" + std::to_string(n->pos) + "]");
                if (E.trace_caught > 0 && n->s == "instanceof" && !E.callable(b))
                    E.throw_error("TypeError", "right side of instanceof is not callable [" + describe(n->k[1].get()) + " @" + std::to_string(n->pos) + "]");
                return binary(n->s, a, b);
            }
            case Ast::Logical: {
                Value a = eval(n->k[0].get(), env);
                if (n->s == "&&") return E.truthy(a) ? eval(n->k[1].get(), env) : a;
                if (n->s == "||") return E.truthy(a) ? a : eval(n->k[1].get(), env);
                return a.nullish() ? eval(n->k[1].get(), env) : a;
            }
            case Ast::Cond: return E.truthy(eval(n->k[0].get(), env)) ? eval(n->k[1].get(), env) : eval(n->k[2].get(), env);
            case Ast::Seq: {
                Value v;
                for (auto &c : n->k) v = eval(c.get(), env);
                return v;
            }
            case Ast::Assign: {
                const Ast *t = n->k[0].get();
                const std::string &op = n->s;
                // o.k = v and o[k] op= v: the object and the key first, once, then the value (the standard order:
                // React's "(e = {...}).next = e" points the new object at itself)
                if ((t->type == Ast::Member || t->type == Ast::Index) && t->k[0]->type != Ast::Super) {
                    Value o = eval(t->k[0].get(), env);
                    std::string key = t->type == Ast::Member ? t->s : key_of(eval(t->k[1].get(), env));
                    auto store = [&](const Value &v) {
                        if (o.nullish()) E.throw_error("TypeError", "cannot set properties of " + E.to_string(o) + " (setting '" + key + "')");
                        E.set(o, key, v);
                    };
                    if (op == "=") {
                        if (o.nullish()) store(Value());  // the error before the value, like browsers
                        Value v = eval(n->k[1].get(), env);
                        store(v);
                        return v;
                    }
                    if (o.nullish()) E.throw_error("TypeError", "cannot read properties of " + E.to_string(o) + " (reading '" + key + "')");
                    Value cur = E.get(o, key);
                    if (op == "&&=" || op == "||=" || op == "?\?=") {
                        bool go = op == "&&=" ? E.truthy(cur) : op == "||=" ? !E.truthy(cur) : cur.nullish();
                        if (!go) return cur;
                        Value v = eval(n->k[1].get(), env);
                        store(v);
                        return v;
                    }
                    Value v = binary(op.substr(0, op.size() - 1), cur, eval(n->k[1].get(), env));
                    store(v);
                    return v;
                }
                if (op == "=") {
                    Value v = eval(n->k[1].get(), env);
                    if (t->type == Ast::ArrayPat || t->type == Ast::ObjectPat) bind(t, v, env, 2);
                    else {
                        if (t->type == Ast::Ident && v.obj() && v.o->kind == Kind::Function && v.o->name.empty() && !v.o->is_class) v.o->name = t->s;
                        assign_to(t, v, env);
                    }
                    return v;
                }
                Value cur = eval(t, env);
                if (op == "&&=" || op == "||=" || op == "?\?=") {
                    bool go = op == "&&=" ? E.truthy(cur) : op == "||=" ? !E.truthy(cur) : cur.nullish();
                    if (!go) return cur;
                    Value v = eval(n->k[1].get(), env);
                    assign_to(t, v, env);
                    return v;
                }
                Value v = binary(op.substr(0, op.size() - 1), cur, eval(n->k[1].get(), env));
                assign_to(t, v, env);
                return v;
            }
            case Ast::Spread: E.throw_error("SyntaxError", "unexpected ...");
            case Ast::Hole: return Value();
            default: break;
        }
        E.throw_error("SyntaxError", "unsupported expression");
    }

    static std::string key_of_num(double d) { return num_str(d); }
    std::string key_of(const Value &v) {
        if (v.t == Value::Num) return key_of_num(v.n);
        return E.to_string(v);
    }

    void assign_to(const Ast *t, const Value &v, Env *env) {
        if (t->type == Ast::Ident) {
            set_var(env, t->s, v);
            return;
        }
        if (t->type == Ast::Member || t->type == Ast::Index) {
            Value o = eval(t->k[0].get(), env);
            std::string key = t->type == Ast::Member ? t->s : key_of(eval(t->k[1].get(), env));
            if (o.nullish()) E.throw_error("TypeError", "cannot set properties of " + E.to_string(o) + " (setting '" + key + "')");
            E.set(o, key, v);
            return;
        }
        bind(t, v, env, 2);
    }

    static int32_t to_int32(double d) {
        if (!std::isfinite(d)) return 0;
        double m = std::fmod(std::trunc(d), 4294967296.0);
        if (m < 0) m += 4294967296.0;
        return (int32_t)(uint32_t)m;
    }

    Value binary(const std::string &op, const Value &a, const Value &b) {
        char c = op[0];
        if (op == "+") {
            Value pa = E.to_primitive(a), pb = E.to_primitive(b);
            if (pa.t == Value::Str || pb.t == Value::Str) {
                std::string s = E.to_string(pa) + E.to_string(pb);
                E.account(s.size());
                return Value(s);
            }
            return Value(E.to_number(pa) + E.to_number(pb));
        }
        if (op == "-") return Value(E.to_number(a) - E.to_number(b));
        if (op == "*") return Value(E.to_number(a) * E.to_number(b));
        if (op == "/") return Value(E.to_number(a) / E.to_number(b));
        if (op == "%") return Value(std::fmod(E.to_number(a), E.to_number(b)));
        if (op == "**") return Value(std::pow(E.to_number(a), E.to_number(b)));
        if (op == "===") return Value(E.strict_equal(a, b));
        if (op == "!==") return Value(!E.strict_equal(a, b));
        if (op == "==") return Value(E.loose_equal(a, b));
        if (op == "!=") return Value(!E.loose_equal(a, b));
        if (c == '<' || c == '>') {
            if (op == "<<") return Value((double)(int32_t)((uint32_t)to_int32(E.to_number(a)) << (to_int32(E.to_number(b)) & 31)));
            if (op == ">>") return Value((double)(to_int32(E.to_number(a)) >> (to_int32(E.to_number(b)) & 31)));
            if (op == ">>>") return Value((double)((uint32_t)to_int32(E.to_number(a)) >> (to_int32(E.to_number(b)) & 31)));
            Value pa = E.to_primitive(a), pb = E.to_primitive(b);
            int r;  // -1 less, 0 equal, 1 greater, 2 undefined (NaN)
            if (pa.t == Value::Str && pb.t == Value::Str) r = pa.str() < pb.str() ? -1 : pa.str() == pb.str() ? 0 : 1;
            else {
                double x = E.to_number(pa), y = E.to_number(pb);
                r = std::isnan(x) || std::isnan(y) ? 2 : x < y ? -1 : x == y ? 0 : 1;
            }
            if (r == 2) return Value(false);
            if (op == "<") return Value(r < 0);
            if (op == ">") return Value(r > 0);
            if (op == "<=") return Value(r <= 0);
            return Value(r >= 0);
        }
        if (op == "&") return Value((double)(to_int32(E.to_number(a)) & to_int32(E.to_number(b))));
        if (op == "|") return Value((double)(to_int32(E.to_number(a)) | to_int32(E.to_number(b))));
        if (op == "^") return Value((double)(to_int32(E.to_number(a)) ^ to_int32(E.to_number(b))));
        if (op == "instanceof") {
            if (!E.callable(b)) E.throw_error("TypeError", "right side of instanceof is not callable" + (E.trace_caught > 0 ? " (" + E.type_of(b) + " " + E.to_string(b).substr(0, 60) + ")" : std::string()));
            Value has = E.get(b, SYM_MARK "hasInstance");  // Symbol.hasInstance: classes of the page, the element classes of the DOM
            if (E.callable(has)) return Value(E.truthy(E.call(has, b, {a})));
            if (!a.obj()) return Value(false);
            Value proto = E.get(b, "prototype");
            if (b.o->target && !proto.obj() && b.o->xr().has_bound) proto = E.get(Value(b.o->target), "prototype");
            for (Obj *o = a.o->proto; o; o = o->proto)
                if (proto.obj() && o == proto.o) return Value(true);
            return Value(false);
        }
        if (op == "in") {
            if (!b.obj()) E.throw_error("TypeError", "cannot use 'in' on " + E.to_string(b));
            return Value(E.has(b, key_of(a)));
        }
        E.throw_error("SyntaxError", "unknown operator " + op);
    }

    Value call(const Ast *n, Env *env) {
        const Ast *callee = n->k[0].get();
        Value self, fn;
        if (callee->type == Ast::Super) {
            // super(...) in a constructor
            Env *fe = nullptr;
            for (Env *e = env; e; e = e->parent)
                if (e->function_scope && e->func && e->func->is_class) {
                    fe = e;
                    break;
                }
            if (!fe || !fe->func->target) E.throw_error("SyntaxError", "super() outside a derived constructor");
            std::vector<Value> a = args_of(n, 1, env);
            Value obj = E.construct(Value(fe->func->target), a, fe->new_target);
            fe->this_val = obj;
            init_fields(fe->func, obj);
            return obj;
        }
        if (callee->type == Ast::Member || callee->type == Ast::Index) {
            if (callee->k[0]->type == Ast::Super) {
                self = this_of(env);
                fn = super_get(env, callee->type == Ast::Member ? callee->s : E.to_string(eval(callee->k[1].get(), env)));
            } else {
                self = member_base(callee, env);
                std::string key = callee->type == Ast::Member ? callee->s : key_of(eval(callee->k[1].get(), env));
                if (self.nullish())
                    E.throw_error("TypeError", "cannot read properties of " + E.to_string(self) + " (reading '" + key + "')" + (E.trace_caught > 0 ? " [" + describe(callee->k[0].get()) + " @" + std::to_string(callee->pos) + "]" : ""));
                fn = E.get(self, key);
                if (!E.callable(fn)) {
                    if (n->flag && fn.nullish()) throw Short{};
                    E.throw_error("TypeError", (callee->k[0]->type == Ast::Ident ? callee->k[0]->s + "." : std::string()) + key + " is not a function" +
                                                   (E.trace_caught > 0 ? " [" + describe(callee) + ", a " + E.type_of(fn) + " @" + std::to_string(callee->pos) + "]" : ""));
                }
            }
        } else {
            fn = eval(callee, env);
            if (n->flag && fn.nullish()) throw Short{};
            if (E.any_with && callee->type == Ast::Ident)  // with (o) f(): a method of o, called on it
                if (Env *w = with_scope(env, callee->s)) self = Value(w->with);
        }
        if (!E.callable(fn))
            E.throw_error("TypeError", (callee->type == Ast::Ident ? callee->s : std::string("expression")) + " is not a function" +
                                           (E.trace_caught > 0 ? " [a " + E.type_of(fn) + " @" + std::to_string(callee->pos) + "]" : ""));
        std::vector<Value> a = args_of(n, 1, env);
        return E.call(fn, self, a);
    }

private:
    Engine &E;
};

thread_local bool Interp::body_next = false;

// on the coroutine's own stack: the body of the generator or async function
void CoroRun::body(Coro *c) {
    Engine &E = *c->E;
    Interp in(E);
    std::vector<Value> args = c->args;
    if (c->generator) {
        now_gen = true;
        Interp::body_next = true;
        try {
            c->ret = in.call_closure(c->fn.o, c->self, args, Value());
        } catch (GenReturn &g) {
            c->ret = g.v;
        }
    } else {
        now_async = true;
        Interp::body_next = true;
        c->ret = in.call_closure(c->fn.o, c->self, args, Value());  // a promise: rejected if the body threw
    }
}

// ================= engine =================

Engine::Engine(const Page &p, const Limits &l) : page(p), limits(l) {
    started_ms = wall_ms();
    top = new_env(nullptr);
    top->function_scope = true;
    setup_builtins();
    setup_dom();
    // URLSearchParams, written in JavaScript itself (small and rarely hot), and URL.searchParams
    static const char *extra = R"JS(
(function (g) {
  function dec(s) { try { return decodeURIComponent(String(s).replace(/\+/g, ' ')); } catch (e) { return String(s); } }
  function enc(s) { return encodeURIComponent(String(s)).replace(/%20/g, '+'); }
  function P(init) {
    this._l = [];
    if (init == null) return;
    if (typeof init === 'object') {
      if (init instanceof P) { for (var i = 0; i < init._l.length; i++) this._l.push([init._l[i][0], init._l[i][1]]); return; }
      if (Array.isArray(init)) { for (var j = 0; j < init.length; j++) this._l.push([String(init[j][0]), String(init[j][1])]); return; }
      for (var k in init) if (Object.prototype.hasOwnProperty.call(init, k)) this._l.push([k, String(init[k])]);
      return;
    }
    var s = String(init);
    if (s.charAt(0) === '?') s = s.slice(1);
    var parts = s.split('&');
    for (var n = 0; n < parts.length; n++) {
      if (!parts[n]) continue;
      var eq = parts[n].indexOf('=');
      this._l.push(eq < 0 ? [dec(parts[n]), ''] : [dec(parts[n].slice(0, eq)), dec(parts[n].slice(eq + 1))]);
    }
  }
  P.prototype.append = function (k, v) { this._l.push([String(k), String(v)]); };
  P.prototype['delete'] = function (k) { k = String(k); this._l = this._l.filter(function (e) { return e[0] !== k; }); };
  P.prototype.get = function (k) { k = String(k); for (var i = 0; i < this._l.length; i++) if (this._l[i][0] === k) return this._l[i][1]; return null; };
  P.prototype.getAll = function (k) { k = String(k); return this._l.filter(function (e) { return e[0] === k; }).map(function (e) { return e[1]; }); };
  P.prototype.has = function (k) { return this.get(k) !== null; };
  P.prototype.set = function (k, v) {
    k = String(k); v = String(v);
    var done = false, out = [];
    for (var i = 0; i < this._l.length; i++) {
      if (this._l[i][0] !== k) out.push(this._l[i]);
      else if (!done) { out.push([k, v]); done = true; }
    }
    if (!done) out.push([k, v]);
    this._l = out;
  };
  P.prototype.sort = function () { this._l.sort(function (a, b) { return a[0] < b[0] ? -1 : a[0] > b[0] ? 1 : 0; }); };
  P.prototype.forEach = function (f, t) { for (var i = 0; i < this._l.length; i++) f.call(t, this._l[i][1], this._l[i][0], this); };
  P.prototype.toString = function () { return this._l.map(function (e) { return enc(e[0]) + '=' + enc(e[1]); }).join('&'); };
  function it(list, pick) {
    var i = 0, o = { next: function () { return i < list.length ? { value: pick(list[i++]), done: false } : { value: undefined, done: true }; } };
    if (typeof Symbol !== 'undefined' && Symbol.iterator) o[Symbol.iterator] = function () { return this; };
    return o;
  }
  P.prototype.entries = function () { return it(this._l, function (e) { return [e[0], e[1]]; }); };
  P.prototype.keys = function () { return it(this._l, function (e) { return e[0]; }); };
  P.prototype.values = function () { return it(this._l, function (e) { return e[1]; }); };
  if (typeof Symbol !== 'undefined' && Symbol.iterator) P.prototype[Symbol.iterator] = P.prototype.entries;
  g.URLSearchParams = P;
  var N = g.URL;
  if (typeof N === 'function') {
    var U = function URL(u, b) { var o = b === undefined ? N(u) : N(u, b); o.searchParams = new P(o.search); return o; };
    for (var k in N) if (Object.prototype.hasOwnProperty.call(N, k)) U[k] = N[k];
    g.URL = U;
  }
})(this);
)JS";
    try {
        run(extra, "veu:urlsearchparams");
    } catch (...) {
    }
    // TreeWalker, NodeIterator and document.implementation, also in JavaScript (React, Fluent UI, polyfills)
    static const char *dom_extra = R"JS(
(function (g) {
  var d = g.document;
  if (!d) return;
  var F = { FILTER_ACCEPT: 1, FILTER_REJECT: 2, FILTER_SKIP: 3, SHOW_ALL: 0xFFFFFFFF, SHOW_ELEMENT: 1, SHOW_ATTRIBUTE: 2,
    SHOW_TEXT: 4, SHOW_CDATA_SECTION: 8, SHOW_PROCESSING_INSTRUCTION: 64, SHOW_COMMENT: 128, SHOW_DOCUMENT: 256,
    SHOW_DOCUMENT_TYPE: 512, SHOW_DOCUMENT_FRAGMENT: 1024 };
  g.NodeFilter = F;
  function test(w, n) {
    var bit = 1 << (n.nodeType - 1);
    if (!((w.whatToShow >>> 0) & bit)) return 3;
    var f = w.filter;
    if (!f) return 1;
    var r = typeof f === 'function' ? f(n) : f.acceptNode(n);
    return r === undefined ? 1 : r;
  }
  function TW(root, what, filter) {
    this.root = root; this.whatToShow = what === undefined ? 0xFFFFFFFF : what >>> 0;
    this.filter = filter || null; this.currentNode = root;
  }
  TW.prototype.parentNode = function () {
    var n = this.currentNode;
    while (n && n !== this.root) { n = n.parentNode; if (n && test(this, n) === 1) return this.currentNode = n; }
    return null;
  };
  function kids(w, first) {
    var n = first ? w.currentNode.firstChild : w.currentNode.lastChild;
    while (n) {
      var r = test(w, n);
      if (r === 1) return w.currentNode = n;
      if (r === 3) { var c = first ? n.firstChild : n.lastChild; if (c) { n = c; continue; } }
      while (n) {
        var s = first ? n.nextSibling : n.previousSibling;
        if (s) { n = s; break; }
        var p = n.parentNode;
        if (!p || p === w.root || p === w.currentNode) return null;
        n = p;
      }
    }
    return null;
  }
  TW.prototype.firstChild = function () { return kids(this, true); };
  TW.prototype.lastChild = function () { return kids(this, false); };
  function sib(w, next) {
    var n = w.currentNode;
    if (n === w.root) return null;
    for (;;) {
      var s = next ? n.nextSibling : n.previousSibling;
      while (s) {
        var r = test(w, s);
        if (r === 1) return w.currentNode = s;
        var c = next ? s.firstChild : s.lastChild;
        if (r === 2 || !c) s = next ? s.nextSibling : s.previousSibling;
        else s = c;
      }
      n = n.parentNode;
      if (!n || n === w.root || test(w, n) === 1) return null;
    }
  }
  TW.prototype.nextSibling = function () { return sib(this, true); };
  TW.prototype.previousSibling = function () { return sib(this, false); };
  TW.prototype.nextNode = function () {
    var n = this.currentNode, r = 1;
    for (;;) {
      while (r !== 2 && n.firstChild) {
        n = n.firstChild; r = test(this, n);
        if (r === 1) return this.currentNode = n;
      }
      var s = null, t = n;
      while (t) {
        if (t === this.root) return null;
        s = t.nextSibling;
        if (s) break;
        t = t.parentNode;
      }
      if (!s) return null;
      n = s; r = test(this, n);
      if (r === 1) return this.currentNode = n;
    }
  };
  TW.prototype.previousNode = function () {
    var n = this.currentNode;
    while (n !== this.root) {
      var s = n.previousSibling;
      while (s) {
        n = s; var r = test(this, n);
        while (r !== 2 && n.lastChild) { n = n.lastChild; r = test(this, n); }
        if (r === 1) return this.currentNode = n;
        s = n.previousSibling;
      }
      if (n === this.root || !n.parentNode) return null;
      n = n.parentNode;
      if (test(this, n) === 1) return this.currentNode = n;
    }
    return null;
  };
  g.TreeWalker = TW;
  var R = g.Reflect || (g.Reflect = {});
  function list(a) { var o = []; for (var i = 0; i < (a ? a.length : 0); i++) o.push(a[i]); return o; }
  function obj(o, w) { if (o === null || (typeof o !== 'object' && typeof o !== 'function')) throw new TypeError('Reflect.' + w + ' called on non-object'); return o; }
  R.apply = function (f, t, a) { return Function.prototype.apply.call(f, t, list(a)); };
  R.defineProperty = function (o, k, d) { try { Object.defineProperty(obj(o, 'defineProperty'), k, d); return true; } catch (e) { if (e instanceof TypeError && e.message.indexOf('Reflect') === 0) throw e; return false; } };
  R.deleteProperty = function (o, k) { return delete obj(o, 'deleteProperty')[k]; };
  R.get = function (o, k, r) {
    obj(o, 'get');
    if (r === undefined || r === o) return o[k];
    for (var p = o; p; p = Object.getPrototypeOf(p)) {
      var d = Object.getOwnPropertyDescriptor(p, k);
      if (d) return d.get ? d.get.call(r) : d.value;
    }
    return undefined;
  };
  R.set = function (o, k, v, r) {
    obj(o, 'set');
    if (r !== undefined && r !== o) {
      for (var p = o; p; p = Object.getPrototypeOf(p)) {
        var d = Object.getOwnPropertyDescriptor(p, k);
        if (d && d.set) { d.set.call(r, v); return true; }
        if (d) break;
      }
      r[k] = v; return true;
    }
    try { o[k] = v; return true; } catch (e) { return false; }
  };
  R.getOwnPropertyDescriptor = function (o, k) { return Object.getOwnPropertyDescriptor(obj(o, 'getOwnPropertyDescriptor'), k); };
  R.getPrototypeOf = function (o) { return Object.getPrototypeOf(obj(o, 'getPrototypeOf')); };
  R.setPrototypeOf = function (o, p) { Object.setPrototypeOf(obj(o, 'setPrototypeOf'), p); return true; };
  R.has = function (o, k) { return k in obj(o, 'has'); };
  R.isExtensible = function (o) { return Object.isExtensible ? Object.isExtensible(obj(o, 'isExtensible')) : true; };
  R.preventExtensions = function (o) { Object.preventExtensions(obj(o, 'preventExtensions')); return true; };
  R.ownKeys = function (o) {
    var k = Object.getOwnPropertyNames(obj(o, 'ownKeys'));
    return Object.getOwnPropertySymbols ? k.concat(Object.getOwnPropertySymbols(o)) : k;
  };
  if (typeof Symbol !== 'undefined' && Symbol.toStringTag) R[Symbol.toStringTag] = 'Reflect';
  function NI(root, what, filter) { TW.call(this, root, what, filter); this.referenceNode = root; this._start = true; }
  NI.prototype.nextNode = function () {
    if (this._start) { this._start = false; if (test(this, this.root) === 1) return this.root; }
    for (;;) {
      var n = TW.prototype.nextNode.call(this);
      if (!n) return null;
      this.referenceNode = n;
      return n;
    }
  };
  NI.prototype.previousNode = function () {
    var n = TW.prototype.previousNode.call(this);
    if (n) this.referenceNode = n;
    return n;
  };
  NI.prototype.detach = function () {};
  g.NodeIterator = NI;
  // <canvas>: a 2D context that draws nothing (the page itself is drawn by Véu), enough for pages that measure
  // text or take a picture of the canvas; WebGL: null, as on a device without it
  var np = Object.getPrototypeOf(d.createElement('div'));
  // shadow DOM: a fragment kept by the element (Véu does not draw it; pages use it for hidden helpers)
  if (!np.attachShadow) {
    np.attachShadow = function (o) {
      if (this.__shadow) throw new DOMException('Shadow root cannot be created on a host which already hosts a shadow tree.', 'NotSupportedError');
      var r = d.createDocumentFragment();
      r.host = this; r.mode = (o && o.mode) || 'open';
      r.getElementById = function (id) { return this.querySelector('#' + id); };
      this.__shadow = r;
      if (r.mode === 'open') this.shadowRoot = r;
      return r;
    };
  }
  if (!('shadowRoot' in np)) np.shadowRoot = null;
  if (!np.getRootNode) np.getRootNode = function () { var n = this; while (n.parentNode) n = n.parentNode; return n; };
  if (!np.getContext) {
    var ctx2d = function (c) {
      var noop = function () {}, x = { canvas: c, fillStyle: '#000', strokeStyle: '#000', lineWidth: 1, font: '10px sans-serif', textAlign: 'start',
        textBaseline: 'alphabetic', globalAlpha: 1, globalCompositeOperation: 'source-over', lineCap: 'butt', lineJoin: 'miter', shadowBlur: 0, shadowColor: 'rgba(0, 0, 0, 0)',
        imageSmoothingEnabled: true, direction: 'ltr', filter: 'none' };
      ['fillRect', 'strokeRect', 'clearRect', 'beginPath', 'closePath', 'moveTo', 'lineTo', 'arc', 'arcTo', 'rect', 'ellipse', 'quadraticCurveTo', 'bezierCurveTo',
        'fill', 'stroke', 'clip', 'save', 'restore', 'translate', 'rotate', 'scale', 'transform', 'setTransform', 'resetTransform', 'fillText', 'strokeText',
        'drawImage', 'putImageData', 'setLineDash', 'roundRect', 'drawFocusIfNeeded'].forEach(function (k) { x[k] = noop; });
      x.measureText = function (t) { var px = parseFloat(/(\d+(\.\d+)?)px/.exec(x.font) ? /(\d+(\.\d+)?)px/.exec(x.font)[1] : 10); var w = String(t).length * px * 0.55;
        return { width: w, actualBoundingBoxLeft: 0, actualBoundingBoxRight: w, actualBoundingBoxAscent: px * 0.8, actualBoundingBoxDescent: px * 0.2, fontBoundingBoxAscent: px * 0.8, fontBoundingBoxDescent: px * 0.2 }; };
      x.getImageData = function (sx, sy, w, h) { w = Math.max(1, w | 0); h = Math.max(1, h | 0); return { width: w, height: h, data: new Uint8ClampedArray(w * h * 4) }; };
      x.createImageData = function (w, h) { if (typeof w === 'object') { h = w.height; w = w.width; } return { width: w, height: h, data: new Uint8ClampedArray(Math.max(1, w * h * 4)) }; };
      x.getTransform = function () { return { a: 1, b: 0, c: 0, d: 1, e: 0, f: 0 }; };
      x.getLineDash = function () { return []; };
      x.isPointInPath = x.isPointInStroke = function () { return false; };
      var grad = function () { return { addColorStop: noop }; };
      x.createLinearGradient = x.createRadialGradient = x.createConicGradient = grad;
      x.createPattern = function () { return {}; };
      x.getContextAttributes = function () { return { alpha: true }; };
      return x;
    };
    np.getContext = function (type) {
      if (this.tagName !== 'CANVAS') return undefined;
      if (String(type) !== '2d') return null;
      return this.__ctx || (this.__ctx = ctx2d(this));
    };
    np.toDataURL = function () { return 'data:,'; };
    np.toBlob = function (f) { var b = typeof Blob === 'function' ? new Blob([]) : null; setTimeout(function () { f(b); }, 0); };
    np.captureStream = function () { return {}; };
  }
  // element.attributes: live (React 19 empties it with "for (t = el.attributes; t.length;) el.removeAttributeNode(t[0])")
  if (typeof Proxy === 'function') Object.defineProperty(np, 'attributes', { configurable: true, get: function () {
    var el = this;
    if (el.nodeType !== 1) return undefined;
    if (el.__attrmap) return el.__attrmap;
    var now = function () { return el.__attributes || []; };
    var api = {
      item: function (i) { return now()[i] || null; },
      getNamedItem: function (n) { return now().getNamedItem(n); },
      removeNamedItem: function (n) { var a = now().getNamedItem(n); if (!a) throw new DOMException('not found', 'NotFoundError'); el.removeAttribute(a.name); return a; },
      setNamedItem: function (a) { var old = now().getNamedItem(a.name); el.setAttribute(a.name, a.value); return old; },
      [Symbol.iterator]: function () { return now()[Symbol.iterator](); },
      [Symbol.toStringTag]: 'NamedNodeMap'
    };
    return el.__attrmap = new Proxy({}, {
      get: function (t, k) {
        if (k === 'length') return now().length;
        if (Object.prototype.hasOwnProperty.call(api, k)) return api[k];
        if (/^\d+$/.test(k)) return now()[k];
        var l = now();
        for (var i = 0; i < l.length; i++) if (l[i].name === k) return l[i];
        return undefined;
      },
      has: function (t, k) { return k === 'length' || Object.prototype.hasOwnProperty.call(api, k) || (/^\d+$/.test(k) && +k < now().length); },
      ownKeys: function () { return now().map(function (x, i) { return String(i); }); },
      getOwnPropertyDescriptor: function (t, k) { return /^\d+$/.test(k) && +k < now().length ? { value: now()[k], enumerable: true, configurable: true } : undefined; }
    });
  } });
  if (!np.removeAttributeNode) {
    np.getAttributeNode = function (n) { var v = this.getAttribute(n); return v === null ? null : { name: String(n).toLowerCase(), value: v, nodeName: n, specified: true, ownerElement: this }; };
    np.removeAttributeNode = function (a) { this.removeAttribute(a.name); return a; };
    np.setAttributeNode = function (a) { var old = this.getAttributeNode(a.name); this.setAttribute(a.name, a.value); return old; };
  }
  if (!d.createAttribute) Object.getPrototypeOf(d).createAttribute = function (n) { return { name: String(n).toLowerCase(), value: '', nodeName: n, specified: true }; };
  var proto = Object.getPrototypeOf(d);
  proto.createTreeWalker = function (root, what, filter) { return new TW(root, what, filter); };
  proto.createNodeIterator = function (root, what, filter) { return new NI(root, what, filter); };
  if (!d.implementation) {
    // new documents are trees of their own, outside the page (never the page itself: what a library writes
    // there, as DOMPurify does, must not show up or run)
    var impl = {
      hasFeature: function () { return true; },
      createHTMLDocument: function (title) {
        var n = d.__newDocument('html');
        if (title !== undefined) { var t = d.createElement('title'); t.textContent = String(title); n.head.appendChild(t); }
        return n;
      },
      createDocument: function (ns, name) { return d.__newDocument(name ? String(name) : ''); },
      createDocumentType: function (n) { return { name: n, nodeType: 10 }; }
    };
    try { Object.defineProperty(proto, 'implementation', { get: function () { return impl; }, configurable: true }); } catch (e) { d.implementation = impl; }
  }
  // attributes with a namespace (SVG, xlink): the same attributes, by their name
  ['set', 'get', 'has', 'remove'].forEach(function (op) {
    if (!np[op + 'AttributeNS']) np[op + 'AttributeNS'] = function (ns, name, v) {
      var n = String(name);
      if (op === 'set') return this.setAttribute(n, v);
      if (!this.hasAttribute(n)) {  // by the local name: "href" finds xlink:href
        var names = this.getAttributeNames ? this.getAttributeNames() : [];
        for (var i = 0; i < names.length; i++) if (names[i].slice(names[i].indexOf(':') + 1) === n) { n = names[i]; break; }
      }
      return this[op + 'Attribute'](n);
    };
  });
  // CSSOM: <style>.sheet with insertRule (Emotion, styled-components); the rules go into the text of the
  // element, so Véu draws them; document.styleSheets
  var Sheet = function CSSStyleSheet(el) { this.ownerNode = el; this.__base = el.tagName === 'STYLE' ? el.textContent : null; this.cssRules = []; this.disabled = false; };
  Sheet.prototype.__sync = function () {
    if (this.__base === null) return;
    var t = this.__base;
    for (var i = 0; i < this.cssRules.length; i++) t += '\n' + this.cssRules[i].cssText;
    this.ownerNode.textContent = t;
  };
  Sheet.prototype.insertRule = function (rule, i) {
    i = i === undefined ? 0 : i | 0;
    if (i < 0 || i > this.cssRules.length) throw new DOMException('The index is not in the allowed range.', 'IndexSizeError');
    var r = { cssText: String(rule), parentStyleSheet: this };
    this.cssRules.splice(i, 0, r);
    // at the end (what CSS-in-JS libraries do, thousands of times): only the new text is added
    if (i === this.cssRules.length - 1 && this.__base !== null) this.ownerNode.appendChild(d.createTextNode('\n' + r.cssText));
    else this.__sync();
    return i;
  };
  Sheet.prototype.deleteRule = function (i) { this.cssRules.splice(i | 0, 1); this.__sync(); };
  Sheet.prototype.addRule = function (sel, body, i) { return this.insertRule(sel + '{' + body + '}', i === undefined ? this.cssRules.length : i); };
  Sheet.prototype.replaceSync = function (text) { this.cssRules = []; if (this.__base !== null) { this.__base = String(text); this.__sync(); } };
  Object.defineProperty(Sheet.prototype, 'rules', { get: function () { return this.cssRules; } });
  g.CSSStyleSheet = Sheet;
  var isSheet = function (el) { return el.tagName === 'STYLE' || (el.tagName === 'LINK' && /stylesheet/i.test(el.getAttribute('rel') || '')); };
  try {
    Object.defineProperty(np, 'sheet', { configurable: true, get: function () {
      if (!isSheet(this)) return undefined;
      return this.__sheet || (this.__sheet = new Sheet(this));
    } });
    Object.defineProperty(proto, 'styleSheets', { configurable: true, get: function () {
      var r = [], all = this.querySelectorAll('style,link');
      for (var i = 0; i < all.length; i++) if (isSheet(all[i])) r.push(all[i].sheet);
      r.item = function (i) { return r[i] || null; };
      return r;
    } });
  } catch (e) {}
  if (!g.DOMParser) {
    // DOMParser: HTML into a new document (XML types too, read as HTML)
    var DP = function DOMParser() {};
    DP.prototype.parseFromString = function (str, type) {
      var n = d.__newDocument('html'), s = String(str);
      var head = /<head[^>]*>([\s\S]*?)<\/head>/i.exec(s), body = /<body[^>]*>([\s\S]*)<\/body>/i.exec(s);
      if (head) n.head.innerHTML = head[1];
      n.body.innerHTML = body ? body[1] : head ? s.slice(head.index + head[0].length) : s;
      return n;
    };
    g.DOMParser = DP;
  }
  if (!g.XMLSerializer) {
    var XS = function XMLSerializer() {};
    XS.prototype.serializeToString = function (node) { return node.nodeType === 9 ? node.documentElement.outerHTML : node.outerHTML !== undefined ? node.outerHTML : node.textContent; };
    g.XMLSerializer = XS;
  }
  // MutationObserver: the DOM (mutated in dom.cpp) calls __mo_notify while some observer observes; the records go
  // to the callbacks in a microtask, as in the browsers (knockout and Vue schedule their work so)
  (function () {
    var active = [], queued = false, burst = 0, resetting = false;
    var on = g.__mo_on;
    function MutationObserver(cb) {
      if (typeof cb !== "function") throw new TypeError("MutationObserver needs a function");
      this._cb = cb; this._targets = []; this._records = [];
    }
    MutationObserver.prototype.observe = function (target, opts) {
      if (!target || typeof target !== "object") throw new TypeError("observe needs a node");
      var o = {};
      opts = opts || {};
      for (var k in opts) o[k] = opts[k];
      if ((o.attributeFilter || o.attributeOldValue) && o.attributes === undefined) o.attributes = true;
      if (o.characterDataOldValue && o.characterData === undefined) o.characterData = true;
      for (var i = 0; i < this._targets.length; i++) if (this._targets[i].t === target) { this._targets[i].o = o; return; }
      this._targets.push({t: target, o: o});
      if (active.indexOf(this) < 0) active.push(this);
      on(true);
    };
    MutationObserver.prototype.disconnect = function () {
      this._targets = []; this._records = [];
      var i = active.indexOf(this);
      if (i >= 0) active.splice(i, 1);
      if (!active.length) on(false);
    };
    MutationObserver.prototype.takeRecords = function () { return this._records.splice(0, this._records.length); };
    function deliver() {
      queued = false;
      if (++burst > 500) return;  // an observer that changes what it observes, without end
      if (!resetting) { resetting = true; setTimeout(function () { burst = 0; resetting = false; }, 0); }
      var list = active.slice();
      for (var i = 0; i < list.length; i++) {
        var mo = list[i];
        if (!mo._records.length) continue;
        var r = mo.takeRecords();
        try { mo._cb.call(mo, r, mo); } catch (e) { if (g.console) console.error(e && e.message ? e.message : String(e)); }
      }
    }
    Object.defineProperty(g, "__mo_notify", {configurable: true, writable: true, enumerable: false, value: function (type, target, name, added, removed) {
      var any = false;
      for (var i = 0; i < active.length; i++) {
        var mo = active[i];
        for (var j = 0; j < mo._targets.length; j++) {
          var t = mo._targets[j].t, o = mo._targets[j].o;
          if (t !== target && !(o.subtree && t.contains && t.contains(target))) continue;
          if (type === "attributes" && (!o.attributes || (o.attributeFilter && o.attributeFilter.indexOf(name) < 0))) continue;
          if (type === "childList" && !o.childList) continue;
          if (type === "characterData" && !o.characterData) continue;
          mo._records.push({type: type, target: target, attributeName: name, attributeNamespace: null, oldValue: null,
            addedNodes: added ? [added] : [], removedNodes: removed ? [removed] : [], previousSibling: null, nextSibling: null});
          any = true;
          break;
        }
      }
      if (any && !queued) { queued = true; queueMicrotask(deliver); }
    }});
    g.MutationObserver = MutationObserver;
    if (!g.Image) {  // new Image(w, h): an <img> (pictures that preload or check a background)
      g.Image = function Image(w, h) {
        var i = document.createElement("img");
        if (w !== undefined) i.width = w;
        if (h !== undefined) i.height = h;
        return i;
      };
    }
    // postMessage between this page, the page around it (a frame) and its frames: the data goes as JSON (what
    // structuredClone keeps of plain data), the browser checks the target origin
    (function () {
      var post = g.__post, wins = new Map(), up = null;
      function pack(d) {
        try { var t = JSON.stringify({d: d}); return t === undefined ? '{"d":null}' : t; } catch (e) { return '{"d":null}'; }
      }
      function target(t) { if (t && typeof t === "object") t = t.targetOrigin; return t === undefined ? "/" : String(t); }
      function remote(kind, node) {
        var w = {
          postMessage: function (d, t) { post(kind, node, pack(d), target(t)); },
          closed: false, length: 0, opener: null,
          focus: function () {}, blur: function () {}, close: function () {},
          addEventListener: function () {}, removeEventListener: function () {}
        };
        w.self = w.window = w.frames = w;
        return w;
      }
      g.__frame_window = function (node) {
        if (!node || !node.isConnected) return null;
        var w = wins.get(node);
        if (!w) { w = remote(2, node); wins.set(node, w); }
        return w;
      };
      if (g.__in_frame) {
        up = remote(1, null);
        up.parent = up.top = up;
        for (var k of ["parent", "top"]) Object.defineProperty(g, k, {configurable: true, enumerable: true, get: function () { return up; }, set: function () {}});
      }
      g.postMessage = function (d, t) { post(0, null, pack(d), target(t)); };
      Object.defineProperty(g, "__hashchange", {configurable: true, writable: true, enumerable: false, value: function (from, to) {
        setTimeout(function () {
          var ev = new Event("hashchange");
          ev.oldURL = from;
          ev.newURL = to;
          g.dispatchEvent(ev);
        }, 0);
      }});
      // now: no script of this page is running (the message comes from a frame or the page around it, which run
      // apart in the browsers): it is a task of its own, delivered at once; otherwise after the script
      Object.defineProperty(g, "__receive", {configurable: true, writable: true, enumerable: false, value: function (json, origin, from, node, now) {
        function deliver() {
          var data = null;
          try { data = JSON.parse(json).d; } catch (e) {}
          var source = from === 0 ? g : from === 1 ? up : g.__frame_window(node);
          var ev = new MessageEvent("message", {data: data, origin: origin, source: source, ports: [], lastEventId: ""});
          ev.isTrusted = true;
          g.dispatchEvent(ev);
        }
        if (now) deliver();
        else setTimeout(deliver, 0);
      }});
      if (!g.MessageChannel) {  // two ports in the same page: what one posts, the other gets after the script
        var Port = function MessagePort() { this.onmessage = null; this._other = null; this._l = []; this._closed = false; };
        Port.prototype.postMessage = function (d) {
          var o = this._other, t = pack(d);
          if (!o || this._closed) return;
          setTimeout(function () {
            if (o._closed) return;
            var ev = {type: "message", data: JSON.parse(t).d, origin: "", source: null, ports: [], target: o, currentTarget: o};
            if (typeof o.onmessage === "function") o.onmessage(ev);
            o._l.slice().forEach(function (f) { f.call(o, ev); });
          }, 0);
        };
        Port.prototype.addEventListener = function (type, f) { if (type === "message" && typeof f === "function") this._l.push(f); };
        Port.prototype.removeEventListener = function (type, f) { var i = this._l.indexOf(f); if (i >= 0) this._l.splice(i, 1); };
        Port.prototype.start = function () {};
        Port.prototype.close = function () { this._closed = true; };
        g.MessagePort = Port;
        g.MessageChannel = function MessageChannel() {
          this.port1 = new Port(); this.port2 = new Port();
          this.port1._other = this.port2; this.port2._other = this.port1;
        };
      }
    })();
    // what newer pages (and core-js, which Apple and Microsoft bring) look for
    if (!Object.isExtensible) Object.isExtensible = function (o) { return (typeof o === "object" && o !== null || typeof o === "function") && !Object.isFrozen(o); };
    if (!Object.prototype.__defineGetter__) {  // the old ways to make getters and setters
      var hid = function (k, f) { Object.defineProperty(Object.prototype, k, {value: f, writable: true, configurable: true, enumerable: false}); };
      hid("__defineGetter__", function (k, f) { Object.defineProperty(this, k, {get: f, enumerable: true, configurable: true}); });
      hid("__defineSetter__", function (k, f) { Object.defineProperty(this, k, {set: f, enumerable: true, configurable: true}); });
      var look = function (which) {
        return function (k) {
          for (var o = this; o; o = Object.getPrototypeOf(o)) {
            var d = Object.getOwnPropertyDescriptor(o, k);
            if (d) return d[which];
          }
        };
      };
      hid("__lookupGetter__", look("get"));
      hid("__lookupSetter__", look("set"));
    }
    if (!Object.getOwnPropertyDescriptors) Object.getOwnPropertyDescriptors = function (o) {
      var r = {};
      Reflect.ownKeys(Object(o)).forEach(function (k) { var d = Object.getOwnPropertyDescriptor(o, k); if (d) r[k] = d; });
      return r;
    };
    if (!Object.isSealed) Object.isSealed = function (o) { return Object.isFrozen(o); };
    if (!Object.groupBy) Object.groupBy = function (items, f) {
      var r = Object.create(null), i = 0;
      for (var x of items) { var k = f(x, i++); (r[k] || (r[k] = [])).push(x); }
      return r;
    };
    if (!Map.groupBy) Map.groupBy = function (items, f) {
      var r = new Map(), i = 0;
      for (var x of items) { var k = f(x, i++); if (!r.has(k)) r.set(k, []); r.get(k).push(x); }
      return r;
    };
    var AP = Array.prototype;
    var def = function (o, k, v) { if (!o[k]) Object.defineProperty(o, k, {configurable: true, writable: true, enumerable: false, value: v}); };
    def(AP, "toSorted", function (f) { return this.slice().sort(f); });
    def(AP, "toReversed", function () { return this.slice().reverse(); });
    def(AP, "toSpliced", function () { var c = this.slice(); c.splice.apply(c, arguments); return c; });
    def(AP, "with", function (i, v) {
      var c = this.slice(), n = c.length;
      i = Math.trunc(i) || 0;
      if (i < 0) i += n;
      if (i < 0 || i >= n) throw new RangeError("Invalid index");
      c[i] = v;
      return c;
    });
    def(AP, "findLast", function (f, t) { for (var i = this.length - 1; i >= 0; i--) if (f.call(t, this[i], i, this)) return this[i]; return undefined; });
    def(AP, "findLastIndex", function (f, t) { for (var i = this.length - 1; i >= 0; i--) if (f.call(t, this[i], i, this)) return i; return -1; });
    if (!g.WeakRef) {
      g.WeakRef = function WeakRef(o) { if (o === null || typeof o !== "object" && typeof o !== "function") throw new TypeError("WeakRef needs an object"); this._o = o; };
      g.WeakRef.prototype.deref = function () { return this._o; };
    }
    if (!g.FinalizationRegistry) {
      g.FinalizationRegistry = function FinalizationRegistry() {};
      g.FinalizationRegistry.prototype.register = function () {};
      g.FinalizationRegistry.prototype.unregister = function () { return false; };
    }
    // the position of one node to another (DOCUMENT_POSITION_*)
    var NC = {ELEMENT_NODE: 1, ATTRIBUTE_NODE: 2, TEXT_NODE: 3, CDATA_SECTION_NODE: 4, PROCESSING_INSTRUCTION_NODE: 7, COMMENT_NODE: 8, DOCUMENT_NODE: 9,
      DOCUMENT_TYPE_NODE: 10, DOCUMENT_FRAGMENT_NODE: 11, DOCUMENT_POSITION_DISCONNECTED: 1, DOCUMENT_POSITION_PRECEDING: 2,
      DOCUMENT_POSITION_FOLLOWING: 4, DOCUMENT_POSITION_CONTAINS: 8, DOCUMENT_POSITION_CONTAINED_BY: 16, DOCUMENT_POSITION_IMPLEMENTATION_SPECIFIC: 32};
    if (g.Node) for (var nk in NC) { if (g.Node[nk] === undefined) g.Node[nk] = NC[nk]; if (g.Node.prototype[nk] === undefined) def(g.Node.prototype, nk, NC[nk]); }
    if (g.Node && !g.Node.prototype.compareDocumentPosition) def(g.Node.prototype, "compareDocumentPosition", function (other) {
      if (other === this) return 0;
      var up = function (n) { var p = []; for (; n; n = n.parentNode) p.unshift(n); return p; };
      var a = up(this), b = up(other);
      if (a[0] !== b[0]) return 1 | 32 | 4;
      var i = 0;
      while (i < a.length && i < b.length && a[i] === b[i]) i++;
      if (i === a.length) return 16 | 4;  // other is inside this
      if (i === b.length) return 8 | 2;   // this is inside other
      var kids = a[i - 1].childNodes;
      for (var k = 0; k < kids.length; k++) {
        if (kids[k] === a[i]) return 4;
        if (kids[k] === b[i]) return 2;
      }
      return 1 | 32;
    });
    if (!g.FontFace) {  // fonts of the page: Véu draws its own, so they are "loaded" at once
      g.FontFace = function FontFace(family, source) { this.family = family; this.status = "loaded"; this.loaded = Promise.resolve(this); };
      g.FontFace.prototype.load = function () { return Promise.resolve(this); };
    }
    if (!document.fonts) {
      var fonts = new Set();
      document.fonts = {
        add: function (f) { fonts.add(f); return this; }, delete: function (f) { return fonts.delete(f); }, has: function (f) { return fonts.has(f); },
        clear: function () { fonts.clear(); }, check: function () { return true; }, load: function () { return Promise.resolve([]); },
        forEach: function (f, t) { fonts.forEach(f, t); }, get size() { return fonts.size; }, status: "loaded", ready: Promise.resolve(),
        addEventListener: function () {}, removeEventListener: function () {}, onloadingdone: null
      };
      document.fonts.ready = Promise.resolve(document.fonts);
    }
    if (!g.CSS) g.CSS = {
      supports: function () { return false; },
      escape: function (v) { return String(v).replace(/[^a-zA-Z0-9_\u00A0-\uFFFF-]/g, function (c) { return "\\" + c; }); }
    };
    if (!g.customElements) {  // known, but the elements themselves are not built (no shadow drawing in Véu)
      var defined = new Map(), waiting = new Map();
      g.customElements = {
        define: function (name, cls) {
          if (defined.has(name)) throw new DOMException("the name " + name + " is already defined", "NotSupportedError");
          defined.set(name, cls);
          if (waiting.has(name)) { waiting.get(name)(cls); waiting.delete(name); }
        },
        get: function (name) { return defined.get(name); },
        getName: function (cls) { for (var e of defined) if (e[1] === cls) return e[0]; return null; },
        whenDefined: function (name) {
          if (defined.has(name)) return Promise.resolve(defined.get(name));
          return new Promise(function (r) { waiting.set(name, r); });
        },
        upgrade: function () {}
      };
    }
    if (!g.Audio) g.Audio = function Audio(src) { var a = document.createElement("audio"); if (src !== undefined) a.src = src; return a; };
    if (!g.WebKitMutationObserver) g.WebKitMutationObserver = MutationObserver;
  })();
})(this);
)JS";
    try {
        run(dom_extra, "veu:dom");
    } catch (...) {
    }
    // Intl: a small one (English and Portuguese patterns, the Gregorian calendar, the time zone of the device as
    // the Date of the engine has it); enough for sites that format numbers and dates and pick plurals
    static const char *intl_extra = R"JS(
(function (g) {
  if (g.Intl) return;
  var nav = g.navigator, here = (nav && nav.language) || 'en-US';
  function loc(l) { if (Array.isArray(l)) l = l[0]; return l ? String(l) : here; }
  function pt(l) { return /^pt/i.test(l); }
  function group(s, sep) { return s.replace(/\B(?=(\d{3})+(?!\d))/g, sep); }
  function NF(l, o) {
    o = o || {};
    this._l = loc(l); this._o = o;
    var style = o.style || 'decimal';
    this._min = o.minimumFractionDigits !== undefined ? +o.minimumFractionDigits : style === 'currency' ? 2 : 0;
    this._max = o.maximumFractionDigits !== undefined ? Math.max(+o.maximumFractionDigits, this._min) : style === 'currency' ? 2 : style === 'percent' ? Math.max(this._min, 0) : Math.max(this._min, 3);
  }
  NF.prototype.format = function (n) {
    n = Number(n);
    var o = this._o, style = o.style || 'decimal', p = pt(this._l);
    if (!isFinite(n)) return isNaN(n) ? 'NaN' : (n < 0 ? '-' : '') + '∞';
    if (style === 'percent') n *= 100;
    var neg = n < 0; n = Math.abs(n);
    if (o.notation === 'compact') {
      var units = [[1e12, p ? ' tri' : 'T'], [1e9, p ? ' bi' : 'B'], [1e6, p ? ' mi' : 'M'], [1e3, p ? ' mil' : 'K']];
      for (var u = 0; u < units.length; u++)
        if (n >= units[u][0]) { var c = n / units[u][0]; return (neg ? '-' : '') + (c < 10 ? Math.round(c * 10) / 10 : Math.round(c)).toString().replace('.', p ? ',' : '.') + units[u][1]; }
    }
    var s = n.toFixed(this._max);
    if (s.indexOf('.') >= 0) { s = s.replace(/0+$/, ''); var d = s.split('.')[1] || ''; while (d.length < this._min) { s += '0'; d += '0'; } if (s.charAt(s.length - 1) === '.') s = s.slice(0, -1); }
    var parts = s.split('.'), ip = o.useGrouping === false ? parts[0] : group(parts[0], p ? '.' : ',');
    s = ip + (parts[1] ? (p ? ',' : '.') + parts[1] : '');
    if (style === 'percent') s += '%';
    if (style === 'currency') {
      var cur = String(o.currency || 'USD').toUpperCase(), sym = { USD: '$', BRL: 'R$', EUR: '€', GBP: '£', JPY: '¥' }[cur] || cur;
      s = p ? sym + '\u00a0' + s : sym + s;
    }
    if (style === 'unit' && o.unit) s += ' ' + o.unit;
    return (neg ? '-' : '') + s;
  };
  NF.prototype.formatToParts = function (n) { return [{ type: 'literal', value: this.format(n) }]; };
  NF.prototype.resolvedOptions = function () {
    return { locale: this._l, numberingSystem: 'latn', style: this._o.style || 'decimal', currency: this._o.currency, minimumFractionDigits: this._min, maximumFractionDigits: this._max, useGrouping: this._o.useGrouping !== false };
  };
  var months = { en: ['January', 'February', 'March', 'April', 'May', 'June', 'July', 'August', 'September', 'October', 'November', 'December'],
    pt: ['janeiro', 'fevereiro', 'março', 'abril', 'maio', 'junho', 'julho', 'agosto', 'setembro', 'outubro', 'novembro', 'dezembro'] };
  var days = { en: ['Sunday', 'Monday', 'Tuesday', 'Wednesday', 'Thursday', 'Friday', 'Saturday'],
    pt: ['domingo', 'segunda-feira', 'terça-feira', 'quarta-feira', 'quinta-feira', 'sexta-feira', 'sábado'] };
  function two(n) { return (n < 10 ? '0' : '') + n; }
  function DTF(l, o) {
    o = o || {};
    this._l = loc(l);
    var any = o.year || o.month || o.day || o.weekday || o.hour || o.minute || o.second || o.dateStyle || o.timeStyle;
    this._o = any ? o : { year: 'numeric', month: 'numeric', day: 'numeric' };
  }
  DTF.prototype.formatToParts = function (d) {
    d = d === undefined ? new Date() : new Date(typeof d === 'number' ? d : +d);
    var o = this._o, p = pt(this._l), lang = p ? 'pt' : 'en', out = [];
    if (o.dateStyle) { o = { year: 'numeric', month: o.dateStyle === 'short' ? 'numeric' : o.dateStyle === 'medium' ? 'short' : 'long', day: 'numeric', weekday: o.dateStyle === 'full' ? 'long' : undefined, hour: o.timeStyle ? 'numeric' : undefined, minute: o.timeStyle ? '2-digit' : undefined }; }
    else if (o.timeStyle) o = { hour: 'numeric', minute: '2-digit', second: o.timeStyle === 'short' ? undefined : '2-digit' };
    function add(t, v) { if (out.length) out.push({ type: 'literal', value: t === 'time' ? ', ' : t === 'sep' ? '/' : ' ' }); }
    var M = d.getMonth(), D = d.getDate(), Y = d.getFullYear(), date = [];
    if (o.weekday) date.push({ type: 'weekday', value: o.weekday === 'long' ? days[lang][d.getDay()] : days[lang][d.getDay()].slice(0, 3) });
    var textMonth = o.month === 'long' || o.month === 'short';
    var mv = textMonth ? (o.month === 'long' ? months[lang][M] : months[lang][M].slice(0, 3)) : o.month === '2-digit' ? two(M + 1) : String(M + 1);
    var dv = o.day === '2-digit' ? two(D) : String(D), yv = o.year === '2-digit' ? two(Y % 100) : String(Y);
    var seq = p ? [['day', dv, o.day], ['month', mv, o.month], ['year', yv, o.year]] : [['month', mv, o.month], ['day', dv, o.day], ['year', yv, o.year]];
    var sep = textMonth ? (p ? ' de ' : ' ') : '/';
    for (var i = 0; i < seq.length; i++) if (seq[i][2]) {
      if (date.length && date[date.length - 1].type !== 'literal') date.push({ type: 'literal', value: date.length === 1 && o.weekday ? ', ' : (!p && textMonth && seq[i][0] === 'year') ? ', ' : sep });
      date.push({ type: seq[i][0], value: seq[i][1] });
    }
    out = date;
    if (o.hour || o.minute) {
      if (out.length) out.push({ type: 'literal', value: p ? ' ' : ', ' });
      var h = d.getHours(), h12 = o.hour12 !== undefined ? o.hour12 : !p;
      if (o.hour) out.push({ type: 'hour', value: h12 ? String(h % 12 || 12) : (o.hour === '2-digit' || p ? two(h) : String(h)) });
      if (o.minute) { if (o.hour) out.push({ type: 'literal', value: ':' }); out.push({ type: 'minute', value: two(d.getMinutes()) }); }
      if (o.second) { out.push({ type: 'literal', value: ':' }); out.push({ type: 'second', value: two(d.getSeconds()) }); }
      if (o.hour && h12) { out.push({ type: 'literal', value: ' ' }); out.push({ type: 'dayPeriod', value: h < 12 ? 'AM' : 'PM' }); }
    }
    return out;
  };
  DTF.prototype.format = function (d) { return this.formatToParts(d).map(function (x) { return x.value; }).join(''); };
  DTF.prototype.formatRange = function (a, b) { return this.format(a) + ' – ' + this.format(b); };
  DTF.prototype.resolvedOptions = function () {
    var tz = 'UTC';
    try { var off = -new Date().getTimezoneOffset() / 60; if (off === -3) tz = 'America/Sao_Paulo'; } catch (e) {}
    return { locale: this._l, calendar: 'gregory', numberingSystem: 'latn', timeZone: tz, hour12: !pt(this._l) };
  };
  function Col(l, o) { this._l = loc(l); this._o = o || {}; var self = this; this.compare = function (a, b) {
    a = String(a); b = String(b);
    if (self._o.sensitivity === 'base' || self._o.sensitivity === 'accent') { a = a.toLowerCase(); b = b.toLowerCase(); }
    if (self._o.numeric) { var na = parseFloat(a), nb = parseFloat(b); if (!isNaN(na) && !isNaN(nb) && na !== nb) return na < nb ? -1 : 1; }
    return a.localeCompare(b);
  }; }
  Col.prototype.resolvedOptions = function () { return { locale: this._l, usage: 'sort', sensitivity: this._o.sensitivity || 'variant' }; };
  function PR(l, o) { this._l = loc(l); this._o = o || {}; }
  PR.prototype.select = function (n) {
    n = Number(n);
    if (this._o.type === 'ordinal') { var t = n % 10, h = n % 100; return t === 1 && h !== 11 ? 'one' : t === 2 && h !== 12 ? 'two' : t === 3 && h !== 13 ? 'few' : 'other'; }
    return pt(this._l) ? (n >= 0 && n < 2 ? 'one' : 'other') : (n === 1 ? 'one' : 'other');
  };
  PR.prototype.resolvedOptions = function () { return { locale: this._l, type: this._o.type || 'cardinal', pluralCategories: ['one', 'other'] }; };
  function RTF(l, o) { this._l = loc(l); this._o = o || {}; }
  RTF.prototype.format = function (v, unit) {
    v = Number(v); unit = String(unit).replace(/s$/, '');
    var p = pt(this._l), a = Math.abs(v);
    var names = p ? { second: 'segundo', minute: 'minuto', hour: 'hora', day: 'dia', week: 'semana', month: 'mês', quarter: 'trimestre', year: 'ano' } : null;
    var w = p ? names[unit] || unit : unit;
    if (a !== 1) w = p ? (w === 'mês' ? 'meses' : w + 's') : w + 's';
    if (this._o.numeric === 'auto' && a <= 1 && unit === 'day') return v === 0 ? (p ? 'hoje' : 'today') : v > 0 ? (p ? 'amanhã' : 'tomorrow') : (p ? 'ontem' : 'yesterday');
    return v < 0 || Object.is(v, -0) ? (p ? 'há ' + a + ' ' + w : a + ' ' + w + ' ago') : (p ? 'em ' + a + ' ' + w : 'in ' + a + ' ' + w);
  };
  function LF(l, o) { this._l = loc(l); this._o = o || {}; }
  LF.prototype.format = function (list) {
    var a = Array.prototype.slice.call(list), p = pt(this._l), and = this._o.type === 'disjunction' ? (p ? ' ou ' : ' or ') : (p ? ' e ' : ' and ');
    if (a.length < 2) return a.join('');
    return a.slice(0, -1).join(', ') + (a.length > 2 && !p ? ',' : '') + and + a[a.length - 1];
  };
  function Loc(tag, o) {
    tag = String(tag); var m = /^([a-zA-Z]{2,3})(?:[-_]([a-zA-Z]{4}))?(?:[-_]([a-zA-Z]{2}|\d{3}))?/.exec(tag) || [tag, tag];
    this.language = m[1].toLowerCase(); this.script = m[2]; this.region = m[3] && m[3].toUpperCase();
    if (o && o.region) this.region = o.region;
    this.baseName = this.language + (this.script ? '-' + this.script : '') + (this.region ? '-' + this.region : '');
  }
  Loc.prototype.toString = function () { return this.baseName; };
  Loc.prototype.maximize = Loc.prototype.minimize = function () { return this; };
  function DN(l, o) { this._l = loc(l); this._o = o || {}; }
  DN.prototype.of = function (c) { return String(c); };
  function Seg(l, o) { this._l = loc(l); this._o = o || {}; }
  Seg.prototype.segment = function (s) {
    s = String(s); var out = [], by = this._o.granularity;
    var parts = by === 'word' ? s.split(/(\s+)/) : by === 'sentence' ? s.split(/(?<=[.!?])\s+/) : Array.from(s), i = 0;
    parts.forEach(function (p) { if (p === '') return; out.push({ segment: p, index: i, input: s, isWordLike: by === 'word' ? /\S/.test(p) : undefined }); i += p.length; });
    return out;
  };
  var all = [NF, DTF, Col, PR, RTF, LF, DN, Seg];
  all.forEach(function (C) { C.supportedLocalesOf = function (l) { return l === undefined ? [] : Array.isArray(l) ? l.slice() : [String(l)]; }; });
  function wrap(C) { var W = function (l, o) { return new C(l, o); }; W.prototype = C.prototype; W.supportedLocalesOf = C.supportedLocalesOf; return W; }
  g.Intl = {
    NumberFormat: wrap(NF), DateTimeFormat: wrap(DTF), Collator: wrap(Col), PluralRules: PR, RelativeTimeFormat: RTF,
    ListFormat: LF, Locale: Loc, DisplayNames: DN, Segmenter: Seg,
    getCanonicalLocales: function (l) { return l === undefined ? [] : (Array.isArray(l) ? l : [l]).map(function (x) { return new Loc(x).baseName; }); },
    supportedValuesOf: function () { return []; }
  };
})(this);
)JS";
    try {
        run(intl_extra, "veu:intl");
    } catch (...) {
    }
    // streams (Next.js reads the data of its pages through a ReadableStream), AbortController, structuredClone
    static const char *streams_extra = R"JS(
(function (g) {
  var P = g.Promise;
  if (!g.ReadableStream) {
    var RS = function ReadableStream(src, strategy) {
      var self = this;
      this._q = []; this._waiting = []; this._done = false; this._err = undefined; this.locked = false; this._src = src || {};
      var c = this._controller = {
        desiredSize: 1,
        enqueue: function (v) {
          if (self._done) return;
          if (self._waiting.length) self._waiting.shift().ok({ value: v, done: false });
          else self._q.push(v);
        },
        close: function () {
          if (self._done) return;
          self._done = true;
          while (self._waiting.length) self._waiting.shift().ok({ value: undefined, done: true });
        },
        error: function (e) {
          self._err = e === undefined ? new Error('stream errored') : e; self._done = true;
          while (self._waiting.length) self._waiting.shift().no(self._err);
        }
      };
      try { if (this._src.start) { var r = this._src.start(c); if (r && r.then) r.then(null, c.error); } } catch (e) { c.error(e); }
    };
    RS.prototype._read = function () {
      var self = this;
      if (this._q.length) return P.resolve({ value: this._q.shift(), done: false });
      if (this._err !== undefined) return P.reject(this._err);
      if (this._done) return P.resolve({ value: undefined, done: true });
      var p = new P(function (ok, no) { self._waiting.push({ ok: ok, no: no }); });
      if (this._src.pull) { try { var r = this._src.pull(this._controller); if (r && r.then) r.then(null, this._controller.error); } catch (e) { this._controller.error(e); } }
      return p;
    };
    RS.prototype.getReader = function () {
      var s = this;
      if (s.locked) throw new TypeError('ReadableStream is locked');
      s.locked = true;
      var closed = new P(function (ok) { s._closed = ok; });
      return {
        closed: closed,
        read: function () { return s._read().then(function (r) { if (r.done && s._closed) s._closed(); return r; }); },
        releaseLock: function () { s.locked = false; },
        cancel: function (why) { return s.cancel(why); }
      };
    };
    RS.prototype.cancel = function (why) {
      this._q = []; this._controller.close();
      if (this._src.cancel) try { this._src.cancel(why); } catch (e) {}
      return P.resolve();
    };
    RS.prototype.pipeTo = function (dest) {
      var r = this.getReader(), w = dest.getWriter();
      return (function step() {
        return r.read().then(function (x) { if (x.done) return w.close(); return P.resolve(w.write(x.value)).then(step); });
      })();
    };
    RS.prototype.pipeThrough = function (t) { this.pipeTo(t.writable); return t.readable; };
    RS.prototype.tee = function () {
      var r = this.getReader(), a, b;
      var A = new RS({ start: function (c) { a = c; } }), B = new RS({ start: function (c) { b = c; } });
      (function step() { r.read().then(function (x) { if (x.done) { a.close(); b.close(); return; } a.enqueue(x.value); b.enqueue(x.value); step(); }, function (e) { a.error(e); b.error(e); }); })();
      return [A, B];
    };
    RS.prototype.values = RS.prototype[Symbol.asyncIterator] = function () {
      var r = this.getReader();
      return { next: function () { return r.read(); }, 'return': function () { r.releaseLock(); return P.resolve({ done: true }); }, [Symbol.asyncIterator]: function () { return this; } };
    };
    RS.from = function (it) { var items = Array.from(it); return new RS({ start: function (c) { items.forEach(function (x) { c.enqueue(x); }); c.close(); } }); };
    g.ReadableStream = RS;
    var WS = function WritableStream(sink) {
      this._sink = sink || {}; this.locked = false;
      if (this._sink.start) try { this._sink.start({ error: function () {} }); } catch (e) {}
    };
    WS.prototype.getWriter = function () {
      var s = this; s.locked = true;
      return {
        ready: P.resolve(), closed: new P(function () {}), desiredSize: 1,
        write: function (v) { return P.resolve(s._sink.write ? s._sink.write(v, { error: function () {} }) : undefined); },
        close: function () { return P.resolve(s._sink.close ? s._sink.close() : undefined); },
        abort: function (e) { return P.resolve(s._sink.abort ? s._sink.abort(e) : undefined); },
        releaseLock: function () { s.locked = false; }
      };
    };
    WS.prototype.abort = function (e) { return P.resolve(this._sink.abort ? this._sink.abort(e) : undefined); };
    WS.prototype.close = function () { return P.resolve(this._sink.close ? this._sink.close() : undefined); };
    g.WritableStream = WS;
    var TS = function TransformStream(t) {
      t = t || {}; var out;
      this.readable = new RS({ start: function (c) { out = c; } });
      var tc = { enqueue: function (v) { out.enqueue(v); }, error: function (e) { out.error(e); }, terminate: function () { out.close(); }, desiredSize: 1 };
      if (t.start) t.start(tc);
      this.writable = new WS({
        write: function (chunk) { return t.transform ? t.transform(chunk, tc) : tc.enqueue(chunk); },
        close: function () { var r = t.flush ? t.flush(tc) : undefined; return P.resolve(r).then(function () { out.close(); }); },
        abort: function (e) { out.error(e); }
      });
    };
    g.TransformStream = TS;
    if (!g.TextDecoderStream && g.TextDecoder) g.TextDecoderStream = function (l) { var d = new TextDecoder(l); return new TS({ transform: function (c, k) { k.enqueue(d.decode(c, { stream: true })); } }); };
    if (!g.TextEncoderStream && g.TextEncoder) g.TextEncoderStream = function () { var e = new TextEncoder(); return new TS({ transform: function (c, k) { k.enqueue(e.encode(c)); } }); };
    g.ByteLengthQueuingStrategy = g.CountQueuingStrategy = function (o) { this.highWaterMark = o && o.highWaterMark; this.size = function () { return 1; }; };
  }
  if (!g.AbortController) {
    var Sig = function AbortSignal() { this.aborted = false; this.reason = undefined; this.onabort = null; this._l = []; };
    Sig.prototype.addEventListener = function (t, f) { if (t === 'abort' && f) this._l.push(f); };
    Sig.prototype.removeEventListener = function (t, f) { this._l = this._l.filter(function (x) { return x !== f; }); };
    Sig.prototype.throwIfAborted = function () { if (this.aborted) throw this.reason; };
    Sig.prototype._fire = function (why) {
      if (this.aborted) return;
      this.aborted = true; this.reason = why === undefined ? new DOMException('signal is aborted without reason', 'AbortError') : why;
      var ev = { type: 'abort', target: this };
      if (typeof this.onabort === 'function') try { this.onabort(ev); } catch (e) {}
      this._l.slice().forEach(function (f) { try { typeof f === 'function' ? f(ev) : f.handleEvent(ev); } catch (e) {} });
    };
    Sig.abort = function (why) { var s = new Sig(); s._fire(why); return s; };
    Sig.timeout = function (ms) { var s = new Sig(); setTimeout(function () { s._fire(new DOMException('signal timed out', 'TimeoutError')); }, ms); return s; };
    Sig.any = function (list) { var s = new Sig(); Array.from(list).forEach(function (x) { if (x.aborted) s._fire(x.reason); else x.addEventListener('abort', function () { s._fire(x.reason); }); }); return s; };
    g.AbortSignal = Sig;
    g.AbortController = function AbortController() { this.signal = new Sig(); };
    g.AbortController.prototype.abort = function (why) { this.signal._fire(why); };
  }
  if (!g.structuredClone) g.structuredClone = function clone(v, seen) {
    if (v === null || typeof v !== 'object') return v;
    seen = seen || new Map();
    if (seen.has(v)) return seen.get(v);
    var out;
    if (v instanceof Date) return new Date(v.getTime());
    if (v instanceof RegExp) return new RegExp(v.source, v.flags);
    if (v instanceof Map) { out = new Map(); seen.set(v, out); v.forEach(function (x, k) { out.set(clone(k, seen), clone(x, seen)); }); return out; }
    if (v instanceof Set) { out = new Set(); seen.set(v, out); v.forEach(function (x) { out.add(clone(x, seen)); }); return out; }
    if (ArrayBuffer.isView && ArrayBuffer.isView(v)) return v.slice();
    out = Array.isArray(v) ? [] : {};
    seen.set(v, out);
    Object.keys(v).forEach(function (k) { if (typeof v[k] !== 'function') out[k] = clone(v[k], seen); });
    return out;
  };
})(this);
)JS";
    try {
        run(streams_extra, "veu:streams");
    } catch (...) {
    }
    // what the JavaScript of the engine put on the built-in prototypes is built in too
    for (Obj *p : {object_proto, function_proto, array_proto, string_proto, number_proto, boolean_proto, error_proto, regexp_proto, date_proto,
                   map_proto, set_proto, list_iter_proto, symbol_proto, generator_proto})
        if (p)
            for (auto &kv : p->props)
                if (kv.second.obj() && (kv.second.o->kind == Kind::Function || kv.second.o->kind == Kind::Accessor)) kv.second.o->prelude = true;
}

Engine::~Engine() {
    for (Coro *c : coros) {  // stopped forever: their frames are just dropped
        for (Env *e : c->envs) delete e;
        free(c->stack);
        delete c;
    }
    for (Obj *o : objs) delete o;
    for (Env *e : envs) delete e;
}

// the stack of this thread (pthread_getattr_np: glibc and bionic): scripts may use all of it but a margin for the
// C++ under them (the error itself, the browser). Sites recurse deep (webpack, React): ~10000 calls in browsers.
long stack_room(const char *here) {
    static thread_local const char *low = nullptr;
    if (!low) {
        pthread_attr_t a;
        void *addr = nullptr;
        size_t size = 0;
        if (pthread_getattr_np(pthread_self(), &a) == 0) {
            pthread_attr_getstack(&a, &addr, &size);
            pthread_attr_destroy(&a);
        }
        low = addr ? (const char *)addr : here - 1024 * 1024;
    }
    long left = (long)(here - low) - 256 * 1024;
    return std::max(256L * 1024, std::min(left, 64L * 1024 * 1024));
}

long Engine::now() const { return (long)(wall_ms() - started_ms); }

static thread_local std::vector<std::string> names;  // js_report: the functions of the last calls

void Engine::step(long n) {
    steps += n;
    if (steps - slow_at >= 2000000 && page.slow) {  // the browser shows it is working, and may stop it
        slow_at = steps;
        if (!page.slow()) throw Abort{"stopped"};
    }
    if (steps > limits.steps) {
        std::string last;
        if (trace_caught > 0)
            for (auto &x : names) last += x + " ";
        throw Abort{trace_caught > 0 ? "steps [" + last + "] @" + std::to_string(last_stmt_pos) : "steps"};
    }
    static thread_local bool building = false;  // the error itself is made with a little more stack
    char here;
    if (!building && stack_base && (stack_base - &here > stack_limit || &here - stack_base > stack_limit)) {
        building = true;
        Value e;
        try {
            std::string last;
            if (trace_caught > 0)
                for (auto &x : names) last += x + " ";
            e = make_error("RangeError", "Maximum call stack size exceeded" + (last.empty() ? std::string() : " [" + last + "]"));
        } catch (...) {
            building = false;
            throw;
        }
        building = false;
        throw Thrown{e};
    }
}

void Engine::account(size_t bytes) {
    memory += bytes;
    if (memory > limits.memory) throw Abort{"memory"};
}

void Engine::reset_counters() {
    steps = 0;
    slow_at = 0;
}

Obj *Engine::make(Kind k, Obj *proto) {
    Obj *o = new Obj();
    o->kind = k;
    o->proto = proto ? proto : (k == Kind::Accessor ? nullptr : object_proto);
    objs.push_back(o);
    account(160);
    return o;
}

Env *Engine::new_env(Env *parent) {
    Env *e = new Env();
    e->parent = parent;
    env_list->push_back(e);
    account(96);
    return e;
}

Obj *Engine::make_array(const std::vector<Value> &items) {
    Obj *a = make(Kind::Array, array_proto);
    a->arr = items;
    account(items.size() * 24);
    return a;
}

Obj *Engine::make_function(const std::string &name, Native f, int length) {
    Obj *o = make(Kind::Function, function_proto);
    o->x().native = std::move(f);
    o->name = name;
    o->num = length;
    return o;
}

Value Engine::make_error(const std::string &type, const std::string &message) {
    Value ctor = global ? get(Value(global), type) : Value();
    Obj *proto = error_proto;
    if (ctor.obj()) {
        Value p = get(ctor, "prototype");
        if (p.obj()) proto = p.o;
    }
    Obj *e = make(Kind::Error, proto);
    define(e, "message", Value(message));
    // a stack of one line: libraries read it (React prints the components from it, others trim and split it)
    define(e, "stack", Value((message.empty() ? type : type + ": " + message) + "\n    at <anonymous>"));
    e->name = type;
    return Value(e);
}

void Engine::throw_error(const std::string &type, const std::string &message) { throw Thrown{make_error(type, message)}; }

bool Engine::callable(const Value &v) const { return v.obj() && v.o->kind == Kind::Function; }

bool Engine::truthy(const Value &v) const {
    switch (v.t) {
        case Value::Undef:
        case Value::Null: return false;
        case Value::Bool: return v.b;
        case Value::Num: return v.n != 0 && !std::isnan(v.n);
        case Value::Str: return !v.str().empty();
        case Value::Object: return true;
    }
    return false;
}

std::string Engine::type_of(const Value &v) const {
    switch (v.t) {
        case Value::Undef: return "undefined";
        case Value::Null: return "object";
        case Value::Bool: return "boolean";
        case Value::Num: return "number";
        case Value::Str: return is_symbol(v) ? "symbol" : "string";
        case Value::Object: return v.o->kind == Kind::Function ? "function" : "object";
    }
    return "undefined";
}

Value Engine::to_primitive(const Value &v, bool prefer_string) {
    if (!v.obj()) return v;
    Obj *o = v.o;
    if (o->kind == Kind::Date && !prefer_string) return Value(o->num);
    const char *order[2] = {prefer_string ? "toString" : "valueOf", prefer_string ? "valueOf" : "toString"};
    for (auto name : order) {
        Value f = get(v, name);
        if (callable(f)) {
            Value r = call(f, v, {});
            if (!r.obj()) return r;
        }
    }
    throw_error("TypeError", "cannot convert object to primitive value");
}

std::string Engine::to_string(const Value &v) {
    switch (v.t) {
        case Value::Undef: return "undefined";
        case Value::Null: return "null";
        case Value::Bool: return v.b ? "true" : "false";
        case Value::Num: return num_str(v.n);
        case Value::Str: return v.str();
        case Value::Object: return to_string(to_primitive(v, true));
    }
    return "";
}

double Engine::to_number(const Value &v) {
    switch (v.t) {
        case Value::Undef: return NAN;
        case Value::Null: return 0;
        case Value::Bool: return v.b ? 1 : 0;
        case Value::Num: return v.n;
        case Value::Str: {
            std::string s = trim(v.str());
            if (s.empty()) return 0;
            if (s == "Infinity" || s == "+Infinity") return INFINITY;
            if (s == "-Infinity") return -INFINITY;
            if (s.size() > 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
                char *end;
                double d = (double)strtoull(s.c_str() + 2, &end, 16);
                return *end ? NAN : d;
            }
            if (s.size() > 2 && s[0] == '0' && (s[1] == 'b' || s[1] == 'B')) {
                char *end;
                double d = (double)strtoull(s.c_str() + 2, &end, 2);
                return *end ? NAN : d;
            }
            for (char c : s)
                if (!(isdigit((unsigned char)c) || c == '.' || c == 'e' || c == 'E' || c == '+' || c == '-')) return NAN;
            char *end;
            double d = strtod(s.c_str(), &end);
            return *end ? NAN : d;
        }
        case Value::Object: return to_number(to_primitive(v));
    }
    return NAN;
}

Obj *Engine::to_object(const Value &v) {
    if (v.obj()) return v.o;
    if (v.nullish()) throw_error("TypeError", "cannot convert " + to_string(v) + " to object");
    Obj *o = make(Kind::Plain, is_symbol(v) && symbol_proto ? symbol_proto : v.t == Value::Str ? string_proto : v.t == Value::Num ? number_proto : boolean_proto);
    define(o, "__value", v);
    return o;
}

bool Engine::strict_equal(const Value &a, const Value &b) const {
    if (a.t != b.t) return false;
    switch (a.t) {
        case Value::Undef:
        case Value::Null: return true;
        case Value::Bool: return a.b == b.b;
        case Value::Num: return a.n == b.n;
        case Value::Str: return a.str() == b.str();
        case Value::Object: return a.o == b.o;
    }
    return false;
}

bool Engine::loose_equal(const Value &a, const Value &b) {
    if (a.t == b.t) return strict_equal(a, b);
    if (a.nullish() && b.nullish()) return true;
    if (a.nullish() || b.nullish()) return false;
    if (a.t == Value::Num && b.t == Value::Str) return a.n == to_number(b);
    if (a.t == Value::Str && b.t == Value::Num) return to_number(a) == b.n;
    if (a.t == Value::Bool) return loose_equal(Value(a.b ? 1.0 : 0.0), b);
    if (b.t == Value::Bool) return loose_equal(a, Value(b.b ? 1.0 : 0.0));
    if (a.obj() && !b.obj()) return loose_equal(to_primitive(a), b);
    if (b.obj() && !a.obj()) return loose_equal(a, to_primitive(b));
    return false;
}

bool index_key(const std::string &k, size_t &i) {
    if (k.empty() || k.size() > 10) return false;
    for (char c : k)
        if (!isdigit((unsigned char)c)) return false;
    if (k.size() > 1 && k[0] == '0') return false;
    i = (size_t)strtoul(k.c_str(), nullptr, 10);
    return true;
}

// bytes: ArrayBuffer, typed arrays and DataView (js/binary.cpp)
bool binary_get(Engine &E, Obj *o, const std::string &key, Value &out);
bool binary_set(Engine &E, Obj *o, const std::string &key, const Value &v);

// the DOM bindings (js/dom.cpp)
bool dom_get(Engine &E, Obj *o, const std::string &key, Value &out);
bool dom_set(Engine &E, Obj *o, const std::string &key, const Value &v);

std::string symbol_description(const std::string &s) {
    if (s.compare(0, 10, SYM_MARK "symbol:") == 0) {
        size_t end = s.rfind(':');
        return end > 10 ? s.substr(10, end - 10) : std::string();
    }
    if (s.compare(0, 14, SYM_MARK "symbol.for:") == 0) return s.substr(14);
    return "Symbol." + s.substr(3);
}

Value Engine::get(const Value &v, const std::string &key) {
    step();
    if (is_symbol(v) && symbol_proto) {  // a symbol: its description and the methods of Symbol.prototype
        if (key == "description") return Value(symbol_description(v.str()));
        return get(Value(symbol_proto), key);
    }
    if (v.t == Value::Str) {
        const std::string &s = v.str();
        if (key == "length") {
            size_t n = 0;
            for (size_t i = 0; i < s.size();) {
                if ((unsigned char)s[i] < 0x80) {  // ASCII right here: most text, and loops ask this every time
                    i++, n++;
                    continue;
                }
                uint32_t cp = next_utf8(s, i);
                n += cp >= 0x10000 ? 2 : 1;
            }
            return Value((double)n);
        }
        size_t idx;
        if (index_key(key, idx)) {
            size_t i = 0, n = 0;
            while (i < s.size()) {
                size_t a = i;
                if ((unsigned char)s[i] < 0x80) i++;
                else next_utf8(s, i);
                if (n++ == idx) return Value(s.substr(a, i - a));
            }
            return Value();
        }
        return get(Value(string_proto), key);
    }
    if (v.t == Value::Num) return get(Value(number_proto), key);
    if (v.t == Value::Bool) return get(Value(boolean_proto), key);
    if (!v.obj()) return Value();
    Obj *o = v.o;
    if (o->handler) {  // Proxy
        Value trap = get(Value(o->handler), "get");
        if (callable(trap)) return call(trap, Value(o->handler), {Value(o->target), Value(key), v});
        return get(Value(o->target), key);
    }
    if (o->kind == Kind::Array || o->kind == Kind::Arguments) {
        if (key == "length") return Value((double)o->arr.size());
        size_t idx;
        if (index_key(key, idx)) return idx < o->arr.size() && !o->arr[idx].is_hole() ? o->arr[idx] : Value();
    }
    if (o->kind == Kind::Typed || o->kind == Kind::Buffer || o->kind == Kind::DataView) {
        Value out;
        if (binary_get(*this, o, key, out)) return out;
    }
    if (o->kind == Kind::Function) {
        if (key == "name" && !o->props.count("name")) return Value(o->name);
        if (key == "length" && !o->props.count("length")) return Value(o->num);
    }
    if ((o->kind == Kind::Map || o->kind == Kind::Set) && key == "size") return Value((double)(o->kind == Kind::Map ? o->arr.size() / 2 : o->arr.size()));
    if (o->kind == Kind::Dom) {
        Value out;
        if (dom_get(*this, o, key, out)) return out;
    }
    if (o->kind == Kind::Error && key == "name" && !o->props.count("name")) {
    }
    for (Obj *p = o; p; p = p->proto) {
        auto it = p->props.find(key);
        if (it != p->props.end()) {
            if (it->second.obj() && it->second.o->kind == Kind::Accessor) {
                Obj *g = it->second.o->xr().getter;
                return g ? call(Value(g), v, {}) : Value();
            }
            return it->second;
        }
        if (p->kind == Kind::Dom && p != o) {
            Value out;
            if (dom_get(*this, p, key, out)) return out;
        }
    }
    return Value();
}

void Engine::define(Obj *o, const std::string &key, const Value &v) {
    auto it = o->props.find(key);
    if (it == o->props.end()) {
        o->order.push_back(key);
        account(key.size() + 48);
    }
    o->props[key] = v;
}

void Engine::set(const Value &v, const std::string &key, const Value &val) {
    step();
    if (!v.obj()) return;  // properties of primitives are dropped
    Obj *o = v.o;
    if (o->handler) {  // Proxy
        Value trap = get(Value(o->handler), "set");
        if (callable(trap)) call(trap, Value(o->handler), {Value(o->target), Value(key), val, v});
        else set(Value(o->target), key, val);
        return;
    }
    if (o->frozen) return;
    if (o->kind == Kind::Array || o->kind == Kind::Arguments) {
        size_t idx;
        if (index_key(key, idx)) {
            if (idx > 10000000) throw_error("RangeError", "array too large");
            if (idx >= o->arr.size()) {
                account((idx + 1 - o->arr.size()) * 24);
                o->arr.resize(idx + 1, Value::hole());
            }
            o->arr[idx] = val;
            if (val.t == Value::Undef) o->arr[idx].b = false;  // a value, not a hole
            return;
        }
        if (key == "length") {
            double n = to_number(val);
            if (n < 0 || n > 10000000 || std::floor(n) != n) throw_error("RangeError", "invalid array length");
            o->arr.resize((size_t)n, Value::hole());
            return;
        }
    }
    if (o->kind == Kind::Typed && binary_set(*this, o, key, val)) return;
    if (o->kind == Kind::Dom && dom_set(*this, o, key, val)) return;
    // setters along the prototype chain
    for (Obj *p = o; p; p = p->proto) {
        auto it = p->props.find(key);
        if (it != p->props.end()) {
            if (it->second.obj() && it->second.o->kind == Kind::Accessor) {
                Obj *s = it->second.o->xr().setter;
                if (s) call(Value(s), v, {val});
                return;
            }
            if (p == o) {
                it->second = val;
                return;
            }
            break;
        }
        if (p != o && p->kind == Kind::Dom && dom_set(*this, p, key, val)) return;
    }
    define(o, key, val);
    if (o == global && page.changed && false) page.changed();
}

bool Engine::has(const Value &v, const std::string &key) {
    if (!v.obj()) return false;
    Obj *o = v.o;
    if (o->handler) {  // Proxy
        Value trap = get(Value(o->handler), "has");
        if (callable(trap)) return truthy(call(trap, Value(o->handler), {Value(o->target), Value(key)}));
        return has(Value(o->target), key);
    }
    if (o->kind == Kind::Array || o->kind == Kind::Arguments) {
        size_t idx;
        if (key == "length") return true;
        if (index_key(key, idx)) return idx < o->arr.size() && !o->arr[idx].is_hole();
    }
    if (o->kind == Kind::Typed) {
        size_t idx;
        if (index_key(key, idx)) return idx < o->length;
        if (key == "length") return true;
    }
    if (o->kind == Kind::Dom) {
        Value out;
        if (dom_get(*this, o, key, out)) return true;
    }
    for (Obj *p = o; p; p = p->proto)
        if (p->props.count(key)) return true;
    return false;
}

bool Engine::remove(Obj *o, const std::string &key) {
    if (o->handler) {  // Proxy
        Value trap = get(Value(o->handler), "deleteProperty");
        if (callable(trap)) return truthy(call(trap, Value(o->handler), {Value(o->target), Value(key)}));
        return remove(o->target, key);
    }
    if (o->frozen) return false;
    if (o->kind == Kind::Array) {
        size_t idx;
        if (index_key(key, idx) && idx < o->arr.size()) {
            o->arr[idx] = Value::hole();
            return true;
        }
    }
    if (o->props.erase(key)) o->order.erase(std::find(o->order.begin(), o->order.end(), key));
    o->hide(key, false);
    return true;
}

std::vector<std::string> Engine::copy_keys(Obj *o) {
    std::vector<std::string> k = keys(o);
    if (o->handler) return k;
    for (auto &key : o->order)
        if (key.compare(0, 3, SYM_MARK) == 0 && !o->is_hidden(key)) k.push_back(key);
    return k;
}

std::vector<std::string> Engine::keys(Obj *o, bool only_enumerable) {
    std::vector<std::string> k;
    if (o->handler) {  // Proxy
        Value trap = get(Value(o->handler), "ownKeys");
        if (!callable(trap)) return keys(o->target, only_enumerable);
        Value list = call(trap, Value(o->handler), {Value(o->target)});
        if (list.obj())
            for (auto &x : list.o->arr)
                if (!only_enumerable || to_string(x).compare(0, 3, SYM_MARK) != 0) k.push_back(to_string(x));
        return k;
    }
    if (o->kind == Kind::Array || o->kind == Kind::Arguments)
        for (size_t i = 0; i < o->arr.size(); i++)
            if (!o->arr[i].is_hole()) k.push_back(std::to_string(i));
    if (o->kind == Kind::Typed)
        for (size_t i = 0; i < o->length; i++) k.push_back(std::to_string(i));
    // integer keys first in ascending order, then the rest in insertion order
    std::vector<std::pair<size_t, std::string>> ints;
    for (auto &key : o->order) {
        size_t idx;
        if (index_key(key, idx)) ints.push_back({idx, key});
    }
    std::sort(ints.begin(), ints.end());
    for (auto &x : ints) k.push_back(x.second);
    for (auto &key : o->order) {
        size_t idx;
        if (index_key(key, idx)) continue;
        if (only_enumerable && (key == "constructor" && o->kind == Kind::Plain && o->props["constructor"].obj() && o->props["constructor"].o->kind == Kind::Function &&
                                o->proto == object_proto && false))
            continue;
        if (only_enumerable && key.compare(0, 2, "__") == 0 && key == "__value") continue;
        if (only_enumerable && key.compare(0, 3, SYM_MARK) == 0) continue;  // symbols: never listed by Object.keys or for...in
        if (only_enumerable && o->is_hidden(key)) continue;
        k.push_back(key);
    }
    // methods and constructors of classes are not enumerable
    if (only_enumerable) {
        std::vector<std::string> out;
        for (auto &key : k) {
            auto it = o->props.find(key);
            if (it != o->props.end() && it->second.obj() && it->second.o->kind == Kind::Function && it->second.o->xr().home == o && it->second.o->fn &&
                it->second.o->fn->type == Ast::Func && o->props.count("constructor"))
                continue;
            if (key == "constructor" && it != o->props.end() && it->second.obj() && it->second.o->kind == Kind::Function && it->second.o->props.count("prototype") &&
                it->second.o->props["prototype"].o == o)
                continue;
            if (it != o->props.end() && it->second.obj() && it->second.o->kind == Kind::Accessor && o->props.count("constructor")) continue;
            // prototype, name and length of a function are not enumerable (webpack walks Object.keys of its functions)
            if (o->kind == Kind::Function && (key == "prototype" || key == "name" || key == "length")) continue;
            if (o->kind == Kind::Error && (key == "message" || key == "stack")) continue;  // own, not enumerable
            out.push_back(key);
        }
        return out;
    }
    return k;
}

Value Engine::call(const Value &fn, const Value &self, std::vector<Value> args) {
    if (!callable(fn)) throw_error("TypeError", to_string(fn) + " is not a function");
    Obj *f = fn.o;
    static thread_local int depth = 0;
    if (trace_caught > 0) {
        if (names.size() > 40) names.erase(names.begin());
        names.push_back((f->name.empty() ? "?" : f->name) + (f->fn ? "@" + std::to_string(f->fn->pos) : std::string()));
    }
    if (depth > 10000) {
        std::string last;
        for (auto &n : names) last += n + " ";
        throw_error("RangeError", "Maximum call stack size exceeded" + (trace_caught > 0 ? " [" + last + "]" : std::string()));
    }
    struct D {
        D() { depth++; }
        ~D() { depth--; }
    } d;
    step(4);
    if (f->target && f->xr().has_bound) {  // bound function
        std::vector<Value> all = f->xr().bound_args;
        all.insert(all.end(), args.begin(), args.end());
        return call(Value(f->target), f->xr().bound_this, all);
    }
    if (f->handler) {  // Proxy of a function
        Value trap = get(Value(f->handler), "apply");
        if (callable(trap)) return call(trap, Value(f->handler), {Value(f->target), self, Value(make_array(args))});
        return call(Value(f->target), self, args);
    }
    if (f->xr().native) return f->xr().native(*this, self, args);
    if (f->is_class) throw_error("TypeError", "class constructor " + f->name + " cannot be invoked without 'new'");
    if (!f->fn) return Value();
    Interp in(*this);
    return in.call_closure(f, f->arrow ? f->xr().bound_this : self, args, Value());
}

std::vector<Value> Engine::iterate(const Value &v) {
    Interp in(*this);
    return in.iterate(v);
}

Value Engine::construct(const Value &fn, std::vector<Value> args, const Value &new_target) {
    if (!callable(fn)) throw_error("TypeError", to_string(fn) + " is not a constructor");
    Obj *f = fn.o;
    if (f->arrow) throw_error("TypeError", "arrow functions are not constructors");
    if (f->target && f->xr().has_bound) return construct(Value(f->target), args, new_target);
    if (f->handler) {  // Proxy of a constructor
        Value trap = get(Value(f->handler), "construct");
        Value nt = new_target.obj() ? new_target : fn;
        if (callable(trap)) {
            Value r = call(trap, Value(f->handler), {Value(f->target), Value(make_array(args)), nt});
            if (!r.obj()) throw_error("TypeError", "proxy [[Construct]] must return an object");
            return r;
        }
        return construct(Value(f->target), args, nt);
    }
    Interp in(*this);
    if (f->is_class) return in.construct_class(f, args, new_target.obj() ? new_target : fn);
    if (f->xr().native) {
        // natives check new.target through "self" being undefined; they build their own object
        Obj *proto_holder = new_target.obj() ? new_target.o : f;
        Value proto = get(Value(proto_holder), "prototype");
        Value r = f->xr().native(*this, Value(), args);
        if (r.obj() && proto.obj() && new_target.obj() && new_target.o != f) r.o->proto = proto.o;
        return r;
    }
    Value proto = get(new_target.obj() ? new_target : fn, "prototype");
    Obj *self = make(Kind::Plain, proto.obj() ? proto.o : object_proto);
    Value r = in.call_closure(f, Value(self), args, new_target.obj() ? new_target : fn);
    return r.obj() ? r : Value(self);
}

Value Engine::eval_program(const Ast *program) {
    Interp in(*this);
    // var and function declarations at the top become properties of window; let and const stay in the top scope
    Env *decl = new_env(top);
    in.hoist(program, decl, true);
    for (auto &kv : decl->vars)
        if (kv.second.obj() || !global->props.count(kv.first)) define(global, kv.first, kv.second);
    // the functions see them on window, where the script changes them (a copy here would stay undefined)
    decl->vars.clear();
    for (auto &s : program->k) {
        if (s->type == Ast::FuncDecl) continue;
        in.exec(s.get(), top);
    }
    return Value();
}

// eval and new Function (only with the full JavaScript): the same interpreter, in the global scope. Gives the value
// of the last expression statement, as eval does.
Value Engine::eval_code(const std::string &source) {
    std::unique_ptr<Ast> prog;
    try {
        prog = parse(source);
    } catch (const SyntaxError &e) {
        throw_error("SyntaxError", e.message);
    }
    const Ast *program = prog.get();
    programs.push_back(std::move(prog));
    Interp in(*this);
    Env *decl = new_env(top);
    in.hoist(program, decl, true);
    for (auto &kv : decl->vars)
        if (kv.second.obj() || !global->props.count(kv.first)) define(global, kv.first, kv.second);
    decl->vars.clear();
    Value last;
    for (auto &s : program->k) {
        if (s->type == Ast::FuncDecl) continue;
        if (s->type == Ast::ExprStmt && !s->k.empty()) last = in.eval(s->k[0].get(), top);
        else {
            in.exec(s.get(), top);
            last = Value();
        }
    }
    return last;
}

bool Engine::run_module(const std::string &source, const std::string &url, Obj *ns, std::string *error) {
    StackBase sb(*this);
    std::unique_ptr<Ast> prog;
    try {
        prog = parse_module(source);
    } catch (const SyntaxError &e) {
        last_error = url + ":" + std::to_string(e.line) + ": SyntaxError: " + e.message;
        if (error) *error = last_error;
        if (page.log) page.log(last_error);
        return false;
    }
    const Ast *p = prog.get();
    programs.push_back(std::move(prog));
    try {
        Interp in(*this);
        // a module keeps its names to itself: a scope of its own, with where it came from and what it exports
        Env *m = new_env(top);
        m->function_scope = true;
        m->captured = true;
        m->vars["__exports"] = Value(ns);
        m->vars["__modurl"] = Value(url);
        Obj *meta = make();
        define(meta, "url", Value(url));
        m->vars["__modmeta"] = Value(meta);
        in.hoist(p, m, true);
        for (auto &s : p->k) {
            if (s->type == Ast::FuncDecl) continue;
            in.exec(s.get(), m);
        }
    } catch (Thrown &t) {
        std::string msg;
        try {
            if (t.v.obj() && t.v.o->kind == Kind::Error) msg = t.v.o->name + ": " + to_string(get(t.v, "message"));
            else msg = "Uncaught " + to_string(t.v);
        } catch (...) {
            msg = "Uncaught exception";
        }
        last_error = url + ": " + msg;
        if (error) *error = last_error;
        if (page.log) page.log(last_error);
        return false;
    } catch (Interp::Short &) {
    }
    return true;
}

bool Engine::settle(Obj *p) {
    static thread_local int depth = 0;
    if (depth > 50) return false;  // awaits inside awaits: enough
    depth++;
    for (int rounds = 0; rounds < 100000 && to_number(p->props["__state"]) == 0; rounds++) {
        long now_ms = now();
        size_t best = timers.size();
        for (size_t i = 0; i < timers.size(); i++)
            if (timers[i].every == 0 && timers[i].at <= now_ms && (best == timers.size() || timers[i].at < timers[best].at ||
                                                                   (timers[i].at == timers[best].at && timers[i].id < timers[best].id)))
                best = i;
        if (best == timers.size()) break;  // nothing due: it stays pending
        Timer t = timers[best];
        timers.erase(timers.begin() + (long)best);
        try {
            if (callable(t.fn)) call(t.fn, Value(global), t.args);
        } catch (Thrown &th) {
            if (page.log) page.log("await: " + (th.v.obj() && th.v.o->kind == Kind::Error ? th.v.o->name + ": " + to_string(get(th.v, "message")) : "Uncaught " + to_string(th.v)));
        }
    }
    depth--;
    return to_number(p->props["__state"]) != 0;
}

Value Engine::resolve_promise(const Value &v) {
    Value P = get(Value(global), "Promise");
    return call(get(P, "resolve"), P, {v});
}

Value Engine::reject_promise(const Value &v) {
    Value P = get(Value(global), "Promise");
    return call(get(P, "reject"), P, {v});
}

Value Engine::compile_handler(const std::string &code) {
    std::unique_ptr<Ast> prog;
    try {
        prog = parse("(function(event){" + code + "\n})");
    } catch (const SyntaxError &e) {
        if (page.log) page.log("handler: SyntaxError: " + e.message);
        return Value();
    }
    if (prog->k.size() != 1 || prog->k[0]->type != Ast::ExprStmt || prog->k[0]->k[0]->type != Ast::Func) return Value();
    const Ast *f = prog->k[0]->k[0].get();
    programs.push_back(std::move(prog));
    Interp in(*this);
    return Value(in.make_closure(f, top));
}

bool Engine::run(const std::string &source, const std::string &name, std::string *error) {
    StackBase sb(*this);
    if (sb.mine && memory > limits.memory / 4) collect();  // nothing of a script is running here: a safe point
    reset_counters();
    std::unique_ptr<Ast> prog;
    try {
        prog = parse(source);
    } catch (const SyntaxError &e) {
        last_error = name + ":" + std::to_string(e.line) + ": SyntaxError: " + e.message;
        if (error) *error = last_error;
        if (page.log) page.log(last_error);
        return false;
    }
    const Ast *p = prog.get();
    programs.push_back(std::move(prog));
    try {
        eval_program(p);
    } catch (Thrown &t) {
        std::string msg;
        try {
            if (t.v.obj() && t.v.o->kind == Kind::Error) msg = t.v.o->name + ": " + to_string(get(t.v, "message"));
            else msg = "Uncaught " + to_string(t.v);
        } catch (...) {
            msg = "Uncaught exception";
        }
        last_error = name + ": " + msg;
        if (error) *error = last_error;
        if (page.log) page.log(last_error);
        return false;
    } catch (Abort &a) {
        last_error = name + ": stopped (" + a.why + ")";
        if (error) *error = last_error;
        if (page.log) page.log(last_error);
        return false;
    } catch (Interp::Short &) {
    }
    return true;
}

// ---------------- garbage collection ----------------

void Engine::mark(const Value &v) {
    if (v.obj()) mark(v.o);
}

void Engine::mark(Obj *o) {
    // iterative, so deep structures do not use the C++ stack
    std::vector<Obj *> todo{o};
    std::vector<Env *> envs_todo;
    while (!todo.empty() || !envs_todo.empty()) {
        if (!envs_todo.empty()) {
            Env *e = envs_todo.back();
            envs_todo.pop_back();
            if (!e || e->marked) continue;
            e->marked = true;
            for (auto &kv : e->vars)
                if (kv.second.obj()) todo.push_back(kv.second.o);
            if (e->this_val.obj()) todo.push_back(e->this_val.o);
            if (e->new_target.obj()) todo.push_back(e->new_target.o);
            if (e->func) todo.push_back(e->func);
            if (e->with) todo.push_back(e->with);
            envs_todo.push_back(e->parent);
            continue;
        }
        Obj *x = todo.back();
        todo.pop_back();
        if (!x || x->marked) continue;
        x->marked = true;
        if (x->proto) todo.push_back(x->proto);
        for (auto &kv : x->props)
            if (kv.second.obj()) todo.push_back(kv.second.o);
        for (auto &v : x->arr)
            if (v.obj()) todo.push_back(v.o);
        if (x->ex) {
            const ObjExtra &e = *x->ex;
            if (e.bound_this.obj()) todo.push_back(e.bound_this.o);
            for (auto &v : e.bound_args)
                if (v.obj()) todo.push_back(v.o);
            for (auto &v : e.keep)
                if (v.obj()) todo.push_back(v.o);
            if (e.home) todo.push_back(e.home);
            if (e.getter) todo.push_back(e.getter);
            if (e.setter) todo.push_back(e.setter);
        }
        if (x->target) todo.push_back(x->target);
        if (x->handler) todo.push_back(x->handler);
        if (x->scope) envs_todo.push_back(x->scope);
    }
}

void Engine::mark(Env *e) {
    if (!e || e->marked) return;
    Obj tmp;
    tmp.scope = e;
    mark(&tmp);
}

void Engine::collect() {
    if (running) return;  // only between scripts, never from inside a coroutine
    spare_args.clear();  // not held by anything: swept with the rest
    for (Obj *o : objs) o->marked = false;
    for (Env *e : envs) e->marked = false;
    for (Coro *c : coros)
        for (Env *e : c->envs) e->marked = false;
    mark(global);
    mark(top);
    // the coroutines stopped at a yield or an await: what their values, lists and stacks point to
    if (!coros.empty()) {
        std::unordered_set<uintptr_t> obj_at, env_at;
        obj_at.reserve(objs.size());
        for (Obj *o : objs) obj_at.insert((uintptr_t)o);
        env_at.reserve(envs.size());
        for (Env *e : envs) env_at.insert((uintptr_t)e);
        for (Coro *c : coros) {
            for (Value *v : {&c->fn, &c->self, &c->ret, &c->out, &c->in, &c->resolve, &c->reject}) mark(*v);
            for (auto &a : c->args) mark(a);
            for (auto *vec : c->pins)
                for (auto &a : *vec) mark(a);
            for (Env *e : c->envs) mark(e);
            if (c->state != Coro::Stopped || !c->sp) continue;
            // word by word, from where it stopped to the top of its stack
            uintptr_t from = ((uintptr_t)c->sp) & ~(uintptr_t)(sizeof(void *) - 1), to = (uintptr_t)(c->stack + CORO_STACK);
            for (uintptr_t a = from; a + sizeof(void *) <= to; a += sizeof(void *)) {
                uintptr_t w = *(const uintptr_t *)a;
                if (obj_at.count(w)) mark((Obj *)w);
                else if (env_at.count(w)) mark((Env *)w);
            }
        }
    }
    Obj *protos[] = {object_proto, function_proto, array_proto, string_proto, number_proto, boolean_proto, error_proto, regexp_proto, date_proto, map_proto, set_proto,
                     node_proto, event_proto, document_proto, style_proto, tokens_proto, dataset_proto, location_proto,
                     generator_proto, buffer_proto, dataview_proto, list_iter_proto, symbol_proto};
    for (Obj *p : protos)
        if (p) mark(p);
    for (Obj *p : typed_protos)
        if (p) mark(p);
    for (Obj *w : wrappers)
        if (w) mark(w);
    for (auto &kv : listeners)
        for (auto &l : kv.second) mark(l.fn);
    for (auto &l : window_listeners) mark(l.fn);
    for (auto &t : timers) {
        mark(t.fn);
        for (auto &a : t.args) mark(a);
    }
    size_t kept = 0;
    for (Obj *o : objs) {
        if (o->marked) objs[kept++] = o;
        else delete o;
    }
    objs.resize(kept);
    kept = 0;
    for (Env *e : envs) {
        if (e->marked) envs[kept++] = e;
        else delete e;
    }
    envs.resize(kept);
    size_t coro_envs = 0;
    for (Coro *c : coros) coro_envs += c->envs.size();
    memory = objs.size() * 160 + (envs.size() + coro_envs) * 96 + coros.size() * 4096;
    live_after = objs.size() + envs.size();
}

void Engine::collect_if_grown() {
    // marking costs as much as everything alive: after every timer of a big app it was most of the time of the page
    size_t now = objs.size() + envs.size();
    if (now < live_after + std::max<size_t>(20000, live_after / 2) && memory < limits.memory / 2) return;
    collect();
}

}  // namespace js
}  // namespace web
