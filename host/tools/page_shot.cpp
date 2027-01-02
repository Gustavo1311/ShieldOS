// page_shot: opens a web page with Véu's own code (browser.cpp: HTML, CSS, JavaScript, images, layout) on a Linux
// computer and saves a PNG of what Véu would draw, with a report: the size of the page, its text, the pictures that
// failed and what the scripts broke. Only for the CI (informational), to see sites like DuckDuckGo, Instagram and
// Facebook as Véu sees them. Everything comes by curl (the host version of Shield OS has no TLS); text is drawn as
// bars of its color, as wide as it measures.
//   page_shot https://duckduckgo.com/ out.png [width]
#include <thread>
#include <chrono>
#include "../../userland/browser.cpp"

#include <zlib.h>

#include <cstdio>
#include <fstream>
#include <sstream>
#include <unistd.h>

char g_host_data_dir[4096];  // the host side of Shield OS asks for these (nothing here boots the system)
int g_host_raw_tty = 0;

namespace {

const char *SHOT_UA = "Mozilla/5.0 (Windows NT 10.0; rv:140.0) Gecko/20100101 Firefox/140.0";  // Véu's
int shot_requests = 0;
std::map<std::string, std::string> shot_cookies;  // host -> "a=b; c=d" (enough for a first visit)

std::string shell_quote(const std::string &s) {
    std::string o = "'";
    for (char c : s) o += c == '\'' ? std::string("'\\''") : std::string(1, c);
    return o + "'";
}

// one request by curl, redirects followed by curl; the headers of the last answer
Response by_curl(const Url &u, bool top, const std::string &method, const std::string &body, const std::string &ctype) {
    Response r;
    r.url = u;
    if (u.scheme == "file") {  // a page of this computer, for trying things out
        std::ifstream f(url_decode(u.path, false), std::ios::binary);
        if (!f) {
            r.error = "file";
            return r;
        }
        std::stringstream ss;
        ss << f.rdbuf();
        r.body = ss.str();
        r.status = 200;
        std::string p = lower(u.path);
        r.headers.emplace("content-type", u::ends_with(p, ".html") || u::ends_with(p, ".htm") ? "text/html" : u::ends_with(p, ".css") ? "text/css" : "application/octet-stream");
        return r;
    }
    if (++shot_requests > 500 || !u.http()) {
        r.error = "net";
        return r;
    }
    char hdr[] = "/tmp/page_shot_hXXXXXX", out[] = "/tmp/page_shot_bXXXXXX", jar[] = "/tmp/page_shot_cXXXXXX";
    int a = mkstemp(hdr), b = mkstemp(out);
    static std::string jar_path;
    if (jar_path.empty()) {
        int c = mkstemp(jar);
        if (c >= 0) close(c), jar_path = jar;
    }
    if (a < 0 || b < 0) {
        r.error = "net";
        return r;
    }
    close(a), close(b);
    std::string cmd = "curl -s -L --compressed --max-time 25 --max-filesize 8000000 -A " + shell_quote(SHOT_UA) + " -X " + shell_quote(method) +
                      " -b " + shell_quote(jar_path) + " -c " + shell_quote(jar_path) + " -D " + shell_quote(hdr) + " -o " + shell_quote(out) +
                      " -H 'Accept-Language: en-US,en;q=0.5'";
    if (top)
        cmd += " -H 'Accept: text/html,application/xhtml+xml,application/xml;q=0.9,*/*;q=0.8' -H 'Upgrade-Insecure-Requests: 1' -H 'Sec-Fetch-Dest: document' "
               "-H 'Sec-Fetch-Mode: navigate' -H 'Sec-Fetch-Site: none'";
    else cmd += " -H 'Accept: */*'";
    if (!body.empty() || method == "POST") cmd += " --data-binary " + shell_quote(body);
    if (!ctype.empty()) cmd += " -H " + shell_quote("Content-Type: " + ctype);
    cmd += " -w '%{http_code} %{url_effective}' " + shell_quote(u.str(false)) + " 2>/dev/null";
    FILE *p = popen(cmd.c_str(), "r");
    std::string status;
    if (p) {
        char buf[4096];
        size_t n;
        while ((n = fread(buf, 1, sizeof buf, p)) > 0) status.append(buf, n);
        pclose(p);
    }
    auto slurp = [](const char *path) {
        std::ifstream f(path, std::ios::binary);
        std::stringstream ss;
        ss << f.rdbuf();
        return ss.str();
    };
    r.body = slurp(out);
    std::string headers = slurp(hdr);
    unlink(hdr), unlink(out);
    r.status = atoi(status.c_str());
    size_t sp = status.find(' ');
    if (sp != std::string::npos) {
        Url eff = parse_url(status.substr(sp + 1));
        if (eff.valid) r.url = eff;
    }
    if (r.status == 0) {
        r.error = "net";
        return r;
    }
    // the headers of the last answer (after the redirects)
    size_t last = headers.rfind("\r\n\r\nHTTP/");
    if (last != std::string::npos) headers = headers.substr(last + 4);
    std::istringstream hs(headers);
    std::string line;
    while (std::getline(hs, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        size_t c = line.find(':');
        if (c == std::string::npos || line.compare(0, 5, "HTTP/") == 0) continue;
        r.headers.emplace(lower(trim(line.substr(0, c))), trim(line.substr(c + 1)));
    }
    return r;
}

// ---------- a PNG of the drawing ----------

struct Shot {
    int w, h;
    std::vector<uint8_t> px;  // RGB
    Shot(int ww, int hh) : w(ww), h(hh), px((size_t)ww * hh * 3, 255) {}
    void blend(int x, int y, uint32_t argb) {
        if (x < 0 || y < 0 || x >= w || y >= h) return;
        unsigned a = argb >> 24;
        if (!a) return;
        uint8_t *p = &px[((size_t)y * w + x) * 3];
        uint8_t c[3] = {(uint8_t)(argb >> 16), (uint8_t)(argb >> 8), (uint8_t)argb};
        for (int k = 0; k < 3; k++) p[k] = (uint8_t)((c[k] * a + p[k] * (255 - a)) / 255);
    }
    void rect(float fx, float fy, float fw, float fh, uint32_t argb) {
        int x0 = std::max(0, (int)std::lround(fx)), y0 = std::max(0, (int)std::lround(fy));
        int x1 = std::min(w, (int)std::lround(fx + fw)), y1 = std::min(h, (int)std::lround(fy + fh));
        for (int y = y0; y < y1; y++)
            for (int x = x0; x < x1; x++) blend(x, y, argb);
    }
    void frame(float x, float y, float fw, float fh, uint32_t argb) {
        rect(x, y, fw, 1, argb), rect(x, y + fh - 1, fw, 1, argb), rect(x, y, 1, fh, argb), rect(x + fw - 1, y, 1, fh, argb);
    }
    void image(float fx, float fy, float fw, float fh, const Image &im) {
        if (im.w <= 0 || im.h <= 0 || fw < 1 || fh < 1) return;
        int x0 = std::max(0, (int)std::lround(fx)), y0 = std::max(0, (int)std::lround(fy));
        int x1 = std::min(w, (int)std::lround(fx + fw)), y1 = std::min(h, (int)std::lround(fy + fh));
        for (int y = y0; y < y1; y++)
            for (int x = x0; x < x1; x++) {
                int sx = std::min(im.w - 1, (int)((x - fx) / fw * im.w)), sy = std::min(im.h - 1, (int)((y - fy) / fh * im.h));
                const uint8_t *s = &im.rgba[((size_t)sy * im.w + sx) * 4];
                blend(x, y, (uint32_t)s[3] << 24 | (uint32_t)s[0] << 16 | (uint32_t)s[1] << 8 | s[2]);
            }
    }
    bool save(const std::string &path) const {
        auto put32 = [](std::string &s, uint32_t v) {
            for (int i = 3; i >= 0; i--) s += (char)(v >> (8 * i));
        };
        auto chunk = [&](std::string &o, const char *t, const std::string &d) {
            put32(o, (uint32_t)d.size());
            std::string c = std::string(t) + d;
            o += c;
            put32(o, (uint32_t)crc32(0, (const Bytef *)c.data(), (uInt)c.size()));
        };
        std::string raw;
        for (int y = 0; y < h; y++) {
            raw += '\0';
            raw.append((const char *)&px[(size_t)y * w * 3], (size_t)w * 3);
        }
        uLongf n = compressBound(raw.size());
        std::string z(n, '\0');
        compress2((Bytef *)&z[0], &n, (const Bytef *)raw.data(), raw.size(), 6);
        z.resize(n);
        std::string o = "\x89PNG\r\n\x1a\n", ih;
        put32(ih, (uint32_t)w), put32(ih, (uint32_t)h);
        ih += std::string("\x08\x02\x00\x00\x00", 5);
        chunk(o, "IHDR", ih), chunk(o, "IDAT", z), chunk(o, "IEND", "");
        std::ofstream f(path, std::ios::binary);
        f << o;
        return (bool)f;
    }
};

int shot(const std::string &address, const std::string &png, int width) {
    Browser b;
    b.transport = by_curl;
    b.direct = true;
    b.all_js = true;
    b.images_all = true;
    b.width = (float)width;
    if (getenv("NO_FALLBACK")) b.fallbacks = 2;  // the page itself, not its version without scripts
    int dumped = 0;
    b.on_code = [&](const std::string &name, std::string &code) {  // DUMP_JS=dir: every script, numbered
        if (!getenv("DUMP_JS")) return;
        std::string mine = std::string(getenv("DUMP_JS")) + "/use-" + std::to_string(dumped + 1) + ".js";  // a version to run instead
        if (FILE *in = fopen(mine.c_str(), "rb")) {
            std::string c;
            char buf[65536];
            size_t k;
            while ((k = fread(buf, 1, sizeof buf, in)) > 0) c.append(buf, k);
            fclose(in);
            code = c;
        }
        std::string f = std::string(getenv("DUMP_JS")) + "/" + std::to_string(++dumped) + ".js";
        if (FILE *o = fopen(f.c_str(), "wb")) {
            fwrite(code.data(), 1, code.size(), o);
            fclose(o);
        }
        static auto t0 = std::chrono::steady_clock::now();
        printf("script %d: %s (%ld ms)\n", dumped, name.c_str(), (long)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count());
    };
    b.on_script = [&](js::Engine &e) {
        if (getenv("JS_CAUGHT")) e.trace_caught = atoi(getenv("JS_CAUGHT"));
    };
    bool ok = b.load(address);
    // a few seconds of timers and answers, as the window does: scripts the page added run, and it may move on
    int seconds = getenv("SECONDS_RUN") ? atoi(getenv("SECONDS_RUN")) : 10;
    {  // in real time, as the window does: the frames and the page answer each other within their time-outs
        auto t0 = std::chrono::steady_clock::now();
        while (b.page.js && std::chrono::steady_clock::now() - t0 < std::chrono::seconds(seconds)) {
            long next = b.tick();
            std::this_thread::sleep_for(std::chrono::milliseconds(next < 0 ? 50 : std::min(50L, std::max(1L, next))));
        }
    }
    if (b.page.js) b.restyle();
    printf("Página: %s\n", b.page.url.c_str());
    if (!ok || !b.page.doc) {
        printf("não abriu: %s\n%s\n", b.error_title.c_str(), b.error_text.c_str());
        return 1;
    }
    b.load_all_images();
    b.relayout();
    const LayoutResult &lay = b.page.lay;
    int H = std::max(1, std::min(12000, (int)std::ceil(lay.height)));
    printf("tamanho: %d x %.0f, %zu coisas desenhadas, %zu áreas de toque%s\n", width, lay.height, lay.ops.size(), lay.hits.size(),
           lay.truncated ? " (cortado)" : "");
    std::map<int, const Picture *> by_id;
    int loaded = 0, failed = 0;
    std::vector<std::string> failures;
    for (auto &kv : b.page.pictures) {
        if (kv.second.loaded && kv.second.id >= 0) by_id[kv.second.id] = &kv.second;
        if (kv.first.find('\x1f') != std::string::npos) continue;  // painted backgrounds and drawings
        if (kv.second.loaded) loaded++;
        else if (kv.second.failed) failed++, failures.push_back(kv.first);
    }
    printf("imagens: %d carregadas, %d falharam\n", loaded, failed);
    for (size_t i = 0; i < failures.size() && i < 20; i++) printf("  falhou: %s\n", failures[i].substr(0, 160).c_str());
    Shot s(width, H);
    int texts = 0, images = 0, fields = 0, missing = 0;
    for (const Op &o : lay.ops) {
        switch (o.kind) {
            case Op::Rect: s.rect(o.x, o.y, o.w, o.h, o.color); break;
            case Op::Text: {
                float hgt = o.size * 0.62f;  // the body of the letters, over the baseline
                s.rect(o.x, o.y - hgt, std::max(1.f, o.w), hgt, (o.color & 0xFFFFFF) | 0xB0000000);
                texts++;
                break;
            }
            case Op::Image: {
                auto it = by_id.find(o.id);
                if (it != by_id.end()) s.image(o.x, o.y, o.w, o.h, it->second->img), images++;
                else s.frame(o.x, o.y, o.w, o.h, 0xFFFF00FF), missing++;
                break;
            }
            case Op::Field:
                s.rect(o.x, o.y, o.w, o.h, 0xFFFFFFFF);
                s.frame(o.x, o.y, o.w, o.h, 0xFF4A90E2);
                fields++;
                break;
        }
    }
    printf("desenho: %d textos, %d imagens (%d sem a imagem), %d campos\n", texts, images, missing, fields);
    // texts drawn over other texts (a label under its field's text, two lines on the same place): a layout error
    {
        std::vector<const Op *> ts;
        for (const Op &o : lay.ops)
            if (o.kind == Op::Text && o.w > 1 && !trim(o.text).empty()) ts.push_back(&o);
        int over = 0;
        for (size_t i = 0; i < ts.size() && i < 3000; i++)
            for (size_t j = i + 1; j < ts.size() && j < 3000; j++) {
                const Op &a = *ts[i], &c = *ts[j];
                float ox = std::min(a.x + a.w, c.x + c.w) - std::max(a.x, c.x);
                float oy = std::min(a.y, c.y) - std::max(a.y - a.size * 0.7f, c.y - c.size * 0.7f);
                if (ox > 2 && oy > std::min(a.size, c.size) * 0.3f) {
                    over++;
                    if (getenv("DUMP_OPS")) printf("  sobre: \"%s\" e \"%s\"\n", a.text.substr(0, 40).c_str(), c.text.substr(0, 40).c_str());
                }
            }
        printf("textos sobrepostos: %d\n", over);
    }
    if (getenv("DUMP_OPS"))  // DUMP_OPS=1: what is drawn, where
        for (const Op &o : lay.ops) {
            const char *k = o.kind == Op::Rect ? "R" : o.kind == Op::Text ? "T" : o.kind == Op::Image ? "I" : "F";
            printf("  %s %.0f,%.0f %.0fx%.0f %08X %s\n", k, o.x, o.y, o.w, o.kind == Op::Text ? o.size : o.h, o.color, o.text.substr(0, 50).c_str());
        }
    size_t errors = 0;
    for (auto &line : b.page.console)
        if (line.find("Error") != std::string::npos || line.find("stopped (") != std::string::npos) errors++;
    printf("scripts: %zu linhas no console, %zu erros\n", b.page.console.size(), errors);
    if (getenv("CONSOLE"))  // the lines themselves
        for (size_t i = 0; i < b.page.console.size() && i < 2000; i++) printf("  console: %s\n", b.page.console[i].substr(0, 300).c_str());
    if (getenv("EVAL_TOP") && b.page.js) {  // EVAL_TOP=code: what it gives in the page (debugging)
        try {
            js::Value v = b.page.js->eval_code(getenv("EVAL_TOP"));
            printf("eval: %s\n", b.page.js->to_string(v).substr(0, 20000).c_str());
        } catch (...) {
            printf("eval: (erro)\n");
        }
    }
    for (auto &kv : b.page.frames) {  // the frames of the page
        const Browser &f = *kv.second;
        printf("quadro: %s (%.0f de largura, %zu coisas desenhadas, %zu linhas no console)\n", f.page.url.substr(0, 200).c_str(), f.width, f.page.lay.ops.size(), f.page.console.size());
        if (getenv("CONSOLE"))
            for (size_t i = 0; i < f.page.console.size() && i < 2000; i++) printf("    console: %s\n", f.page.console[i].substr(0, 300).c_str());
        if (getenv("EVAL_FRAME") && f.page.js) {  // EVAL_FRAME=code: what it gives in the frame (debugging)
            try {
                js::Value v = f.page.js->eval_code(getenv("EVAL_FRAME"));
                printf("    eval: %s\n", f.page.js->to_string(v).substr(0, 20000).c_str());
            } catch (...) {
                printf("    eval: (erro)\n");
            }
        }
        if (f.page.doc) {
            std::string t = trim(dump_text(*f.page.doc, 78).text);
            printf("    texto do quadro: %zu caracteres\n%s\n", t.size(), t.substr(0, 600).c_str());
        }
    }
    std::string text = trim(dump_text(*b.page.doc, 78).text);
    printf("texto: %zu caracteres\n%s\n", text.size(), text.substr(0, 800).c_str());
    if (!s.save(png)) {
        printf("não gravou %s\n", png.c_str());
        return 1;
    }
    return 0;
}

}  // namespace

int main(int argc, char **argv) {
    if (argc < 3) {
        fprintf(stderr, "uso: page_shot endereço saída.png [largura]\n");
        return 2;
    }
    return shot(argv[1], argv[2], argc > 3 ? atoi(argv[3]) : 412);
}
