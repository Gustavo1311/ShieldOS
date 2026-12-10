// Shield OS - the window of a program delivered in a package: the mailbox is in the system (window.h).
#include "appwin.h"
#include <shield/window.h>
#include <cstdlib>

namespace appwin {

bool attach(int64_t id) { return shield_win_attach(id) == 1; }
void post(int64_t id, const std::string &frame) { shield_win_post(id, frame.data(), frame.size()); }
void finish(int64_t id) { shield_win_finish(id); }

int next(int64_t id, int ms, std::string &event) {
    char *e = nullptr;
    size_t n = 0;
    int r = shield_win_next(id, ms, &e, &n);
    if (r == 1) event.assign(e, n);
    free(e);
    return r;
}

std::string list(int64_t id) {
    char *o = nullptr;
    size_t n = 0;
    std::string s;
    if (shield_win_list(id, &o, &n) == 0) s.assign(o, n);
    free(o);
    return s;
}

}  // namespace appwin
