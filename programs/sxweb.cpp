// Shield OS - library of Véu, the browser (package shield-browser): "#!shield-native sxweb".
#include "programs.h"

SHIELD_PROGRAM("sxweb", cmd_sxweb)

const ShieldProgramV1 *const shield_programs[] = {&program_cmd_sxweb, nullptr};
const char *const shield_program_names[] = {"sxweb", nullptr};
