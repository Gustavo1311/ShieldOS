// Shield OS - the system side of the ABI of programs delivered in packages (see shield/abi.h).
#include "ulib.h"
#include <shield/abi.h>
#include <shield/kernel.h>

static const ShieldHostV1 g_host = {
    SHIELD_ABI,
    sizeof(ShieldHostV1),
#define SHIELD_FN(ret, name, params, args) name,
#include <shield/abi_fns.inc>
#undef SHIELD_FN
};

// symbol of a library already checked by the kernel -> the program it asks for
static prog_main_t bind(void *symbol, const char *name) {
    auto get = (shield_program_fn)symbol;
    const ShieldProgramV1 *p = get ? get(&g_host, name) : nullptr;
    if (!p || p->abi != SHIELD_ABI || p->size > sizeof(ShieldHostV1) || !p->main) {
        sys_audit("native.reject", (std::string("program=") + name + " reason=abi").c_str());
        return nullptr;
    }
    return p->main;
}

void abi_host_init() { kernel_set_program_binder(bind); }
