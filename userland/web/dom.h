// Véu, the browser of Shield OS: the document tree (DOM).
// The engine (web/) is plain C++ with no system calls, so it can be tested on the host.
#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace web {

struct ComputedStyle;
struct Box;

enum class NodeType : uint8_t { Document, Element, Text, Comment };

struct Node {
    NodeType type = NodeType::Element;
    std::string tag;   // lower case, elements only
    std::string text;  // text and comments
    std::vector<std::pair<std::string, std::string>> attrs;
    Node *parent = nullptr;
    std::vector<Node *> kids;
    std::shared_ptr<ComputedStyle> style;  // after the cascade
    // state of forms and images, kept by the browser
    std::string value;
    bool checked = false, image_loaded = false;
    int image_id = -1;
    uint32_t js_id = 0;  // object of the script engine, 0 when it has none

    bool is(const char *t) const { return type == NodeType::Element && tag == t; }
    const std::string *attr(const std::string &name) const;
    std::string get(const std::string &name) const { auto a = attr(name); return a ? *a : std::string(); }
    bool has(const std::string &name) const { return attr(name) != nullptr; }
    void set(const std::string &name, const std::string &v);
    void remove_attr(const std::string &name);
    bool has_class(const std::string &c) const;
    std::string text_content() const;
    Node *first_element() const;
};

struct Document {
    std::vector<std::unique_ptr<Node>> pool;  // every node, freed with the document
    Node *root = nullptr;                     // the Document node
    std::string title, base_url, charset = "utf-8";
    bool truncated = false;  // too deep or too many nodes: the rest was dropped

    Document();
    Node *make(NodeType t, const std::string &tag_or_text = "");
    Node *html() const;
    Node *body() const;
    Node *head() const;
    void append(Node *parent, Node *kid);
    void insert_before(Node *parent, Node *kid, Node *ref);
    void detach(Node *n);
};

// limits against hostile pages
constexpr size_t MAX_NODES = 200000, MAX_DEPTH = 512, MAX_PAGE = 8 << 20, MAX_IMAGE_BYTES = 4 << 20;

// ----- HTML -----
std::unique_ptr<Document> parse_html(const std::string &bytes, const std::string &content_type = "");
// "text/html; charset=..." or <meta charset> to UTF-8; Latin-1 and Windows-1252 are converted
std::string to_utf8(const std::string &bytes, const std::string &charset);
std::string sniff_charset(const std::string &bytes, const std::string &content_type);
// &amp; &#233; &eacute; -> UTF-8
std::string decode_entities(const std::string &s, bool in_attr = false);
void append_utf8(std::string &out, uint32_t cp);
uint32_t next_utf8(const std::string &s, size_t &i);  // replacement character for broken bytes
std::string serialize(const Node *n);                 // innerHTML-like, for tests and scripts
void parse_fragment(Document &doc, Node *parent, const std::string &html);  // innerHTML =
void init_forms(Document &doc);  // value and checked from the attributes

// ----- walking -----
template <class F>
void walk(Node *n, F &&f) {
    if (!f(n)) return;
    for (size_t i = 0; i < n->kids.size(); i++) walk(n->kids[i], f);
}

std::string lower(std::string s);
std::string trim(const std::string &s);
std::vector<std::string> split_ws(const std::string &s);

}  // namespace web
