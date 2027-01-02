// test_frames: the frames of Véu (browser.cpp) with pages served here, no network. A page with an <iframe> of another
// site: the frame loads and is drawn inside its box, postMessage goes both ways with the right origin, a message to
// the wrong origin is dropped, a tap inside the box reaches the page of the frame, both share the cookies, and a
// hidden frame or the same address twice is not loaded.
#include "../../userland/browser.cpp"
#include <cstdio>
char g_host_data_dir[4096];  // the host side of Shield OS asks for these (nothing here boots the system)
int g_host_raw_tty = 0;

namespace {
int failures = 0, checks = 0;

void check(bool ok, const std::string &what) {
    checks++;
    if (!ok) {
        failures++;
        fprintf(stderr, "FAIL: %s\n", what.c_str());
    }
}

bool has(const std::vector<std::string> &lines, const std::string &s) {
    for (auto &l : lines)
        if (l.find(s) != std::string::npos) return true;
    return false;
}

std::string joined(const std::vector<std::string> &lines) {
    std::string o;
    for (auto &l : lines) o += l + " | ";
    return o;
}

const char *TOP = R"(<!doctype html><title>top</title><body>
<p>Top page</p>
<iframe id=f src="https://widget.example/w" style="width:300px;height:120px"></iframe>
<iframe src="https://widget.example/w" style="width:300px;height:120px"></iframe>
<iframe src="https://hidden.example/h" style="width:1px;height:1px"></iframe>
<script>
window.addEventListener('message', function (e) {
  console.log('top got ' + JSON.stringify(e.data) + ' from ' + e.origin + ' source ' + (e.source === document.getElementById('f').contentWindow));
  if (e.data && e.data.hello) e.source.postMessage({reply: 'oi'}, 'https://widget.example');
});
document.getElementById('f').addEventListener('load', function () { console.log('top frame load'); });
console.log('top doc ' + document.getElementById('f').contentDocument);
</script></body>)";

const char *FRAME = R"(<!doctype html><title>w</title><body>
<p>Inside the frame</p>
<button id=b onclick="console.log('frame click'); document.cookie = 'tapped=1'">Press</button>
<script>
document.cookie = 'w=1';
window.addEventListener('message', function (e) {
  console.log('frame got ' + JSON.stringify(e.data) + ' from ' + e.origin + ' parent ' + (e.source === parent));
});
parent.postMessage({lost: 1}, 'https://evil.example');
parent.postMessage({hello: 1}, 'https://top.example');
console.log('frame in ' + (window.parent !== window) + ' ' + (top === parent));
</script></body>)";

int loads_of(const std::vector<std::string> &log, const std::string &host) {
    int n = 0;
    for (auto &l : log)
        if (l.find(host) != std::string::npos) n++;
    return n;
}
}  // namespace

int main() {
    Browser b;
    b.direct = true;
    b.all_js = true;
    b.width = 800;
    std::vector<std::string> asked;
    b.transport = [&](const Url &u, bool, const std::string &, const std::string &, const std::string &) {
        Response r;
        r.url = u;
        asked.push_back(u.str());
        r.status = 200;
        r.headers.emplace("content-type", "text/html");
        if (u.host == "top.example") r.body = TOP;
        else if (u.host == "widget.example") r.body = FRAME;
        else if (u.host == "hidden.example") r.body = "<p>hidden</p>";
        else r.status = 404;
        return r;
    };
    check(b.load("https://top.example/"), "the page loads");
    // the page shows first: its frames load at the next tick, "Carregando..." in their box meanwhile
    check(b.page.frames.empty() && b.has_timers(), "the frame waits for the next tick");
    bool top_drawn = false, waiting = false;
    for (auto &o : b.page.lay.ops)
        if (o.kind == Op::Text) top_drawn |= o.text.find("Top page") != std::string::npos, waiting |= o.text.find("Carregando") != std::string::npos;
    check(top_drawn && waiting, "the top page is drawn, the box of the frame says it is loading");
    for (int i = 0; i < 5; i++) b.tick();
    b.relayout();

    check(b.page.frames.size() == 1, "one frame: the same address twice loads once, the hidden one not at all (" + std::to_string(b.page.frames.size()) + ")");
    check(loads_of(asked, "widget.example") == 1 && loads_of(asked, "hidden.example") == 0, "what was asked: " + std::to_string(asked.size()));
    if (b.page.frames.empty()) {
        fprintf(stderr, "web frames: %d checks, %d failures\n", checks, failures);
        return 1;
    }
    Browser &f = *b.page.frames.begin()->second;
    const auto &top = b.page.console, &in = f.page.console;
    check(has(top, "top doc null"), "contentDocument of another site is null: " + joined(top));
    check(has(top, "top frame load"), "the iframe gets load: " + joined(top));
    check(has(in, "frame in true true"), "parent and top in the frame: " + joined(in));
    check(has(top, "top got {\"hello\":1} from https://widget.example source true"), "the page gets the message of the frame: " + joined(top));
    check(!has(top, "lost"), "a message to another origin is dropped: " + joined(top));
    check(has(in, "frame got {\"reply\":\"oi\"} from https://top.example parent true"), "the frame gets the answer: " + joined(in));

    // drawn inside its box
    bool inside = false;
    for (auto &o : b.page.lay.ops)
        if (o.kind == Op::Text && o.text.find("Inside the frame") != std::string::npos) inside = true;
    check(inside, "the text of the frame is drawn in the page");
    const Hit *box = nullptr, *button = nullptr;
    for (auto &h : b.page.lay.hits)
        if (h.node && h.node->is("iframe") && f.frame_node == h.node) box = &h;
    for (auto &h : f.page.lay.hits)
        if (h.node && h.node->is("button")) button = &h;
    check(box && button, "the box of the frame and its button");
    if (box && button) {
        b.tap(box->x + button->x + button->w / 2, box->y + button->y + button->h / 2);
        for (int i = 0; i < 3; i++) b.tick();
        check(has(f.page.console, "frame click"), "a tap in the box reaches the button of the frame: " + joined(f.page.console));
    }
    // one jar of cookies for the page and its frames
    check(&f.jar() == &b.jar(), "the frame keeps its cookies in the jar of the tab");
    std::string cookies = b.jar().header(f.page.first_party, f.page.u);
    check(cookies.find("w=1") != std::string::npos && cookies.find("tapped=1") != std::string::npos, "the cookies of the frame: " + cookies);

    // a long script: page.slow reaches the progress of the tab now and then (the window shows its bar and reads the
    // X), and a page that works by itself (a timer that fetches) keeps its drawing between the ticks
    Browser w;
    w.direct = true;
    w.all_js = true;
    w.width = 400;
    w.transport = [&](const Url &u, bool, const std::string &, const std::string &, const std::string &) {
        Response r;
        r.url = u;
        r.status = 200;
        r.headers.emplace("content-type", u.path == "/data" ? "application/json" : "text/html");
        r.body = u.path == "/data" ? "{}" : R"(<!doctype html><body><p>Busy page</p><script>
var x = 0; for (var i = 0; i < 3000000; i++) x += i;
var n = 0; setInterval(function () { fetch('/data').then(function () { n++; }); }, 100);
</script></body>)";
        return r;
    };
    int progress = 0;
    w.progress = [&](const std::string &) { progress++; };
    check(w.load("https://busy.example/"), "the busy page loads");
    check(progress >= 2, "a long script tells its progress: " + std::to_string(progress));
    w.progress = nullptr;
    bool still = true;
    for (int i = 0; i < 6; i++) {
        w.tick();
        bool drawn = false;
        for (auto &o : w.page.lay.ops) drawn |= o.kind == Op::Text && o.text.find("Busy page") != std::string::npos;
        still &= drawn;
    }
    check(still, "the page stays drawn while its timers fetch");

    fprintf(stderr, "web frames: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
