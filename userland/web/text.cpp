// Véu: text dump of a page.
#include "text.h"

#include "css.h"
#include "layout.h"

namespace web {

namespace {

size_t cols(const std::string &s) {
    size_t n = 0;
    for (size_t i = 0; i < s.size();) {
        uint32_t cp = next_utf8(s, i);
        if (!(cp >= 0x300 && cp < 0x370)) n++;
    }
    return n;
}

class Dumper {
public:
    Dumper(int w) : width(w) {}
    TextDump r;

    void node(Node *n, int d) {
        if (d > 400) return;
        if (n->type == NodeType::Text) {
            const ComputedStyle *st = n->parent ? n->parent->style.get() : nullptr;
            if (!st || st->hidden) return;
            text(apply_transform(n->text, st->transform), st->white == Space::Pre || st->white == Space::PreWrap);
            return;
        }
        if (n->type == NodeType::Document) {
            for (Node *k : n->kids) node(k, d + 1);
            return;
        }
        if (n->type != NodeType::Element || !n->style || n->style->display == Display::None) return;
        const ComputedStyle &s = *n->style;
        const std::string &t = n->tag;
        if (t == "br") {
            newline(true);
            return;
        }
        if (t == "hr") {
            para();
            word(std::string((size_t)std::max(4, width - indent - 2), '-'));
            para();
            return;
        }
        if (t == "img") {
            std::string alt = trim(n->get("alt"));
            int w = atoi(n->get("width").c_str()), h = atoi(n->get("height").c_str());
            if (alt.empty() && ((w > 0 && w <= 2) || (h > 0 && h <= 2))) return;
            word(alt.empty() ? "[imagem]" : "[" + alt + "]");
            return;
        }
        if (t == "input") {
            std::string type = lower(n->get("type"));
            if (type == "hidden") return;
            if (type == "submit" || type == "button" || type == "reset") word("[ " + (n->has("value") ? n->get("value") : std::string("Enviar")) + " ]");
            else if (type == "checkbox") word(n->checked ? "[x]" : "[ ]");
            else if (type == "radio") word(n->checked ? "(*)" : "( )");
            else {
                std::string v = type == "password" ? std::string(n->value.size(), '*') : n->value;
                word("[" + (v.empty() ? n->get("placeholder") + "____" : v) + "]");
            }
            return;
        }
        if (t == "select") {
            std::string first;
            walk(n, [&](Node *o) {
                if (o->is("option")) {
                    if (first.empty() || o->has("selected")) first = trim(o->text_content());
                    return false;
                }
                return true;
            });
            word("[" + first + " v]");
            return;
        }
        if (t == "textarea") {
            para();
            word("[" + (n->value.empty() ? n->get("placeholder") : n->value) + "]");
            para();
            return;
        }
        if (t == "iframe" || t == "video" || t == "audio" || t == "object" || t == "embed" || t == "canvas") {
            word("[" + t + "]");
            return;
        }
        bool block = s.display != Display::Inline && s.display != Display::InlineBlock;
        bool cell = s.display == Display::TableCell;
        bool row = s.display == Display::TableRow;
        bool spaced = t == "p" || t == "h1" || t == "h2" || t == "h3" || t == "h4" || t == "h5" || t == "h6" || t == "pre" || t == "blockquote" || t == "table" ||
                      t == "ul" || t == "ol" || t == "dl" || t == "figure";
        int saved_indent = indent;
        if (cell) {
            if (!cell_first) {
                space = true;
                word("|");
                space = true;
            }
            cell_first = false;
        } else if (block) {
            if (spaced) para();
            else newline(false);
        }
        if (row) cell_first = true;
        if (t == "ul" || t == "ol" || t == "blockquote" || t == "dd") indent += 3;
        if (s.display == Display::ListItem) {
            int idx = 1;
            if (n->parent) {
                int start = n->parent->has("start") ? atoi(n->parent->get("start").c_str()) : 1, k = 0;
                for (Node *x : n->parent->kids)
                    if (x->type == NodeType::Element && x->style && x->style->display == Display::ListItem) {
                        if (x == n) break;
                        k++;
                    }
                idx = start + k;
            }
            std::string m = list_marker(s.list, idx);
            if (s.list == ListStyle::Disc || s.list == ListStyle::Square) m = "*";
            else if (s.list == ListStyle::Circle) m = "+";
            if (!m.empty()) {
                word(m);
                space = true;
                hang = (int)cols(m) + 1;
            }
        }
        if (t == "h1" || t == "h2") upper++;
        for (Node *k : n->kids) node(k, d + 1);
        if (t == "h1" || t == "h2") upper--;
        if ((t == "a" && n->has("href")) || t == "area") {
            r.links.push_back(n);
            glue("[" + std::to_string(r.links.size()) + "]");
        }
        indent = saved_indent;
        if (block && !cell) {
            if (spaced) para();
            else newline(false);
            hang = 0;
        }
    }

    void finish() {
        newline(false);
        // at most one blank line in a row, none at the ends
        std::string o;
        int blanks = 0;
        size_t pos = 0;
        while (pos < out.size()) {
            size_t e = out.find('\n', pos);
            std::string ln = out.substr(pos, e == std::string::npos ? std::string::npos : e - pos);
            pos = e == std::string::npos ? out.size() : e + 1;
            while (!ln.empty() && ln.back() == ' ') ln.pop_back();
            if (ln.empty()) {
                if (++blanks > 1 || o.empty()) continue;
            } else blanks = 0;
            o += ln + "\n";
        }
        while (o.size() >= 2 && o[o.size() - 1] == '\n' && o[o.size() - 2] == '\n') o.pop_back();
        r.text = o;
    }

private:
    int width, indent = 0, hang = 0, upper = 0;
    std::string out, line;
    size_t line_cols = 0;
    bool space = false, cell_first = true;

    void flush_line() {
        if (line.empty()) return;
        out += line + "\n";
        line.clear();
        line_cols = 0;
        space = false;
    }

    void newline(bool force) {
        if (!line.empty()) flush_line();
        else if (force) out += "\n";
    }

    void para() {
        flush_line();
        if (!out.empty() && (out.size() < 2 || out.substr(out.size() - 2) != "\n\n")) out += "\n";
    }

    void word(const std::string &w0) {
        if (w0.empty()) return;
        std::string w = upper ? apply_transform(w0, Transform::Upper) : w0;
        size_t wc = cols(w);
        if (line.empty()) {
            line = std::string((size_t)indent, ' ');
            line_cols = line.size();
        } else if (line_cols + (space ? 1 : 0) + wc > (size_t)width) {
            flush_line();
            line = std::string((size_t)(indent + hang), ' ');
            line_cols = line.size();
        } else if (space) {
            line += ' ';
            line_cols++;
        }
        line += w;
        line_cols += wc;
        space = false;
    }

    void glue(const std::string &w) {
        if (line.empty() || space) word(w);
        else {
            line += w;
            line_cols += cols(w);
        }
    }

    void text(const std::string &s, bool pre) {
        if (pre) {
            for (size_t i = 0; i < s.size(); i++) {
                if (s[i] == '\n') {
                    if (line.empty()) out += "\n";
                    else flush_line();
                } else {
                    if (line.empty()) {
                        line = std::string((size_t)indent, ' ');
                        line_cols = line.size();
                    }
                    line += s[i];
                    if (((unsigned char)s[i] & 0xC0) != 0x80) line_cols++;
                }
            }
            return;
        }
        size_t i = 0;
        if (!s.empty() && (s[0] == ' ' || s[0] == '\n' || s[0] == '\t' || s[0] == '\r')) space = true;
        while (i < s.size()) {
            while (i < s.size() && (s[i] == ' ' || s[i] == '\n' || s[i] == '\t' || s[i] == '\r' || s[i] == '\f')) i++;
            size_t j = i;
            while (j < s.size() && !(s[j] == ' ' || s[j] == '\n' || s[j] == '\t' || s[j] == '\r' || s[j] == '\f')) j++;
            if (j > i) {
                std::string w = s.substr(i, j - i);
                // no-break spaces print as spaces
                size_t p;
                while ((p = w.find("\xC2\xA0")) != std::string::npos) w.replace(p, 2, " ");
                if (!line.empty() && !space) glue(w);
                else word(w);
                space = j < s.size();
            }
            i = j;
        }
    }
};

}  // namespace

TextDump dump_text(Document &doc, int width) {
    Dumper d(std::max(20, width));
    if (Node *b = doc.body()) d.node(b, 0);
    else d.node(doc.root, 0);
    d.finish();
    return d.r;
}

}  // namespace web
