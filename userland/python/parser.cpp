// Shield OS - Python: from the tokens to the syntax tree (recursive descent, with the precedence of Python 3).
// It also finds which names are local to each function, as Python decides it before running.
#include "core.h"

#include <cstring>

namespace py {

namespace {

const char *const KEYWORDS[] = {"False", "None", "True", "and", "as", "assert", "async", "await", "break", "class", "continue",
                                "def", "del", "elif", "else", "except", "finally", "for", "from", "global", "if", "import",
                                "in", "is", "lambda", "nonlocal", "not", "or", "pass", "raise", "return", "try", "while",
                                "with", "yield", nullptr};

bool keyword(const std::string &s) {
    for (int i = 0; KEYWORDS[i]; i++)
        if (s == KEYWORDS[i]) return true;
    return false;
}

struct Parser {
    std::vector<Token> t;
    size_t p = 0;
    std::string file;
    Interp &in;
    std::vector<FuncInfo *> scopes;  // the function (or class, lambda, comprehension) being read; empty: the module
    int loops = 0;                    // inside a loop: break and continue are allowed
    int funcs = 0;                    // inside a function: return is allowed

    Parser(std::vector<Token> toks, std::string f, Interp &i) : t(std::move(toks)), file(std::move(f)), in(i) {}

    const Token &cur() const { return t[p]; }
    const Token &ahead(size_t n = 1) const { return t[std::min(p + n, t.size() - 1)]; }

    [[noreturn]] void fail(const std::string &msg, const Token *at = nullptr) {
        const Token &k = at ? *at : cur();
        throw SyntaxErr{msg, file, k.line, k.col, k.t == Token::End || (k.t == Token::Newline && ahead().t == Token::End && msg.rfind("expected an indented", 0) == 0)};
    }
    [[noreturn]] void invalid() {
        if (cur().t == Token::End) fail("unexpected EOF while parsing");
        if (cur().t == Token::Indent) fail("unexpected indent");
        if (cur().t == Token::Newline) fail("invalid syntax");
        fail("invalid syntax");
    }

    bool op(const char *s) const { return cur().t == Token::Op && cur().s == s; }
    bool kw(const char *s) const { return cur().t == Token::Name && cur().s == s; }
    bool accept_op(const char *s) {
        if (!op(s)) return false;
        p++;
        return true;
    }
    bool accept_kw(const char *s) {
        if (!kw(s)) return false;
        p++;
        return true;
    }
    void expect_op(const char *s) {
        if (!accept_op(s)) {
            if (std::string(s) == ":") fail("expected ':'");
            if (cur().t == Token::End) fail("unexpected EOF while parsing");
            fail(std::string("invalid syntax (expected '") + s + "')");
        }
    }
    std::string name() {
        if (cur().t != Token::Name || keyword(cur().s)) invalid();
        return t[p++].s;
    }
    NP node(K k, const Token &at) { return std::make_shared<Node>(k, at.line, at.col); }
    NP node(K k) { return node(k, cur()); }

    // ---- the names a scope assigns
    FuncInfo *scope() { return scopes.empty() ? nullptr : scopes.back(); }
    void bind(const std::string &n) {
        if (FuncInfo *s = scope()) s->locals.insert(n);
    }
    void bind_outside_comprehension(const std::string &n) {
        for (auto it = scopes.rbegin(); it != scopes.rend(); ++it)
            if (!(*it)->is_comp) {
                (*it)->locals.insert(n);
                return;
            }
    }
    void bind_target(Node *x, bool del = false) {
        switch (x->k) {
            case K::Name: bind(x->s); return;
            case K::Tuple: case K::List:
                for (auto &e : x->xs) bind_target(e.get(), del);
                return;
            case K::Starred:
                if (del) fail("cannot delete starred");
                bind_target(x->a.get());
                return;
            case K::Attr: case K::Subscript: return;
            default: break;
        }
        const char *what = x->k == K::Call ? "function call" : x->k == K::Const ? "literal" : "expression";
        throw SyntaxErr{std::string(del ? "cannot delete " : "cannot assign to ") + what, file, x->line, x->col, false};
    }
    void finish(FuncInfo *f) {
        for (auto &g : f->globals) f->locals.erase(g);
        for (auto &g : f->nonlocals) f->locals.erase(g);
        f->n_normal = 0;
        for (size_t i = 0; i < f->params.size(); i++) {
            if (f->params[i].kind == P_NORMAL) f->n_normal++;
            if (f->params[i].kind == P_STAR) f->star = (int)i;
            if (f->params[i].kind == P_DSTAR) f->dstar = (int)i;
        }
    }

    // ================= expressions =================

    NP test() {
        if (kw("lambda")) return lambda();
        NP x = or_test();
        if (kw("if")) {
            // the else of a conditional expression; a comprehension's "if" is not one (it has no else)
            size_t save = p;
            p++;
            NP cond = or_test();
            if (!accept_kw("else")) {
                p = save;
                return x;
            }
            NP e = node(K::IfExp, t[save]);
            e->line = x->line, e->col = x->col;
            e->a = cond;
            e->b = x;
            e->c = test();
            return e;
        }
        return x;
    }

    NP test_nocond() { return kw("lambda") ? lambda() : or_test(); }

    NP named_test() {
        if (cur().t == Token::Name && ahead().t == Token::Op && ahead().s == ":=") {
            const Token &at = cur();
            std::string n = name();
            p++;
            NP e = node(K::NamedExpr, at);
            e->s = n;
            e->a = test();
            bind_outside_comprehension(n);
            return e;
        }
        return test();
    }

    NP lambda() {
        const Token &at = cur();
        p++;
        auto info = std::make_shared<FuncInfo>();
        info->is_lambda = true;
        info->name = "<lambda>";
        info->filename = file;
        info->line = at.line;
        params(*info, ":");
        expect_op(":");
        scopes.push_back(info.get());
        for (auto &pa : info->params) info->locals.insert(pa.name);
        int saved = loops;
        loops = 0;
        info->expr = test();
        loops = saved;
        scopes.pop_back();
        finish(info.get());
        NP e = node(K::Lambda, at);
        e->fn = info;
        return e;
    }

    NP or_test() {
        NP x = and_test();
        if (!kw("or")) return x;
        NP e = node(K::BoolOp);
        e->line = x->line, e->col = x->col;
        e->op = O_LOR;
        e->xs.push_back(x);
        while (accept_kw("or")) e->xs.push_back(and_test());
        return e;
    }
    NP and_test() {
        NP x = not_test();
        if (!kw("and")) return x;
        NP e = node(K::BoolOp);
        e->line = x->line, e->col = x->col;
        e->op = O_LAND;
        e->xs.push_back(x);
        while (accept_kw("and")) e->xs.push_back(not_test());
        return e;
    }
    NP not_test() {
        if (kw("not")) {
            NP e = node(K::UnaryOp);
            p++;
            e->op = O_NOT;
            e->a = not_test();
            return e;
        }
        return comparison();
    }
    int comp_op() {
        if (cur().t == Token::Op) {
            const std::string &s = cur().s;
            int o = s == "<" ? O_LT : s == ">" ? O_GT : s == "==" ? O_EQ : s == "!=" ? O_NE : s == "<=" ? O_LE : s == ">=" ? O_GE : 0;
            if (o) p++;
            return o;
        }
        if (kw("in")) return p++, O_IN;
        if (kw("not") && ahead().t == Token::Name && ahead().s == "in") return p += 2, O_NOTIN;
        if (kw("is")) {
            p++;
            if (accept_kw("not")) return O_ISNOT;
            return O_IS;
        }
        return 0;
    }
    NP comparison() {
        NP x = bitor_();
        size_t save = p;
        int o = comp_op();
        if (!o) return x;
        NP e = node(K::Compare, t[save]);
        e->line = x->line, e->col = x->col;
        e->a = x;
        do {
            e->ops.push_back(o);
            e->xs.push_back(bitor_());
        } while ((o = comp_op()));
        return e;
    }
    NP binary(NP (Parser::*next)(), std::initializer_list<std::pair<const char *, int>> ops) {
        NP x = (this->*next)();
        for (;;) {
            int found = 0;
            for (auto &o : ops)
                if (op(o.first)) found = o.second;
            if (!found) return x;
            NP e = node(K::BinOp);
            p++;
            e->line = x->line, e->col = x->col;
            e->op = found;
            e->a = x;
            e->b = (this->*next)();
            x = e;
        }
    }
    NP bitor_() { return binary(&Parser::bitxor, {{"|", O_OR}}); }
    NP bitxor() { return binary(&Parser::bitand_, {{"^", O_XOR}}); }
    NP bitand_() { return binary(&Parser::shift, {{"&", O_AND}}); }
    NP shift() { return binary(&Parser::arith, {{"<<", O_LSHIFT}, {">>", O_RSHIFT}}); }
    NP arith() { return binary(&Parser::term, {{"+", O_ADD}, {"-", O_SUB}}); }
    NP term() { return binary(&Parser::factor, {{"*", O_MUL}, {"/", O_DIV}, {"//", O_FLOORDIV}, {"%", O_MOD}, {"@", O_MATMUL}}); }
    NP factor() {
        if (op("-") || op("+") || op("~")) {
            NP e = node(K::UnaryOp);
            e->op = op("-") ? O_NEG : op("+") ? O_POS : O_INVERT;
            p++;
            NP x = factor();
            // a negative literal is a constant (so that -9223372036854775808 fits)
            if (e->op == O_NEG && x->k == K::Const && x->v->t == T::Float) {
                x->v = in.mk_float(-fval(x->v));
                return x;
            }
            if (e->op == O_NEG && x->k == K::Const && x->v->t == T::Int && ival(x->v) != INT64_MIN) {
                x->v = in.mk_int(-ival(x->v));
                return x;
            }
            e->a = x;
            return e;
        }
        return power();
    }
    NP power() {
        if (kw("await")) fail("'await' is not supported by this Python");
        NP x = primary();
        if (op("**")) {
            NP e = node(K::BinOp);
            p++;
            e->line = x->line, e->col = x->col;
            e->op = O_POW;
            e->a = x;
            e->b = factor();
            return e;
        }
        return x;
    }

    NP primary() {
        NP x = atom();
        for (;;) {
            if (op("(")) {
                NP c = node(K::Call);
                c->line = x->line, c->col = x->col;
                p++;
                c->a = x;
                call_args(*c);
                x = c;
            } else if (op("[")) {
                NP s = node(K::Subscript);
                s->line = x->line, s->col = x->col;
                p++;
                s->a = x;
                s->b = subscript();
                expect_op("]");
                x = s;
            } else if (op(".")) {
                p++;
                NP a = node(K::Attr);
                a->line = x->line, a->col = x->col;
                a->a = x;
                a->s = name();
                x = a;
            } else
                return x;
        }
    }

    void call_args(Node &c) {
        while (!op(")")) {
            if (accept_op("*")) {
                NP s = node(K::Starred);
                s->a = test();
                c.xs.push_back(s);
            } else if (accept_op("**")) {
                c.names.push_back("");
                c.ys.push_back(test());
            } else if (cur().t == Token::Name && ahead().t == Token::Op && ahead().s == "=" && !keyword(cur().s)) {
                std::string n = name();
                p++;
                for (auto &k : c.names)
                    if (k == n) fail("keyword argument repeated: " + n);
                c.names.push_back(n);
                c.ys.push_back(test());
            } else {
                if (!c.names.empty()) fail("positional argument follows keyword argument");
                NP a = named_test();
                if (kw("for")) {  // f(x for x in y): a generator expression as the only argument
                    a = comprehension(K::GenExp, a, nullptr, ")");
                }
                c.xs.push_back(a);
            }
            if (!accept_op(",")) break;
        }
        expect_op(")");
    }

    NP slice_item() {
        NP lower;
        if (!op(":")) {
            if (accept_op("*")) {
                NP s = node(K::Starred);
                s->a = bitor_();
                return s;
            }
            lower = named_test();
            if (!op(":")) return lower;
        }
        NP s = node(K::Slice);
        p++;  // ':'
        s->a = lower;
        if (!op(":") && !op("]") && !op(",")) s->b = test();
        if (accept_op(":"))
            if (!op("]") && !op(",")) s->c = test();
        return s;
    }
    NP subscript() {
        const Token &at = cur();
        NP first = slice_item();
        if (!op(",")) return first;
        NP tup = node(K::Tuple, at);
        tup->xs.push_back(first);
        while (accept_op(",")) {
            if (op("]")) break;
            tup->xs.push_back(slice_item());
        }
        return tup;
    }

    NP star_or_test() {
        if (op("*")) {
            NP s = node(K::Starred);
            p++;
            s->a = bitor_();
            return s;
        }
        return named_test();
    }

    // [elt for target in iter if cond ...]
    NP comprehension(K kind, NP elt, NP value, const char *close) {
        NP e = node(kind);
        e->line = elt->line, e->col = elt->col;
        auto info = std::make_shared<FuncInfo>();
        info->is_comp = true;
        info->name = kind == K::ListComp ? "<listcomp>" : kind == K::SetComp ? "<setcomp>" : kind == K::DictComp ? "<dictcomp>" : "<genexpr>";
        info->filename = file;
        info->line = elt->line;
        e->a = elt;
        e->b = value;
        e->fn = info;
        bool first = true;
        while (kw("for") || kw("async")) {
            if (kw("async")) fail("asynchronous comprehensions are not supported by this Python");
            NP g = node(K::CompFor);
            p++;
            // the first iterable is read in the scope around; the rest inside
            NP target = target_list();
            if (!accept_kw("in")) fail("expected 'in'");
            if (first) g->b = or_test();
            scopes.push_back(info.get());
            bind_target(target.get());
            if (!first) g->b = or_test();
            g->a = target;
            while (kw("if")) {
                p++;
                g->xs.push_back(test_nocond());
            }
            scopes.pop_back();
            e->xs.push_back(g);
            first = false;
        }
        if (close && !op(close)) invalid();
        finish(info.get());
        return e;
    }

    NP atom() {
        const Token &k = cur();
        switch (k.t) {
            case Token::Number: {
                p++;
                NP c = node(K::Const, k);
                c->v = k.is_float ? in.mk_float(k.f) : in.mk_int(k.i);
                return c;
            }
            case Token::String: return strings();
            case Token::Name: {
                if (k.s == "None" || k.s == "True" || k.s == "False") {
                    p++;
                    NP c = node(K::Const, k);
                    c->v = k.s == "None" ? in.None : in.mk_bool(k.s == "True");
                    return c;
                }
                if (k.s == "yield") fail("'yield' is not supported by this Python (generators will come later)");
                if (k.s == "lambda") return lambda();
                if (keyword(k.s)) invalid();
                p++;
                NP n = node(K::Name, k);
                n->s = k.s;
                return n;
            }
            case Token::Op: break;
            default: invalid();
        }
        if (k.s == "...") {
            p++;
            NP c = node(K::Const, k);
            c->v = in.Ellipsis;
            return c;
        }
        if (k.s == "(") {
            p++;
            if (accept_op(")")) {
                NP tup = node(K::Tuple, k);
                return tup;
            }
            if (kw("yield")) fail("'yield' is not supported by this Python (generators will come later)");
            NP first = star_or_test();
            if (kw("for")) {
                NP g = comprehension(K::GenExp, first, nullptr, ")");
                p++;
                return g;
            }
            if (accept_op(")")) {
                if (first->k == K::Starred) fail("cannot use starred expression here");
                return first;
            }
            NP tup = node(K::Tuple, k);
            tup->xs.push_back(first);
            while (accept_op(",")) {
                if (op(")")) break;
                tup->xs.push_back(star_or_test());
            }
            expect_op(")");
            return tup;
        }
        if (k.s == "[") {
            p++;
            NP l = node(K::List, k);
            if (accept_op("]")) return l;
            NP first = star_or_test();
            if (kw("for")) {
                NP c = comprehension(K::ListComp, first, nullptr, "]");
                p++;
                return c;
            }
            l->xs.push_back(first);
            while (accept_op(",")) {
                if (op("]")) break;
                l->xs.push_back(star_or_test());
            }
            expect_op("]");
            return l;
        }
        if (k.s == "{") {
            p++;
            NP d = node(K::Dict, k);
            if (accept_op("}")) return d;
            if (accept_op("**")) {
                d->xs.push_back(nullptr);
                d->ys.push_back(bitor_());
            } else {
                NP first = star_or_test();
                if (accept_op(":")) {
                    NP val = test();
                    if (kw("for")) {
                        NP c = comprehension(K::DictComp, first, val, "}");
                        p++;
                        return c;
                    }
                    d->xs.push_back(first);
                    d->ys.push_back(val);
                } else {
                    NP s = node(K::Set, k);
                    if (kw("for")) {
                        NP c = comprehension(K::SetComp, first, nullptr, "}");
                        p++;
                        return c;
                    }
                    s->xs.push_back(first);
                    while (accept_op(",")) {
                        if (op("}")) break;
                        s->xs.push_back(star_or_test());
                    }
                    expect_op("}");
                    return s;
                }
            }
            while (accept_op(",")) {
                if (op("}")) break;
                if (accept_op("**")) {
                    d->xs.push_back(nullptr);
                    d->ys.push_back(bitor_());
                    continue;
                }
                d->xs.push_back(test());
                expect_op(":");
                d->ys.push_back(test());
            }
            expect_op("}");
            return d;
        }
        invalid();
    }

    // adjacent strings are one; with an f-string among them the result is an f-string
    NP strings() {
        const Token &first = cur();
        bool any_f = false, any_bytes = false, any_text = false;
        size_t q = p;
        while (t[q].t == Token::String) {
            any_f |= t[q].fstr;
            (t[q].bytes ? any_bytes : any_text) = true;
            q++;
        }
        if (any_bytes && any_text) fail("cannot mix bytes and nonbytes literals");
        if (!any_f) {
            std::string s;
            while (cur().t == Token::String) s += t[p++].s;
            NP c = node(K::Const, first);
            c->v = in.mk_str(s);
            return c;
        }
        NP f = node(K::FStr, first);
        while (cur().t == Token::String) {
            const Token &k = t[p++];
            if (!k.fstr) {
                NP c = node(K::Const, k);
                c->v = in.mk_str(k.s);
                f->xs.push_back(c);
            } else
                fstring(*f, k.s, k.raw, k);
        }
        return f;
    }

    void fstring(Node &f, const std::string &s, bool raw, const Token &at) {
        std::string lit;
        auto flush = [&] {
            if (lit.empty()) return;
            NP c = node(K::Const, at);
            c->v = in.mk_str(decode_escapes(lit, raw, file, at.line));
            f.xs.push_back(c);
            lit.clear();
        };
        size_t i = 0;
        while (i < s.size()) {
            char c = s[i];
            if (c == '{' && i + 1 < s.size() && s[i + 1] == '{') {
                lit += '{';
                i += 2;
                continue;
            }
            if (c == '}') {
                if (i + 1 < s.size() && s[i + 1] == '}') {
                    lit += '}';
                    i += 2;
                    continue;
                }
                fail("f-string: single '}' is not allowed", &at);
            }
            if (c != '{') {
                lit += c;
                if (c == '\\' && i + 1 < s.size() && !raw) lit += s[++i];
                i++;
                continue;
            }
            flush();
            i++;
            // the expression: up to a ! : = or } outside brackets and strings
            size_t start = i;
            int depth = 0;
            char quote = 0;
            for (; i < s.size(); i++) {
                char d = s[i];
                if (quote) {
                    if (d == quote) quote = 0;
                    continue;
                }
                if (d == '\'' || d == '"') quote = d;
                else if (d == '(' || d == '[' || d == '{') depth++;
                else if (d == ')' || d == ']' || d == '}') {
                    if (depth == 0) break;
                    depth--;
                } else if (depth == 0 && (d == ':' || (d == '!' && i + 1 < s.size() && s[i + 1] != '='))) break;
            }
            if (i >= s.size()) fail("f-string: expecting '}'", &at);
            std::string expr = s.substr(start, i - start);
            std::string trimmed = expr;
            while (!trimmed.empty() && isspace((unsigned char)trimmed.back())) trimmed.pop_back();
            bool self_doc = false;
            if (!trimmed.empty() && trimmed.back() == '=' && trimmed.size() > 1 && !strchr("=!<>", trimmed[trimmed.size() - 2])) {
                self_doc = true;
                lit += expr;
                flush();
                expr = trimmed.substr(0, trimmed.size() - 1);
            }
            if (trimmed.empty()) fail("f-string: empty expression not allowed", &at);
            NP fv = node(K::Formatted, at);
            fv->a = parse_sub(expr, at.line);
            if (self_doc) fv->op = 'r';
            if (i < s.size() && s[i] == '!') {
                if (i + 1 >= s.size() || !strchr("rsa", s[i + 1])) fail("f-string: invalid conversion character: expected 's', 'r', or 'a'", &at);
                fv->op = s[i + 1];
                i += 2;
            }
            if (i < s.size() && s[i] == ':') {
                i++;
                size_t sp = i;
                int d2 = 0;
                for (; i < s.size(); i++) {
                    if (s[i] == '{') d2++;
                    else if (s[i] == '}') {
                        if (d2 == 0) break;
                        d2--;
                    }
                }
                NP spec = node(K::FStr, at);
                fstring(*spec, s.substr(sp, i - sp), raw, at);
                fv->b = spec;
                if (self_doc && fv->op == 'r') fv->op = 0;
            }
            if (i >= s.size() || s[i] != '}') fail("f-string: expecting '}'", &at);
            i++;
            f.xs.push_back(fv);
        }
        flush();
    }

    NP parse_sub(const std::string &expr, int line) {
        Parser sub(tokenize("(" + expr + ")", file), file, in);
        for (auto &k : sub.t) k.line = line;
        sub.scopes = scopes;
        NP e = sub.testlist_star();
        if (sub.cur().t != Token::Newline && sub.cur().t != Token::End) sub.invalid();
        return e;
    }

    // a, b, *c  (a tuple when there is a comma)
    NP testlist_star() {
        const Token &at = cur();
        NP first = star_or_test();
        if (!op(",")) return first;
        NP tup = node(K::Tuple, at);
        tup->xs.push_back(first);
        while (accept_op(",")) {
            if (end_of_list()) break;
            tup->xs.push_back(star_or_test());
        }
        return tup;
    }
    bool end_of_list() const {
        return cur().t == Token::Newline || cur().t == Token::End || op("=") || op(")") || op(":") || op(";") ||
               (cur().t == Token::Op && cur().s.size() >= 2 && cur().s.back() == '=' && cur().s != "==" && cur().s != "<=" && cur().s != ">=" && cur().s != "!=");
    }
    // the targets of for: stop before "in"
    NP target_list() {
        const Token &at = cur();
        auto one = [&]() -> NP {
            if (op("*")) {
                NP s = node(K::Starred);
                p++;
                s->a = bitor_();
                return s;
            }
            return bitor_();
        };
        NP first = one();
        if (!op(",")) return first;
        NP tup = node(K::Tuple, at);
        tup->xs.push_back(first);
        while (accept_op(",")) {
            if (kw("in") || op("=")) break;
            tup->xs.push_back(one());
        }
        return tup;
    }

    // ================= statements =================

    void params(FuncInfo &f, const char *close) {
        bool kwonly = false, defaults = false;
        std::unordered_set<std::string> seen;
        auto add = [&](const std::string &n, ParamKind k, NP def) {
            if (!seen.insert(n).second) fail("duplicate argument '" + n + "' in function definition");
            f.params.push_back({n, def, k});
        };
        while (!op(close)) {
            if (accept_op("/")) {
                if (!accept_op(",")) break;
                continue;
            }
            if (accept_op("**")) {
                std::string n = name();
                if (*close == ')' && accept_op(":")) test();
                add(n, P_DSTAR, nullptr);
                accept_op(",");
                if (!op(close)) fail("arguments cannot follow var-keyword argument");
                break;
            }
            if (accept_op("*")) {
                kwonly = true;
                if (op(",") || op(close)) {
                    if (op(close)) fail("named arguments must follow bare *");
                    p++;
                    continue;
                }
                std::string n = name();
                if (*close == ')' && accept_op(":")) test();
                add(n, P_STAR, nullptr);
            } else {
                std::string n = name();
                if (*close == ')' && accept_op(":")) test();
                NP def;
                if (accept_op("=")) def = test();
                if (!kwonly) {
                    if (def) defaults = true;
                    else if (defaults) fail("non-default argument follows default argument");
                }
                add(n, kwonly ? P_KWONLY : P_NORMAL, def);
            }
            if (!accept_op(",")) break;
        }
    }

    std::vector<NP> block() {
        std::vector<NP> body;
        if (cur().t != Token::Newline) {  // on the same line: if x: y = 1
            simple(body);
            return body;
        }
        p++;
        if (cur().t != Token::Indent) fail("expected an indented block");
        p++;
        while (cur().t != Token::Dedent && cur().t != Token::End) statement(body);
        if (cur().t == Token::Dedent) p++;
        return body;
    }

    void statement(std::vector<NP> &body) {
        const Token &k = cur();
        if (k.t == Token::Indent) fail("unexpected indent");
        if (k.t == Token::Op && k.s == "@") {
            std::vector<NP> decorators;
            while (accept_op("@")) {
                decorators.push_back(named_test());
                if (cur().t != Token::Newline) invalid();
                p++;
            }
            NP d;
            if (kw("def")) d = funcdef();
            else if (kw("class")) d = classdef();
            else if (kw("async")) fail("'async def' is not supported by this Python");
            else invalid();
            d->zs = decorators;
            body.push_back(d);
            return;
        }
        if (k.t == Token::Name) {
            const std::string &w = k.s;
            if (w == "if") return body.push_back(if_stmt());
            if (w == "while") {
                NP s = node(K::While);
                p++;
                s->a = named_test();
                expect_op(":");
                loops++;
                s->xs = block();
                loops--;
                if (accept_kw("else")) {
                    expect_op(":");
                    s->ys = block();
                }
                return body.push_back(s);
            }
            if (w == "for") {
                NP s = node(K::For);
                p++;
                s->a = target_list();
                bind_target(s->a.get());
                if (!accept_kw("in")) fail("expected 'in'");
                s->b = testlist_star();
                expect_op(":");
                loops++;
                s->xs = block();
                loops--;
                if (accept_kw("else")) {
                    expect_op(":");
                    s->ys = block();
                }
                return body.push_back(s);
            }
            if (w == "try") return body.push_back(try_stmt());
            if (w == "with") return body.push_back(with_stmt());
            if (w == "def") return body.push_back(funcdef());
            if (w == "class") return body.push_back(classdef());
            if (w == "async") fail("'async' is not supported by this Python");
        }
        simple(body);
    }

    NP if_stmt() {
        NP s = node(K::If);
        p++;  // if or elif
        s->a = named_test();
        expect_op(":");
        s->xs = block();
        if (kw("elif")) s->ys.push_back(if_stmt());
        else if (accept_kw("else")) {
            expect_op(":");
            s->ys = block();
        }
        return s;
    }

    NP try_stmt() {
        NP s = node(K::Try);
        p++;
        expect_op(":");
        s->xs = block();
        while (kw("except")) {
            NP h = node(K::Handler);
            p++;
            if (op("*")) fail("'except*' is not supported by this Python");
            if (!op(":")) {
                h->a = test();
                if (op(",")) {  // except A, B: (Python 2) is an error
                    fail("multiple exception types must be parenthesized");
                }
                if (accept_kw("as")) {
                    h->s = name();
                    bind(h->s);
                }
            }
            expect_op(":");
            h->xs = block();
            if (!s->ys.empty() && !s->ys.back()->a) fail("default 'except:' must be last", &t[p - 1]);
            s->ys.push_back(h);
        }
        if (accept_kw("else")) {
            if (s->ys.empty()) invalid();
            expect_op(":");
            s->zs = block();
        }
        if (accept_kw("finally")) {
            expect_op(":");
            s->ws = block();
            if (s->ws.empty()) s->ws.push_back(node(K::Pass));
        }
        if (s->ys.empty() && s->ws.empty()) fail("expected 'except' or 'finally' block");
        return s;
    }

    NP with_stmt() {
        NP s = node(K::With);
        p++;
        do {
            NP it = node(K::WithItem);
            it->a = test();
            if (accept_kw("as")) {
                it->b = target_list();
                bind_target(it->b.get());
            }
            s->ys.push_back(it);
        } while (accept_op(","));
        expect_op(":");
        s->xs = block();
        return s;
    }

    NP funcdef() {
        NP s = node(K::FuncDef);
        p++;
        s->s = name();
        bind(s->s);
        auto info = std::make_shared<FuncInfo>();
        info->name = s->s;
        info->filename = file;
        info->line = s->line;
        expect_op("(");
        params(*info, ")");
        expect_op(")");
        if (accept_op("->")) test();
        expect_op(":");
        scopes.push_back(info.get());
        for (auto &pa : info->params) info->locals.insert(pa.name);
        int saved = loops;
        loops = 0;
        funcs++;
        info->body = block();
        funcs--;
        loops = saved;
        scopes.pop_back();
        finish(info.get());
        s->fn = info;
        return s;
    }

    NP classdef() {
        NP s = node(K::ClassDef);
        p++;
        s->s = name();
        bind(s->s);
        if (accept_op("(")) {
            Node args(K::Call, s->line, s->col);
            call_args(args);
            s->xs = args.xs;
            s->ys = args.ys;
            s->names = args.names;
        }
        expect_op(":");
        auto info = std::make_shared<FuncInfo>();
        info->is_class = true;
        info->name = s->s;
        info->filename = file;
        info->line = s->line;
        scopes.push_back(info.get());
        int saved = loops, saved_f = funcs;
        loops = 0;
        funcs = 0;
        info->body = block();
        loops = saved;
        funcs = saved_f;
        scopes.pop_back();
        finish(info.get());
        s->fn = info;
        return s;
    }

    void simple(std::vector<NP> &body) {
        for (;;) {
            body.push_back(small());
            if (!accept_op(";")) break;
            if (cur().t == Token::Newline) break;
        }
        if (cur().t != Token::Newline && cur().t != Token::End) invalid();
        if (cur().t == Token::Newline) p++;
    }

    std::string dotted() {
        std::string n = name();
        while (accept_op(".")) n += "." + name();
        return n;
    }

    NP small() {
        const Token &k = cur();
        if (k.t == Token::Name) {
            const std::string &w = k.s;
            if (w == "pass") return p++, node(K::Pass, k);
            if (w == "break" || w == "continue") {
                if (!loops) fail("'" + w + "' outside loop");
                p++;
                return node(w == "break" ? K::Break : K::Continue, k);
            }
            if (w == "return") {
                if (!funcs) fail("'return' outside function");
                NP s = node(K::Return);
                p++;
                if (cur().t != Token::Newline && !op(";") && cur().t != Token::End) s->a = testlist_star();
                return s;
            }
            if (w == "raise") {
                NP s = node(K::Raise);
                p++;
                if (cur().t != Token::Newline && !op(";") && cur().t != Token::End) {
                    s->a = test();
                    if (accept_kw("from")) s->b = test();
                }
                return s;
            }
            if (w == "global" || w == "nonlocal") {
                NP s = node(w == "global" ? K::Global : K::Nonlocal);
                p++;
                do s->names.push_back(name());
                while (accept_op(","));
                FuncInfo *f = scope();
                if (w == "nonlocal" && (!f || f->is_class)) fail("nonlocal declaration not allowed at module level");
                for (auto &n : s->names) {
                    if (f && (w == "global" ? f->nonlocals.count(n) : f->globals.count(n)))
                        fail("name '" + n + "' is nonlocal and global");
                    if (f) (w == "global" ? f->globals : f->nonlocals).insert(n);
                }
                return s;
            }
            if (w == "del") {
                NP s = node(K::Del);
                p++;
                NP x = target_list();
                if (x->k == K::Tuple) s->xs = x->xs;
                else s->xs.push_back(x);
                for (auto &e : s->xs) bind_target(e.get(), true);
                return s;
            }
            if (w == "assert") {
                NP s = node(K::Assert);
                p++;
                s->a = test();
                if (accept_op(",")) s->b = test();
                return s;
            }
            if (w == "import") {
                NP s = node(K::Import);
                p++;
                do {
                    std::string m = dotted();
                    std::string as;
                    if (accept_kw("as")) as = name();
                    s->names.push_back(m);
                    s->alias.push_back(as);
                    bind(as.empty() ? m.substr(0, m.find('.')) : as);
                } while (accept_op(","));
                return s;
            }
            if (w == "from") {
                NP s = node(K::ImportFrom);
                p++;
                while (op(".") || op("...")) s->op += cur().s.size(), p++;
                if (!kw("import")) s->s = dotted();
                if (!accept_kw("import")) fail("invalid syntax (expected 'import')");
                if (accept_op("*")) {
                    s->names.push_back("*");
                    s->alias.push_back("");
                    return s;
                }
                bool paren = accept_op("(");
                do {
                    if (paren && op(")")) break;
                    std::string n = name(), as;
                    if (accept_kw("as")) as = name();
                    s->names.push_back(n);
                    s->alias.push_back(as);
                    bind(as.empty() ? n : as);
                } while (accept_op(","));
                if (paren) expect_op(")");
                return s;
            }
            if (w == "yield") fail("'yield' is not supported by this Python (generators will come later)");
        }
        // an expression, an assignment or an augmented assignment
        NP x = testlist_star();
        if (op("=")) {
            NP s = node(K::Assign, k);
            std::vector<NP> chain{x};
            while (accept_op("=")) {
                if (kw("yield")) fail("'yield' is not supported by this Python (generators will come later)");
                chain.push_back(testlist_star());
            }
            s->a = chain.back();
            chain.pop_back();
            for (auto &tg : chain) bind_target(tg.get());
            s->xs = chain;
            return s;
        }
        if (cur().t == Token::Op && cur().s.size() >= 2 && cur().s.back() == '=' && cur().s != "==" && cur().s != "<=" && cur().s != ">=" && cur().s != "!=") {
            std::string o = cur().s.substr(0, cur().s.size() - 1);
            int code = o == "+" ? O_ADD : o == "-" ? O_SUB : o == "*" ? O_MUL : o == "/" ? O_DIV : o == "//" ? O_FLOORDIV : o == "%" ? O_MOD
                     : o == "**" ? O_POW : o == "@" ? O_MATMUL : o == "<<" ? O_LSHIFT : o == ">>" ? O_RSHIFT : o == "&" ? O_AND
                     : o == "|" ? O_OR : o == "^" ? O_XOR : 0;
            if (!code) invalid();
            if (x->k != K::Name && x->k != K::Attr && x->k != K::Subscript)
                throw SyntaxErr{"'" + std::string(x->k == K::Tuple ? "tuple" : "expression") + "' is an illegal expression for augmented assignment", file, x->line, x->col, false};
            p++;
            NP s = node(K::AugAssign, k);
            s->op = code;
            s->a = x;
            s->b = testlist_star();
            bind_target(x.get());
            return s;
        }
        if (op(":")) {  // x: int = 1 (the annotation is read and not used)
            p++;
            if (x->k != K::Name && x->k != K::Attr && x->k != K::Subscript) fail("illegal target for annotation");
            test();
            NP s = node(K::AnnAssign, k);
            s->a = x;
            if (accept_op("=")) {
                s->b = testlist_star();
                bind_target(x.get());
            }
            return s;
        }
        NP s = node(K::ExprS, k);
        s->a = x;
        return s;
    }
};

}  // namespace

std::vector<NP> parse_module(const std::string &src, const std::string &filename, Interp &in) {
    Parser ps(tokenize(src, filename), filename, in);
    std::vector<NP> body;
    while (ps.cur().t != Token::End) {
        if (ps.cur().t == Token::Newline) {
            ps.p++;
            continue;
        }
        ps.statement(body);
    }
    return body;
}

NP parse_expression(const std::string &src, const std::string &filename, int line, Interp &in) {
    Parser ps(tokenize(src, filename), filename, in);
    while (ps.cur().t == Token::Newline || ps.cur().t == Token::Indent) ps.p++;
    NP e = ps.testlist_star();
    while (ps.cur().t == Token::Newline || ps.cur().t == Token::Dedent) ps.p++;
    if (ps.cur().t != Token::End) ps.invalid();
    (void)line;
    return e;
}

}  // namespace py
