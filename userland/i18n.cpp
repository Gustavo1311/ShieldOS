// Shield OS - language of the commands. The Portuguese text is the key.
#include "ulib.h"
#include <atomic>
#include <string>
#include <unordered_map>

static std::atomic<bool> g_en{false};

namespace u {

const char *tr(const char *pt) {
    if (!g_en || !pt) return pt;
    static const std::unordered_map<std::string, const char *> table = {
#include "i18n_en.inc"
    };
    auto it = table.find(pt);
    return it == table.end() ? pt : it->second;
}

void load_locale() {
    std::string l;
    read_file("/etc/shield/locale", l);
    g_en = trim(l) == "en";
}

const char *locale() { return g_en ? "en" : "pt"; }

}  // namespace u

int cmd_locale(int argc, char **argv) {
    if (argc < 2) {
        u::out("%s\n", u::locale());
        return 0;
    }
    std::string l = argv[1];
    if (l != "pt" && l != "en") {
        u::err("uso: locale [pt|en]\n");
        return 2;
    }
    if (!u::is_root()) {
        u::err("locale: precisa ser root (tente: sudo locale %s)\n", l.c_str());
        return 1;
    }
    sys_umask(022);
    int r = u::write_file("/etc/shield/locale", l + "\n");
    if (r < 0) {
        u::err("locale: %s\n", u::strerr(r).c_str());
        return 1;
    }
    u::load_locale();
    return 0;
}
