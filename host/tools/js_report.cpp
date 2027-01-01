// js_report: runs the scripts of a web page in Véu's JavaScript engine, on a Linux computer, and counts what breaks
// them, the most frequent first. Only for the CI (informational): it shows what the engine still lacks on sites
// like Instagram and Facebook. The page, the scripts and what they ask with fetch/XMLHttpRequest come by curl
// (the host version of Shield OS has no TLS); inside Shield OS, the same is "sxweb --js-report address".
#include "web/dom.h"
#include "web/js/js.h"
#include "web/net.h"
#include "web/text.h"

#include <algorithm>
#include <cstdio>
#include <map>
#include <string>
#include <vector>

using namespace web;

static const char *UA = "Mozilla/5.0 (Windows NT 10.0; rv:140.0) Gecko/20100101 Firefox/140.0";  // Véu's
static int requests = 0;
static bool page_asked = false;  // the first request is the page: asked like Firefox asks a page

static std::string quote(const std::string &s) {
    std::string o = "'";
    for (char c : s) o += c == '\'' ? std::string("'\\''") : std::string(1, c);
    return o + "'";
}

// GET (or another method) with curl: status and body; false when it did not answer
static bool download(const std::string &url, std::string &body, int &status, const std::string &method = "GET", const std::string &data = "",
                     const std::string &ctype = "") {
    if (++requests > 400 || (url.compare(0, 7, "http://") != 0 && url.compare(0, 8, "https://") != 0)) return false;
    std::string cmd = "curl -sL --compressed --max-time 20 --max-filesize 8000000 -A " + quote(UA) + " -X " + quote(method) +
                      " -H 'Accept: text/html,application/xhtml+xml,*/*;q=0.8' -H 'Accept-Language: en-US,en;q=0.5'";
    if (!data.empty()) cmd += " --data-binary " + quote(data);
    if (!ctype.empty()) cmd += " -H " + quote("Content-Type: " + ctype);
    if (!page_asked) {
        page_asked = true;
        cmd += " -H 'Upgrade-Insecure-Requests: 1' -H 'Sec-Fetch-Dest: document' -H 'Sec-Fetch-Mode: navigate' -H 'Sec-Fetch-Site: none' -H 'Sec-Fetch-User: ?1'";
    }
    cmd += " -w '\\n%{http_code}' " + quote(url) + " 2>/dev/null";
    FILE *p = popen(cmd.c_str(), "r");
    if (!p) return false;
    body.clear();
    char buf[65536];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, p)) > 0) body.append(buf, n);
    pclose(p);
    size_t nl = body.rfind('\n');
    if (nl == std::string::npos) return false;
    status = atoi(body.c_str() + nl + 1);
    body.resize(nl);
    return status > 0;
}

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "uso: js_report endereço\n");
        return 2;
    }
    std::string url = argv[1], html;
    int status = 0;
    printf("Relatório do JavaScript: %s\n", url.c_str());
    if (!download(url, html, status) || status != 200) {
        printf("a página não abriu (HTTP %d)\n", status);
        return 1;
    }
    auto doc = parse_html(html);
    Url base = parse_url(url);
    std::vector<std::string> console;
    js::Page pg;
    pg.doc = doc.get();
    pg.url = url;
    pg.log = [&](const std::string &s) {
        if (console.size() < 2000) console.push_back(s);
    };
    pg.resolve = [&](const std::string &s) {
        Url r = parse_url(s, &base);
        return r.valid ? r.str() : s;
    };
    size_t asked = 0, modules_loaded = 0;
    pg.fetch = [&](Request &q) {
        asked++;
        Response r;
        int st = 0;
        if (!download(q.url.str(false), r.body, st, q.method, q.body, q.content_type)) {
            r.error = "net";
            return r;
        }
        r.status = st;
        r.url = q.url;
        return r;
    };
    pg.load_module = [&](const std::string &m, std::string &code) {
        int st = 0;
        bool ok = download(m, code, st) && st == 200;
        modules_loaded += ok;
        return ok;
    };
    std::string jar;
    pg.cookie_get = [&] { return jar; };
    pg.cookie_set = [&](const std::string &c) { jar += (jar.empty() ? "" : "; ") + c.substr(0, c.find(';')); };
    pg.storage = true;
    js::Engine e(pg);
    if (getenv("JS_CAUGHT")) e.trace_caught = atoi(getenv("JS_CAUGHT"));  // also what the scripts caught (try/catch)
    auto count_nodes = [&] {
        size_t n = 0;
        walk(doc->root, [&](Node *) {
            n++;
            return true;
        });
        return n;
    };
    const size_t nodes_before = count_nodes();
    size_t biggest = 0;
    std::vector<Node *> scripts, modules;
    walk(doc->root, [&](Node *n) {
        if (n->is("script")) {
            std::string t = lower(n->get("type"));
            if (t == "module") modules.push_back(n);
            else if ((t.empty() || t.find("javascript") != std::string::npos) && !n->has("nomodule")) scripts.push_back(n);
        }
        return true;
    });
    size_t classic = scripts.size(), external = 0, failed_download = 0, ok_runs = 0;
    scripts.insert(scripts.end(), modules.begin(), modules.end());
    for (Node *n : scripts) {
        bool module = lower(n->get("type")) == "module";
        std::string code, name = "inline";
        if (n->has("src")) {
            external++;
            Url su = parse_url(n->get("src"), &base);
            int st = 0;
            std::string mime;
            if (su.valid && su.scheme == "data") {  // the script inside the address (Instagram sends most of them so)
                if (!decode_data_url(su, mime, code)) {
                    failed_download++;
                    continue;
                }
            } else if (!su.valid || !download(su.str(false), code, st) || st != 200) {
                failed_download++;
                continue;
            }
            name = su.str(false);
        } else code = n->text_content();
        biggest = std::max(biggest, code.size());
        std::string error;
        bool ok = module ? e.run_module(code, name == "inline" ? url : name, e.make(), &error) : e.run(code, name, &error);
        ok_runs += ok;
        e.collect();
    }
    e.dispatch(doc->root, "DOMContentLoaded");
    e.dispatch(nullptr, "load", false);
    for (int i = 1; i <= 5; i++) e.run_timers(e.now() + 1000 * i);
    printf("scripts: %zu (%zu módulos, %zu de arquivos, %zu não baixaram), rodaram sem erro: %zu\n", classic + modules.size(), modules.size(), external,
           failed_download, ok_runs);
    printf("pedidos dos scripts (fetch/XMLHttpRequest): %zu; módulos importados: %zu\n", asked, modules_loaded);
    const size_t nodes_after = count_nodes();
    printf("nós da página: %zu antes dos scripts, %zu depois (%+ld criados pelos scripts); maior script: %zu KB; funções paradas em await/yield: %zu\n",
           nodes_before, nodes_after, (long)nodes_after - (long)nodes_before, biggest / 1024, e.coroutines());
    std::map<std::string, int> errors, missing;
    std::map<std::string, std::string> where;
    for (auto &line : console) {
        size_t at = std::string::npos;
        for (const char *kind : {"SyntaxError: ", "ReferenceError: ", "TypeError: ", "RangeError: ", "Error: ", "Uncaught ", "stopped ("}) {
            size_t k = line.find(kind);
            if (k != std::string::npos && k < at) at = k;
        }
        if (at == std::string::npos) continue;
        std::string what = line.substr(at);
        if (!errors.count(what)) where[what] = line.substr(0, at);  // the script and the line of the first time
        errors[what]++;
        size_t nd = what.find(" is not defined");
        if (what.compare(0, 16, "ReferenceError: ") == 0 && nd != std::string::npos) missing[what.substr(16, nd - 16)]++;
        size_t nf = what.find(" is not a function");
        if (what.compare(0, 11, "TypeError: ") == 0 && nf != std::string::npos) missing[what.substr(11, nf - 11) + "()"]++;
    }
    auto sorted = [](const std::map<std::string, int> &m) {
        std::vector<std::pair<int, std::string>> v;
        for (auto &kv : m) v.push_back({kv.second, kv.first});
        std::sort(v.begin(), v.end(), [](const std::pair<int, std::string> &x, const std::pair<int, std::string> &y) { return x.first != y.first ? x.first > y.first : x.second < y.second; });
        return v;
    };
    printf("\nerros: %zu\n", errors.size());
    for (auto &x : sorted(errors)) {
        printf("  %3d×  %s\n", x.first, x.second.substr(0, 200).c_str());
        if (!where[x.second].empty()) printf("        em %s\n", where[x.second].substr(0, 200).c_str());
    }
    if (!missing.empty()) {
        printf("\no que falta (nomes):\n");
        for (auto &m : sorted(missing)) printf("  %3d×  %s\n", m.first, m.second.c_str());
    }
    std::string text = dump_text(*doc, 78).text;
    printf("\ntexto da página depois dos scripts: %zu caracteres\n%s\n", text.size(), text.substr(0, 600).c_str());
    // one line to compare one run with another (the CI keeps it)
    printf("\nRESUMO scripts=%zu sem_erro=%zu erros=%zu nos_antes=%zu nos_depois=%zu texto=%zu pedidos=%zu\n", classic + modules.size(), ok_runs, errors.size(),
           nodes_before, nodes_after, text.size(), asked);
    return 0;
}
