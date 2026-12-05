// Shield OS - runs developer tools that come in signed packages (the Java compiler).
// The tool is Java code downloaded with its package. It receives the arguments and the files of
// the project, and answers with a message and the files to write. It never touches the system.
#include "ulib.h"
#include "spi_format.h"
#include <cstdlib>
#include <cstring>

namespace {

void put(std::string &o, const std::string &s) {
    for (int i = 0; i < 4; i++) o += (char)((s.size() >> (8 * i)) & 0xff);
    o += s;
}

bool take(const std::string &s, size_t &i, std::string &out) {
    if (s.size() - i < 4) return false;
    size_t n = 0;
    for (int k = 0; k < 4; k++) n |= (size_t)(unsigned char)s[i++] << (8 * k);
    if (n > s.size() - i) return false;
    out = s.substr(i, n);
    i += n;
    return true;
}

// breaks long lines between words; lines of code (which start with spaces) stay as they are
std::string wrap(const std::string &text, int width) {
    std::string o;
    for (auto &l : u::split(text, '\n', false)) {
        if (!o.empty()) o += '\n';
        int col = 0, at = 0;  // column of the last space, and where it is in "o"
        size_t space = 0;
        for (size_t i = 0; i < l.size(); i++) {
            if (l[i] == '\033') {  // colors take no room
                while (i < l.size() && l[i] != 'm') o += l[i++];
                o += 'm';
                continue;
            }
            if (((unsigned char)l[i] & 0xc0) != 0x80) col++;
            if (l[i] == ' ') space = o.size(), at = col;
            if (col > width && space && l.compare(0, 2, "  ")) {
                if (space == o.size()) {
                    o += '\n';
                    col = 0;
                    space = 0;
                    continue;
                }
                o[space] = '\n';
                col -= at;
                space = 0;
            }
            o += l[i];
        }
    }
    return o;
}

}  // namespace

int cmd_devtool(int argc, char **argv) {
    char exe[SHIELD_PATH_MAX], pkg[64], key[65] = "";
    std::string dex, lib, sig, req, res;
    uint8_t pk[32], s[64], msg[64];
    sys_exe(exe, sizeof exe, pkg, sizeof pkg);
    std::string base = exe, tag = "tool:" + u::basename(base);
    if (u::read_file(base + ".dex", dex) < 0 || u::read_file(base + ".sig", sig) < 0) {
        u::err("%s: ferramenta incompleta. Instale o pacote de novo.\n", u::basename(base).c_str());
        return 1;
    }
    u::read_file(base + ".lib", lib);  // not every tool has one
    std::string all = dex + lib;
    sha256(tag.data(), tag.size(), msg);
    sha256(all.data(), all.size(), msg + 32);
    all.clear();
    if (sys_app_key(key) < 0 || !spi::from_hex(key, pk, 32) || !spi::from_hex(u::trim(sig), s, 64) || ed25519_verify(s, msg, 64, pk) != 0) {
        sys_audit("tool.reject", base.c_str());
        u::err("%s: recusado, a assinatura não confere.\n", u::basename(base).c_str());
        return 1;
    }
    put(req, lib);
    put(req, u::locale());
    put(req, u::username(sys_getuid()));
    put(req, std::to_string(argc - 1));
    for (int i = 1; i < argc; i++) put(req, argv[i]);
    size_t total = 0;
    auto add = [&](const std::string &path) {
        std::string d;
        kstat_t st;
        if (sys_stat(path.c_str(), &st) < 0 || st.type != KT_REG || st.size > 1024 * 1024 || u::read_file(path, d) < 0) return;
        if ((total += d.size()) > 4u * 1024 * 1024) return;
        put(req, path);
        put(req, d);
    };
    for (int i = 1; i < argc; i++) {
        if (!u::is_dir(argv[i])) {
            add(argv[i]);
            continue;
        }
        std::vector<kdirent_t> ents;
        u::list_dir(argv[i], ents);
        for (auto &e : ents)
            if (e.type == KT_REG) add(u::join(argv[i], e.name));
    }
    char *out = nullptr;
    size_t len = 0;
    int r = sys_tool_run(dex.data(), dex.size(), req.data(), req.size(), &out, &len);
    if (r < 0) {
        u::err("%s: %s\n", u::basename(base).c_str(), u::strerr(r).c_str());
        return 1;
    }
    res.assign(out, len);
    free(out);
    size_t i = 0;
    std::string status, text, path, mode, data;
    if (!take(res, i, status) || !take(res, i, text)) return 1;
    while (take(res, i, path) && take(res, i, mode) && take(res, i, data)) {
        uint32_t m = mode == "x" ? 0755 : 0644;
        r = u::mkdir_p(u::dirname(path));
        if (r >= 0) r = u::write_file(path, data, false, m);
        if (r >= 0) r = sys_chmod(path.c_str(), m);
        if (r < 0) {
            u::err("%s: %s\n", path.c_str(), u::strerr(r).c_str());
            return 1;
        }
    }
    int size[2] = {0, 0};
    if (sys_ioctl(1, K_IOC_WINSZ, size) >= 0 && size[0] > 20) text = wrap(text, size[0]);
    u::write_str(1, text);
    return atoi(status.c_str());
}
