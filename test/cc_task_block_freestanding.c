#include "cc_task.h"

CC_NOINLINE void *memcpy(void *dst, const void *src, cc_size n)
{
    cc_u8 *d = (cc_u8 *)dst;
    const cc_u8 *s = (const cc_u8 *)src;
    for (cc_size i = 0; i < n; ++i)
    {
        d[i] = s[i];
    }
    return dst;
}

CC_NOINLINE void *memset(void *dst, int c, cc_size n)
{
    cc_u8 *d = (cc_u8 *)dst;
    for (cc_size i = 0; i < n; ++i)
    {
        d[i] = (cc_u8)c;
    }
    return dst;
}

CC_NOINLINE void *memmove(void *dst, const void *src, cc_size n)
{
    cc_u8 *d = (cc_u8 *)dst;
    const cc_u8 *s = (const cc_u8 *)src;
    if (d < s)
    {
        for (cc_size i = 0; i < n; ++i)
        {
            d[i] = s[i];
        }
    }
    else
    {
        while (n != 0)
        {
            --n;
            d[n] = s[n];
        }
    }
    return dst;
}

// Freestanding Blocks check: static storage, no libc and no thread-local runtime.
static CC_NORETURN void process_exit(int code)
{
#if defined(__arm__)
    register cc_uintptr r0 __asm__("r0") = (cc_uintptr)code;
    register cc_uintptr r7 __asm__("r7") = 1; // __NR_exit
    __asm__ __volatile__("svc 0" : : "r"(r0), "r"(r7) : "memory");
#elif defined(__riscv)
    register cc_uintptr a0 __asm__("a0") = (cc_uintptr)code;
    register cc_uintptr a7 __asm__("a7") = 93; // __NR_exit
    __asm__ __volatile__("ecall" : : "r"(a0), "r"(a7) : "memory");
#else
#error "cc_task_block_freestanding: ARM or RISC-V only"
#endif
    __builtin_unreachable();
}

CC_NORETURN void _start(void)
{
    static CC_ALIGN(16) cc_u8 mem[256];
    cc_u32 captured = 7;
    cc_task_func blk = CC_TASK(t)
    {
        CC_BEGIN(t);
        if ($(captured) != 7)
        {
            CC_EXIT(t, 0x100);
        }
        $(captured)++;
        CC_YIELD(t);
        if ($(captured) != 8)
        {
            CC_EXIT(t, 0x101);
        }
        CC_END(t, $(captured));
    };

    cc_size size = cc_task_size(blk);
    if (size == 0 || size > sizeof(mem))
    {
        process_exit(20);
    }

    cc_task_t *task = cc_task_init(mem, sizeof(mem), blk);
    cc_task_t *cur  = task;
    if (!task || cc_task_resume(&cur) != cc_tr_yield || cur != task)
    {
        process_exit(21);
    }
    if (captured != 7) // the task owns a copy of the capture
    {
        process_exit(22);
    }
    if (cc_task_resume(&cur) != cc_tr_end || cur != task || cc_task_current() || cc_task_ret() != 8)
    {
        process_exit(23);
    }
    if (!cc_task_ended(task) || task->ext)
    {
        process_exit(24);
    }

    process_exit(0);
}
