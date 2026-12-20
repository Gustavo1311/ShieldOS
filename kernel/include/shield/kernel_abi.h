/*
 * Shield OS - the contract between the Android app (Shield App) and the kernel delivered in a package.
 *
 * The app carries only a loader: the JNI bridge and the HAL (what only Android has: Java, permissions,
 * hardware). The kernel and the userland around it come in the package shield-kernel, signed with the key
 * of the APK (usr/lib/native/shieldkernel-<arch>.so.gz), and are updated like any other package. The APK
 * also carries a copy of the kernel, used when the one of the package is missing, badly signed, does not
 * fit this table, or did not finish starting the last time.
 *
 * Two tables cross the boundary: ShieldHalV1, what the app offers to the kernel, and ShieldKernelV1, what
 * the kernel offers to the app. Rules, as in abi.h: entries are only added at the end; "size" tells how
 * many the other side has; a side refuses the other when "abi" differs or when the other has fewer
 * entries than it needs. Raise SHIELD_KERNEL_ABI only for a change old sides would not understand.
 */
#ifndef SHIELD_KERNEL_ABI_H
#define SHIELD_KERNEL_ABI_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SHIELD_KERNEL_ABI 1

typedef struct ShieldHalV1 {
    uint32_t abi;   /* SHIELD_KERNEL_ABI of the app */
    uint32_t size;  /* sizeof the table in the app: entries after it do not exist there */
#define SHIELD_HAL(ret, name, params, args) ret(*name) params;
#include "kernel_hal.inc"
#undef SHIELD_HAL
} ShieldHalV1;

typedef struct ShieldKernelV1 {
    uint32_t abi;   /* SHIELD_KERNEL_ABI of the kernel */
    uint32_t size;  /* sizeof the table in the kernel */
#define SHIELD_KFN(ret, name, params) ret(*name) params;
#include "kernel_fns.inc"
#undef SHIELD_KFN
} ShieldKernelV1;

/* the only symbol of the kernel library: its table, or NULL when it cannot work with this HAL */
typedef const ShieldKernelV1 *(*shield_kernel_fn)(const ShieldHalV1 *hal);
#define SHIELD_KERNEL_SYMBOL "shield_kernel"

/* the first ShieldKernelV1 each side was made with: older ones are refused */
#define SHIELD_KERNEL_MIN_SIZE (2 * sizeof(uint32_t) + 11 * sizeof(void *))
#define SHIELD_HAL_MIN_SIZE (2 * sizeof(uint32_t) + 27 * sizeof(void *))

#ifdef __cplusplus
}
#endif
#endif
