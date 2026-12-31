// SPDX-License-Identifier: Apache-2.0

#include "cc_task_stackful.h"
#include "cc_future.h"
#include "cc_helper.h"
#include "cc_task.h"
#include "cc_swap.h"

#if CC_CFG_TASK_STACKFUL

#define CHK (1 && CC_CFG_RUNTIME_CHK)

//--------------------------------------------------------------------------------------------------------
// stackful task layout: [cc_task_t][ctx (pad)][control block (16B aligned)][stack (start and size 16B aligned) ...]
// the task base must be 8B aligned
// ctx size is padded to make sure control block is 16B aligned

// the task base is required to be 8B aligned by the stackful layout
#define CC_TSTACK_ALIGN_BASE    8

// the control block, the stack start and its bottom 16 bytes are 16B aligned
#define CC_TSTACK_ALIGN         16

// the control block
typedef struct _cc_tstack_t
{
    void        *saved;         // saved context to swap
    cc_tconv_func fn;           // the original body invoke
#if CC_CFG_TASK_BLOCK
    cc_blk_t    *defers;        // LIFO head of CC_TSTACK_DEFER chain
#endif
    cc_size      size;          // stack bytes, multiple of 16
    cc_bool      running;       // reject re-entry while this stack is live
    cc_bool      unwind;        // abort resume ends the task via cc_tstack_exit(0), used when defers valid

    union
    {
        cc_u64 canary[0] CC_ALIGN(CC_TSTACK_ALIGN); // the 16 bytes at the stack bottom
        cc_u8  stack[0];                            // the stack starts here
    };
} cc_tstack_t;

CC_STATIC_ASSERT(CC_OFFSETOF(cc_tstack_t, stack) == sizeof(cc_tstack_t), "cc_tstack_t: stack");
CC_STATIC_ASSERT(CC_OFFSETOF(cc_tstack_t, canary) == sizeof(cc_tstack_t), "cc_tstack_t: canary");
CC_STATIC_ASSERT(CC_TSTACK_ALIGN_BASE >= CC_ALIGNOF(cc_task_t), "cc_tstack_t: base alignment");

//--------------------------------------------------------------------------------------------------------

// the pad before the control block is kept in ctx_size, 15 bytes cover the worst case
#define CC_TSTACK_PAD           (CC_TSTACK_ALIGN - 1)
#define CC_TSTACK_CANARY        0xDEADBEEFAA556677ull

// the control block of t right after the ctx area, the pad is already inside ctx_size
#define CC_TSTACK(t)            ((cc_tstack_t *)((cc_u8 *)(t) + CC_OFFSETOF(cc_task_t, ctx) + (t)->ctx_size))

//--------------------------------------------------------------------------------------------------------

static cc_tstack_t *_cc_tstack_of(cc_task_t *t)
{
    CC_PORT_ASSERT(!CHK || cc_tstack_is_stackful(t));
    return CC_TSTACK(t);
}

// the suspended context must stay inside its own stack
static void _cc_tstack_check_sp(cc_tstack_t *ts, void *sp)
{
    CC_UNUSED(ts, sp);
    CC_PORT_ASSERT(!CHK || ((cc_uintptr)sp >= (cc_uintptr)ts->stack &&
                            (cc_uintptr)sp < (cc_uintptr)(ts->stack + ts->size)));
}

#if CC_CFG_TASK_BLOCK

static void _cc_tstack_drain_defers(cc_tstack_t *ts)
{
    while (ts->defers)
    {
        cc_blk_t *cur = ts->defers;
        ts->defers = (cc_blk_t *)(void *)cur->isa; // pop first, never run twice
        cc_tdefer_func blk = (cc_tdefer_func)(void *)cur;
        blk();
    }
}

#else
static void _cc_tstack_drain_defers(cc_tstack_t *ts)
{
    CC_UNUSED(ts); // do nothing
}
#endif // CC_CFG_TASK_BLOCK

//--------------------------------------------------------------------------------------------------------

// the first frame on the task stack, call the body then swap back
static CC_NORETURN void _cc_tstack_entry(void *p)
{
    cc_task_t   *t  = (cc_task_t *)p;
    cc_tstack_t *ts = CC_TSTACK(t);
    cc_tr_e    code = ts->fn(t, t, t->ctx);

    // the body returned end; an abort is cc_task_abort() plus cc_tr_end
    CC_PORT_ASSERT(!CHK || code == cc_tr_end || t->lc == CC_LC_DONE);

    // the body returned, leave the task stack and end it in the wrapper
    ts->running = CC_FALSE;
    CC_PORT_SET_CURRENT_TASK(t); // trans can return to an earlier task's wrapper
    cc_swap(&ts->saved, ts->saved, (void *)(cc_uintptr)code);
    CC_PORT_PANIC("cc_tstack: finished task resumed");
    __builtin_unreachable();
}

// the task's fn, runs on the owner stack
static cc_tr_e _cc_tstack_wrapper(cc_task_t *t, void *_, void *ctx)
{
    CC_UNUSED(_, ctx);

    cc_tstack_t *ts = CC_TSTACK(t);
    CC_PORT_ASSERT(!CHK || !ts->running); // resuming a task that is already on the cpu

    if (CC_UNLIKELY(CHK && t->lc == CC_LC_DONE)) // ended: same answer as a stackless task
    {
        return cc_tr_end;
    }

    void *sp = ts->saved; // my own resume point, NULL before the first run
    if (CC_UNLIKELY(t->lc == CC_LC_ABORT && !sp))
    {
        cc_task_t *up = cc_task_finish(t); // aborted before it ever ran, nothing to unwind
        if (!up)
        {
            return cc_tr_end;
        }
        CC_MUSTTAIL return cc_task_call(up, up, up->ctx);
    }

    ts->running = CC_TRUE;
    if (CC_LIKELY(CHK && sp))
    {
        _cc_tstack_check_sp(ts, sp);
    }

    cc_tr_e code = (cc_tr_e)(cc_uintptr)(CC_UNLIKELY(!sp)
                   ? cc_swap_start(&ts->saved, ts->stack + ts->size, ts->size, _cc_tstack_entry, t)
                   : cc_swap(&ts->saved, sp, (void *)(cc_uintptr)cc_tr_yield));

    if (CC_UNLIKELY(code == cc_tr_trans)) // a target that must run on the owner stack
    {
        cc_task_t *next = cc_task_current(); // trans put the target in the slot
        CC_MUSTTAIL return cc_task_call(next, next, next->ctx);
    }

    if (code == cc_tr_end) // done, the current task may be a target
    {
        cc_task_t *done = cc_task_current();

        // running is false and execution is back on the owner stack
        cc_task_t *up = cc_task_finish(done);
        if (!up)
        {
            return cc_tr_end;
        }
        CC_MUSTTAIL return cc_task_call(up, up, up->ctx);
    }

    return code;
}

//--------------------------------------------------------------------------------------------------------

// whole size with stack on worst pad case
// return: the block size needed, 0 for a zero stack, overflow, or ctx not fitting into cc_u16
static cc_size _cc_tstack_max_size(cc_size ctx_size, cc_size stack_size)
{
    if (CC_UNLIKELY(CHK && (ctx_size > 0xFFFFu - CC_TSTACK_PAD || stack_size == 0 ||
                            stack_size > (cc_size)-1 - (CC_TSTACK_ALIGN - 1))))
    {
        return 0;
    }

    cc_size fixed = CC_OFFSETOF(cc_task_t, ctx) + ctx_size + CC_TSTACK_PAD + sizeof(cc_tstack_t);
    cc_size stack = CC_ALIGN_UP(stack_size, CC_TSTACK_ALIGN);
    if (CC_UNLIKELY(CHK && stack > (cc_size)-1 - fixed))
    {
        return 0;
    }
    return fixed + stack;
}

static void _cc_tstack_mark(cc_tstack_t *ts)
{
    ts->canary[0] = CC_TSTACK_CANARY;
    ts->canary[1] = CC_TSTACK_CANARY;
}

// reset the per run state, the stack geometry is left as it is
static void _cc_tstack_reset(cc_tstack_t *ts, cc_tconv_func func)
{
    ts->saved   = CC_NULL;
    ts->fn      = func;
#if CC_CFG_TASK_BLOCK
    ts->defers  = CC_NULL;
#endif
    ts->running = CC_FALSE;
    ts->unwind  = CC_FALSE;
    _cc_tstack_mark(ts);
}

// settle the stack, the control block sits at the 16 byte aligned address ts
// the stack runs up to end
static void _cc_tstack_cb_init(cc_tstack_t *ts, cc_uintptr end, cc_tconv_func func)
{
    ts->size = (cc_size)(end - (cc_uintptr)ts->stack);
    _cc_tstack_reset(ts, func);
}

// copy or zero the ctx bytes
static void _cc_tstack_ctx_fill(cc_task_t *t, CC_NULLABLE const void *ctx, cc_size n)
{
    if (n != 0)
    {
        if (ctx)
        {
            CC_PORT_MEMMOVE(t->ctx, ctx, n);
        }
        else CC_PORT_MEMSET(t->ctx, 0, n);
    }
}

// init cc_task_t and ctx
static void _cc_tstack_task_init(cc_task_t *t, CC_NULLABLE const void *ctx, cc_size ctx_size,
                                 cc_tf_e flags)
{
    cc_uintptr p   = (cc_uintptr)t + CC_OFFSETOF(cc_task_t, ctx) + ctx_size;
    cc_size    pad = (cc_size)(CC_ALIGN_UP(p, CC_TSTACK_ALIGN) - p); // align the control block

    t->next     = CC_NULL;
    t->ctx_size = (cc_u16)(ctx_size + pad);
    t->flags    = flags | cc_tf_stackful;
    t->fn       = (void (*)(void))_cc_tstack_wrapper;
    t->ext      = CC_NULL;
    CC_LC_INIT(t->lc);

    _cc_tstack_ctx_fill(t, ctx, ctx_size);
}

// init task, ctx and control block
static cc_task_t *_cc_tstack_init(cc_task_t *t, cc_size size, cc_tconv_func func,
                                  CC_NULLABLE const void *ctx, cc_size ctx_size, cc_tf_e flags)
{
    _cc_tstack_task_init(t, ctx, ctx_size, flags);

    cc_uintptr end = CC_ALIGN_DOWN((cc_uintptr)t + size, CC_TSTACK_ALIGN); // aligned stack top
    _cc_tstack_cb_init(CC_TSTACK(t), end, func);
    return t;
}

static CC_NORETURN void _cc_tstack_exec(cc_task_t *t, cc_tconv_func func,
                                        CC_NULLABLE const void *ctx, cc_size ctx_size)
{
    cc_tstack_t *ts = CC_TSTACK(t);
    void *owner = ts->saved;
    void *discard;

    _cc_tstack_drain_defers(ts);
    _cc_tstack_reset(ts, func); // the stack top stays at ts->stack + ts->size

    t->flags &= cc_tf_retain | cc_tf_stackful; // preserve ownership and type, clear the old abort
    CC_LC_INIT(t->lc);
    _cc_tstack_ctx_fill(t, ctx, ctx_size);

    cc_swap(&discard, owner, (void *)(cc_uintptr)cc_tr_trans);
    CC_PORT_PANIC("cc_tstack_exec returned");
    __builtin_unreachable();
}

//--------------------------------------------------------------------------------------------------------

cc_bool cc_tstack_is_running(const cc_task_t *t)
{
    CC_PORT_ASSERT(!CHK || cc_tstack_is_stackful(t));
    return CC_TSTACK((cc_task_t *)t)->running ? CC_TRUE : CC_FALSE;
}

//--------------------------------------------------------------------------------------------------------

#if CC_CFG_TASK_BLOCK

cc_size cc_tstack_size(cc_size stack_size, cc_task_func blk)
{
    cc_size sz = cc_task_size(blk); // 0 for not fit
    return CC_UNLIKELY(CHK && sz == 0) ? 0 : _cc_tstack_max_size(sz - CC_OFFSETOF(cc_task_t, ctx), stack_size);
}

#if CC_CFG_USE_MALLOC
cc_task_t *cc_tstack_new(cc_size stack_size, cc_task_func blk)
{
    cc_size task = cc_task_size(blk); // task size with ctx
    if (CC_UNLIKELY(CHK && task == 0)) // blk not fit
    {
        return CC_NULL;
    }

    cc_size n    = task - CC_OFFSETOF(cc_task_t, ctx);  // ctx size, captured bytes
    cc_size size = _cc_tstack_max_size(n, stack_size);
    if (CC_UNLIKELY(CHK && size == 0)) // whole size not fit
    {
        return CC_NULL;
    }

    cc_task_t *t = (cc_task_t *)CC_PORT_MALLOC(size);
    if (CC_UNLIKELY(!t))
    {
        return CC_NULL;
    }

    const cc_blk_t *src = (const cc_blk_t *)(const void *)blk;
    return _cc_tstack_init(t, size, (cc_tconv_func)src->invoke, src->ctx, n, cc_tf_none);
}
#endif // CC_CFG_USE_MALLOC

cc_task_t *cc_tstack_init(void *mem, cc_size size, cc_task_func blk)
{
    cc_size task = cc_task_size(blk); // task size with ctx
    if (CC_UNLIKELY(CHK && task == 0)) // blk not fit
    {
        return CC_NULL;
    }

    cc_size n    = task - CC_OFFSETOF(cc_task_t, ctx);
    cc_size need = _cc_tstack_max_size(n, 16); // min size of the task
    if (CC_UNLIKELY(CHK && (need == 0 || size < need || !CC_IS_ALIGNED(mem, CC_TSTACK_ALIGN_BASE)))) // invalid storage
    {
        return CC_NULL;
    }

    const cc_blk_t *src = (const cc_blk_t *)(const void *)blk;
    return _cc_tstack_init((cc_task_t *)mem, size, (cc_tconv_func)src->invoke, src->ctx, n,
                           cc_tf_retain);
}

cc_tr_e cc_tstack_exec(cc_task_func blk)
{
    cc_task_t *t    = cc_task_current();
    cc_size    task = cc_task_size(blk);
    if (CC_UNLIKELY(CHK && (!cc_tstack_is_stackful(t) || !cc_tstack_is_running(t) || task == 0)))
    {
        return cc_tr_error;
    }

    cc_size n = task - CC_OFFSETOF(cc_task_t, ctx); // new ctx size
    if (CC_UNLIKELY(CHK && n > t->ctx_size))         // ctx not fit
    {
        return cc_tr_error;
    }

    const cc_blk_t *src = (const cc_blk_t *)(const void *)blk;
    _cc_tstack_exec(t, (cc_tconv_func)src->invoke, src->ctx, n);
    return cc_tr_error;
}

#endif // CC_CFG_TASK_BLOCK

//--------------------------------------------------------------------------------------------------------

#if CC_CFG_USE_MALLOC
cc_task_t *cc_tstack_conv_new(cc_tconv_func func, CC_NULLABLE const void *ctx,
                              cc_size ctx_size, cc_size stack_size)
{
    cc_size    size = _cc_tstack_max_size(ctx_size, stack_size);
    cc_task_t *t    = CC_UNLIKELY(CHK && size == 0) ? CC_NULL : (cc_task_t *)CC_PORT_MALLOC(size);
    if (CC_UNLIKELY(!t))
    {
        return CC_NULL;
    }

    return _cc_tstack_init(t, size, func, ctx, ctx_size, cc_tf_none);
}
#endif // CC_CFG_USE_MALLOC

cc_task_t *cc_tstack_conv_init(void *mem, cc_size size, cc_tconv_func func,
                               CC_NULLABLE const void *ctx, cc_size ctx_size)
{
    cc_size need = _cc_tstack_max_size(ctx_size, 16); // min size of the task
    if (CC_UNLIKELY(CHK && (need == 0 || size < need || !CC_IS_ALIGNED(mem, CC_TSTACK_ALIGN_BASE)))) // invalid storage
    {
        return CC_NULL;
    }

    return _cc_tstack_init((cc_task_t *)mem, size, func, ctx, ctx_size, cc_tf_retain);
}

cc_tr_e cc_tstack_conv_exec(cc_tconv_func func, CC_NULLABLE const void *ctx, cc_size ctx_size)
{
    cc_task_t *t = cc_task_current();
    if (CC_UNLIKELY(CHK && (!cc_tstack_is_stackful(t) || !cc_tstack_is_running(t) ||
                            ctx_size > t->ctx_size)))
    {
        return cc_tr_error;
    }

    _cc_tstack_exec(t, func, ctx, ctx_size);
    return cc_tr_error;
}

//--------------------------------------------------------------------------------------------------------

static cc_bool _cc_tstack_check_abort(cc_task_t *t, cc_bool auto_exit)
{
    if (CC_UNLIKELY(t->flags & cc_tf_abort))
    {
        if (auto_exit && CC_TSTACK(t)->unwind)
        {
            cc_tstack_exit(0); // run defers and exit, no return
        }
        return CC_FALSE;
    }
    return CC_TRUE;
}

// suspend t with code
// return: CC_TRUE when resumed, CC_FALSE when aborted meanwhile
static cc_bool _cc_tstack_suspend(cc_task_t *t, cc_tr_e code, cc_bool auto_exit)
{
    cc_tstack_t *ts = _cc_tstack_of(t);
    CC_PORT_ASSERT(!CHK || ts->running);

    ts->running = CC_FALSE;
    cc_swap(&ts->saved, ts->saved, (void *)(cc_uintptr)code); // swap to saved (wrapper)

    // resume swap back; abort was marked on t before this resume
    ts->running = CC_TRUE;
    return _cc_tstack_check_abort(t, auto_exit);
}

cc_bool cc_tstack_yield(void)
{
    return _cc_tstack_suspend(cc_task_current(), cc_tr_yield, CC_CFG_TASK_BLOCK); // unwind only when use defer
}

cc_bool cc_tstack_wait(void)
{
    return _cc_tstack_suspend(cc_task_current(), cc_tr_wait, CC_CFG_TASK_BLOCK); // unwind only when use defer
}

// hand a target to our owner-side wrapper, this task stays parked here
static cc_bool _cc_tstack_trans_owner(cc_task_t *t, cc_tstack_t *from, cc_task_t *next)
{
    from->running = CC_FALSE;
    CC_PORT_SET_CURRENT_TASK(next);
    cc_swap(&from->saved, from->saved, (void *)(cc_uintptr)cc_tr_trans);

    from->running = CC_TRUE; // the owner resumed this task again
    return _cc_tstack_check_abort(t, CC_CFG_TASK_BLOCK); // unwind only when use defer
}

// hand control to next, this task parked until resumed
cc_bool cc_tstack_trans(cc_task_t *next)
{
    cc_task_t   *t    = cc_task_current(); // read before the slot points at next
    cc_tstack_t *from = _cc_tstack_of(t);

    if (!cc_tstack_is_stackful(next) || (CC_CFG_RUNNER && next->ext))
    {
        return _cc_tstack_trans_owner(t, from, next);
    }

    cc_tstack_t *to = CC_TSTACK(next);
    CC_PORT_ASSERT(!CHK || !to->running); // transfer to itself / to a task on the cpu

    CC_PORT_ASSERT(!CHK || next->lc != CC_LC_DONE); // a finished task has no live stack to jump into

    void *sp = to->saved; // the target's resume point, read before overwriting
    if (CC_UNLIKELY(next->lc == CC_LC_ABORT && !sp))
    {
        // no target stack exists yet, so its wrapper must end it on the owner stack
        return _cc_tstack_trans_owner(t, from, next);
    }

    to->saved     = from->saved; // hand the owner context over, not the old task
    to->running   = CC_TRUE;
    from->running = CC_FALSE;
    CC_PORT_SET_CURRENT_TASK(next);

    if (CC_LIKELY(sp))
    {
        _cc_tstack_check_sp(to, sp);
        cc_swap(&from->saved, sp, (void *)(cc_uintptr)cc_tr_yield);
    }
    else cc_swap_start(&from->saved, to->stack + to->size, to->size, _cc_tstack_entry, next);

    from->running = CC_TRUE; // the owner resumed this task again or trans to this task
    return _cc_tstack_check_abort(t, CC_CFG_TASK_BLOCK); // unwind only when use defer
}

cc_bool cc_tstack_await_task(cc_task_t *child, CC_OUT CC_NULLABLE cc_uintptr *value)
{
    child->next = cc_task_current();
    if (!cc_tstack_trans(child))
    {
        return CC_FALSE; // child aborted
    }

    if (value) *value = cc_task_ret();
    return CC_TRUE;
}

#if CC_CFG_FUTURE

cc_bool cc_tstack_await_future(cc_future_t *future, CC_OUT CC_NULLABLE cc_uintptr *value)
{
    cc_task_t *task = cc_task_current();

    if (CC_UNLIKELY(cc_future_aborted(future)))
    {
        cc_task_abort(task);
        return _cc_tstack_check_abort(task, CC_CFG_TASK_BLOCK); // no waiter linked yet
    }

    if (cc_future_ready(future))
    {
        if (value) *value = cc_future_value(future);
        return CC_TRUE;
    }

    cc_waiter_t waiter = { 0 };
    cc_future_link(future, task, &waiter);

    while (waiter.task != CC_NULL)
    {
        if (CC_UNLIKELY(!_cc_tstack_suspend(task, cc_tr_wait, CC_FALSE)))
        {
            cc_future_unlink(&waiter); // future or self aborted
            return _cc_tstack_check_abort(task, CC_CFG_TASK_BLOCK); // check unwind after unlink
        }
    }

    if (value) *value = waiter.value;
    return CC_TRUE;
}

#endif // CC_CFG_FUTURE

// end the task from any depth
CC_NORETURN void cc_tstack_exit(cc_uintptr ret)
{
    cc_task_t   *t  = cc_task_current();
    cc_tstack_t *ts = _cc_tstack_of(t);

    _cc_tstack_drain_defers(ts);

    CC_PORT_SET_TASK_RET(ret);
    ts->running = CC_FALSE;
    cc_swap(&ts->saved, ts->saved, (void *)(cc_uintptr)cc_tr_end); // swap to saved (wrapper)

    // ended task maybe freed
    CC_PORT_PANIC("cc_tstack_exit returned");
    __builtin_unreachable();
}

//--------------------------------------------------------------------------------------------------------

#if CC_CFG_TASK_BLOCK

cc_tdefer_func cc_tstack_defer_link(cc_blk_t *node)
{
    cc_tstack_t *ts = _cc_tstack_of(cc_task_current());
    CC_PORT_ASSERT(!CHK || !(node->flags & (1 << 25))); // no __block or nested block capture

    node->isa  = (void *)ts->defers; // link via block's isa
    ts->defers = node;
    return (cc_tdefer_func)(void *)node;
}

void cc_tstack_defer_pop(cc_tdefer_func *node)
{
    cc_tstack_t *ts = _cc_tstack_of(cc_task_current());
    CC_PORT_ASSERT(!CHK || ts->defers == (cc_blk_t *)(void *)(*node));

    ts->defers = (cc_blk_t *)ts->defers->isa; // pop head
    (*node)();
}

void cc_tstack_set_unwind(cc_task_t *t, cc_bool unwind)
{
    CC_PORT_ASSERT(!CHK || cc_tstack_is_stackful(t));
    CC_TSTACK(t)->unwind = unwind;
}

cc_bool cc_tstack_get_unwind(const cc_task_t *t)
{
    CC_PORT_ASSERT(!CHK || cc_tstack_is_stackful(t));
    return CC_TSTACK((cc_task_t *)t)->unwind ? CC_TRUE : CC_FALSE;
}

#endif // CC_CFG_TASK_BLOCK

//--------------------------------------------------------------------------------------------------------

cc_bool cc_tstack_canary_hit(cc_task_t *t)
{
    cc_tstack_t *ts = _cc_tstack_of(t);
    return CC_LIKELY(ts->canary[0] == CC_TSTACK_CANARY && ts->canary[1] == CC_TSTACK_CANARY)
           ? CC_FALSE : CC_TRUE;
}

#endif // CC_CFG_TASK_STACKFUL
