// Véu: HTML parser. A tokenizer that follows the main states of HTML5 and a tree builder that adds the tags
// pages leave implicit (html, head, body, tbody, tr) and closes p, li, td and friends like browsers do.
#include "dom.h"

#include <algorithm>
#include <cctype>
#include <cstring>

namespace web {

namespace {

struct Entity {
    const char *name;
    int cp;
};
const Entity ENTITIES[] = {
#include "entities.inc"
};

const uint16_t CP1252[32] = {0x20AC, 0x81, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0x8D, 0x017D, 0x8F,
                             0x90, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x9D, 0x017E, 0x0178};

bool in_list(const std::string &t, std::initializer_list<const char *> l) {
    for (auto x : l)
        if (t == x) return true;
    return false;
}

bool is_void(const std::string &t) {
    return in_list(t, {"area", "base", "br", "col", "embed", "hr", "img", "input", "link", "meta", "param", "source", "track", "wbr", "keygen"});
}

bool closes_p(const std::string &t) {
    return in_list(t, {"address", "article", "aside", "blockquote", "center", "details", "dialog", "dir", "div", "dl", "fieldset", "figcaption", "figure",
                       "footer", "form", "h1", "h2", "h3", "h4", "h5", "h6", "header", "hgroup", "hr", "main", "menu", "nav", "ol", "p", "pre", "section",
                       "summary", "table", "ul", "li", "dd", "dt", "listing", "xmp"});
}

bool head_only(const std::string &t) { return in_list(t, {"title", "meta", "link", "base", "style", "script", "noscript"}); }

struct Token {
    enum Kind { Start, End, Text, Comment, Doctype, Eof } kind = Text;
    std::string name, data;
    std::vector<std::pair<std::string, std::string>> attrs;
    bool self_closing = false;
};

// ---------------- tree builder ----------------

class Builder {
public:
    Builder(Document &d, Node *ctx) : doc(d) {
        if (ctx) {
            stack.push_back(ctx);
            fragment = true;
            in_body = true;
        } else stack.push_back(doc.root);
    }

    void token(Token &t) {
        if (doc.truncated) return;
        switch (t.kind) {
            case Token::Doctype: return;
            case Token::Comment:
                add(doc.make(NodeType::Comment, t.data));
                return;
            case Token::Text: text(t.data); return;
            case Token::Start: start(t); return;
            case Token::End: end(t.name); return;
            case Token::Eof: return;
        }
    }

    void finish() {
        if (fragment) return;
        ensure_body();
        Node *h = doc.html();
        if (h && !doc.head()) {
            Node *hd = doc.make(NodeType::Element, "head");
            doc.insert_before(h, hd, h->kids.empty() ? nullptr : h->kids[0]);
        }
    }

private:
    Document &doc;
    std::vector<Node *> stack;
    bool fragment = false, in_body = false;

    Node *cur() { return stack.back(); }

    bool full() {
        if (doc.pool.size() >= MAX_NODES) doc.truncated = true;
        return doc.truncated;
    }

    void add(Node *n) {
        if (!n) return;
        doc.append(cur(), n);
    }

    void ensure_html() {
        if (fragment || doc.html()) {
            if (!fragment && stack.size() == 1) stack.push_back(doc.html());
            return;
        }
        Node *h = doc.make(NodeType::Element, "html");
        doc.append(doc.root, h);
        stack.push_back(h);
    }

    void ensure_head() {
        ensure_html();
        if (fragment || doc.head()) return;
        Node *hd = doc.make(NodeType::Element, "head");
        doc.append(doc.html(), hd);
    }

    void ensure_body() {
        if (fragment || in_body) return;
        ensure_head();
        Node *b = doc.body();
        if (!b) {
            b = doc.make(NodeType::Element, "body");
            doc.append(doc.html(), b);
        }
        stack.resize(1);
        stack.push_back(doc.html());
        stack.push_back(b);
        in_body = true;
    }

    void text(const std::string &s) {
        if (s.empty()) return;
        bool blank = s.find_first_not_of(" \t\r\n\f") == std::string::npos;
        if (!in_body && blank) return;  // spaces between head tags
        if (!in_body) {
            Node *c = cur();
            if (c->is("title") || c->is("style") || c->is("script") || c->is("noscript")) {
                append_text(s);
                return;
            }
            ensure_body();
        }
        // text straight inside a table goes in front of it, like browsers ("foster parenting"); spaces stay
        Node *c = cur();
        if (!blank && (c->is("table") || c->is("tbody") || c->is("thead") || c->is("tfoot") || c->is("tr"))) {
            Node *table = nullptr;
            for (size_t i = stack.size(); i-- > 0;)
                if (stack[i]->is("table")) {
                    table = stack[i];
                    break;
                }
            if (table && table->parent) {
                if (full()) return;
                Node *t = doc.make(NodeType::Text, s);
                doc.insert_before(table->parent, t, table);
                return;
            }
        }
        append_text(s);
    }

    void append_text(const std::string &s) {
        Node *c = cur();
        if (!c->kids.empty() && c->kids.back()->type == NodeType::Text) {
            if (c->kids.back()->text.size() < MAX_PAGE) c->kids.back()->text += s;
            return;
        }
        if (full()) return;
        add(doc.make(NodeType::Text, s));
    }

    bool open(const char *tag) const {
        for (size_t i = stack.size(); i-- > 0;) {
            if (stack[i]->tag == tag) return true;
            if (in_list(stack[i]->tag, {"table", "html", "td", "th", "button"}) && strcmp(tag, "table") != 0) break;
        }
        return false;
    }

    void pop_until(const char *tag) {
        while (stack.size() > 1) {
            Node *n = stack.back();
            stack.pop_back();
            if (n->tag == tag) break;
        }
    }

    // closes the open tags of the list that are above the nearest "stop" tag
    void close_any(std::initializer_list<const char *> list, std::initializer_list<const char *> stop) {
        size_t found = 0;
        for (size_t i = stack.size(); i-- > 1;) {
            const std::string &t = stack[i]->tag;
            if (in_list(t, stop)) break;
            if (in_list(t, list)) found = i;  // the outermost one: "<tr><td>" closes the cell and the row
        }
        if (found) stack.resize(found);
    }

    void push(Node *n, bool self_closing) {
        add(n);
        if (self_closing || is_void(n->tag)) return;
        if (stack.size() >= MAX_DEPTH) {  // too deep: the rest goes in the deepest element
            doc.truncated = true;
            return;
        }
        stack.push_back(n);
    }

    void start(Token &t) {
        const std::string &name = t.name;
        if (name == "html") {
            ensure_html();
            if (Node *h = doc.html())
                for (auto &a : t.attrs)
                    if (!h->has(a.first)) h->set(a.first, a.second);
            return;
        }
        if (full()) return;
        if (!in_body && !fragment) {
            if (name == "head") {
                ensure_head();
                stack.resize(1);
                stack.push_back(doc.html());
                stack.push_back(doc.head());
                return;
            }
            // a <noscript> of the head stays there (React hydrates the head and looks for it), with what it holds
            bool in_head_noscript = stack.size() > 1 && stack.back()->is("noscript") && stack.back()->parent == doc.head();
            if (head_only(name) && in_head_noscript && name != "noscript") {
                Node *n = make(t);
                push(n, t.self_closing);
                return;
            }
            if (in_head_noscript) {
                // anything else closes it; the rest of it goes to the body inside a <noscript> of its own, so it
                // shows only without scripts, as in browsers (login.live.com: "To find out whether your browser...")
                stack.pop_back();
                if (name != "body") {
                    ensure_body();
                    push(doc.make(NodeType::Element, "noscript"), false);
                }
            }
            if (head_only(name) && (name != "noscript" || !t.self_closing)) {
                ensure_head();
                stack.resize(1);
                stack.push_back(doc.html());
                stack.push_back(doc.head());
                Node *n = make(t);
                push(n, t.self_closing);
                return;
            }
            if (name == "body") {
                ensure_head();
                Node *b = doc.make(NodeType::Element, "body");
                b->attrs = t.attrs;
                doc.append(doc.html(), b);
                stack.resize(1);
                stack.push_back(doc.html());
                stack.push_back(b);
                in_body = true;
                return;
            }
            ensure_body();
        }
        if (name == "body") {
            if (Node *b = doc.body())
                for (auto &a : t.attrs)
                    if (!b->has(a.first)) b->set(a.first, a.second);
            return;
        }
        if (name == "head") return;
        // implied ends
        if (closes_p(name) && open("p")) pop_until("p");
        if (name == "li") close_any({"li"}, {"ul", "ol", "menu", "table"});
        if (name == "dt" || name == "dd") close_any({"dt", "dd"}, {"dl", "table"});
        if (name == "option") close_any({"option"}, {"select", "datalist"});
        if (name == "optgroup") close_any({"option", "optgroup"}, {"select"});
        if (in_list(name, {"h1", "h2", "h3", "h4", "h5", "h6"}) && in_list(cur()->tag, {"h1", "h2", "h3", "h4", "h5", "h6"})) stack.pop_back();
        if (name == "a" && open("a")) pop_until("a");
        if (name == "button" && open("button")) pop_until("button");
        if (name == "form" && open("form")) return;
        // tables
        if (in_list(name, {"thead", "tbody", "tfoot"})) close_any({"thead", "tbody", "tfoot", "tr", "td", "th", "caption"}, {"table"});
        if (name == "caption" || name == "colgroup") close_any({"thead", "tbody", "tfoot", "tr", "td", "th"}, {"table"});
        if (name == "tr") {
            close_any({"tr", "td", "th"}, {"table", "thead", "tbody", "tfoot"});
            if (cur()->is("table")) push(doc.make(NodeType::Element, "tbody"), false);
        }
        if (name == "td" || name == "th") {
            close_any({"td", "th"}, {"tr", "table"});
            if (cur()->is("table")) push(doc.make(NodeType::Element, "tbody"), false);
            if (in_list(cur()->tag, {"tbody", "thead", "tfoot"})) push(doc.make(NodeType::Element, "tr"), false);
        }
        if (name == "col" && cur()->is("table")) push(doc.make(NodeType::Element, "colgroup"), false);
        if (name == "table" && cur()->is("table")) stack.pop_back();
        if (name == "image") t.name = "img";
        Node *n = make(t);
        push(n, t.self_closing && !in_list(t.name, {"div", "span", "p", "a", "td", "li", "script", "style", "textarea", "title", "iframe"}));
    }

    Node *make(Token &t) {
        Node *n = doc.make(NodeType::Element, t.name);
        n->attrs = std::move(t.attrs);
        return n;
    }

    void end(const std::string &name) {
        if (name == "head") {
            if (!fragment && cur()->is("head")) stack.pop_back();
            return;
        }
        if (name == "body" || name == "html") return;  // the rest of the page still goes in body
        if (!in_body && !fragment) {
            if (cur()->tag == name) stack.pop_back();
            return;
        }
        if (name == "p" && !open("p")) {
            push(doc.make(NodeType::Element, "p"), true);  // </p> alone makes an empty paragraph
            return;
        }
        if (name == "br") {
            push(doc.make(NodeType::Element, "br"), true);
            return;
        }
        for (size_t i = stack.size(); i-- > 1;) {
            if (stack[i]->tag == name) {
                stack.resize(i);
                return;
            }
            // closing tags do not cross these, so a stray </div> in a cell does not close the table
            if (in_list(stack[i]->tag, {"table", "td", "th", "button", "object", "marquee", "template"}) && !in_list(name, {"table", "tr", "tbody", "thead", "tfoot"}))
                return;
            if (fragment && stack[i] == stack[0]) return;
        }
    }
};

// ---------------- tokenizer ----------------

bool alpha(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
bool space(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f'; }

void tokenize(const std::string &s, Builder &b) {
    size_t i = 0, n = s.size();
    std::string text;
    auto flush = [&]() {
        if (text.empty()) return;
        Token t;
        t.kind = Token::Text;
        t.data = decode_entities(text);
        text.clear();
        b.token(t);
    };
    while (i < n) {
        char c = s[i];
        if (c != '<') {
            size_t j = s.find('<', i);
            if (j == std::string::npos) j = n;
            text.append(s, i, j - i);
            i = j;
            continue;
        }
        // '<'
        if (i + 1 >= n) {
            text += '<';
            i++;
            continue;
        }
        char d = s[i + 1];
        if (d == '!') {
            flush();
            Token t;
            if (s.compare(i, 4, "<!--") == 0) {
                size_t e = s.find("-->", i + 4);
                t.kind = Token::Comment;
                t.data = s.substr(i + 4, (e == std::string::npos ? n : e) - (i + 4));
                i = e == std::string::npos ? n : e + 3;
            } else {
                size_t e = s.find('>', i);
                t.kind = s.size() > i + 9 && lower(s.substr(i + 2, 7)) == "doctype" ? Token::Doctype : Token::Comment;
                t.data = s.substr(i + 2, (e == std::string::npos ? n : e) - (i + 2));
                i = e == std::string::npos ? n : e + 1;
            }
            b.token(t);
            continue;
        }
        if (d == '?') {  // bogus comment
            flush();
            size_t e = s.find('>', i);
            i = e == std::string::npos ? n : e + 1;
            continue;
        }
        bool closing = d == '/';
        size_t p = i + (closing ? 2 : 1);
        if (p >= n || !alpha(s[p])) {
            if (closing && p < n && s[p] == '>') {
                i = p + 1;  // "</>" is dropped
                continue;
            }
            text += '<';
            i++;
            continue;
        }
        flush();
        Token t;
        t.kind = closing ? Token::End : Token::Start;
        size_t q = p;
        while (q < n && !space(s[q]) && s[q] != '/' && s[q] != '>') q++;
        t.name = lower(s.substr(p, q - p));
        // attributes
        for (;;) {
            while (q < n && (space(s[q]) || (s[q] == '/' && !(q + 1 < n && s[q + 1] == '>')))) q++;
            if (q >= n) break;
            if (s[q] == '>') {
                q++;
                break;
            }
            if (s[q] == '/' && q + 1 < n && s[q + 1] == '>') {
                t.self_closing = true;
                q += 2;
                break;
            }
            size_t a = q;
            q++;  // the first character may be '=' and still be part of the name
            while (q < n && !space(s[q]) && s[q] != '/' && s[q] != '>' && s[q] != '=') q++;
            std::string name = lower(s.substr(a, q - a)), value;
            while (q < n && space(s[q])) q++;
            if (q < n && s[q] == '=') {
                q++;
                while (q < n && space(s[q])) q++;
                if (q < n && (s[q] == '"' || s[q] == '\'')) {
                    char quote = s[q++];
                    size_t e = s.find(quote, q);
                    if (e == std::string::npos) e = n;
                    value = s.substr(q, e - q);
                    q = e < n ? e + 1 : n;
                } else {
                    size_t e = q;
                    while (e < n && !space(s[e]) && s[e] != '>') e++;
                    value = s.substr(q, e - q);
                    q = e;
                }
                value = decode_entities(value, true);
            }
            if (!closing && t.attrs.size() < 256) {
                bool dup = false;
                for (auto &x : t.attrs) dup |= x.first == name;
                if (!dup) t.attrs.emplace_back(name, value);
            }
        }
        i = q;
        std::string name = t.name;
        bool raw = !closing && (name == "script" || name == "style" || name == "textarea" || name == "title" || name == "xmp" || name == "noembed" ||
                                name == "iframe" || name == "noframes");
        b.token(t);
        if (raw && !t.self_closing) {
            // raw text: everything until the closing tag; title and textarea still decode entities
            std::string close = "</" + name;
            size_t e = i;
            for (;;) {
                e = s.find("</", e);
                if (e == std::string::npos) {
                    e = n;
                    break;
                }
                if (lower(s.substr(e, close.size())) == close && (e + close.size() >= n || space(s[e + close.size()]) || s[e + close.size()] == '>' || s[e + close.size()] == '/'))
                    break;
                e += 2;
            }
            Token body;
            body.kind = Token::Text;
            body.data = s.substr(i, e - i);
            if (name == "title" || name == "textarea") body.data = decode_entities(body.data);
            if (name == "textarea" && !body.data.empty() && body.data[0] == '\n') body.data.erase(0, 1);
            if (!body.data.empty()) b.token(body);
            Token end;
            end.kind = Token::End;
            end.name = name;
            b.token(end);
            if (e >= n) i = n;
            else {
                size_t g = s.find('>', e);
                i = g == std::string::npos ? n : g + 1;
            }
        }
    }
    flush();
}

}  // namespace

// ---------------- Node and Document ----------------

const std::string *Node::attr(const std::string &name) const {
    for (auto &a : attrs)
        if (a.first == name) return &a.second;
    return nullptr;
}

void Node::set(const std::string &name, const std::string &v) {
    for (auto &a : attrs)
        if (a.first == name) {
            a.second = v;
            return;
        }
    attrs.emplace_back(name, v);
}

void Node::remove_attr(const std::string &name) {
    for (size_t i = 0; i < attrs.size(); i++)
        if (attrs[i].first == name) {
            attrs.erase(attrs.begin() + (long)i);
            return;
        }
}

bool Node::has_class(const std::string &c) const {
    const std::string *a = attr("class");
    if (!a || c.empty()) return false;
    size_t p = 0;
    while ((p = a->find(c, p)) != std::string::npos) {
        bool left = p == 0 || space((*a)[p - 1]), right = p + c.size() == a->size() || space((*a)[p + c.size()]);
        if (left && right) return true;
        p += c.size();
    }
    return false;
}

std::string Node::text_content() const {
    if (type == NodeType::Text) return text;
    std::string s;
    for (Node *k : kids)
        if (k->type != NodeType::Comment) s += k->text_content();
    return s;
}

Node *Node::first_element() const {
    for (Node *k : kids)
        if (k->type == NodeType::Element) return k;
    return nullptr;
}

Document::Document() {
    root = make(NodeType::Document);
}

Node *Document::make(NodeType t, const std::string &tag_or_text) {
    pool.emplace_back(new Node());
    Node *n = pool.back().get();
    n->type = t;
    if (t == NodeType::Element) n->tag = tag_or_text;
    else n->text = tag_or_text;
    return n;
}

Node *Document::html() const {
    for (Node *k : root->kids)
        if (k->is("html")) return k;
    return nullptr;
}

static Node *child(Node *p, const char *tag) {
    if (!p) return nullptr;
    for (Node *k : p->kids)
        if (k->is(tag)) return k;
    return nullptr;
}

Node *Document::body() const { return child(html(), "body"); }
Node *Document::head() const { return child(html(), "head"); }

void Document::append(Node *parent, Node *kid) {
    detach(kid);
    kid->parent = parent;
    parent->kids.push_back(kid);
}

void Document::insert_before(Node *parent, Node *kid, Node *ref) {
    detach(kid);
    kid->parent = parent;
    auto it = std::find(parent->kids.begin(), parent->kids.end(), ref);
    parent->kids.insert(it, kid);
}

void Document::detach(Node *n) {
    if (!n->parent) return;
    auto &k = n->parent->kids;
    k.erase(std::remove(k.begin(), k.end(), n), k.end());
    n->parent = nullptr;
}

// ---------------- text ----------------

std::string lower(std::string s) {
    for (char &c : s)
        if (c >= 'A' && c <= 'Z') c = (char)(c + 32);
    return s;
}

std::string trim(const std::string &s) {
    size_t a = s.find_first_not_of(" \t\r\n\f"), b = s.find_last_not_of(" \t\r\n\f");
    return a == std::string::npos ? std::string() : s.substr(a, b - a + 1);
}

std::vector<std::string> split_ws(const std::string &s) {
    std::vector<std::string> r;
    size_t i = 0;
    while (i < s.size()) {
        while (i < s.size() && space(s[i])) i++;
        size_t j = i;
        while (j < s.size() && !space(s[j])) j++;
        if (j > i) r.push_back(s.substr(i, j - i));
        i = j;
    }
    return r;
}

void append_utf8(std::string &o, uint32_t cp) {
    if (cp == 0 || (cp >= 0xD800 && cp <= 0xDFFF) || cp > 0x10FFFF) cp = 0xFFFD;
    if (cp < 0x80) o += (char)cp;
    else if (cp < 0x800) {
        o += (char)(0xC0 | (cp >> 6));
        o += (char)(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        o += (char)(0xE0 | (cp >> 12));
        o += (char)(0x80 | ((cp >> 6) & 0x3F));
        o += (char)(0x80 | (cp & 0x3F));
    } else {
        o += (char)(0xF0 | (cp >> 18));
        o += (char)(0x80 | ((cp >> 12) & 0x3F));
        o += (char)(0x80 | ((cp >> 6) & 0x3F));
        o += (char)(0x80 | (cp & 0x3F));
    }
}

uint32_t next_utf8(const std::string &s, size_t &i) {
    unsigned char c = (unsigned char)s[i++];
    if (c < 0x80) return c;
    int extra = c >= 0xF0 && c < 0xF5 ? 3 : c >= 0xE0 ? 2 : c >= 0xC2 && c < 0xE0 ? 1 : -1;
    if (extra < 0) return 0xFFFD;
    uint32_t cp = c & (0x3F >> extra);
    for (int k = 0; k < extra; k++) {
        if (i >= s.size() || ((unsigned char)s[i] & 0xC0) != 0x80) return 0xFFFD;
        cp = (cp << 6) | ((unsigned char)s[i++] & 0x3F);
    }
    if ((extra == 2 && cp < 0x800) || (extra == 3 && (cp < 0x10000 || cp > 0x10FFFF)) || (cp >= 0xD800 && cp <= 0xDFFF)) return 0xFFFD;
    return cp;
}

std::string decode_entities(const std::string &s, bool in_attr) {
    if (s.find('&') == std::string::npos) return s;
    std::string o;
    o.reserve(s.size());
    for (size_t i = 0; i < s.size();) {
        if (s[i] != '&') {
            o += s[i++];
            continue;
        }
        size_t j = i + 1;
        if (j < s.size() && s[j] == '#') {
            j++;
            bool hex = j < s.size() && (s[j] == 'x' || s[j] == 'X');
            if (hex) j++;
            size_t start = j;
            uint32_t cp = 0;
            while (j < s.size() && (hex ? isxdigit((unsigned char)s[j]) : isdigit((unsigned char)s[j]))) {
                if (cp < 0x110000) cp = cp * (hex ? 16 : 10) + (uint32_t)(isdigit((unsigned char)s[j]) ? s[j] - '0' : (tolower(s[j]) - 'a' + 10));
                j++;
            }
            if (j == start) {
                o += s[i++];
                continue;
            }
            if (j < s.size() && s[j] == ';') j++;
            if (cp >= 0x80 && cp <= 0x9F) cp = CP1252[cp - 0x80];
            append_utf8(o, cp);
            i = j;
            continue;
        }
        size_t k = j;
        while (k < s.size() && k - j < 32 && isalnum((unsigned char)s[k])) k++;
        // the longest known name that starts here ("&notit;" is "¬it;")
        bool found = false;
        for (size_t len = k - j; len > 0 && !found; len--) {
            std::string name = s.substr(j, len);
            const Entity *lo = ENTITIES, *hi = ENTITIES + sizeof ENTITIES / sizeof ENTITIES[0];
            auto it = std::lower_bound(lo, hi, name, [](const Entity &e, const std::string &n) { return strcmp(e.name, n.c_str()) < 0; });
            if (it == hi || name != it->name) continue;
            bool semi = j + len < s.size() && s[j + len] == ';';
            // in attributes "&copy=" stays as it is, so links with query strings keep working
            if (!semi && (in_attr || len < (size_t)(k - j))) {
                if (in_attr) continue;
            }
            append_utf8(o, (uint32_t)it->cp);
            i = j + len + (semi ? 1 : 0);
            found = true;
        }
        if (!found) o += s[i++];
    }
    return o;
}

std::string sniff_charset(const std::string &b, const std::string &ct) {
    auto pick = [](std::string v) {
        v = lower(trim(v));
        while (!v.empty() && (v.back() == '"' || v.back() == '\'' || v.back() == ';')) v.pop_back();
        while (!v.empty() && (v[0] == '"' || v[0] == '\'')) v.erase(0, 1);
        return v;
    };
    size_t p = lower(ct).find("charset=");
    if (p != std::string::npos) return pick(ct.substr(p + 8, ct.find(';', p) == std::string::npos ? std::string::npos : ct.find(';', p) - p - 8));
    if (b.size() >= 3 && (unsigned char)b[0] == 0xEF && (unsigned char)b[1] == 0xBB && (unsigned char)b[2] == 0xBF) return "utf-8";
    std::string head = lower(b.substr(0, 2048));
    for (size_t m = head.find("<meta"); m != std::string::npos; m = head.find("<meta", m + 5)) {
        size_t e = head.find('>', m);
        std::string tag = head.substr(m, e == std::string::npos ? std::string::npos : e - m);
        size_t c = tag.find("charset=");
        if (c == std::string::npos) continue;
        std::string v = tag.substr(c + 8);
        size_t stop = v.find_first_of(" \"';/>", v[0] == '"' || v[0] == '\'' ? 1 : 0);
        return pick(v.substr(0, stop));
    }
    return "utf-8";
}

std::string to_utf8(const std::string &b, const std::string &cs) {
    std::string c = lower(cs);
    size_t start = b.size() >= 3 && (unsigned char)b[0] == 0xEF && (unsigned char)b[1] == 0xBB && (unsigned char)b[2] == 0xBF ? 3 : 0;
    if (c == "iso-8859-1" || c == "latin1" || c == "latin-1" || c == "windows-1252" || c == "cp1252" || c == "us-ascii" || c == "iso-8859-15") {
        std::string o;
        o.reserve(b.size() + b.size() / 8);
        for (unsigned char x : b) append_utf8(o, x >= 0x80 && x < 0xA0 ? CP1252[x - 0x80] : x);
        return o;
    }
    // UTF-8: broken bytes become the replacement character, so later stages only see valid text
    std::string o;
    o.reserve(b.size());
    for (size_t i = start; i < b.size();) {
        if ((unsigned char)b[i] < 0x80) {
            o += b[i++] == 0 ? ' ' : b[i - 1];
            continue;
        }
        append_utf8(o, next_utf8(b, i));
    }
    return o;
}

void init_forms(Document &d) {
    walk(d.root, [](Node *n) {
        if (n->is("input")) {
            n->value = n->get("value");
            n->checked = n->has("checked");
        } else if (n->is("textarea")) n->value = n->text_content();
        return true;
    });
}

std::unique_ptr<Document> parse_html(const std::string &bytes, const std::string &content_type) {
    std::unique_ptr<Document> d(new Document());
    d->charset = sniff_charset(bytes, content_type);
    std::string s = to_utf8(bytes.size() > MAX_PAGE ? bytes.substr(0, MAX_PAGE) : bytes, d->charset);
    Builder b(*d, nullptr);
    tokenize(s, b);
    b.finish();
    if (Node *h = d->head())
        for (Node *k : h->kids)
            if (k->is("title")) d->title = trim(k->text_content());
    if (d->title.empty() && d->html())  // a <title> that ended up in the body still counts
        walk(d->html(), [&](Node *n) {
            if (n->is("title") && d->title.empty()) d->title = trim(n->text_content());
            return d->title.empty();
        });
    // spaces in the title become single spaces
    std::string t;
    for (char ch : d->title) {
        if (space(ch)) {
            if (!t.empty() && t.back() != ' ') t += ' ';
        } else t += ch;
    }
    d->title = t;
    init_forms(*d);
    return d;
}

void parse_fragment(Document &doc, Node *parent, const std::string &html) {
    Builder b(doc, parent);
    tokenize(html, b);
}

static void esc(std::string &o, const std::string &s, bool attr) {
    for (char c : s) {
        if (c == '&') o += "&amp;";
        else if (c == '<' && !attr) o += "&lt;";
        else if (c == '>' && !attr) o += "&gt;";
        else if (c == '"' && attr) o += "&quot;";
        else o += c;
    }
}

static void ser(const Node *n, std::string &o) {
    for (const Node *k : n->kids) {
        if (k->type == NodeType::Text) {
            if (n->is("script") || n->is("style")) o += k->text;
            else esc(o, k->text, false);
        } else if (k->type == NodeType::Comment) {
            o += "<!--" + k->text + "-->";
        } else if (k->type == NodeType::Element) {
            o += "<" + k->tag;
            for (auto &a : k->attrs) {
                o += " " + a.first + "=\"";
                esc(o, a.second, true);
                o += "\"";
            }
            o += ">";
            if (is_void(k->tag)) continue;
            ser(k, o);
            o += "</" + k->tag + ">";
        }
    }
}

std::string serialize(const Node *n) {
    std::string o;
    ser(n, o);
    return o;
}

}  // namespace web
