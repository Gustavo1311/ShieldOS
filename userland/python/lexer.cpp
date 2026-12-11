// Shield OS - Python: the tokens of the source, with INDENT and DEDENT made from the indentation.
#include "core.h"

#include <cstring>

namespace py {

std::string utf8_encode(uint32_t cp) {
    std::string o;
    if (cp < 0x80) o += (char)cp;
    else if (cp < 0x800) o += (char)(0xC0 | (cp >> 6)), o += (char)(0x80 | (cp & 0x3F));
    else if (cp < 0x10000) o += (char)(0xE0 | (cp >> 12)), o += (char)(0x80 | ((cp >> 6) & 0x3F)), o += (char)(0x80 | (cp & 0x3F));
    else
        o += (char)(0xF0 | (cp >> 18)), o += (char)(0x80 | ((cp >> 12) & 0x3F)), o += (char)(0x80 | ((cp >> 6) & 0x3F)),
            o += (char)(0x80 | (cp & 0x3F));
    return o;
}

bool utf8_next(const std::string &s, size_t &i, uint32_t &cp) {
    if (i >= s.size()) return false;
    unsigned char c = s[i];
    int n = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 1;
    if (i + n > s.size()) n = 1;
    cp = n == 1 ? c : n == 2 ? c & 0x1F : n == 3 ? c & 0x0F : c & 0x07;
    for (int k = 1; k < n; k++) cp = (cp << 6) | ((unsigned char)s[i + k] & 0x3F);
    i += n;
    return true;
}

static int hexval(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

std::string decode_escapes(const std::string &s, bool raw, const std::string &filename, int line) {
    if (raw || s.find('\\') == std::string::npos) return s;
    std::string o;
    for (size_t i = 0; i < s.size(); i++) {
        char c = s[i];
        if (c != '\\' || i + 1 >= s.size()) {
            o += c;
            continue;
        }
        char e = s[++i];
        switch (e) {
            case '\n': break;
            case '\\': o += '\\'; break;
            case '\'': o += '\''; break;
            case '"': o += '"'; break;
            case 'n': o += '\n'; break;
            case 't': o += '\t'; break;
            case 'r': o += '\r'; break;
            case 'a': o += '\a'; break;
            case 'b': o += '\b'; break;
            case 'f': o += '\f'; break;
            case 'v': o += '\v'; break;
            case 'x': case 'u': case 'U': {
                int n = e == 'x' ? 2 : e == 'u' ? 4 : 8;
                uint32_t cp = 0;
                for (int k = 0; k < n; k++) {
                    int h = i + 1 < s.size() ? hexval(s[i + 1]) : -1;
                    if (h < 0) throw SyntaxErr{std::string("truncated \\") + e + " escape", filename, line, 0, false};
                    cp = cp * 16 + h;
                    i++;
                }
                if (cp > 0x10FFFF) throw SyntaxErr{"illegal Unicode character", filename, line, 0, false};
                o += utf8_encode(cp);
                break;
            }
            default:
                if (e >= '0' && e <= '7') {
                    uint32_t cp = e - '0';
                    for (int k = 0; k < 2 && i + 1 < s.size() && s[i + 1] >= '0' && s[i + 1] <= '7'; k++) cp = cp * 8 + (s[++i] - '0');
                    o += utf8_encode(cp);
                } else {
                    o += '\\';
                    o += e;
                }
        }
    }
    return o;
}

namespace {

bool name_start(unsigned char c) { return isalpha(c) || c == '_' || c >= 0x80; }
bool name_char(unsigned char c) { return isalnum(c) || c == '_' || c >= 0x80; }

const char *const OPS[] = {"**=", "//=", ">>=", "<<=", "...", "->", ":=", "**", "//", "<<", ">>", "<=", ">=", "==", "!=", "+=", "-=",
                           "*=", "/=", "%=", "&=", "|=", "^=", "@=", "+", "-", "*", "/", "%", "@", "&", "|", "^", "~", "<",
                           ">", "(", ")", "[", "]", "{", "}", ",", ":", ".", ";", "=", nullptr};

struct Lexer {
    const std::string &src;
    const std::string &file;
    size_t i = 0;
    int line = 1;
    size_t line_start = 0;
    int depth = 0;
    std::vector<int> indents{0};
    std::vector<Token> out;
    std::vector<int> bracket_lines;

    Lexer(const std::string &s, const std::string &f) : src(s), file(f) {}

    [[noreturn]] void fail(const std::string &msg, bool incomplete = false, int at_line = 0, int col = -1) {
        throw SyntaxErr{msg, file, at_line ? at_line : line, col >= 0 ? col : (int)(i - line_start) + 1, incomplete};
    }

    void push(Token::Kind k, const std::string &s, int l, int c) {
        Token t;
        t.t = k;
        t.s = s;
        t.line = l;
        t.col = c;
        out.push_back(t);
    }

    void number(int col) {
        size_t start = i;
        Token t;
        t.t = Token::Number;
        t.line = line;
        t.col = col;
        auto digits = [&](auto ok) {
            std::string d;
            while (i < src.size() && (ok(src[i]) || (src[i] == '_' && i + 1 < src.size() && ok(src[i + 1])))) {
                if (src[i] != '_') d += src[i];
                i++;
            }
            return d;
        };
        if (src[i] == '0' && i + 1 < src.size() && strchr("xXoObB", src[i + 1])) {
            char kind = tolower(src[i + 1]);
            i += 2;
            if (i < src.size() && src[i] == '_') i++;
            int base = kind == 'x' ? 16 : kind == 'o' ? 8 : 2;
            std::string d = digits([&](char c) { return base == 16 ? isxdigit((unsigned char)c) != 0 : base == 8 ? c >= '0' && c <= '7' : c == '0' || c == '1'; });
            bool over = false;
            if (d.empty() || !parse_int(d, base, t.i, over)) {
                if (over) fail("integer literal too large (this Python has no big integers)");
                fail("invalid " + std::string(base == 16 ? "hexadecimal" : base == 8 ? "octal" : "binary") + " literal");
            }
        } else {
            auto dec = [](char c) { return c >= '0' && c <= '9'; };
            std::string text = digits(dec);
            bool is_float = false;
            if (i < src.size() && src[i] == '.' && !(i + 1 < src.size() && src[i + 1] == '.')) {
                is_float = true;
                i++;
                text += "." + digits(dec);
            }
            if (i < src.size() && (src[i] == 'e' || src[i] == 'E')) {
                size_t save = i;
                std::string e = "e";
                i++;
                if (i < src.size() && (src[i] == '+' || src[i] == '-')) e += src[i++];
                std::string ex = digits(dec);
                if (ex.empty()) i = save;
                else is_float = true, text += e + ex;
            }
            if (i < src.size() && (src[i] == 'j' || src[i] == 'J')) fail("complex numbers are not supported");
            if (is_float) {
                t.is_float = true;
                t.f = strtod(text.c_str(), nullptr);
            } else {
                bool over = false;
                if (text.size() > 1 && text[0] == '0' && text.find_first_not_of('0') != std::string::npos)
                    fail("leading zeros in decimal integer literals are not permitted; use an 0o prefix for octal integers");
                if (!parse_int(text, 10, t.i, over)) fail("integer literal too large (this Python has no big integers)");
            }
        }
        if (i < src.size() && name_char(src[i])) fail("invalid decimal literal");
        t.s = src.substr(start, i - start);
        out.push_back(t);
    }

    void string(int col, const std::string &prefix) {
        Token t;
        t.t = Token::String;
        t.line = line;
        t.col = col;
        for (char p : prefix) {
            char c = tolower(p);
            if (c == 'r') t.raw = true;
            if (c == 'f') t.fstr = true;
            if (c == 'b') t.bytes = true;
        }
        char q = src[i];
        bool triple = i + 2 < src.size() && src[i + 1] == q && src[i + 2] == q;
        i += triple ? 3 : 1;
        int start_line = line;
        std::string text;
        for (;;) {
            if (i >= src.size()) {
                if (triple) fail("unterminated triple-quoted string literal", true, start_line, col);
                fail("unterminated string literal", false, start_line, col);
            }
            char c = src[i];
            if (c == '\\' && i + 1 < src.size()) {
                text += c;
                text += src[i + 1];
                if (src[i + 1] == '\n') line++, line_start = i + 2;
                i += 2;
                continue;
            }
            if (c == q && (!triple || (i + 2 < src.size() && src[i + 1] == q && src[i + 2] == q))) {
                i += triple ? 3 : 1;
                break;
            }
            if (c == '\n') {
                if (!triple) fail("unterminated string literal", false, start_line, col);
                line++;
                line_start = i + 1;
            }
            text += c;
            i++;
        }
        t.s = t.fstr ? text : decode_escapes(text, t.raw, file, start_line);
        if (t.fstr && !t.raw) {
            // the escapes of an f-string are decoded in its literal parts, by the parser
        }
        out.push_back(t);
    }

    void run() {
        bool at_line_start = true;
        while (i < src.size() || at_line_start) {
            if (at_line_start && depth == 0) {
                // the indentation of a line with something on it
                int col = 0;
                size_t j = i;
                while (j < src.size() && (src[j] == ' ' || src[j] == '\t' || src[j] == '\f')) {
                    col = src[j] == '\t' ? (col / 8 + 1) * 8 : src[j] == '\f' ? 0 : col + 1;
                    j++;
                }
                if (j >= src.size()) {
                    i = j;
                    break;
                }
                if (src[j] == '\n' || src[j] == '#' || src[j] == '\r') {  // a blank line or only a comment
                    while (j < src.size() && src[j] != '\n') j++;
                    i = j < src.size() ? j + 1 : j;
                    line++;
                    line_start = i;
                    continue;
                }
                if (src[j] == '\\' && j + 1 < src.size() && src[j + 1] == '\n') {
                    i = j;
                } else {
                    i = j;
                    if (col > indents.back()) {
                        indents.push_back(col);
                        push(Token::Indent, "", line, col + 1);
                    } else {
                        while (col < indents.back()) {
                            indents.pop_back();
                            push(Token::Dedent, "", line, col + 1);
                        }
                        if (col != indents.back()) fail("unindent does not match any outer indentation level", false, line, col + 1);
                    }
                }
                at_line_start = false;
            }
            if (i >= src.size()) break;
            char c = src[i];
            int col = (int)(i - line_start) + 1;
            if (c == ' ' || c == '\t' || c == '\f' || c == '\r') {
                i++;
                continue;
            }
            if (c == '#') {
                while (i < src.size() && src[i] != '\n') i++;
                continue;
            }
            if (c == '\\') {
                size_t j = i + 1;
                if (j < src.size() && src[j] == '\r') j++;
                if (j < src.size() && src[j] == '\n') {
                    i = j + 1;
                    line++;
                    line_start = i;
                    continue;
                }
                if (j >= src.size()) fail("unexpected EOF while parsing", true);
                fail("unexpected character after line continuation character");
            }
            if (c == '\n') {
                i++;
                if (depth == 0) {
                    push(Token::Newline, "", line, col);
                    at_line_start = true;
                }
                line++;
                line_start = i;
                continue;
            }
            if (isdigit((unsigned char)c) || (c == '.' && i + 1 < src.size() && isdigit((unsigned char)src[i + 1]))) {
                number(col);
                continue;
            }
            if (name_start(c)) {
                size_t j = i;
                while (j < src.size() && name_char(src[j])) j++;
                std::string w = src.substr(i, j - i);
                if (j < src.size() && (src[j] == '\'' || src[j] == '"') && w.size() <= 2) {
                    std::string l;
                    for (char x : w) l += (char)tolower(x);
                    if (l == "r" || l == "b" || l == "f" || l == "u" || l == "rb" || l == "br" || l == "fr" || l == "rf") {
                        i = j;
                        string(col, l);
                        continue;
                    }
                }
                push(Token::Name, w, line, col);
                i = j;
                continue;
            }
            if (c == '\'' || c == '"') {
                string(col, "");
                continue;
            }
            bool found = false;
            for (int k = 0; OPS[k]; k++) {
                size_t n = strlen(OPS[k]);
                if (src.compare(i, n, OPS[k]) == 0) {
                    std::string op = OPS[k];
                    if (op == "(" || op == "[" || op == "{") depth++, bracket_lines.push_back(line);
                    if (op == ")" || op == "]" || op == "}") {
                        if (depth == 0) fail("unmatched '" + op + "'");
                        depth--;
                        bracket_lines.pop_back();
                    }
                    push(Token::Op, op, line, col);
                    i += n;
                    found = true;
                    break;
                }
            }
            if (!found) {
                if (c == '!' ) fail("invalid syntax");
                if (c == '$' || c == '?' || c == '`') fail(std::string("invalid character '") + c + "'");
                fail("invalid character");
            }
        }
        if (depth > 0) fail("'(' was never closed", true, bracket_lines.back());
        if (!out.empty() && out.back().t != Token::Newline && out.back().t != Token::Dedent) push(Token::Newline, "", line, 1);
        while (indents.size() > 1) {
            indents.pop_back();
            push(Token::Dedent, "", line, 1);
        }
        push(Token::End, "", line, 1);
    }
};

}  // namespace

std::vector<Token> tokenize(const std::string &src, const std::string &filename) {
    Lexer l(src, filename);
    l.run();
    return std::move(l.out);
}

}  // namespace py
