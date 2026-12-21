// SPDX-License-Identifier: Apache-2.0

#ifndef CC_FUTURE_H
#define CC_FUTURE_H

// future: awaitable single-shot completion object.

#include "cc_types.h"
#include "cc_list.h"
#include "cc_primitive.h"

#ifdef __cplusplus
extern "C" {
#endif

#if CC_CFG_FUTURE

typedef struct _cc_future_t cc_future_t;
typedef struct _cc_waiter_t cc_waiter_t;

typedef cc_list_head_t(_cc_waiter_t) cc_future_list_t;

typedef enum _cc_future_state_e
{
    cc_future_state_pending = 0,
    cc_future_state_done,
    cc_future_state_aborted,
} cc_future_state_e;

struct _cc_waiter_t
{
    cc_future_list_t link;
    cc_task_t       *task;
    cc_uintptr       value;
};

struct _cc_future_t
{
    cc_future_list_t  waiters;
    cc_uintptr        value;
    cc_future_state_e state;
};

typedef void (*cc_future_cb)(cc_task_t *task, void *arg);

//--------------------------------------------------------------------------------------------------------

// internal: link waiter for task, called by CC_FUTURE_AWAIT
cc_bool cc_future_link(cc_future_t *future, cc_task_t *task, cc_waiter_t *waiter);

/** Remove waiter from its future list, used on external task abort cleanup. */
void cc_future_unlink(cc_waiter_t *waiter);

/** Store value, mark done and wake all linked waiters. Returns CC_FALSE if resolved.
 *  When cb is NULL, waiters are resumed synchronously; otherwise cb is called for each waiter
 *  without resuming it, leaving scheduling to the caller. */
cc_bool cc_future_resolve(cc_future_t *future, cc_uintptr value,
                          CC_NULLABLE cc_future_cb cb, void *arg);

/** Mark aborted and wake all linked waiters with abort semantics. Returns CC_FALSE if resolved.
 *  When cb is NULL, waiters are resumed synchronously; otherwise each waiter is marked aborted
 *  and passed to cb without resuming it. */
cc_bool cc_future_abort(cc_future_t *future, CC_NULLABLE cc_future_cb cb, void *arg);

/** Reset a done or aborted future back to pending for reuse, clearing its value.
 *  Returns CC_FALSE if the future is still pending (not completed yet). */
cc_bool cc_future_reset(cc_future_t *future);

/** Return CC_TRUE if future is done or aborted (CC_FUTURE_AWAIT does not suspend). */
CC_INLINE cc_bool cc_future_ready(const cc_future_t *future)
{
    return (future->state != cc_future_state_pending) ? CC_TRUE : CC_FALSE;
}

/** Return CC_TRUE if future was aborted. */
CC_INLINE cc_bool cc_future_aborted(const cc_future_t *future)
{
    return (future->state == cc_future_state_aborted) ? CC_TRUE : CC_FALSE;
}

/** Return the completed value; caller ensures the future is done. */
CC_INLINE cc_uintptr cc_future_value(const cc_future_t *future)
{
    return future->value;
}

//--------------------------------------------------------------------------------------------------------

// await a future: CC_FUTURE_AWAIT(t, future, waiter[, value_var])
#define CC_FUTURE_AWAIT(t, future, waiter, ...)                                                     \
do                                                                                                  \
{                                                                                                   \
    cc_future_t *cc_future_ = (future);                                                             \
    CC_THROW_ON((t), cc_future_aborted(cc_future_));                                                \
    if (!cc_future_ready(cc_future_))                                                               \
    {                                                                                               \
        cc_future_link(cc_future_, (t), (waiter));                                                  \
        CC_WAIT((t));                                                                               \
        __VA_OPT__((__VA_ARGS__) = (waiter)->value;)                                                \
    }                                                                                               \
    else { __VA_OPT__((__VA_ARGS__) = cc_future_value(cc_future_);) }                               \
} while (0)

#else // CC_CFG_FUTURE

#define CC_FUTURE_AWAIT(...) do {                                                                   \
    CC_STATIC_ASSERT(0, "cc_future: CC_CFG_FUTURE is 0");                                           \
    CC_UNUSED(__VA_ARGS__);                                                                         \
} while (0)

#endif // CC_CFG_FUTURE

#ifdef __cplusplus
}
#endif

#endif // CC_FUTURE_H
