// Shield OS - the program side of the ABI (shield/abi.h): every system call goes through the table the
// system hands over when it loads the library. Built into each program library, never into the app.
#include "programs.h"
#include "ulib.h"
#include <cstring>

static const ShieldHostV1 *g_host;

#define SHIELD_FN(ret, name, params, args) \
    extern "C" ret name params { return g_host->name args; }
#include <shield/abi_fns.inc>
#undef SHIELD_FN

// the language of the system (the library has its own copy of the translations)
int shield_program_start(int (*main)(int, char **), int argc, char **argv) {
    u::load_locale();
    return main(argc, argv);
}

extern "C" __attribute__((visibility("default"))) const ShieldProgramV1 *shield_program(const ShieldHostV1 *host, const char *name) {
    // a system older than this program lacks functions it may call: it does not start there
    if (!host || host->abi != SHIELD_ABI || host->size < sizeof(ShieldHostV1) || !name) return nullptr;
    g_host = host;
    for (const ShieldProgramV1 *const *p = shield_programs; *p; p++)
        if (strcmp(shield_program_names[p - shield_programs], name) == 0) return *p;
    return nullptr;
}
