// Shield OS - library of the Shield GL programs (package shield-mesa): "#!shield-native sxgl <program>".
#include "programs.h"

SHIELD_PROGRAM("sxinfo", cmd_sxinfo)
SHIELD_PROGRAM("sxglgears", cmd_sxglgears)
SHIELD_PROGRAM("sxdemo", cmd_sxdemo)

const ShieldProgramV1 *const shield_programs[] = {&program_cmd_sxinfo, &program_cmd_sxglgears, &program_cmd_sxdemo, nullptr};
const char *const shield_program_names[] = {"sxinfo", "sxglgears", "sxdemo", nullptr};
