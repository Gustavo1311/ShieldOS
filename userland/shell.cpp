// Shield OS - Shield Shell (shsh).
// Features: pipes |, redirections > >> < 2> 2>&1, &&, ||, ;, &, variables
// ($VAR ${VAR} $? $$ $# $@ $0-$9), $(command), quotes, ~, wildcards * ?,
// aliases, scripts, line editing with history (arrows) and completion (Tab).
// Privacy: the history stays in memory only and is never written to disk.
#include "ulib.h"
#include <cstring>
#include <cstdlib>
#include <algorithm>
#include <set>

// tell the terminal where the command being typed starts, and that it ended (see TerminalEmulator)
#define EDIT_ON "\033[?7701h"
#define EDIT_OFF "\033[?7701l"

namespace {

struct Token {
    bool op = false;
    std::string text;
    bool glob = false;
};

struct Redir {
    int fd;
    int kind;  // 0 '>', 1 '>>', 2 '<', 3 dup to stdout
    std::string target;
};

struct Cmd {
    std::vector<std::string> argv;
    std::vector<Redir> redirs;
    std::vector<std::pair<std::string, std::string>> assigns;
};

struct Pipeline {
    std::vector<Cmd> cmds;
    bool bg = false;
    std::string text;
};

struct Item {
    Pipeline p;
    std::string next_op;
};

struct Job {
    int id;
    int pgid;
    std::vector<int> pids;
    std::string cmd;
};

const char *kBuiltins[] = {"cd", "exit", "logout", "export", "unset", "history", "source", ".", "jobs",
                           "wait", "umask", "alias", "unalias", "read", "shift", nullptr};

bool is_builtin(const std::string &s) {
    for (int i = 0; kBuiltins[i]; i++)
        if (s == kBuiltins[i]) return true;
    return false;
}

bool valid_name(const std::string &s) {
    if (s.empty() || !(isalpha((unsigned char)s[0]) || s[0] == '_')) return false;
    for (char c : s)
        if (!(isalnum((unsigned char)c) || c == '_')) return false;
    return true;
}

bool glob_match(const char *p, const char *s) {
    while (*p) {
        if (*p == '*') {
            p++;
            if (!*p) return true;
            for (; *s; s++)
                if (glob_match(p, s)) return true;
            return glob_match(p, s);
        }
        if (!*s) return false;
        if (*p == '[') {
            const char *e = strchr(p, ']');
            if (e) {
                bool neg = p[1] == '!' || p[1] == '^', ok = false;
                for (const char *c = p + 1 + (neg ? 1 : 0); c < e; c++) {
                    if (c + 2 < e && c[1] == '-') {
                        if (*s >= c[0] && *s <= c[2]) ok = true;
                        c += 2;
                    } else if (*c == *s) {
                        ok = true;
                    }
                }
                if (ok == neg) return false;
                p = e + 1;
                s++;
                continue;
            }
        }
        if (*p != '?' && *p != *s) return false;
        p++;
        s++;
    }
    return !*s;
}

class Shell {
public:
    std::vector<std::string> history;
    std::vector<std::string> positional{"sh"};
    std::map<std::string, std::string> aliases;
    std::vector<Job> jobs;
    int next_job = 1;
    int last_status = 0;
    bool interactive = false;
    bool should_exit = false;
    int exit_code = 0;
    int my_pgid = 0;

    // ---------- expansion ----------

    std::string var_value(const std::string &name) {
        if (name == "?") return std::to_string(last_status);
        if (name == "$") return std::to_string(sys_getpid());
        if (name == "#") return std::to_string(positional.size() - 1);
        if (name == "@" || name == "*") {
            std::string s;
            for (size_t i = 1; i < positional.size(); i++) s += (i > 1 ? " " : "") + positional[i];
            return s;
        }
        if (name.size() == 1 && isdigit((unsigned char)name[0])) {
            size_t i = (size_t)(name[0] - '0');
            return i < positional.size() ? positional[i] : "";
        }
        return u::getenv(name.c_str());
    }

    std::string command_subst(const std::string &cmd) {
        int pfd[2];
        if (sys_pipe(pfd) < 0) return "";
        std::vector<std::string> av = {"sh", "-c", cmd};
        av.insert(av.end(), positional.begin(), positional.end());  // $0, $1... work inside $( )
        int pid = u::spawn(av, -1, -1, pfd[1], -1, -1, "/bin/sh");
        sys_close(pfd[1]);
        std::string out;
        if (pid >= 0) {
            u::read_fd_all(pfd[0], out);
            int st;
            sys_waitpid(pid, &st, 0);
        }
        sys_close(pfd[0]);
        while (!out.empty() && (out.back() == '\n' || out.back() == '\r')) out.pop_back();
        return out;
    }

    // expands $... starting at line[i] (which points to '$'); advances i
    void expand_dollar(const std::string &line, size_t &i, std::string &out) {
        size_t n = line.size();
        i++;
        if (i >= n) {
            out += '$';
            return;
        }
        char c = line[i];
        if (c == '(' && i + 1 < n && line[i + 1] == '(') {
            size_t e = line.find("))", i + 2);
            if (e != std::string::npos) {
                out += arith(line.substr(i + 2, e - i - 2));
                i = e + 2;
                return;
            }
        }
        if (c == '(') {
            int depth = 1;
            size_t j = i + 1;
            char q = 0;
            for (; j < n; j++) {
                char d = line[j];
                if (q) {
                    if (d == q) q = 0;
                    continue;
                }
                if (d == '\'' || d == '"') q = d;
                else if (d == '(') depth++;
                else if (d == ')' && --depth == 0) break;
            }
            out += command_subst(line.substr(i + 1, j - i - 1));
            i = j < n ? j + 1 : n;
            return;
        }
        if (c == '{') {
            size_t e = line.find('}', i);
            if (e == std::string::npos) {
                out += "${";
                i++;
                return;
            }
            out += var_value(line.substr(i + 1, e - i - 1));
            i = e + 1;
            return;
        }
        if (c == '?' || c == '$' || c == '#' || c == '@' || c == '*' || isdigit((unsigned char)c)) {
            out += var_value(std::string(1, c));
            i++;
            return;
        }
        if (isalpha((unsigned char)c) || c == '_') {
            size_t j = i;
            while (j < n && (isalnum((unsigned char)line[j]) || line[j] == '_')) j++;
            out += var_value(line.substr(i, j - i));
            i = j;
            return;
        }
        out += '$';
    }

    bool tokenize(const std::string &line, std::vector<Token> &toks, std::string &error) {
        size_t i = 0, n = line.size();
        while (i < n) {
            char c = line[i];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
                i++;
                continue;
            }
            if (c == '#') break;
            Token t;
            if (c == '2' && i + 1 < n && line[i + 1] == '>' && (i == 0 || isspace((unsigned char)line[i - 1]))) {
                t.op = true;
                if (line.compare(i, 4, "2>&1") == 0) { t.text = "2>&1"; i += 4; }
                else if (line.compare(i, 3, "2>>") == 0) { t.text = "2>>"; i += 3; }
                else { t.text = "2>"; i += 2; }
                toks.push_back(t);
                continue;
            }
            if (strchr("|&;<>", c)) {
                t.op = true;
                if ((c == '|' || c == '&' || c == '>') && i + 1 < n && line[i + 1] == c) {
                    t.text = std::string(2, c);
                    i += 2;
                } else {
                    t.text = std::string(1, c);
                    i++;
                }
                toks.push_back(t);
                continue;
            }
            bool quoted = false;
            while (i < n && !isspace((unsigned char)line[i]) && !strchr("|&;<>", line[i])) {
                c = line[i];
                if (c == '\\' && i + 1 < n) {
                    t.text += line[i + 1];
                    i += 2;
                    continue;
                }
                if (c == '\'') {
                    size_t e = line.find('\'', i + 1);
                    if (e == std::string::npos) {
                        error = "aspas simples sem fechamento";
                        return false;
                    }
                    t.text += line.substr(i + 1, e - i - 1);
                    i = e + 1;
                    quoted = true;
                    continue;
                }
                if (c == '"') {
                    i++;
                    bool closed = false;
                    while (i < n) {
                        char d = line[i];
                        if (d == '"') {
                            closed = true;
                            i++;
                            break;
                        }
                        if (d == '\\' && i + 1 < n && strchr("\"\\$`", line[i + 1])) {
                            t.text += line[i + 1];
                            i += 2;
                            continue;
                        }
                        if (d == '$') {
                            expand_dollar(line, i, t.text);
                            continue;
                        }
                        t.text += d;
                        i++;
                    }
                    if (!closed) {
                        error = "aspas duplas sem fechamento";
                        return false;
                    }
                    quoted = true;
                    continue;
                }
                if (c == '$') {
                    expand_dollar(line, i, t.text);
                    continue;
                }
                if (c == '~' && t.text.empty() && !quoted &&
                    (i + 1 == n || line[i + 1] == '/' || isspace((unsigned char)line[i + 1]))) {
                    t.text += u::home();
                    i++;
                    continue;
                }
                if (c == '*' || c == '?' || c == '[') t.glob = true;
                t.text += c;
                i++;
            }
            if (t.text.empty() && !quoted) continue;
            toks.push_back(t);
        }
        return true;
    }

    std::vector<std::string> glob_expand(const std::string &pat) {
        std::vector<std::string> res;
        std::string dir, base = pat, prefix;
        size_t sl = pat.rfind('/');
        if (sl != std::string::npos) {
            dir = pat.substr(0, sl + 1);
            base = pat.substr(sl + 1);
            prefix = dir;
        }
        if (dir.find_first_of("*?[") != std::string::npos) return {pat};
        std::vector<kdirent_t> ents;
        if (u::list_dir(dir.empty() ? "." : dir, ents) < 0) return {pat};
        for (auto &e : ents) {
            if (e.name[0] == '.' && base[0] != '.') continue;
            if (glob_match(base.c_str(), e.name)) res.push_back(prefix + e.name);
        }
        if (res.empty()) res.push_back(pat);
        return res;
    }

    bool parse(const std::vector<Token> &toks, std::vector<Item> &items, std::string &error) {
        Item cur;
        Cmd cmd;
        int pending_fd = -1, pending_kind = -1;
        auto flush_cmd = [&]() -> bool {
            if (pending_kind >= 0) {
                error = "redirecionamento sem destino";
                return false;
            }
            if (cmd.argv.empty() && cmd.assigns.empty() && cmd.redirs.empty()) return true;
            cur.p.cmds.push_back(cmd);
            cmd = Cmd();
            return true;
        };
        for (size_t k = 0; k < toks.size(); k++) {
            const Token &t = toks[k];
            if (!t.op) {
                if (pending_kind >= 0) {
                    cmd.redirs.push_back({pending_fd, pending_kind, t.text});
                    pending_kind = -1;
                    continue;
                }
                size_t eq = t.text.find('=');
                if (cmd.argv.empty() && eq != std::string::npos && eq > 0 && valid_name(t.text.substr(0, eq))) {
                    cmd.assigns.push_back({t.text.substr(0, eq), t.text.substr(eq + 1)});
                    continue;
                }
                if (cmd.argv.empty() && aliases.count(t.text)) {
                    for (auto &w : u::split_ws(aliases[t.text])) cmd.argv.push_back(w);
                    continue;
                }
                if (t.glob) {
                    for (auto &g : glob_expand(t.text)) cmd.argv.push_back(g);
                } else {
                    cmd.argv.push_back(t.text);
                }
                if (!cur.p.text.empty()) cur.p.text += " ";
                cur.p.text += t.text;
                continue;
            }
            const std::string &op = t.text;
            if (op == ">" || op == ">>" || op == "<" || op == "2>" || op == "2>>") {
                if (pending_kind >= 0) {
                    error = "erro de sintaxe perto de '" + op + "'";
                    return false;
                }
                pending_fd = op[0] == '2' ? 2 : (op == "<" ? 0 : 1);
                pending_kind = op == "<" ? 2 : (op.find(">>") != std::string::npos ? 1 : 0);
                continue;
            }
            if (op == "2>&1") {
                cmd.redirs.push_back({2, 3, ""});
                continue;
            }
            if (op == "|") {
                if (cmd.argv.empty()) {
                    error = "erro de sintaxe perto de '|'";
                    return false;
                }
                if (!flush_cmd()) return false;
                cur.p.text += " |";
                continue;
            }
            if (op == ";" || op == "&&" || op == "||" || op == "&") {
                if (!flush_cmd()) return false;
                if (cur.p.cmds.empty()) {
                    if (op == ";") continue;
                    error = "erro de sintaxe perto de '" + op + "'";
                    return false;
                }
                cur.p.bg = op == "&";
                cur.next_op = op == "&" ? ";" : op;
                items.push_back(cur);
                cur = Item();
                continue;
            }
            error = "operador desconhecido '" + op + "'";
            return false;
        }
        if (!flush_cmd()) return false;
        if (!cur.p.cmds.empty()) items.push_back(cur);
        else if (!items.empty() && (items.back().next_op == "&&" || items.back().next_op == "||")) {
            error = "comando incompleto";
            return false;
        }
        return true;
    }


    // ---------- arithmetic $(( )) ----------
    struct Arith {
        Shell *sh;
        std::string e;
        size_t i = 0;
        bool err = false;
        void ws() { while (i < e.size() && isspace((unsigned char)e[i])) i++; }
        long primary() {
            ws();
            if (i < e.size() && e[i] == '(') {
                i++;
                long v = expr();
                ws();
                if (i < e.size() && e[i] == ')') i++;
                else err = true;
                return v;
            }
            if (i < e.size() && (e[i] == '-' || e[i] == '+' || e[i] == '!')) {
                char op = e[i++];
                long v = primary();
                return op == '-' ? -v : op == '!' ? !v : v;
            }
            if (i < e.size() && e[i] == '$') i++;
            if (i < e.size() && (isalpha((unsigned char)e[i]) || e[i] == '_')) {
                size_t j = i;
                while (j < e.size() && (isalnum((unsigned char)e[j]) || e[j] == '_')) j++;
                std::string v = sh->var_value(e.substr(i, j - i));
                i = j;
                return atol(v.c_str());
            }
            if (i < e.size() && isdigit((unsigned char)e[i])) {
                long v = 0;
                while (i < e.size() && isdigit((unsigned char)e[i])) v = v * 10 + (e[i++] - '0');
                return v;
            }
            err = true;
            return 0;
        }
        long term() {
            long v = primary();
            for (;;) {
                ws();
                if (i >= e.size()) return v;
                char op = e[i];
                if (op != '*' && op != '/' && op != '%') return v;
                i++;
                long r = primary();
                if ((op == '/' || op == '%') && r == 0) { err = true; return 0; }
                v = op == '*' ? v * r : op == '/' ? v / r : v % r;
            }
        }
        long sum() {
            long v = term();
            for (;;) {
                ws();
                if (i >= e.size() || (e[i] != '+' && e[i] != '-')) return v;
                char op = e[i++];
                long r = term();
                v = op == '+' ? v + r : v - r;
            }
        }
        long expr() {
            long v = sum();
            ws();
            const char *ops[] = {"<=", ">=", "==", "!=", "<", ">", nullptr};
            for (int k = 0; ops[k]; k++) {
                size_t l = strlen(ops[k]);
                if (e.compare(i, l, ops[k]) == 0) {
                    i += l;
                    long r = sum();
                    std::string o = ops[k];
                    return o == "<=" ? v <= r : o == ">=" ? v >= r : o == "==" ? v == r : o == "!=" ? v != r : o == "<" ? v < r : v > r;
                }
            }
            return v;
        }
    };

    std::string arith(const std::string &expr) {
        Arith a{this, expr};
        long v = a.expr();
        a.ws();
        if (a.err || a.i < expr.size()) {
            u::err("sh: expressao aritmetica invalida: %s\n", expr.c_str());
            return "0";
        }
        return std::to_string(v);
    }

    // ---------- flow control (if / while / for) ----------
    struct Block {
        int kind = 0;  // 0 simples, 1 if, 2 while, 3 for
        std::string text;
        std::vector<std::pair<std::vector<Block>, std::vector<Block>>> branches;
        std::vector<Block> else_body, cond, body;
        std::string var, words;
    };

    static std::string first_word(const std::string &s) {
        size_t e = s.find_first_of(" \t");
        return e == std::string::npos ? s : s.substr(0, e);
    }
    static std::string rest_of(const std::string &s) {
        size_t e = s.find_first_of(" \t");
        return e == std::string::npos ? "" : u::trim(s.substr(e));
    }

    // splits into commands at line breaks and ';' (outside quotes and $( ))
    std::vector<std::string> segments(const std::string &text) {
        std::vector<std::string> out;
        std::string cur;
        char q = 0;
        int depth = 0;
        auto push = [&]() {
            std::string t = u::trim(cur);
            cur.clear();
            while (!t.empty()) {
                std::string w = first_word(t);
                if ((w == "then" || w == "do" || w == "else") && t.size() > w.size()) {
                    out.push_back(w);
                    t = rest_of(t);
                    continue;
                }
                out.push_back(t);
                break;
            }
        };
        for (size_t i = 0; i < text.size(); i++) {
            char c = text[i];
            if (q) {
                if (c == '\\' && q == '"' && i + 1 < text.size()) { cur += c; cur += text[++i]; continue; }
                if (c == q) q = 0;
                cur += c;
                continue;
            }
            if (c == '\\' && i + 1 < text.size()) { cur += c; cur += text[++i]; continue; }
            if (c == '\'' || c == '"') { q = c; cur += c; continue; }
            if (c == '(') depth++;
            if (c == ')' && depth > 0) depth--;
            if (c == '#' && (cur.empty() || isspace((unsigned char)cur.back())) && depth == 0) {
                while (i + 1 < text.size() && text[i + 1] != '\n') i++;
                continue;
            }
            if ((c == '\n' || c == ';') && depth == 0) {
                if (c == ';' && i + 1 < text.size() && text[i + 1] == ';') { cur += ";;"; i++; continue; }
                push();
                continue;
            }
            cur += c;
        }
        push();
        return out;
    }

    bool parse_blocks(const std::vector<std::string> &seg, size_t &pos, std::vector<Block> &out,
                      const std::vector<std::string> &terms, std::string &term, std::string &err) {
        auto is_term = [&](const std::string &w) { return std::find(terms.begin(), terms.end(), w) != terms.end(); };
        while (pos < seg.size()) {
            const std::string &s = seg[pos];
            std::string w = first_word(s);
            if (is_term(w)) {
                term = w;
                return true;
            }
            pos++;
            if (w == "if") {
                Block b;
                b.kind = 1;
                std::string c0 = rest_of(s);
                for (;;) {
                    std::vector<Block> cond, body;
                    if (!c0.empty()) cond.push_back(Block{0, c0});
                    std::string t;
                    if (!parse_blocks(seg, pos, cond, {"then"}, t, err)) return false;
                    pos++;
                    if (!parse_blocks(seg, pos, body, {"elif", "else", "fi"}, t, err)) return false;
                    b.branches.push_back({cond, body});
                    if (t == "elif") {
                        c0 = rest_of(seg[pos]);
                        pos++;
                        continue;
                    }
                    if (t == "else") {
                        pos++;
                        if (!parse_blocks(seg, pos, b.else_body, {"fi"}, t, err)) return false;
                    }
                    pos++;
                    break;
                }
                out.push_back(b);
            } else if (w == "while" || w == "until") {
                Block b;
                b.kind = 2;
                b.var = w;
                std::string c0 = rest_of(s), t;
                if (!c0.empty()) b.cond.push_back(Block{0, c0});
                if (!parse_blocks(seg, pos, b.cond, {"do"}, t, err)) return false;
                pos++;
                if (!parse_blocks(seg, pos, b.body, {"done"}, t, err)) return false;
                pos++;
                out.push_back(b);
            } else if (w == "for") {
                Block b;
                b.kind = 3;
                std::string r = rest_of(s);
                b.var = first_word(r);
                std::string after = rest_of(r);
                if (!valid_name(b.var)) {
                    err = "for: nome de variavel invalido";
                    return false;
                }
                if (first_word(after) == "in") b.words = rest_of(after);
                else b.words = "\"$@\"";
                std::string t;
                std::vector<Block> dummy;
                if (!parse_blocks(seg, pos, dummy, {"do"}, t, err)) return false;
                pos++;
                if (!parse_blocks(seg, pos, b.body, {"done"}, t, err)) return false;
                pos++;
                out.push_back(b);
            } else if (w == "then" || w == "do" || w == "else" || w == "elif" || w == "fi" || w == "done") {
                err = "erro de sintaxe perto de '" + w + "'";
                return false;
            } else {
                out.push_back(Block{0, s});
            }
        }
        if (!terms.empty()) {
            err = "INCOMPLETO";
            return false;
        }
        return true;
    }

    void exec_blocks(const std::vector<Block> &bs) {
        for (auto &b : bs) {
            if (should_exit || (sys_interrupted() && !interactive)) return;
            if (b.kind == 0) {
                run_line(b.text);
            } else if (b.kind == 1) {
                bool done = false;
                for (auto &br : b.branches) {
                    exec_blocks(br.first);
                    if (last_status == 0) {
                        exec_blocks(br.second);
                        done = true;
                        break;
                    }
                }
                if (!done) {
                    if (b.else_body.empty()) last_status = 0;
                    else exec_blocks(b.else_body);
                }
            } else if (b.kind == 2) {
                long guard = 0;
                for (;;) {
                    exec_blocks(b.cond);
                    bool ok = b.var == "while" ? last_status == 0 : last_status != 0;
                    if (!ok || should_exit || sys_interrupted() || ++guard > 1000000) break;
                    exec_blocks(b.body);
                }
                last_status = 0;
            } else {
                std::vector<Token> toks;
                std::string error;
                if (!tokenize(b.words, toks, error)) {
                    u::err("sh: %s\n", error.c_str());
                    last_status = 2;
                    continue;
                }
                std::vector<std::string> items;
                for (auto &t : toks) {
                    if (t.op) continue;
                    if (t.glob)
                        for (auto &g : glob_expand(t.text)) items.push_back(g);
                    else if (b.words == "\"$@\"")
                        for (size_t k = 1; k < positional.size(); k++) items.push_back(positional[k]);
                    else
                        items.push_back(t.text);
                }
                for (auto &it : items) {
                    if (should_exit || sys_interrupted()) break;
                    sys_setenv(b.var.c_str(), it.c_str());
                    exec_blocks(b.body);
                }
            }
        }
    }

    // runs a complete text; returns false if an if/while/for was not closed
    bool run_text(const std::string &text, bool allow_incomplete) {
        auto seg = segments(text);
        std::vector<Block> blocks;
        size_t pos = 0;
        std::string term, err;
        if (!parse_blocks(seg, pos, blocks, {}, term, err)) {
            if (err == "INCOMPLETO" && allow_incomplete) return false;
            u::err("sh: %s\n", err == "INCOMPLETO" ? u::tr("fim inesperado: faltou fechar if/while/for (fi/done)") : err.c_str());
            last_status = 2;
            return true;
        }
        exec_blocks(blocks);
        return true;
    }

    // ---------- execution ----------

    int open_redir(const Redir &r) {
        if (r.kind == 2) return sys_open(r.target.c_str(), K_O_RDONLY, 0);
        return sys_open(r.target.c_str(), K_O_WRONLY | K_O_CREAT | (r.kind == 1 ? K_O_APPEND : K_O_TRUNC), 0644);
    }

    int run_builtin(const std::vector<std::string> &a) {
        const std::string &c = a[0];
        if (c == "cd") {
            std::string target = a.size() > 1 ? a[1] : u::home();
            if (target == "-") target = u::getenv("OLDPWD", u::cwd());
            std::string old = u::cwd();
            int r = sys_chdir(target.c_str());
            if (r < 0) {
                u::err("cd: %s: %s\n", target.c_str(), u::strerr(r).c_str());
                return 1;
            }
            sys_setenv("OLDPWD", old.c_str());
            sys_setenv("PWD", u::cwd().c_str());
            return 0;
        }
        if (c == "exit" || c == "logout") {
            should_exit = true;
            exit_code = a.size() > 1 ? atoi(a[1].c_str()) : last_status;
            return exit_code;
        }
        if (c == "export") {
            if (a.size() == 1) {
                char **env;
                sys_environ(&env);
                for (int i = 0; env[i]; i++) u::out("export %s\n", env[i]);
                sys_freeenv(env);
                return 0;
            }
            for (size_t i = 1; i < a.size(); i++) {
                size_t eq = a[i].find('=');
                std::string name = a[i].substr(0, eq);
                if (!valid_name(name)) {
                    u::err("export: nome invalido: %s\n", name.c_str());
                    return 1;
                }
                if (eq != std::string::npos) sys_setenv(name.c_str(), a[i].substr(eq + 1).c_str());
                else if (!sys_getenv(name.c_str())) sys_setenv(name.c_str(), "");
            }
            return 0;
        }
        if (c == "unset") {
            for (size_t i = 1; i < a.size(); i++) sys_unsetenv(a[i].c_str());
            return 0;
        }
        if (c == "history") {
            if (a.size() > 1 && a[1] == "-c") {
                for (auto &h : history) secure_zero(&h[0], h.size());
                history.clear();
                return 0;
            }
            for (size_t i = 0; i < history.size(); i++) u::out("%5zu  %s\n", i + 1, history[i].c_str());
            return 0;
        }
        if (c == "source" || c == ".") {
            if (a.size() < 2) {
                u::err("%s: falta o arquivo\n", c.c_str());
                return 2;
            }
            std::string data;
            int r = u::read_file(a[1], data);
            if (r < 0) {
                u::err("%s: %s: %s\n", c.c_str(), a[1].c_str(), u::strerr(r).c_str());
                return 1;
            }
            run_script_text(data);
            return last_status;
        }
        if (c == "jobs") {
            for (auto &j : jobs) u::out("[%d]  Executando  %s\n", j.id, j.cmd.c_str());
            return 0;
        }
        if (c == "wait") {
            for (auto &j : jobs)
                for (int pid : j.pids) {
                    int st;
                    sys_waitpid(pid, &st, 0);
                }
            jobs.clear();
            return 0;
        }
        if (c == "umask") {
            if (a.size() == 1) {
                u::out("%04o\n", sys_umask(-1));
                return 0;
            }
            sys_umask((int)strtol(a[1].c_str(), nullptr, 8));
            return 0;
        }
        if (c == "alias") {
            if (a.size() == 1) {
                for (auto &kv : aliases) u::out("alias %s='%s'\n", kv.first.c_str(), kv.second.c_str());
                return 0;
            }
            for (size_t i = 1; i < a.size(); i++) {
                size_t eq = a[i].find('=');
                if (eq == std::string::npos) {
                    if (aliases.count(a[i])) u::out("alias %s='%s'\n", a[i].c_str(), aliases[a[i]].c_str());
                    continue;
                }
                aliases[a[i].substr(0, eq)] = a[i].substr(eq + 1);
            }
            return 0;
        }
        if (c == "unalias") {
            for (size_t i = 1; i < a.size(); i++) aliases.erase(a[i]);
            return 0;
        }
        if (c == "read") {
            std::string line;
            bool ok = u::read_line(0, line);
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (a.size() > 1) {
                auto words = u::split_ws(line);
                for (size_t i = 1; i < a.size(); i++) {
                    std::string v;
                    if (i == a.size() - 1) {
                        for (size_t k = i - 1; k < words.size(); k++) v += (k > i - 1 ? " " : "") + words[k];
                    } else if (i - 1 < words.size()) {
                        v = words[i - 1];
                    }
                    sys_setenv(a[i].c_str(), v.c_str());
                }
            } else {
                sys_setenv("REPLY", line.c_str());
            }
            return ok ? 0 : 1;
        }
        if (c == "shift") {
            size_t k = a.size() > 1 ? (size_t)atoi(a[1].c_str()) : 1;
            while (k-- > 0 && positional.size() > 1) positional.erase(positional.begin() + 1);
            return 0;
        }
        return 1;
    }

    int run_builtin_redirected(const Cmd &cmd) {
        int saved[3] = {-1, -1, -1};
        int status = 0;
        for (auto &r : cmd.redirs) {
            int target = r.fd;
            if (saved[target] < 0) saved[target] = sys_dup(target);
            if (r.kind == 3) {
                sys_dup2(1, 2);
                continue;
            }
            int fd = open_redir(r);
            if (fd < 0) {
                u::err("sh: %s: %s\n", r.target.c_str(), u::strerr(fd).c_str());
                status = 1;
                break;
            }
            sys_dup2(fd, target);
            sys_close(fd);
        }
        if (status == 0) status = run_builtin(cmd.argv);
        for (int i = 0; i < 3; i++) {
            if (saved[i] >= 0) {
                sys_dup2(saved[i], i);
                sys_close(saved[i]);
            }
        }
        return status;
    }

    int run_pipeline(Pipeline &pl) {
        size_t n = pl.cmds.size();
        if (n == 1 && pl.cmds[0].argv.empty()) {
            for (auto &kv : pl.cmds[0].assigns) sys_setenv(kv.first.c_str(), kv.second.c_str());
            return 0;
        }
        if (n == 1 && is_builtin(pl.cmds[0].argv[0]) && !pl.bg) return run_builtin_redirected(pl.cmds[0]);

        std::vector<int> pids;
        int pgid = 0, prev_read = -1, status = 0;
        bool last_spawned = false;
        for (size_t i = 0; i < n; i++) {
            Cmd &cmd = pl.cmds[i];
            int in = prev_read, out = -1, errfd = -1, next_read = -1, pipe_w = -1;
            std::vector<int> opened;
            if (i + 1 < n) {
                int pfd[2];
                if (sys_pipe(pfd) < 0) {
                    u::err("sh: nao foi possivel criar pipe\n");
                    return 1;
                }
                out = pfd[1];
                pipe_w = pfd[1];
                next_read = pfd[0];
            }
            bool redir_fail = false;
            for (auto &r : cmd.redirs) {
                if (r.kind == 3) {
                    errfd = out >= 0 ? out : 1;
                    continue;
                }
                int fd = open_redir(r);
                if (fd < 0) {
                    u::err("sh: %s: %s\n", r.target.c_str(), u::strerr(fd).c_str());
                    redir_fail = true;
                    break;
                }
                opened.push_back(fd);
                if (r.fd == 0) in = fd;
                else if (r.fd == 1) out = fd;
                else errfd = fd;
            }
            if (!redir_fail && !cmd.argv.empty()) {
                if (is_builtin(cmd.argv[0])) {
                    int s0 = sys_dup(0), s1 = sys_dup(1), s2 = sys_dup(2);
                    if (in >= 0) sys_dup2(in, 0);
                    if (out >= 0) sys_dup2(out, 1);
                    if (errfd >= 0) sys_dup2(errfd, 2);
                    status = run_builtin(cmd.argv);
                    sys_dup2(s0, 0);
                    sys_dup2(s1, 1);
                    sys_dup2(s2, 2);
                    sys_close(s0);
                    sys_close(s1);
                    sys_close(s2);
                } else {
                    std::string path = u::resolve_cmd(cmd.argv[0]);
                    if (path.empty()) {
                        u::err("sh: %s: comando nao encontrado\n", cmd.argv[0].c_str());
                        status = 127;
                    } else {
                        std::vector<std::pair<std::string, std::string>> saved;
                        for (auto &kv : cmd.assigns) {
                            const char *old = sys_getenv(kv.first.c_str());
                            saved.push_back({kv.first, old ? std::string("=") + old : ""});
                            sys_setenv(kv.first.c_str(), kv.second.c_str());
                        }
                        int pid = u::spawn(cmd.argv, -1, in, out, errfd, pgid == 0 ? 0 : pgid, path);
                        for (auto &kv : saved) {
                            if (kv.second.empty()) sys_unsetenv(kv.first.c_str());
                            else sys_setenv(kv.first.c_str(), kv.second.c_str() + 1);
                        }
                        if (pid < 0) {
                            u::err("sh: %s: %s\n", cmd.argv[0].c_str(), u::strerr(pid).c_str());
                            status = pid == -EACCES ? 126 : 127;
                        } else {
                            if (pgid == 0) pgid = pid;
                            pids.push_back(pid);
                            if (i + 1 == n) last_spawned = true;
                        }
                    }
                }
            } else if (redir_fail) {
                status = 1;
            }
            for (int fd : opened) sys_close(fd);
            if (prev_read >= 0) sys_close(prev_read);
            if (pipe_w >= 0) sys_close(pipe_w);
            prev_read = next_read;
        }
        if (prev_read >= 0) sys_close(prev_read);
        if (pids.empty()) return status;

        if (pl.bg) {
            Job j{next_job++, pgid, pids, pl.text};
            u::out("[%d] %d\n", j.id, pgid);
            jobs.push_back(j);
            return 0;
        }
        if (interactive) sys_tcsetpgrp(pgid);
        for (size_t k = 0; k < pids.size(); k++) {
            int st = 0;
            int r;
            while ((r = sys_waitpid(pids[k], &st, 0)) == -EINTR) {
                if (sys_interrupted()) break;
            }
            if (k == pids.size() - 1 && last_spawned) status = st;
        }
        if (interactive) sys_tcsetpgrp(my_pgid);
        return status;
    }

    void run_line(const std::string &line) {
        std::vector<Token> toks;
        std::vector<Item> items;
        std::string error;
        if (!tokenize(line, toks, error) || !parse(toks, items, error)) {
            u::err("sh: %s\n", error.c_str());
            last_status = 2;
            return;
        }
        std::string prev_op;
        for (auto &it : items) {
            if (prev_op == "&&" && last_status != 0) {
                prev_op = it.next_op;
                continue;
            }
            if (prev_op == "||" && last_status == 0) {
                prev_op = it.next_op;
                continue;
            }
            last_status = run_pipeline(it.p);
            prev_op = it.next_op;
            if (should_exit) return;
        }
    }

    void run_script_text(const std::string &text) {
        std::string t = text;
        if (u::starts_with(t, "#!")) {
            size_t nl = t.find('\n');
            t = nl == std::string::npos ? "" : t.substr(nl + 1);
        }
        run_text(t, false);
    }

    void reap_jobs() {
        for (auto it = jobs.begin(); it != jobs.end();) {
            for (auto p = it->pids.begin(); p != it->pids.end();) {
                int st;
                int r = sys_waitpid(*p, &st, 1);
                if (r > 0 || r == -ECHILD) p = it->pids.erase(p);
                else ++p;
            }
            if (it->pids.empty()) {
                u::out("[%d]+  Concluido   %s\n", it->id, it->cmd.c_str());
                it = jobs.erase(it);
            } else {
                ++it;
            }
        }
    }

    // ---------- line editing ----------

    std::string prompt() {
        uint32_t uid = sys_getuid();
        std::string user = u::username(uid), host = "shield";
        std::string h;
        if (u::read_file("/etc/hostname", h) == 0 && !u::trim(h).empty()) host = u::trim(h);
        std::string dir = u::cwd(), hm = u::home();
        if (hm != "/" && u::starts_with(dir, hm)) dir = "~" + dir.substr(hm.size());
        if (uid == 0)
            return std::string(C_BOLD C_RED) + user + "@" + host + C_RESET ":" C_BOLD C_BLUE + dir + C_RESET "# ";
        return std::string(C_BOLD C_GREEN) + user + "@" + host + C_RESET ":" C_BOLD C_BLUE + dir + C_RESET "$ ";
    }

    static size_t u8len(const std::string &s, size_t from = 0) {
        size_t n = 0;
        for (size_t i = from; i < s.size(); i++)
            if (((unsigned char)s[i] & 0xc0) != 0x80) n++;
        return n;
    }

    size_t at_ = 0;  // where the cursor is, counted from the prompt

    // commands larger than the screen take several rows: goes back to the prompt, clears and rewrites everything
    void redraw(const std::string &pr, const std::string &buf, size_t cur) {
        int wsz[2] = {80, 24};
        sys_ioctl(1, K_IOC_WINSZ, wsz);
        size_t w = wsz[0] > 0 ? (size_t)wsz[0] : 80, total = u::width(pr) + u8len(buf), at = total - u8len(buf, cur);
        std::string s;
        // the terminal rearranges the rows when its width changes, so the row is only known now
        if (at_ / w) s += u::fmt("\033[%zuA", at_ / w);
        s += "\r\033[J" + pr + EDIT_ON + buf;
        if (total && total % w == 0) s += " \r";  // exactly at the end of the row: the cursor has to move down
        if (total / w > at / w) s += u::fmt("\033[%zuA", total / w - at / w);
        s += "\r";
        if (at % w) s += u::fmt("\033[%zuC", at % w);
        at_ = at;
        u::write_str(1, s);
    }

    // characters without case and accents, so "video" finds "Vídeos"
    static std::vector<std::string> fold(const std::string &s) {
        static const char kPlain[] = "aaaaaaaceeeeiiiidnoooooxouuuuyts";  // U+00C0 to U+00DF, and the lowercase ones after
        std::vector<std::string> r;
        for (size_t i = 0; i < s.size();) {
            size_t e = i + 1;
            while (e < s.size() && ((unsigned char)s[e] & 0xc0) == 0x80) e++;
            std::string c = s.substr(i, e - i);
            if (c.size() == 1) c[0] = (char)tolower((unsigned char)c[0]);
            else if (c.size() == 2 && (unsigned char)c[0] == 0xc3) c = kPlain[c[1] & 0x1f];
            r.push_back(c);
            i = e;
        }
        return r;
    }

    static bool starts(const std::string &name, const std::vector<std::string> &prefix) {
        auto n = fold(name);
        return n.size() >= prefix.size() && std::equal(prefix.begin(), prefix.end(), n.begin());
    }

    static std::string escape(const std::string &s, char quote) {
        std::string r;
        for (char c : s) {
            if (quote ? quote == '"' && strchr("\"\\$`", c) : strchr(" \t'\"\\$`&;|<>*?[]#!()", c) != nullptr) r += '\\';
            r += c;
        }
        return r;
    }

    void do_complete(const std::string &pr, std::string &buf, size_t &cur) {
        // finds the word at the cursor; "from" is where its last part (after the slash) starts
        std::vector<std::string> before;  // previous words of this command
        std::string word;
        size_t from = 0, slash = std::string::npos;  // slash: position in "word"
        char quote = 0;
        bool closed = false;  // the word has a part between quotes: it is already complete
        for (size_t i = 0; i < cur; i++) {
            char c = buf[i];
            if (quote ? c == quote : c == '\'' || c == '"') {
                quote = quote ? 0 : c;
                if (quote) from = i + 1;
                else closed = true;
            } else if (!quote && strchr(" |&;<>", c)) {
                if (!word.empty()) before.push_back(word);
                if (c != ' ') before.clear();
                if (c == '<' || c == '>') before.push_back("cat");  // a file comes next
                word.clear();
                from = i + 1;
                slash = std::string::npos;
                closed = false;
            } else {
                if (c == '\\' && quote != '\'' && i + 1 < cur) c = buf[++i];
                word += c;
                if (c == '/') {
                    slash = word.size() - 1;
                    from = i + 1;
                }
            }
        }
        std::string dir = slash == std::string::npos ? "." : word.substr(0, slash + 1);
        auto base = fold(slash == std::string::npos ? word : word.substr(slash + 1));
        if (u::starts_with(dir, "~/")) dir = u::home() + dir.substr(1);
        if (word == "~") base.clear(), dir = u::home();
        bool command = before.empty() || (before.size() == 1 && before[0] == "sudo");
        std::set<std::string> c;
        std::vector<kdirent_t> ents;
        if (command && !word.empty() && slash == std::string::npos) {
            for (int i = 0; kBuiltins[i]; i++)
                if (starts(kBuiltins[i], base)) c.insert(kBuiltins[i]);
            for (auto &a : aliases)
                if (starts(a.first, base)) c.insert(a.first);
            for (auto &d : u::split(u::getenv("PATH", "/bin:/usr/bin"), ':')) {
                if (u::list_dir(d, ents, false) < 0) continue;
                for (auto &e : ents)
                    if (starts(e.name, base)) c.insert(e.name);
            }
        }
        ents.clear();
        if (word == "~") c.insert("~/");
        else if (u::list_dir(dir, ents, false) >= 0)
            for (auto &e : ents) {
                if (e.name[0] == '.' && (base.empty() || base[0] != ".")) continue;
                bool folder = e.type == KT_DIR;
                if (!folder && !before.empty() && before[0] == "cd") continue;
                if (starts(e.name, base)) c.insert(std::string(e.name) + (folder ? "/" : ""));
            }
        if (c.empty() || closed) {
            u::write_str(1, "\a");
            return;
        }
        // what every option has in common
        std::string common = *c.begin();
        size_t same = fold(common).size();
        for (auto &x : c) {
            auto a = fold(common), b = fold(x);
            size_t k = 0;
            while (k < same && k < b.size() && a[k] == b[k]) k++;
            same = k;
        }
        size_t len = 0;
        for (size_t k = 0; k < same; k++)
            do len++;
            while (len < common.size() && ((unsigned char)common[len] & 0xc0) == 0x80);
        common.resize(len);
        if (c.size() == 1 || same > base.size()) {
            std::string text = word == "~" ? common : escape(common, quote);
            if (c.size() == 1 && common.back() != '/') {
                if (quote) text += quote;
                text += ' ';
            }
            buf.replace(from, cur - from, text);
            cur = from + text.size();
            redraw(pr, buf, cur);
            return;
        }
        redraw(pr, buf, buf.size());
        int wsz[2] = {80, 24};
        sys_ioctl(1, K_IOC_WINSZ, wsz);
        size_t w = 0, k = 0;
        for (auto &x : c) w = std::max(w, u::width(x) + 2);
        size_t per = std::max<size_t>(1, (size_t)wsz[0] / w);
        std::string s = "\n";
        for (auto &x : c) {
            s += x;
            if (++k % per == 0 || k == c.size()) s += "\n";
            else s += std::string(w - u::width(x), ' ');
        }
        u::write_str(1, s);
        at_ = 0;
        redraw(pr, buf, cur);
    }

    bool edit_line(std::string &result) {
        std::string pr = prompt();
        int on = 1, off = 0;
        sys_ioctl(0, K_IOC_RAW, &on);
        sys_ioctl(0, K_IOC_ECHO, &on);
        at_ = 0;
        redraw(pr, "", 0);
        std::string buf, saved;
        size_t cur = 0, hidx = history.size();
        int esc = 0;
        std::string escbuf;
        bool done = false, eof = false;
        while (!done) {
            // reads one byte at a time: whatever comes after Enter stays in the console
            // for the next program (nothing extra is consumed)
            char chunk[1];
            ssize_t r = sys_read(0, chunk, 1);
            if (r <= 0) {
                eof = true;
                break;
            }
            for (ssize_t k = 0; k < r && !done; k++) {
                unsigned char c = (unsigned char)chunk[k];
                if (esc == 1) {
                    if (c == '[' || c == 'O') {
                        esc = 2;
                        escbuf.clear();
                    } else {
                        esc = 0;
                    }
                    continue;
                }
                if (esc == 2) {
                    if ((c >= '0' && c <= '9') || c == ';') {
                        escbuf += (char)c;
                        continue;
                    }
                    esc = 0;
                    if (c == 'A' || c == 'B') {
                        if (history.empty()) continue;
                        if (hidx == history.size()) saved = buf;
                        if (c == 'A' && hidx > 0) hidx--;
                        else if (c == 'B' && hidx < history.size()) hidx++;
                        buf = hidx == history.size() ? saved : history[hidx];
                        cur = buf.size();
                    } else if (c == 'C') {
                        if (cur < buf.size()) {
                            cur++;
                            while (cur < buf.size() && ((unsigned char)buf[cur] & 0xc0) == 0x80) cur++;
                        }
                    } else if (c == 'D') {
                        if (cur > 0) {
                            cur--;
                            while (cur > 0 && ((unsigned char)buf[cur] & 0xc0) == 0x80) cur--;
                        }
                    } else if (c == 'H') {
                        cur = 0;
                    } else if (c == 'F') {
                        cur = buf.size();
                    } else if (c == '~' && escbuf == "3") {
                        if (cur < buf.size()) {
                            size_t e = cur + 1;
                            while (e < buf.size() && ((unsigned char)buf[e] & 0xc0) == 0x80) e++;
                            buf.erase(cur, e - cur);
                        }
                    } else if (c == '~' && escbuf == "1") {
                        cur = 0;
                    } else if (c == '~' && escbuf == "4") {
                        cur = buf.size();
                    }
                    redraw(pr, buf, cur);
                    continue;
                }
                switch (c) {
                case 0x1b: esc = 1; break;
                case '\r':
                case '\n':
                    redraw(pr, buf, buf.size());  // moves down to the end of the command
                    u::write_str(1, EDIT_OFF "\n");
                    done = true;
                    break;
                case 0x7f:
                case 0x08:
                    if (cur > 0) {
                        size_t s = cur - 1;
                        while (s > 0 && ((unsigned char)buf[s] & 0xc0) == 0x80) s--;
                        buf.erase(s, cur - s);
                        cur = s;
                        redraw(pr, buf, cur);
                    }
                    break;
                case 0x03:
                    u::write_str(1, EDIT_OFF "^C\n");
                    buf.clear();
                    last_status = 130;
                    done = true;
                    break;
                case 0x04:
                    if (buf.empty()) {
                        eof = true;
                        done = true;
                    }
                    break;
                case 0x01: cur = 0; redraw(pr, buf, cur); break;
                case 0x05: cur = buf.size(); redraw(pr, buf, cur); break;
                case 0x15: buf.erase(0, cur); cur = 0; redraw(pr, buf, cur); break;
                case 0x0b: buf.erase(cur); redraw(pr, buf, cur); break;
                case 0x0c: u::write_str(1, "\033[2J\033[H"); at_ = 0; redraw(pr, buf, cur); break;
                case 0x17: {
                    size_t s = cur;
                    while (s > 0 && buf[s - 1] == ' ') s--;
                    while (s > 0 && buf[s - 1] != ' ') s--;
                    buf.erase(s, cur - s);
                    cur = s;
                    redraw(pr, buf, cur);
                    break;
                }
                case '\t': do_complete(pr, buf, cur); break;
                default:
                    if (c >= 0x20 || c >= 0x80) {
                        buf.insert(cur, 1, (char)c);
                        cur++;
                        // redraws only when the UTF-8 character is complete
                        size_t st = cur - 1;
                        while (st > 0 && ((unsigned char)buf[st] & 0xc0) == 0x80) st--;
                        unsigned char lead = (unsigned char)buf[st];
                        size_t need = lead >= 0xf0 ? 4 : lead >= 0xe0 ? 3 : lead >= 0xc0 ? 2 : 1;
                        if (cur - st >= need) redraw(pr, buf, cur);
                    }
                }
            }
        }
        sys_ioctl(0, K_IOC_RAW, &off);
        result = buf;
        return !eof;
    }

    int interactive_loop() {
        interactive = true;
        my_pgid = sys_getpgid();
        sys_signal_ignore(K_SIGINT, 1);
        sys_tcsetpgrp(my_pgid);
        std::string data;
        if (u::read_file("/etc/profile", data) == 0) run_script_text(data);
        if (u::read_file(u::join(u::home(), ".shrc"), data) == 0) run_script_text(data);
        while (!should_exit) {
            reap_jobs();
            std::string line;
            if (!edit_line(line)) {
                if (sys_interrupted()) break;
                u::out("logout\n");
                break;
            }
            std::string t = u::trim(line);
            if (t.empty()) continue;
            if (t[0] == '!' && t.size() > 1) {
                size_t idx = (size_t)atoi(t.c_str() + 1);
                if (t == "!!" && !history.empty()) line = history.back();
                else if (idx >= 1 && idx <= history.size()) line = history[idx - 1];
                else {
                    u::err("sh: %s: evento nao encontrado\n", t.c_str());
                    continue;
                }
                u::out("%s\n", line.c_str());
            }
            std::string text = line;
            while (!run_text(text, true)) {
                std::string more;
                int off = 0;
                sys_ioctl(0, K_IOC_RAW, &off);
                u::write_str(1, "> ");
                if (!u::read_line(0, more)) break;
                text += "\n" + more;
            }
            if (text.find("hdownload") != std::string::npos) secure_zero(&text[0], text.size());  // leaves no trace
            else if (history.empty() || history.back() != text) history.push_back(text);
            if (history.size() > 500) history.erase(history.begin());
        }
        for (auto &h : history) secure_zero(&h[0], h.size());
        return exit_code;
    }
};

}  // namespace

int cmd_sh(int argc, char **argv) {
    Shell sh;
    if (argc >= 3 && strcmp(argv[1], "-c") == 0) {
        if (argc > 3) sh.positional.clear();
        for (int i = 3; i < argc; i++) sh.positional.push_back(argv[i]);
        sh.run_text(argv[2], false);
        return sh.should_exit ? sh.exit_code : sh.last_status;
    }
    int first = 1;
    bool login = false;
    if (argc >= 2 && strcmp(argv[1], "-l") == 0) {
        login = true;
        first = 2;
    }
    if (login) sys_chdir(u::home().c_str());
    if (argc > first) {
        std::string data;
        int r = u::read_file(argv[first], data);
        if (r < 0) {
            u::err("sh: %s: %s\n", argv[first], u::strerr(r).c_str());
            return 127;
        }
        sh.positional.clear();
        for (int i = first; i < argc; i++) sh.positional.push_back(argv[i]);
        sh.run_script_text(data);
        return sh.should_exit ? sh.exit_code : sh.last_status;
    }
    if (sys_ioctl(0, K_IOC_ISATTY, nullptr) == 1) return sh.interactive_loop();
    // non-interactive input: reads commands from stdin
    std::string data;
    u::read_fd_all(0, data);
    sh.run_text(data, false);
    return sh.should_exit ? sh.exit_code : sh.last_status;
}
