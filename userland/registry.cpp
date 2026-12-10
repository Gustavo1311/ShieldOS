// Shield OS - registry of the native userland programs.
#include "ulib.h"
#include <cstring>

#define CMD(n, f, d, h) int f(int, char **);
#include "commands.def"
#undef CMD

struct CmdEntry {
    const char *name;
    prog_main_t fn;
    const char *dir;
    const char *help;
};

const CmdEntry g_cmds[] = {
#define CMD(n, f, d, h) {n, f, d, h},
#include "commands.def"
#undef CMD
    {nullptr, nullptr, nullptr, nullptr},
};

int cmd_javavm(int, char **);
int cmd_devtool(int, char **);

static prog_main_t resolve(const char *name) {
    // not commands: they run the files of packages that start with "#!native javavm" or "#!native devtool"
    if (strcmp(name, "javavm") == 0) return cmd_javavm;
    if (strcmp(name, "devtool") == 0) return cmd_devtool;
    for (int i = 0; g_cmds[i].name; i++)
        if (strcmp(g_cmds[i].name, name) == 0) return g_cmds[i].fn;
    return nullptr;
}

static void shutdown_hook() { vault_lock_all_for_shutdown(); }
void abi_host_init();

extern "C" void userland_init(void) {
    kernel_set_program_resolver(resolve);
    abi_host_init();
    kernel_set_shutdown_hook(shutdown_hook);
}

int cmd_help(int argc, char **argv) {
    (void)argc;
    (void)argv;
    u::out(C_BOLD "Shield OS - comandos disponiveis" C_RESET "\n\n");
    for (int i = 0; g_cmds[i].name; i++) {
        if (!strcmp(g_cmds[i].name, "init") || !strcmp(g_cmds[i].name, "[")) continue;
        u::out("  " C_GREEN "%-12s" C_RESET " %s\n", g_cmds[i].name, u::tr(g_cmds[i].help));
    }
    u::out("\n" C_BOLD "Comandos internos do shell:" C_RESET
           " cd, exit, logout, export, unset, read, source, history, jobs, wait, alias, umask, shift\n");
    u::out("Pacotes instalados podem adicionar comandos em /usr/bin (veja: spi list).\n");
    return 0;
}
