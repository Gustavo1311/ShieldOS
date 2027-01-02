// Véu: what scripts see of the page. window, document, elements, events, timers and modules.
// navigator, screen and the clock say the same as Tor Browser does, for everybody. fetch, XMLHttpRequest,
// document.cookie, localStorage and sessionStorage only when the browser gives them (the full JavaScript);
// there is no WebSocket, indexedDB or canvas.
#include <algorithm>
#include <cmath>
#include <cstring>
#include <set>

#include "js.h"
#include "../css.h"
#include "../net.h"

namespace web {
namespace js {

namespace {

Value arg(std::vector<Value> &a, size_t i) { return i < a.size() ? a[i] : Value(); }

// "background-color" <-> "backgroundColor"
std::string kebab(const std::string &camel) {
    std::string o;
    for (char c : camel) {
        if (c >= 'A' && c <= 'Z') {
            o += '-';
            o += (char)(c + 32);
        } else o += c;
    }
    if (o.compare(0, 4, "css-") == 0 && camel.compare(0, 3, "css") == 0) o = o.substr(4);  // cssFloat
    return o;
}

std::vector<std::string> split_selector_list(const std::string &s) {
    std::vector<std::string> out;
    int depth = 0;
    char quote = 0;
    std::string cur;
    for (char c : s) {
        if (quote) {
            if (c == quote) quote = 0;
        } else if (c == '"' || c == '\'') quote = c;
        else if (c == '(' || c == '[') depth++;
        else if (c == ')' || c == ']') depth--;
        else if (c == ',' && depth == 0) {
            out.push_back(cur);
            cur.clear();
            continue;
        }
        cur += c;
    }
    out.push_back(cur);
    return out;
}

struct SelectorList {
    std::vector<std::shared_ptr<Selector>> list;
    bool match(const Node *n) const {
        for (auto &s : list)
            if (matches(*s, n)) return true;
        return false;
    }
};

SelectorList compile(Engine &E, const std::string &text) {
    SelectorList l;
    for (auto &part : split_selector_list(text)) {
        auto s = parse_selector(part);
        if (!s) E.throw_error("SyntaxError", "'" + text + "' is not a valid selector");
        l.list.push_back(s);
    }
    return l;
}

std::vector<std::pair<std::string, std::string>> inline_decls(const Node *n) {
    std::vector<std::pair<std::string, std::string>> out;
    for (auto &d : parse_decls(n->get("style"))) {
        bool found = false;
        for (auto &o : out)
            if (o.first == d.prop) {
                o.second = d.value;
                found = true;
            }
        if (!found) out.push_back({d.prop, d.value});
    }
    return out;
}

void write_decls(Node *n, const std::vector<std::pair<std::string, std::string>> &decls) {
    std::string s;
    for (auto &d : decls) {
        if (d.second.empty()) continue;
        if (!s.empty()) s += " ";
        s += d.first + ": " + d.second + ";";
    }
    if (s.empty()) n->remove_attr("style");
    else n->set("style", s);
}

Node *prev_sibling(Node *n, bool elements) {
    if (!n->parent) return nullptr;
    auto &k = n->parent->kids;
    auto it = std::find(k.begin(), k.end(), n);
    while (it != k.begin()) {
        --it;
        if (!elements || (*it)->type == NodeType::Element) return *it;
    }
    return nullptr;
}

Node *next_sibling(Node *n, bool elements) {
    if (!n->parent) return nullptr;
    auto &k = n->parent->kids;
    auto it = std::find(k.begin(), k.end(), n);
    if (it == k.end()) return nullptr;
    for (++it; it != k.end(); ++it)
        if (!elements || (*it)->type == NodeType::Element) return *it;
    return nullptr;
}

bool contains(const Node *a, const Node *b) {
    for (const Node *x = b; x; x = x->parent)
        if (x == a) return true;
    return false;
}

std::string outer_html(Node *n) {
    Node holder;
    holder.type = NodeType::Element;
    holder.tag = "div";
    holder.kids.push_back(n);
    std::string s = serialize(&holder);
    holder.kids.clear();
    return s;
}

bool is_fragment(const Node *n) { return n->type == NodeType::Element && n->tag == "#document-fragment"; }

}  // namespace

// ================= wrappers =================

Value Engine::wrap(Node *n) {
    if (!n) return Value::null();
    if (n->js_id && n->js_id <= wrappers.size() && wrappers[n->js_id - 1]) return Value(wrappers[n->js_id - 1]);
    Obj *proto = n->type == NodeType::Document ? document_proto : node_proto;
    Obj *o = make(Kind::Dom, proto);
    o->node = n;
    wrappers.push_back(o);
    n->js_id = (uint32_t)wrappers.size();
    return Value(o);
}

Node *Engine::node_of(const Value &v) const {
    if (!v.obj() || v.o->kind != Kind::Dom || !v.o->name.empty()) return nullptr;
    return v.o->node;
}

namespace {

Node *need_node(Engine &E, const Value &v) {
    Node *n = E.node_of(v);
    if (!n) E.throw_error("TypeError", "parameter is not of type 'Node'");
    return n;
}

Document &doc_of(Engine &E) {
    if (!E.page.doc) E.throw_error("Error", "no document");
    return *E.page.doc;
}

void check_room(Engine &E) {
    if (doc_of(E).pool.size() >= MAX_NODES) E.throw_error("RangeError", "too many nodes");
}

Value list(Engine &E, const std::vector<Node *> &nodes) {
    std::vector<Value> items;
    for (Node *n : nodes) items.push_back(E.wrap(n));
    Obj *a = E.make_array(items);
    E.define(a, "item", E.get(Value(E.global), "__item"));
    return Value(a);
}

std::vector<Node *> elements_under(Node *root, const std::function<bool(Node *)> &want, size_t max = (size_t)-1) {
    std::vector<Node *> out;
    walk(root, [&](Node *n) {
        if (out.size() >= max) return false;
        if (n != root && n->type == NodeType::Element && want(n)) out.push_back(n);
        return true;
    });
    return out;
}

Node *by_id(Node *root, const std::string &id) {
    Node *found = nullptr;
    walk(root, [&](Node *n) {
        if (found) return false;
        if (n->type == NodeType::Element && n->get("id") == id) {
            found = n;
            return false;
        }
        return true;
    });
    return found;
}

void changed(Engine &E) {
    E.dirty = true;
    E.changes++;
    if (E.page.changed) E.page.changed();
}

// MutationObserver (veu:dom): a record for the observers, delivered after the script as a microtask
void mutated(Engine &E, Node *target, const char *type, const std::string &name = "", Node *added = nullptr, Node *removed = nullptr) {
    if (!E.observing || !target) return;
    Value f = E.get(Value(E.global), "__mo_notify");
    if (!E.callable(f)) return;
    E.call(f, Value(), {Value(type), E.wrap(target), name.empty() ? Value::null() : Value(name), added ? E.wrap(added) : Value::null(),
                        removed ? E.wrap(removed) : Value::null()});
}

// moves kid under parent before ref (nullptr: at the end); fragments give their children
void insert(Engine &E, Node *parent, Node *kid, Node *ref) {
    if (contains(kid, parent)) E.throw_error("HierarchyRequestError", "the new child contains the parent");
    if (parent->type == NodeType::Text || parent->type == NodeType::Comment) E.throw_error("HierarchyRequestError", "text cannot have children");
    Document &d = doc_of(E);
    std::vector<Node *> kids;
    if (is_fragment(kid)) kids = kid->kids;
    else kids.push_back(kid);
    for (Node *k : kids) {
        if (k->parent) d.detach(k);
        if (ref && ref->parent == parent) d.insert_before(parent, k, ref);
        else d.append(parent, k);
    }
    changed(E);
    for (Node *k : kids) mutated(E, parent, "childList", "", k);
}

Node *clone(Document &d, Node *n, bool deep) {
    Node *c = d.make(n->type, n->type == NodeType::Element ? n->tag : n->text);
    c->attrs = n->attrs;
    c->value = n->value;
    c->checked = n->checked;
    if (deep)
        for (Node *k : n->kids) d.append(c, clone(d, k, true));
    return c;
}

// a list of nodes or strings (append, prepend, before, after, replaceWith)
std::vector<Node *> nodes_from(Engine &E, std::vector<Value> &a) {
    std::vector<Node *> out;
    for (auto &v : a) {
        if (Node *n = E.node_of(v)) out.push_back(n);
        else {
            check_room(E);
            out.push_back(doc_of(E).make(NodeType::Text, E.to_string(v)));
        }
    }
    return out;
}

std::vector<Node *> options_of(Node *sel);

std::string option_value(Node *o) { return o->has("value") ? o->get("value") : trim(o->text_content()); }

std::string select_value(Node *sel) {
    if (!sel->value.empty()) {  // the browser keeps the index of the chosen option here
        auto opts = options_of(sel);
        size_t i = (size_t)atol(sel->value.c_str());
        return i < opts.size() ? option_value(opts[i]) : "";
    }
    Node *first = nullptr, *chosen = nullptr;
    walk(sel, [&](Node *n) {
        if (n->is("option")) {
            if (!first) first = n;
            if (n->has("selected") && !chosen) chosen = n;
        }
        return true;
    });
    Node *o = chosen ? chosen : first;
    if (!o) return "";
    return o->has("value") ? o->get("value") : trim(o->text_content());
}

std::vector<Node *> options_of(Node *sel) {
    return elements_under(sel, [](Node *n) { return n->is("option"); });
}

std::string resolved(Engine &E, const std::string &v) { return E.page.resolve ? E.page.resolve(v) : v; }

}  // namespace

// properties of nodes and the helper objects (style, classList, dataset, location) read by Engine::get
bool dom_get(Engine &E, Obj *o, const std::string &key, Value &out) {
    const std::string &what = o->name;
    Node *n = o->node;
    if (what == "location") {
        Url u = parse_url(E.page.url);
        if (key == "href") out = Value(E.page.url);
        else if (key == "protocol") out = Value(u.scheme + ":");
        else if (key == "host") out = Value(u.host + (u.port ? ":" + std::to_string(u.port) : ""));
        else if (key == "hostname") out = Value(u.host);
        else if (key == "port") out = Value(u.port ? std::to_string(u.port) : "");
        else if (key == "pathname") out = Value(u.opaque.empty() ? u.path : u.opaque);
        else if (key == "search") out = Value(u.has_query && !u.query.empty() ? "?" + u.query : "");
        else if (key == "hash") out = Value(u.fragment.empty() ? "" : "#" + u.fragment);
        else if (key == "origin") out = Value(u.http() ? u.origin() : "null");
        else return false;
        return true;
    }
    if (!n) return false;
    if (what == "style") {
        if (key == "cssText") {
            out = Value(n->get("style"));
            return true;
        }
        if (key == "length") {
            out = Value((double)inline_decls(n).size());
            return true;
        }
        if (key.empty() || !isalpha((unsigned char)key[0]) || E.style_proto->props.count(key)) return false;
        // no CSS animations nor transitions in Véu: pages that see them wait for animationend, which never comes
        for (const char *a : {"animation", "Animation", "transition", "Transition"})
            if (key.find(a) != std::string::npos) return false;
        std::string prop = kebab(key);
        out = Value("");
        for (auto &d : inline_decls(n))
            if (d.first == prop) out = Value(d.second);
        return true;
    }
    if (what == "classList") {
        if (key == "length") out = Value((double)split_ws(n->get("class")).size());
        else if (key == "value") out = Value(n->get("class"));
        else {
            size_t idx = 0;
            bool num = !key.empty() && std::all_of(key.begin(), key.end(), [](char c) { return isdigit((unsigned char)c); });
            if (!num) return false;
            idx = (size_t)atol(key.c_str());
            auto c = split_ws(n->get("class"));
            out = idx < c.size() ? Value(c[idx]) : Value();
        }
        return true;
    }
    if (what == "dataset") {
        std::string attr = "data-" + kebab(key);
        if (!n->has(attr)) return false;
        out = Value(n->get(attr));
        return true;
    }
    if (!what.empty()) return false;

    // ----- every node -----
    auto element_list = [&](const std::vector<Node *> &v) { out = list(E, v); };
    if (key == "nodeType") {
        out = Value(n->type == NodeType::Element ? (is_fragment(n) ? 11.0 : 1.0) : n->type == NodeType::Text ? 3.0 : n->type == NodeType::Comment ? 8.0 : 9.0);
        return true;
    }
    if (key == "nodeName" || key == "tagName" || key == "localName") {
        if (n->type == NodeType::Element) {
            std::string t = is_fragment(n) ? "#document-fragment" : n->tag;
            if (key != "localName")
                for (auto &c : t) c = (char)toupper((unsigned char)c);
            out = Value(t);
        } else if (key == "tagName") out = Value();
        else out = Value(n->type == NodeType::Text ? "#text" : n->type == NodeType::Comment ? "#comment" : "#document");
        return true;
    }
    if (n->type == NodeType::Element && (n->is("a") || n->is("area")) &&
        (key == "protocol" || key == "host" || key == "hostname" || key == "port" || key == "pathname" || key == "search" || key == "hash" || key == "origin")) {
        // the parts of the address of a link, as location has them (pages read the origin of an address so)
        Url base = parse_url(E.page.url);
        Url u = parse_url(n->get("href"), &base);
        if (!n->has("href") || !u.valid) out = Value(key == "origin" ? "null" : "");
        else if (key == "protocol") out = Value(u.scheme + ":");
        else if (key == "host") out = Value(u.host + (u.port ? ":" + std::to_string(u.port) : ""));
        else if (key == "hostname") out = Value(u.host);
        else if (key == "port") out = Value(u.port ? std::to_string(u.port) : "");
        else if (key == "pathname") out = Value(u.opaque.empty() ? u.path : u.opaque);
        else if (key == "search") out = Value(u.has_query && !u.query.empty() ? "?" + u.query : "");
        else if (key == "hash") out = Value(u.fragment.empty() ? "" : "#" + u.fragment);
        else out = Value(u.http() ? u.origin() : "null");
        return true;
    }
    if (n->type == NodeType::Element && (n->is("iframe") || n->is("frame")) && (key == "contentWindow" || key == "contentDocument")) {
        // the frame is a page of its own (another site, as in the browsers): only postMessage reaches it
        Value f = E.get(Value(E.global), "__frame_window");
        out = key == "contentWindow" && E.callable(f) ? E.call(f, Value(), {E.wrap(n)}) : Value::null();
        return true;
    }
    if (key == "parentNode" || key == "parentElement") {
        Node *p = n->parent;
        if (key == "parentElement" && p && p->type != NodeType::Element) p = nullptr;
        out = E.wrap(p);
        return true;
    }
    if (key == "childNodes") {
        element_list(n->kids);
        return true;
    }
    if (key == "children") {
        std::vector<Node *> v;
        for (Node *k : n->kids)
            if (k->type == NodeType::Element) v.push_back(k);
        element_list(v);
        return true;
    }
    if (key == "__attributes" && n->type == NodeType::Element) {  // a copy of them (attributes, live, in veu:dom, reads it)
        std::vector<Value> items;
        for (auto &at : n->attrs) {
            Obj *o = E.make();
            for (const char *k : {"name", "nodeName", "localName"}) E.define(o, k, Value(at.first));
            for (const char *k : {"value", "nodeValue", "textContent"}) E.define(o, k, Value(at.second));
            E.define(o, "specified", Value(true));
            items.push_back(Value(o));
        }
        Obj *arr = E.make_array(items);
        Obj *item = E.make_function("item", [arr](Engine &E, Value, std::vector<Value> &a) {
            Value v = E.get(Value(arr), E.to_string(a.empty() ? Value(0) : a[0]));
            return v.undef() ? Value::null() : v;
        }, 1);
        item->x().keep.push_back(Value(arr));
        E.define(arr, "item", Value(item));
        Obj *named = E.make_function("getNamedItem", [arr](Engine &E, Value, std::vector<Value> &a) {
            std::string want = a.empty() ? "" : E.to_string(a[0]);
            for (auto &c : want) c = (char)tolower((unsigned char)c);
            double len = E.to_number(E.get(Value(arr), "length"));
            for (int i = 0; i < (int)len; i++) {
                Value it = E.get(Value(arr), std::to_string(i));
                if (E.to_string(E.get(it, "name")) == want) return it;
            }
            return Value::null();
        }, 1);
        named->x().keep.push_back(Value(arr));
        E.define(arr, "getNamedItem", Value(named));
        out = Value(arr);
        return true;
    }
    if (key == "childElementCount") {
        double c = 0;
        for (Node *k : n->kids) c += k->type == NodeType::Element;
        out = Value(c);
        return true;
    }
    if (key == "firstChild") {
        out = E.wrap(n->kids.empty() ? nullptr : n->kids.front());
        return true;
    }
    if (key == "lastChild") {
        out = E.wrap(n->kids.empty() ? nullptr : n->kids.back());
        return true;
    }
    if (key == "firstElementChild" || key == "lastElementChild") {
        Node *f = nullptr;
        for (Node *k : n->kids)
            if (k->type == NodeType::Element) {
                f = k;
                if (key == "firstElementChild") break;
            }
        out = E.wrap(f);
        return true;
    }
    if (key == "nextSibling" || key == "nextElementSibling") {
        out = E.wrap(next_sibling(n, key == "nextElementSibling"));
        return true;
    }
    if (key == "previousSibling" || key == "previousElementSibling") {
        out = E.wrap(prev_sibling(n, key == "previousElementSibling"));
        return true;
    }
    if (key == "ownerDocument") {
        out = E.page.doc ? E.wrap(E.page.doc->root) : Value::null();
        return true;
    }
    if (key == "isConnected") {
        out = Value(E.page.doc && contains(E.page.doc->root, n));
        return true;
    }
    if (key == "textContent" || key == "innerText" || key == "nodeValue" || key == "data") {
        if (n->type == NodeType::Document && key != "textContent") out = Value::null();
        else if ((key == "nodeValue" || key == "data") && n->type == NodeType::Element) out = Value::null();
        else if (n->type == NodeType::Element || n->type == NodeType::Document) out = Value(n->text_content());
        else out = Value(n->text);
        return true;
    }
    if (n->type == NodeType::Text || n->type == NodeType::Comment) {
        if (key == "length") {
            out = E.get(Value(n->text), "length");
            return true;
        }
        return false;
    }

    // ----- the document -----
    if (n->type == NodeType::Document) {
        Document *d = E.page.doc;
        if (!d) return false;
        // a document of DOMParser or createHTMLDocument (not the page): its own tree
        Node *html = n == d->root ? d->html() : n->first_element();
        auto under_html = [&](const char *t) -> Node * {
            if (n == d->root) return std::string(t) == "body" ? d->body() : d->head();
            if (!html) return nullptr;
            for (Node *k : html->kids)
                if (k->is(t)) return k;
            return nullptr;
        };
        if (key == "documentElement") out = E.wrap(html);
        else if (key == "body") out = E.wrap(under_html("body"));
        else if (key == "head") out = E.wrap(under_html("head"));
        else if (key == "title") out = Value(d->title);
        else if (key == "URL" || key == "documentURI") out = Value(E.page.url);
        else if (key == "location") out = E.get(Value(E.global), "location");
        else if (key == "defaultView") out = Value(E.global);
        else if (key == "readyState") out = Value(E.ready_state);
        else if (key == "currentScript") out = E.current_script ? E.wrap(E.current_script) : Value::null();
        else if (key == "cookie") out = Value(E.page.cookie_get ? E.page.cookie_get() : "");  // none with JavaScript com restrição
        else if (key == "referrer") out = Value("");
        else if (key == "domain") out = Value(parse_url(E.page.url).host);
        else if (key == "characterSet" || key == "charset") out = Value("UTF-8");
        else if (key == "compatMode") out = Value("CSS1Compat");
        else if (key == "contentType") out = Value("text/html");
        else if (key == "visibilityState") out = Value("visible");
        else if (key == "hidden") out = Value(false);
        else if (key == "activeElement") out = E.wrap(d->body());
        else if (key == "scrollingElement") out = E.wrap(d->html());
        else if (key == "forms") element_list(elements_under(d->root, [](Node *x) { return x->is("form"); }));
        else if (key == "images") element_list(elements_under(d->root, [](Node *x) { return x->is("img"); }));
        else if (key == "scripts") element_list(elements_under(d->root, [](Node *x) { return x->is("script"); }));
        else if (key == "links") element_list(elements_under(d->root, [](Node *x) { return (x->is("a") || x->is("area")) && x->has("href"); }));
        else return false;
        return true;
    }

    // ----- elements -----
    const std::string &tag = n->tag;
    if (key == "id" || key == "className" || key == "title" || key == "lang" || key == "dir" || key == "name" || key == "alt" || key == "rel" || key == "target" ||
        key == "placeholder" || key == "htmlFor" || key == "content" || key == "role") {
        std::string attr = key == "className" ? "class" : key == "htmlFor" ? "for" : key;
        out = Value(n->get(attr));
        return true;
    }
    if (key == "type") {
        std::string t = lower(n->get("type"));
        if (t.empty() && tag == "input") t = "text";
        if (t.empty() && tag == "button") t = "submit";
        if (tag == "select") t = n->has("multiple") ? "select-multiple" : "select-one";
        if (tag == "textarea") t = "textarea";
        out = Value(t);
        return true;
    }
    if (key == "href" || key == "src" || key == "action") {
        if (!n->has(key)) out = Value(key == "action" ? E.page.url : "");
        else out = Value(resolved(E, n->get(key)));
        return true;
    }
    if (key == "disabled" || key == "hidden" || key == "required" || key == "readOnly" || key == "multiple" || key == "autofocus" || key == "selected" ||
        key == "defer" || key == "async" || key == "open") {
        std::string attr = key == "readOnly" ? "readonly" : key;
        out = Value(n->has(attr));
        return true;
    }
    if (key == "checked") {
        out = Value(n->checked);
        return true;
    }
    if (key == "value") {
        if (tag == "select") out = Value(select_value(n));
        else if (tag == "option") out = Value(n->has("value") ? n->get("value") : trim(n->text_content()));
        else if (tag == "input" || tag == "textarea")  // restricted: what is typed in a password stays with the person
            out = Value(E.page.restricted && tag == "input" && lower(n->get("type")) == "password" ? std::string() : n->value);
        else if (tag == "button" || tag == "li" || tag == "data" || tag == "meter" || tag == "progress" || tag == "param") out = Value(n->get("value"));
        else return false;
        return true;
    }
    if (key == "defaultValue") {
        out = Value(tag == "textarea" ? n->text_content() : n->get("value"));
        return true;
    }
    if (key == "text" && (tag == "option" || tag == "a" || tag == "script" || tag == "title")) {
        out = Value(n->text_content());
        return true;
    }
    if (tag == "select" && (key == "selectedIndex" || key == "options" || key == "length")) {
        auto opts = options_of(n);
        if (key == "options") element_list(opts);
        else if (key == "length") out = Value((double)opts.size());
        else {
            double idx = opts.empty() ? -1 : 0;
            if (!n->value.empty()) idx = (double)atol(n->value.c_str());
            else
            for (size_t i = 0; i < opts.size(); i++)
                if (opts[i]->has("selected")) {
                    idx = (double)i;
                    break;
                }
            out = Value(idx);
        }
        return true;
    }
    if (tag == "form" && (key == "elements" || key == "length")) {
        auto els = elements_under(n, [](Node *x) { return x->is("input") || x->is("select") || x->is("textarea") || x->is("button"); });
        if (key == "length") out = Value((double)els.size());
        else element_list(els);
        return true;
    }
    if (key == "form") {
        Node *f = n->parent;
        while (f && !f->is("form")) f = f->parent;
        out = E.wrap(f);
        return true;
    }
    if (key == "innerHTML") {
        out = Value(serialize(n));
        return true;
    }
    if (key == "outerHTML") {
        out = Value(outer_html(n));
        return true;
    }
    if (key == "style" || key == "classList" || key == "dataset") {
        // one helper object per element, kept in a hidden property
        std::string hidden = "__" + key;
        Value w = E.wrap(n);
        auto it = w.o->props.find(hidden);
        if (it != w.o->props.end()) {
            out = it->second;
            return true;
        }
        Obj *h = E.make(Kind::Dom, key == "style" ? E.style_proto : key == "classList" ? E.tokens_proto : E.dataset_proto);
        h->node = n;
        h->name = key;
        w.o->props[hidden] = Value(h);
        out = Value(h);
        return true;
    }
    if (key == "width" || key == "height") {
        if (!n->has(key)) return false;
        out = Value((double)atof(n->get(key).c_str()));
        return true;
    }
    // without a script view of the layout, sizes read as zero
    static const char *zero[] = {"offsetWidth", "offsetHeight", "offsetTop", "offsetLeft", "clientWidth", "clientHeight", "clientTop", "clientLeft",
                                 "scrollWidth", "scrollHeight", "scrollTop", "scrollLeft", "naturalWidth", "naturalHeight", "tabIndex"};
    for (auto z : zero)
        if (key == z) {
            out = Value(key == "tabIndex" ? (tag == "a" || tag == "input" || tag == "button" || tag == "select" || tag == "textarea" ? 0.0 : -1.0) : 0.0);
            return true;
        }
    if (key == "offsetParent") {
        out = E.page.doc ? E.wrap(E.page.doc->body()) : Value::null();
        return true;
    }
    if (key == "complete" && tag == "img") {
        out = Value(true);
        return true;
    }
    return false;
}

bool dom_set(Engine &E, Obj *o, const std::string &key, const Value &v) {
    const std::string &what = o->name;
    Node *n = o->node;
    if (what == "location") {
        if (key == "href" || key == "hash" || key == "search" || key == "pathname") {
            std::string to = E.to_string(v);
            if (key == "hash") to = (to.empty() || to[0] == '#') ? to : "#" + to;
            if (key == "search") to = (to.empty() || to[0] == '?') ? to : "?" + to;
            Url cur = parse_url(E.page.url), nu = parse_url(to, &cur);
            std::string abs = nu.valid ? nu.str() : resolved(E, to);
            if (cur.valid && nu.valid && nu.str(false) == cur.str(false) && (key == "hash" || abs.find('#') != std::string::npos)) {
                // only the fragment: the same page, no loading; "hashchange" after the script (can.route, routers)
                std::string old = E.page.url;
                E.page.url = nu.str();
                Value f = E.get(Value(E.global), "__hashchange");
                if (old != E.page.url && E.callable(f)) E.call(f, Value(), {Value(old), Value(E.page.url)});
                return true;
            }
            if (E.page.navigate) E.page.navigate(abs);
            return true;
        }
        return false;
    }
    if (!n) return false;
    if (what == "style") {
        if (key == "cssText") {
            n->set("style", E.to_string(v));
            changed(E);
            mutated(E, n, "attributes", "style");
            return true;
        }
        if (key.empty() || !isalpha((unsigned char)key[0])) return false;
        std::string prop = kebab(key), val = v.nullish() ? "" : E.to_string(v);
        auto decls = inline_decls(n);
        bool found = false;
        for (auto &d : decls)
            if (d.first == prop) {
                d.second = val;
                found = true;
            }
        if (!found) decls.push_back({prop, val});
        write_decls(n, decls);
        changed(E);
        mutated(E, n, "attributes", "style");
        return true;
    }
    if (what == "classList") {
        if (key == "value") {
            n->set("class", E.to_string(v));
            changed(E);
            mutated(E, n, "attributes", "class");
            return true;
        }
        return false;
    }
    if (what == "dataset") {
        n->set("data-" + kebab(key), E.to_string(v));
        changed(E);
        mutated(E, n, "attributes", "data-" + kebab(key));
        return true;
    }
    if (!what.empty()) return false;

    if (key == "textContent" || key == "innerText" || key == "nodeValue" || key == "data") {
        std::string s = v.nullish() ? "" : E.to_string(v);
        E.account(s.size());
        if (n->type == NodeType::Text || n->type == NodeType::Comment) n->text = s;
        else if (n->type == NodeType::Element && key != "nodeValue" && key != "data") {
            Document &d = doc_of(E);
            while (!n->kids.empty()) d.detach(n->kids.back());
            if (!s.empty()) {
                check_room(E);
                d.append(n, d.make(NodeType::Text, s));
            }
        } else return true;
        changed(E);
        mutated(E, n, n->type == NodeType::Element ? "childList" : "characterData");
        return true;
    }
    if (n->type != NodeType::Element) {
        if (n->type == NodeType::Document && key == "title" && E.page.doc) {
            E.page.doc->title = E.to_string(v);
            changed(E);
            return true;
        }
        if (n->type == NodeType::Document && key == "cookie") {  // dropped with JavaScript com restrição
            if (E.page.cookie_set) E.page.cookie_set(E.to_string(v));
            return true;
        }
        return false;
    }
    const std::string &tag = n->tag;
    if (key == "id" || key == "className" || key == "title" || key == "lang" || key == "dir" || key == "name" || key == "alt" || key == "rel" || key == "target" ||
        key == "placeholder" || key == "htmlFor" || key == "href" || key == "src" || key == "action" || key == "type" || key == "role") {
        std::string attr = key == "className" ? "class" : key == "htmlFor" ? "for" : key;
        n->set(attr, E.to_string(v));
        changed(E);
        mutated(E, n, "attributes", attr);
        return true;
    }
    if (key == "disabled" || key == "hidden" || key == "required" || key == "readOnly" || key == "multiple" || key == "selected" || key == "open") {
        std::string attr = key == "readOnly" ? "readonly" : key;
        if (E.truthy(v)) n->set(attr, "");
        else n->remove_attr(attr);
        if (key == "selected" && E.truthy(v) && n->parent) {
            Node *sel = n->parent;
            while (sel && !sel->is("select")) sel = sel->parent;
            if (sel && !sel->has("multiple")) {
                auto opts = options_of(sel);
                for (size_t i = 0; i < opts.size(); i++) {
                    if (opts[i] != n) opts[i]->remove_attr("selected");
                    else sel->value = std::to_string(i);
                }
            }
        }
        changed(E);
        return true;
    }
    if (key == "checked") {
        n->checked = E.truthy(v);
        if (n->checked && lower(n->get("type")) == "radio" && !n->get("name").empty() && E.page.doc) {
            std::string name = n->get("name");
            walk(E.page.doc->root, [&](Node *x) {
                if (x != n && x->is("input") && lower(x->get("type")) == "radio" && x->get("name") == name) x->checked = false;
                return true;
            });
        }
        changed(E);
        return true;
    }
    if (key == "value") {
        std::string s = E.to_string(v);
        if (tag == "select") {
            auto opts = options_of(n);
            n->value.clear();
            for (size_t i = 0; i < opts.size(); i++) {
                if (option_value(opts[i]) == s && n->value.empty()) {
                    opts[i]->set("selected", "");
                    n->value = std::to_string(i);
                } else opts[i]->remove_attr("selected");
            }
        } else if (tag == "input" || tag == "textarea") {
            n->value = s;
            // buttons and hidden fields: the value is the attribute (the label of a button, as Microsoft sets it)
            std::string t = tag == "input" ? lower(n->get("type")) : "";
            if (t == "submit" || t == "button" || t == "reset" || t == "hidden") n->set("value", s);
        } else n->set("value", s);
        changed(E);
        return true;
    }
    if (key == "selectedIndex" && tag == "select") {
        auto opts = options_of(n);
        long idx = to_long(E.to_number(v));
        for (long i = 0; i < (long)opts.size(); i++) {
            if (i == idx) opts[(size_t)i]->set("selected", "");
            else opts[(size_t)i]->remove_attr("selected");
        }
        n->value = idx >= 0 && idx < (long)opts.size() ? std::to_string(idx) : "";
        changed(E);
        return true;
    }
    if (key == "innerHTML" || key == "outerHTML") {
        Document &d = doc_of(E);
        std::string html = v.nullish() ? "" : E.to_string(v);
        E.account(html.size() * 4);
        E.step((long)html.size() / 8);
        if (key == "innerHTML") {
            while (!n->kids.empty()) d.detach(n->kids.back());
            parse_fragment(d, n, html);
        } else if (n->parent) {
            Node *holder = d.make(NodeType::Element, "div");
            parse_fragment(d, holder, html);
            Node *parent = n->parent;
            std::vector<Node *> kids = holder->kids;
            for (Node *k : kids) {
                d.detach(k);
                d.insert_before(parent, k, n);
            }
            d.detach(n);
        }
        changed(E);
        mutated(E, key == "innerHTML" ? n : n->parent, "childList");
        return true;
    }
    if (key == "width" || key == "height") {
        n->set(key, E.to_string(v));
        changed(E);
        mutated(E, n, "attributes", key);
        return true;
    }
    if (key == "style") {
        n->set("style", E.to_string(v));
        changed(E);
        mutated(E, n, "attributes", "style");
        return true;
    }
    return false;
}

// ================= events =================

namespace {

Value make_event(Engine &E, const std::string &type, bool bubbles, Node *target) {
    Obj *ev = E.make(Kind::Plain, E.event_proto);
    E.define(ev, "type", Value(type));
    E.define(ev, "bubbles", Value(bubbles));
    E.define(ev, "cancelable", Value(true));
    E.define(ev, "defaultPrevented", Value(false));
    E.define(ev, "target", target ? E.wrap(target) : Value(E.global));
    E.define(ev, "currentTarget", Value::null());
    E.define(ev, "timeStamp", Value(std::floor((double)E.now() / 100) * 100));
    E.define(ev, "isTrusted", Value(true));
    E.define(ev, "__stop", Value(false));
    return Value(ev);
}

void fire_on(Engine &E, Node *at, const Value &ev, const std::string &type) {
    E.set(ev, "currentTarget", at ? E.wrap(at) : Value(E.global));
    // inline handler: onclick="..." or el.onclick = function
    Value holder = at ? E.wrap(at) : Value(E.global);
    std::string prop = "on" + type;
    Value h;
    auto it = holder.o->props.find(prop);
    if (it != holder.o->props.end()) h = it->second;
    else if (at && at->type == NodeType::Element && at->has(prop)) {
        h = E.compile_handler(at->get(prop));
        holder.o->props[prop] = h;
        holder.o->order.push_back(prop);
    }
    if (E.callable(h)) {
        Value r = E.call(h, holder, {ev});
        if (r.t == Value::Bool && !r.b) E.set(ev, "defaultPrevented", Value(true));
    }
    std::vector<Engine::Listener> copy = at ? E.listeners[at] : E.window_listeners;
    for (auto &l : copy) {
        if (l.type != type) continue;
        if (l.once) {
            auto &live = at ? E.listeners[at] : E.window_listeners;
            for (size_t i = 0; i < live.size(); i++)
                if (live[i].type == type && E.strict_equal(live[i].fn, l.fn)) {
                    live.erase(live.begin() + (long)i);
                    break;
                }
        }
        if (E.callable(l.fn)) E.call(l.fn, holder, {ev});
        else if (l.fn.obj()) {
            Value handle = E.get(l.fn, "handleEvent");
            if (E.callable(handle)) E.call(handle, l.fn, {ev});
        }
    }
}

bool propagate(Engine &E, Node *target, const Value &ev, const std::string &type, bool bubbles) {
    std::vector<Node *> path;
    for (Node *x = target; x; x = x->parent) path.push_back(x);
    for (size_t i = 0; i < path.size(); i++) {
        if (i > 0 && !bubbles) break;
        fire_on(E, path[i], ev, type);
        if (E.truthy(E.get(ev, "__stop"))) return !E.truthy(E.get(ev, "defaultPrevented"));
    }
    if (bubbles || !target) fire_on(E, nullptr, ev, type);
    return !E.truthy(E.get(ev, "defaultPrevented"));
}

}  // namespace

void Engine::node_parsed(Node *n) {
    if (!observing || !n || !n->parent) return;
    StackBase sb(*this);
    try {
        mutated(*this, n->parent, "childList", "", n);
    } catch (Thrown &) {
    } catch (Abort &) {
    }
}

void Engine::deliver_message(const std::string &json, const std::string &origin, int from, Node *frame) {
    StackBase sb(*this);
    if (sb.mine) reset_counters();  // a turn of its own: not the steps left of the last script
    Value f = get(Value(global), "__receive");
    if (!callable(f)) return;
    try {
        call(f, Value(), {Value(json), Value(origin), Value(from), frame ? wrap(frame) : Value::null(), Value(sb.mine && from != 0)});
    } catch (Thrown &) {
    } catch (Abort &a) {
        last_error = "message: stopped (" + a.why + ")";
        if (page.log) page.log(last_error);
    }
}

bool Engine::dispatch(Node *target, const std::string &type, bool bubbles) {
    StackBase sb(*this);
    if (sb.mine && memory > limits.memory / 4) collect();  // nothing of a script is running here: a safe point
    reset_counters();
    bool ok = true;
    try {
        Value ev = make_event(*this, type, bubbles, target);
        ok = propagate(*this, target, ev, type, bubbles);
    } catch (Thrown &t) {
        std::string msg;
        try {
            msg = t.v.obj() && t.v.o->kind == Kind::Error ? t.v.o->name + ": " + to_string(get(t.v, "message")) : "Uncaught " + to_string(t.v);
        } catch (...) {
            msg = "Uncaught exception";
        }
        last_error = type + ": " + msg;
        if (page.log) page.log(last_error);
    } catch (Abort &a) {
        last_error = type + ": stopped (" + a.why + ")";
        if (page.log) page.log(last_error);
    }
    return ok;
}

long Engine::run_timers(long now_ms) {
    StackBase sb(*this);
    if (sb.mine && memory > limits.memory / 4) collect();  // nothing of a script is running here: a safe point
    reset_counters();
    // runs what is due; timers added while running (promises) run in this turn too, up to a limit. Each one has
    // the steps of a script (React renders a page through thousands of promise callbacks), this turn 4 times that
    long spent = 0;
    for (int rounds = 0; rounds < 10000; rounds++) {
        spent += steps;
        reset_counters();
        if (spent > limits.steps * 4) break;  // the rest at the next turn
        size_t best = timers.size();
        for (size_t i = 0; i < timers.size(); i++)
            if (timers[i].at <= now_ms && (best == timers.size() || timers[i].at < timers[best].at || (timers[i].at == timers[best].at && timers[i].id < timers[best].id)))
                best = i;
        if (best == timers.size()) break;
        Timer t = timers[best];
        if (t.every > 0) timers[best].at = now_ms + std::max(t.every, 10L);
        else timers.erase(timers.begin() + (long)best);
        try {
            if (callable(t.fn)) call(t.fn, Value(global), t.args);
        } catch (Thrown &th) {
            std::string msg;
            try {
                msg = th.v.obj() && th.v.o->kind == Kind::Error ? th.v.o->name + ": " + to_string(get(th.v, "message")) : "Uncaught " + to_string(th.v);
            } catch (...) {
                msg = "Uncaught exception";
            }
            last_error = "timer: " + msg;
            if (page.log) page.log(last_error);
        } catch (Abort &a) {
            last_error = "timer: stopped (" + a.why + ")";
            if (page.log) page.log(last_error);
            // a runaway interval would stop the page every time: drop it
            for (size_t i = 0; i < timers.size(); i++)
                if (timers[i].id == t.id) {
                    timers.erase(timers.begin() + (long)i);
                    break;
                }
            reset_counters();
        }
    }
    long next = -1;
    for (auto &t : timers) {
        long d = std::max(0L, t.at - now_ms);
        if (next < 0 || d < next) next = d;
    }
    return next;
}

// ================= setup =================

void Engine::setup_dom() {
    auto fn = [&](Obj *target, const std::string &name, int len, Native f) {
        Obj *o = make_function(name, std::move(f), len);
        define(target, name, Value(o));
        return o;
    };
    auto klass = [&](const std::string &name, Obj *proto) {
        Obj *c = make_function(name, [name](Engine &E, Value, std::vector<Value> &) -> Value { E.throw_error("TypeError", "Illegal constructor"); }, 0);
        define(c, "prototype", Value(proto));
        define(proto, "constructor", Value(c));
        define(global, name, Value(c));
        return c;
    };

    node_proto = make();
    document_proto = make(Kind::Plain, node_proto);
    style_proto = make();
    tokens_proto = make();
    dataset_proto = make();
    location_proto = make();
    event_proto = make();

    Obj *NodeC = klass("Node", node_proto);
    // the element classes: one prototype for all nodes (what a page adds to Element.prototype reaches every element),
    // and instanceof asks the node itself (Symbol.hasInstance): an <input> is an HTMLInputElement, not an HTMLDivElement
    static const std::vector<std::pair<const char *, const char *>> element_classes = {
        {"EventTarget", "*node"}, {"Element", "*element"}, {"HTMLElement", "*html"}, {"Text", "*text"}, {"CharacterData", "*chars"},
        {"Comment", "*comment"}, {"DocumentFragment", "*fragment"}, {"ShadowRoot", "*none"}, {"SVGElement", "*svg"},
        {"HTMLCollection", "*list"}, {"NodeList", "*list"}, {"Attr", "*none"}, {"CDATASection", "*none"}, {"DocumentType", "*none"},
        {"HTMLDivElement", "div"}, {"HTMLInputElement", "input"}, {"HTMLAnchorElement", "a"}, {"HTMLFormElement", "form"},
        {"HTMLImageElement", "img"}, {"HTMLButtonElement", "button"}, {"HTMLSelectElement", "select"}, {"HTMLTextAreaElement", "textarea"},
        {"HTMLScriptElement", "script"}, {"HTMLIFrameElement", "iframe"}, {"HTMLSpanElement", "span"}, {"HTMLParagraphElement", "p"},
        {"HTMLLabelElement", "label"}, {"HTMLOptionElement", "option"}, {"HTMLLinkElement", "link"}, {"HTMLStyleElement", "style"},
        {"HTMLMetaElement", "meta"}, {"HTMLHeadElement", "head"}, {"HTMLBodyElement", "body"}, {"HTMLHtmlElement", "html"},
        {"HTMLTableElement", "table"}, {"HTMLTableRowElement", "tr"}, {"HTMLTableCellElement", "td th"}, {"HTMLTableSectionElement", "thead tbody tfoot"},
        {"HTMLUListElement", "ul"}, {"HTMLOListElement", "ol"}, {"HTMLLIElement", "li"}, {"HTMLHeadingElement", "h1 h2 h3 h4 h5 h6"},
        {"HTMLVideoElement", "video"}, {"HTMLAudioElement", "audio"}, {"HTMLMediaElement", "video audio"}, {"HTMLCanvasElement", "canvas"},
        {"HTMLTemplateElement", "template"}, {"HTMLSlotElement", "slot"}, {"HTMLSourceElement", "source"}, {"HTMLPictureElement", "picture"},
        {"HTMLEmbedElement", "embed"}, {"HTMLObjectElement", "object"}, {"HTMLTitleElement", "title"}, {"HTMLBaseElement", "base"},
        {"HTMLBRElement", "br"}, {"HTMLHRElement", "hr"}, {"HTMLPreElement", "pre"}, {"HTMLQuoteElement", "blockquote q"},
        {"HTMLDialogElement", "dialog"}, {"HTMLDetailsElement", "details"}, {"HTMLFieldSetElement", "fieldset"}, {"HTMLLegendElement", "legend"},
        {"HTMLOutputElement", "output"}, {"HTMLProgressElement", "progress"}, {"HTMLMeterElement", "meter"}, {"HTMLDataListElement", "datalist"},
        {"HTMLOptGroupElement", "optgroup"}, {"HTMLAreaElement", "area"}, {"HTMLMapElement", "map"}, {"HTMLTrackElement", "track"},
        {"HTMLUnknownElement", "*none"}, {"SVGSVGElement", "svg"}, {"SVGPathElement", "path"}, {"SVGGElement", "g"},
        {"SVGGraphicsElement", "*svg"}, {"SVGUseElement", "use"}};
    static const std::set<std::string> svg_tags = {"svg", "path", "g", "circle", "rect", "use", "defs", "line", "polygon", "polyline", "ellipse",
                                                   "text", "tspan", "symbol", "clippath", "mask", "lineargradient", "radialgradient", "stop",
                                                   "pattern", "image", "foreignobject", "filter", "title", "desc", "marker"};
    for (auto &c : element_classes) {
        std::string what = c.second;
        Obj *k = make_function(c.first, [](Engine &E, Value, std::vector<Value> &) -> Value { E.throw_error("TypeError", "Illegal constructor"); }, 0);
        define(k, "prototype", Value(node_proto));
        define(k, SYM_MARK "hasInstance", Value(make_function("[Symbol.hasInstance]", [what](Engine &E, Value, std::vector<Value> &a) -> Value {
            if (a.empty() || !a[0].obj()) return Value(false);
            Obj *o = a[0].o;
            if (what == "*list") return Value(o->kind == Kind::Array && o->props.count("item"));
            Node *n = E.node_of(a[0]);
            if (!n) return Value(false);
            bool el = n->type == NodeType::Element, frag = el && n->tag == "#document-fragment";
            bool svg = el && !frag && svg_tags.count(n->tag) && (n->tag != "title" || (n->parent && n->parent->tag != "head"));
            if (what == "*node") return Value(true);
            if (what == "*none") return Value(false);
            if (what == "*element") return Value(el && !frag);
            if (what == "*html") return Value(el && !frag && !svg);
            if (what == "*svg") return Value(svg);
            if (what == "*text") return Value(n->type == NodeType::Text);
            if (what == "*comment") return Value(n->type == NodeType::Comment);
            if (what == "*chars") return Value(n->type == NodeType::Text || n->type == NodeType::Comment);
            if (what == "*fragment") return Value(frag);
            if (!el || frag) return Value(false);
            for (size_t i = 0; i <= what.size();) {
                size_t sp = what.find(' ', i);
                if (sp == std::string::npos) sp = what.size();
                if (what.compare(i, sp - i, n->tag) == 0 && sp - i == n->tag.size()) return Value(!svg || what == "svg" || what == "path" || what == "g" || what == "use");
                i = sp + 1;
            }
            return Value(false);
        }, 1)));
        define(global, c.first, Value(k));
    }
    klass("Document", document_proto);
    define(global, "HTMLDocument", get(Value(global), "Document"));
    klass("CSSStyleDeclaration", style_proto);
    klass("DOMTokenList", tokens_proto);
    klass("DOMStringMap", dataset_proto);
    klass("Location", location_proto);
    define(NodeC, "ELEMENT_NODE", Value(1));
    define(NodeC, "TEXT_NODE", Value(3));
    define(NodeC, "COMMENT_NODE", Value(8));
    define(NodeC, "DOCUMENT_NODE", Value(9));
    define(NodeC, "DOCUMENT_FRAGMENT_NODE", Value(11));
    fn(global, "__item", 1, [](Engine &E, Value s, std::vector<Value> &a) -> Value {
        Value v = E.get(s, E.to_string(Value(std::floor(E.to_number(arg(a, 0))))));
        return v.undef() ? Value::null() : v;
    });

    // ----- node methods -----
    fn(node_proto, "getAttribute", 1, [](Engine &E, Value s, std::vector<Value> &a) -> Value {
        Node *n = need_node(E, s);
        const std::string *v = n->attr(lower(E.to_string(arg(a, 0))));
        return v ? Value(*v) : Value::null();
    });
    fn(node_proto, "setAttribute", 2, [](Engine &E, Value s, std::vector<Value> &a) -> Value {
        Node *n = need_node(E, s);
        std::string name = lower(E.to_string(arg(a, 0))), v = E.to_string(arg(a, 1));
        if (name.empty() || name.find_first_of(" \t\n\"'<>/=") != std::string::npos) E.throw_error("InvalidCharacterError", "invalid attribute name");
        n->set(name, v);
        if (name.compare(0, 2, "on") == 0) {
            Value w = E.wrap(n);
            E.remove(w.o, name);  // compiled again on the next event
        }
        if (name == "value" && n->is("input")) n->value = v;
        if (name == "checked") n->checked = true;
        changed(E);
        mutated(E, n, "attributes", name);
        return Value();
    });
    fn(node_proto, "removeAttribute", 1, [](Engine &E, Value s, std::vector<Value> &a) -> Value {
        Node *n = need_node(E, s);
        n->remove_attr(lower(E.to_string(arg(a, 0))));
        changed(E);
        mutated(E, n, "attributes", lower(E.to_string(arg(a, 0))));
        return Value();
    });
    fn(node_proto, "hasAttribute", 1, [](Engine &E, Value s, std::vector<Value> &a) -> Value { return Value(need_node(E, s)->has(lower(E.to_string(arg(a, 0))))); });
    fn(node_proto, "toggleAttribute", 1, [](Engine &E, Value s, std::vector<Value> &a) -> Value {
        Node *n = need_node(E, s);
        std::string name = lower(E.to_string(arg(a, 0)));
        bool on = a.size() > 1 ? E.truthy(a[1]) : !n->has(name);
        if (on) n->set(name, n->get(name));
        else n->remove_attr(name);
        changed(E);
        mutated(E, n, "attributes", name);
        return Value(on);
    });
    fn(node_proto, "getAttributeNames", 0, [](Engine &E, Value s, std::vector<Value> &) -> Value {
        std::vector<Value> r;
        for (auto &at : need_node(E, s)->attrs) r.push_back(Value(at.first));
        return Value(E.make_array(r));
    });
    fn(node_proto, "hasAttributes", 0, [](Engine &E, Value s, std::vector<Value> &) -> Value { return Value(!need_node(E, s)->attrs.empty()); });
    fn(node_proto, "appendChild", 1, [](Engine &E, Value s, std::vector<Value> &a) -> Value {
        insert(E, need_node(E, s), need_node(E, arg(a, 0)), nullptr);
        return arg(a, 0);
    });
    fn(node_proto, "insertBefore", 2, [](Engine &E, Value s, std::vector<Value> &a) -> Value {
        Node *ref = E.node_of(arg(a, 1));
        Node *p = need_node(E, s);
        if (ref && ref->parent != p) E.throw_error("NotFoundError", "the reference node is not a child of this node");
        insert(E, p, need_node(E, arg(a, 0)), ref);
        return arg(a, 0);
    });
    fn(node_proto, "removeChild", 1, [](Engine &E, Value s, std::vector<Value> &a) -> Value {
        Node *p = need_node(E, s), *k = need_node(E, arg(a, 0));
        if (k->parent != p) E.throw_error("NotFoundError", "the node to be removed is not a child of this node");
        doc_of(E).detach(k);
        changed(E);
        mutated(E, p, "childList", "", nullptr, k);
        return arg(a, 0);
    });
    fn(node_proto, "replaceChild", 2, [](Engine &E, Value s, std::vector<Value> &a) -> Value {
        Node *p = need_node(E, s), *nw = need_node(E, arg(a, 0)), *old = need_node(E, arg(a, 1));
        if (old->parent != p) E.throw_error("NotFoundError", "the node to be replaced is not a child of this node");
        if (nw == old) return arg(a, 1);
        insert(E, p, nw, old);
        doc_of(E).detach(old);
        return arg(a, 1);
    });
    fn(node_proto, "remove", 0, [](Engine &E, Value s, std::vector<Value> &) -> Value {
        Node *n = need_node(E, s);
        if (n->parent) {
            Node *was = n->parent;
            doc_of(E).detach(n);
            changed(E);
            mutated(E, was, "childList", "", nullptr, n);
        }
        return Value();
    });
    fn(node_proto, "append", 1, [](Engine &E, Value s, std::vector<Value> &a) -> Value {
        Node *p = need_node(E, s);
        for (Node *k : nodes_from(E, a)) insert(E, p, k, nullptr);
        return Value();
    });
    fn(node_proto, "prepend", 1, [](Engine &E, Value s, std::vector<Value> &a) -> Value {
        Node *p = need_node(E, s);
        Node *first = p->kids.empty() ? nullptr : p->kids.front();
        for (Node *k : nodes_from(E, a)) insert(E, p, k, first);
        return Value();
    });
    fn(node_proto, "before", 1, [](Engine &E, Value s, std::vector<Value> &a) -> Value {
        Node *n = need_node(E, s);
        if (!n->parent) return Value();
        for (Node *k : nodes_from(E, a)) insert(E, n->parent, k, n);
        return Value();
    });
    fn(node_proto, "after", 1, [](Engine &E, Value s, std::vector<Value> &a) -> Value {
        Node *n = need_node(E, s);
        if (!n->parent) return Value();
        Node *next = next_sibling(n, false);
        for (Node *k : nodes_from(E, a)) insert(E, n->parent, k, next);
        return Value();
    });
    fn(node_proto, "replaceWith", 1, [](Engine &E, Value s, std::vector<Value> &a) -> Value {
        Node *n = need_node(E, s);
        if (!n->parent) return Value();
        Node *parent = n->parent;
        for (Node *k : nodes_from(E, a))
            if (k != n) insert(E, parent, k, n);
        if (n->parent) doc_of(E).detach(n);
        changed(E);
        return Value();
    });
    fn(node_proto, "replaceChildren", 0, [](Engine &E, Value s, std::vector<Value> &a) -> Value {
        Node *p = need_node(E, s);
        Document &d = doc_of(E);
        auto add = nodes_from(E, a);
        while (!p->kids.empty()) d.detach(p->kids.back());
        for (Node *k : add) insert(E, p, k, nullptr);
        changed(E);
        return Value();
    });
    fn(node_proto, "insertAdjacentHTML", 2, [](Engine &E, Value s, std::vector<Value> &a) -> Value {
        Node *n = need_node(E, s);
        Document &d = doc_of(E);
        std::string where = lower(E.to_string(arg(a, 0))), html = E.to_string(arg(a, 1));
        E.account(html.size() * 4);
        Node *holder = d.make(NodeType::Element, "div");
        parse_fragment(d, holder, html);
        std::vector<Node *> kids = holder->kids;
        for (Node *k : kids) d.detach(k);
        Node *parent = where == "beforebegin" || where == "afterend" ? n->parent : n;
        if (!parent) return Value();
        Node *ref = where == "beforebegin" ? n : where == "afterend" ? next_sibling(n, false) : where == "afterbegin" ? (n->kids.empty() ? nullptr : n->kids.front()) : nullptr;
        for (Node *k : kids) insert(E, parent, k, ref);
        return Value();
    });
    define(node_proto, "insertAdjacentElement", Value(make_function("insertAdjacentElement", [](Engine &E, Value s, std::vector<Value> &a) -> Value {
        Node *n = need_node(E, s), *k = need_node(E, arg(a, 1));
        std::string where = lower(E.to_string(arg(a, 0)));
        Node *parent = where == "beforebegin" || where == "afterend" ? n->parent : n;
        if (!parent) return Value::null();
        Node *ref = where == "beforebegin" ? n : where == "afterend" ? next_sibling(n, false) : where == "afterbegin" ? (n->kids.empty() ? nullptr : n->kids.front()) : nullptr;
        insert(E, parent, k, ref);
        return arg(a, 1);
    }, 2)));
    fn(node_proto, "cloneNode", 1, [](Engine &E, Value s, std::vector<Value> &a) -> Value {
        Node *n = need_node(E, s);
        check_room(E);
        return E.wrap(clone(doc_of(E), n, E.truthy(arg(a, 0))));
    });
    fn(node_proto, "contains", 1, [](Engine &E, Value s, std::vector<Value> &a) -> Value {
        Node *k = E.node_of(arg(a, 0));
        return Value(k && contains(need_node(E, s), k));
    });
    fn(node_proto, "hasChildNodes", 0, [](Engine &E, Value s, std::vector<Value> &) -> Value { return Value(!need_node(E, s)->kids.empty()); });
    fn(node_proto, "isSameNode", 1, [](Engine &E, Value s, std::vector<Value> &a) -> Value { return Value(E.node_of(arg(a, 0)) == need_node(E, s)); });
    fn(node_proto, "isEqualNode", 1, [](Engine &E, Value s, std::vector<Value> &a) -> Value {
        Node *x = E.node_of(arg(a, 0));
        return Value(x && outer_html(x) == outer_html(need_node(E, s)));
    });
    fn(node_proto, "normalize", 0, [](Engine &, Value, std::vector<Value> &) -> Value { return Value(); });
    fn(node_proto, "querySelector", 1, [](Engine &E, Value s, std::vector<Value> &a) -> Value {
        Node *n = need_node(E, s);
        SelectorList l = compile(E, E.to_string(arg(a, 0)));
        auto r = elements_under(n, [&](Node *x) { E.step(); return l.match(x); }, 1);
        return r.empty() ? Value::null() : E.wrap(r[0]);
    });
    fn(node_proto, "querySelectorAll", 1, [](Engine &E, Value s, std::vector<Value> &a) -> Value {
        Node *n = need_node(E, s);
        SelectorList l = compile(E, E.to_string(arg(a, 0)));
        return list(E, elements_under(n, [&](Node *x) { E.step(); return l.match(x); }));
    });
    fn(node_proto, "matches", 1, [](Engine &E, Value s, std::vector<Value> &a) -> Value {
        Node *n = need_node(E, s);
        return Value(n->type == NodeType::Element && compile(E, E.to_string(arg(a, 0))).match(n));
    });
    define(node_proto, "webkitMatchesSelector", get(Value(node_proto), "matches"));
    fn(node_proto, "closest", 1, [](Engine &E, Value s, std::vector<Value> &a) -> Value {
        SelectorList l = compile(E, E.to_string(arg(a, 0)));
        for (Node *x = need_node(E, s); x; x = x->parent)
            if (x->type == NodeType::Element && l.match(x)) return E.wrap(x);
        return Value::null();
    });
    fn(node_proto, "getElementsByTagName", 1, [](Engine &E, Value s, std::vector<Value> &a) -> Value {
        std::string t = lower(E.to_string(arg(a, 0)));
        return list(E, elements_under(need_node(E, s), [&](Node *x) { return t == "*" || x->tag == t; }));
    });
    fn(node_proto, "getElementsByClassName", 1, [](Engine &E, Value s, std::vector<Value> &a) -> Value {
        auto want = split_ws(E.to_string(arg(a, 0)));
        return list(E, elements_under(need_node(E, s), [&](Node *x) {
            for (auto &c : want)
                if (!x->has_class(c)) return false;
            return !want.empty();
        }));
    });
    fn(node_proto, "addEventListener", 2, [](Engine &E, Value s, std::vector<Value> &a) -> Value {
        Node *n = need_node(E, s);
        Engine::Listener l;
        l.type = E.to_string(arg(a, 0));
        l.fn = arg(a, 1);
        if (!l.fn.obj()) return Value();
        if (a.size() > 2 && a[2].obj()) l.once = E.truthy(E.get(a[2], "once"));
        auto &v = E.listeners[n];
        for (auto &x : v)
            if (x.type == l.type && E.strict_equal(x.fn, l.fn)) return Value();
        if (v.size() > 1000) E.throw_error("RangeError", "too many listeners");
        v.push_back(l);
        return Value();
    });
    fn(node_proto, "removeEventListener", 2, [](Engine &E, Value s, std::vector<Value> &a) -> Value {
        Node *n = need_node(E, s);
        auto &v = E.listeners[n];
        std::string type = E.to_string(arg(a, 0));
        for (size_t i = 0; i < v.size(); i++)
            if (v[i].type == type && E.strict_equal(v[i].fn, arg(a, 1))) {
                v.erase(v.begin() + (long)i);
                break;
            }
        return Value();
    });
    fn(node_proto, "dispatchEvent", 1, [](Engine &E, Value s, std::vector<Value> &a) -> Value {
        Node *n = need_node(E, s);
        Value ev = arg(a, 0);
        if (!ev.obj()) E.throw_error("TypeError", "parameter is not of type 'Event'");
        E.set(ev, "target", s);
        return Value(propagate(E, n, ev, E.to_string(E.get(ev, "type")), E.truthy(E.get(ev, "bubbles"))));
    });
    fn(node_proto, "click", 0, [](Engine &E, Value s, std::vector<Value> &) -> Value {
        Node *n = need_node(E, s);
        Value ev = make_event(E, "click", true, n);
        propagate(E, n, ev, "click", true);
        return Value();
    });
    for (const char *name : {"focus", "blur", "scrollIntoView", "scrollTo", "scrollBy", "select", "setSelectionRange", "reset", "requestSubmit", "submit",
                             "setPointerCapture", "releasePointerCapture", "animate", "showModal", "close", "show"})
        fn(node_proto, name, 0, [](Engine &, Value, std::vector<Value> &) -> Value { return Value(); });
    fn(node_proto, "getBoundingClientRect", 0, [](Engine &E, Value, std::vector<Value> &) -> Value {
        Obj *r = E.make();
        for (const char *k : {"x", "y", "top", "left", "right", "bottom", "width", "height"}) E.define(r, k, Value(0));
        return Value(r);
    });
    fn(node_proto, "getClientRects", 0, [](Engine &E, Value, std::vector<Value> &) -> Value { return Value(E.make_array()); });
    fn(node_proto, "toString", 0, [](Engine &E, Value s, std::vector<Value> &) -> Value {
        Node *n = E.node_of(s);
        if (!n) return Value("[object Object]");
        if (n->type == NodeType::Document) return Value("[object HTMLDocument]");
        if (n->type == NodeType::Text) return Value("[object Text]");
        return Value("[object HTMLElement]");
    });

    // ----- document -----
    fn(document_proto, "getElementById", 1, [](Engine &E, Value s, std::vector<Value> &a) -> Value {
        Node *self = E.node_of(s);
        return E.wrap(by_id(self && self->type == NodeType::Document ? self : doc_of(E).root, E.to_string(arg(a, 0))));
    });
    // a new empty document, outside the page (DOMParser, document.implementation): its scripts never run and its
    // pictures are never fetched, as in browsers
    fn(document_proto, "__newDocument", 1, [](Engine &E, Value, std::vector<Value> &a) -> Value {
        check_room(E);
        Document &d = doc_of(E);
        Node *root = d.make(NodeType::Document);
        std::string tag = a.empty() || a[0].undef() ? "html" : lower(E.to_string(a[0]));
        if (!tag.empty()) {
            Node *h = d.make(NodeType::Element, tag);
            d.append(root, h);
            if (tag == "html") {
                d.append(h, d.make(NodeType::Element, "head"));
                d.append(h, d.make(NodeType::Element, "body"));
            }
        }
        return E.wrap(root);
    });
    fn(document_proto, "getElementsByName", 1, [](Engine &E, Value, std::vector<Value> &a) -> Value {
        std::string name = E.to_string(arg(a, 0));
        return list(E, elements_under(doc_of(E).root, [&](Node *x) { return x->get("name") == name; }));
    });
    fn(document_proto, "createElement", 1, [](Engine &E, Value, std::vector<Value> &a) -> Value {
        std::string t = lower(E.to_string(arg(a, 0)));
        if (t.empty() || t.find_first_of(" \t\n<>/\"'=") != std::string::npos) E.throw_error("InvalidCharacterError", "invalid tag name");
        check_room(E);
        return E.wrap(doc_of(E).make(NodeType::Element, t));
    });
    define(document_proto, "createElementNS", Value(make_function("createElementNS", [](Engine &E, Value s, std::vector<Value> &a) -> Value {
        std::vector<Value> rest{arg(a, 1)};
        return E.call(E.get(s, "createElement"), s, rest);
    }, 2)));
    fn(document_proto, "createTextNode", 1, [](Engine &E, Value, std::vector<Value> &a) -> Value {
        check_room(E);
        return E.wrap(doc_of(E).make(NodeType::Text, E.to_string(arg(a, 0))));
    });
    fn(document_proto, "createComment", 1, [](Engine &E, Value, std::vector<Value> &a) -> Value {
        check_room(E);
        return E.wrap(doc_of(E).make(NodeType::Comment, E.to_string(arg(a, 0))));
    });
    fn(document_proto, "createDocumentFragment", 0, [](Engine &E, Value, std::vector<Value> &) -> Value {
        check_room(E);
        return E.wrap(doc_of(E).make(NodeType::Element, "#document-fragment"));
    });
    fn(document_proto, "createEvent", 1, [](Engine &E, Value, std::vector<Value> &) -> Value {
        Value ev = make_event(E, "", false, nullptr);
        E.define(ev.o, "initEvent", Value(E.make_function("initEvent", [](Engine &E2, Value s, std::vector<Value> &a) -> Value {
            E2.set(s, "type", Value(E2.to_string(arg(a, 0))));
            E2.set(s, "bubbles", Value(E2.truthy(arg(a, 1))));
            return Value();
        }, 3)));
        return ev;
    });
    fn(document_proto, "write", 1, [](Engine &E, Value, std::vector<Value> &a) -> Value {
        Document &d = doc_of(E);
        std::string html;
        for (auto &v : a) html += E.to_string(v);
        E.account(html.size() * 4);
        Node *body = d.body();
        if (body) parse_fragment(d, body, html);
        changed(E);
        return Value();
    });
    define(document_proto, "writeln", get(Value(document_proto), "write"));
    fn(document_proto, "open", 0, [](Engine &, Value s, std::vector<Value> &) -> Value { return s; });
    fn(document_proto, "hasFocus", 0, [](Engine &, Value, std::vector<Value> &) -> Value { return Value(true); });
    fn(document_proto, "execCommand", 0, [](Engine &, Value, std::vector<Value> &) -> Value { return Value(false); });
    fn(document_proto, "getSelection", 0, [](Engine &, Value, std::vector<Value> &) -> Value { return Value::null(); });
    define(document_proto, "elementFromPoint", Value(make_function("elementFromPoint", [](Engine &, Value, std::vector<Value> &) -> Value { return Value::null(); })));

    // ----- style -----
    fn(style_proto, "getPropertyValue", 1, [](Engine &E, Value s, std::vector<Value> &a) -> Value {
        if (!s.obj() || !s.o->node) return Value("");
        std::string prop = lower(E.to_string(arg(a, 0)));
        for (auto &d : inline_decls(s.o->node))
            if (d.first == prop) return Value(d.second);
        return Value("");
    });
    fn(style_proto, "setProperty", 2, [](Engine &E, Value s, std::vector<Value> &a) -> Value {
        if (!s.obj() || !s.o->node) return Value();
        Node *n = s.o->node;
        std::string prop = lower(E.to_string(arg(a, 0))), val = arg(a, 1).nullish() ? "" : E.to_string(arg(a, 1));
        if (a.size() > 2 && E.to_string(a[2]) == "important" && !val.empty()) val += " !important";
        auto decls = inline_decls(n);
        bool found = false;
        for (auto &d : decls)
            if (d.first == prop) {
                d.second = val;
                found = true;
            }
        if (!found) decls.push_back({prop, val});
        write_decls(n, decls);
        changed(E);
        return Value();
    });
    fn(style_proto, "removeProperty", 1, [](Engine &E, Value s, std::vector<Value> &a) -> Value {
        if (!s.obj() || !s.o->node) return Value("");
        Node *n = s.o->node;
        std::string prop = lower(E.to_string(arg(a, 0))), old;
        auto decls = inline_decls(n);
        for (auto &d : decls)
            if (d.first == prop) {
                old = d.second;
                d.second.clear();
            }
        write_decls(n, decls);
        changed(E);
        return Value(old);
    });

    // ----- classList -----
    auto classes = [](Engine &E, const Value &s) -> Node * {
        if (!s.obj() || !s.o->node) E.throw_error("TypeError", "Illegal invocation");
        return s.o->node;
    };
    auto store = [](Engine &E, Node *n, const std::vector<std::string> &c) {
        std::string v;
        for (auto &x : c) v += (v.empty() ? "" : " ") + x;
        n->set("class", v);
        changed(E);
        mutated(E, n, "attributes", "class");
    };
    fn(tokens_proto, "contains", 1, [classes](Engine &E, Value s, std::vector<Value> &a) -> Value { return Value(classes(E, s)->has_class(E.to_string(arg(a, 0)))); });
    fn(tokens_proto, "add", 1, [classes, store](Engine &E, Value s, std::vector<Value> &a) -> Value {
        Node *n = classes(E, s);
        auto c = split_ws(n->get("class"));
        for (auto &v : a) {
            std::string x = E.to_string(v);
            if (x.empty() || x.find_first_of(" \t\n") != std::string::npos) E.throw_error("SyntaxError", "invalid class name");
            if (std::find(c.begin(), c.end(), x) == c.end()) c.push_back(x);
        }
        store(E, n, c);
        return Value();
    });
    fn(tokens_proto, "remove", 1, [classes, store](Engine &E, Value s, std::vector<Value> &a) -> Value {
        Node *n = classes(E, s);
        auto c = split_ws(n->get("class"));
        for (auto &v : a) {
            std::string x = E.to_string(v);
            c.erase(std::remove(c.begin(), c.end(), x), c.end());
        }
        store(E, n, c);
        return Value();
    });
    fn(tokens_proto, "toggle", 1, [classes, store](Engine &E, Value s, std::vector<Value> &a) -> Value {
        Node *n = classes(E, s);
        auto c = split_ws(n->get("class"));
        std::string x = E.to_string(arg(a, 0));
        bool has = std::find(c.begin(), c.end(), x) != c.end();
        bool want = a.size() > 1 && !a[1].undef() ? E.truthy(a[1]) : !has;
        if (want && !has) c.push_back(x);
        if (!want && has) c.erase(std::remove(c.begin(), c.end(), x), c.end());
        store(E, n, c);
        return Value(want);
    });
    fn(tokens_proto, "replace", 2, [classes, store](Engine &E, Value s, std::vector<Value> &a) -> Value {
        Node *n = classes(E, s);
        auto c = split_ws(n->get("class"));
        std::string from = E.to_string(arg(a, 0)), to = E.to_string(arg(a, 1));
        bool done = false;
        for (auto &x : c)
            if (x == from) {
                x = to;
                done = true;
            }
        if (done) store(E, n, c);
        return Value(done);
    });
    fn(tokens_proto, "item", 1, [classes](Engine &E, Value s, std::vector<Value> &a) -> Value {
        auto c = split_ws(classes(E, s)->get("class"));
        double i = E.to_number(arg(a, 0));
        return i >= 0 && i < (double)c.size() ? Value(c[(size_t)i]) : Value::null();
    });
    fn(tokens_proto, "toString", 0, [classes](Engine &E, Value s, std::vector<Value> &) -> Value { return Value(classes(E, s)->get("class")); });
    fn(tokens_proto, "forEach", 1, [classes](Engine &E, Value s, std::vector<Value> &a) -> Value {
        auto c = split_ws(classes(E, s)->get("class"));
        for (size_t i = 0; i < c.size(); i++) E.call(arg(a, 0), arg(a, 1), {Value(c[i]), Value((double)i), s});
        return Value();
    });

    // ----- window -----
    define(global, "document", Value());  // set by attach_document below when the page has one
    if (page.doc) define(global, "document", wrap(page.doc->root));
    Obj *loc = make(Kind::Dom, location_proto);
    loc->name = "location";
    define(global, "location", Value(loc));
    fn(location_proto, "assign", 1, [](Engine &E, Value, std::vector<Value> &a) -> Value {
        if (E.page.navigate) E.page.navigate(resolved(E, E.to_string(arg(a, 0))));
        return Value();
    });
    define(location_proto, "replace", get(Value(location_proto), "assign"));
    fn(location_proto, "reload", 0, [](Engine &E, Value, std::vector<Value> &) -> Value {
        if (E.page.navigate) E.page.navigate(E.page.url);
        return Value();
    });
    fn(location_proto, "toString", 0, [](Engine &E, Value, std::vector<Value> &) -> Value { return Value(E.page.url); });

    // the same answers as Tor Browser on every device
    Obj *nav = make();
    define(global, "navigator", Value(nav));
    define(nav, "userAgent", Value("Mozilla/5.0 (Windows NT 10.0; rv:140.0) Gecko/20100101 Firefox/140.0"));
    define(nav, "appVersion", Value("5.0 (Windows)"));
    define(nav, "appName", Value("Netscape"));
    define(nav, "appCodeName", Value("Mozilla"));
    define(nav, "product", Value("Gecko"));
    define(nav, "productSub", Value("20100101"));
    define(nav, "vendor", Value(""));
    define(nav, "vendorSub", Value(""));
    define(nav, "platform", Value("Win32"));
    define(nav, "oscpu", Value("Windows NT 10.0"));
    define(nav, "language", Value("en-US"));
    define(nav, "languages", Value(make_array({Value("en-US"), Value("en")})));
    define(nav, "hardwareConcurrency", Value(2));
    define(nav, "maxTouchPoints", Value(0));
    define(nav, "cookieEnabled", Value(page.cookie_get != nullptr));
    define(nav, "onLine", Value(true));
    define(nav, "doNotTrack", Value("unspecified"));
    define(nav, "webdriver", Value(false));
    define(nav, "pdfViewerEnabled", Value(false));
    define(nav, "plugins", Value(make_array()));
    define(nav, "mimeTypes", Value(make_array()));
    fn(nav, "javaEnabled", 0, [](Engine &, Value, std::vector<Value> &) -> Value { return Value(false); });
    fn(nav, "sendBeacon", 0, [](Engine &, Value, std::vector<Value> &) -> Value { return Value(false); });  // nothing leaves

    Obj *screen = make();
    define(global, "screen", Value(screen));
    for (const char *k : {"width", "availWidth"}) define(screen, k, Value(1000));
    for (const char *k : {"height", "availHeight"}) define(screen, k, Value(900));
    define(screen, "colorDepth", Value(24));
    define(screen, "pixelDepth", Value(24));
    define(screen, "availTop", Value(0));
    define(screen, "availLeft", Value(0));
    define(global, "innerWidth", Value(1000));
    define(global, "innerHeight", Value(900));
    define(global, "outerWidth", Value(1000));
    define(global, "outerHeight", Value(900));
    define(global, "devicePixelRatio", Value(1));
    for (const char *k : {"scrollX", "scrollY", "pageXOffset", "pageYOffset", "screenX", "screenY", "screenLeft", "screenTop"}) define(global, k, Value(0));
    define(global, "name", Value(""));
    define(global, "closed", Value(false));
    define(global, "parent", Value(global));
    define(global, "top", Value(global));
    define(global, "frames", Value(global));
    define(global, "opener", Value::null());
    define(global, "isSecureContext", Value(true));
    define(global, "origin", Value(parse_url(page.url).http() ? parse_url(page.url).origin() : "null"));

    Obj *perf = make();
    define(global, "performance", Value(perf));
    fn(perf, "now", 0, [](Engine &E, Value, std::vector<Value> &) -> Value {
        double step = E.page.restricted ? 1000 : 100;  // restricted: only the second
        return Value(std::floor((double)E.now() / step) * step);
    });
    fn(perf, "mark", 0, [](Engine &, Value, std::vector<Value> &) -> Value { return Value(); });
    fn(perf, "measure", 0, [](Engine &, Value, std::vector<Value> &) -> Value { return Value(); });
    fn(perf, "getEntriesByType", 0, [](Engine &E, Value, std::vector<Value> &) -> Value { return Value(E.make_array()); });
    define(perf, "getEntriesByName", get(Value(perf), "getEntriesByType"));
    define(perf, "getEntries", get(Value(perf), "getEntriesByType"));
    define(perf, "timeOrigin", Value(0));

    Obj *hist = make();
    define(global, "history", Value(hist));
    define(hist, "length", Value(1));
    define(hist, "state", Value::null());
    fn(hist, "back", 0, [](Engine &E, Value, std::vector<Value> &) -> Value {
        if (E.page.history) E.page.history(-1);
        return Value();
    });
    fn(hist, "forward", 0, [](Engine &E, Value, std::vector<Value> &) -> Value {
        if (E.page.history) E.page.history(1);
        return Value();
    });
    fn(hist, "go", 1, [](Engine &E, Value, std::vector<Value> &a) -> Value {
        int d = (int)to_long(E.to_number(arg(a, 0)));
        if (E.page.history && d) E.page.history(d < 0 ? -1 : 1);
        return Value();
    });
    fn(hist, "pushState", 3, [](Engine &E, Value s, std::vector<Value> &a) -> Value {
        E.set(s, "state", arg(a, 0));
        if (a.size() > 2 && !a[2].nullish()) {  // the address changes, without loading (only in the same origin)
            Url cur = parse_url(E.page.url), nu = parse_url(E.to_string(a[2]), &cur);
            if (cur.valid && nu.valid && nu.origin() == cur.origin()) E.page.url = nu.str();
        }
        return Value();
    });
    define(hist, "replaceState", get(Value(hist), "pushState"));

    // timers
    auto add_timer = [](Engine &E, std::vector<Value> &a, bool repeat) -> Value {
        Value f = arg(a, 0);
        if (!E.callable(f)) {
            if (f.t == Value::Str) {
                f = E.compile_handler(f.str());  // setTimeout("code"): as a handler
                if (!E.callable(f)) return Value(0);
            } else return Value(0);
        }
        if ((int)E.timers.size() >= E.limits.timers) E.throw_error("RangeError", "too many timers");
        double ms = a.size() > 1 ? E.to_number(a[1]) : 0;
        if (!(ms >= 0)) ms = 0;
        ms = std::min(ms, 2147483647.0);
        Engine::Timer t;
        t.id = E.next_timer++;
        t.every = repeat ? std::max(10L, to_long(ms)) : 0;
        t.at = E.now() + to_long(ms);
        t.fn = f;
        for (size_t i = 2; i < a.size(); i++) t.args.push_back(a[i]);
        E.timers.push_back(t);
        return Value((double)t.id);
    };
    auto clear_timer = [](Engine &E, Value, std::vector<Value> &a) -> Value {
        long id = to_long(E.to_number(arg(a, 0)));
        for (size_t i = 0; i < E.timers.size(); i++)
            if (E.timers[i].id == id) {
                E.timers.erase(E.timers.begin() + (long)i);
                break;
            }
        return Value();
    };
    fn(global, "setTimeout", 2, [add_timer](Engine &E, Value, std::vector<Value> &a) { return add_timer(E, a, false); });
    fn(global, "setInterval", 2, [add_timer](Engine &E, Value, std::vector<Value> &a) { return add_timer(E, a, true); });
    fn(global, "clearTimeout", 1, clear_timer);
    fn(global, "clearInterval", 1, clear_timer);
    fn(global, "requestAnimationFrame", 1, [add_timer](Engine &E, Value, std::vector<Value> &a) {
        std::vector<Value> b{arg(a, 0), Value(16), Value(std::floor((double)E.now() / 100) * 100)};
        return add_timer(E, b, false);
    });
    fn(global, "cancelAnimationFrame", 1, clear_timer);
    fn(global, "requestIdleCallback", 1, [add_timer](Engine &E, Value, std::vector<Value> &a) {
        std::vector<Value> b{arg(a, 0), Value(50)};
        return add_timer(E, b, false);
    });
    fn(global, "cancelIdleCallback", 1, clear_timer);

    // dialogs
    fn(global, "alert", 1, [](Engine &E, Value, std::vector<Value> &a) -> Value {
        if (E.page.alert) E.page.alert(E.to_string(arg(a, 0)));
        return Value();
    });
    fn(global, "confirm", 1, [](Engine &, Value, std::vector<Value> &) -> Value { return Value(false); });
    fn(global, "prompt", 1, [](Engine &, Value, std::vector<Value> &) -> Value { return Value::null(); });
    fn(global, "print", 0, [](Engine &, Value, std::vector<Value> &) -> Value { return Value(); });
    fn(global, "open", 0, [](Engine &E, Value, std::vector<Value> &a) -> Value {  // the browser decides: blocked, or a new tab
        std::string to = arg(a, 0).nullish() ? std::string() : E.to_string(arg(a, 0));
        if (E.page.open_window) E.page.open_window(to.empty() ? std::string("about:blank") : resolved(E, to));
        return Value::null();
    });
    fn(global, "close", 0, [](Engine &, Value, std::vector<Value> &) -> Value { return Value(); });
    fn(global, "focus", 0, [](Engine &, Value, std::vector<Value> &) -> Value { return Value(); });
    fn(global, "blur", 0, [](Engine &, Value, std::vector<Value> &) -> Value { return Value(); });
    fn(global, "scrollTo", 0, [](Engine &, Value, std::vector<Value> &) -> Value { return Value(); });
    define(global, "scroll", get(Value(global), "scrollTo"));
    define(global, "scrollBy", get(Value(global), "scrollTo"));
    // postMessage (veu:dom wraps it): 0 this window, 1 the page around this frame, 2 the frame of an <iframe>
    fn(global, "__post", 4, [](Engine &E, Value, std::vector<Value> &a) -> Value {
        int kind = (int)E.to_number(arg(a, 0));
        std::string json = E.to_string(arg(a, 2)), target = E.to_string(arg(a, 3));
        Url me = parse_url(E.page.url);
        std::string origin = me.http() ? me.origin() : "null";
        if (kind == 0) {
            if (target == "*" || target == "/" || parse_url(target).origin() == origin) E.deliver_message(json, origin, 0);
        } else if (kind == 1) {
            if (E.page.post_parent) E.page.post_parent(json, target);
        } else if (kind == 2) {
            Node *n = E.node_of(arg(a, 1));
            if (n && E.page.post_frame) E.page.post_frame(n, json, target);
        }
        return Value();
    });
    define(global, "__in_frame", Value(page.framed));
    fn(global, "getSelection", 0, [](Engine &, Value, std::vector<Value> &) -> Value { return Value::null(); });

    // window events
    fn(global, "addEventListener", 2, [](Engine &E, Value, std::vector<Value> &a) -> Value {
        Engine::Listener l;
        l.type = E.to_string(arg(a, 0));
        l.fn = arg(a, 1);
        if (!l.fn.obj()) return Value();
        if (a.size() > 2 && a[2].obj()) l.once = E.truthy(E.get(a[2], "once"));
        for (auto &x : E.window_listeners)
            if (x.type == l.type && E.strict_equal(x.fn, l.fn)) return Value();
        if (E.window_listeners.size() > 1000) E.throw_error("RangeError", "too many listeners");
        E.window_listeners.push_back(l);
        return Value();
    });
    fn(global, "removeEventListener", 2, [](Engine &E, Value, std::vector<Value> &a) -> Value {
        auto &v = E.window_listeners;
        std::string type = E.to_string(arg(a, 0));
        for (size_t i = 0; i < v.size(); i++)
            if (v[i].type == type && E.strict_equal(v[i].fn, arg(a, 1))) {
                v.erase(v.begin() + (long)i);
                break;
            }
        return Value();
    });
    fn(global, "dispatchEvent", 1, [](Engine &E, Value, std::vector<Value> &a) -> Value {
        Value ev = arg(a, 0);
        if (!ev.obj()) return Value(false);
        return Value(propagate(E, nullptr, ev, E.to_string(E.get(ev, "type")), false));
    });

    // events made by scripts
    fn(event_proto, "preventDefault", 0, [](Engine &E, Value s, std::vector<Value> &) -> Value {
        E.set(s, "defaultPrevented", Value(true));
        return Value();
    });
    fn(event_proto, "stopPropagation", 0, [](Engine &E, Value s, std::vector<Value> &) -> Value {
        E.set(s, "__stop", Value(true));
        return Value();
    });
    define(event_proto, "stopImmediatePropagation", get(Value(event_proto), "stopPropagation"));
    fn(event_proto, "composedPath", 0, [](Engine &E, Value s, std::vector<Value> &) -> Value {
        std::vector<Value> p;
        for (Node *x = E.node_of(E.get(s, "target")); x; x = x->parent) p.push_back(E.wrap(x));
        p.push_back(Value(E.global));
        return Value(E.make_array(p));
    });
    for (const char *name : {"Event", "CustomEvent", "MouseEvent", "KeyboardEvent", "InputEvent", "FocusEvent", "UIEvent", "PointerEvent", "TouchEvent",
                             "ErrorEvent", "PromiseRejectionEvent", "MessageEvent", "WheelEvent", "AnimationEvent", "TransitionEvent", "StorageEvent",
                             "SubmitEvent", "ProgressEvent", "PopStateEvent", "HashChangeEvent", "PageTransitionEvent", "CompositionEvent", "DragEvent",
                             "ClipboardEvent", "BeforeUnloadEvent"}) {
        Obj *c = make_function(name, [](Engine &E, Value, std::vector<Value> &a) -> Value {
            Value ev = make_event(E, E.to_string(arg(a, 0)), false, nullptr);
            E.set(ev, "isTrusted", Value(false));
            E.set(ev, "target", Value::null());
            if (a.size() > 1 && a[1].obj()) {
                E.set(ev, "bubbles", Value(E.truthy(E.get(a[1], "bubbles"))));
                if (E.has(a[1], "detail")) E.set(ev, "detail", E.get(a[1], "detail"));
                for (const char *k : {"key", "code", "keyCode", "clientX", "clientY", "button", "message", "error", "reason", "promise", "data", "origin", "source", "ports", "lastEventId", "filename", "lineno", "colno", "deltaY", "state"})
                    if (E.has(a[1], k)) E.set(ev, k, E.get(a[1], k));
            }
            return ev;
        }, 2);
        define(c, "prototype", Value(event_proto));
        define(global, name, Value(c));
    }

    // styles as computed: only display and visibility are known to scripts
    fn(global, "getComputedStyle", 1, [](Engine &E, Value, std::vector<Value> &a) -> Value {
        Node *n = E.node_of(arg(a, 0));
        Obj *r = E.make();
        std::string display = "block", visibility = "visible";
        if (n && n->style) {
            if (n->style->hidden) visibility = "hidden";
            auto d = n->style->display;
            display = d == Display::None ? "none" : d == Display::Inline ? "inline" : d == Display::InlineBlock ? "inline-block" : "block";
        }
        E.define(r, "display", Value(display));
        E.define(r, "visibility", Value(visibility));
        Obj *gpv = E.make_function("getPropertyValue", [r](Engine &E2, Value, std::vector<Value> &x) -> Value {
            Value v = E2.get(Value(r), E2.to_string(arg(x, 0)));
            return v.undef() ? Value("") : v;
        }, 1);
        gpv->x().keep.push_back(Value(r));
        E.define(r, "getPropertyValue", Value(gpv));
        return Value(r);
    });
    fn(global, "matchMedia", 1, [](Engine &E, Value, std::vector<Value> &a) -> Value {
        Obj *m = E.make();
        E.define(m, "matches", Value(false));
        E.define(m, "media", Value(E.to_string(arg(a, 0))));
        for (const char *k : {"addListener", "removeListener", "addEventListener", "removeEventListener"})
            E.define(m, k, Value(E.make_function(k, [](Engine &, Value, std::vector<Value> &) { return Value(); })));
        return Value(m);
    });
    fn(global, "__mo_on", 1, [](Engine &E, Value, std::vector<Value> &a) -> Value {  // veu:dom: observers exist
        E.observing = E.truthy(arg(a, 0));
        return Value();
    });
    // these never fire (no layout for scripts), but pages that create them keep working; MutationObserver is in veu:dom
    for (const char *name : {"IntersectionObserver", "ResizeObserver", "PerformanceObserver"}) {
        Obj *c = make_function(name, [](Engine &E, Value, std::vector<Value> &) -> Value {
            Obj *o = E.make();
            for (const char *k : {"observe", "unobserve", "disconnect"}) E.define(o, k, Value(E.make_function(k, [](Engine &, Value, std::vector<Value> &) { return Value(); })));
            E.define(o, "takeRecords", Value(E.make_function("takeRecords", [](Engine &E2, Value, std::vector<Value> &) { return Value(E2.make_array()); })));
            return Value(o);
        }, 1);
        define(global, name, Value(c));
    }
    // URL and URLSearchParams: parsing only
    fn(global, "URL", 2, [](Engine &E, Value, std::vector<Value> &a) -> Value {
        Url base;
        bool has_base = a.size() > 1 && !arg(a, 1).undef();
        if (has_base) base = parse_url(E.to_string(a[1]));
        Url u = parse_url(E.to_string(arg(a, 0)), has_base ? &base : nullptr);
        if (!u.valid) E.throw_error("TypeError", "Invalid URL");
        Obj *o = E.make();
        E.define(o, "href", Value(u.str()));
        E.define(o, "protocol", Value(u.scheme + ":"));
        E.define(o, "host", Value(u.host + (u.port ? ":" + std::to_string(u.port) : "")));
        E.define(o, "hostname", Value(u.host));
        E.define(o, "port", Value(u.port ? std::to_string(u.port) : ""));
        E.define(o, "pathname", Value(u.path));
        E.define(o, "search", Value(u.query.empty() ? "" : "?" + u.query));
        E.define(o, "hash", Value(u.fragment.empty() ? "" : "#" + u.fragment));
        E.define(o, "origin", Value(u.http() ? u.origin() : "null"));
        std::string href = u.str();
        E.define(o, "toString", Value(E.make_function("toString", [href](Engine &, Value, std::vector<Value> &) { return Value(href); })));
        E.define(o, "toJSON", E.get(Value(o), "toString"));
        return Value(o);
    });

    // ----- modules: import, import(), import.meta -----
    define(global, "__modurl", Value(page.url));  // classic scripts: relative to the page
    Obj *meta = make();
    define(meta, "url", Value(page.url));
    define(global, "__modmeta", Value(meta));
    Obj *loaded = make();  // address -> the exports of the module, each module runs once
    define(global, "__modules", Value(loaded));
    Obj *importer = fn(global, "__import", 2, [loaded](Engine &E, Value, std::vector<Value> &a) -> Value {
        Url base = parse_url(arg(a, 1).undef() ? E.page.url : E.to_string(a[1]));
        Url u = parse_url(E.to_string(arg(a, 0)), base.valid ? &base : nullptr);
        if (!u.valid) E.throw_error("TypeError", "Failed to resolve module specifier \"" + E.to_string(arg(a, 0)) + "\"");
        std::string url = u.str(false);
        auto it = loaded->props.find(url);
        if (it != loaded->props.end()) return it->second;
        std::string code;
        if (!E.page.load_module || !E.page.load_module(url, code)) E.throw_error("TypeError", "Failed to fetch dynamically imported module: " + url);
        Obj *ns = E.make(Kind::Plain, nullptr);
        E.define(loaded, url, Value(ns));
        std::string error;
        if (!E.run_module(code, url, ns, &error)) {
            E.remove(loaded, url);
            E.throw_error(error.find("SyntaxError") != std::string::npos ? "SyntaxError" : "Error", error);
        }
        return Value(ns);
    });
    fn(global, "__dynimport", 2, [importer](Engine &E, Value, std::vector<Value> &a) -> Value {
        try {
            return E.resolve_promise(E.call(Value(importer), Value(), a));
        } catch (Thrown &t) {
            return E.reject_promise(t.v);
        }
    });
    fn(global, "__export_star", 2, [](Engine &E, Value, std::vector<Value> &a) -> Value {
        if (!arg(a, 0).obj() || !arg(a, 1).obj()) return Value();
        Obj *to = a[0].o;
        Value from = a[1];
        for (auto &k : E.keys(from.o))
            if (k != "default" && !to->props.count(k)) E.define(to, k, E.get(from, k));
        return Value();
    });

    // ----- Blob: text kept in memory (size, type, text(), slice()) -----
    Obj *blob_proto = make();
    auto make_blob = std::make_shared<std::function<Obj *(Engine &, const std::string &, const std::string &)>>();
    *make_blob = [blob_proto](Engine &E, const std::string &data, const std::string &type) {
        Obj *b = E.make(Kind::Plain, blob_proto);
        b->props["__data"] = Value(data);
        E.define(b, "size", Value((double)data.size()));
        E.define(b, "type", Value(type));
        return b;
    };
    fn(blob_proto, "text", 0, [](Engine &E, Value s, std::vector<Value> &) -> Value { return E.resolve_promise(E.get(s, "__data")); });
    fn(blob_proto, "slice", 2, [make_blob](Engine &E, Value s, std::vector<Value> &a) -> Value {
        std::string d = E.to_string(E.get(s, "__data"));
        long n = (long)d.size(), from = arg(a, 0).undef() ? 0 : to_long(E.to_number(a[0])), to = arg(a, 1).undef() ? n : to_long(E.to_number(a[1]));
        if (from < 0) from = std::max(0L, n + from);
        if (to < 0) to = std::max(0L, n + to);
        from = std::min(from, n), to = std::min(std::max(to, from), n);
        return Value((*make_blob)(E, d.substr((size_t)from, (size_t)(to - from)), arg(a, 2).undef() ? "" : E.to_string(a[2])));
    });
    Obj *BlobC = make_function("Blob", [make_blob](Engine &E, Value, std::vector<Value> &a) -> Value {
        std::string data;
        if (arg(a, 0).obj())
            for (auto &part : a[0].o->arr) data += part.obj() && part.o->props.count("__data") ? E.to_string(part.o->props["__data"]) : E.to_string(part);
        std::string type = arg(a, 1).obj() && !E.get(a[1], "type").undef() ? lower(E.to_string(E.get(a[1], "type"))) : "";
        E.account(data.size());
        return Value((*make_blob)(E, data, type));
    }, 1);
    define(BlobC, "prototype", Value(blob_proto));
    define(blob_proto, "constructor", Value(BlobC));
    define(global, "Blob", Value(BlobC));

    // ----- network: fetch and XMLHttpRequest, through the same client as the page (Tor, blocked trackers) -----
    if (page.fetch) {
        // one request, made when its timer runs: the script goes on meanwhile
        auto request = std::make_shared<std::function<Response(Engine &, const std::string &, const std::string &, const std::string &, const std::string &)>>(
            [](Engine &E, const std::string &method, const std::string &url, const std::string &body, const std::string &ctype) {
                Request q;
                q.method = method.empty() ? "GET" : method;
                for (auto &ch : q.method) ch = (char)toupper((unsigned char)ch);
                Url base = parse_url(E.page.url);
                q.url = parse_url(url, &base);
                q.body = body;
                q.content_type = ctype;
                q.accept = "*/*";
                q.referrer = base.str(false);
                if (!q.url.valid) {
                    Response r;
                    r.error = "address";
                    return r;
                }
                return E.page.fetch(q);
            });
        auto headers_of = [](Engine &E, const Response &r) {
            Obj *h = E.make();
            for (auto &kv : r.headers) {
                std::string k = kv.first;
                for (auto &ch : k) ch = (char)tolower((unsigned char)ch);
                if (k == "set-cookie" || k == "set-cookie2") continue;  // scripts never see them
                Value was = h->props.count(k) ? h->props[k] : Value();
                E.define(h, k, Value(was.undef() ? kv.second : E.to_string(was) + ", " + kv.second));
            }
            return h;
        };
        // Headers: a small map, enough for fetch(url, {headers}) and response.headers.get
        Obj *headers_proto = make();
        auto own_headers = [](Engine &E, const Value &self) -> Obj * {
            Value m = E.get(self, "__map");
            if (!m.obj()) E.throw_error("TypeError", "not a Headers object");
            return m.o;
        };
        fn(headers_proto, "get", 1, [own_headers](Engine &E, Value s, std::vector<Value> &a) -> Value {
            std::string k = lower(E.to_string(arg(a, 0)));
            Obj *m = own_headers(E, s);
            return m->props.count(k) ? m->props[k] : Value::null();
        });
        fn(headers_proto, "has", 1, [own_headers](Engine &E, Value s, std::vector<Value> &a) -> Value {
            return Value(own_headers(E, s)->props.count(lower(E.to_string(arg(a, 0)))) > 0);
        });
        fn(headers_proto, "set", 2, [own_headers](Engine &E, Value s, std::vector<Value> &a) -> Value {
            E.define(own_headers(E, s), lower(E.to_string(arg(a, 0))), Value(E.to_string(arg(a, 1))));
            return Value();
        });
        define(headers_proto, "append", get(Value(headers_proto), "set"));
        fn(headers_proto, "delete", 1, [own_headers](Engine &E, Value s, std::vector<Value> &a) -> Value {
            E.remove(own_headers(E, s), lower(E.to_string(arg(a, 0))));
            return Value();
        });
        fn(headers_proto, "forEach", 1, [own_headers](Engine &E, Value s, std::vector<Value> &a) -> Value {
            Obj *m = own_headers(E, s);
            for (auto &k : E.keys(m)) E.call(arg(a, 0), Value(), {m->props[k], Value(k), s});
            return Value();
        });
        // entries/keys/values and for...of: iterators, sorted by name as browsers do
        auto header_list = [own_headers](int what) {
            return [=](Engine &E, Value s, std::vector<Value> &) -> Value {
                Obj *m = own_headers(E, s);
                std::vector<std::string> names = E.keys(m);
                std::sort(names.begin(), names.end());
                std::vector<Value> out;
                for (auto &k : names) out.push_back(what == 0 ? Value(k) : what == 1 ? m->props[k] : Value(E.make_array({Value(k), m->props[k]})));
                Obj *it = E.make_array(out);
                it->proto = E.list_iter_proto;
                return Value(it);
            };
        };
        fn(headers_proto, "keys", 0, header_list(0));
        fn(headers_proto, "values", 0, header_list(1));
        fn(headers_proto, "entries", 0, header_list(2));
        fn(headers_proto, SYM_MARK "iterator", 0, header_list(2));
        auto make_headers = [headers_proto](Engine &E, Obj *map) {
            Obj *h = E.make(Kind::Plain, headers_proto);
            h->props["__map"] = Value(map);
            return h;
        };
        Obj *HeadersC = make_function("Headers", [make_headers](Engine &E, Value, std::vector<Value> &a) -> Value {
            Obj *m = E.make();
            Value init = arg(a, 0);
            if (init.obj()) {
                Value inner = E.get(init, "__map");
                Obj *src = inner.obj() ? inner.o : init.o;
                if (src->kind == Kind::Array) {
                    for (auto &pair : src->arr)
                        if (pair.obj() && pair.o->arr.size() >= 2) E.define(m, lower(E.to_string(pair.o->arr[0])), Value(E.to_string(pair.o->arr[1])));
                } else
                    for (auto &k : E.keys(src)) E.define(m, lower(k), Value(E.to_string(E.get(Value(src), k))));
            }
            return Value(make_headers(E, m));
        }, 1);
        define(HeadersC, "prototype", Value(headers_proto));
        define(headers_proto, "constructor", Value(HeadersC));
        define(global, "Headers", Value(HeadersC));

        Obj *response_proto = make();
        auto body_of = [](Engine &E, const Value &self) { return E.to_string(E.get(self, "__body")); };
        fn(response_proto, "text", 0, [body_of](Engine &E, Value s, std::vector<Value> &) -> Value { return E.resolve_promise(Value(body_of(E, s))); });
        fn(response_proto, "json", 0, [body_of](Engine &E, Value s, std::vector<Value> &) -> Value {
            try {
                return E.resolve_promise(E.parse_json(body_of(E, s)));
            } catch (Thrown &t) {
                return E.reject_promise(t.v);
            }
        });
        fn(response_proto, "clone", 0, [](Engine &, Value s, std::vector<Value> &) -> Value { return s; });
        auto make_response = [response_proto, headers_of, make_headers](Engine &E, const Response &r) {
            Obj *o = E.make(Kind::Plain, response_proto);
            E.define(o, "ok", Value(r.status >= 200 && r.status < 300));
            E.define(o, "status", Value(r.status));
            E.define(o, "statusText", Value(r.status == 200 ? "OK" : ""));
            E.define(o, "url", Value(r.url.str(false)));
            E.define(o, "redirected", Value(false));
            E.define(o, "type", Value("basic"));
            E.define(o, "headers", Value(make_headers(E, headers_of(E, r))));
            o->props["__body"] = Value(r.body);
            return o;
        };
        // new Response(body, {status, headers}); also what keeps response_proto alive for the collector
        Obj *ResponseC = make_function("Response", [response_proto](Engine &E, Value, std::vector<Value> &a) -> Value {
            Obj *o = E.make(Kind::Plain, response_proto);
            Value init = arg(a, 1);
            double status = init.obj() && !E.get(init, "status").undef() ? E.to_number(E.get(init, "status")) : 200;
            E.define(o, "ok", Value(status >= 200 && status < 300));
            E.define(o, "status", Value(status));
            E.define(o, "statusText", Value(init.obj() && !E.get(init, "statusText").undef() ? E.to_string(E.get(init, "statusText")) : std::string()));
            E.define(o, "url", Value(std::string()));
            E.define(o, "redirected", Value(false));
            E.define(o, "type", Value("default"));
            Value h = init.obj() ? E.get(init, "headers") : Value();
            Value hc = E.get(Value(E.global), "Headers");
            E.define(o, "headers", E.construct(hc, {h}));
            Value body = arg(a, 0);
            o->props["__body"] = Value(body.nullish() ? std::string() : body.obj() && !E.get(body, "__data").undef() ? E.to_string(E.get(body, "__data")) : E.to_string(body));
            return Value(o);
        }, 0);
        ResponseC->x().keep.push_back(Value(response_proto));
        define(ResponseC, "prototype", Value(response_proto));
        define(response_proto, "constructor", Value(ResponseC));
        define(global, "Response", Value(ResponseC));

        fn(global, "fetch", 2, [request, make_response](Engine &E, Value, std::vector<Value> &a) -> Value {
            Value input = arg(a, 0), init = arg(a, 1);
            std::string url = input.obj() && !E.get(input, "url").undef() ? E.to_string(E.get(input, "url")) : E.to_string(input);
            std::string method = "GET", body, ctype;
            if (init.obj()) {
                if (!E.get(init, "method").undef()) method = E.to_string(E.get(init, "method"));
                Value b = E.get(init, "body");
                if (!b.nullish()) body = E.to_string(b);
                Value h = E.get(init, "headers");
                if (h.obj()) {
                    Value inner = E.get(h, "__map");
                    Value src = inner.obj() ? inner : h;
                    for (auto &k : E.keys(src.o))
                        if (lower(k) == "content-type") ctype = E.to_string(E.get(src, k));
                }
                if (ctype.empty() && !body.empty()) ctype = "text/plain;charset=UTF-8";
            }
            // the promise, settled by a timer of 0 ms: the request is made after the current script
            Value P = E.get(Value(E.global), "Promise");
            auto done = std::make_shared<std::pair<Value, Value>>();
            Obj *exec = E.make_function("", [done](Engine &, Value, std::vector<Value> &x) -> Value {
                done->first = arg(x, 0);
                done->second = arg(x, 1);
                return Value();
            });
            Value promise = E.construct(P, {Value(exec)});
            Obj *run = E.make_function("", [=](Engine &E2, Value, std::vector<Value> &) -> Value {
                Response r = (*request)(E2, method, url, body, ctype);
                if (!r.error.empty() || r.status == 0) E2.call(done->second, Value(), {E2.make_error("TypeError", "Failed to fetch")});
                else E2.call(done->first, Value(), {Value(make_response(E2, r))});
                return Value();
            });
            // the resolve and reject functions live in the timer's arguments, so the collector keeps them
            Timer t;
            t.id = E.next_timer++;
            t.at = E.now();
            t.every = 0;
            t.fn = Value(run);
            t.args = {done->first, done->second, promise};
            E.timers.push_back(t);
            return promise;
        });

        // XMLHttpRequest: open, setRequestHeader, send, then onreadystatechange / onload / onerror / listeners
        Obj *xhr_proto = make();
        auto fire = [](Engine &E, const Value &x, const std::string &type) {
            Obj *ev = E.make();
            E.define(ev, "type", Value(type));
            E.define(ev, "target", x);
            E.define(ev, "currentTarget", x);
            Value h = E.get(x, "on" + type);
            if (E.callable(h)) E.call(h, x, {Value(ev)});
            Value ls = E.get(x, "__ls");
            if (ls.obj()) {
                std::vector<Value> list = ls.o->arr;
                for (auto &l : list)
                    if (l.obj() && l.o->arr.size() >= 2 && E.to_string(l.o->arr[0]) == type) E.call(l.o->arr[1], x, {Value(ev)});
            }
        };
        fn(xhr_proto, "addEventListener", 2, [](Engine &E, Value s, std::vector<Value> &a) -> Value {
            Value ls = E.get(s, "__ls");
            if (!ls.obj()) {
                ls = Value(E.make_array());
                s.o->props["__ls"] = ls;
            }
            ls.o->arr.push_back(Value(E.make_array({Value(E.to_string(arg(a, 0))), arg(a, 1)})));
            return Value();
        });
        fn(xhr_proto, "removeEventListener", 2, [](Engine &E, Value s, std::vector<Value> &a) -> Value {
            Value ls = E.get(s, "__ls");
            if (!ls.obj()) return Value();
            auto &v = ls.o->arr;
            for (size_t i = 0; i < v.size(); i++)
                if (v[i].obj() && v[i].o->arr.size() >= 2 && E.to_string(v[i].o->arr[0]) == E.to_string(arg(a, 0)) && E.strict_equal(v[i].o->arr[1], arg(a, 1))) {
                    v.erase(v.begin() + (long)i);
                    break;
                }
            return Value();
        });
        fn(xhr_proto, "open", 3, [fire](Engine &E, Value s, std::vector<Value> &a) -> Value {
            E.set(s, "__method", Value(E.to_string(arg(a, 0))));
            E.set(s, "__url", Value(E.to_string(arg(a, 1))));
            E.set(s, "__sync", Value(a.size() > 2 && !E.truthy(a[2])));
            E.set(s, "__type", Value(""));
            E.set(s, "readyState", Value(1));
            fire(E, s, "readystatechange");
            return Value();
        });
        fn(xhr_proto, "setRequestHeader", 2, [](Engine &E, Value s, std::vector<Value> &a) -> Value {
            if (lower(E.to_string(arg(a, 0))) == "content-type") E.set(s, "__type", Value(E.to_string(arg(a, 1))));
            return Value();
        });
        fn(xhr_proto, "getResponseHeader", 1, [](Engine &E, Value s, std::vector<Value> &a) -> Value {
            Value h = E.get(s, "__headers");
            std::string k = lower(E.to_string(arg(a, 0)));
            return h.obj() && h.o->props.count(k) ? h.o->props[k] : Value::null();
        });
        fn(xhr_proto, "getAllResponseHeaders", 0, [](Engine &E, Value s, std::vector<Value> &) -> Value {
            Value h = E.get(s, "__headers");
            std::string out;
            if (h.obj())
                for (auto &k : E.keys(h.o)) out += k + ": " + E.to_string(h.o->props[k]) + "\r\n";
            return Value(out);
        });
        fn(xhr_proto, "overrideMimeType", 1, [](Engine &, Value, std::vector<Value> &) -> Value { return Value(); });
        fn(xhr_proto, "abort", 0, [](Engine &E, Value s, std::vector<Value> &) -> Value {
            E.set(s, "__aborted", Value(true));
            return Value();
        });
        auto finish = std::make_shared<std::function<void(Engine &, Value)>>([request, headers_of, fire](Engine &E, Value x) {
            if (E.truthy(E.get(x, "__aborted"))) return;
            std::string body = E.get(x, "__body").nullish() ? "" : E.to_string(E.get(x, "__body"));
            Response r = (*request)(E, E.to_string(E.get(x, "__method")), E.to_string(E.get(x, "__url")), body, E.to_string(E.get(x, "__type")));
            if (E.truthy(E.get(x, "__aborted"))) return;
            bool failed = !r.error.empty() || r.status == 0;
            E.set(x, "status", Value(failed ? 0 : r.status));
            E.set(x, "statusText", Value(failed ? "" : r.status == 200 ? "OK" : ""));
            E.set(x, "responseURL", Value(failed ? "" : r.url.str(false)));
            x.o->props["__headers"] = Value(headers_of(E, r));
            std::string type = E.to_string(E.get(x, "responseType"));
            E.set(x, "responseText", Value(failed ? "" : r.body));
            Value resp = Value(failed ? "" : r.body);
            if (type == "json" && !failed) {
                try {
                    resp = E.parse_json(r.body);
                } catch (Thrown &) {
                    resp = Value::null();
                }
            }
            E.set(x, "response", resp);
            E.set(x, "readyState", Value(4));
            fire(E, x, "readystatechange");
            fire(E, x, failed ? "error" : "load");
            fire(E, x, "loadend");
        });
        fn(xhr_proto, "send", 1, [finish](Engine &E, Value s, std::vector<Value> &a) -> Value {
            if (!s.obj()) E.throw_error("TypeError", "not an XMLHttpRequest");
            s.o->props["__body"] = arg(a, 0).nullish() ? Value() : Value(E.to_string(arg(a, 0)));
            if (E.truthy(E.get(s, "__sync"))) {
                (*finish)(E, s);
                return Value();
            }
            Obj *run = E.make_function("", [finish](Engine &E2, Value, std::vector<Value> &x) -> Value {
                (*finish)(E2, arg(x, 0));
                return Value();
            });
            Timer t;
            t.id = E.next_timer++;
            t.at = E.now();
            t.every = 0;
            t.fn = Value(run);
            t.args = {s};
            E.timers.push_back(t);
            return Value();
        });
        Obj *XhrC = make_function("XMLHttpRequest", [xhr_proto](Engine &E, Value, std::vector<Value> &) -> Value {
            Obj *x = E.make(Kind::Plain, xhr_proto);
            E.define(x, "readyState", Value(0));
            E.define(x, "status", Value(0));
            E.define(x, "statusText", Value(""));
            E.define(x, "responseText", Value(""));
            E.define(x, "response", Value(""));
            E.define(x, "responseType", Value(""));
            E.define(x, "responseURL", Value(""));
            E.define(x, "withCredentials", Value(false));
            E.define(x, "timeout", Value(0));
            return Value(x);
        }, 0);
        XhrC->x().keep.push_back(Value(xhr_proto));
        define(XhrC, "prototype", Value(xhr_proto));
        define(xhr_proto, "constructor", Value(XhrC));
        for (auto &kv : std::vector<std::pair<const char *, int>>{{"UNSENT", 0}, {"OPENED", 1}, {"HEADERS_RECEIVED", 2}, {"LOADING", 3}, {"DONE", 4}}) {
            define(XhrC, kv.first, Value(kv.second));
            define(xhr_proto, kv.first, Value(kv.second));
        }
        define(global, "XMLHttpRequest", Value(XhrC));
    }

    // ----- storage: localStorage (kept by the browser for the site) and sessionStorage (this page only) -----
    if (page.storage) {
        Obj *storage_proto = make();
        auto data_of = [](Engine &E, const Value &self) -> Obj * {
            Value d = E.get(self, "__data");
            if (!d.obj()) E.throw_error("TypeError", "Illegal invocation");
            return d.o;
        };
        auto count = [](Engine &E, const Value &self, Obj *d) { self.o->props["length"] = Value((double)E.keys(d).size()); };
        auto keeps = [](Engine &E, const Value &self) { return E.truthy(E.get(self, "__local")); };
        fn(storage_proto, "getItem", 1, [data_of](Engine &E, Value s, std::vector<Value> &a) -> Value {
            Obj *d = data_of(E, s);
            std::string k = E.to_string(arg(a, 0));
            return d->props.count(k) ? d->props[k] : Value::null();
        });
        fn(storage_proto, "setItem", 2, [data_of, count, keeps](Engine &E, Value s, std::vector<Value> &a) -> Value {
            Obj *d = data_of(E, s);
            std::string k = E.to_string(arg(a, 0)), v = E.to_string(arg(a, 1));
            E.account(k.size() + v.size());
            E.define(d, k, Value(v));
            count(E, s, d);
            if (keeps(E, s) && E.page.store) E.page.store(k, &v);
            return Value();
        });
        fn(storage_proto, "removeItem", 1, [data_of, count, keeps](Engine &E, Value s, std::vector<Value> &a) -> Value {
            Obj *d = data_of(E, s);
            std::string k = E.to_string(arg(a, 0));
            E.remove(d, k);
            count(E, s, d);
            if (keeps(E, s) && E.page.store) E.page.store(k, nullptr);
            return Value();
        });
        fn(storage_proto, "clear", 0, [data_of, count, keeps](Engine &E, Value s, std::vector<Value> &) -> Value {
            Obj *d = data_of(E, s);
            d->props.clear();
            d->order.clear();
            count(E, s, d);
            if (keeps(E, s) && E.page.store) E.page.store("", nullptr);
            return Value();
        });
        fn(storage_proto, "key", 1, [data_of](Engine &E, Value s, std::vector<Value> &a) -> Value {
            auto k = E.keys(data_of(E, s));
            long i = to_long(E.to_number(arg(a, 0)));
            return i >= 0 && i < (long)k.size() ? Value(k[(size_t)i]) : Value::null();
        });
        for (int local = 1; local >= 0; local--) {
            Obj *st = make(Kind::Plain, storage_proto);
            Obj *d = make();
            st->props["__data"] = Value(d);
            st->props["__local"] = Value(local == 1);
            if (local)
                for (auto &kv : page.local) define(d, kv.first, Value(kv.second));
            st->props["length"] = Value((double)keys(d).size());
            define(global, local ? "localStorage" : "sessionStorage", Value(st));
        }
    }

    // still absent: WebSocket, EventSource, indexedDB, caches, serviceWorker, RTCPeerConnection, Worker, canvas
    // getContext. typeof gives "undefined" for all of them.
}

}  // namespace js
}  // namespace web
