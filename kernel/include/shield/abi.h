/*
 * Shield OS - ABI of programs delivered in packages.
 *
 * A package may carry a native program as a library (usr/lib/native/<lib>-<arch>.so.gz, signed with the
 * key of the APK). It runs inside the system only through this table: the system calls of syscall.h and
 * the windows of window.h. The app can then be updated without the program, and the program without
 * the app, as long as the table has what it needs.
 *
 * Rules: functions are only added at the end (tools/gen_abi.py keeps the order); "size" says how many
 * the system has, and a program refuses to start when the system has fewer than it was built with.
 * Raise SHIELD_ABI only if something has to change in a way old programs would not understand.
 */
#ifndef SHIELD_ABI_H
#define SHIELD_ABI_H

#include "syscall.h"
#include "window.h"

#ifdef __cplusplus
extern "C" {
#endif

#define SHIELD_ABI 1

typedef struct ShieldHostV1 {
    uint32_t abi;   /* SHIELD_ABI of the system */
    uint32_t size;  /* sizeof the table in the system: functions after it do not exist there */
#define SHIELD_FN(ret, name, params, args) ret(*name) params;
#include "abi_fns.inc"
#undef SHIELD_FN
} ShieldHostV1;

typedef struct ShieldProgramV1 {
    uint32_t abi;   /* SHIELD_ABI the program was built for */
    uint32_t size;  /* sizeof(ShieldHostV1) the program was built with */
    int (*main)(int argc, char **argv);
} ShieldProgramV1;

/* "abi=<SHIELD_ABI>.<functions>" in the manifest of a package with a library: spi only installs it where it runs */
enum {
    SHIELD_ABI_FUNCTIONS = 0
#define SHIELD_FN(ret, name, params, args) +1
#include "abi_fns.inc"
#undef SHIELD_FN
};

/* the only symbol of a program library: the program "name" of the library, or NULL */
typedef const ShieldProgramV1 *(*shield_program_fn)(const ShieldHostV1 *host, const char *name);
#define SHIELD_PROGRAM_SYMBOL "shield_program"

#ifdef __cplusplus
}
#endif
#endif
