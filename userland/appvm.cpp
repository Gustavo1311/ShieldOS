// Shield OS - runs programs written in the Shield language (made with Shield Tools).
//
// A compiled program is a tree of simple instructions. It has no way to name a file, start a
// process or reach Android: it only draws its window, keeps its own data and calls the functions
// in "builtin", each one checked by the kernel against the permissions of its package.
// The file may come from anyone, so every index in it is validated before running.
#include "appwin.h"
#include "ulib.h"
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <memory>
#include <new>

namespace {

// Same order as OPS in packages/shield-compiler/src/Main.java. Only add at the end.
enum Op : uint8_t {
    NUM, STR, TRUE_, FALSE_, NOTHING, GLOBAL, LOCAL, LIST, INDEX, ADD, SUB, MUL, DIV, MOD, EQ, NE, LT, GT, LE, GE,
    AND, OR, NOT, NEG, JOIN, CALL, BUILTIN,
    SET, IF, WHILE, REPEAT, EACH, RANGE, RETURN, STOP, SKIP, EVAL, PUSH, DROP, OPEN, BACK, BLOCK,
    TEXT, TITLE, BUTTON, INPUT, SWITCH, ITEM, ROW, SPACE, PROGRESS, OP_COUNT
};
// fewest children each instruction needs
const uint8_t kKids[OP_COUNT] = {0, 0, 0, 0, 0, 0, 0, 0, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 1, 1, 0, 0, 0,
                                 2, 2, 2, 2, 2, 3, 0, 0, 0, 1, 2, 2, 0, 0, 0, 1, 1, 2, 2, 2, 1, 1, 0, 1};

// Same order as FUNCTIONS in Main.java. Only add at the end.
enum Fn { LENGTH, UPPER, LOWER, TRIM, CONTAINS, REPLACE, SPLIT, JOINED, NUMBER, ROUND, FLOOR, ABS, RANDOM, TIME, DATE, SECONDS,
          MESSAGE, VIBRATE, LOCATION, FETCH, BATTERY, SORT, PART, POSITION, SQRT, FN_COUNT };
const uint8_t kArgs[FN_COUNT] = {1, 1, 1, 1, 2, 3, 2, 2, 1, 1, 1, 1, 2, 0, 0, 0, 1, 0, 0, 1, 0, 1, 3, 2, 1};

const size_t MAX_MEMORY = 48u << 20, MAX_TEXT = 1u << 20, MAX_STACK = 600 * 1024;
const int MAX_DEPTH = 40;

struct Node {
    Op op = NOTHING;
    int line = 0;
    uint32_t a = 0;
    std::vector<Node> kids;
};

struct Killed {};
struct Failure {
    std::string text;
};

[[noreturn]] void fail(const std::string &s) { throw Failure{s}; }

thread_local size_t g_memory;
thread_local const char *g_stack;

void charge(size_t n) {
    g_memory += n;
    if (g_memory > MAX_MEMORY) fail(u::tr("O aplicativo usou memória demais. Veja se uma lista ou um texto cresce sem parar."));
}

// the thread stack is small and a crash here would take the whole system down
void deep() {
    char here;
    if ((size_t)std::abs(g_stack - &here) > MAX_STACK) fail(u::tr("Uma função chama a si mesma sem parar."));
}

struct Value;
struct Data {
    std::string s;
    std::vector<Value> l;
    int depth = 0;
    size_t size = 0;
    ~Data() { g_memory -= size; }
};

struct Value {
    enum Type { NIL, BOOL, NUMBER, TEXT, LIST } t = NIL;
    double n = 0;
    std::shared_ptr<Data> d;
};

Value num(double n) {
    Value v;
    v.t = Value::NUMBER;
    v.n = n;
    return v;
}
Value yes(bool b) {
    Value v;
    v.t = Value::BOOL;
    v.n = b;
    return v;
}
Value text(std::string s) {
    if (s.size() > MAX_TEXT) fail(u::tr("Um texto ficou grande demais."));
    Value v;
    v.t = Value::TEXT;
    v.d = std::make_shared<Data>();
    size_t n = s.size() + sizeof(Data);
    charge(n);
    v.d->size = n;
    v.d->s = std::move(s);
    return v;
}

// updates cost and depth after an item of the list changes; the depth limit keeps its destruction safe
void settle(Data &d, const Value *item = nullptr) {
    size_t n = d.l.size() * sizeof(Value) + sizeof(Data);
    g_memory -= d.size;
    d.size = 0;
    charge(n);
    d.size = n;
    d.depth = std::max(d.depth, 1);
    if (item && item->t == Value::LIST) d.depth = std::max(d.depth, item->d->depth + 1);
    if (d.depth > MAX_DEPTH) fail(u::tr("Há listas demais uma dentro da outra."));
}
Value list(std::vector<Value> l) {
    Value v;
    v.t = Value::LIST;
    v.d = std::make_shared<Data>();
    v.d->l = std::move(l);
    for (auto &x : v.d->l)
        if (x.t == Value::LIST) v.d->depth = std::max(v.d->depth, x.d->depth + 1);
    settle(*v.d);
    return v;
}

std::string number_text(double n) {
    if (std::isnan(n)) return "?";
    if (std::isinf(n)) return n < 0 ? "-∞" : "∞";
    if (n == 0) return "0";
    return u::fmt(std::fabs(n) < 1e15 && n == std::floor(n) ? "%.0f" : "%.10g", n);
}

std::string show(const Value &v) {
    switch (v.t) {
    case Value::NIL: return "";
    case Value::BOOL: return v.n != 0 ? "true" : "false";
    case Value::NUMBER: return number_text(v.n);
    case Value::TEXT: return v.d->s;
    case Value::LIST: break;
    }
    std::string s;
    for (auto &x : v.d->l) {
        s += (s.empty() ? "" : ", ") + show(x);
        if (s.size() > MAX_TEXT) break;
    }
    return s;
}

bool truth(const Value &v) {
    switch (v.t) {
    case Value::NIL: return false;
    case Value::TEXT: return !v.d->s.empty();
    case Value::LIST: return !v.d->l.empty();
    default: return v.n != 0;
    }
}

bool same(const Value &a, const Value &b) {
    if (a.t != b.t) return false;
    if (a.t == Value::TEXT) return a.d->s == b.d->s;
    if (a.t != Value::LIST) return a.n == b.n;
    if (a.d->l.size() != b.d->l.size()) return false;
    for (size_t i = 0; i < a.d->l.size(); i++)
        if (!same(a.d->l[i], b.d->l[i])) return false;
    return true;
}

double want_number(const Value &v) {
    if (v.t == Value::NUMBER) return v.n;
    if (v.t == Value::TEXT) fail(u::fmt("\"%.60s\" é um texto, e aqui precisa ser um número. Use number(...) para converter.", v.d->s.c_str()));
    fail(v.t == Value::NIL ? u::tr("Aqui precisa de um número, mas o valor está vazio (nothing).") : u::tr("Aqui precisa de um número."));
}
Data &want_list(const Value &v) {
    if (v.t != Value::LIST) fail(u::tr("Aqui precisa de uma lista."));
    return *v.d;
}

// next UTF-8 character starting at i
size_t step(const std::string &s, size_t i) {
    i++;
    while (i < s.size() && ((unsigned char)s[i] & 0xc0) == 0x80) i++;
    return i;
}
size_t letters(const std::string &s) {
    size_t n = 0;
    for (char c : s) n += ((unsigned char)c & 0xc0) != 0x80;
    return n;
}

size_t position(const Value &at, size_t size) {
    double n = want_number(at);
    if (n != std::floor(n) || n < 1 || n > (double)size)
        fail(u::fmt("A posição %s não existe: a lista tem %zu itens, e a contagem começa em 1.", number_text(n).c_str(), size));
    return (size_t)n - 1;
}

// ---------- compiled file ----------

struct Reader {
    const std::string &s;
    size_t i;
    size_t nodes = 0;
    [[noreturn]] void bad() { fail(u::tr("O arquivo do aplicativo está danificado. Compile de novo.")); }
    uint8_t byte() {
        if (i >= s.size()) bad();
        return (uint8_t)s[i++];
    }
    uint32_t count(uint32_t max) {
        uint32_t v = 0;
        for (int shift = 0; shift < 32; shift += 7) {
            uint8_t b = byte();
            v |= (uint32_t)(b & 0x7f) << shift;
            if (!(b & 0x80)) {
                if (v > max) bad();
                return v;
            }
        }
        bad();
    }
    std::string str() {
        uint32_t n = count(MAX_TEXT);
        if (n > s.size() - i) bad();
        i += n;
        return s.substr(i - n, n);
    }
};

struct Body {
    std::string name;
    uint32_t params = 0, locals = 0;
    double every = 0;
    Node code;
};

struct Program {
    std::string name;
    std::vector<std::string> strings;
    struct Global {
        std::string name;
        bool saved;
        Node init;
    };
    std::vector<Global> globals;
    std::vector<Body> functions, screens, timers, starts;
    uint32_t nfunctions = 0, nscreens = 0;

    Node node(Reader &r, uint32_t locals) {
        deep();
        Node n;
        if (++r.nodes > 400000) r.bad();
        uint8_t op = r.byte();
        if (op >= OP_COUNT) r.bad();
        n.op = (Op)op;
        n.line = (int)r.count(1000000);
        n.a = r.count(1000000);
        uint32_t k = r.count(100000), limit = UINT32_MAX;
        if (k < kKids[op]) r.bad();
        if (op == NUM || op == STR) limit = (uint32_t)strings.size();
        else if (op == GLOBAL) limit = (uint32_t)globals.size();
        else if (op == LOCAL || op == EACH || op == RANGE) limit = locals;
        else if (op == CALL) limit = nfunctions;
        else if (op == OPEN) limit = nscreens;
        else if (op == BUILTIN) limit = FN_COUNT;
        if (n.a >= limit) r.bad();
        if (op == BUILTIN && k < kArgs[n.a]) r.bad();
        for (uint32_t i = 0; i < k; i++) n.kids.push_back(node(r, locals));
        if (op == EACH && k > 2 && n.kids[2].op != LOCAL) r.bad();
        return n;
    }

    void bodies(Reader &r, std::vector<Body> &v, uint32_t count) {
        for (uint32_t i = 0; i < count; i++) {
            Body b;
            b.name = r.str();
            b.locals = r.count(10000);
            b.params = r.count(b.locals);
            b.every = atof(r.str().c_str());
            b.code = node(r, b.locals);
            v.push_back(std::move(b));
        }
    }

    void load(const std::string &file) {
        size_t nl = file.find('\n');
        if (nl == std::string::npos || file.compare(nl + 1, 4, "SHL1")) fail(u::tr("Este arquivo não é um aplicativo compilado."));
        Reader r{file, nl + 5};
        name = r.str();
        for (uint32_t n = r.count(100000); n; n--) strings.push_back(r.str());
        uint32_t ng = r.count(10000);
        nfunctions = r.count(10000);
        nscreens = r.count(1000);
        for (uint32_t i = 0; i < ng; i++) {
            Global g;
            g.name = r.str();
            g.saved = r.byte() != 0;
            g.init = node(r, 0);  // may only use the ones before it
            globals.push_back(std::move(g));
        }
        bodies(r, functions, nfunctions);
        bodies(r, screens, nscreens);
        bodies(r, timers, r.count(100));
        bodies(r, starts, r.count(100));
        if (screens.empty()) r.bad();
    }
};

// ---------- saved data ----------

void pack(const Value &v, std::string &o) {
    switch (v.t) {
    case Value::NIL: o += 'Z'; break;
    case Value::BOOL: o += v.n != 0 ? 'Y' : 'N'; break;
    case Value::NUMBER: o += u::fmt("#%.17g;", v.n); break;
    case Value::TEXT: o += "T" + std::to_string(v.d->s.size()) + ";" + v.d->s; break;
    case Value::LIST:
        o += "L" + std::to_string(v.d->l.size()) + ";";
        for (auto &x : v.d->l) pack(x, o);
    }
}

bool unpack(const std::string &s, size_t &i, Value &v, int depth = 0) {
    if (i >= s.size() || depth > MAX_DEPTH) return false;
    char c = s[i++];
    if (c == 'Z') v = Value();
    else if (c == 'Y' || c == 'N') v = yes(c == 'Y');
    else {
        size_t e = s.find(';', i);
        if (e == std::string::npos) return false;
        double n = atof(s.substr(i, e - i).c_str());
        i = e + 1;
        if (c == '#') v = num(n);
        else if (c == 'T' && n >= 0 && n <= (double)(s.size() - i)) {
            v = text(s.substr(i, (size_t)n));
            i += (size_t)n;
        } else if (c == 'L' && n >= 0 && n <= (double)(s.size() - i)) {
            std::vector<Value> l((size_t)n);
            for (auto &x : l)
                if (!unpack(s, i, x, depth + 1)) return false;
            v = list(std::move(l));
        } else return false;
    }
    return true;
}

// ---------- running ----------

class Machine {
public:
    Program p;
    int64_t win = 0;
    std::string pkg;

    void run() {
        std::string home = u::home() + "/.appdata/";
        data_file = home + (pkg.empty() ? "test-" + u::sha256_hex(exe).substr(0, 12) : pkg) + "/data";
        globals.resize(p.globals.size());
        for (size_t i = 0; i < globals.size(); i++) {
            locals none;
            globals[i] = eval(p.globals[i].init, none);
        }
        restore();
        for (auto &b : p.starts) body(b);
        stack.push_back(0);
        std::vector<int64_t> due;
        for (auto &t : p.timers) due.push_back(sys_uptime() + period(t));
        draw();
        bool paused = false;
        for (;;) {
            int64_t now = sys_uptime(), wait = 500;
            if (!paused)
                for (auto d : due) wait = std::min(wait, std::max<int64_t>(0, d - now));
            std::string ev;
            int r = appwin::next(win, (int)wait, ev);
            if (r < 0 || u::interrupted()) return;
            bool dirty = false;
            if (r) {
                auto f = u::split(ev, '\0', false);
                f.resize(4);
                ack = f[0];
                if (f[1] == "pause") paused = true;
                else if (f[1] == "resume") paused = false;
                else if (f[1] == "back" && stack.size() > 1) stack.pop_back(), dirty = true;
                else dirty = event(f);
            }
            now = sys_uptime();
            for (size_t i = 0; !paused && i < due.size(); i++)
                if (due[i] <= now) {
                    body(p.timers[i]);
                    due[i] = sys_uptime() + period(p.timers[i]);
                    dirty = true;
                }
            if (!dirty) continue;
            save();
            draw();
        }
    }

    // last frame: explains why the program stopped
    void stopped(const std::string &why) {
        std::string f;
        for (auto &s : {ack, p.name, std::string("1"), std::string()}) add(f, s);
        element(f, "error", -1, (line ? u::fmt("Linha %d: ", line) : std::string()) + why);
        appwin::post(win, f);
    }

    std::string exe;

private:
    typedef std::vector<Value> locals;
    enum Flow { NEXT, STOPPED, SKIPPED, RETURNED };
    struct Widget {
        const Node *n;
        locals l;
    };
    struct Drawn {
        int seq;
        std::vector<Widget> widgets;
    };

    std::vector<Value> globals;
    std::vector<uint32_t> stack;  // open screens
    std::deque<Drawn> drawn;      // a tap may refer to a frame that was just replaced
    std::string data_file, saved, notice, ack = "0";
    Value result;
    std::string frame;
    int seq = 0, line = 0, elements = 0;
    uint32_t steps = 0;
    bool told = false;

    static int64_t period(const Body &b) { return (int64_t)(std::min(1e6, std::max(0.05, b.every)) * 1000); }

    static void add(std::string &f, const std::string &s) {
        for (char c : s)
            if (c) f += c;
        f += '\0';
    }

    void element(std::string &f, const char *type, int id, const std::string &s, const std::string &extra = "") {
        if (f.size() > MAX_TEXT || ++elements > 3000) fail(u::tr("A tela tem coisas demais para mostrar."));
        add(f, type);
        add(f, std::to_string(id));
        add(f, s);
        add(f, extra);
    }

    void tick(const Node &n) {
        if (n.line) line = n.line;
        if ((++steps & 1023) == 0 && u::interrupted()) throw Killed();
        deep();
    }

    Value body(const Body &b, locals l = locals()) {
        l.resize(b.locals);
        result = Value();
        exec(b.code, l);
        return std::move(result);
    }

    // ----- expressions -----

    Value eval(const Node &n, locals &l) {
        tick(n);
        switch (n.op) {
        case NUM: return num(atof(p.strings[n.a].c_str()));
        case STR: return text(p.strings[n.a]);
        case TRUE_: return yes(true);
        case FALSE_: return yes(false);
        case NOTHING: return Value();
        case GLOBAL: return globals[n.a];
        case LOCAL: return l[n.a];
        case AND: return yes(truth(eval(n.kids[0], l)) && truth(eval(n.kids[1], l)));
        case OR: return yes(truth(eval(n.kids[0], l)) || truth(eval(n.kids[1], l)));
        case NOT: return yes(!truth(eval(n.kids[0], l)));
        case NEG: return num(-want_number(eval(n.kids[0], l)));
        case LIST: {
            std::vector<Value> v;
            for (auto &k : n.kids) v.push_back(eval(k, l));
            return list(std::move(v));
        }
        case JOIN: {
            std::string s;
            for (auto &k : n.kids) s += show(eval(k, l));
            return text(s);
        }
        case INDEX: {
            Value v = eval(n.kids[0], l), at = eval(n.kids[1], l);
            line = n.line;
            auto &d = want_list(v);
            return d.l[position(at, d.l.size())];
        }
        case CALL: {
            locals args;
            for (auto &k : n.kids) args.push_back(eval(k, l));
            auto &f = p.functions[n.a];
            if (args.size() != f.params) fail(u::tr("O arquivo do aplicativo está danificado. Compile de novo."));
            return body(f, std::move(args));
        }
        case BUILTIN: return builtin(n, l);
        default: break;
        }
        if (n.op < ADD || n.op > GE) fail(u::tr("O arquivo do aplicativo está danificado. Compile de novo."));
        return math(n, l);
    }

    Value math(const Node &n, locals &l) {
        Value a = eval(n.kids[0], l), b = eval(n.kids[1], l);
        line = n.line;
        if (n.op == EQ) return yes(same(a, b));
        if (n.op == NE) return yes(!same(a, b));
        if (n.op == ADD && (a.t == Value::TEXT || b.t == Value::TEXT)) return text(show(a) + show(b));
        if (n.op >= LT && a.t == Value::TEXT && b.t == Value::TEXT) {
            int c = a.d->s.compare(b.d->s);
            return yes(n.op == LT ? c < 0 : n.op == GT ? c > 0 : n.op == LE ? c <= 0 : c >= 0);
        }
        double x = want_number(a), y = want_number(b);
        switch (n.op) {
        case ADD: return num(x + y);
        case SUB: return num(x - y);
        case MUL: return num(x * y);
        case LT: return yes(x < y);
        case GT: return yes(x > y);
        case LE: return yes(x <= y);
        case GE: return yes(x >= y);
        default: break;
        }
        if (y == 0) fail(u::tr("Não dá para dividir por zero."));
        return num(n.op == DIV ? x / y : x - y * std::floor(x / y));
    }

    // ----- variables -----

    Value *root(const Node &n, locals &l) {
        if (n.op == GLOBAL) return &globals[n.a];
        if (n.op == LOCAL) return &l[n.a];
        fail(u::tr("O arquivo do aplicativo está danificado. Compile de novo."));
    }

    // lists behave as values: whoever else holds this one keeps the old content
    static Data &own(Value &v) {
        want_list(v);
        if (v.d.use_count() > 1) v = list(v.d->l);
        return *v.d;
    }

    // ----- statements -----

    Flow exec(const Node &n, locals &l) {
        tick(n);
        switch (n.op) {
        case BLOCK:
            for (auto &k : n.kids) {
                Flow f = exec(k, l);
                if (f != NEXT) return f;
            }
            return NEXT;
        case SET: {
            Value v = eval(n.kids[1], l);
            assign(n.kids[0], l, [&](Value &x) { x = v; });
            return NEXT;
        }
        case PUSH: {
            Value v = eval(n.kids[0], l);
            assign(n.kids[1], l, [&](Value &x) {
                auto &d = own(x);
                d.l.push_back(v);
                settle(d, &v);
            });
            return NEXT;
        }
        case DROP: {
            Value at = eval(n.kids[0], l);
            assign(n.kids[1], l, [&](Value &x) {
                auto &d = own(x);
                d.l.erase(d.l.begin() + (long)position(at, d.l.size()));
                settle(d);
            });
            return NEXT;
        }
        case IF:
            if (truth(eval(n.kids[0], l))) return exec(n.kids[1], l);
            return n.kids.size() > 2 ? exec(n.kids[2], l) : NEXT;
        case WHILE:
            while (truth(eval(n.kids[0], l))) {
                Flow f = exec(n.kids[1], l);
                if (f == STOPPED) break;
                if (f == RETURNED) return f;
            }
            return NEXT;
        case REPEAT: {
            double c = want_number(eval(n.kids[0], l));
            for (double i = 1; i <= c; i++) {
                Flow f = exec(n.kids[1], l);
                if (f == STOPPED) break;
                if (f == RETURNED) return f;
            }
            return NEXT;
        }
        case EACH: {
            Value v = eval(n.kids[0], l);
            want_list(v);
            for (size_t i = 0; i < v.d->l.size(); i++) {
                l[n.a] = v.d->l[i];
                if (n.kids.size() > 2) l[n.kids[2].a] = num((double)i + 1);
                Flow f = exec(n.kids[1], l);
                if (f == STOPPED) break;
                if (f == RETURNED) return f;
            }
            return NEXT;
        }
        case RANGE: {
            double a = want_number(eval(n.kids[0], l)), b = want_number(eval(n.kids[1], l)), d = a <= b ? 1 : -1;
            for (double i = a; d > 0 ? i <= b : i >= b; i += d) {
                l[n.a] = num(i);
                Flow f = exec(n.kids[2], l);
                if (f == STOPPED) break;
                if (f == RETURNED) return f;
            }
            return NEXT;
        }
        case RETURN:
            result = n.kids.empty() ? Value() : eval(n.kids[0], l);
            return RETURNED;
        case STOP: return STOPPED;
        case SKIP: return SKIPPED;
        case EVAL: eval(n.kids[0], l); return NEXT;
        case OPEN:
            if (stack.size() > 50) stack.erase(stack.begin() + 1);
            stack.push_back(n.a);
            return NEXT;
        case BACK:
            if (stack.size() > 1) stack.pop_back();
            return NEXT;
        default: widget(n, l); return NEXT;
        }
    }

    // ----- window -----

    int remember(const Node &n, const locals &l) {
        drawn.back().widgets.push_back({&n, l});
        return (int)drawn.back().widgets.size() - 1;
    }

    void widget(const Node &n, locals &l) {
        if (drawn.empty() || n.op < TEXT) fail(u::tr("O arquivo do aplicativo está danificado. Compile de novo."));
        switch (n.op) {
        case TEXT: element(frame, "text", -1, show(eval(n.kids[0], l))); break;
        case TITLE: element(frame, "title", -1, show(eval(n.kids[0], l))); break;
        case SPACE: element(frame, "space", -1, ""); break;
        case PROGRESS: element(frame, "progress", -1, number_text(want_number(eval(n.kids[0], l)))); break;
        case BUTTON: {
            std::string s = show(eval(n.kids[0], l));
            element(frame, "button", remember(n, l), s);
            break;
        }
        case ITEM: {
            std::string s = show(eval(n.kids[0], l));
            element(frame, "item", n.kids.size() > 1 ? remember(n, l) : -1, s);
            break;
        }
        case INPUT:
        case SWITCH: {
            Value v = eval(n.kids[0], l);
            std::string label = show(eval(n.kids[1], l));
            element(frame, n.op == INPUT ? "input" : "switch", remember(n, l), label, n.op == INPUT ? show(v) : truth(v) ? "1" : "");
            break;
        }
        default:
            element(frame, "row", -1, "");
            exec(n.kids[0], l);
            element(frame, "end", -1, "");
        }
    }

    void draw() {
        drawn.push_back({++seq, {}});
        if (drawn.size() > 5) drawn.pop_front();
        frame.clear();
        elements = 0;
        auto &s = p.screens[stack.back()];
        body(s);
        std::string f;
        for (auto &x : {ack, s.name.empty() ? p.name : s.name, std::to_string(stack.size()), notice}) add(f, x);
        notice.clear();
        appwin::post(win, f + frame);
        frame.clear();
    }

    // "ack", kind, "frame:widget", value
    bool event(const std::vector<std::string> &f) {
        size_t colon = f[2].find(':');
        if (colon == std::string::npos) return false;
        int at = atoi(f[2].c_str());
        size_t id = (size_t)atoi(f[2].c_str() + colon + 1);
        for (auto &d : drawn) {
            if (d.seq != at || id >= d.widgets.size()) continue;
            Widget w = d.widgets[id];
            if (f[1] == "tap" && (w.n->op == BUTTON || w.n->op == ITEM)) exec(w.n->kids[1], w.l);
            else if (f[1] == "value" && w.n->op == INPUT) {
                Value v = text(f[3]);
                assign(w.n->kids[0], w.l, [&](Value &x) { x = v; });
            } else if (f[1] == "value" && w.n->op == SWITCH) assign(w.n->kids[0], w.l, [&](Value &x) { x = yes(f[3] == "1"); });
            return true;
        }
        return false;
    }

    template <class F>
    void assign(const Node &n, locals &l, F f) { Change<F>{*this, l, f}.at(n); }

    // walks list[1][2] down to the value being changed, then updates the lists on the way back
    template <class F>
    struct Change {
        Machine &m;
        locals &l;
        F &f;
        void at(const Node &n) {
            std::vector<Value> index;
            const Node *x = &n;
            for (; x->op == INDEX; x = &x->kids[0]) index.push_back(m.eval(x->kids[1], l));
            if (index.size() > (size_t)MAX_DEPTH) fail(u::tr("Há listas demais uma dentro da outra."));
            std::vector<std::pair<Data *, Value *>> way;
            Value *v = m.root(*x, l);
            while (!index.empty()) {
                Data &d = own(*v);
                v = &d.l[position(index.back(), d.l.size())];
                way.push_back({&d, v});
                index.pop_back();
            }
            f(*v);
            for (size_t i = way.size(); i-- > 0;) settle(*way[i].first, way[i].second);
        }
    };

    // ----- data kept between openings -----

    void restore() {
        std::string raw;
        if (u::read_file(data_file, raw) < 0) return;
        size_t i = 0;
        Value k, v;
        while (unpack(raw, i, k) && k.t == Value::TEXT && unpack(raw, i, v))
            for (size_t g = 0; g < globals.size(); g++)
                if (p.globals[g].saved && p.globals[g].name == k.d->s) globals[g] = v;
        saved = raw;
    }

    void save() {
        std::string raw;
        for (size_t g = 0; g < globals.size(); g++)
            if (p.globals[g].saved) {
                pack(text(p.globals[g].name), raw);
                pack(globals[g], raw);
            }
        if (raw == saved) return;
        u::mkdir_p(u::dirname(data_file), 0700);
        if (u::write_file(data_file + ".new", raw, false, 0600) == 0 && sys_rename((data_file + ".new").c_str(), data_file.c_str()) == 0) saved = raw;
        else notice = u::tr("Não foi possível salvar os dados do aplicativo.");
    }

    // ----- functions of the language -----

    Value denied(int r, const char *what) {
        if (r == -EACCES && !told) {
            notice = u::fmt("Sem acesso a: %s. Libere em Programas e nos interruptores de privacidade.", u::tr(what));
            told = true;
        }
        return Value();
    }

    Value builtin(const Node &n, locals &l) {
        std::vector<Value> a;
        for (auto &k : n.kids) a.push_back(eval(k, l));
        line = n.line;
        auto str = [&](size_t i) { return show(a[i]); };
        switch ((Fn)n.a) {
        case LENGTH: return num(a[0].t == Value::LIST ? (double)a[0].d->l.size() : (double)letters(str(0)));
        case UPPER:
        case LOWER: {
            std::string s = str(0);
            for (size_t i = 0; i < s.size(); i++) {
                unsigned char c = (unsigned char)s[i];
                if (c < 0x80) s[i] = (char)(n.a == UPPER ? toupper(c) : tolower(c));
                else if (c == 0xc3 && i + 1 < s.size()) {  // accented Latin letters
                    unsigned char d = (unsigned char)s[++i];
                    if (n.a == UPPER && d >= 0xa0 && d != 0xb7 && d != 0xbf) s[i] = (char)(d - 0x20);
                    else if (n.a == LOWER && d >= 0x80 && d < 0xa0 && d != 0x97 && d != 0x9f) s[i] = (char)(d + 0x20);
                }
            }
            return text(s);
        }
        case TRIM: return text(u::trim(str(0)));
        case CONTAINS:
            if (a[0].t == Value::LIST) {
                for (auto &x : a[0].d->l)
                    if (same(x, a[1])) return yes(true);
                return yes(false);
            }
            return yes(str(0).find(str(1)) != std::string::npos);
        case REPLACE: {
            std::string s = str(0), from = str(1), to = str(2), o;
            if (from.empty()) return text(s);
            size_t i = 0;
            for (size_t f; (f = s.find(from, i)) != std::string::npos; i = f + from.size()) {
                o.append(s, i, f - i).append(to);
                if (o.size() > MAX_TEXT) break;
            }
            return text(o + s.substr(i));
        }
        case SPLIT: {
            std::string s = str(0), by = str(1);
            std::vector<Value> v;
            size_t i = 0;
            if (by.empty())
                for (size_t e; i < s.size(); i = e) v.push_back(text(s.substr(i, (e = step(s, i)) - i)));
            else {
                for (size_t f; (f = s.find(by, i)) != std::string::npos; i = f + by.size()) v.push_back(text(s.substr(i, f - i)));
                v.push_back(text(s.substr(i)));
            }
            return list(std::move(v));
        }
        case JOINED: {
            std::string o, by = str(1);
            auto &d = want_list(a[0]);
            for (size_t i = 0; i < d.l.size() && o.size() <= MAX_TEXT; i++) o += (i ? by : "") + show(d.l[i]);
            return text(o);
        }
        case NUMBER: {
            if (a[0].t == Value::NUMBER) return a[0];
            std::string s = u::trim(str(0));
            std::replace(s.begin(), s.end(), ',', '.');
            char *end = nullptr;
            double v = strtod(s.c_str(), &end);
            return s.empty() || *end || !std::isfinite(v) ? Value() : num(v);
        }
        case ROUND: {
            double k = std::pow(10, a.size() > 1 ? std::min(12.0, std::max(0.0, want_number(a[1]))) : 0);
            return num(std::round(want_number(a[0]) * k) / k);
        }
        case FLOOR: return num(std::floor(want_number(a[0])));
        case ABS: return num(std::fabs(want_number(a[0])));
        case SQRT:
            if (want_number(a[0]) < 0) fail(u::tr("Não existe raiz quadrada de número negativo."));
            return num(std::sqrt(a[0].n));
        case RANDOM: {
            double x = std::ceil(want_number(a[0])), y = std::floor(want_number(a[1]));
            uint32_t r;
            sys_getrandom(&r, sizeof r);
            return num(y < x ? x : x + std::floor((double)r / 4294967296.0 * (y - x + 1)));
        }
        case TIME: return text(u::time_string(time(nullptr), "%H:%M"));
        case DATE: return text(u::time_string(time(nullptr), "%Y-%m-%d"));
        case SECONDS: return num((double)time(nullptr));
        case MESSAGE: notice = str(0).substr(0, 500); return Value();
        case VIBRATE: {
            int r = u::write_file("/dev/vibrator", number_text(a.empty() ? 200 : std::min(5000.0, std::max(1.0, std::floor(want_number(a[0]))))));
            return r < 0 ? denied(r, "vibração") : Value();
        }
        case LOCATION: {
            std::string d;
            int r = u::read_file("/dev/location", d);
            auto f = u::split_ws(d);
            if (r < 0 || f.size() < 2) return denied(r, "localização");
            return list({num(atof(f[0].c_str())), num(atof(f[1].c_str()))});
        }
        case FETCH: {
            char *d = nullptr;
            size_t len = 0;
            int r = sys_net_fetch(str(0).c_str(), &d, &len);
            if (r == -EHOSTUNREACH) notice = u::tr("O firewall bloqueou este endereço. Libere no Terminal com: sudo fw allow <endereço>");
            if (r < 0) return denied(r, "rede");
            std::string s(d ? d : "", std::min(len, MAX_TEXT));
            free(d);
            return text(s);
        }
        case BATTERY: {
            std::string c;
            return u::read_file("/sys/class/power_supply/battery/capacity", c) < 0 ? Value() : num(atof(c.c_str()));
        }
        case SORT: {
            auto v = want_list(a[0]).l;
            std::stable_sort(v.begin(), v.end(), [](const Value &x, const Value &y) {
                if (x.t != y.t) return x.t < y.t;
                return x.t == Value::TEXT ? u::lower(x.d->s) < u::lower(y.d->s) : x.t != Value::LIST && x.n < y.n;
            });
            return list(std::move(v));
        }
        case PART: {
            double from = std::max(1.0, want_number(a[1])), to = want_number(a[2]);
            if (a[0].t == Value::LIST) {
                std::vector<Value> v;
                for (size_t i = 0; i < a[0].d->l.size(); i++)
                    if ((double)i + 1 >= from && (double)i + 1 <= to) v.push_back(a[0].d->l[i]);
                return list(std::move(v));
            }
            std::string s = str(0), o;
            double at = 1;
            for (size_t i = 0, e; i < s.size() && at <= to; i = e, at++) {
                e = step(s, i);
                if (at >= from) o.append(s, i, e - i);
            }
            return text(o);
        }
        case POSITION: {
            if (a[0].t == Value::LIST) {
                for (size_t i = 0; i < a[0].d->l.size(); i++)
                    if (same(a[0].d->l[i], a[1])) return num((double)i + 1);
                return num(0);
            }
            std::string s = str(0);
            size_t f = s.find(str(1));
            return num(f == std::string::npos ? 0 : (double)letters(s.substr(0, f)) + 1);
        }
        case FN_COUNT: break;
        }
        return Value();
    }
};

void run(int64_t win, const std::string &exe, const std::string &pkg) {
    char here;
    g_stack = &here;
    g_memory = 0;
    Machine m;
    m.win = win;
    m.exe = exe;
    m.pkg = pkg;
    try {
        std::string raw;
        int r = u::read_file(exe, raw);
        if (r < 0) fail(u::strerr(r));
        m.p.load(raw);
        m.run();
    } catch (const Killed &) {
    } catch (const Failure &f) {
        m.stopped(f.text);
    } catch (const std::bad_alloc &) {
        m.stopped(u::tr("O aplicativo usou memória demais. Veja se uma lista ou um texto cresce sem parar."));
    }
}

}  // namespace

// Started by the window system with the window number; in the Terminal it asks for a window.
int cmd_appvm(int argc, char **argv) {
    char exe[SHIELD_PATH_MAX], pkg[64];
    sys_exe(exe, sizeof exe, pkg, sizeof pkg);
    int64_t win = argc > 1 ? strtoll(argv[1], nullptr, 10) : 0;
    if (!appwin::attach(win)) {
        int r = sys_open_window(exe);
        if (r < 0) u::err("Este aplicativo precisa da interface gráfica.\n");
        return r < 0;
    }
    run(win, exe, pkg);
    appwin::finish(win);
    return 0;
}
