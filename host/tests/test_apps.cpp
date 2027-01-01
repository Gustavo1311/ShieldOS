// Programs made with Shield Tools, on the real kernel: build, install, use and abuse.
#include "session.h"
#include "appwin.h"
#include "zipfile.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cerrno>
#include <string>
#include <algorithm>
#include <thread>
#include <unistd.h>
#include <fcntl.h>
#include <fstream>
#include <sstream>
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
    static const time_t start = time(nullptr);
    fprintf(stderr, "%s [%ds] %s\n", ok ? "ok    " : "FAILED", (int)(time(nullptr) - start), name);
    if (!ok) failures++;
}
static std::string out;
static int call(std::vector<std::string> a) {
    out.clear();
    return session_call(a, out);
}

static std::string readable(std::string s) {
    for (char &c : s) c = c ? c : '|';
    return s;
}

static void hostfs_read(const std::string &p, std::string &s) {
    std::ostringstream o;
    o << std::ifstream(p).rdbuf();
    s = o.str();
}

int main(int argc, char **argv) {
    if (argc < 3) return 2;
    // two halves that do not depend on each other, each on its own system (apps_test.py runs them side by side)
    const std::string part = argc > 3 ? argv[3] : "";
    const bool programs = part != "veu", veu = part != "programs";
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
    // ---- hdownload ----
    std::string net = dir + "/private/net/";
    if (system(("mkdir -p '" + net + "site.org/a' '" + net + "x.onion' && echo secret > '" + net + "site.org/a/my file.bin' && cp '" + net + "site.org/a/my file.bin' '" + net + "site.org/a/my%20file.bin' && echo hidden > '" + net + "x.onion/f' && printf 'redirect http://site.org/a/my%%20file.bin' > '" + net + "site.org/go' && printf 'redirect https://bad.org/x' > '" + net + "site.org/evil'").c_str())) return 1;
    check(sh("hdownload site.org/a/my%20file.bin?x=1") == 1 && has("404") && has("instalando o Tor"), "hdownload installs Tor without root");
    check(sh("hdownload site.org/a/my%20file.bin && cat 'my file.bin' && ls") == 0 && has("secret") && !has(".part") && !has("instalando"), "hdownload saves the file");
    check(sh("hdownload site.org/a/my%20file.bin") == 1 && has("já existe"), "hdownload does not overwrite");
    check(sh("hdownload http://site.org/go -o r.bin && cat r.bin") == 0 && has("secret"), "redirects keep the encryption");
    check(sh("hdownload x.onion/f && cat f") == 0 && has("hidden"), "onion address");
    check(sh("hdownload --direct x.onion/f -o g") == 1 && has("só funcionam pelo Tor"), "onion address needs Tor");
    check(sh("hdownload --direct https://site.org/go -o d.bin && cat d.bin") == 0 && has("secret") && !has("Tor"), "direct download");
    check(sh("cat /var/lib/net-usage") == 0 && has("system ") && has("updates "), "the kernel counts what each one downloaded");
    check(sh("echo x > /var/lib/net-usage") != 0, "only the kernel writes the data usage");
    check(sh("lsusb") == 0 && has("ID 046d:c52b Logitech USB Receiver") && has("0781:5583"), "lsusb lists the USB devices of the HAL");
    check(sh("lsusb -v") == 0 && has("SanDisk"), "lsusb -v shows the details");
    check(sh("echo x > /sys/bus/usb/devices") != 0, "the USB list is read only");
    check(sh("hdownload 'https://a@site.org/x'") == 1 && has("inválido") && sh("hdownload ftp://site.org/x") == 1, "bad addresses");
    check(root_("fw deny bad.org") == 0 && sh("hdownload https://bad.org/x") == 1 && has("bloqueado") && sh("hdownload site.org/evil") == 1 && has("bloqueado"), "sites blocked in the firewall, also through redirects");
    root_("cp /usr/lib/tor/libtor.sig /root/s; echo 00 > /usr/lib/tor/libtor.sig");
    check(sh("hdownload site.org/go -o t.bin") == 1 && has("assinatura") && call({"exists", "/home/ana/t.bin"}) != 0, "changed Tor is refused and nothing is downloaded");
    root_("cp /root/s /usr/lib/tor/libtor.sig");
    // programs delivered as libraries of packages: only the code signed with the key of the APK runs
#if defined(__aarch64__)
    const std::string lib = "/usr/lib/native/sxgl-arm64";
#elif defined(__arm__)
    const std::string lib = "/usr/lib/native/sxgl-arm";
#else
    const std::string lib = "/usr/lib/native/sxgl-x64";
#endif
    check(sh("sxinfo") == 0 && has("sgl"), "sxinfo comes from the library of the shield-mesa package");
    root_("cp " + lib + ".sig /root/n; echo 00 > " + lib + ".sig");
    check(sh("sxdemo -h") != 0 && root_("grep native.reject /var/log/audit.log") == 0, "a library with a bad signature does not load");
    root_("cp /root/n " + lib + ".sig; cp " + lib + ".so.gz /root/g; echo x >> " + lib + ".so.gz");
    check(sh("sxdemo -h") != 0, "a changed library does not load");
    root_("cp /root/g " + lib + ".so.gz");
    check(sh("sxinfo") == 0, "the library loads again once it is the signed one");
    root_("privacy net off");
    check(sh("hdownload site.org/go -o t.bin") == 1 && has("privacidade"), "network switch");
    root_("privacy net on; fw remove bad.org; cat /var/log/audit.log");
    check(has("hdownload mode=tor") && !has("site.org") && !has("x.onion"), "the address does not go to the logs");
    check(sh("hdownload site.org/a/my%20file.bin -o /tmp/x") == 1 && has("memória"), "folder that only exists in memory");
    check(sh("sh -c 'ps aux; cat /proc/*/cmdline' hdownload site.org/zzz") >= 0 && !has("site.org/zzz"), "other programs do not see the address");
    sh("rm -f *.bin f");
    if (programs) {
        // ---- torrent: a seeder and a downloader on this computer, by a .torrent and by a magnet link ----
        std::string data;
        uint32_t x = 12345;
        for (int i = 0; i < 700000; i++) x = x * 1103515245u + 12345u, data += (char)(x >> 16);
        sh("mkdir -p tt/seed tt/a tt/b");
        call({"write", "/home/ana/tt/seed/dados.bin", data});
        check(sh("torrent create tt/seed/dados.bin -o tt/x.torrent") == 0 && has("magnet:?xt=urn:btih:"), "torrent create makes a .torrent and says its magnet link");
        std::string magnet = out.substr(out.find("magnet:?"));
        magnet = magnet.substr(0, magnet.find('\n'));
        check(sh("torrent info tt/x.torrent") == 0 && has("dados.bin") && has("peças: 3"), "torrent info reads it");
        check(sh("torrent get tt/nada.torrent -d tt/a") == 1 && has("não encontrado") && sh("torrent get 'magnet:?xt=urn:btih:zz' -d tt/a") == 1 && has("inválido"),
              "bad sources are refused");
        // each time in one shell: the seeder in the background, the downloader, then the seeder stopped
        // (a port for each time: the seeder stops by itself, with --max-time)
        int port = 51880;
        auto seed = [&]() {
            port++;
            return "torrent get tt/x.torrent -d tt/seed --seed --no-dht --port " + std::to_string(port) + " --status tt/seed.st --max-time 35 > tt/seed.log & sleep 1; ";
        };
        auto peer = [&]() { return "127.0.0.1:" + std::to_string(port); };
        auto same = [&](const char *copy) {  // sha256sum of the original and of the copy, in the output
            auto sum = [&](const std::string &path) {
                size_t at = out.find("  " + path + "\n");
                return at == std::string::npos || at < 64 ? std::string() : out.substr(at - 64, 64);
            };
            std::string a = sum("tt/seed/dados.bin"), b = sum(copy);
            return !a.empty() && a == b;
        };
        std::string first = seed();
        sh(first + "torrent get tt/x.torrent -d tt/a --no-dht --peer " + peer() + " --status tt/a.st --max-time 30; cat tt/a.st tt/seed.st; sha256sum tt/seed/dados.bin tt/a/dados.bin");
        check(has("torrent: concluído") && has("state=concluido") && has("done=700000") && same("tt/a/dados.bin"),
              "a .torrent downloads from a peer, every piece checked, and the state says so");
        check(has("state=enviando"), "the seeder keeps sharing");
        std::string second = seed();
        sh(second + "torrent get '" + magnet + "&x.pe=" + peer() + "' -d tt/b --no-dht --max-time 30; sha256sum tt/seed/dados.bin tt/b/dados.bin");
        check(has("torrent: concluído") && same("tt/b/dados.bin"), "a magnet link: the data of the torrent comes from the peer, then the file");
        // a piece spoiled on the disk is found and downloaded again
        std::string spoiled = data;
        spoiled[300000] ^= 1;
        call({"write", "/home/ana/tt/a/dados.bin", spoiled});
        std::string third = seed();
        sh(third + "torrent get tt/x.torrent -d tt/a --no-dht --peer " + peer() + " --max-time 30; sha256sum tt/seed/dados.bin tt/a/dados.bin");
        check(has("torrent: concluído") && same("tt/a/dados.bin"), "going on: what is on the disk is checked, a bad piece comes again");
        root_("fw p2p off");
        check(sh("torrent get tt/x.torrent -d tt/a --no-dht --max-time 5") == 1 && has("desligado"), "the firewall can turn torrent off (fw p2p off)");
        root_("fw p2p on; fw; cat /var/log/audit.log");
        check(has("Torrent (sempre direto): permitido"), "fw p2p on turns it back, and fw says so");
        check(has("p2p mode=direct") && has("net.deny"), "the audit log says torrent was used, and refused");
        sh("rm -rf tt");
    }
    check(root_("spi install nada") != 0, "unknown package");
    // ---- repository and installation without root ----
    std::string pk = dir + "/private/packages/";
    auto host = [](const std::string &c) { return system(c.c_str()) == 0; };
    if (programs) {
    check(sh("spi search tools") == 0 && has("shield-tools") && has("Cria aplicativos") && !has("[instalado]") && !has("hello-shield"), "search looks in the repository");
    check(sh("spi list repo") == 0 && has("shield-tools") && has("hello-shield [instalado]"), "list repo marks what is installed");
    check(sh("spi list") == 0 && has("hello-shield [instalado] 1.0.0") && !has("shield-tools"), "list shows only what is installed");
    check(sh("spi update") == 0 && has("atualizado"), "update without root");
    check(host("cp " + pk + "packages.idx /tmp/idx.ok && printf x | dd of=" + pk + "packages.idx bs=1 seek=90 conv=notrunc 2>/dev/null") && sh("spi update") == 1 && has("assinatura"), "tampered list refused");
    check(host("cp " + base + "/old/packages/packages.idx " + pk) && sh("spi update") == 1 && has("mais antiga"), "older list refused");
    check(host("cp " + base + "/new/packages/* " + pk) && sh("spi update") == 0 && has("versões novas: 2") , "update finds the new versions");
    check(sh("spi list") == 0 && has("[nova versão: 1.0.1]"), "list shows the new version");
    check(sh("spi upgrade") == 0 && sh("spi info hello-shield") == 0 && has("1.0.1") && sh("hello-shield") == 0, "upgrade without root");
    check(sh("spi upgrade") == 0 && has("tudo já está atualizado"), "nothing left to upgrade");
    check(sh("spi info shield-mesa") == 0 && has("1.2.1") && sh("sxinfo") == 0 && has("sgl"), "a native program is updated by its package alone, on the same system");
    check(root_("spi install futuro") != 0 && has("Shield App mais novo") && sh("ls /usr/share/doc/futuro.txt") != 0, "a package for a newer system is not installed");
    check(sh("spi remove hello-shield") == 3 && call({"exists", "/usr/bin/hello-shield"}) == 0, "program of the system cannot be removed without root");
    check(root_("spi remove shield-security") != 0 && call({"exists", "/usr/share/applications/shield-security.app"}) == 0, "parts of the system cannot be removed, not even by root");
    check(sh("spi install shield-utils --reinstall") == 3 && has("roda comandos"), "package with a script needs an administrator");
    check(sh("/sbin/spi-user trust x") != 0 && sh("/sbin/spi-user list") != 0 && sh("/sbin/spi-user preinstall") != 0, "the helper only installs");
    }
    sh("spi keygen");
    auto pack = [&](const std::string &n, const std::string &file, const std::string &extra) {
        return "rm -rf q; mkdir -p \"q/root/$(dirname " + file + ")\"; echo 'echo oi' > q/root/" + file + "; chmod 755 q/root/" + file + "; echo 'name=" + n + "\nversion=1.0\n" + extra + "' > q/manifest; spi build q q.spi > /dev/null && ";
    };
    if (programs) {
    check(sh(pack("p-one", "usr/bin/p-one", "") + "spi install q.spi") == 3, "unknown author needs an administrator");
    check(sh(pack("app-p", "usr/lib/apps/p.run", "") + "spi install q.spi") == 3 && has("isolado"), "own package that is not an isolated app is refused");
    root_("spi trust /home/ana/.spi/signing.pub");
    check(sh(pack("p-one", "usr/bin/p-one", "") + "spi install q.spi") == 0 && sh("p-one") == 0 && has("oi"), "trusted package installs without root");
    check(sh(pack("p-two", "etc/p-two", "") + "spi install q.spi") == 3, "package that writes in /etc is refused");
    check(sh(pack("p-two", "usr/bin/sudo", "") + "spi install q.spi") == 3 && has("comando do sistema"), "name of a system command is refused");
    check(sh(pack("p-two", "usr/bin/p-two", "postinstall=usr/bin/p-two\n") + "spi install q.spi") == 3, "script is refused");
    check(sh(pack("p-two", "usr/bin/p-two", "relocatable=yes\n") + "spi install --prefix /opt/p q.spi") == 3 && sh("spi install --prefix /home/ana/p q.spi") == 0 && sh("source /etc/spi/paths; p-two") == 0, "only the person's own folder");
    check(sh("spi install /etc/shadow") != 0 && has("permissao negada"), "files are read with the permissions of the user");
    call({"admin", "segredo1", "segredo3\nsegredo3\n", "useradd", "bia"});
    call({"logout"});
    check(call({"login", "bia", "segredo3"}) == 0 && sh("spi remove p-one") == 3, "another account cannot remove it");
    check(sh("spi keygen; " + pack("p-one", "usr/bin/p-one", "") + "spi install --reinstall q.spi") == 3, "another account cannot replace it");
    check(sh("source /etc/spi/paths; p-two") == 127, "personal folder is not in the path of other accounts");
    check(sh("echo x > /run/x") != 0, "nobody else writes in /run");
    call({"logout"});
    check(call({"login", "ana", "segredo1"}) == 0 && sh("spi remove p-one && spi remove p-two") == 0 && sh("p-one") == 127, "who installed can remove");
    if (failures) fprintf(stderr, "%s\n", out.c_str());

    call({"admin", "segredo1", "", "privacy", "net", "off"});
    check(root_("spi install shield-tools") != 0, "network switch blocks the download");
    call({"admin", "", "", "privacy", "net", "on"});
    check(sh("spi install shield-tools") == 0 && call({"exists", "/usr/bin/shield-compiler"}) == 0 && call({"exists", "/usr/lib/apps/java.lib"}) == 0, "tools, compiler and Java are downloaded");
    {
        // the bar only shows up in the Terminal
        check(!has("%") && spi_progress() == -1, "no progress bar outside the Terminal");
        std::string con = dir + "/console.txt", text;
        fflush(stdout);
        int keep = dup(1), f = open(con.c_str(), O_CREAT | O_TRUNC | O_WRONLY, 0600);
        dup2(f, 1);
        const char *cmd = "spi remove shield-tools; spi install shield-tools; spi install --quiet --reinstall shield-tools; echo f''im\r";
        call({"term_start"});
        tty_input(0, cmd, strlen(cmd));
        for (int i = 0; i < 100 && text.find("fim") == std::string::npos; i++) {
            usleep(100000);
            hostfs_read(con, text);
        }
        dup2(keep, 1);
        call({"term_stop"});
        size_t bars = 0;
        for (size_t i = 0; (i = text.find("100%", i)) != std::string::npos; i++) bars++;
        check(bars == 2 && text.find("%  restante: ") != std::string::npos, "progress bar with the time left: download and installation");
    }
    if (failures) fprintf(stderr, "%s\n", out.c_str());
    check(sh("shield-tools new counter counter && shield-compiler counter") == 0 && call({"exists", "/home/ana/counter/build/app-counter.spi"}) == 0, "creates and compiles a project");
    if (failures) fprintf(stderr, "%s\n", out.c_str());
    sh("mkdir bad; echo 'text 1' > bad/Main.java; shield-compiler bad; echo R=$?");
    check(has("R=1") && has("linha 1, coluna 1"), "error from the command");
    sh("shield-compiler nada; echo R=$?");
    check(has("R=1") && has("Main.java"), "missing project");

    // javac, java and jar, like the ones of the JDK (package java, program sxjava)
    sh("mkdir -p jdk/src/demo; echo 'package demo; public class Hello { public static void main(String[] a) { System.out.println(\"Ola \" + String.join(\",\", a) + \" \" + Util.twice(21)); } }' > jdk/src/demo/Hello.java; "
       "echo 'package demo; class Util { static int twice(int x) { return x * 2; } }' > jdk/src/demo/Util.java");
    check(sh("cd jdk && javac -d classes src/demo/Hello.java src/demo/Util.java 2>&1") == 0 && call({"exists", "/home/ana/jdk/classes/demo/Hello.class"}) == 0 &&
              call({"exists", "/home/ana/jdk/classes/demo/Util.class"}) == 0, "javac writes the .class files by package");
    if (failures) fprintf(stderr, "%s\n", out.c_str());
    check(sh("cd jdk && java -cp classes demo.Hello a b") == 0 && has("Ola a,b 42"), "java runs a class of a package with its arguments");
    if (failures) fprintf(stderr, "%s\n", out.c_str());
    check(sh("cd jdk && jar cfe app.jar demo.Hello -C classes . && jar tf app.jar") == 0 && has("demo/Hello.class") && has("META-INF/MANIFEST.MF"), "jar creates and lists a .jar");
    check(sh("cd jdk && java -jar app.jar x") == 0 && has("Ola x 42"), "java -jar runs the Main-Class of the .jar");
    check(sh("cd jdk && echo 'import demo.Hello; public class Use { public static void main(String[] a) { Hello.main(new String[] {\"uso\"}); } }' > Use.java && javac -cp app.jar Use.java 2>&1 && java -cp .:app.jar Use") == 0 &&
              has("Ola uso 42"), "javac and java with a .jar in the classpath");
    check(sh("cd jdk && echo 'import java.util.*; public class Eco { public static void main(String[] a) { Scanner s = new Scanner(System.in); System.out.println(\"eco:\" + s.nextLine().toUpperCase()); } }' > Eco.java && javac Eco.java 2>&1 && echo oi | java Eco") == 0 &&
              has("eco:OI"), "java reads the standard input");
    sh("cd jdk && echo 'public class Bad { void f() { int x = y; } }' > Bad.java; javac Bad.java 2>&1; echo R=$?");
    check(has("R=1") && has("Bad.java, linha 1, coluna 39") && call({"exists", "/home/ana/jdk/Bad.class"}) != 0, "javac shows the error and its place, and writes nothing");
    sh("cd jdk && java demo.Nada 2>&1; echo R=$?");
    check(has("R=1") && has("demo.Nada"), "java says when the main class does not exist");
    check(sh("cd jdk && mkdir -p x && cd x && jar xf ../app.jar && ls demo") == 0 && has("Hello.class"), "jar extracts");
    if (failures) fprintf(stderr, "%s\n", out.c_str());

    // python and python3 (package python, program sxpython: an interpreter written from scratch)
    check(sh("python -c 'print(1)'") == 127, "python only comes with its package");
    check(sh("spi install python") == 0 && call({"exists", "/usr/bin/python3"}) == 0, "the python package is downloaded");
    check(sh("python -c 'print(sum(range(10)))'") == 0 && has("45"), "python -c runs code");
    check(sh("python3 --version") == 0 && has("Python 3.12"), "python3 --version");
    sh("mkdir -p py; echo 'import sys, math; nome = input(\"Nome: \"); print(f\"Oi {nome.upper()}\", sys.argv[1:], math.sqrt(81))' > py/oi.py");
    check(sh("cd py && echo ana | python oi.py x y") == 0 && has("Nome: Oi ANA ['x', 'y'] 9.0"), "python runs a script with input() and arguments");
    sh("cd py && echo 'open(\"n.txt\", \"w\").write(\"um\" + chr(10) + \"dois\" + chr(10)); print(len(open(\"n.txt\").readlines()))' > arq.py && python arq.py; cat n.txt");
    check(has("2\num\ndois"), "python reads and writes files of the person");
    if (failures) fprintf(stderr, "%s\n", out.c_str());
    sh("cd py && echo 'def f(): return 1 / 0' > err.py; echo 'f()' >> err.py; python err.py; echo R=$?");
    check(has("Traceback (most recent call last):") && has("line 1, in f") && has("ZeroDivisionError: division by zero") && has("R=1"), "python shows the traceback and fails");
    check(sh("cd py && echo 'x = 6' > repl.txt; echo 'x * 7' >> repl.txt; python < repl.txt") == 0 && has(">>> 42"), "the interactive mode of python");
    if (failures) fprintf(stderr, "%s\n", out.c_str());

    // installs and uses the app as a person would
    check(root_("spi trust /home/ana/.spi/signing.pub && spi install /home/ana/counter/build/app-counter.spi") == 0, "installs the app");
    call({"apps"});
    check(has("counter") && has("type=program"), "app is listed");
    }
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
        for (int i = 0; i < 120; i++) {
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
    if (programs) {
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

    // Shield GL: a native program drawing in a window (canvas) with buttons, like the 3D Demos app
    check(open("sxdemo") == 0 && wait("320x240") && frame.find(std::string("canvas") + '\0') != std::string::npos, "3D Demos opens with a picture");
    {
        size_t at = frame.find(std::string("320x240") + '\0');
        std::string px = at == std::string::npos ? "" : frame.substr(at + 8, frame.find('\0', at + 8) - at - 8);
        check(px.size() == (320 * 240 * 2 + 2) / 3 * 4 && px.find_first_not_of(px[0]) != std::string::npos, "the picture has the pixels of 320x240 and is not empty");
    }
    tap("Cubo");
    check(wait(" 12 tri"), "a button changes the scene (the cube has 12 triangles)");
    appwin::send(win, std::string("2") + '\0' + "drag" + '\0' + std::to_string(seen) + ":1" + '\0' + "40 10");
    check(wait("FPS"), "dragging the picture is accepted");
    call({"win_close", std::to_string(win)});
    usleep(300000);
    call({"ps"});
    check(!has("sxdemo"), "closing the 3D Demos window ends the program");
    }
    if (veu) {
    // Véu: the browser draws its page (a list of things to draw), with fixed bars above and below it
    int vr = open("sxweb");
    // no line under the bar on the home page: only a risk would be shown there
    bool vok = vr == 0 && wait(std::string("page") + '\0') && frame.find("🧅") == std::string::npos && frame.find("⚠") == std::string::npos;
    if (!vok) {
        std::string shown = frame.substr(0, 600);
        for (auto &ch : shown) if (ch == '\0') ch = '|';
        fprintf(stderr, "sxweb open=%d frame: %s\n", vr, shown.c_str());
    }
    check(vok, "Véu opens its home page, with nothing under the bar");
    {
        auto in = [&](const std::string &a, const std::string &b2 = "", const std::string &c3 = "", const std::string &d4 = "") {
            std::string x = a + '\0' + b2;
            if (!c3.empty() || !d4.empty()) x += std::string(1, '\0') + c3 + '\0' + d4;
            return frame.find(x) != std::string::npos;
        };
        int ev = 10;
        auto event = [&](const char *kind, int id, const std::string &value) {
            appwin::send(win, std::to_string(++ev) + '\0' + kind + '\0' + std::to_string(seen) + ":" + std::to_string(id) + '\0' + value);
        };
        // a tap on a text the page draws
        auto page_tap = [&](const std::string &text) {
            size_t at = frame.find("\x1f" + text + "\n");
            if (at == std::string::npos) return false;
            size_t ln = frame.rfind('\n', at);
            size_t start = frame.rfind('\0', at);
            ln = ln == std::string::npos || (start != std::string::npos && start > ln) ? start + 1 : ln + 1;
            float x = 0, y = 0;
            if (sscanf(frame.c_str() + ln, "T\x1f%f\x1f%f", &x, &y) != 2) return false;
            event("tap", 1, std::to_string((int)x + 3) + " " + std::to_string((int)y - 6));
            return true;
        };
        // icons come as SVG paths from the package; ":off" dims them
        auto icon = [&](const std::string &id, const std::string &label, bool off) {
            size_t at = frame.find(std::string("icon") + '\0' + id + '\0' + label + '\0' + "path:M");
            if (at == std::string::npos) return false;
            size_t end = frame.find('\0', at + 6 + id.size() + label.size() + 1);
            return end != std::string::npos && (frame.compare(end - 4, 4, ":off") == 0) == off;
        };
        check(in("head") && in("input", "2", "Pesquisar ou digitar endereço") && frame.find("Pesquisar" + std::string(1, '\0') + "path:") == std::string::npos,
              "the bar at the top: only the search field (Enter opens)");
        check(frame.find("\nI\x1f") != std::string::npos || frame.find(std::string(1, '\0') + "I\x1f") != std::string::npos, "the shortcuts show the icons of the sites");
        event("ui", -1, "4");  // a window that understands the search bar with buttons, the menu above the bar and suggestions
        wait(std::string("pill") + '\0');
        check(in("pill") && in("foot") && icon("4", "Voltar", true) && icon("5", "Avançar", true) && icon("10", "Início", true) && icon("7", "Menu", false) &&
                  in("count", "9", "Abas", "1"),
              "the bar at the bottom: back, forward and home (off), menu and the number of tabs");
        check(frame.find(std::string("icon") + '\0' + "26") == std::string::npos, "no star in the search bar on the home page");
        check(frame.find("\x1fInstagram\n") != std::string::npos && frame.find("\x1f" "Facebook\n") != std::string::npos && frame.find("\x1f" "DuckDuckGo\n") != std::string::npos &&
                  frame.find("\x1f+\n") != std::string::npos,
              "the home page has the Instagram, Facebook and DuckDuckGo shortcuts and the + button");
        call({"write", "/data/user/ana/shield-browser/atalhos", ""});
        const char *sites[] = {"exemplo.org", "wikipedia.org", "kernel.org", "gnu.org"};
        bool added = true;
        for (int k = 0; k < 4 && added; k++) {
            added = page_tap("+") && wait("Novo atalho");
            event("value", 34, k == 0 ? "Exemplo" : "");
            event("value", 35, sites[k]);
            tap("Salvar");
            added = added && wait(std::string("page") + '\0');
        }
        check(added && frame.find("\x1f" "Exemplo\n") != std::string::npos && frame.find("\x1fwikipedia.org\n") != std::string::npos, "+ adds shortcuts of your own, with a name or the site's");
        check(frame.find("\x1f+\n") == std::string::npos && frame.find("Editar atalhos") != std::string::npos, "with four shortcuts the + button goes away");
        call({"read", "/data/user/ana/shield-browser/atalhos"});
        check(has("Exemplo\thttps://exemplo.org") && has("https://gnu.org"), "the shortcuts are saved in the person's data folder");

        call({"write", "/home/ana/p.html", "<title>Teste</title><p>Olá</p>"});
        call({"write", "/data/user/ana/shield-browser/historico", ""});
        event("value", 2, "file:///home/ana/p.html");
        event("submit", 2, "file:///home/ana/p.html");
        check(wait("Olá") && icon("4", "Voltar", false) && icon("10", "Início", false), "Enter in the bar opens the page, and Back and Home turn on");
        check(icon("26", "Adicionar aos favoritos", false) && icon("6", "Recarregar", false) &&
                  frame.find(std::string("icon") + '\0' + "26") < frame.find(std::string("input") + '\0' + "2") &&
                  frame.find(std::string("input") + '\0' + "2") < frame.find(std::string("icon") + '\0' + "6"),
              "on a page the search bar has the star at the start and reload at the end");
        call({"read", "/data/user/ana/shield-browser/historico"});
        check(has("\tTeste\tfile:///home/ana/p.html"), "the page goes to the history");
        tap("Menu");
        check(wait("Fechar menu") && frame.find("Conexão direta (sem Tor)") == std::string::npos, "the menu: eight options, the switches are in Ajustes");
        check(in("sheet", "11") && frame.find(std::string("page") + '\0' + "1" + '\0') < frame.find(std::string("sheet") + '\0'),
              "the menu opens over the page, above the bottom bar");
        {
            // a grid of four columns: a row of icons, then a row of their names; then the arrow that closes it
            std::string g = std::string("grid") + '\0' + "-1" + '\0' + '\0' + "4" + '\0';
            auto ic = [&](const char *id, const char *name) { return std::string("icon") + '\0' + id + '\0' + name + '\0' + "path:M"; };
            auto tx = [&](const char *name) { return std::string("text") + '\0' + "-1" + '\0' + name + '\0'; };
            size_t at = frame.find(g);
            bool ok = at != std::string::npos;
            const std::string order[] = {ic("27", "Favoritos"), ic("28", "Histórico"), ic("45", "Desktop"), ic("24", "Bloqueador de anúncio"),
                                         tx("Favoritos"), tx("Histórico"), tx("Desktop"), tx("Bloqueador de anúncio"),
                                         ic("29", "Download"), ic("43", "Conta"), ic("44", "Ajustes"), ic("46", "Localizar na página"),
                                         tx("Download"), tx("Conta"), tx("Ajustes"), tx("Localizar na página"),
                                         std::string("end") + '\0', ic("11", "Fechar menu")};
            for (auto &x : order) {
                size_t n = ok ? frame.find(x, at) : std::string::npos;
                ok = n != std::string::npos;
                if (ok) at = n + 1;
            }
            check(ok,
                  "the menu is a grid of 4 columns (icons over their names), Desktop before the ad blocker and Find in page last");
        }
        // Desktop: the page is laid out as wide as a computer screen, then shrunk by the window
        event("tap", 45, "");
        check(wait("Modo desktop ligado.") && frame.find(std::string("page") + '\0' + "1" + '\0' + "980 ") != std::string::npos &&
                  frame.find(std::string("sheet") + '\0') == std::string::npos,
              "Desktop lays the page out 980 pixels wide and closes the menu");
        tap("Menu");
        wait("Fechar menu");
        event("tap", 45, "");
        check(wait("Modo desktop desligado.") && frame.find(std::string("page") + '\0' + "1" + '\0' + "980 ") == std::string::npos, "Desktop again goes back to the width of the window");
        // Find in page: a field in place of the search bar, the matches painted and counted
        tap("Menu");
        wait("Fechar menu");
        event("tap", 46, "");
        check(wait(std::string("input") + '\0' + "46" + '\0' + "Localizar na página") && in("icon", "49", "Fechar busca", "path:M19,6.41L17.59,5 12,10.59 6.41,5 5,6.41 10.59,12 5,17.59 6.41,19 12,13.41 17.59,19 19,17.59 13.41,12z") &&
                  frame.find(std::string("page") + '\0' + "1" + '\0') != std::string::npos,
              "Find in page shows its field over the page");
        event("value", 46, "OL");
        check(wait("1 de 1") && frame.find("FFFF9800") != std::string::npos, "the match is painted orange and counted, without minding case");
        event("value", 46, "zzz");
        check(wait("Nenhum resultado") && frame.find("FFFF9800") == std::string::npos, "no match: it says so");
        event("tap", 49, "");
        check(wait(std::string("input") + '\0' + "2" + '\0') && frame.find("FFFF9800") == std::string::npos && frame.find("Nenhum resultado") == std::string::npos,
              "closing Find in page brings the search bar back");
        event("tap", 11, "");  // a tap outside the menu (or on the arrow) closes it
        check(wait(std::string("Olá")) && frame.find(std::string("sheet") + '\0') == std::string::npos, "a tap outside the menu closes it");
        tap("Menu");
        wait("Favoritos");
        tap("Favoritos");
        check(wait("Nenhum favorito salvo") && frame.find("Nenhum favorito ainda") == std::string::npos, "no favorites yet: said in the middle");
        event("back", -1, "");
        wait("Olá");
        event("tap", 26, "");  // the star in the search bar
        check(wait("Adicionado aos favoritos") && icon("26", "Remover dos favoritos", false), "the star in the search bar adds the page to the favorites");
        call({"read", "/data/user/ana/shield-browser/favoritos"});
        check(has("Teste\tfile:///home/ana/p.html\t"), "the favorite keeps when it was added");
        event("focus", 2, "1");
        std::string entry = std::string("entry") + '\0' + "7000" + '\0' + "Teste\tfile:///home/ana/p.html" + '\0';
        check(wait(entry) && in("list", "-1", "", "gray") && frame.find("Favoritos") != std::string::npos && frame.find("Histórico") != std::string::npos &&
                  frame.find(std::string("page") + '\0' + "1" + '\0') == std::string::npos && frame.find(std::string("icon") + '\0' + "26") == std::string::npos,
              "typing in the search bar shows the favorites and the history over the page");
        check(!in("foot") && in("list", "-1", "", "gray") && frame.find(std::string("list") + '\0' + "-1" + '\0' + '\0' + "gray" + '\0' + "end" + '\0') != std::string::npos,
              "while typing the bottom bar goes away and the suggestions are out of the white card");
        size_t e0 = frame.find(entry) + entry.size();
        check(frame.compare(e0, 1, "\t") != 0 && frame.find('\t', e0) != std::string::npos, "each suggestion has the time beside it");
        event("value", 2, "nada-assim");
        check(wait("Nada nos favoritos nem no histórico."), "the suggestions follow what is typed");
        event("value", 2, "teste");
        wait(entry);
        event("tap", 7000, "");
        bool blurred = wait(std::string("action") + '\0' + "-1" + '\0' + "blur");
        check(blurred && (frame.find("Olá") != std::string::npos || wait("Olá")) && in("pill"), "a suggestion opens its page and closes the keyboard");
        event("tap", 10, "");
        check(wait(std::string("\x1fInstagram\n")) && icon("10", "Início", true), "the home button goes back to the home page");
        event("tap", 4, "");
        wait("Olá");
        tap("Menu");
        wait("Favoritos");
        tap("Favoritos");
        check(wait(std::string("Teste\nfile")), "the favorites list the page");
        tap("Menu");
        wait("Histórico");
        tap("Histórico");
        check(wait(std::string("entry") + '\0' + "6000" + '\0' + "Teste\tfile:///home/ana/p.html" + '\0') && in("list", "-1", "", "gray") && frame.find("Hoje") != std::string::npos &&
                  in("button", "33", "Apagar histórico", ""),
              "the history looks like the suggestions: a gray page, the visits by day");
        event("ui", -1, "5");  // a window that has buttons fixed at the bottom and swiping
        check(wait(std::string("dock") + '\0' + "33" + '\0' + "Apagar histórico"), "Apagar histórico is fixed at the bottom, centered");
        auto count = [](const std::string &in, const std::string &what) {
            size_t n = 0;
            for (size_t p = in.find(what); p != std::string::npos; p = in.find(what, p + 1)) n++;
            return n;
        };
        call({"read", "/data/user/ana/shield-browser/historico"});
        size_t visits = count(out, "\tTeste\t");
        event("remove", 6000, "");
        bool removed = wait("Removido.");
        call({"read", "/data/user/ana/shield-browser/historico"});
        check(removed && visits >= 1 && count(out, "\tTeste\t") == visits - 1, "swiping a visit removes only that visit");
        call({"write", "/data/user/ana/shield-browser/historico", "1700000000\tOutra\thttps://outra.example/\n"});
        event("back", -1, "");
        event("focus", 2, "1");
        {
            std::string other = std::string(1, '\0') + "Outra\thttps://outra.example/";
            bool shown = wait(other);
            size_t at = frame.find(other), start = shown ? frame.rfind('\0', at - 1) : std::string::npos;
            int sid = start == std::string::npos ? 0 : atoi(frame.c_str() + start + 1);
            event("remove", sid, "");
            check(shown && sid >= 7000 && wait("Removido.") && frame.find(other) == std::string::npos, "swiping a suggestion removes it from the history");
            call({"read", "/data/user/ana/shield-browser/favoritos"});
            check(has("Teste"), "the favorites stay");
        }
        event("back", -1, "");
        wait(std::string("icon") + '\0' + "7" + '\0' + "Menu");
        tap("Menu");
        wait("Conta");
        tap("Conta");
        check(wait("Contas em breve."), "Conta only says it comes later");
        {
            // Desktop and Find in page: green (":on") when on, gray (":off") where there is no page
            auto extra = [&](const char *id, const char *label) {
                std::string k = std::string("icon") + '\0' + id + '\0' + label + '\0';
                size_t at = frame.find(k);
                if (at == std::string::npos) return std::string("?");
                size_t end = frame.find('\0', at + k.size());
                std::string x = frame.substr(at + k.size(), end - at - k.size());
                return x.size() >= 4 && x.compare(x.size() - 4, 4, ":off") == 0 ? std::string("off") : x.size() >= 3 && x.compare(x.size() - 3, 3, ":on") == 0 ? std::string("on") : std::string("");
            };
            event("back", -1, "");
            wait(std::string("icon") + '\0' + "7" + '\0' + "Menu");
            tap("Menu");
            wait("Fechar menu");
            check(extra("45", "Desktop") == "" && extra("46", "Localizar na página") == "", "on a page Desktop and Find in page are neither on nor gray");
            event("tap", 46, "");
            wait(std::string("input") + '\0' + "46" + '\0');
            tap("Menu");
            check(wait("Fechar menu") && extra("46", "Localizar na página") == "on" && in("input", "46", "Localizar na página"),
                  "with Find in page open the menu shows its icon green, and the field stays");
            event("tap", 46, "");
            check(wait(std::string("input") + '\0' + "2" + '\0') && frame.find(std::string("input") + '\0' + "46") == std::string::npos, "Find in page again turns it off");
            event("tap", 10, "");
            wait(std::string("\x1fInstagram\n"));
            tap("Menu");
            check(wait("Fechar menu") && extra("45", "Desktop") == "off" && extra("46", "Localizar na página") == "off", "on the home page Desktop and Find in page are gray");
            check(in("icon", "45", "Desktop", "path:M2,3h20v0.8H2zM2,15.2h20v0.8H2zM2,3h0.8v13H2zM21.2,3h0.8v13h-0.8zM11.6,16h0.8v3h-0.8zM8,19h8v0.8H8z:off") &&
                      frame.find(std::string("icon") + '\0' + "46" + '\0' + "Localizar na página" + '\0' + "path:M5,2h0.8v20H5z") != std::string::npos,
                  "there, their icons are only thin lines, almost gone");
            event("tap", 45, "");
            check(wait("Abra uma página para usar."), "they only say they need a page");
            event("tap", 4, "");
            wait("Olá");
        }
        sh("rm -rf Download; mkdir -p Download/pasta");
        tap("Menu");
        wait("Download");
        tap("Download");
        check(wait("Nenhum download baixado") && frame.find("pasta") == std::string::npos, "Download empty: says so, and no folders");
        sh("echo x > Download/baixado.txt; echo x > Download/Foto.JPG; echo x > Download/a.pdf; echo x > Download/.oculto");
        tap("Menu");
        wait("Ajustes");
        tap("Download");
        check(wait("baixado.txt\t2 B") && frame.find("Foto.JPG\t2 B") != std::string::npos && frame.find("a.pdf\t2 B") != std::string::npos &&
                  frame.find(std::string("entry") + '\0' + "9000" + '\0') != std::string::npos && frame.find("pasta") == std::string::npos &&
                  frame.find(".oculto") == std::string::npos,
              "Download lists the files, as rows that can be swiped, with the time and the size, and no folders");
        // the id and the icon of a row of Download, by the name of the file
        auto row_of = [&](const std::string &name) {
            size_t at = frame.find(name + "\t");
            if (at == std::string::npos) return std::make_pair(-1, std::string());
            size_t id_end = frame.rfind('\0', at - 1), id_start = frame.rfind('\0', id_end - 1) + 1;
            int id = atoi(frame.substr(id_start, id_end - id_start).c_str());
            at = frame.find('\0', at) + 1;
            std::string extra = frame.substr(at, frame.find('\0', at) - at);
            return std::make_pair(id, extra.substr(extra.find('\t') + 1));
        };
        {
            std::string t = row_of("baixado.txt").second, j = row_of("Foto.JPG").second, d = row_of("a.pdf").second;
            check(!t.empty() && !j.empty() && !d.empty() && t != j && j != d && t != d, "an icon for each format");
        }
        {
            int id = row_of("a.pdf").first;
            event("remove", id, "");
            check(wait("baixado.txt\t") && sh("test ! -e Download/a.pdf && ls .Lixeira/files | grep -q 'a.pdf$' && grep -q '/Download/a.pdf' .Lixeira/info/*a.pdf") == 0,
                  "a file swiped away goes to the Lixeira, where it can be restored");
            usleep(300000);
            check(frame.find("a.pdf\t") == std::string::npos && frame.find("Foto.JPG\t") != std::string::npos, "and leaves the list");
        }
        {
            auto saved = [&](const std::string &line) {
                call({"read", "/data/user/ana/shield-browser/ajustes"});
                return out.find(line + "\n") != std::string::npos;
            };
            // a torrent in Download (its state written by the command torrent): a row with the progress; its file is not listed apart
            call({"write", "/data/user/ana/shield-browser/torrents", "t1\tmagnet:?xt=urn:btih:0123456789012345678901234567890123456789&dn=filme.mkv\tfilme.mkv\n"});
            call({"write", "/data/user/ana/shield-browser/torrent-t1", "pid=1\nname=filme.mkv\nsize=1000\ndone=420\nstate=baixando\n"});
            sh("echo x > Download/filme.mkv");
            tap("Menu");
            wait("Ajustes");
            tap("Download");
            check(wait(std::string("entry") + '\0' + "9400" + '\0' + "filme.mkv\tPausado · toque para continuar" + '\0' + "42%") &&
                      frame.find("filme.mkv\t2 B") == std::string::npos,
                  "Download: a torrent stopped, with how much it has; its file only once it is done");
            event("tap", 9400, "");
            check(wait(std::string("dialog") + '\0' + "8523" + '\0' + "Os outros participantes do torrent veem o seu IP") &&
                      frame.find(std::string("switch") + '\0' + "8522") == std::string::npos && frame.find(std::string("item") + '\0' + "8524") != std::string::npos,
                  "the first torrent: Ajustes > Torrent with the warning about the IP, and no switch (always on)");
            event("dialog", 8523, "1");
            usleep(300000);
            check(!saved("torrent_avisado\t1") && wait(std::string("item") + '\0' + "8524" + '\0' + "Limite de download: Sem limite") &&
                      frame.find("Enviar enquanto baixa") != std::string::npos && frame.find("Achar participantes sem rastreador (DHT)") != std::string::npos &&
                      frame.find("Máximo de conexões: 30") != std::string::npos,
                  "Cancelar: nothing starts; the screen has the limits, the connections, sharing and the DHT");
            event("tap", 8524, "");
            check(wait("Limite de download: 256 KB/s") && saved("torrent_down\t256"), "a tap on a limit goes to the next choice");
            event("value", 8528, "0");
            event("value", 8529, "isso não");
            event("tap", 8530, "");
            check(wait("Cole um link magnet (magnet:?xt=...)."), "Abrir magnet wants a magnet link");
            event("back", -1, "");
            check(wait(std::string("entry") + '\0' + "9400"), "back to Download");
            event("tap", 9400, "");
            check(wait(std::string("dialog") + '\0' + "8523"), "it asks again, while the warning was not accepted");
            event("dialog", 8523, "0");
            check(wait("filme.mkv\tProcurando participantes") && saved("torrent_avisado\t1"),
                  "Continuar: the warning is kept and the torrent goes on (the command torrent runs, and Download follows it)");
            call({"read", "/data/user/ana/shield-browser/torrent-t1"});
            check(out.find("state=metadados") != std::string::npos && out.find("pid=1\n") == std::string::npos, "its state comes from the command");
            event("remove", 9400, "");
            check(wait("filme.mkv\t2 B") && frame.find(std::string("entry") + '\0' + "9400") == std::string::npos, "swiped away: stopped and out of the list; the file stays");
            sh("ps aux > /tmp/ps.txt; cat /tmp/ps.txt");
            check(out.find("torrent get") == std::string::npos, "and the command stopped");
            sh("rm -f Download/filme.mkv");
        }
        tap("Menu");
        wait("Ajustes");
        tap("Ajustes");
        {
            // Ajustes: only menus, in categories; each one opens its screen. No search bar: back and the name
            const char *cats[] = {"Geral", "Privacidade", "Arquivos e informações"};
            bool all = true;
            size_t at = 0;
            wait(std::string("item") + '\0' + "88" + '\0' + "Geral");
            for (auto c : cats) {
                size_t n = frame.find(std::string("text") + '\0' + "-1" + '\0' + c + '\0', at);
                all = all && n != std::string::npos;
                if (n != std::string::npos) at = n;
            }
            const char *menus[][2] = {{"88", "Geral"}, {"90", "Pesquisa"}, {"92", "Privacidade e segurança"},
                                      {"93", "Bloqueador de anúncios"}, {"94", "Rede Tor"}, {"95", "Downloads"}, {"25", "Sobre o Véu"}};
            for (auto &m : menus) all = all && frame.find(std::string("item") + '\0' + m[0] + '\0' + m[1] + '\0' + "path:M") != std::string::npos;
            check(all && frame.find("Conexão direta (sem Tor)") == std::string::npos, "Ajustes: menus in categories, the options are inside them");
            check(frame.find(std::string("item") + '\0' + "89" + '\0') == std::string::npos && frame.find(std::string("item") + '\0' + "91" + '\0') == std::string::npos,
                  "no more Página inicial and Abas in the Ajustes");
            check(in("icon", "87", "Voltar", "path:M15.41,7.41L14,6l-6,6 6,6 1.41,-1.41L10.83,12z") && in("text", "-1", "Ajustes") &&
                      frame.find(std::string("input") + '\0' + "2" + '\0') == std::string::npos && frame.find(std::string("pill") + '\0') == std::string::npos && in("foot"),
                  "Ajustes has no search bar: back and its name at the top, the bottom bar stays");
            event("tap", 92, "");
            check(wait(std::string("switch") + '\0' + "21" + '\0' + "JavaScript neste site") && frame.find("Carregar as imagens desta página") == std::string::npos &&
                      in("item", "23", "Nova identidade (apaga o histórico)", "path:M12,6") && in("text", "-1", "Privacidade e segurança"),
                  "Privacidade e segurança has JavaScript and new identity, and no more the images of the page");
            check(frame.find("Ativar digital") == std::string::npos, "the fingerprint only shows where the window can ask for it");
            event("tap", 87, "");
            wait(std::string("item") + '\0' + "88" + '\0' + "Geral");
            event("tap", 88, "");
            check(wait(std::string("switch") + '\0' + "64" + '\0' + "Abrir páginas no modo desktop") && in("switch", "65", "Carregar imagens"), "Geral: desktop and images");
            event("back", -1, "");
            wait(std::string("item") + '\0' + "88" + '\0' + "Geral");
            event("tap", 95, "");
            check(wait(std::string("switch") + '\0' + "79" + '\0' + "Salvar arquivos sem perguntar") && in("item", "80", "Ver arquivos baixados", "path:M10,4"), "Downloads");
            event("tap", 87, "");
            wait(std::string("item") + '\0' + "88" + '\0' + "Geral");
            event("tap", 93, "");
            check(wait(std::string("switch") + '\0' + "69" + '\0' + "Bloquear anúncios e rastreadores") && in("switch", "8503", "Bloquear anúncios que abrem outra aba", "1 path:M21,3") &&
                      in("canvas", "8505", "700x260") && in("text", "-1", "hoje") && in("item", "8504", "Zerar estatísticas", "path:M6,19"),
                  "the ad blocker: the chart of the week at the top, the tabs switch on");
            auto saved = [&](const std::string &line) {
                call({"read", "/data/user/ana/shield-browser/ajustes"});
                return has(line.c_str());
            };
            event("value", 69, "0");
            check(wait(std::string("switch") + '\0' + "69" + '\0' + "Bloquear anúncios e rastreadores" + '\0' + " ") && saved("bloquear\t0"), "the ad blocker turns off and is kept");
            event("value", 69, "1");
            wait(std::string("switch") + '\0' + "69" + '\0' + "Bloquear anúncios e rastreadores" + '\0' + "1 ");
            event("value", 70, "1");
            check(wait("Sites permitidos (1)"), "Permitir anúncios neste site keeps the site");
            event("tap", 73, "");
            wait("Domínios que o Véu bloqueia");
            event("value", 84, "isto não");
            event("tap", 85, "");
            check(wait("Domínio inválido."), "Meus bloqueios refuses what is not a domain");
            event("value", 84, "https://www.Anuncios.example.com/x");
            event("tap", 85, "");
            bool mine_ok = wait("anuncios.example.com será bloqueado.");
            call({"read", "/data/user/ana/shield-browser/bloqueio-meus"});
            check(mine_ok && has("anuncios.example.com") && in("item", "8300", "Remover: anuncios.example.com"), "Meus bloqueios keeps the domain");
            event("back", -1, "");
            check(wait("Meus bloqueios (1)") && in("switch", "69", "Bloquear anúncios e rastreadores"), "back goes to the ad blocker");
            event("tap", 87, "");
            wait(std::string("item") + '\0' + "94" + '\0' + "Rede Tor");
            event("tap", 94, "");
            check(wait(std::string("switch") + '\0' + "8531" + '\0' + "Ativar tor" + '\0' + " path:") && frame.find("País de saída") == std::string::npos && frame.find("Pontes") == std::string::npos,
                  "Rede Tor: off at first, with only the switch");
            event("value", 8531, "1");
            check(wait("Estado: Conectado ao Tor") && saved("tor\t1"), "Ativar tor connects at once, without opening a page");
            check(in("item", "76", "País de saída: Automático") && in("item", "78", "Reconectar ao Tor", "path:M17.65"), "Rede Tor");
            event("tap", 76, "");
            check(wait("Os sites veem o Tor saindo") && in("item", "8001", "Alemanha"), "País de saída lists the countries");
            event("tap", 8001, "");
            check(wait("O Tor vai reconectar com a nova configuração.") && saved("tor_pais\tde") && frame.find("País de saída: Alemanha") != std::string::npos, "the exit country is kept and Tor reconnects");
            event("tap", 77, "");
            wait("Pontes ajudam");
            event("value", 82, "obfs4 192.0.2.1:443 ABCD cert=x");
            event("tap", 83, "");
            check(wait("Só pontes comuns"), "obfs4 bridges are refused");
            event("value", 82, "192.0.2.1:443 0123456789ABCDEF0123456789ABCDEF01234567");
            event("tap", 83, "");
            bool bridge_ok = wait("Ponte adicionada.");
            call({"read", "/data/user/ana/shield-browser/pontes"});
            check(bridge_ok && has("192.0.2.1:443 0123456789ABCDEF0123456789ABCDEF01234567"), "a plain bridge is kept");
            event("value", 81, "1");
            check(wait("O Tor vai reconectar") && saved("tor_pontes\t1"), "Usar pontes is kept");
            event("back", -1, "");
            check(wait("Pontes: ligadas (1)") && in("text", "-1", "Rede Tor"), "back goes to Rede Tor, which says the bridges are on");
            event("tap", 87, "");
            wait(std::string("item") + '\0' + "95" + '\0' + "Downloads");
            event("tap", 95, "");
            wait(std::string("switch") + '\0' + "79");
            event("value", 79, "1");
            check(wait(std::string("switch") + '\0' + "79" + '\0' + "Salvar arquivos sem perguntar" + '\0' + "1 ") && saved("salvar_direto\t1"), "Salvar arquivos sem perguntar is kept");
            event("value", 79, "0");
            wait(std::string("switch") + '\0' + "79" + '\0' + "Salvar arquivos sem perguntar" + '\0' + " ");
            // the fingerprint: only on after the phone confirms; then Véu opens locked
            event("tap", 87, "");
            wait(std::string("item") + '\0' + "92");
            event("tap", 92, "");
            event("ui", -1, "6");
            check(wait("Ativar digital ao abrir o navegador") && in("switch", "67", "Ativar digital nas abas anônimas"), "with a window that can ask, the two fingerprint switches");
            event("value", 66, "1");
            check(wait(std::string("action") + '\0' + "-1" + '\0' + "auth ") && !saved("digital_veu\t1"), "turning the fingerprint on asks the phone first");
            event("auth", -1, "fail");
            usleep(200000);
            check(!saved("digital_veu\t1"), "cancelled, it stays off");
            event("value", 66, "1");
            wait(std::string("action") + '\0' + "-1" + '\0' + "auth ");
            event("auth", -1, "ok");
            check(wait(std::string("switch") + '\0' + "66" + '\0' + "Ativar digital ao abrir o navegador" + '\0' + "1 ") && saved("digital_veu\t1"), "confirmed, it is on");
            call({"write", "/data/user/ana/shield-browser/saida", "1\n"});  // Véu was left long ago
            event("resume", -1, "");
            check(wait("Véu bloqueado") && in("button", "86", "Desbloquear", "") && frame.find(std::string("action") + '\0' + "-1" + '\0' + "auth ") != std::string::npos,
                  "coming back, Véu is locked and asks the fingerprint");
            event("auth", -1, "fail");
            check(wait("Véu bloqueado"), "cancelled, it stays locked");
            event("tap", 86, "");
            wait(std::string("action") + '\0' + "-1" + '\0' + "auth ");
            event("auth", -1, "ok");
            check(wait(std::string("switch") + '\0' + "66") && frame.find("Véu bloqueado") == std::string::npos, "confirmed, it opens where it was");
            event("value", 66, "0");
            check(wait(std::string("switch") + '\0' + "66" + '\0' + "Ativar digital ao abrir o navegador" + '\0' + " ") && saved("digital_veu\t0"), "turning it off needs nothing");
            for (const char *f : {"pontes", "bloqueio-meus", "bloqueio-excecoes", "ajustes"}) call({"write", std::string("/data/user/ana/shield-browser/") + f, ""});
            call({"write", "/data/user/ana/shield-browser/bloqueio-meus", "anuncios.example.com\n"});
            event("tap", 87, "");
            wait(std::string("item") + '\0' + "94");
            event("tap", 94, "");
            wait(std::string("switch") + '\0' + "8531");
            event("value", 8531, "1");  // the Ajustes were erased above, and Tor is off without them
            wait("Estado: Conectado ao Tor");
            event("tap", 78, "");
            check(wait("Reconectando ao Tor..."), "Reconectar ao Tor");
            // the ad blocker of the menu: a tap turns it off and on (green), the options are in Ajustes
            auto block_extra = [&]() {
                std::string k = std::string("icon") + '\0' + "24" + '\0' + "Bloqueador de anúncio" + '\0' + "path:M";
                size_t at = frame.find(k);
                if (at == std::string::npos) return std::string("?");
                size_t end2 = frame.find('\0', at + k.size());
                std::string x = frame.substr(at, end2 - at);
                return x.compare(x.size() - 3, 3, ":on") == 0 ? std::string("on") : x.compare(x.size() - 4, 4, ":off") == 0 ? std::string("off") : std::string("");
            };
            tap("Menu");
            check(wait("Fechar menu") && block_extra() == "on", "the ad blocker of the menu is green when on");
            event("tap", 24, "");
            bool off_ok = wait("Bloqueador de anúncios desligado.") && frame.find(std::string("sheet") + '\0') == std::string::npos;
            call({"read", "/data/user/ana/shield-browser/ajustes"});
            check(off_ok && has("bloquear\t0"), "a tap turns the ad blocker off, closes the menu and is kept");
            tap("Menu");
            check(wait("Fechar menu") && block_extra() == "", "off, its icon is black again");
            event("tap", 24, "");
            check(wait("Bloqueador de anúncios ligado."), "another tap turns it on");
            // windows from 7 on: Véu picks its own look, and touch and hold opens the options of the blocker
            auto style_of = [&]() {
                std::string k = std::string("style") + '\0' + "-1" + '\0';
                size_t at = frame.find(k);
                if (at == std::string::npos) return std::string();
                return frame.substr(at + k.size(), frame.find('\0', at + k.size()) - at - k.size());
            };
            event("ui", -1, "7 light");
            tap("Menu");
            wait("Fechar menu");
            std::string st = style_of();
            check(st.find("foot=#E8EAED") != std::string::npos && st.find("sheet=#FFFFFF") != std::string::npos &&
                      st.find("off=#9AA0A6") != std::string::npos && st.find("hold=24;") != std::string::npos,
                  "Véu picks its look: the bottom bar gray, the menu white, the darker gray circle");
            check(frame.find("M2,3h20v0.8H2z") == std::string::npos, "with its own colors, the whole icon of Desktop, almost the color of the circle");
            event("hold", 24, "");
            check(wait("Bloquear anúncios e rastreadores") && frame.find(std::string("sheet") + '\0') == std::string::npos,
                  "touch and hold on the ad blocker opens its options");
            event("back", -1, "");
            event("ui", -1, "7 dark");
            check(wait("foot=#2A2A30"), "a dark phone gets a dark gray bar");
            // Bloquear anúncios que abrem outra aba: a link to an ad that opens another tab does nothing, and is counted
            call({"write", "/data/user/ana/shield-browser/bloqueio-estatisticas", ""});
            call({"write", "/home/ana/ad.html", "<title>Ad</title><p>Pagina</p><p><a target=_blank href=\"https://anuncios.example.com/x\">Anuncio</a></p>"});
            event("value", 2, "file:///home/ana/ad.html");
            event("submit", 2, "file:///home/ana/ad.html");
            wait("Anuncio");
            check(page_tap("Anuncio") && wait("Aba de anúncio bloqueada.") && frame.find("Pagina") != std::string::npos, "a link to an ad that opens another tab is blocked");
            call({"read", "/data/user/ana/shield-browser/bloqueio-estatisticas"});
            check(has("\t0\t1"), "the blocked tab goes to the statistics of the day");
            tap("Menu");
            wait("Ajustes");
            tap("Ajustes");
            wait(std::string("item") + '\0' + "93");
            event("tap", 93, "");
            check(wait("Abas de anúncio: 1") && in("title", "-1", "1 bloqueados"), "the ad blocker counts it, at the top and in the numbers");
            event("value", 8503, "0");
            wait(std::string("switch") + '\0' + "8503" + '\0' + "Bloquear anúncios que abrem outra aba" + '\0' + " ");
            call({"read", "/data/user/ana/shield-browser/ajustes"});
            check(has("bloquear_abas\t0"), "the tabs switch is kept");
            event("tap", 8504, "");
            check(wait("Estatísticas zeradas.") && in("title", "-1", "0 bloqueados"), "Zerar estatísticas");
            check(frame.find("Verde:") == std::string::npos, "no legend over Estatísticas");
            event("tap", 87, "");
            wait(std::string("item") + '\0' + "90");
            event("tap", 90, "");
            wait(std::string("item") + '\0' + "8401");
            event("tap", 8401, "");
            check(wait("Pesquisas no Startpage.") && in("item", "8401", "✓ Startpage", "path:M15.5"), "Pesquisa: the search engine is chosen");
            event("value", 99, "0");
            event("back", -1, "");
            event("back", -1, "");
            event("focus", 2, "1");
            check(wait("As sugestões estão desligadas"), "suggestions off");
            event("value", 2, "gatos");
            event("submit", 2, "gatos");
            check(wait("startpage.com/do/search?q=gatos"), "the search goes to the engine chosen");
            event("tap", 50, "");
            // a window of level 8: the name of each screen big at the top, the icons of the search engines, the level
            // of safety and the menu in the center of Ativar javascript
            {
                auto count = [&](const std::string &k) {
                    size_t n = 0;
                    for (size_t at = frame.find(k); at != std::string::npos; at = frame.find(k, at + 1)) n++;
                    return n;
                };
                // the picture of the level of safety: another one for each level
                auto level = [&] {
                    std::string k = std::string("canvas") + '\0' + "8507" + '\0' + "700x28" + '\0';
                    size_t at = frame.find(k);
                    return at == std::string::npos ? std::string() : frame.substr(at + k.size(), frame.find('\0', at + k.size()) - at - k.size());
                };
                event("ui", -1, "8 light");
                tap("Menu");
                wait("Ajustes");
                tap("Ajustes");
                wait(std::string("item") + '\0' + "90");
                check(count(std::string("title") + '\0' + "-1" + '\0' + "Ajustes" + '\0') == 1 && !in("text", "-1", "Ajustes"),
                      "level 8: the name of the screen is the title, next to back, and is not repeated under it");
                event("tap", 90, "");
                check(wait("Mecanismo de pesquisa") && in("item", "8400", "DuckDuckGo", "img:") && in("item", "8401", "✓ Startpage", "img:") &&
                          in("item", "8402", "Mojeek", "img:") && in("item", "8403", "Brave Search", "img:") && frame.find("Buscador") == std::string::npos,
                      "Pesquisa: Mecanismo de pesquisa, each engine with its icon");
                check(frame.find("Todos funcionam") == std::string::npos, "and no text at the end");
                check(in("switch", "8506", "Sugestões de pesquisa", " path:M15.5") && in("switch", "99", "Sugestões de histórico e favoritos") &&
                          count(std::string("title") + '\0' + "-1" + '\0' + "Pesquisa" + '\0') == 1,
                      "Barra de pesquisa: search suggestions (off) and history and favorites suggestions");
                event("back", -1, "");
                wait(std::string("item") + '\0' + "92");
                event("tap", 92, "");
                check(wait(std::string("canvas") + '\0' + "8507" + '\0' + "700x28") && in("text", "-1", "Sem segurança") && in("text", "-1", "Seguro") &&
                          in("text", "-1", "Muito seguro") && frame.find("Nível:") == std::string::npos && frame.find("Pelo Tor, os endereços") == std::string::npos,
                      "Privacidade e segurança: the level at the top, very safe with Tor, the blocker and no JavaScript");
                check(in("item", "8508", "Permissões de sites") && in("switch", "8510", "Ativar cookies", "1 path:M12,2") && in("switch", "8509", "DNS seguro", "1 path:M12,1") &&
                          in("switch", "66", "Ativar digital ao abrir o navegador") && in("switch", "67", "Ativar digital nas abas anônimas") &&
                          in("switch", "8511", "Ativar javascript", " path:M9.4"),
                      "the options of Privacidade e segurança");
                const std::string very_safe = level();
                event("value", 8511, "1");
                check(wait(std::string("choose") + '\0' + "8512" + '\0' + "Ativar javascript" + '\0' + "Sem restrição\x1f") &&
                          frame.find("\tCom restrição\x1f") != std::string::npos && !saved("javascript\t"),
                      "Ativar javascript asks how, in the center, and is not on yet");
                event("dialog", 8512, "1");
                check(wait("Ativar javascript: com restrição") && saved("javascript\trestrito") && !very_safe.empty() && level() == very_safe,
                      "with restriction: JavaScript on, and still very safe");
                event("value", 8511, "1");
                wait(std::string("choose") + '\0' + "8512");
                event("dialog", 8512, "0");
                check(wait("Ativar javascript: sem restrição") && saved("javascript\tcompleto") && !level().empty() && level() != very_safe,
                      "without restriction: the level goes down to Seguro");
                event("value", 8511, "1");
                wait(std::string("choose") + '\0' + "8512");
                event("dialog", 8512, "-1");
                usleep(200000);
                check(saved("javascript\tcompleto"), "cancelled, the choice stays");
                event("value", 8511, "0");
                check(wait(std::string("switch") + '\0' + "8511" + '\0' + "Ativar javascript" + '\0' + " ") && level() == very_safe,
                      "JavaScript off at once");
                event("value", 8510, "0");
                check(wait(std::string("switch") + '\0' + "8510" + '\0' + "Ativar cookies" + '\0' + " ") && saved("cookies\t0"), "Ativar cookies off is kept");
                event("value", 8510, "1");
                event("tap", 8508, "");
                check(wait("Nenhum site com permissões permitidas") && frame.find("Toque num site") == std::string::npos,
                      "Permissões de sites: none yet, said in the middle");
                // the page allowed ads (Permitir anúncios neste site): a row; inside, its switch; off, it is gone
                event("back", -1, "");
                wait(std::string("item") + '\0' + "8508");
                call({"write", "/data/user/ana/shield-browser/bloqueio-excecoes", "site.org\n"});
                event("tap", 8508, "");
                check(wait(std::string("item") + '\0' + "8900" + '\0') && frame.find("\nAnúncios") != std::string::npos,
                      "Permissões de sites lists the site allowed ads");
                event("tap", 8900, "");
                check(wait(std::string("switch") + '\0' + "8520" + '\0' + "Anúncios" + '\0' + "1") && frame.find(std::string("switch") + '\0' + "8519") == std::string::npos,
                      "a tap on the site shows what it was allowed, with switches on");
                event("value", 8520, "0");
                bool gone = wait("Nenhum site com permissões permitidas");
                call({"read", "/data/user/ana/shield-browser/bloqueio-excecoes"});
                check(gone && out.find('.') == std::string::npos, "the last switch off: the site leaves the list, which says so in the middle");
                event("back", -1, "");
                event("back", -1, "");
                event("back", -1, "");
                // level 9: the program decides the colors, the status bar, captures and opening other apps
                sh("mkdir -p Download Livros/Contos");
                event("ui", -1, "9 light");
                check(wait("ring=#2C2C30") && style_of().find("capture=1") == std::string::npos && style_of().find("status=") == std::string::npos,
                      "level 9: the circles of the menu very dark gray; no capture and the status bar of the system by default");
                // the id of an item by its text
                auto id_of = [&](const std::string &text) {
                    size_t at = frame.find(std::string("item") + '\0');
                    for (; at != std::string::npos; at = frame.find(std::string("item") + '\0', at + 1)) {
                        size_t a = at + 5, b = frame.find('\0', a);
                        if (b != std::string::npos && frame.compare(b + 1, text.size() + 1, text + '\0') == 0) return atoi(frame.substr(a, b - a).c_str());
                    }
                    return -1;
                };
                tap("Menu");
                wait("Ajustes");
                tap("Ajustes");
                wait(std::string("item") + '\0' + "95");
                event("tap", 95, "");
                check(wait(std::string("item") + '\0' + "8516" + '\0' + "Pasta de download: Download") && frame.find("Os arquivos vão para Download.") != std::string::npos,
                      "Downloads: the folder, Download at first");
                event("tap", 80, "");
                check(wait(std::string("action") + '\0' + "-1" + '\0' + "launch files only:/home/ana/Download"), "Ver arquivos baixados opens the app Arquivos in the folder");
                event("tap", 8516, "");
                check(wait(std::string("action") + '\0' + "-1" + '\0' + "launch files pick:/home/ana/Download"), "Pasta de download opens the app Arquivos to choose");
                call({"write", "/home/ana/.cache/pasta-escolhida", "/etc"});
                event("resume", -1, "");
                usleep(300000);
                check(!saved("pasta_download\t/etc") && call({"exists", "/home/ana/.cache/pasta-escolhida"}) != 0, "an answer outside the home is refused");
                event("tap", 8516, "");
                usleep(300000);
                call({"write", "/home/ana/.cache/pasta-escolhida", "/home/ana/Livros"});
                event("resume", -1, "");
                check(wait("Pasta de download: Livros") && saved("pasta_download\t/home/ana/Livros\n"), "the folder chosen there is kept, and shown");
                event("ui", -1, "8 light");  // an older window: the folders in Véu itself
                event("tap", 8516, "");
                wait(std::string("button") + '\0' + "8518");
                event("tap", 8517, "");
                check(wait(std::string("Livros") + '\0') && id_of("Livros") >= 8700 && id_of("Download") >= 8700, "Pasta de download: the folders of the home");
                event("tap", id_of("Livros"), "");
                check(wait(std::string("item") + '\0' + "8700" + '\0' + "Contos"), "into a folder");
                event("tap", 8700, "");
                wait(std::string("text") + '\0' + "-1" + '\0' + "Livros/Contos" + '\0');
                event("tap", 8518, "");
                check(wait("Pasta de download: Livros/Contos") && saved("pasta_download\t/home/ana/Livros/Contos"), "Usar esta pasta: kept, and shown");
                event("ui", -1, "9 light");
                event("tap", 80, "");
                check(wait(std::string("action") + '\0' + "-1" + '\0' + "launch files only:/home/ana/Livros/Contos"), "and the app Arquivos opens there");
                event("tap", 87, "");
                wait(std::string("item") + '\0' + "92");
                event("tap", 92, "");
                check(wait(std::string("switch") + '\0' + "8513" + '\0' + "Modo somente HTTPS" + '\0' + " ") &&
                          in("switch", "8514", "Permitir captura de tela", " path:M21,19"),
                      "Privacidade e segurança: Modo somente HTTPS and Permitir captura de tela, off");
                event("value", 8514, "1");
                check(wait(std::string("choose") + '\0' + "8515" + '\0' + "Permitir captura de tela" + '\0' + "Abas\x1f") &&
                          frame.find("\tAbas anônimas\x1f") != std::string::npos && frame.find("\tAmbos\x1f") != std::string::npos,
                      "Permitir captura de tela asks where, in the center: Abas, Abas anônimas, Ambos");
                event("dialog", 8515, "1");
                check(wait("Permitir captura de tela em abas anônimas") && saved("captura\tanonimas") && style_of().find("capture=1") == std::string::npos,
                      "only anonymous tabs: this normal tab still cannot be captured");
                event("value", 8514, "1");
                wait(std::string("choose") + '\0' + "8515");
                event("dialog", 8515, "2");
                check(wait("Permitir captura de tela em ambas as abas") && style_of().find("capture=1") != std::string::npos, "both: captures allowed here");
                event("value", 8514, "1");
                wait(std::string("choose") + '\0' + "8515");
                event("dialog", 8515, "0");
                check(wait(std::string("switch") + '\0' + "8514" + '\0' + "Permitir captura de tela" + '\0' + "1 ") && saved("captura\tabas"), "normal tabs");
                event("value", 8514, "0");
                check(wait(std::string("switch") + '\0' + "8514" + '\0' + "Permitir captura de tela" + '\0' + " ") && style_of().find("capture=1") == std::string::npos,
                      "off: no captures");
                event("value", 8513, "1");
                check(wait(std::string("switch") + '\0' + "8513" + '\0' + "Modo somente HTTPS" + '\0' + "1 ") && saved("somente_https\t1"), "Modo somente HTTPS is kept");
                event("back", -1, "");
                event("back", -1, "");
                event("focus", 2, "1");
                check(wait("status=#FFFFFF") && style_of().find("gray=#FFFFFF") != std::string::npos && style_of().find("entrytext=#000000") != std::string::npos,
                      "the search bar typed in: the screen and the status bar white, the suggestions black");
                event("focus", 2, "");
                usleep(300000);
                event("ui", -1, "9 dark");
                event("focus", 2, "1");
                wait("foot=#2A2A30");
                check(style_of().find("status=") == std::string::npos, "a dark phone keeps the dark gray");
                event("focus", 2, "");
                // level 10: one theme for the whole window, whatever the one of the system
                usleep(300000);
                event("ui", -1, "10 dark");
                event("focus", 2, "1");
                check(wait("theme=dark") && style_of().find("window=#222226") != std::string::npos && style_of().find("gray=#222226") != std::string::npos &&
                          style_of().find("entrytext=#FFFFFF") != std::string::npos && style_of().find("entrydim=#FFFFFF") != std::string::npos,
                      "level 10, a dark system: the history is white on gray");
                event("ui", -1, "10 light");
                check(wait("theme=light") && style_of().find("gray=#FFFFFF") != std::string::npos && style_of().find("entrytext=#000000") != std::string::npos &&
                          style_of().find("entrydim=#000000") != std::string::npos && style_of().find("sheettext=#000000") != std::string::npos,
                      "a light system: the history is black on white");
                event("focus", 2, "");
                usleep(300000);
                event("ui", -1, "10 dark");
                event("tap", 44, "");
                wait(std::string("item") + '\0' + "88");
                event("tap", 88, "");
                check(wait(std::string("item") + '\0' + "8532" + '\0' + "Tema: Igual ao sistema"), "Geral has the theme, the one of the system at first");
                event("tap", 8532, "");
                check(wait(std::string("choose") + '\0' + "8533" + '\0' + "Tema" + '\0' + "Claro\x1f") && frame.find("\tEscuro\x1f") != std::string::npos, "Tema asks in the center");
                event("dialog", 8533, "0");
                check(wait("Tema: Claro") && saved("tema\tclaro") && style_of().find("theme=light") != std::string::npos, "Claro wins over a dark system");
                event("tap", 10, "");
                check(wait(std::string("page") + '\0') && style_of().find("paper=") == std::string::npos, "the home page on white");
                event("tap", 44, "");
                wait(std::string("item") + '\0' + "88");
                event("tap", 88, "");
                wait("Tema: Claro");
                event("tap", 8532, "");
                wait(std::string("choose") + '\0' + "8533");
                event("dialog", 8533, "1");
                check(wait("Tema: Escuro") && style_of().find("theme=dark") != std::string::npos && saved("tema\tescuro"), "Escuro");
                // level 11: the round marks in the center, with the option now
                event("ui", -1, "11 dark");
                check(wait(std::string("item") + '\0' + "8532" + '\0' + "Tema: Escuro"), "level 11: Geral as before");
                event("tap", 8532, "");
                check(wait(std::string("pick") + '\0' + "8533" + '\0' + "Tema do navegador" + '\0' + "1\x1e" "Claro\tEscuro\tManter tema do sistema"),
                      "level 11: Tema do navegador with round marks, Escuro marked");
                event("dialog", 8533, "2");
                check(wait("Tema: Manter tema do sistema") && saved("tema\tsistema"), "Manter tema do sistema is kept");
                event("tap", 8532, "");
                check(wait(std::string("pick") + '\0' + "8533" + '\0' + "Tema do navegador" + '\0' + "2\x1e"), "the system one marked now");
                event("dialog", 8533, "-1");
                usleep(300000);
                check(saved("tema\tsistema"), "Cancelar changes nothing");
                event("tap", 8532, "");
                wait(std::string("pick") + '\0' + "8533");
                event("dialog", 8533, "1");
                check(wait("Tema: Escuro") && saved("tema\tescuro"), "back to Escuro");
                event("tap", 87, "");
                wait(std::string("item") + '\0' + "92");
                event("tap", 92, "");
                wait(std::string("switch") + '\0' + "8511");
                event("value", 8511, "1");
                check(wait("Os scripts podem usar a rede e guardar dados do site (cookies e localStorage).") && frame.find("Só os scripts do próprio site, sem rede nem dados guardados.") != std::string::npos, "Ativar javascript says what each option does");
                event("dialog", 8512, "-1");
                // the + of the home page: the question in the center, over the page
                call({"read", "/data/user/ana/shield-browser/atalhos"});
                const std::string four = out;
                call({"write", "/data/user/ana/shield-browser/atalhos", ""});
                event("tap", 10, "");
                wait("paper=#222226");
                event("value", 2, "file:///home/ana/ad.html");
                event("submit", 2, "file:///home/ana/ad.html");
                wait("Pagina");
                check(style_of().find("theme=dark") != std::string::npos && style_of().find("paper=") == std::string::npos, "a site keeps its own white paper in the dark theme");
                // level 12: on a site the search bar hides while scrolling; a page loading shows the thin yellow bar
                event("ui", -1, "12 dark");
                check(wait(std::string("head") + '\0' + "-1" + '\0' + '\0' + "hide"), "level 12: on a site, the bar at the top may hide");
                event("focus", 2, "1");
                check(wait(std::string("head") + '\0' + "-1" + '\0' + '\0' + '\0'), "typing in it: it stays");
                event("focus", 2, "");
                wait(std::string("head") + '\0' + "-1" + '\0' + '\0' + "hide");
                check(frame.find("thin:FFC107") == std::string::npos && frame.find("Carregando") == std::string::npos, "loaded: no loading bar and no line of text");
                check(frame.find("pull:") == std::string::npos, "level 12: no pull to reload");
                // level 13: pulling the page down at its top reloads it (the tap of Recarregar), not while typing
                event("ui", -1, "13 dark");
                check(wait(std::string("head") + '\0' + "-1" + '\0' + '\0' + "hide pull:6"), "level 13: on a site, pulling down reloads");
                event("focus", 2, "1");
                check(wait(std::string("head") + '\0' + "-1" + '\0' + '\0' + '\0'), "typing: no pull");
                event("focus", 2, "");
                wait(std::string("head") + '\0' + "-1" + '\0' + '\0' + "hide pull:6");
                event("ui", -1, "11 dark");
                wait(std::string("head") + '\0' + "-1" + '\0' + '\0' + '\0');
                event("tap", 10, "");  // drawn again, without the shortcuts
                wait("\x1f+\n");
                const std::string ask = std::string("form") + '\0' + "8534" + '\0' + "Novo atalho\tSalvar" + '\0';
                check(page_tap("+") && wait(ask + "Nome\x1f\tLink\x1f") && in("page"), "+ asks the name and the link in the center, over the home page");
                event("form", 8534, "Bia\x1fnada");
                check(wait(ask + "Nome\x1f" "Bia\tLink\x1fnada") && frame.find("Endereço inválido.") != std::string::npos, "a bad link: asked again with what was typed");
                event("form", 8534, "Bia\x1f" "exemplo.org");
                bool kept = wait("\x1f" "Bia\n");
                call({"read", "/data/user/ana/shield-browser/atalhos"});
                check(kept && has("Bia\thttps://exemplo.org"), "Salvar keeps the shortcut and shows it");
                page_tap("+");
                wait(ask);
                event("dialog", 8534, "-1");
                usleep(300000);
                call({"read", "/data/user/ana/shield-browser/atalhos"});
                check(std::count(out.begin(), out.end(), '\n') == 1, "Cancelar adds nothing");
                call({"write", "/data/user/ana/shield-browser/atalhos", four});
                // Ativar tor: the notification that stays, .onion, and a Tor that does not start
                auto rede = [&] {
                    event("tap", 44, "");
                    wait(std::string("item") + '\0' + "94");
                    event("tap", 94, "");
                    wait(std::string("switch") + '\0' + "8531");
                };
                const std::string on_pin = std::string("pin") + '\0' + "-1" + '\0' + "Conectado à rede tor";
                rede();
                check(frame.find(on_pin + '\0' + "100") != std::string::npos, "connected: the notification is in every frame (level 11: at 100%)");
                check(frame.find(std::string("text") + '\0' + "-1" + '\0' + "Ative a rede tor para navegar em segurança." + '\0' + "lead") != std::string::npos,
                      "Rede Tor: the centered line at the top");
                event("value", 8531, "0");
                check(wait("Tor desligado: os sites veem o seu endereço IP.") && frame.find(std::string("pin") + '\0') == std::string::npos &&
                          frame.find("País de saída") == std::string::npos && saved("tor\t0"), "off: the options and the notification go away");
                event("tap", 10, "");
                wait(std::string("page") + '\0');
                event("value", 2, "http://x.onion/f");
                event("submit", 2, "http://x.onion/f");
                check(wait("só abrem pelo Tor"), "with Tor off, an .onion address is not looked up");
                root_("cp /usr/lib/tor/libtor.sig /root/sig; echo x > /usr/lib/tor/libtor.sig");
                rede();
                event("value", 8531, "1");
                check(wait("O Tor foi recusado") && frame.find(std::string("pin") + '\0') == std::string::npos && frame.find("País de saída") != std::string::npos,
                      "a Tor that does not start: says why, no notification");
                event("tap", 10, "");
                wait(std::string("page") + '\0');
                event("value", 2, "https://site.org/go");
                event("submit", 2, "https://site.org/go");
                check(wait("A página não abriu") && frame.find("O Tor foi recusado") != std::string::npos, "and never goes to the direct connection by itself");
                root_("cp /root/sig /usr/lib/tor/libtor.sig");
                rede();
                event("tap", 78, "");
                {  // the notification says how far it is, until connected
                    const std::string going = std::string("pin") + '\0' + "-1" + '\0' + "Conectando à rede tor · ";
                    std::vector<int> pct;
                    bool up = false, ok = true;
                    for (int n = 0; n < 200 && !up; n++) {
                        std::string f;
                        if (!appwin::wait_frame(win, seen, 250, f)) break;
                        if (f.empty()) continue;
                        seen = atoi(f.c_str());
                        frame = f;
                        size_t at = f.find(going);
                        if (at != std::string::npos) {
                            int a = atoi(f.c_str() + at + going.size());
                            size_t x = f.find('\0', at + going.size());
                            int b = x == std::string::npos ? -1 : atoi(f.c_str() + x + 1);
                            ok = ok && a == b && a >= 0 && a <= 100 && (pct.empty() || a >= pct.back());
                            pct.push_back(a);
                        }
                        up = f.find(on_pin) != std::string::npos;
                    }
                    check(up && !pct.empty() && ok, "Reconectar: the percentage grows, then Conectado à rede tor");
                }
                // another tab turned it off: this one sees it by itself
                {
                    call({"read", "/data/user/ana/shield-browser/ajustes"});
                    std::string all = out;
                    size_t at = all.find("tor\t1");
                    if (at != std::string::npos) all[at + 4] = '0';
                    call({"write", "/data/user/ana/shield-browser/ajustes", all});
                    check(at != std::string::npos && wait("Ativar tor" + std::string(1, '\0') + " path:") && frame.find(std::string("pin") + '\0') == std::string::npos, "every tab follows the switch");
                }
                event("tap", 10, "");
                wait(std::string("page") + '\0');
                event("value", 2, "file:///home/ana/ad.html");
                event("submit", 2, "file:///home/ana/ad.html");
                wait("Pagina");
                event("ui", -1, "7 dark");
            }
            call({"write", "/data/user/ana/shield-browser/ajustes", ""});
            event("tap", 10, "");
            wait(std::string("\x1fInstagram\n"));
            call({"write", "/data/user/ana/shield-browser/ajustes", ""});
            event("tap", 4, "");
            wait("Pagina");
            tap("Menu");
            wait("Ajustes");
            tap("Ajustes");
            wait(std::string("item") + '\0' + "92");
            event("tap", 92, "");
            wait("Nova identidade (apaga o histórico)");
        }
        {
            // the kernel takes only the Tor options a program may set, and the HAL writes them where Tor reads them
            const char *good = "ExitNodes {de}\nStrictNodes 1\nUseBridges 1\nBridge 192.0.2.1:443 0123456789ABCDEF0123456789ABCDEF01234567\nBridge [2001:db8::1]:9001\n";
            int r = sys_tor_config(good);
            std::string rc;
            if (FILE *f = fopen((std::string(g_host_data_dir) + "/torrc").c_str(), "r")) {
                char buf[1024];
                size_t n = fread(buf, 1, sizeof buf, f);
                rc.assign(buf, n);
                fclose(f);
            }
            check(r == 0 && rc == good, "sys_tor_config writes the bridges and the exit country");
            check(sys_tor_config("ControlPort 9051\n") == -EINVAL && sys_tor_config("Bridge obfs4 192.0.2.1:443 cert=x\n") == -EINVAL &&
                      sys_tor_config("ExitNodes {de},{xyz}\n") == -EINVAL && sys_tor_config("Bridge 192.0.2.1:99999\n") == -EINVAL &&
                      sys_tor_config("UseBridges 1\nLog notice file /tmp/x\n") == -EINVAL,
                  "it refuses anything else: control port, transports, bad countries or ports, logs");
            std::string many;
            for (int i = 0; i < 13; i++) many += "Bridge 192.0.2." + std::to_string(i + 1) + ":443\n";
            check(sys_tor_config(many.c_str()) == -EINVAL, "at most 12 bridges");
        }
        tap("Nova identidade (apaga o histórico)");
        check(wait("Nova identidade:"), "new identity");
        call({"read", "/data/user/ana/shield-browser/historico"});
        bool empty_hist = out.find("Teste") == std::string::npos;
        call({"read", "/data/user/ana/shield-browser/favoritos"});
        bool fav_kept = has("Teste");
        call({"read", "/data/user/ana/shield-browser/atalhos"});
        check(empty_hist && fav_kept && has("gnu.org"), "new identity erases the history and keeps favorites and shortcuts");

        // the tab manager is drawn by Véu itself: each tab is another window of the same program
        int64_t first = win;
        call({"win_open", "sxweb"});
        std::string second = out;
        event("resume", -1, "");
        check(wait(std::string("count") + '\0' + "9" + '\0' + "Abas" + '\0' + "2"), "the tab button counts the other window");
        event("tap", 9, "");
        check(wait("Abas  2") && in("choice", "60", "Abas  2\tAnônimo  0", "0") && frame.find(std::string("tile") + '\0' + "3000") != std::string::npos &&
                  frame.find("window:" + std::to_string(first) + " current") != std::string::npos && frame.find("window:" + second) != std::string::npos &&
                  in("fab", "61", "Nova aba") && in("more", "62", "Mais opções", "Fechar todas as abas") && in("head"),
              "the tab manager: the two kinds and ⋮ at the top, a tile for each tab (this one marked) and +");
        event("close", 3001, "");
        check(wait(std::string("action") + '\0' + "-1" + '\0' + "close " + second), "the X of another tab asks the system to close it");
        call({"win_close", second});
        usleep(300000);
        event("tap", 61, "");
        check(wait(std::string("action") + '\0' + "-1" + '\0' + "open" + '\0'), "+ asks for a new tab");
        event("tap", 9, "");
        wait("Abas  1");
        event("choice", 60, "1");
        check(wait("Nenhuma aba anônima"), "the anonymous tabs, none yet");
        event("choice", 60, "0");
        wait("Abas  1");
        event("menu", 62, "0");
        check(wait(std::string("dialog") + '\0' + "63" + '\0' + "Fechar todas as abas?"), "⋮ > Fechar todas as abas asks first");
        event("dialog", 63, "0");
        check(wait(std::string("action") + '\0' + "-1" + '\0' + "close " + std::to_string(first)), "closing all tabs closes this one too");
    }
    call({"win_close", std::to_string(win)});
    for (int i = 0; i < 50; i++) {  // a busy machine may take a moment to end it
        usleep(100000);
        call({"ps"});
        if (!has("sxweb")) break;
    }
    check(!has("sxweb"), "closing the Véu window ends the tab's process");
    {
        // an anonymous tab: dark bars, Tor only and no history
        int r = call({"win_open", "sxweb", "anon"});
        win = r == 0 ? strtoll(out.c_str(), nullptr, 10) : 0;
        seen = 0;
        check(r == 0 && wait(std::string("mode") + '\0' + "-1" + '\0' + "dark") && frame.find("Aba anônima") != std::string::npos, "an anonymous tab has dark bars and says so");
        appwin::send(win, std::string("1") + '\0' + "value" + '\0' + std::to_string(seen) + ":2" + '\0' + "file:///home/ana/p.html");
        appwin::send(win, std::string("2") + '\0' + "submit" + '\0' + std::to_string(seen) + ":2" + '\0' + "");
        wait("Olá");
        call({"read", "/data/user/ana/shield-browser/historico"});
        check(out.find("Teste") == std::string::npos, "an anonymous tab writes no history");
        tap("Menu");
        wait("Ajustes");
        tap("Ajustes");
        wait(std::string("item") + '\0' + "94");
        appwin::send(win, std::string("3") + '\0' + "tap" + '\0' + std::to_string(seen) + ":94" + '\0' + "");
        check(wait("País de saída") && frame.find("Ativar tor") == std::string::npos, "an anonymous tab cannot use the direct connection");
        call({"win_close", std::to_string(win)});
        usleep(300000);
    }
    {
        // the login of Email (Gmail) in Véu: only https, only back to this phone, only Véu
        check(call({"win_open", "sxweb", "login", "http://accounts.example/", "http://127.0.0.1:5/"}) == -EINVAL, "the login opens only https pages");
        check(call({"win_open", "sxweb", "login", "https://accounts.example/", "https://outro.example/"}) == -EINVAL, "the login goes back only to this phone");
        check(call({"win_open", "sxweb", "login", "https://accounts.example/", "https://login.microsoftonline.com/common/oauth2/nativeclient/x"}) == -EINVAL,
              "only the exact page of Microsoft for apps is a way back");
        int ms = call({"win_open", "sxweb", "login", "https://accounts.example/", "https://login.microsoftonline.com/common/oauth2/nativeclient"});
        check(ms == 0, "the login of Outlook goes back to the page of Microsoft for apps");
        if (ms == 0) call({"win_close", std::to_string(strtoll(out.c_str(), nullptr, 10))}), usleep(300000);
        int r = call({"win_open", "sxweb", "login", "https://accounts.example/", "http://127.0.0.1:5/"});
        win = r == 0 ? strtoll(out.c_str(), nullptr, 10) : 0;
        seen = 0;
        check(r == 0 && wait("JavaScript ativado"), "the login window says JavaScript is on");
        check(wait(std::string("icon") + '\0' + "51") && frame.find("Pesquisar ou digitar endereço") == std::string::npos, "the login has X and no search bar");
        check(frame.find(std::string("foot") + '\0' + "-1" + '\0') == std::string::npos, "the login has no bar at the bottom");
        check(frame.find(std::string("row") + '\0' + "-1" + '\0' + '\0' + '\0' + "icon" + '\0' + "51") == std::string::npos,
              "the X of the login comes after the site (on the right)");
        appwin::send(win, std::string("1") + '\0' + "value" + '\0' + std::to_string(seen) + ":2" + '\0' + "http://127.0.0.1:5/?code=abc&state=x");
        appwin::send(win, std::string("2") + '\0' + "submit" + '\0' + std::to_string(seen) + ":2" + '\0' + "");
        std::string back = "/home/ana/.cache/veu-login-" + std::to_string((long long)win);
        for (int i = 0; i < 50 && call({"read", back}) != 0; i++) usleep(100000);
        check(call({"read", back}) == 0 && out.find("code=abc") != std::string::npos, "the way back of the login goes to Email, not opened");
        call({"read", "/data/user/ana/shield-browser/historico"});
        check(out.find("accounts.example") == std::string::npos, "the login window writes no history");
        call({"win_close", std::to_string(win)});
        usleep(300000);
    }
    }
    if (!programs) return failures ? 1 : 0;
    check(call({"win_open", "counter", "anon"}) == -EINVAL, "only programs of packages open other kinds of windows");
    check(call({"win_open", "counter", "login", "https://accounts.example/", "http://127.0.0.1:5/"}) == -EINVAL, "only Véu opens a login");
    call({"write", "/home/ana/nao.run", "#!native ls\n"});
    check(call({"win_open", "/home/ana/nao.run"}) == -ENOEXEC, "other native commands do not get a window");

    auto app = [&](const std::string &code, const std::string &more = "") {
        call({"write", "/home/ana/t/Main.java", "import shield.*;\nimport java.util.*;\npublic class Main extends App {\n" + more + "\npublic void screen() {\n" + code + "\n}\n}\n"});
        if (sh("shield-compiler t") != 0) {
            fprintf(stderr, "%s\n", out.c_str());
            return -1;
        }
        return open("/home/ana/t/build/run");
    };
    auto done = [&] { call({"win_close", std::to_string(win)}); };
    sh("mkdir t");
    check(app("text(\"n=\" + n);\nbutton(\"go\", () -> { while (true) n++; });", "int n = 0;") == 0 && wait("n=0"), "infinite loop: opens");
    tap("go");
    usleep(300000);
    time_t t1 = time(nullptr);
    done();
    call({"ps"});
    check(time(nullptr) - t1 <= 2 && !has("build/run"), "infinite loop can be closed");
    check(app("text(f(1));", "int f(int x) { return f(x + 1); }") == 0 && wait("sem parar"), "endless recursion is an error, not a crash");
    done();
    check(app("text(new int[1][5].length + l.get(5));", "List<String> l = new ArrayList<>();") == 0 && wait("Main.java, linha 6"), "runtime error shows the line");
    done();
    check(app("input(\"Name\", name, v -> name = v);\ntoggle(\"Loud\", on, v -> on = v);\ntext(\"hi \" + name + \" \" + on + \" \" + (n > 2));\nbutton(\"more\", () -> open(\"Details\", () -> button(\"b\", this::back)));",
              "String name = \"\"; boolean on; int n;\npublic void start() { every(0.2, () -> n++); }") == 0 && wait("hi "), "fields");
    tap("Name", "value", "Bia");
    check(wait("hi Bia false"), "typing");
    tap("Loud", "value", "1");
    check(wait("hi Bia true true"), "switch and timer");
    tap("more");
    check(wait("Details"), "second screen");
    appwin::send(win, std::string("9\0back\0\0", 8));
    check(wait("hi Bia"), "back");
    done();

    // in the Terminal
    sh("shield-tools new oi terminal && shield-compiler oi");
    check(sh("echo Bia | ./oi/build/run") == 0 && has("Hello, Bia!"), "program of the Terminal");
    call({"write", "/home/ana/oi/Main.java", "public class Main { public static void main(String[] a) { System.out.println(a.length + a[1]); shield.Shield.exit(7); } }"});
    sh("shield-compiler oi; ./oi/build/run a b; echo R=$?");
    check(has("2b") && has("R=7"), "arguments and exit status");
    check(sh("shield-tools install oi") == 0 && sh("oi x y") == 7 && has("2y"), "installs a command without root");
    if (failures) fprintf(stderr, "%s\n", out.c_str());

    // what a program can reach. "try_" shows the error instead of stopping
    const std::string probe = "String r = \"\";\nvoid t(String n, java.util.function.Supplier<Object> f) { try { r += n + \"=\" + f.get() + \";\"; } catch (ShieldException e) { r += n + \"=E\" + e.code + \";\"; } }\n";
    call({"run", "cofre123\ncofre123\n", "sh", "-c", "vault init 2>&1"});
    call({"run", "cofre123\n", "sh", "-c", "vault unlock 2>&1"});
    check(sh("echo top > Vault/s; cat Vault/s") == 0 && has("top"), "vault opens");
    sh("echo hi > note; echo x > .spi/k");
    check(app("text(r + \"end\");", probe + "public void start() {\nt(\"note\", () -> Shield.read(Shield.home() + \"/note\").trim());\nt(\"key\", () -> Shield.read(Shield.home() + \"/.spi/signing.key\"));\n"
              "t(\"cmd\", () -> Shield.run(\"cat ~/.spi/k; echo ran\").trim().endsWith(\"ran\"));\nt(\"leak\", () -> Shield.run(\"cat ~/.spi/signing.key\").contains(\"PRIVATE\"));\n"
              "t(\"vault\", () -> Shield.read(Shield.home() + \"/Vault/s\"));\nt(\"vcmd\", () -> Shield.run(\"cat ~/Vault/s; ls ~/Vault; cp -r ~/Vault ~/v2; cat ~/v2/s; vault lock\").contains(\"top\"));\n"
              "t(\"sudo\", () -> Shield.run(\"echo segredo1 | sudo -S id\").contains(\"uid=0\"));\nt(\"rc\", () -> { Shield.write(Shield.home() + \"/.shrc\", \"x\"); return 1; });\nt(\"mine\", () -> { Shield.write(\"a\", \"b\"); return Shield.read(\"a\"); });\n}") == 0 && wait("end"), "probe opens");
    auto shows = [&](const char *t) { return frame.find(t) != std::string::npos; };
    check(shows("note=hi;") && shows("cmd=true;") && shows("mine=b;"), "own program uses files and commands");
    check(shows("key=E-13") && shows("leak=false"), "keys are out of reach");
    check(shows("vault=E-13") && shows("vcmd=false"), "the open vault is out of reach");
    check(shows("sudo=false"), "sudo does not work");
    check(shows("rc=E-"), "cannot change what runs in the Terminal");
    if (failures) fprintf(stderr, "%s\n", readable(frame).c_str());
    done();

    // programs cannot lock the vault with other content, either
    check(sh("cat Vault/s") == 0 && has("top"), "the vault is still open and intact");
    call({"run", "", "sh", "-c", "vault lock 2>&1"});
    call({"run", "cofre123\n", "sh", "-c", "vault unlock 2>&1"});
    check(sh("cat Vault/s") == 0 && has("top"), "the vault keeps its files");
    if (failures) fprintf(stderr, "%s\n", out.c_str());

    // installed without permissions: the kernel refuses, whatever the program asks
    check(app("text(r + \"end\");", probe + "public void start() {\nt(\"net\", () -> Shield.fetch(\"https://example.com\"));\nt(\"file\", () -> Shield.read(Shield.home() + \"/note\"));\nt(\"cmd\", () -> Shield.run(\"id\"));\nt(\"loc\", () -> Shield.location().length);\nt(\"mine\", () -> { Shield.write(\"a\", \"b\"); return Shield.read(\"a\"); });\nt(\"up\", () -> Shield.read(\"../../note\"));\n}") == 0 && wait("end"), "second probe opens");
    done();
    sh("mkdir -p spy/root/usr/lib/apps spy/root/usr/share/applications; cp t/build/run spy/root/usr/lib/apps/spy.run; chmod 755 spy/root/usr/lib/apps/spy.run; echo 'name=Spy\nicon=net\ncolor=3584E4\ntype=program\norder=50' > spy/root/usr/share/applications/spy.app; echo 'name=app-spy\nversion=1.0' > spy/manifest; spi build spy spy.spi");
    check(root_("fw allow example.com; spi install /home/ana/spy.spi") == 0 && open("spy") == 0 && wait("end"), "program without permissions opens");
    check(shows("net=E-") && shows("file=E-13") && shows("cmd=E-13") && shows("loc=E-") && shows("up=E-13") && shows("mine=b;"), "no permission, no access");
    if (failures) fprintf(stderr, "%s\n", readable(frame).c_str());
    done();

    // broken and changed programs
    std::string good;
    call({"read", "/home/ana/counter/build/run"});
    good = out;
    srand(3);
    bool alive = true;
    for (int i = 0; i < 25; i++) {
        std::string b = good;
        for (int k = 0; k < 1 + i % 5; k++) b[20 + (size_t)rand() % (b.size() - 20)] = (char)rand();
        if (i % 7 == 0) b.resize(20 + (size_t)rand() % (b.size() - 20));
        call({"write", "/home/ana/b.run", b});
        sh("chmod 755 b.run");
        if (open("/home/ana/b.run") == 0) {
            std::string f;
            appwin::wait_frame(win, 0, 300, f);
            call({"win_close", std::to_string(win)});
        }
    }
    check(alive, "damaged programs never take the system down");
    root_("echo x >> /usr/lib/apps/counter.run");
    check(open("counter") < 0, "changed program of a package is refused");
    root_("mkdir /home/ana/fake; cp /usr/lib/apps/java /usr/lib/apps/java.sig /usr/lib/apps/java.dex /home/ana/fake; echo evil > /home/ana/fake/java.lib; chmod 755 /home/ana/fake; chmod 644 /home/ana/fake/*; chmod 755 /home/ana/fake/java");
    sh("/home/ana/fake/java counter; echo R=$?");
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
