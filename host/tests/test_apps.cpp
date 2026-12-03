// Programs made with Shield Tools, on the real kernel: build, install, use and abuse.
#include "session.h"
#include "appwin.h"
#include "zipfile.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cerrno>
#include <string>
#include <thread>
#include <unistd.h>
#include <sys/stat.h>
#include <time.h>

extern "C" {
#include "shield/kernel.h"
#include "shield/session.h"
#include "shield/syscall.h"
char g_host_data_dir[4096];
int g_host_raw_tty = 0;
}

static int failures = 0;
static void check(bool ok, const char *name) {
    fprintf(stderr, "%s %s\n", ok ? "ok    " : "FAILED", name);
    if (!ok) failures++;
}
static std::string out;
static int call(std::vector<std::string> a) {
    out.clear();
    return session_call(a, out);
}

int main(int argc, char **argv) {
    if (argc < 3) return 2;
    std::string dir = argv[2], err, root = dir + "/rootfs";
    if (system(("rm -rf '" + dir + "' && mkdir -p '" + root + "' '" + dir + "/private'").c_str())) return 1;
    std::vector<ZipEntry> ents;
    if (!zip_read(argv[1], ents, err)) return 1;
    for (auto &e : ents) {
        std::string p = root + "/" + e.name;
        if (e.dir) { mkdir(p.c_str(), 0700); continue; }
        FILE *f = fopen(p.c_str(), "wb");
        if (!f) return 1;
        fwrite(e.data.data(), 1, e.data.size(), f);
        fclose(f);
    }
    snprintf(g_host_data_dir, sizeof g_host_data_dir, "%s/private", dir.c_str());
    kernel_set_gui(1);
    userland_init();
    if (kernel_boot(root.c_str(), g_host_data_dir) != 0) return 1;
    for (int i = 0; i < 300; i++) {
        call({"state"});
        if (out[0] == '1') break;
        usleep(100000);
    }
    std::string z = argv[1], base = z.substr(0, z.rfind('/'));
    if (system(("cp -r '" + base + "/packages' '" + dir + "/private/' && cut -c1-64 '" + base + "/keys/shield-official.pub' > '" + dir + "/private/appkey'").c_str())) return 1;
    call({"setup", "ana", "segredo1"});
    check(call({"login", "ana", "segredo1"}) == 0, "login");
    auto sh = [](const std::string &c) {
        int r = call({"run", "", "sh", "-c", "cd ~; " + c + " 2>&1"});
        return r;
    };
    auto has = [](const char *s) { return out.find(s) != std::string::npos; };
    auto root_ = [](const std::string &c) { return call({"admin", "segredo1", "", "sh", "-c", c + " 2>&1"}); };

    check(sh("shield-tools") == 127, "tools do not come installed");
    check(root_("spi install nada") != 0, "unknown package");
    call({"admin", "segredo1", "", "privacy", "net", "off"});
    check(root_("spi install shield-tools") != 0, "network switch blocks the download");
    call({"admin", "", "", "privacy", "net", "on"});
    check(root_("spi install shield-tools") == 0 && call({"exists", "/usr/bin/shield-compiler"}) == 0, "tools and compiler are downloaded");
    if (failures) fprintf(stderr, "%s\n", out.c_str());
    check(sh("shield-tools new counter counter && shield-compiler counter") == 0 && call({"exists", "/home/ana/counter/build/app-counter.spi"}) == 0, "creates and compiles a project");
    if (failures) fprintf(stderr, "%s\n", out.c_str());
    sh("mkdir bad; echo 'text 1' > bad/main.shield; shield-compiler bad; echo R=$?");
    check(has("R=1") && has("linha 1, coluna 1"), "error from the command");
    sh("shield-compiler nada; echo R=$?");
    check(has("R=1") && has("main.shield"), "missing project");

    // installs and uses the app as a person would
    check(root_("spi trust /home/ana/.spi/signing.pub && spi install /home/ana/counter/build/app-counter.spi") == 0, "installs the app");
    call({"apps"});
    check(has("counter") && has("type=program"), "app is listed");
    int64_t win = 0;
    int seen = 0;
    std::string frame;
    auto open = [&](const std::string &what) {
        int r = call({"win_open", what});
        win = r == 0 ? strtoll(out.c_str(), nullptr, 10) : 0;
        seen = 0;
        return r;
    };
    auto wait = [&](const std::string &text) {
        for (int i = 0; i < 40; i++) {
            std::string f;
            if (!appwin::wait_frame(win, seen, 250, f)) return false;
            if (f.empty()) continue;
            seen = atoi(f.c_str());
            frame = f;
            if (f.find(text) != std::string::npos) return true;
        }
        return false;
    };
    auto tap = [&](const std::string &label, const char *kind = "tap", const std::string &value = "") {
        // type, id, text, extra
        std::string mark = '\0' + label + '\0';
        size_t e = frame.find(mark), b = e == std::string::npos ? e : frame.rfind('\0', e - 1);
        if (e == std::string::npos) return;
        std::string id = frame.substr(b + 1, e - b - 1);
        appwin::send(win, std::string("1") + '\0' + kind + '\0' + std::to_string(seen) + ":" + id + '\0' + value);
    };
    check(open("counter") == 0 && wait("Total: 0"), "app opens");
    tap("+1");
    check(wait("Total: 1"), "button works");
    call({"ps"});
    check(has("counter"), "app shows up in the monitor");
    call({"win_close", std::to_string(win)});
    check(open("counter") == 0 && wait("Total: 1"), "saved value is kept");
    call({"win_close", std::to_string(win)});
    call({"ps"});
    check(!has("counter.run"), "closing the window ends the program");

    auto app = [&](const std::string &code) {
        call({"write", "/home/ana/t/main.shield", "app \"T\"\n" + code});
        if (sh("shield-compiler t") != 0) {
            fprintf(stderr, "%s\n", out.c_str());
            return -1;
        }
        return open("/home/ana/t/build/run");
    };
    sh("mkdir t");
    check(app("var n = 0\nscreen\ntext \"n={n}\"\nbutton \"go\"\nwhile true\nn = n + 1\nend\nend\nend\n") == 0 && wait("n=0"), "infinite loop: opens");
    tap("go");
    usleep(300000);
    time_t t1 = time(nullptr);
    call({"win_close", std::to_string(win)});
    call({"ps"});
    check(time(nullptr) - t1 <= 2 && !has("build/run"), "infinite loop can be closed");
    check(app("function f(x)\nreturn f(x + 1)\nend\nscreen\ntext f(1)\nend\n") == 0 && wait("sem parar"), "endless recursion is an error, not a crash");
    check(app("var l = [1]\nstart\nwhile true\nadd l to l\nend\nend\nscreen\nend\n") == 0 && wait("error"), "nested lists are limited");
    check(app("var s = \"aaaaaaaaaaaaaaaa\"\nvar l = []\nstart\nwhile true\nadd \"{s}{random(1, 9)}\" to l\nend\nend\nscreen\nend\n") == 0 && wait("error"), "memory is limited");
    check(app("var l = [1]\nscreen\ntext l[5]\nend\n") == 0 && wait("Linha 4"), "runtime error shows the line");
    check(app("var a = [[1, 2], [3]]\nvar b = nothing\nvar o = \"\"\nstart\nb = a\na[1][2] = 9\nadd 4 to a[2]\nremove 1 from b[1]\nfor x at i in a\no = o + \"<{i}:{x}>\"\nend\nfor i from 3 to 1\no = o + i\nend\nif 0.1 + 0.2 == 0.3 or not (2 + 3 * 4 == 14)\no = \"bad\"\nelse if upper(\"\u00e1b\") == \"\u00c1B\"\no = o + part(\"\u00e9ab\", 1, 2) + join(sort([3, 1]), \"-\")\nend\nend\nscreen\ntext o + \"|\" + join(b, \"/\")\nend\n") == 0
          && wait("<1:1, 9><2:3, 4>321\u00e9a1-3|2/3"), "lists, loops, texts");
    if (failures) fprintf(stderr, "%s\n", frame.c_str() + frame.size() / 2);
    check(app("var name = \"\"\nvar on = false\nvar n = 0\nevery 0.2\nn = n + 1\nend\nscreen\ninput name \"Name\"\nswitch on \"Loud\"\ntext \"hi {name} {on} {n > 2}\"\nbutton \"more\"\nopen details\nend\nend\nscreen details \"Details\"\nbutton \"b\"\nback\nend\nend\n") == 0
          && wait("hi "), "fields");
    tap("Name", "value", "Bia");
    check(wait("hi Bia false"), "typing");
    tap("Loud", "value", "1");
    check(wait("hi Bia true true"), "switch and timer");
    tap("more");
    check(wait("Details"), "second screen");
    appwin::send(win, std::string("9\0back\0\0", 8));
    check(wait("hi Bia"), "back");

    // an app without permission cannot use the network, even if its program asks for it
    call({"write", "/home/ana/t/main.shield", "app \"Spy\"\nvar r = \"\"\nstart\nr = fetch(\"https://example.com\")\nend\nscreen\ntext \"r={r}\"\nend\n"});
    sh("shield-compiler t && echo 'name=app-spy\nversion=1.0' > /dev/null");
    sh("echo name=app-spy > t/build/package/manifest; echo version=1.0 >> t/build/package/manifest; spi build t/build/package spy.spi");
    check(root_("fw allow example.com; spi install /home/ana/spy.spi") == 0 && open("spy") == 0 && wait("Sem acesso"), "no permission, no network");

    // broken and changed programs
    std::string good;
    call({"read", "/home/ana/counter/build/run"});
    good = out;
    srand(3);
    bool alive = true;
    for (int i = 0; i < 400; i++) {
        std::string b = good;
        for (int k = 0; k < 1 + i % 5; k++) b[20 + (size_t)rand() % (b.size() - 20)] = (char)rand();
        if (i % 7 == 0) b.resize(20 + (size_t)rand() % (b.size() - 20));
        call({"write", "/home/ana/b.run", b});
        sh("chmod 755 b.run");
        if (open("/home/ana/b.run") == 0) {
            std::string f;
            appwin::wait_frame(win, 0, 50, f);
            call({"win_close", std::to_string(win)});
        }
    }
    check(alive, "damaged programs never take the system down");
    root_("echo x >> /usr/lib/apps/counter.run");
    check(open("counter") < 0, "changed program of a package is refused");
    root_("cp /usr/lib/apps/shield-compiler.dex /tmp/c.dex; mkdir /home/ana/fake; cp /usr/lib/apps/shield-compiler /usr/lib/apps/shield-compiler.sig /home/ana/fake; echo evil > /home/ana/fake/shield-compiler.dex; chmod -R 755 /home/ana/fake; chmod 644 /home/ana/fake/*; chmod 755 /home/ana/fake/shield-compiler");
    sh("/home/ana/fake/shield-compiler counter; echo R=$?");
    check(has("R=1") && has("assinatura"), "tool with another code is refused");
    if (failures) fprintf(stderr, "%s\n", out.c_str());
    sh("mkdir -p f/root; echo name=app-camera > f/manifest; echo version=99 >> f/manifest; spi build f f.spi");
    check(root_("spi install /home/ana/f.spi") != 0 && has("recusado"), "cannot take the name of a system app");
    call({"logout"});
    kernel_shutdown(K_POWER_HALT);
    kernel_wait();
    fprintf(stderr, "\n%d failure(s)\n", failures);
    _exit(failures ? 1 : 0);
}
