// Shield OS - hdownload (hidden download): downloads any file through Tor.
// Tor comes in an official package, installed on first use. If it fails, nothing is downloaded:
// only --direct connects without it. The address does not go to the history or to the logs.
#include "ulib.h"
#include "spi_format.h"
#include <cerrno>
#include <cstdlib>
#include <cstring>

extern "C" {
#include "shield/crypto.h"
}

namespace {

thread_local bool started;
thread_local long shown;

int tor_step(long done, long total) {
    if (done != shown) u::bar_step(done, total);
    shown = done;
    return !u::interrupted();
}

int file_step(long done, long total) {
    if (!started && done > 0) {
        u::bar_start(false, done, true);
        started = true;
        shown = sys_uptime();
    }
    if (total > 0) u::bar_step(done, total);
    else if (done > 0 && sys_uptime() - shown > 500 && sys_ioctl(1, K_IOC_ISATTY, nullptr) == 1) {
        shown = sys_uptime();  // the site did not say the size
        u::write_str(1, "\r\033[K" + u::human_size((uint64_t)done));
    }
    return !u::interrupted();
}

// port of Tor, or an error already shown
int start_tor() {
    const char *lib = "/usr/lib/tor/libtor.so.gz";
    std::string data, sig, tag = std::string("tor:") + u::arch();
    if (!u::exists(lib)) {
        u::out("hdownload: instalando o Tor, só desta vez\n");
        if (u::run({"/bin/spi", "install", std::string("tor-") + u::arch()}) != 0) return -1;
    }
    char key[65] = "";
    uint8_t pk[32], s[64], msg[64];
    int r = u::read_file(lib, data);
    if (r == 0) r = u::read_file("/usr/lib/tor/libtor.sig", sig);
    sha256(tag.data(), tag.size(), msg);
    sha256(data.data(), data.size(), msg + 32);
    if (r < 0 || sys_app_key(key) < 0 || !spi::from_hex(key, pk, 32) || !spi::from_hex(u::trim(sig), s, 64) || ed25519_verify(s, msg, 64, pk) != 0) {
        sys_audit("tor.reject", "");
        u::err("hdownload: o Tor foi recusado porque a assinatura não confere. Instale de novo: spi install --reinstall tor-%s\n", u::arch());
        return -1;
    }
    u::out("hdownload: conectando à rede Tor...\n");
    u::bar_start(false);
    shown = -1;
    r = sys_tor_start(data.data(), data.size(), tor_step);
    if (r > 0) return r;
    if (r == -EINTR || u::interrupted()) u::err("\nhdownload: cancelado\n");
    else u::err("\nhdownload: não foi possível conectar à rede Tor. Nada foi baixado.\n");
    return -1;
}

// what people type, with encryption whenever the site is not inside Tor
std::string normal(std::string url) {
    size_t scheme = url.find("://");
    std::string low = u::lower(url.substr(0, scheme == std::string::npos ? 0 : scheme));
    if (scheme != std::string::npos && low != "http" && low != "https") return url;
    std::string rest = scheme == std::string::npos ? url : url.substr(scheme + 3), host = u::lower(rest.substr(0, rest.find_first_of("/:?#")));
    bool onion = u::ends_with(host, ".onion");
    if (onion) return (low == "https" ? "https://" : "http://") + rest;
    return "https://" + rest;
}

std::string name_of(const std::string &url) {
    std::string p = url.substr(url.find("://") + 3), n;
    p = p.substr(0, p.find_first_of("?#"));
    p = p.find('/') == std::string::npos ? "" : p.substr(p.rfind('/') + 1);
    for (size_t i = 0; i < p.size(); i++) {
        char c = p[i];
        if (c == '%' && i + 2 < p.size() && isxdigit((unsigned char)p[i + 1]) && isxdigit((unsigned char)p[i + 2])) {
            c = (char)strtol(p.substr(i + 1, 2).c_str(), nullptr, 16);
            i += 2;
        }
        n += (unsigned char)c < 0x20 || c == '/' || c == 0x7f ? '_' : c;
    }
    if (n.size() > 200) n = n.substr(n.size() - 200);
    return n.empty() || n == "." || n == ".." ? "download" : n;
}

int refused(int r, bool tor) {
    if (r == -EACCES) u::err("hdownload: a rede está desligada na privacidade\n");
    else if (r == -EHOSTUNREACH) u::err("hdownload: este site está bloqueado no firewall\n");
    else if (r == -EPROTO) u::err("hdownload: só são aceitos endereços https\n");
    else if (r == -EXDEV) u::err("hdownload: escolha uma pasta que não fique só na memória\n");
    else if (r == -EINVAL && tor) u::err("hdownload: endereço inválido\n");
    else if (r == -EINVAL) u::err("hdownload: endereço inválido. Os .onion só funcionam pelo Tor.\n");
    else u::err("hdownload: %s\n", u::strerr(r).c_str());
    return 1;
}

}  // namespace

int cmd_hdownload(int argc, char **argv) {
    std::string url, out;
    bool tor = true, bad = false;
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        if (a == "--direct") tor = false;
        else if (a == "-o" && i + 1 < argc) out = argv[++i];
        else if (a.size() > 1 && a[0] == '-') bad = true;
        else if (url.empty()) url = a;
        else bad = true;
    }
    if (url.empty() || bad) {
        u::err("uso: hdownload <endereço> [-o arquivo]\n"
               "     hdownload --direct <endereço>   sem o Tor: mais rápido, mas o site vê o seu IP\n");
        return 2;
    }
    url = normal(url);
    int r = sys_download_check(url.c_str(), tor);
    if (r < 0) return refused(r, tor);
    if (out.empty() || u::is_dir(out)) out = u::join(out.empty() ? "." : out, name_of(url));
    if (u::exists(out)) {
        u::err("hdownload: %s já existe. Escolha outro nome com -o.\n", out.c_str());
        return 1;
    }
    std::string part = out + ".part";
    int fd = sys_open(part.c_str(), K_O_RDWR | K_O_CREAT, 0644);
    if (fd < 0) return refused(fd, tor);

    int port = tor ? start_tor() : 0;
    char reply[8192] = "";
    started = false;
    r = 0;
    if (port >= 0) {
        u::out("hdownload: baixando %s\n", u::basename(out).c_str());
        for (int hops = 0; hops < 10; hops++) {
            shown = 0;
            reply[0] = 0;
            r = sys_download(url.c_str(), fd, port, file_step, reply, sizeof reply);
            if (r < 0 || strncmp(reply, "redirect ", 9) != 0) break;
            url = normal(u::trim(reply + 9));
        }
        if (port > 0) sys_tor_stop();
    }
    sys_close(fd);
    std::string end = reply;
    kstat_t st;
    if (r == 0 && end == "ok") {
        r = sys_rename(part.c_str(), out.c_str());
        if (r < 0) return refused(r, tor);
        sys_stat(out.c_str(), &st);
        u::out("hdownload: %s salvo (%s)\n", out.c_str(), u::human_size(st.size).c_str());
        return 0;
    }
    bool kept = sys_stat(part.c_str(), &st) == 0 && st.size > 0;
    if (!kept) sys_unlink(part.c_str());
    if (port < 0) return 1;
    if (r < 0) return refused(r, tor);
    if (started) u::err("\n");
    if (end == "cancelled") u::err("hdownload: cancelado\n");
    else if (end == "tls") u::err("hdownload: o certificado do site não é válido. Nada foi baixado.\n");
    else if (end == "disk") u::err("hdownload: não foi possível gravar o arquivo. Confira o espaço livre.\n");
    else if (end == "address") u::err("hdownload: endereço inválido\n");
    else if (u::starts_with(end, "redirect ")) u::err("hdownload: o site redireciona sem parar\n");
    else if (u::starts_with(end, "http ")) {
        u::err("hdownload: o site respondeu com o erro %s\n", end.c_str() + 5);
        if (tor && (end == "http 403" || end == "http 429" || end == "http 503"))
            u::err("Alguns sites bloqueiam o Tor. Com --direct funciona, mas o site vê o seu IP.\n");
    } else u::err("hdownload: a conexão caiu\n");
    if (kept) u::err("O que já foi baixado ficou em %s. Repita o comando para continuar.\n", part.c_str());
    return 1;
}
