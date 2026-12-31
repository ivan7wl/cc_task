// SPDX-License-Identifier: Apache-2.0

#ifndef CC_TASK_STACKFUL_H
#define CC_TASK_STACKFUL_H

// stackful coroutines in closure (block) and conventional function variants

#include "cc_helper.h"
#include "cc_pp.h"
#include "cc_types.h"
#include "cc_port.h"
#include "cc_future.h"

#ifdef __cplusplus
extern "C" {
#endif

#if CC_CFG_TASK_STACKFUL

//--------------------------------------------------------------------------------------------------------
// queries

/** CC_TRUE if live t is stackful */
CC_INLINE cc_bool cc_tstack_is_stackful(const cc_task_t *t)
{
    return (t->flags & cc_tf_stackful) ? CC_TRUE : CC_FALSE;
}

/** CC_TRUE if stackful t is currently running on its own stack */
cc_bool cc_tstack_is_running(const cc_task_t *t);

//--------------------------------------------------------------------------------------------------------
// public api

#if CC_CFG_TASK_BLOCK

/** Return bytes needed for a task built from blk and stack size, or 0 on invalid capture/size. */
cc_size cc_tstack_size(cc_size stack_size, cc_task_func blk);

#if CC_CFG_USE_MALLOC
/** Return a new auto-free stackful task, or NULL on failure. */
cc_task_t *cc_tstack_new(cc_size stack_size, cc_task_func blk);
#endif

/** Initialize with 8-byte-aligned mem and size from cc_tstack_size().
 *  Return mem as a retained task, or NULL on invalid storage/captures. */
cc_task_t *cc_tstack_init(void *mem, cc_size size, cc_task_func blk);

/** Replace current task and run blk. Success does not return; cc_tr_error if captures are invalid/too large. */
cc_tr_e cc_tstack_exec(cc_task_func blk);

#endif // CC_CFG_TASK_BLOCK

#if CC_CFG_USE_MALLOC
/** Return a new auto-free stackful task, or NULL on failure; copy ctx or zero-fill if NULL. */
cc_task_t *cc_tstack_conv_new(cc_tconv_func func, CC_NULLABLE const void *ctx,
                              cc_size ctx_size, cc_size stack_size);
#endif

/** Initialize with 8-byte-aligned mem; size covers task, ctx and stack.
 *  Return mem as a retained task, or NULL on invalid alignment/size. */
cc_task_t *cc_tstack_conv_init(void *mem, cc_size size, cc_tconv_func func,
                               CC_NULLABLE const void *ctx, cc_size ctx_size);

/** Replace current task with func and run. ctx_size 0 keeps ctx; otherwise copy ctx or zero-fill if NULL.
 *  Success does not return; cc_tr_error if ctx_size > ctx capacity. */
cc_tr_e cc_tstack_conv_exec(cc_tconv_func func, CC_NULLABLE const void *ctx, cc_size ctx_size);

//--------------------------------------------------------------------------------------------------------
// stackful task control primitives

/** Suspend with cc_tr_yield; return CC_TRUE on normal resume. On CC_FALSE,
 *  clean up and return cc_tr_end without suspending again. */
cc_bool cc_tstack_yield(void);
/** Same as cc_tstack_yield(), but the owner receives cc_tr_wait. */
cc_bool cc_tstack_wait(void);

/** Transfer to next. Return CC_TRUE on normal resume; on CC_FALSE, clean up and
 *  return cc_tr_end without suspending again. */
cc_bool cc_tstack_trans(cc_task_t *next);

/** Await a child task from a stackful task.
 *  Return CC_TRUE on normal completion, CC_FALSE on abort, *value receives the child end value. */
cc_bool cc_tstack_await_task(cc_task_t *child, CC_OUT CC_NULLABLE cc_uintptr *value);

#if CC_CFG_FUTURE
/** Await a future on the stackful task stack.
 *  Return CC_TRUE on normal completion, CC_FALSE on abort, *value receives the completed future value. */
cc_bool cc_tstack_await_future(cc_future_t *future, CC_OUT CC_NULLABLE cc_uintptr *value);
#endif

/** generic await, usage: cc_tstack_await(x[, value]), x can be task or future (if enabled);
 *  the optional value defaults to CC_NULL when omitted. */
#if CC_CFG_FUTURE
#define cc_tstack_await(x, ...) _Generic((x),                                                       \
                                         cc_task_t *  : cc_tstack_await_task,                       \
                                         cc_future_t *: cc_tstack_await_future)                     \
                                         ((x), CC_ARG_AT(1, ##__VA_ARGS__, (cc_uintptr *)CC_NULL))
#else
#define cc_tstack_await(x, ...) cc_tstack_await_task((x), CC_ARG_AT(1, ##__VA_ARGS__, (cc_uintptr *)CC_NULL))
#endif // CC_CFG_FUTURE

/** End with result ret from any depth; skipped frames are not unwound. */
CC_NORETURN void cc_tstack_exit(cc_uintptr ret);

/** Yield until cond; return CC_TRUE when met, CC_FALSE on abort. */
#define cc_tstack_yield_until(cond)     ({                                              \
                                            cc_bool ok_ = CC_TRUE;                      \
                                            while (ok_ && !(cond))                      \
                                            {                                           \
                                                ok_ = cc_tstack_yield();                \
                                            }                                           \
                                            ok_;                                        \
                                        })

/** Yield while cond; return CC_TRUE when cond becomes false, CC_FALSE on abort. */
#define cc_tstack_yield_while(cond)     cc_tstack_yield_until(!(cond))

/** Evaluate op once; goto label on CC_FALSE. */
#define cc_tstack_eh(op, label)         do if (CC_UNLIKELY(!(op))) { goto label; } while (0)

//--------------------------------------------------------------------------------------------------------
// defer cleanup

#if CC_CFG_TASK_BLOCK

typedef void (^cc_tdefer_func)(void);

// link a defer block, used by cc_tstack_defer_push()
cc_tdefer_func cc_tstack_defer_link(cc_blk_t *node);

// pop a defer block and run
void cc_tstack_defer_pop(cc_tdefer_func *node);

// push a defer block
CC_INLINE cc_tdefer_func cc_tstack_defer_push(cc_blk_t *buf, cc_tdefer_func blk)
{
    cc_blk_t *b = (cc_blk_t *)(const void *)blk;
    // copy blk to buf if BLOCK_IS_GLOBAL
    b = CC_UNLIKELY(b->flags & (1u << 28)) ? (cc_blk_t *)CC_PORT_MEMCPY(buf, b, sizeof(*b)) : b;
    return cc_tstack_defer_link(b);
}

/** Set the unwind mode:
 *  - CC_FALSE (default): an aborted task returns CC_FALSE on resume points (e.g. cc_tstack_wait());
 *  - CC_TRUE: an aborted task exits and runs defer cleanups, without returning on resume points. */
void cc_tstack_set_unwind(cc_task_t *t, cc_bool unwind);

/** Get the unwind mode. */
cc_bool cc_tstack_get_unwind(const cc_task_t *t);

/** register a defer cleanup closure; example:
 *      int fd = open(path, O_RDONLY);
 *      CC_TSTACK_DEFER(close(fd)); // or CC_TSTACK_DEFER({ close(fd); });
 *  - when this block scope exits, close(fd) runs automatically.
 *  - cc_tstack_exit(ret) / exec: remaining defers on this task run in LIFO order.
 */
#define CC_TSTACK_DEFER(...)    cc_tdefer_func CC_CAT(_cc_tdefer_, __COUNTER__)                 \
                                __attribute__((cleanup(cc_tstack_defer_pop))) =                 \
                                    cc_tstack_defer_push(&(cc_blk_t){ 0 }, ^{ __VA_ARGS__; })

#endif // CC_CFG_TASK_BLOCK

//--------------------------------------------------------------------------------------------------------
// debug

/** CC_TRUE if the bottom 16-byte stack canary was overwritten. */
cc_bool cc_tstack_canary_hit(cc_task_t *t);

#else // CC_CFG_TASK_STACKFUL

// no stackful task in this build, the query still exists and never says yes
CC_INLINE cc_bool cc_tstack_is_stackful(const cc_task_t *t)
{
    CC_UNUSED(t);
    return CC_FALSE;
}

#endif // CC_CFG_TASK_STACKFUL

#ifdef __cplusplus
}
#endif

#endif // CC_TASK_STACKFUL_H
