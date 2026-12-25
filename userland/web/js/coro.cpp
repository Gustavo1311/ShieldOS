// Véu: the stack switch under generators and async functions. A function body that may stop halfway (yield,
// await) runs on a stack of its own; switching stacks is done here, on the same thread, so everything that belongs to
// the thread (the Shield OS process it is, its errno) stays the same. Three processors: x86_64, arm64 and 32-bit ARM;
// on any other the engine runs those bodies the old way (to the end at once).
#include <cstdint>
#include <cstdlib>

#include "js.h"

extern "C" void veu_coro_switch(void **save, void *to);
extern "C" void veu_coro_boot();

#if defined(__x86_64__)
// System V: rbx, rbp, r12-r15 are kept across calls. veu_coro_boot calls r13(r12) on the new stack.
asm(R"(
    .text
    .globl veu_coro_switch
    .hidden veu_coro_switch
    .type veu_coro_switch,@function
veu_coro_switch:
    pushq %rbp
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    movq %rsp, (%rdi)
    movq %rsi, %rsp
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    popq %rbp
    ret
    .size veu_coro_switch,.-veu_coro_switch

    .globl veu_coro_boot
    .hidden veu_coro_boot
    .type veu_coro_boot,@function
veu_coro_boot:
    movq %r12, %rdi
    callq *%r13
    ud2
    .size veu_coro_boot,.-veu_coro_boot
)");
#define VEU_CORO 1
#elif defined(__aarch64__)
// AAPCS64: x19-x29, x30 (the return) and d8-d15 are kept. x18 is left alone (the platform's).
asm(R"(
    .text
    .globl veu_coro_switch
    .hidden veu_coro_switch
    .type veu_coro_switch,%function
    .p2align 2
veu_coro_switch:
    sub sp, sp, #176
    stp x19, x20, [sp, #0]
    stp x21, x22, [sp, #16]
    stp x23, x24, [sp, #32]
    stp x25, x26, [sp, #48]
    stp x27, x28, [sp, #64]
    stp x29, x30, [sp, #80]
    stp d8, d9, [sp, #96]
    stp d10, d11, [sp, #112]
    stp d12, d13, [sp, #128]
    stp d14, d15, [sp, #144]
    mov x9, sp
    str x9, [x0]
    mov sp, x1
    ldp x19, x20, [sp, #0]
    ldp x21, x22, [sp, #16]
    ldp x23, x24, [sp, #32]
    ldp x25, x26, [sp, #48]
    ldp x27, x28, [sp, #64]
    ldp x29, x30, [sp, #80]
    ldp d8, d9, [sp, #96]
    ldp d10, d11, [sp, #112]
    ldp d12, d13, [sp, #128]
    ldp d14, d15, [sp, #144]
    add sp, sp, #176
    ret
    .size veu_coro_switch,.-veu_coro_switch

    .globl veu_coro_boot
    .hidden veu_coro_boot
    .type veu_coro_boot,%function
    .p2align 2
veu_coro_boot:
    mov x0, x19
    blr x20
    brk #1
    .size veu_coro_boot,.-veu_coro_boot
)");
#define VEU_CORO 1
#elif defined(__arm__) && defined(__ARM_ARCH) && __ARM_ARCH >= 7
// AAPCS: r4-r11, lr and d8-d15 are kept; 4 bytes of padding keep the stack on 8 bytes. ARM state (the switch back to
// Thumb code happens by itself: pop {pc} and blx look at the lowest bit of the address).
asm(R"(
    .text
    .syntax unified
    .arm
    .fpu vfpv3-d16
    .globl veu_coro_switch
    .hidden veu_coro_switch
    .type veu_coro_switch,%function
    .p2align 2
veu_coro_switch:
    push {r4-r11, lr}
    vpush {d8-d15}
    sub sp, sp, #4
    str sp, [r0]
    mov sp, r1
    add sp, sp, #4
    vpop {d8-d15}
    pop {r4-r11, pc}
    .size veu_coro_switch,.-veu_coro_switch

    .globl veu_coro_boot
    .hidden veu_coro_boot
    .type veu_coro_boot,%function
    .p2align 2
veu_coro_boot:
    mov r0, r4
    blx r5
    udf #0
    .size veu_coro_boot,.-veu_coro_boot
)");
#define VEU_CORO 1
#endif

namespace web {
namespace js {

bool coro_supported() {
#if defined(VEU_CORO) && defined(__x86_64__)
    // A shadow stack (Intel CET, Linux 6.6 and later) keeps its own copy of every return address: the "ret" of
    // veu_coro_switch into another stack would not match it and the process would be stopped. With one on, the
    // bodies run the old way. rdsspq leaves 0 when there is none (on older processors it is a no-op).
    static const bool shadow = [] {
        unsigned long long ssp = 0;
        asm volatile(".byte 0xf3, 0x48, 0x0f, 0x1e, 0xc8" : "+a"(ssp));  // rdsspq %rax
        return ssp != 0;
    }();
    return !shadow;
#elif defined(VEU_CORO)
    return true;
#else
    return false;
#endif
}

// the first stack pointer of a new stack: what veu_coro_switch pops there makes it "return" into veu_coro_boot,
// which calls fn(arg)
void *coro_first_sp(char *base, size_t size, void (*fn)(void *), void *arg) {
    uintptr_t top = ((uintptr_t)(base + size)) & ~(uintptr_t)15;
#if defined(__x86_64__)
    uintptr_t *sp = (uintptr_t *)(top - 72);  // after 6 pops and ret, rsp = top - 16: aligned for the call
    sp[0] = 0;                       // r15
    sp[1] = 0;                       // r14
    sp[2] = (uintptr_t)fn;           // r13
    sp[3] = (uintptr_t)arg;          // r12
    sp[4] = 0;                       // rbx
    sp[5] = 0;                       // rbp
    sp[6] = (uintptr_t)&veu_coro_boot;
    return sp;
#elif defined(__aarch64__)
    uint64_t *sp = (uint64_t *)(top - 176);
    for (int i = 0; i < 22; i++) sp[i] = 0;
    sp[0] = (uint64_t)arg;           // x19
    sp[1] = (uint64_t)fn;            // x20
    sp[11] = (uint64_t)&veu_coro_boot;  // x30
    return sp;
#elif defined(__arm__) && defined(__ARM_ARCH) && __ARM_ARCH >= 7
    uint32_t *sp = (uint32_t *)(top - 104);
    for (int i = 0; i < 26; i++) sp[i] = 0;
    sp[17] = (uint32_t)arg;          // r4
    sp[18] = (uint32_t)fn;           // r5
    sp[25] = (uint32_t)&veu_coro_boot;  // pc
    return sp;
#else
    (void)top;
    (void)fn;
    (void)arg;
    return nullptr;
#endif
}

void coro_switch(void **save, void *to) {
#ifdef VEU_CORO
    veu_coro_switch(save, to);
#else
    (void)save;
    (void)to;
    abort();
#endif
}

}  // namespace js
}  // namespace web
