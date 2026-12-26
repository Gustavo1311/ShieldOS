/* Shield OS - the password hash of the account that calls (Shield Backup, "Conta").
 *
 * Out of syscall.h on purpose: only programs that come with the kernel (the backup command) use it, so it is not
 * part of the ABI of the packages (abi_fns.inc). A package built against a larger ABI would wait, after an update,
 * until the new kernel package applies at the next start. */
#ifndef SHIELD_OWN_HASH_H
#define SHIELD_OWN_HASH_H
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif

int sys_own_hash(char *out, size_t n);       /* 0, -ENOENT or -ERANGE: never the hash of another account */
int sys_set_own_hash(const char *hash);      /* only the form $pbkdf2-sha256$<iterations>$<salt>$<hash> */

#ifdef __cplusplus
}
#endif
#endif
