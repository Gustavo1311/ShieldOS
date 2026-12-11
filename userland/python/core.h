// Shield OS - Python: what the parts of the interpreter share (objects, syntax tree, the interpreter).
#pragma once
#include "py.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <random>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace py {

class Interp;

// ================= objects =================

enum class T : uint8_t {
    None, Bool, Int, Float, Str, List, Tuple, Dict, Set, Range, Slice, Func, Builtin, Class, Instance, Method,
    Module, Iter, Property, StaticMethod, ClassMethod, File, Super, View, NotImpl, Ellipsis
};

struct Obj {
    T t;
    explicit Obj(T t) : t(t) {}
    virtual ~Obj() = default;
};
using V = std::shared_ptr<Obj>;

struct IntO : Obj {
    int64_t v;
    explicit IntO(int64_t v) : Obj(T::Int), v(v) {}
};
struct FloatO : Obj {
    double v;
    explicit FloatO(double v) : Obj(T::Float), v(v) {}
};
struct BoolO : Obj {
    bool v;
    explicit BoolO(bool v) : Obj(T::Bool), v(v) {}
};
struct StrO : Obj {
    std::string s;
    // where each character starts, made only when a string with accents is indexed
    mutable int ascii = -1;
    mutable std::vector<uint32_t> offs;
    explicit StrO(std::string s) : Obj(T::Str), s(std::move(s)) {}
    size_t chars() const;                 // the length in characters (code points)
    std::string at(size_t i) const;       // character i
    std::string sub(size_t from, size_t to) const;  // characters [from, to)
    bool is_ascii() const;
};
struct ListO : Obj {
    std::vector<V> v;
    ListO() : Obj(T::List) {}
    explicit ListO(std::vector<V> v) : Obj(T::List), v(std::move(v)) {}
};
struct TupleO : Obj {
    std::vector<V> v;
    TupleO() : Obj(T::Tuple) {}
    explicit TupleO(std::vector<V> v) : Obj(T::Tuple), v(std::move(v)) {}
};

// the table of dict and set: kept in the order of insertion, found by the hash
struct Dict {
    struct Entry {
        V k, v;
        int64_t h;
    };
    std::vector<Entry> items;  // the key is empty where something was removed
    std::unordered_multimap<int64_t, size_t> index;
    size_t live = 0;
    size_t size() const { return live; }
    size_t find(Interp &in, const V &key, int64_t h) const;
    V get(Interp &in, const V &key) const;  // empty when it is not there
    bool has(Interp &in, const V &key) const { return (bool)get(in, key); }
    void set(Interp &in, const V &key, const V &val);
    bool erase(Interp &in, const V &key);
    void clear();
    void compact();
    // the live entries in order (copied: the loop may change the table)
    std::vector<std::pair<V, V>> entries() const;
};
struct DictO : Obj {
    Dict d;
    DictO() : Obj(T::Dict) {}
};
struct SetO : Obj {
    Dict d;  // the values are not used
    SetO() : Obj(T::Set) {}
};
struct RangeO : Obj {
    int64_t start, stop, step;
    RangeO(int64_t a, int64_t b, int64_t c) : Obj(T::Range), start(a), stop(b), step(c) {}
    int64_t len() const;
};
struct SliceO : Obj {
    V start, stop, step;
    SliceO(V a, V b, V c) : Obj(T::Slice), start(std::move(a)), stop(std::move(b)), step(std::move(c)) {}
};

struct FuncInfo;
struct Scope {
    std::unordered_map<std::string, V> vars;
    std::shared_ptr<Scope> parent;
    const FuncInfo *code = nullptr;  // the function (or class body, comprehension) it is the scope of; null: a module
    bool is_class = false, is_comp = false;
    std::weak_ptr<Obj> klass;        // a class body: the class being made
    std::string module_name;         // the module scope: the name of its module
};
using ScopeP = std::shared_ptr<Scope>;

struct FuncInfo;
struct ClassO;

struct FuncO : Obj {
    std::shared_ptr<FuncInfo> info;
    std::vector<V> defaults;  // of each normal parameter (empty: none)
    std::unordered_map<std::string, V> kwdefaults;
    ScopeP closure, globals;
    std::string name, qualname;
    std::weak_ptr<Obj> owner;  // the class it was written in (for super() without arguments)
    std::unordered_map<std::string, V> attrs;
    FuncO() : Obj(T::Func) {}
};

struct Args {
    std::vector<V> pos;
    std::vector<std::pair<std::string, V>> kw;
    Args() = default;
    Args(std::vector<V> p) : pos(std::move(p)) {}
    V kwarg(const std::string &name);  // takes it out of kw; empty when absent
};
using Native = std::function<V(Interp &, Args &)>;

struct BuiltinO : Obj {
    std::string name;
    Native fn;
    V self;  // bound: self goes before the arguments
    BuiltinO(std::string n, Native f, V s = nullptr) : Obj(T::Builtin), name(std::move(n)), fn(std::move(f)), self(std::move(s)) {}
};

struct ClassO : Obj {
    std::string name;
    std::vector<V> bases;
    std::vector<ClassO *> mro;  // this one first; kept alive by bases
    std::unordered_map<std::string, V> dict;
    T builtin = T::Instance;   // the kind of its instances, for the built-in types
    bool exc = false;          // BaseException or a subclass
    Native ctor;               // the built-in types are made by this
    ClassO() : Obj(T::Class) {}
    V lookup(const std::string &n) const;  // in the class and its bases, in order
    bool is_sub(const ClassO *other) const;
};

struct TB {
    std::string file, func;
    int line;
};

// the attributes of an object, in the order they were set (like the __dict__ of CPython)
struct AttrMap {
    using Item = std::pair<std::string, V>;
    std::vector<Item> items;
    std::unordered_map<std::string, size_t> index;
    using iterator = std::vector<Item>::iterator;
    iterator begin() { return items.begin(); }
    iterator end() { return items.end(); }
    std::vector<Item>::const_iterator begin() const { return items.begin(); }
    std::vector<Item>::const_iterator end() const { return items.end(); }
    size_t size() const { return items.size(); }
    bool empty() const { return items.empty(); }
    size_t count(const std::string &k) const { return index.count(k); }
    iterator find(const std::string &k) {
        auto it = index.find(k);
        return it == index.end() ? items.end() : items.begin() + (long)it->second;
    }
    V &operator[](const std::string &k) {
        auto it = index.find(k);
        if (it != index.end()) return items[it->second].second;
        index[k] = items.size();
        items.push_back({k, nullptr});
        return items.back().second;
    }
    size_t erase(const std::string &k) {
        auto it = index.find(k);
        if (it == index.end()) return 0;
        items.erase(items.begin() + (long)it->second);
        index.clear();
        for (size_t i = 0; i < items.size(); i++) index[items[i].first] = i;
        return 1;
    }
    void clear() { items.clear(), index.clear(); }
};

struct InstO : Obj {
    V cls;
    AttrMap attrs;
    std::vector<TB> tb;  // exceptions: where they passed, innermost first
    explicit InstO(V c) : Obj(T::Instance), cls(std::move(c)) {}
    ClassO *klass() const { return (ClassO *)cls.get(); }
};
struct MethodO : Obj {
    V fn, self;
    MethodO(V f, V s) : Obj(T::Method), fn(std::move(f)), self(std::move(s)) {}
};
struct ModuleO : Obj {
    std::string name;
    ScopeP scope;
    explicit ModuleO(std::string n) : Obj(T::Module), name(std::move(n)), scope(std::make_shared<Scope>()) { scope->module_name = name; }
};
struct IterO : Obj {
    IterO() : Obj(T::Iter) {}
    virtual bool next(Interp &in, V &out) = 0;
    virtual const char *kind() const { return "iterator"; }
};
struct PropertyO : Obj {
    V fget, fset, fdel;
    PropertyO() : Obj(T::Property) {}
};
struct WrapO : Obj {  // staticmethod and classmethod
    V f;
    WrapO(T t, V f) : Obj(t), f(std::move(f)) {}
};
struct FileO : Obj {
    std::string path, mode, data, pending;
    size_t pos = 0;
    bool closed = false, writing = false, reading = false;
    Host *host = nullptr;
    FileO() : Obj(T::File) {}
    // like CPython, a file nobody refers to any more is written and closed
    ~FileO() override {
        if (host && writing && !closed && !pending.empty()) host->write_file(path, pending, true);
    }
};
struct SuperO : Obj {
    V cls, obj;
    SuperO(V c, V o) : Obj(T::Super), cls(std::move(c)), obj(std::move(o)) {}
};
struct ViewO : Obj {
    V dict;
    int kind;  // 0 keys, 1 values, 2 items
    ViewO(V d, int k) : Obj(T::View), dict(std::move(d)), kind(k) {}
};
struct SimpleO : Obj {  // None, NotImplemented, Ellipsis
    explicit SimpleO(T t) : Obj(t) {}
};

inline int64_t ival(const V &v) { return ((IntO *)v.get())->v; }
inline double fval(const V &v) { return ((FloatO *)v.get())->v; }
inline const std::string &sval(const V &v) { return ((StrO *)v.get())->s; }
inline std::vector<V> &lval(const V &v) { return ((ListO *)v.get())->v; }
inline std::vector<V> &tval(const V &v) { return ((TupleO *)v.get())->v; }
inline Dict &dval(const V &v) { return ((DictO *)v.get())->d; }
inline Dict &setval(const V &v) { return ((SetO *)v.get())->d; }

// ================= the syntax tree =================

enum Op {
    O_NONE, O_ADD, O_SUB, O_MUL, O_DIV, O_FLOORDIV, O_MOD, O_POW, O_MATMUL, O_LSHIFT, O_RSHIFT, O_AND, O_OR, O_XOR,
    O_NEG, O_POS, O_INVERT, O_NOT, O_LT, O_GT, O_EQ, O_NE, O_LE, O_GE, O_IN, O_NOTIN, O_IS, O_ISNOT, O_LAND, O_LOR
};

enum class K : uint8_t {
    // expressions
    Const, Name, Attr, Subscript, Slice, Call, BinOp, UnaryOp, BoolOp, Compare, IfExp, Lambda, List, Tuple, Dict, Set,
    ListComp, SetComp, DictComp, GenExp, CompFor, FStr, Formatted, Starred, NamedExpr,
    // statements
    ExprS, Assign, AugAssign, AnnAssign, If, While, For, Break, Continue, Pass, Return, FuncDef, ClassDef, Try, Handler,
    Raise, With, WithItem, Import, ImportFrom, Global, Nonlocal, Assert, Del
};

struct Node;
using NP = std::shared_ptr<Node>;

struct Node {
    K k;
    int line = 0, col = 0;
    int op = 0;
    std::string s;
    V v;
    NP a, b, c;
    std::vector<NP> xs, ys, zs, ws;
    std::vector<std::string> names, alias;
    std::vector<int> ops;
    std::shared_ptr<FuncInfo> fn;
    Node(K k, int line, int col) : k(k), line(line), col(col) {}
};

enum ParamKind { P_NORMAL, P_STAR, P_KWONLY, P_DSTAR };
struct Param {
    std::string name;
    NP def;
    ParamKind kind;
};

// a function, a lambda, a class body or a comprehension: its code and the names that are its own
struct FuncInfo {
    std::string name, filename;
    int line = 0;
    std::vector<Param> params;
    std::vector<NP> body;
    NP expr;  // the body of a lambda
    std::unordered_set<std::string> locals, globals, nonlocals;
    bool is_lambda = false, is_class = false, is_comp = false;
    int n_normal = 0, star = -1, dstar = -1;  // where *args and **kwargs are in params
};

struct SyntaxErr {
    std::string msg, filename;
    int line, col;
    bool incomplete;  // the input ended too early: the interactive mode asks for more
};

struct Token {
    enum Kind { Name, Number, String, Op, Newline, Indent, Dedent, End } t;
    std::string s;  // the name, the operator, the text of the string
    int line, col;
    bool is_float = false, fstr = false, raw = false, bytes = false;
    int64_t i = 0;
    double f = 0;
};

std::vector<Token> tokenize(const std::string &src, const std::string &filename);
std::vector<NP> parse_module(const std::string &src, const std::string &filename, Interp &in);
NP parse_expression(const std::string &src, const std::string &filename, int line, Interp &in);
std::string decode_escapes(const std::string &s, bool raw, const std::string &filename, int line);

// ================= the interpreter =================

struct PyErr {  // a Python exception in flight
    V exc;
};

enum Flow { F_NORMAL, F_BREAK, F_CONTINUE, F_RETURN };

struct Frame {
    ScopeP scope, globals;
    FuncInfo *code = nullptr;  // null for a module
    FuncO *fn = nullptr;
    V self_arg;                // the first argument (super() without arguments)
    std::string file;
    std::string name;
    int line = 0;
    V ret;
};

class Interp {
public:
    Interp(Host &host, const std::vector<std::string> &argv);
    ~Interp();
    Host &host;
    std::vector<std::string> argv;
    std::unordered_map<std::string, V> builtins;
    std::unordered_map<std::string, V> modules;
    std::unordered_map<std::string, std::vector<std::string>> sources;  // lines of each file, for tracebacks
    std::vector<Frame *> frames;
    std::vector<V> handling;  // exceptions being handled (raise without arguments)
    std::string out_buf;
    std::string script_dir;
    int depth = 0, max_depth = 1000;
    char *stack_limit = nullptr;
    std::mt19937_64 rng;
    std::vector<std::weak_ptr<FileO>> open_files;  // written when the program ends
    std::unordered_set<const Obj *> repr_busy;  // lists inside themselves: [...]

    V None, True, False, NotImpl, Ellipsis;
    V small_ints[262];
    V empty_str, empty_tuple;
    V t_object, t_type, t_int, t_float, t_bool, t_str, t_list, t_tuple, t_dict, t_set, t_none, t_range, t_slice,
        t_function, t_builtin, t_method, t_module, t_iter, t_property, t_staticmethod, t_classmethod, t_file, t_super,
        t_view, t_notimpl, t_ellipsis;
    std::unordered_map<std::string, V> exc;  // the built-in exceptions by name
    // methods of the built-in types: self, then the arguments
    std::unordered_map<int, std::unordered_map<std::string, Native>> methods;

    // ---- making objects
    V mk_int(int64_t v);
    V mk_float(double v) { return std::make_shared<FloatO>(v); }
    V mk_bool(bool v) { return v ? True : False; }
    V mk_str(std::string s);
    V mk_list(std::vector<V> v = {}) { return std::make_shared<ListO>(std::move(v)); }
    V mk_tuple(std::vector<V> v);
    V mk_dict() { return std::make_shared<DictO>(); }
    V mk_set() { return std::make_shared<SetO>(); }
    V mk_builtin(const std::string &name, Native fn, V self = nullptr) { return std::make_shared<BuiltinO>(name, std::move(fn), std::move(self)); }
    V mk_class(const std::string &name, std::vector<V> bases, T builtin = T::Instance);
    V mk_exc(const std::string &cls, const std::string &msg);
    V mk_exc(const V &cls, std::vector<V> args);

    // ---- errors
    [[noreturn]] void raise(const std::string &cls, const std::string &msg);
    [[noreturn]] void raise_v(const V &exc);
    [[noreturn]] void type_error(const std::string &msg) { raise("TypeError", msg); }
    [[noreturn]] void os_error(int err, const std::string &path);
    bool matches(const V &exc, const V &cls);  // except cls: (a class or a tuple of classes)
    void check_stack();

    // ---- the protocols
    V type_of(const V &v);
    ClassO *cls_of(const V &v) { return (ClassO *)type_of(v).get(); }
    std::string type_name(const V &v);
    bool isinstance(const V &v, const V &cls);
    bool truthy(const V &v);
    std::string str(const V &v);
    std::string repr(const V &v);
    std::string format(const V &v, const std::string &spec);
    int64_t hash(const V &v);
    bool eq(const V &a, const V &b);
    V compare(int op, const V &a, const V &b);
    bool less(const V &a, const V &b) { return truthy(compare(O_LT, a, b)); }
    V binop(int op, const V &a, const V &b, bool inplace = false);
    V unop(int op, const V &a);
    V getattr(const V &obj, const std::string &name);
    V getattr_opt(const V &obj, const std::string &name);  // empty when it has none (AttributeError only)
    void setattr(const V &obj, const std::string &name, const V &val);
    void delattr(const V &obj, const std::string &name);
    V getitem(const V &obj, const V &key);
    void setitem(const V &obj, const V &key, const V &val);
    void delitem(const V &obj, const V &key);
    V call(const V &f, Args &a);
    V call(const V &f, std::vector<V> pos = {});
    V call_method(const V &obj, const std::string &name, std::vector<V> pos = {});
    V special(const V &obj, const std::string &name);  // a method of the class of an instance, bound; empty if none
    V iter(const V &v);
    V mk_iter(std::function<bool(Interp &, V &)> next, const char *kind = "iterator");
    V bind(const V &attr, const V &obj);  // a function found in the class of obj, as obj.attr gives it
    bool next(const V &it, V &out);
    std::vector<V> to_vec(const V &iterable);
    int64_t len(const V &v);
    bool contains(const V &container, const V &item);
    int64_t to_int(const V &v, const char *what = nullptr);  // int, bool or __index__
    double to_float(const V &v);
    bool is_num(const V &v) const { return v->t == T::Int || v->t == T::Bool || v->t == T::Float; }
    void slice_indices(const SliceO *s, int64_t n, int64_t &start, int64_t &stop, int64_t &step);

    // ---- output
    void out(const std::string &s);
    void flush();

    // ---- running code
    V run_module_code(const std::vector<NP> &body, const std::shared_ptr<ModuleO> &mod, const std::string &file);
    V import(const std::string &name, int line);
    V eval(Node *n, Frame &f);
    Flow exec_block(const std::vector<NP> &body, Frame &f);
    Flow exec(Node *n, Frame &f);
    void assign(Node *target, const V &val, Frame &f);
    V call_function(FuncO *fn, Args &a, const V &fnref);
    V make_function(Node *n, const std::shared_ptr<FuncInfo> &info, Frame &f, const std::string &name);
    V make_class(Node *n, Frame &f);
    V lookup(const std::string &name, Frame &f, Node *at);
    void store(const std::string &name, const V &val, Frame &f);
    void erase_name(const std::string &name, Frame &f);
    V comprehension(Node *n, Frame &f);
    void print_exception(const V &exc);
    std::string exc_line(const V &exc);  // "ValueError: message"
    int exit_code(const V &exc);         // SystemExit: its code (printing a message if it is one)

    // ---- set up (builtins.cpp, modules.cpp)
    void init_types();
    void init_builtins();
    void init_methods();
    V builtin_module(const std::string &name);
    V new_file(const std::string &path, const std::string &mode);
    void close_file(FileO *f);
};

// helpers shared by the parts
std::string utf8_encode(uint32_t cp);
bool utf8_next(const std::string &s, size_t &i, uint32_t &cp);
std::string float_repr(double d);
std::string int_str(int64_t v);
std::string quote_str(const std::string &s);
std::string format_spec(Interp &in, const V &v, const std::string &spec);
std::string percent_format(Interp &in, const std::string &fmt, const V &args);
std::string str_format(Interp &in, const std::string &fmt, Args &a);
bool parse_int(const std::string &s, int base, int64_t &out, bool &overflow);
bool parse_float(const std::string &s, double &out);
int64_t floordiv_int(int64_t a, int64_t b);
int64_t mod_int(int64_t a, int64_t b);
double mod_float(double a, double b);
V json_module(Interp &in);

}  // namespace py
