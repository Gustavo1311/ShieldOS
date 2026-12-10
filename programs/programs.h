// Shield OS - programs delivered in packages as libraries (see shield/abi.h).
// Each library lists its programs with SHIELD_PROGRAMS (sxweb.cpp, sxgl.cpp, sxjava.cpp).
#pragma once
#include <shield/abi.h>

int shield_program_start(int (*main)(int, char **), int argc, char **argv);

extern const ShieldProgramV1 *const shield_programs[];
extern const char *const shield_program_names[];

#define SHIELD_PROGRAM(name, fn)                                                                  \
    int fn(int, char **);                                                                         \
    static int start_##fn(int argc, char **argv) { return shield_program_start(fn, argc, argv); } \
    static const ShieldProgramV1 program_##fn = {SHIELD_ABI, sizeof(ShieldHostV1), start_##fn};
