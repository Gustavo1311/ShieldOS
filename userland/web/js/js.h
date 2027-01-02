// Véu: a small JavaScript interpreter, written from scratch. It understands most of ES5 plus let/const,
// arrow functions, classes, template strings, destructuring, spread, optional chaining, async/await and modules
// (import/export), generators and async functions that really stop at yield and await (each on a stack of its own),
// ArrayBuffer, typed arrays and DataView. Network (fetch, XMLHttpRequest) and storage (cookies, localStorage) exist only when the
// browser gives them (Page::fetch, Page::store): with "JavaScript com restrição" a script can change the page, but
// cannot send what it sees anywhere or remember you. No WebSocket, indexedDB or canvas.
#pragma once
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "../dom.h"
#include "../net.h"

namespace web {
namespace js {

#define SYM_MARK "\xff@@"  // start of the strings that stand for symbols

// UTF-8 for a JS string: like append_utf8, except that U+0000 stays a NUL byte (JS strings may hold it)
inline void js_utf8(std::string &o, uint32_t cp) {
    if (cp == 0) o += '\0';
    else append_utf8(o, cp);
}

struct Obj;
struct Env;
struct Ast;
struct Coro;  // a function body on a stack of its own (generators, async functions): it stops at yield and await

struct Value {
    enum T : uint8_t { Undef, Null, Bool, Num, Str, Object } t = Undef;
    bool b = false;
    double n = 0;
    std::shared_ptr<const std::string> s;
    Obj *o = nullptr;

    Value() {}
    static Value null() {
        Value v;
        v.t = Null;
        return v;
    }
    // a hole of an array (Array(3), [, 1], a[9] = x past the end, delete a[0]): reads as undefined, but "in",
    // hasOwnProperty, Object.keys and for...in skip it
    static Value hole() {
        Value v;
        v.b = true;
        return v;
    }
    bool is_hole() const { return t == Undef && b; }
    Value(bool x) : t(Bool), b(x) {}
    Value(double x) : t(Num), n(x) {}
    Value(int x) : t(Num), n(x) {}
    Value(const std::string &x) : t(Str), s(std::make_shared<const std::string>(x)) {}
    Value(const char *x) : t(Str), s(std::make_shared<const std::string>(x)) {}
    Value(Obj *x) : t(x ? Object : Null), o(x) {}
    bool undef() const { return t == Undef; }
    bool nullish() const { return t == Undef || t == Null; }
    bool obj() const { return t == Object; }
    const std::string &str() const {
        static const std::string empty;
        return s ? *s : empty;
    }
};

class Engine;
using Native = std::function<Value(Engine &, Value self, std::vector<Value> &args)>;

enum class Kind : uint8_t { Plain, Array, Function, Error, Date, RegExp, Map, Set, Dom, Accessor, Arguments, Buffer, Typed, DataView };
// the item of a typed array (Obj::elem)
enum TypedKind : uint8_t { T_NONE, T_I8, T_U8, T_U8C, T_I16, T_U16, T_I32, T_U32, T_F32, T_F64 };

struct Regex;

// what only some objects need (functions, regular expressions, accessors, buffers...), apart: an object of a page
// costs less (an app makes hundreds of thousands of them, most plain objects and arguments, before they are collected)
struct ObjExtra {
    Native native;
    Value bound_this;  // arrow functions keep the "this" of where they were made; bound functions too
    bool has_bound = false;
    std::vector<Value> bound_args;
    // native functions: the objects their C++ code holds (a promise its resolve settles): the garbage collector
    // cannot see inside a C++ closure, so they are kept alive through here
    std::vector<Value> keep;
    Obj *home = nullptr;         // methods: the object they belong to (for super)
    const Ast *fields = nullptr; // classes: the class body (instance fields)
    std::shared_ptr<Regex> re;
    Obj *getter = nullptr, *setter = nullptr;  // Accessor
    Coro *coro = nullptr;        // generators: their body, stopped where it yielded
    std::shared_ptr<std::vector<uint8_t>> bytes;  // ArrayBuffer and its views: the bytes (shared by the views)
};

struct Obj {
    Kind kind = Kind::Plain;
    bool marked = false, frozen = false;
    bool prelude = false;  // a function the engine itself defined in JavaScript (veu:dom...): not listed by for...in
    // the keys made not enumerable (Object.defineProperty without enumerable: true): not listed by for...in,
    // Object.keys, Object.assign, JSON; made only when there is one
    std::unique_ptr<std::unordered_set<std::string>> hidden;
    bool is_hidden(const std::string &k) const { return hidden && hidden->count(k); }
    void hide(const std::string &k, bool h) {
        if (h) {
            if (!hidden) hidden.reset(new std::unordered_set<std::string>());
            hidden->insert(k);
        } else if (hidden) hidden->erase(k);
    }
    Obj *proto = nullptr;
    std::unordered_map<std::string, Value> props;
    std::vector<std::string> order;  // insertion order of props
    std::vector<Value> arr;          // Array items; Map keys and values in pairs; Set items
    // functions
    const Ast *fn = nullptr;
    Env *scope = nullptr;
    bool arrow = false, is_class = false, derived = false;
    Obj *target = nullptr;      // bound functions: the original; classes: the parent class; proxies: what they stand for
    Obj *handler = nullptr;     // proxies: the object with their traps (get, set, has, apply...)
    // others
    Node *node = nullptr;  // Dom
    double num = 0;              // Date: milliseconds; RegExp: lastIndex
    std::string name;            // functions: their name; errors: their type
    uint32_t offset = 0, length = 0;              // views: where they start in the bytes and how many items
    uint8_t elem = 0;                             // views: the kind of item (TypedKind), 0 for an ArrayBuffer
    std::unique_ptr<ObjExtra> ex;
    ObjExtra &x() {  // to write (made the first time)
        if (!ex) ex.reset(new ObjExtra());
        return *ex;
    }
    const ObjExtra &xr() const {  // to read: nothing made
        static const ObjExtra none;
        return ex ? *ex : none;
    }
};

struct Env {
    bool marked = false, captured = false;  // captured: a closure or class keeps it, so it outlives its call
    std::unordered_map<std::string, Value> vars;
    Env *parent = nullptr;
    bool function_scope = false, has_this = false;
    Value this_val;
    Obj *func = nullptr;      // the function running in this scope (for super and new.target)
    Obj *with = nullptr;      // with (obj): its properties are names here
    Value new_target;
};

struct Ast {
    enum Type : uint8_t {
        // expressions
        Num, Str, Template, Regex, Ident, This, Super, Array, Object, Func, Arrow, Class, Member, Index, Call, New, Unary, Update, Binary, Logical,
        Assign, Cond, Seq, Spread, OptChain, Hole, TaggedTemplate,
        // statements
        Program, Var, Block, If, For, ForIn, ForOf, While, DoWhile, Break, Continue, Return, Throw, Try, Switch, Case, ExprStmt, Empty, FuncDecl,
        ClassDecl, Labeled, With,
        // patterns
        ArrayPat, ObjectPat, AssignPat, RestElem, Prop,
    } type;
    // the small fields together, after the type: a page's scripts make over a million nodes
    bool flag = false, flag2 = false;     // optional calls, prefix/postfix, computed keys, getters...
    bool async_fn = false;                // async functions: they answer a Promise
    bool generator = false;               // function*: run to the end at the call, what it yields kept in order
    bool strict = false;                  // functions: strict mode ("use strict", classes, modules): a call without an object gets undefined as this, not window
    int16_t kind = 0;                     // var=0 let=1 const=2; property kind 0 value 1 get 2 set 3 method; static members
    std::string s;  // names, operators, string values
    double n = 0;
    std::vector<std::unique_ptr<Ast>> k;  // children
    int line = 0;
    int pos = 0;  // where it starts in the source
    Ast(Type t) : type(t) {}
    Ast *add(Ast *c) {
        k.emplace_back(c);
        return c;
    }
};

struct SyntaxError {
    std::string message;
    int line;
};

// parses a whole script; throws SyntaxError
std::unique_ptr<Ast> parse(const std::string &source);
// a module: import and export become calls of __import and getters on __exports (see Engine::run_module)
std::unique_ptr<Ast> parse_module(const std::string &source);

// thrown values and stops
struct Thrown {
    Value v;
};
struct Abort {
    std::string why;  // "steps", "memory"
};

struct Limits {
    long steps = 50000000;       // per script or event
    size_t memory = 64u << 20;   // bytes, roughly
    int timers = 200;
};

// what the page around the scripts provides
struct Page {
    Document *doc = nullptr;
    std::string url;
    std::function<void(const std::string &)> log;               // console.log
    std::function<void(const std::string &)> alert;             // alert()
    std::function<void(const std::string &)> navigate;          // location.href = ...
    std::function<void()> changed;                               // the document was changed
    std::function<bool()> slow;                                  // a long script, every ~2 million steps: false stops it
    std::function<std::string(const std::string &)> resolve;   // relative address -> absolute
    std::function<void(int)> history;                           // history.back(): -1, forward: 1
    std::function<void(const std::string &)> open_window;       // window.open(url): the browser decides (no pop-ups by itself)
    // JavaScript com restrição (Véu): passwords read empty and the clock only says the second; the browser also
    // keeps scripts of other sites out and lets a page move only after a tap
    bool restricted = false;
    // given only with the full JavaScript: without them, fetch, XMLHttpRequest, localStorage, sessionStorage and
    // document.cookie do not exist (typeof gives "undefined")
    std::function<Response(Request &)> fetch;                         // fetch and XMLHttpRequest
    std::function<bool(const std::string &url, std::string &code)> load_module;  // import: the code of a module
    std::function<std::string()> cookie_get;                          // document.cookie
    std::function<void(const std::string &)> cookie_set;
    std::function<void(const std::string &key, const std::string *value)> store;  // localStorage changed (null: removed; "" key: all)
    std::vector<std::pair<std::string, std::string>> local;           // localStorage when the page opens
    bool storage = false;                                             // localStorage and sessionStorage
    // frames (Véu loads each <iframe> as a page of its own): postMessage goes through the browser, which checks
    // the target origin and hands it to the other page as a JSON text
    bool framed = false;                                                          // this page is in a frame: window.parent is the page around it
    std::function<void(const std::string &json, const std::string &target)> post_parent;        // parent.postMessage
    std::function<void(Node *, const std::string &json, const std::string &target)> post_frame;  // iframe.contentWindow.postMessage
};

class Engine {
public:
    explicit Engine(const Page &page, const Limits &limits = Limits());
    ~Engine();
    Node *current_script = nullptr;  // the <script> running now: document.currentScript

    // runs a script; false and the error when it failed (the page goes on either way)
    bool run(const std::string &source, const std::string &name, std::string *error = nullptr);
    // runs a module (<script type="module">, import): its exports go to ns
    bool run_module(const std::string &source, const std::string &url, Obj *ns, std::string *error = nullptr);
    // await: runs what is due (promise callbacks, network answers) until p settles; false if it is still pending
    bool settle(Obj *p);
    // a promise already settled, for async functions
    Value resolve_promise(const Value &v);
    Value reject_promise(const Value &v);
    // events from the page: false when a script called preventDefault()
    bool dispatch(Node *target, const std::string &type, bool bubbles = true);
    // a message of postMessage for this page: from itself (0), the page around it (1) or the frame of that <iframe> (2);
    // the "message" event fires after what runs now, with the data of the JSON text
    void deliver_message(const std::string &json, const std::string &origin, int from, Node *frame = nullptr);
    // the parser "inserted" n now (Véu reads the whole page before its scripts): MutationObservers hear of it
    void node_parsed(Node *n);
    // timers due at now (milliseconds since the engine started); returns ms until the next one, or -1
    long run_timers(long now_ms);
    long now() const;
    void collect();           // garbage collection, between scripts
    void collect_if_grown();  // collect only when much was made since the last time (between scripts, often)
    size_t live_after = 0;    // objects and environments the last collect kept
    bool dirty = false;  // the document changed since the last check
    std::string last_error;
    size_t heap_size() const { return objs.size() + envs.size(); }
    size_t coroutines() const { return coros.size(); }  // bodies stopped at a yield or an await, alive now
    int trace_caught = 0;  // js_report: how many errors caught by the scripts (try/catch) still go to the log

    // ----- used by the builtins -----
    Obj *make(Kind k = Kind::Plain, Obj *proto = nullptr);
    Obj *make_array(const std::vector<Value> &items = {});
    Obj *make_function(const std::string &name, Native f, int length = 0);
    Value make_error(const std::string &type, const std::string &message);
    [[noreturn]] void throw_error(const std::string &type, const std::string &message);
    Value get(const Value &obj, const std::string &key);
    void set(const Value &obj, const std::string &key, const Value &v);
    void define(Obj *o, const std::string &key, const Value &v);  // own data property
    bool has(const Value &obj, const std::string &key);
    bool remove(Obj *o, const std::string &key);
    std::vector<std::string> keys(Obj *o, bool only_enumerable = true);
    std::vector<std::string> copy_keys(Obj *o);  // Object.assign, {...o}: the enumerable keys and the symbols
    Value call(const Value &fn, const Value &self, std::vector<Value> args);
    Value construct(const Value &fn, std::vector<Value> args, const Value &new_target = Value());
    std::vector<Value> iterate(const Value &v);  // the items of an iterable (for...of, spread, Array.from)
    std::string to_string(const Value &v);
    double to_number(const Value &v);
    bool truthy(const Value &v) const;
    Value to_primitive(const Value &v, bool prefer_string = false);
    Obj *to_object(const Value &v);
    std::string type_of(const Value &v) const;
    bool strict_equal(const Value &a, const Value &b) const;
    bool loose_equal(const Value &a, const Value &b);
    bool callable(const Value &v) const;
    std::string json(const Value &v, const std::string &indent = "");
    Value parse_json(const std::string &text);
    Value wrap(Node *n);  // the script object of a document node
    Node *node_of(const Value &v) const;
    void step(long n = 1);
    void account(size_t bytes);

    Obj *global = nullptr, *object_proto = nullptr, *function_proto = nullptr, *array_proto = nullptr, *string_proto = nullptr, *number_proto = nullptr,
        *boolean_proto = nullptr, *error_proto = nullptr, *regexp_proto = nullptr, *date_proto = nullptr, *map_proto = nullptr, *set_proto = nullptr,
        *node_proto = nullptr, *event_proto = nullptr, *document_proto = nullptr, *style_proto = nullptr, *tokens_proto = nullptr,
        *dataset_proto = nullptr, *location_proto = nullptr, *generator_proto = nullptr, *buffer_proto = nullptr, *dataview_proto = nullptr,
        *list_iter_proto = nullptr, *symbol_proto = nullptr;  // what keys(), values() and entries() answer: an array of the items that is also an iterator
    Obj *typed_protos[10] = {};  // Int8Array.prototype ... Float64Array.prototype, by TypedKind
    // an inline handler (onclick="...") as a function with the parameter "event"
    Value compile_handler(const std::string &code);
    long changes = 0;
    std::string ready_state = "complete";  // document.readyState: loading while the scripts of the page run        // how many times scripts changed the document
    bool observing = false;  // a MutationObserver observes something: the DOM tells it what changed
    bool any_with = false;  // a with ran: the names are looked up in its objects too
    Value eval_code(const std::string &source);  // eval and new Function (not with restricted)
    Page page;
    Limits limits;

    // event listeners: node (or nullptr for window) -> type -> functions
    struct Listener {
        std::string type;
        Value fn;
        bool once = false;
    };
    std::unordered_map<Node *, std::vector<Listener>> listeners;
    std::vector<Listener> window_listeners;
    struct Timer {
        long id, at, every;
        Value fn;
        std::vector<Value> args;
    };
    std::vector<Timer> timers;
    long next_timer = 1;

private:
    friend class Interp;
    friend struct CoroRun;
    friend struct Pin;
    std::vector<Obj *> objs;
    std::vector<Env *> envs;
    // where new environments go: the engine's, or the list of the coroutine running now (its frames free them in
    // the order they were made, like the engine's frames do with this one)
    std::vector<Env *> *env_list = &envs;
    long stack_limit = 640 * 1024;  // how deep the stack of a script may go from stack_base
    std::vector<Coro *> coros;      // alive (not finished)
    Coro *running = nullptr;        // the coroutine running now, nullptr: the stack of the process
    std::vector<std::unique_ptr<Ast>> programs;  // kept: functions point inside them
    std::vector<Obj *> wrappers;                 // node->js_id - 1
    // arguments objects of calls that returned and that nothing else could hold (see Interp::args_stay): used
    // again by the next call, not left to the collector (an app makes hundreds of thousands in one script)
    std::vector<Obj *> spare_args;
    std::unordered_map<const Ast *, uint8_t> info;  // facts about functions and blocks, worked out once
    long steps = 0;
    long slow_at = 0;  // the steps when page.slow was last called
    size_t memory = 0;
    long long started_ms = 0;
    const char *stack_base = nullptr;  // where the running script entered (processes: 8 MB of stack, 2 MB in 32 bits)
    friend struct StackBase;
    Env *top = nullptr;
    void mark(Obj *o);
    void mark(Env *e);
    void mark(const Value &v);
    void setup_builtins();
    void setup_dom();
    Env *new_env(Env *parent);
    Value eval_program(const Ast *program);
    void reset_counters();
};

// marks where a script starts using the stack (run, dispatch, run_timers)
long stack_room(const char *here);
// symbols are strings SYM_MARK "name" (well-known), SYM_MARK "symbol:description:N" and SYM_MARK "symbol.for:key" here;
// the byte 0xFF never appears in UTF-8, so no string of a page ("@@redux/INIT...") is taken for a symbol
inline bool is_symbol(const Value &v) { return v.t == Value::Str && v.str().size() > 3 && v.str().compare(0, 3, SYM_MARK) == 0; }
bool index_key(const std::string &k, size_t &i);  // "0", "12": an array index
std::string symbol_description(const std::string &s);  // how much of the thread's stack is left below here, less a margin

struct StackBase {
    Engine &e;
    bool mine;
    StackBase(Engine &engine) : e(engine), mine(!engine.stack_base) {
        char here;
        if (mine) {
            e.stack_base = &here;
            e.stack_limit = stack_room(&here);
        }
    }
    ~StackBase() {
        if (mine) e.stack_base = nullptr;
    }
};

// numbers from scripts to C++ integers without undefined behavior: NaN is 0, the rest is clamped
inline long to_long(double d) {
    if (!(d == d)) return 0;
    if (d > 2000000000.0) return 2000000000L;
    if (d < -2000000000.0) return -2000000000L;
    return (long)d;
}
inline uint32_t to_u32(double d) {  // ToUint32
    if (!(d == d) || d > 1.8e19 || d < -1.8e19) return 0;
    double m = __builtin_fmod(__builtin_trunc(d), 4294967296.0);
    if (m < 0) m += 4294967296.0;
    return (uint32_t)m;
}

// ----- regular expressions (js/regex.cpp) -----
struct Regex {
    std::string source, flags;
    bool global = false, icase = false, multiline = false, sticky = false, dotall = false;
    struct Node;
    std::shared_ptr<Node> root;
    int groups = 0;
    std::vector<std::string> names;  // named groups, index = group number - 1
};
// ----- the stack switch (js/coro.cpp) -----
bool coro_supported();
void *coro_first_sp(char *base, size_t size, void (*fn)(void *), void *arg);
void coro_switch(void **save, void *to);

std::shared_ptr<Regex> compile_regex(const std::string &source, const std::string &flags, std::string *error);
// match at or after "from" (in bytes); caps: start and end of the match and each group, -1 when not taken
bool regex_exec(const Regex &re, const std::string &s, size_t from, std::vector<long> &caps, long *budget);

}  // namespace js
}  // namespace web
