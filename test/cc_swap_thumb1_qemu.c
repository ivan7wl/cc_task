// SPDX-License-Identifier: Apache-2.0

// Bare-metal Thumb-1 execution regression for cc_swap_start, run under
// qemu-system-arm by cc_swap_thumb1_qemu.sh.
//
// Thumb-1 LDR (immediate) only addresses r0-r7, so cc_swap_start uses r4 as the
// scratch that loads the fifth stack argument. The caller's r4-r7/lr must be
// saved *before* r4 is overwritten, otherwise the saved frame contains arg
// instead of the caller's r4 and cc_swap restores the wrong value.
//
// The naked test body below puts a live magic value in r4 across the
// cc_swap_start call. The new context switches straight back with cc_swap, and
// the body then checks r4. It writes the outcome to a fixed RAM address so the
// host script can read it through the QEMU monitor:
//   1 = pass (r4 preserved)
//   2 = fail (r4 clobbered before save)
//
// No libc, no semihosting, no syscalls: the only host-visible effect is the
// result word at RESULT_ADDR.

#include "cc_swap.h"

#include <stdint.h>

#if !CC_CFG_TASK_STACKFUL
#error "cc_swap_thumb1_qemu: CC_CFG_TASK_STACKFUL must be 1"
#endif

#define STACK_SIZE 4096

// Cortex-M0 (micro:bit, 16 KiB SRAM) and Cortex-M3 (mps2-an385, 1 MiB SRAM)
// both map RAM at 0x20000000. The two stacks grow down from here and stay clear
// of .bss at 0x20000000.
#define MAIN_SP  0x20003000u
#define TASK_TOP 0x20002000u

// Fixed result word read by cc_swap_thumb1_qemu.sh via the QEMU monitor.
#define RESULT_ADDR 0x20000008u

__attribute__((used)) static void *owner_ctx;
__attribute__((used)) static void *task_ctx;

__attribute__((used)) static void entry(void *arg)
{
    (void)arg;
    // Switch straight back to the context saved by cc_swap_start.
    cc_swap(&task_ctx, owner_ctx, CC_NULL);
    for (;;) {
    }
}

// Force the static cc_swap_start to be emitted as a symbol so the naked test
// body can call it directly (the inline asm reference is invisible to the
// compiler, so without this the function may be dropped).
__attribute__((used)) static void *(*volatile const cc_swap_start_fn)(
    void **, void *, cc_size, void (*)(void *), void *) = cc_swap_start;

__attribute__((naked)) void test_swap_start(void)
{
    __asm__ __volatile__(
        "ldr r4, =0x12345678\n"   // live value that must survive cc_swap_start
        "ldr r0, =owner_ctx\n"    // save = &owner_ctx
        "ldr r1, =0x20002000\n"   // top   = TASK_TOP
        "ldr r2, =4096\n"         // size  = STACK_SIZE
        "ldr r3, =entry\n"        // entry
        "movs r5, #0\n"           // fifth argument
        "push {r5}\n"             // fifth argument on the stack
        "bl cc_swap_start\n"      // save the caller, switch to the new stack
        "pop {r5}\n"              // discard the fifth argument
        "ldr r1, =0x12345678\n"   // expected magic
        "cmp r4, r1\n"            // r4 must be unchanged
        "beq 1f\n"
        "ldr r0, =0x20000008\n"
        "movs r1, #2\n"           // fail
        "str r1, [r0]\n"
        "b 2f\n"
        "1:\n"
        "ldr r0, =0x20000008\n"
        "movs r1, #1\n"           // pass
        "str r1, [r0]\n"
        "2:\n"
        "b .\n");
}

__attribute__((naked)) void reset_handler(void);

__attribute__((section(".isr_vector"), used)) const uint32_t vector_table[] = {
    MAIN_SP,
    (uint32_t)reset_handler,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
};

__attribute__((naked)) void reset_handler(void)
{
    __asm__ __volatile__("bl main\n"
                         "b .\n");
}

int main(void)
{
    test_swap_start();
    for (;;) {
    }
}