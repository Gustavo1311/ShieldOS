// Véu: regular expressions for the scripts. A backtracking matcher with a step budget, so a hostile pattern
// cannot freeze the page: when the budget ends the match fails.
#include <algorithm>
#include <cstring>
#include <functional>

#include "js.h"

namespace web {
namespace js {

struct Regex::Node {
    enum T { Char, Any, Class, Start, End, WordB, NotWordB, Group, Alt, Seq, Repeat, Backref, Look } t;
    uint32_t cp = 0;
    std::vector<std::pair<uint32_t, uint32_t>> ranges;
    bool negate = false, greedy = true, behind = false;
    int min = 0, max = -1, group = -1;
    std::vector<std::shared_ptr<Node>> kids;
};

namespace {

using N = Regex::Node;
using P = std::shared_ptr<N>;

uint32_t fold(uint32_t c) {
    if (c >= 'A' && c <= 'Z') return c + 32;
    if (c >= 0xC0 && c <= 0xDE && c != 0xD7) return c + 32;
    return c;
}

void add_class(std::vector<std::pair<uint32_t, uint32_t>> &r, char k) {
    switch (k) {
        case 'd': r.push_back({'0', '9'}); break;
        case 'w':
            r.push_back({'a', 'z'});
            r.push_back({'A', 'Z'});
            r.push_back({'0', '9'});
            r.push_back({'_', '_'});
            break;
        case 's':
            for (uint32_t c : {9u, 10u, 11u, 12u, 13u, 32u, 0xA0u, 0x2028u, 0x2029u, 0xFEFFu, 0x3000u}) r.push_back({c, c});
            r.push_back({0x2000, 0x200A});
            break;
    }
}

std::vector<std::pair<uint32_t, uint32_t>> invert(const std::vector<std::pair<uint32_t, uint32_t>> &r) {
    std::vector<std::pair<uint32_t, uint32_t>> s = r, o;
    std::sort(s.begin(), s.end());
    uint32_t next = 0;
    for (auto &x : s) {
        if (x.first > next) o.push_back({next, x.first - 1});
        next = std::max(next, x.second + 1);
    }
    if (next <= 0x10FFFF) o.push_back({next, 0x10FFFF});
    return o;
}

class Compiler {
public:
    Compiler(const std::string &s, Regex &r) : src(s), re(r) {}
    P run() {
        P n = alt();
        if (i < src.size()) throw std::string("unmatched )");
        return n;
    }

private:
    const std::string &src;
    Regex &re;
    size_t i = 0;
    int depth = 0;

    uint32_t cp() {
        size_t k = i;
        uint32_t c = next_utf8(src, k);
        i = k;
        return c;
    }

    P alt() {
        if (++depth > 200) throw std::string("too deep");
        P a = seq();
        if (i < src.size() && src[i] == '|') {
            P x = std::make_shared<N>();
            x->t = N::Alt;
            x->kids.push_back(a);
            while (i < src.size() && src[i] == '|') {
                i++;
                x->kids.push_back(seq());
            }
            depth--;
            return x;
        }
        depth--;
        return a;
    }

    P seq() {
        P s = std::make_shared<N>();
        s->t = N::Seq;
        while (i < src.size() && src[i] != '|' && src[i] != ')') {
            P a = atom();
            if (!a) continue;
            // quantifier
            if (i < src.size()) {
                int mn = -1, mx = -1;
                char c = src[i];
                if (c == '*') mn = 0, mx = -1, i++;
                else if (c == '+') mn = 1, mx = -1, i++;
                else if (c == '?') mn = 0, mx = 1, i++;
                else if (c == '{') {
                    size_t e = src.find('}', i);
                    std::string in = e == std::string::npos ? "" : src.substr(i + 1, e - i - 1);
                    bool ok = !in.empty() && isdigit((unsigned char)in[0]);
                    for (char d : in) ok = ok && (isdigit((unsigned char)d) || d == ',');
                    if (ok) {
                        size_t comma = in.find(',');
                        mn = atoi(in.c_str());
                        mx = comma == std::string::npos ? mn : (comma + 1 < in.size() ? atoi(in.c_str() + comma + 1) : -1);
                        if (mn > 100000 || mx > 100000) throw std::string("repeat too large");
                        i = e + 1;
                    }
                }
                if (mn >= 0) {
                    P r = std::make_shared<N>();
                    r->t = N::Repeat;
                    r->min = mn;
                    r->max = mx;
                    if (i < src.size() && src[i] == '?') {
                        r->greedy = false;
                        i++;
                    }
                    r->kids.push_back(a);
                    a = r;
                }
            }
            s->kids.push_back(a);
        }
        return s;
    }

    uint32_t escape_char(char c) {
        switch (c) {
            case 'n': return '\n';
            case 't': return '\t';
            case 'r': return '\r';
            case 'f': return '\f';
            case 'v': return '\v';
            case '0': return 0;
            case 'x': {
                uint32_t v = (uint32_t)strtoul(src.substr(i, 2).c_str(), nullptr, 16);
                i += 2;
                return v;
            }
            case 'u': {
                if (i < src.size() && src[i] == '{') {
                    size_t e = src.find('}', i);
                    uint32_t v = (uint32_t)strtoul(src.substr(i + 1, e - i - 1).c_str(), nullptr, 16);
                    i = e + 1;
                    return v;
                }
                uint32_t v = (uint32_t)strtoul(src.substr(i, 4).c_str(), nullptr, 16);
                i += 4;
                return v;
            }
            case 'c':
                if (i < src.size()) return (uint32_t)(src[i++] & 31);
                return 'c';
        }
        return (unsigned char)c;
    }

    P atom() {
        char c = src[i];
        P n = std::make_shared<N>();
        if (c == '(') {
            i++;
            if (src.compare(i, 2, "?:") == 0) {
                i += 2;
                P a = alt();
                if (i >= src.size() || src[i] != ')') throw std::string("unterminated group");
                i++;
                return a;
            }
            if (src.compare(i, 2, "?=") == 0 || src.compare(i, 2, "?!") == 0 || src.compare(i, 3, "?<=") == 0 || src.compare(i, 3, "?<!") == 0) {
                n->t = N::Look;
                n->behind = src[i + 1] == '<';
                n->negate = src[i + (n->behind ? 2 : 1)] == '!';
                i += n->behind ? 3 : 2;
                n->kids.push_back(alt());
                if (i >= src.size() || src[i] != ')') throw std::string("unterminated group");
                i++;
                return n;
            }
            n->t = N::Group;
            n->group = ++re.groups;
            re.names.resize((size_t)re.groups);
            if (src.compare(i, 2, "?<") == 0) {
                size_t e = src.find('>', i);
                if (e == std::string::npos) throw std::string("bad group name");
                re.names[(size_t)re.groups - 1] = src.substr(i + 2, e - i - 2);
                i = e + 1;
            }
            n->kids.push_back(alt());
            if (i >= src.size() || src[i] != ')') throw std::string("unterminated group");
            i++;
            return n;
        }
        if (c == '[') {
            i++;
            n->t = N::Class;
            if (i < src.size() && src[i] == '^') {
                n->negate = true;
                i++;
            }
            bool first = true;
            while (i < src.size() && (src[i] != ']' || first)) {
                first = false;
                uint32_t lo;
                if (src[i] == '\\') {
                    i++;
                    char e = src[i++];
                    if (e == 'd' || e == 'w' || e == 's') {
                        add_class(n->ranges, e);
                        continue;
                    }
                    if (e == 'D' || e == 'W' || e == 'S') {
                        std::vector<std::pair<uint32_t, uint32_t>> t;
                        add_class(t, (char)tolower(e));
                        for (auto &x : invert(t)) n->ranges.push_back(x);
                        continue;
                    }
                    lo = e == 'b' ? 8 : escape_char(e);
                } else lo = cp();
                uint32_t hi = lo;
                if (i + 1 < src.size() && src[i] == '-' && src[i + 1] != ']') {
                    i++;
                    if (src[i] == '\\') {
                        i++;
                        hi = escape_char(src[i++]);
                    } else hi = cp();
                    if (hi < lo) throw std::string("bad range");
                }
                n->ranges.push_back({lo, hi});
            }
            if (i >= src.size()) throw std::string("unterminated class");
            i++;
            if (re.icase) {
                size_t count = n->ranges.size();
                for (size_t k = 0; k < count; k++) {
                    auto r = n->ranges[k];
                    if (r.second - r.first > 1000) continue;
                    for (uint32_t x = r.first; x <= r.second; x++) {
                        uint32_t f = fold(x);
                        uint32_t u = (x >= 'a' && x <= 'z') || (x >= 0xE0 && x <= 0xFE && x != 0xF7) ? x - 32 : x;
                        if (f != x) n->ranges.push_back({f, f});
                        if (u != x) n->ranges.push_back({u, u});
                    }
                }
            }
            return n;
        }
        if (c == '.') {
            i++;
            n->t = N::Any;
            return n;
        }
        if (c == '^') {
            i++;
            n->t = N::Start;
            return n;
        }
        if (c == '$') {
            i++;
            n->t = N::End;
            return n;
        }
        if (c == '\\') {
            i++;
            if (i >= src.size()) throw std::string("trailing backslash");
            char e = src[i++];
            if (e == 'b' || e == 'B') {
                n->t = e == 'b' ? N::WordB : N::NotWordB;
                return n;
            }
            if (e == 'd' || e == 'w' || e == 's' || e == 'D' || e == 'W' || e == 'S') {
                n->t = N::Class;
                add_class(n->ranges, (char)tolower(e));
                n->negate = isupper((unsigned char)e);
                return n;
            }
            if (e >= '1' && e <= '9') {
                n->t = N::Backref;
                n->group = e - '0';
                while (i < src.size() && isdigit((unsigned char)src[i])) n->group = n->group * 10 + (src[i++] - '0');
                return n;
            }
            if (e == 'k' && i < src.size() && src[i] == '<') {
                size_t end = src.find('>', i);
                std::string name = src.substr(i + 1, end - i - 1);
                i = end + 1;
                n->t = N::Backref;
                for (size_t k = 0; k < re.names.size(); k++)
                    if (re.names[k] == name) n->group = (int)k + 1;
                return n;
            }
            n->t = N::Char;
            n->cp = escape_char(e);
            return n;
        }
        n->t = N::Char;
        n->cp = cp();
        return n;
    }
};

class Matcher {
public:
    Matcher(const Regex &r, const std::string &s, long *b) : re(r), str(s), budget(b) {
        char here;
        base = &here;
    }
    std::vector<long> caps;

    bool at(size_t pos) {
        caps.assign((size_t)(re.groups + 1) * 2, -1);
        size_t end = 0;
        bool ok = m(re.root.get(), pos, [&](size_t e) {
            end = e;
            return true;
        });
        if (ok) {
            caps[0] = (long)pos;
            caps[1] = (long)end;
        }
        return ok;
    }

private:
    const Regex &re;
    const std::string &str;
    long *budget;
    int depth = 0;
    const char *base;  // the stack where matching started: each level uses several frames, so the stack is measured

    bool stack_low() const {
        char here;
        return base - &here > 256 * 1024 || &here - base > 256 * 1024;
    }

    bool tick() {
        if (budget && --*budget < 0) return false;
        return true;
    }

    uint32_t read(size_t &pos) const { return next_utf8(str, pos); }

    bool word_at(size_t pos) const {
        if (pos >= str.size()) return false;
        unsigned char c = (unsigned char)str[pos];
        return isalnum(c) || c == '_';
    }
    bool word_before(size_t pos) const {
        if (pos == 0) return false;
        unsigned char c = (unsigned char)str[pos - 1];
        return isalnum(c) || c == '_';
    }

    bool in_class(const N *n, uint32_t c) const {
        bool in = false;
        for (auto &r : n->ranges)
            if (c >= r.first && c <= r.second) {
                in = true;
                break;
            }
        return in != n->negate;
    }

    template <class K>
    bool m(const N *n, size_t pos, const K &k) {
        if (!tick() || ++depth > 20000 || stack_low()) {
            depth--;
            return false;
        }
        bool r = m2(n, pos, std::function<bool(size_t)>(k));
        depth--;
        return r;
    }

    bool seq(const N *n, size_t idx, size_t pos, const std::function<bool(size_t)> &k) {
        if (idx == n->kids.size()) return k(pos);
        return m(n->kids[idx].get(), pos, [&](size_t p2) { return seq(n, idx + 1, p2, k); });
    }

    // one character matched by itself
    bool single(const N *c, size_t pos, size_t &p2) const {
        if (pos >= str.size()) return false;
        p2 = pos;
        uint32_t ch = next_utf8(str, p2);
        switch (c->t) {
            case N::Char: return ch == c->cp || (re.icase && fold(ch) == fold(c->cp));
            case N::Any: return re.dotall || !(ch == '\n' || ch == '\r' || ch == 0x2028 || ch == 0x2029);
            case N::Class: return in_class(c, ch) || (re.icase && !c->negate && in_class(c, fold(ch)));
            default: return false;
        }
    }

    bool rep(const N *n, int count, size_t pos, const std::function<bool(size_t)> &k) {
        const N *c = n->kids[0].get();
        if (count == 0 && (c->t == N::Char || c->t == N::Any || c->t == N::Class)) {
            // .* [a-z]+ \s*: a loop instead of one level of recursion per character
            std::vector<size_t> at{pos};
            size_t p = pos, p2;
            while ((n->max < 0 || (long)at.size() - 1 < n->max) && single(c, p, p2)) {
                if (!tick()) return false;
                at.push_back(p = p2);
                if (!n->greedy && (long)at.size() - 1 >= n->min) break;
            }
            if (n->greedy) {
                for (size_t i = at.size(); i-- > (size_t)n->min;) {
                    if (k(at[i])) return true;
                    if (!tick()) return false;
                }
                return false;
            }
            // lazy: as few as possible, one more at a time
            for (size_t i = (size_t)n->min;; i++) {
                while (i >= at.size()) {
                    if ((n->max >= 0 && (long)at.size() - 1 >= n->max) || !single(c, at.back(), p2)) return false;
                    at.push_back(p2);
                }
                if (k(at[i])) return true;
                if (!tick()) return false;
            }
        }
        bool more = n->max < 0 || count < n->max;
        auto again = [&](size_t p2) {
            if (p2 == pos && count >= n->min) return false;  // an empty match would repeat forever
            return rep(n, count + 1, p2, k);
        };
        if (count < n->min) return m(c, pos, again);
        if (n->greedy) {
            if (more && m(c, pos, again)) return true;
            return k(pos);
        }
        if (k(pos)) return true;
        return more && m(c, pos, again);
    }

    bool m2(const N *n, size_t pos, const std::function<bool(size_t)> &k) {
        switch (n->t) {
            case N::Char: {
                if (pos >= str.size()) return false;
                size_t p2 = pos;
                uint32_t c = read(p2);
                if (c == n->cp || (re.icase && fold(c) == fold(n->cp))) return k(p2);
                return false;
            }
            case N::Any: {
                if (pos >= str.size()) return false;
                size_t p2 = pos;
                uint32_t c = read(p2);
                if (!re.dotall && (c == '\n' || c == '\r' || c == 0x2028 || c == 0x2029)) return false;
                return k(p2);
            }
            case N::Class: {
                if (pos >= str.size()) return false;
                size_t p2 = pos;
                uint32_t c = read(p2);
                if (in_class(n, c) || (re.icase && !n->negate && in_class(n, fold(c)))) return k(p2);
                return false;
            }
            case N::Start:
                if (pos == 0 || (re.multiline && (str[pos - 1] == '\n' || str[pos - 1] == '\r'))) return k(pos);
                return false;
            case N::End:
                if (pos == str.size() || (re.multiline && (str[pos] == '\n' || str[pos] == '\r'))) return k(pos);
                return false;
            case N::WordB: return word_before(pos) != word_at(pos) ? k(pos) : false;
            case N::NotWordB: return word_before(pos) == word_at(pos) ? k(pos) : false;
            case N::Group: {
                size_t gi = (size_t)n->group * 2;
                long old_s = caps[gi], old_e = caps[gi + 1];
                bool ok = m(n->kids[0].get(), pos, [&](size_t p2) {
                    long ps = caps[gi], pe = caps[gi + 1];
                    caps[gi] = (long)pos;
                    caps[gi + 1] = (long)p2;
                    if (k(p2)) return true;
                    caps[gi] = ps;
                    caps[gi + 1] = pe;
                    return false;
                });
                if (!ok) caps[gi] = old_s, caps[gi + 1] = old_e;
                return ok;
            }
            case N::Alt:
                for (auto &x : n->kids)
                    if (m(x.get(), pos, k)) return true;
                return false;
            case N::Seq: return seq(n, 0, pos, k);
            case N::Repeat: return rep(n, 0, pos, k);
            case N::Backref: {
                size_t gi = (size_t)n->group * 2;
                if (n->group < 0 || gi + 1 >= caps.size() || caps[gi] < 0) return k(pos);
                std::string sub = str.substr((size_t)caps[gi], (size_t)(caps[gi + 1] - caps[gi]));
                if (str.compare(pos, sub.size(), sub) == 0) return k(pos + sub.size());
                if (re.icase && pos + sub.size() <= str.size()) {
                    bool same = true;
                    for (size_t q = 0; q < sub.size() && same; q++) same = tolower((unsigned char)sub[q]) == tolower((unsigned char)str[pos + q]);
                    if (same) return k(pos + sub.size());
                }
                return false;
            }
            case N::Look: {
                bool found;
                if (!n->behind) found = m(n->kids[0].get(), pos, [](size_t) { return true; });
                else {
                    found = false;
                    for (size_t s = pos + 1; s-- > 0 && !found;)
                        found = m(n->kids[0].get(), s, [&](size_t e) { return e == pos; });
                }
                if (found == n->negate) return false;
                return k(pos);
            }
        }
        return false;
    }
};

}  // namespace

std::shared_ptr<Regex> compile_regex(const std::string &source, const std::string &flags, std::string *error) {
    auto re = std::make_shared<Regex>();
    re->source = source;
    re->flags = flags;
    for (char f : flags) {
        if (f == 'g') re->global = true;
        else if (f == 'i') re->icase = true;
        else if (f == 'm') re->multiline = true;
        else if (f == 'y') re->sticky = true;
        else if (f == 's') re->dotall = true;
        else if (f == 'u' || f == 'd' || f == 'v') {
        } else {
            if (error) *error = std::string("invalid flag ") + f;
            return nullptr;
        }
    }
    try {
        Compiler c(source, *re);
        re->root = c.run();
    } catch (const std::string &e) {
        if (error) *error = e;
        return nullptr;
    }
    return re;
}

bool regex_exec(const Regex &re, const std::string &s, size_t from, std::vector<long> &caps, long *budget) {
    Matcher m(re, s, budget);
    for (size_t pos = from; pos <= s.size(); pos++) {
        if (pos > from && pos < s.size() && ((unsigned char)s[pos] & 0xC0) == 0x80) continue;  // inside a character
        if (m.at(pos)) {
            caps = m.caps;
            return true;
        }
        if (re.sticky || (budget && *budget < 0)) break;
    }
    return false;
}

}  // namespace js
}  // namespace web
