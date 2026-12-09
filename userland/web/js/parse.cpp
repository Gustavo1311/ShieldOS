// Véu: JavaScript lexer and parser (recursive descent, precedence climbing for operators).
#include <algorithm>
#include <cmath>
#include <cstring>

#include "js.h"

namespace web {
namespace js {

namespace {

struct Tok {
    enum T : uint8_t { Num, Str, Template, Ident, Punct, Regex, End } t = End;
    std::string s;      // identifier, punctuator, string value, regex body
    std::string flags;  // regex flags
    double n = 0;
    bool nl = false;  // a line break before it
    int line = 1;
    std::vector<std::string> parts, exprs;  // template: cooked strings and expression sources
    std::vector<std::string> raws;
};


bool id_start(unsigned char c) { return isalpha(c) || c == '_' || c == '$' || c >= 0x80; }
bool id_part(unsigned char c) { return isalnum(c) || c == '_' || c == '$' || c >= 0x80; }

[[noreturn]] void error(const std::string &m, int line) { throw SyntaxError{m, line}; }

void utf8(std::string &o, uint32_t cp) { append_utf8(o, cp); }

class Lexer {
public:
    explicit Lexer(const std::string &s) : src(s) {}

    std::vector<Tok> all() {
        std::vector<Tok> v;
        for (;;) {
            Tok t = next(v.empty() ? nullptr : &v.back());
            v.push_back(t);
            if (t.t == Tok::End) break;
            if (v.size() > 2000000) error("script too long", line);
        }
        return v;
    }

private:
    const std::string &src;
    size_t i = 0;
    int line = 1;

    bool regex_allowed(const Tok *prev) {
        if (!prev) return true;
        if (prev->t == Tok::Num || prev->t == Tok::Str || prev->t == Tok::Template || prev->t == Tok::Regex) return false;
        if (prev->t == Tok::Ident) {
            static const char *words[] = {"return", "typeof", "instanceof", "in", "of", "new", "delete", "void", "throw", "case", "do", "else", "yield", "await"};
            for (auto w : words)
                if (prev->s == w) return true;
            return false;
        }
        return !(prev->s == ")" || prev->s == "]" || prev->s == "}");
    }

    uint32_t escape(std::string &out) {
        // after the backslash
        if (i >= src.size()) return 0;
        char c = src[i++];
        switch (c) {
            case 'n': out += '\n'; return 0;
            case 't': out += '\t'; return 0;
            case 'r': out += '\r'; return 0;
            case 'b': out += '\b'; return 0;
            case 'f': out += '\f'; return 0;
            case 'v': out += '\v'; return 0;
            case '0':
                if (i < src.size() && isdigit((unsigned char)src[i])) break;
                out += '\0';
                return 0;
            case '\r':
                if (i < src.size() && src[i] == '\n') i++;
                line++;
                return 0;
            case '\n': line++; return 0;
            case 'x': {
                if (i + 2 > src.size()) error("bad escape", line);
                uint32_t v = (uint32_t)strtoul(src.substr(i, 2).c_str(), nullptr, 16);
                i += 2;
                utf8(out, v);
                return 0;
            }
            case 'u': {
                uint32_t v;
                if (i < src.size() && src[i] == '{') {
                    size_t e = src.find('}', i);
                    if (e == std::string::npos) error("bad escape", line);
                    v = (uint32_t)strtoul(src.substr(i + 1, e - i - 1).c_str(), nullptr, 16);
                    i = e + 1;
                } else {
                    if (i + 4 > src.size()) error("bad escape", line);
                    v = (uint32_t)strtoul(src.substr(i, 4).c_str(), nullptr, 16);
                    i += 4;
                    // surrogate pairs written as two escapes
                    if (v >= 0xD800 && v < 0xDC00 && i + 6 <= src.size() && src[i] == '\\' && src[i + 1] == 'u') {
                        uint32_t lo = (uint32_t)strtoul(src.substr(i + 2, 4).c_str(), nullptr, 16);
                        if (lo >= 0xDC00 && lo < 0xE000) {
                            v = 0x10000 + ((v - 0xD800) << 10) + (lo - 0xDC00);
                            i += 6;
                        }
                    }
                }
                utf8(out, v);
                return 0;
            }
            default: break;
        }
        out += c;
        return 0;
    }

    Tok next(const Tok *prev) {
        Tok t;
        // spaces and comments
        for (;;) {
            if (i >= src.size()) break;
            char c = src[i];
            if (c == '\n') {
                line++;
                t.nl = true;
                i++;
            } else if (c == ' ' || c == '\t' || c == '\r' || c == '\f' || c == '\v') i++;
            else if ((unsigned char)c == 0xE2 && i + 2 < src.size() && (unsigned char)src[i + 1] == 0x80 && ((unsigned char)src[i + 2] == 0xA8 || (unsigned char)src[i + 2] == 0xA9)) {
                i += 3;
                t.nl = true;
            } else if ((unsigned char)c == 0xC2 && i + 1 < src.size() && (unsigned char)src[i + 1] == 0xA0) i += 2;
            else if ((unsigned char)c == 0xEF && i + 2 < src.size() && (unsigned char)src[i + 1] == 0xBB && (unsigned char)src[i + 2] == 0xBF) i += 3;
            else if (c == '/' && i + 1 < src.size() && src[i + 1] == '/') {
                while (i < src.size() && src[i] != '\n') i++;
            } else if (c == '/' && i + 1 < src.size() && src[i + 1] == '*') {
                size_t e = src.find("*/", i + 2);
                if (e == std::string::npos) error("unterminated comment", line);
                for (size_t k = i; k < e; k++)
                    if (src[k] == '\n') {
                        line++;
                        t.nl = true;
                    }
                i = e + 2;
            } else if (c == '<' && src.compare(i, 4, "<!--") == 0) {
                while (i < src.size() && src[i] != '\n') i++;
            } else if (c == '-' && (t.nl || !prev) && src.compare(i, 3, "-->") == 0) {
                while (i < src.size() && src[i] != '\n') i++;
            } else break;
        }
        t.line = line;
        if (i >= src.size()) {
            t.t = Tok::End;
            return t;
        }
        unsigned char c = (unsigned char)src[i];
        if (id_start(c) || c == '\\') {
            size_t s = i;
            while (i < src.size() && (id_part((unsigned char)src[i]))) i++;
            t.t = Tok::Ident;
            t.s = src.substr(s, i - s);
            return t;
        }
        if (isdigit(c) || (c == '.' && i + 1 < src.size() && isdigit((unsigned char)src[i + 1]))) {
            t.t = Tok::Num;
            size_t s = i;
            if (c == '0' && i + 1 < src.size() && strchr("xXoObB", src[i + 1])) {
                int base = tolower(src[i + 1]) == 'x' ? 16 : tolower(src[i + 1]) == 'o' ? 8 : 2;
                i += 2;
                double v = 0;
                while (i < src.size() && (isxdigit((unsigned char)src[i]) || src[i] == '_')) {
                    if (src[i] != '_') {
                        int d = isdigit((unsigned char)src[i]) ? src[i] - '0' : tolower(src[i]) - 'a' + 10;
                        if (d >= base) error("bad number", line);
                        v = v * base + d;
                    }
                    i++;
                }
                if (i < src.size() && src[i] == 'n') i++;  // BigInt literals: read as numbers
                t.n = v;
                return t;
            }
            while (i < src.size() && (isdigit((unsigned char)src[i]) || src[i] == '.' || src[i] == '_')) i++;
            if (i < src.size() && (src[i] == 'e' || src[i] == 'E')) {
                i++;
                if (i < src.size() && (src[i] == '+' || src[i] == '-')) i++;
                while (i < src.size() && isdigit((unsigned char)src[i])) i++;
            }
            std::string num = src.substr(s, i - s);
            num.erase(std::remove(num.begin(), num.end(), '_'), num.end());
            t.n = strtod(num.c_str(), nullptr);
            if (i < src.size() && src[i] == 'n') i++;
            return t;
        }
        if (c == '"' || c == '\'') {
            char q = (char)c;
            i++;
            t.t = Tok::Str;
            while (i < src.size() && src[i] != q) {
                if (src[i] == '\\') {
                    i++;
                    escape(t.s);
                } else if (src[i] == '\n') error("unterminated string", line);
                else t.s += src[i++];
            }
            if (i >= src.size()) error("unterminated string", line);
            i++;
            return t;
        }
        if (c == '`') {
            i++;
            t.t = Tok::Template;
            std::string cur, raw;
            while (i < src.size() && src[i] != '`') {
                if (src[i] == '\\') {
                    size_t s = i;
                    i++;
                    escape(cur);
                    raw += src.substr(s, i - s);
                } else if (src[i] == '$' && i + 1 < src.size() && src[i + 1] == '{') {
                    t.parts.push_back(cur);
                    t.raws.push_back(raw);
                    cur.clear();
                    raw.clear();
                    i += 2;
                    // the expression: until the matching brace, skipping strings and nested templates
                    size_t s = i;
                    int depth = 1;
                    while (i < src.size() && depth > 0) {
                        char d = src[i];
                        if (d == '{') depth++;
                        else if (d == '}') depth--;
                        else if (d == '"' || d == '\'' || d == '`') {
                            i++;
                            while (i < src.size() && src[i] != d) {
                                if (src[i] == '\\') i++;
                                i++;
                            }
                        } else if (d == '\n') line++;
                        if (depth > 0) i++;
                    }
                    if (i >= src.size()) error("unterminated template", line);
                    t.exprs.push_back(src.substr(s, i - s));
                    i++;
                } else {
                    if (src[i] == '\n') line++;
                    cur += src[i];
                    raw += src[i];
                    i++;
                }
            }
            if (i >= src.size()) error("unterminated template", line);
            i++;
            t.parts.push_back(cur);
            t.raws.push_back(raw);
            return t;
        }
        if (c == '/' && regex_allowed(prev)) {
            size_t s = ++i;
            bool cls = false;
            while (i < src.size()) {
                char d = src[i];
                if (d == '\\') {
                    i += 2;
                    continue;
                }
                if (d == '\n') error("unterminated regex", line);
                if (d == '[') cls = true;
                else if (d == ']') cls = false;
                else if (d == '/' && !cls) break;
                i++;
            }
            if (i >= src.size()) error("unterminated regex", line);
            t.t = Tok::Regex;
            t.s = src.substr(s, i - s);
            i++;
            size_t f = i;
            while (i < src.size() && isalpha((unsigned char)src[i])) i++;
            t.flags = src.substr(f, i - f);
            return t;
        }
        static const char *puncts[] = {">>>=", "...", "===", "!==", "**=", "<<=", ">>=", ">>>", "&&=", "||=", "?\?=", "=>", "==", "!=", "<=", ">=", "&&",
                                       "||", "??", "?.", "++", "--", "+=", "-=", "*=", "/=", "%=", "&=", "|=", "^=", "<<", ">>", "**", "{", "}", "(", ")",
                                       "[", "]", ";", ",", "<", ">", "+", "-", "*", "/", "%", "&", "|", "^", "!", "~", "?", ":", "=", ".", "@", "#"};
        for (auto p : puncts) {
            size_t len = strlen(p);
            if (src.compare(i, len, p) == 0) {
                // "?." followed by a digit is the conditional operator and a number
                if (len == 2 && p[0] == '?' && p[1] == '.' && i + 2 < src.size() && isdigit((unsigned char)src[i + 2])) continue;
                t.t = Tok::Punct;
                t.s = p;
                i += len;
                return t;
            }
        }
        error(std::string("unexpected character '") + (char)c + "'", line);
    }
};

class Parser {
public:
    explicit Parser(const std::string &src) {
        Lexer lx(src);
        toks = lx.all();
    }

    std::unique_ptr<Ast> program() {
        std::unique_ptr<Ast> p(new Ast(Ast::Program));
        while (!at_end()) p->add(statement());
        return p;
    }

    Ast *expression_only() {
        Ast *e = expression();
        if (!at_end()) error("unexpected token in template", cur().line);
        return e;
    }

private:
    std::vector<Tok> toks;
    size_t p = 0;
    int depth = 0;
    bool no_in = false;

    const Tok &cur() const { return toks[p]; }
    const Tok &peek(size_t k = 1) const { return toks[std::min(p + k, toks.size() - 1)]; }
    bool at_end() const { return cur().t == Tok::End; }
    bool is(const char *s) const { return (cur().t == Tok::Punct || cur().t == Tok::Ident) && cur().s == s; }
    bool is_punct(const char *s) const { return cur().t == Tok::Punct && cur().s == s; }
    bool accept(const char *s) {
        if (is(s)) {
            p++;
            return true;
        }
        return false;
    }
    void expect(const char *s) {
        if (!accept(s)) error(std::string("expected '") + s + "' but found '" + (cur().t == Tok::End ? "end" : cur().s) + "'", cur().line);
    }
    void semicolon() {
        if (accept(";")) return;
        if (is_punct("}") || at_end() || cur().nl) return;
        error("expected ';' before '" + cur().s + "'", cur().line);
    }
    Ast *node(Ast::Type t) {
        Ast *a = new Ast(t);
        a->line = cur().line;
        return a;
    }
    std::string ident() {
        if (cur().t != Tok::Ident) error("expected a name but found '" + cur().s + "'", cur().line);
        return toks[p++].s;
    }
    // property names may be keywords, strings or numbers
    std::string prop_name() {
        const Tok &t = cur();
        if (t.t == Tok::Ident || t.t == Tok::Str) {
            p++;
            return t.s;
        }
        if (t.t == Tok::Num) {
            p++;
            char b[64];
            snprintf(b, sizeof b, "%.17g", t.n);
            double back = strtod(b, nullptr);
            if (back == t.n && std::floor(t.n) == t.n && std::fabs(t.n) < 1e15) snprintf(b, sizeof b, "%.0f", t.n);
            return b;
        }
        if (t.t == Tok::Punct && t.s == "#") {  // private names: kept as ordinary properties
            p++;
            return "#" + ident();
        }
        error("bad property name '" + t.s + "'", t.line);
    }

    struct Depth {
        Parser &p;
        Depth(Parser &x) : p(x) {
            if (++p.depth > 400) error("nested too deep", p.cur().line);
        }
        ~Depth() { p.depth--; }
    };

    // ---------- statements ----------

    Ast *statement() {
        Depth d(*this);
        const Tok &t = cur();
        if (t.t == Tok::Punct) {
            if (t.s == "{") return block();
            if (t.s == ";") {
                p++;
                return node(Ast::Empty);
            }
        }
        if (t.t == Tok::Ident) {
            const std::string &w = t.s;
            if (w == "var" || w == "const" || (w == "let" && (peek().t == Tok::Ident || peek().s == "[" || peek().s == "{"))) {
                Ast *v = var_decl();
                semicolon();
                return v;
            }
            if (w == "function" || (w == "async" && peek().s == "function" && !peek().nl)) {
                if (w == "async") p++;
                p++;
                accept("*");
                Ast *f = function_rest(Ast::FuncDecl, ident());
                return f;
            }
            if (w == "class") {
                p++;
                Ast *c = class_rest(Ast::ClassDecl);
                return c;
            }
            if (w == "if") {
                p++;
                Ast *a = node(Ast::If);
                expect("(");
                a->add(expression());
                expect(")");
                a->add(statement());
                if (accept("else")) a->add(statement());
                return a;
            }
            if (w == "for") return for_statement();
            if (w == "while") {
                p++;
                Ast *a = node(Ast::While);
                expect("(");
                a->add(expression());
                expect(")");
                a->add(statement());
                return a;
            }
            if (w == "do") {
                p++;
                Ast *a = node(Ast::DoWhile);
                a->add(statement());
                expect("while");
                expect("(");
                a->add(expression());
                expect(")");
                accept(";");
                return a;
            }
            if (w == "return" || w == "throw") {
                p++;
                Ast *a = node(w == "return" ? Ast::Return : Ast::Throw);
                if (!is_punct(";") && !is_punct("}") && !at_end() && !cur().nl) a->add(expression());
                else if (w == "throw") error("throw needs a value", cur().line);
                semicolon();
                return a;
            }
            if (w == "break" || w == "continue") {
                p++;
                Ast *a = node(w == "break" ? Ast::Break : Ast::Continue);
                if (cur().t == Tok::Ident && !cur().nl) a->s = ident();
                semicolon();
                return a;
            }
            if (w == "try") {
                p++;
                Ast *a = node(Ast::Try);
                a->add(block());
                if (accept("catch")) {
                    if (accept("(")) {
                        if (is_punct("{") || is_punct("[")) a->add(pattern());
                        else {
                            Ast *id = node(Ast::Ident);
                            id->s = ident();
                            a->add(id);
                        }
                        expect(")");
                    } else a->add(node(Ast::Empty));
                    a->add(block());
                } else {
                    a->add(node(Ast::Empty));
                    a->add(node(Ast::Empty));
                }
                if (accept("finally")) a->add(block());
                return a;
            }
            if (w == "switch") {
                p++;
                Ast *a = node(Ast::Switch);
                expect("(");
                a->add(expression());
                expect(")");
                expect("{");
                while (!accept("}")) {
                    Ast *c = node(Ast::Case);
                    if (accept("default")) c->flag = true;
                    else {
                        expect("case");
                        c->add(expression());
                    }
                    expect(":");
                    Ast *body = c->add(node(Ast::Block));
                    while (!is("case") && !is("default") && !is_punct("}")) {
                        if (at_end()) error("unterminated switch", cur().line);
                        body->add(statement());
                    }
                    if (!c->flag) std::swap(c->k[0], c->k[1]);  // body first, then the test
                    a->add(c);
                }
                return a;
            }
            if (w == "debugger") {
                p++;
                semicolon();
                return node(Ast::Empty);
            }
            if (w == "import" || w == "export") error("modules are not supported", t.line);
            if (w == "with") error("with is not supported", t.line);
            if (peek().t == Tok::Punct && peek().s == ":" && w != "default") {
                p += 2;
                Ast *a = node(Ast::Labeled);
                a->s = w;
                a->add(statement());
                return a;
            }
        }
        Ast *e = node(Ast::ExprStmt);
        e->add(expression());
        semicolon();
        return e;
    }

    Ast *block() {
        Ast *b = node(Ast::Block);
        expect("{");
        while (!accept("}")) {
            if (at_end()) error("unterminated block", cur().line);
            b->add(statement());
        }
        return b;
    }

    Ast *var_decl() {
        Ast *v = node(Ast::Var);
        std::string w = ident();
        v->kind = w == "var" ? 0 : w == "let" ? 1 : 2;
        do {
            Ast *target;
            if (is_punct("[") || is_punct("{")) target = pattern();
            else {
                target = node(Ast::Ident);
                target->s = ident();
            }
            Ast *pair = v->add(node(Ast::AssignPat));
            pair->add(target);
            if (accept("=")) pair->add(assignment());
        } while (accept(","));
        return v;
    }

    Ast *for_statement() {
        p++;
        accept("await");
        expect("(");
        Ast *init = nullptr;
        if (is_punct(";")) {
        } else if (is("var") || is("const") || (is("let") && (peek().t == Tok::Ident || peek().s == "[" || peek().s == "{"))) {
            no_in = true;
            init = var_decl();
            no_in = false;
        } else {
            no_in = true;
            Ast *e = expression();
            no_in = false;
            init = node(Ast::ExprStmt);
            init->add(e);
        }
        if (init && (is("of") || is("in"))) {
            bool of = cur().s == "of";
            p++;
            Ast *a = node(of ? Ast::ForOf : Ast::ForIn);
            // the target: a declaration or an expression
            if (init->type == Ast::ExprStmt) {
                Ast *target = init->k[0].release();
                delete init;
                init = to_pattern(target);
            }
            a->add(init);
            a->add(of ? assignment() : expression());
            expect(")");
            a->add(statement());
            return a;
        }
        Ast *a = node(Ast::For);
        a->add(init ? init : node(Ast::Empty));
        expect(";");
        a->add(is_punct(";") ? node(Ast::Empty) : expression());
        expect(";");
        a->add(is_punct(")") ? node(Ast::Empty) : expression());
        expect(")");
        a->add(statement());
        return a;
    }

    // ---------- functions and classes ----------

    Ast *params() {
        Ast *ps = node(Ast::ArrayPat);
        expect("(");
        while (!accept(")")) {
            if (accept("...")) {
                Ast *r = ps->add(node(Ast::RestElem));
                r->add(binding_target());
            } else {
                Ast *t = binding_target();
                if (accept("=")) {
                    Ast *d = node(Ast::AssignPat);
                    d->add(t);
                    d->add(assignment());
                    ps->add(d);
                } else ps->add(t);
            }
            if (!is_punct(")")) expect(",");
        }
        return ps;
    }

    Ast *binding_target() {
        if (is_punct("[") || is_punct("{")) return pattern();
        Ast *id = node(Ast::Ident);
        id->s = ident();
        return id;
    }

    Ast *pattern() {
        Depth d(*this);
        if (accept("[")) {
            Ast *a = node(Ast::ArrayPat);
            while (!accept("]")) {
                if (is_punct(",")) {
                    p++;
                    a->add(node(Ast::Hole));
                    continue;
                }
                if (accept("...")) {
                    Ast *r = a->add(node(Ast::RestElem));
                    r->add(binding_target());
                } else {
                    Ast *t = binding_target();
                    if (accept("=")) {
                        Ast *dd = node(Ast::AssignPat);
                        dd->add(t);
                        dd->add(assignment());
                        a->add(dd);
                    } else a->add(t);
                }
                if (!is_punct("]")) expect(",");
            }
            return a;
        }
        expect("{");
        Ast *o = node(Ast::ObjectPat);
        while (!accept("}")) {
            if (accept("...")) {
                Ast *r = o->add(node(Ast::RestElem));
                r->add(binding_target());
            } else {
                Ast *prop = o->add(node(Ast::Prop));
                if (accept("[")) {
                    prop->flag = true;
                    prop->add(assignment());
                    expect("]");
                } else {
                    Ast *key = node(Ast::Str);
                    key->s = prop_name();
                    prop->add(key);
                }
                Ast *target;
                if (accept(":")) target = binding_target();
                else {
                    target = node(Ast::Ident);
                    target->s = prop->k[0]->s;
                }
                if (accept("=")) {
                    Ast *dd = node(Ast::AssignPat);
                    dd->add(target);
                    dd->add(assignment());
                    target = dd;
                }
                prop->add(target);
            }
            if (!is_punct("}")) expect(",");
        }
        return o;
    }

    // name and the rest: (params) { body }
    Ast *function_rest(Ast::Type t, const std::string &name) {
        Ast *f = node(t);
        f->s = name;
        f->add(params());
        bool saved = no_in;
        no_in = false;
        f->add(block());
        no_in = saved;
        return f;
    }

    Ast *class_rest(Ast::Type t) {
        Ast *c = node(t);
        if (cur().t == Tok::Ident && !is("extends")) c->s = ident();
        if (accept("extends")) c->add(unary_or_higher());
        else c->add(node(Ast::Empty));
        expect("{");
        while (!accept("}")) {
            if (accept(";")) continue;
            Ast *m = c->add(node(Ast::Prop));
            if (is("static") && !(peek().s == "(" || peek().s == "=")) {
                p++;
                m->kind = 10;  // static
                if (is_punct("{")) {  // static block
                    m->kind = 20;
                    m->add(node(Ast::Str));
                    Ast *fn = m->add(node(Ast::Func));
                    fn->add(node(Ast::ArrayPat));
                    fn->add(block());
                    continue;
                }
            }
            if ((is("async") || is("get") || is("set")) && !(peek().s == "(" || peek().s == "=" || peek().s == ";" || peek().s == "}")) {
                std::string w = ident();
                if (w == "get") m->kind += 2;
                else if (w == "set") m->kind += 3;
            }
            accept("*");
            if (accept("[")) {
                m->flag = true;
                m->add(assignment());
                expect("]");
            } else {
                Ast *key = node(Ast::Str);
                key->s = prop_name();
                m->add(key);
            }
            if (is_punct("(")) {
                if (m->kind % 10 == 0) m->kind += 4;  // method
                m->add(function_rest(Ast::Func, m->k[0]->s));
            } else {
                // a field: name = value
                m->kind += 1;
                if (accept("=")) m->add(assignment());
                else m->add(node(Ast::Empty));
                semicolon();
            }
        }
        return c;
    }

    // ---------- expressions ----------

    Ast *expression() {
        Ast *e = assignment();
        if (is_punct(",")) {
            Ast *s = node(Ast::Seq);
            s->add(e);
            while (accept(",")) s->add(assignment());
            return s;
        }
        return e;
    }

    bool arrow_ahead() {
        // ( ... ) =>   with balanced brackets
        if (!is_punct("(")) return false;
        int d = 0;
        for (size_t k = p; k < toks.size(); k++) {
            const Tok &t = toks[k];
            if (t.t == Tok::Punct) {
                if (t.s == "(" || t.s == "[" || t.s == "{") d++;
                else if (t.s == ")" || t.s == "]" || t.s == "}") {
                    d--;
                    if (d == 0) return k + 1 < toks.size() && toks[k + 1].t == Tok::Punct && toks[k + 1].s == "=>" && !toks[k + 1].nl;
                }
            }
            if (t.t == Tok::End) return false;
        }
        return false;
    }

    Ast *arrow_body(Ast *f) {
        if (is_punct("{")) {
            bool saved = no_in;
            no_in = false;
            f->add(block());
            no_in = saved;
        } else {
            f->flag = true;  // expression body
            f->add(assignment());
        }
        return f;
    }

    Ast *assignment() {
        Depth d(*this);
        // arrow functions
        if (is("async") && !peek().nl && (peek().t == Tok::Ident || peek().s == "(")) {
            size_t save = p;
            p++;
            if ((cur().t == Tok::Ident && peek().s == "=>") || arrow_ahead()) {
            } else p = save;
        }
        if (cur().t == Tok::Ident && peek().t == Tok::Punct && peek().s == "=>" && !peek().nl) {
            Ast *f = node(Ast::Arrow);
            Ast *ps = f->add(node(Ast::ArrayPat));
            Ast *id = ps->add(node(Ast::Ident));
            id->s = ident();
            p++;
            return arrow_body(f);
        }
        if (arrow_ahead()) {
            Ast *f = node(Ast::Arrow);
            f->add(params());
            expect("=>");
            return arrow_body(f);
        }
        if (is("yield")) {
            p++;
            return assignment();
        }
        Ast *left = conditional();
        if (cur().t == Tok::Punct) {
            const std::string &op = cur().s;
            static const char *ops[] = {"=", "+=", "-=", "*=", "/=", "%=", "**=", "<<=", ">>=", ">>>=", "&=", "|=", "^=", "&&=", "||=", "?\?="};
            for (auto o : ops)
                if (op == o) {
                    p++;
                    Ast *a = node(Ast::Assign);
                    a->s = o;
                    if (a->s == "=" && (left->type == Ast::Array || left->type == Ast::Object)) left = to_pattern(left);
                    else if (left->type != Ast::Ident && left->type != Ast::Member && left->type != Ast::Index) error("invalid assignment target", a->line);
                    a->add(left);
                    a->add(assignment());
                    return a;
                }
        }
        return left;
    }

    // array and object literals used as destructuring targets
    Ast *to_pattern(Ast *e) {
        if (e->type == Ast::Array) {
            Ast *pat = new Ast(Ast::ArrayPat);
            pat->line = e->line;
            for (auto &x : e->k) {
                Ast *it = x.release();
                if (it->type == Ast::Spread) {
                    Ast *r = new Ast(Ast::RestElem);
                    r->add(to_pattern(it->k[0].release()));
                    delete it;
                    pat->add(r);
                } else pat->add(to_pattern(it));
            }
            delete e;
            return pat;
        }
        if (e->type == Ast::Object) {
            Ast *pat = new Ast(Ast::ObjectPat);
            pat->line = e->line;
            for (auto &x : e->k) {
                Ast *prop = x.release();
                if (prop->type == Ast::Spread) {
                    Ast *r = new Ast(Ast::RestElem);
                    r->add(to_pattern(prop->k[0].release()));
                    delete prop;
                    pat->add(r);
                    continue;
                }
                if (prop->k.size() == 2) {
                    Ast *v = prop->k[1].release();
                    prop->k[1].reset(to_pattern(v));
                }
                pat->add(prop);
            }
            delete e;
            return pat;
        }
        if (e->type == Ast::Assign && e->s == "=") {
            Ast *d = new Ast(Ast::AssignPat);
            d->add(to_pattern(e->k[0].release()));
            d->add(e->k[1].release());
            delete e;
            return d;
        }
        if (e->type == Ast::Ident || e->type == Ast::Member || e->type == Ast::Index || e->type == Ast::Hole || e->type == Ast::ArrayPat || e->type == Ast::ObjectPat ||
            e->type == Ast::AssignPat)
            return e;
        if (e->type == Ast::Var) return e;
        error("invalid destructuring target", e->line);
    }

    Ast *conditional() {
        Ast *c = binary(0);
        if (accept("?")) {
            Ast *a = node(Ast::Cond);
            a->add(c);
            bool saved = no_in;
            no_in = false;
            a->add(assignment());
            no_in = saved;
            expect(":");
            a->add(assignment());
            return a;
        }
        return c;
    }

    int prec(const Tok &t) const {
        if (t.t == Tok::Ident) {
            if (t.s == "instanceof") return 8;
            if (t.s == "in" && !no_in) return 8;
            return -1;
        }
        if (t.t != Tok::Punct) return -1;
        const std::string &s = t.s;
        if (s == "??") return 1;
        if (s == "||") return 2;
        if (s == "&&") return 3;
        if (s == "|") return 4;
        if (s == "^") return 5;
        if (s == "&") return 6;
        if (s == "==" || s == "!=" || s == "===" || s == "!==") return 7;
        if (s == "<" || s == ">" || s == "<=" || s == ">=") return 8;
        if (s == "<<" || s == ">>" || s == ">>>") return 9;
        if (s == "+" || s == "-") return 10;
        if (s == "*" || s == "/" || s == "%") return 11;
        if (s == "**") return 12;
        return -1;
    }

    Ast *binary(int min) {
        Ast *left = unary_or_higher();
        for (;;) {
            int pr = prec(cur());
            if (pr < 0 || pr < min) break;
            std::string op = cur().s;
            p++;
            Ast *right = op == "**" ? binary(pr) : binary(pr + 1);
            Ast *a = node(op == "&&" || op == "||" || op == "??" ? Ast::Logical : Ast::Binary);
            a->s = op;
            a->add(left);
            a->add(right);
            left = a;
        }
        return left;
    }

    Ast *unary_or_higher() {
        Depth d(*this);
        const Tok &t = cur();
        if (t.t == Tok::Punct && (t.s == "!" || t.s == "-" || t.s == "+" || t.s == "~")) {
            p++;
            Ast *a = node(Ast::Unary);
            a->s = t.s;
            a->add(unary_or_higher());
            return a;
        }
        if (t.t == Tok::Punct && (t.s == "++" || t.s == "--")) {
            p++;
            Ast *a = node(Ast::Update);
            a->s = t.s;
            a->flag = true;  // prefix
            a->add(unary_or_higher());
            return a;
        }
        if (t.t == Tok::Ident && (t.s == "typeof" || t.s == "void" || t.s == "delete")) {
            p++;
            Ast *a = node(Ast::Unary);
            a->s = t.s;
            a->add(unary_or_higher());
            return a;
        }
        if (t.t == Tok::Ident && t.s == "await" && peek().t != Tok::Punct) {
            p++;
            return unary_or_higher();
        }
        Ast *e = postfix();
        return e;
    }

    Ast *postfix() {
        Ast *e = call_member(false);
        if (cur().t == Tok::Punct && (cur().s == "++" || cur().s == "--") && !cur().nl) {
            Ast *a = node(Ast::Update);
            a->s = cur().s;
            p++;
            a->add(e);
            return a;
        }
        return e;
    }

    Ast *arguments(Ast *call) {
        expect("(");
        while (!accept(")")) {
            if (accept("...")) {
                Ast *s = call->add(node(Ast::Spread));
                s->add(assignment());
            } else call->add(assignment());
            if (!is_punct(")")) expect(",");
        }
        return call;
    }

    Ast *call_member(bool in_new) {
        Ast *e;
        if (is("new")) {
            p++;
            if (accept(".")) {  // new.target
                ident();
                e = node(Ast::Ident);
                e->s = "new.target";
            } else {
                Ast *callee = call_member(true);
                e = node(Ast::New);
                e->add(callee);
                if (is_punct("(")) arguments(e);
            }
        } else e = primary();
        bool chain = false;
        for (;;) {
            if (is_punct(".")) {
                p++;
                Ast *m = node(Ast::Member);
                m->add(e);
                m->s = prop_name();
                e = m;
            } else if (is_punct("?.")) {
                p++;
                chain = true;
                if (is_punct("(")) {
                    Ast *c = node(Ast::Call);
                    c->flag = true;  // optional
                    c->add(e);
                    arguments(c);
                    e = c;
                } else if (accept("[")) {
                    Ast *m = node(Ast::Index);
                    m->flag = true;
                    m->add(e);
                    m->add(expression());
                    expect("]");
                    e = m;
                } else {
                    Ast *m = node(Ast::Member);
                    m->flag = true;
                    m->add(e);
                    m->s = prop_name();
                    e = m;
                }
            } else if (is_punct("[")) {
                p++;
                Ast *m = node(Ast::Index);
                m->add(e);
                bool saved = no_in;
                no_in = false;
                m->add(expression());
                no_in = saved;
                expect("]");
                e = m;
            } else if (is_punct("(") && !in_new) {
                Ast *c = node(Ast::Call);
                c->add(e);
                arguments(c);
                e = c;
            } else if (cur().t == Tok::Template && !in_new) {
                Ast *tt = node(Ast::TaggedTemplate);
                tt->add(e);
                tt->add(template_literal());
                e = tt;
            } else break;
        }
        if (chain) {
            Ast *c = node(Ast::OptChain);
            c->add(e);
            return c;
        }
        return e;
    }

    Ast *template_literal() {
        const Tok &t = toks[p++];
        Ast *a = node(Ast::Template);
        for (size_t k = 0; k < t.parts.size(); k++) {
            Ast *s = a->add(node(Ast::Str));
            s->s = t.parts[k];
            if (k < t.exprs.size()) {
                Parser sub(t.exprs[k]);
                a->add(sub.expression_only());
            }
        }
        return a;
    }

    Ast *primary() {
        const Tok &t = cur();
        switch (t.t) {
            case Tok::Num: {
                p++;
                Ast *a = node(Ast::Num);
                a->n = t.n;
                return a;
            }
            case Tok::Str: {
                p++;
                Ast *a = node(Ast::Str);
                a->s = t.s;
                return a;
            }
            case Tok::Template: return template_literal();
            case Tok::Regex: {
                p++;
                Ast *a = node(Ast::Regex);
                a->s = t.s;
                a->k.emplace_back(new Ast(Ast::Str));
                a->k[0]->s = t.flags;
                return a;
            }
            case Tok::Ident: {
                const std::string &w = t.s;
                if (w == "function" || (w == "async" && peek().s == "function")) {
                    if (w == "async") p++;
                    p++;
                    accept("*");
                    std::string name = cur().t == Tok::Ident ? ident() : "";
                    return function_rest(Ast::Func, name);
                }
                if (w == "class") {
                    p++;
                    return class_rest(Ast::Class);
                }
                if (w == "this") {
                    p++;
                    return node(Ast::This);
                }
                if (w == "super") {
                    p++;
                    return node(Ast::Super);
                }
                if (w == "null" || w == "true" || w == "false" || w == "undefined") {
                    p++;
                    Ast *a = node(Ast::Ident);
                    a->s = w;
                    return a;
                }
                p++;
                Ast *a = node(Ast::Ident);
                a->s = w;
                return a;
            }
            case Tok::Punct: {
                if (t.s == "(") {
                    p++;
                    bool saved = no_in;
                    no_in = false;
                    Ast *e = expression();
                    no_in = saved;
                    expect(")");
                    return e;
                }
                if (t.s == "[") {
                    p++;
                    Ast *a = node(Ast::Array);
                    while (!accept("]")) {
                        if (is_punct(",")) {
                            p++;
                            a->add(node(Ast::Hole));
                            continue;
                        }
                        if (accept("...")) {
                            Ast *s = a->add(node(Ast::Spread));
                            s->add(assignment());
                        } else a->add(assignment());
                        if (!is_punct("]")) expect(",");
                    }
                    return a;
                }
                if (t.s == "{") return object_literal();
                if (t.s == "#") {
                    p++;
                    Ast *a = node(Ast::Ident);
                    a->s = "#" + ident();
                    return a;
                }
                break;
            }
            default: break;
        }
        error(t.t == Tok::End ? "unexpected end of script" : "unexpected '" + t.s + "'", t.line);
    }

    Ast *object_literal() {
        expect("{");
        Ast *o = node(Ast::Object);
        bool saved = no_in;
        no_in = false;
        while (!accept("}")) {
            if (accept("...")) {
                Ast *s = o->add(node(Ast::Spread));
                s->add(assignment());
            } else {
                Ast *prop = o->add(node(Ast::Prop));
                if ((is("get") || is("set") || is("async")) && !(peek().s == ":" || peek().s == "(" || peek().s == "," || peek().s == "}" || peek().s == "=")) {
                    std::string w = ident();
                    prop->kind = w == "get" ? 2 : w == "set" ? 3 : 0;
                }
                accept("*");
                if (accept("[")) {
                    prop->flag = true;
                    prop->add(assignment());
                    expect("]");
                } else {
                    Ast *key = node(Ast::Str);
                    bool simple = cur().t == Tok::Ident;
                    key->s = prop_name();
                    key->flag = simple;
                    prop->add(key);
                }
                if (is_punct("(")) {
                    if (prop->kind == 0) prop->kind = 4;
                    prop->add(function_rest(Ast::Func, prop->k[0]->s));
                } else if (prop->kind == 0 && accept(":")) prop->add(assignment());
                else if (prop->kind == 0) {
                    // shorthand: { a } and { a = 1 } (only valid as a pattern)
                    Ast *id = node(Ast::Ident);
                    id->s = prop->k[0]->s;
                    if (accept("=")) {
                        Ast *as = node(Ast::Assign);
                        as->s = "=";
                        as->add(id);
                        as->add(assignment());
                        prop->add(as);
                    } else prop->add(id);
                } else error("bad getter or setter", cur().line);
            }
            if (!is_punct("}")) expect(",");
        }
        no_in = saved;
        return o;
    }
};

}  // namespace

std::unique_ptr<Ast> parse(const std::string &source) {
    Parser p(source);
    return p.program();
}

}  // namespace js
}  // namespace web
