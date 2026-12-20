// Shield OS - the door of the kernel library (shield-kernel package, kernel_abi.h).
// The app hands over its HAL; every hal_* of the kernel goes through it. The kernel answers its own table.
#include <cerrno>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <string>
#include <type_traits>
#include <vector>
#include "session.h"
#include "appwin.h"

extern "C" {
#include "shield/kernel.h"
#include "shield/hal.h"
#include "shield/session.h"
#include "shield/crypto.h"
#include "shield/kernel_abi.h"
}

// the same source makes the same library: no build number inside, or every build would be a new kernel
#define SHIELD_KERNEL_BUILD "abi" SHIELD_STR(SHIELD_KERNEL_ABI)
#define SHIELD_STR(x) SHIELD_STR2(x)
#define SHIELD_STR2(x) #x

static const ShieldHalV1 *g_hal;

template <class R>
static R missing() {
    if constexpr (std::is_void_v<R>) return;
    else return (R)-ENOSYS;
}

// a HAL entry the app does not have answers ENOSYS instead of jumping anywhere
#define SHIELD_HAL(ret, name, params, args)                                                     \
    extern "C" ret hal_##name params {                                                          \
        if (!g_hal || offsetof(ShieldHalV1, name) + sizeof(void *) > g_hal->size || !g_hal->name) \
            return missing<ret>();                                                              \
        return g_hal->name args;                                                                \
    }
#include "shield/kernel_hal.inc"
#undef SHIELD_HAL

static int k_boot(const char *rootfs, const char *data) {
    userland_init();
    kernel_set_gui(1);
    return kernel_boot(rootfs, data);
}

static int k_wait() { return kernel_wait(); }
static void k_input(int tty, const char *d, size_t n) { tty_input(tty, d, n); }
static void k_resize(int tty, int cols, int rows) { tty_set_size(tty, cols, rows); }
static void k_shutdown(int mode) { kernel_shutdown(mode); }

static int give(const std::string &s, char **out, size_t *n) {
    *out = (char *)malloc(s.size() + 1);
    if (!*out) return -ENOMEM;
    memcpy(*out, s.data(), s.size());
    (*out)[s.size()] = 0;
    *n = s.size();
    return 0;
}

static int k_session(int argc, const char *const *argv, const size_t *lens, char **out, size_t *out_len) {
    std::vector<std::string> a;
    for (int i = 0; i < argc; i++) a.emplace_back(argv[i], lens[i]);
    std::string o;
    int st = session_call(a, o);
    for (auto &s : a)
        if (!s.empty()) secure_zero(&s[0], s.size());  // may contain passwords
    if (give(o, out, out_len) < 0) {
        *out = nullptr;
        *out_len = 0;
    }
    if (!o.empty()) secure_zero(&o[0], o.size());
    return st;
}

static int k_window_frame(int64_t id, int seen, int ms, char **out, size_t *n) {
    std::string f;
    if (!appwin::wait_frame(id, seen, ms, f)) return 0;
    return give(f, out, n) < 0 ? 0 : 1;
}

static void k_window_event(int64_t id, const char *e, size_t n) { appwin::send(id, std::string(e, n)); }
static int k_install_progress() { return spi_progress(); }
static void k_release(void *p) { free(p); }
static const char *k_version() { return SHIELD_KERNEL_BUILD; }

static const ShieldKernelV1 g_table = {
    SHIELD_KERNEL_ABI, sizeof(ShieldKernelV1), k_boot, k_wait, k_input, k_resize, k_shutdown, k_session,
    k_window_frame, k_window_event, k_install_progress, k_release, k_version,
};

extern "C" __attribute__((visibility("default"))) const ShieldKernelV1 *shield_kernel(const ShieldHalV1 *hal) {
    if (!hal || hal->abi != SHIELD_KERNEL_ABI || hal->size < SHIELD_HAL_MIN_SIZE) return nullptr;
    g_hal = hal;
    return &g_table;
}
