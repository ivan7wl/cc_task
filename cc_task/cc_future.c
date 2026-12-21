// SPDX-License-Identifier: Apache-2.0

#include "cc_helper.h"
#include "cc_task.h"
#include "cc_list.h"
#include "cc_types.h"
#include "cc_future.h"

#if CC_CFG_FUTURE

#define CHK (1 && CC_CFG_RUNTIME_CHK)

static CC_NORETURN void _future_bug(const char *what)
{
    CC_PORT_PANIC(what);
    __builtin_unreachable();
}

static void _future_list_init(cc_future_t *future)
{
    if (CC_UNLIKELY(future->waiters.next == 0))
    {
        cc_list_init(&future->waiters, link);
    }
}

static void _future_wake_one(cc_future_list_t *waiters, cc_uintptr value, cc_future_state_e state,
                             CC_NULLABLE cc_future_cb cb, void *arg)
{
    cc_waiter_t *waiter = cc_list_first(waiters);
    cc_task_t   *task   = waiter->task;

    cc_future_unlink(waiter);

    if (CC_UNLIKELY(cc_task_ended(task)))
    {
        return;
    }

    if (CC_UNLIKELY(state == cc_future_state_aborted))
    {
        cc_task_abort(task);
    }
    else waiter->value = value;

    if (cb)
    {
        cb(task, arg);
    }
    else cc_task_call(task, task, task->ctx);
}

// resolve future, then wake all waiters
static cc_bool _future_resolve(cc_future_t *future, cc_uintptr value, cc_future_state_e state,
                               CC_NULLABLE cc_future_cb cb, void *arg)
{
    _future_list_init(future);
    if (CC_UNLIKELY(future->state != cc_future_state_pending))
    {
        return CC_FALSE;
    }

    future->value = value;
    future->state = state;

    cc_future_list_t wake;
    cc_list_init(&wake, link);
    cc_list_splice(&wake, &future->waiters, link);
    cc_list_init(&future->waiters, link);

    cc_task_t *prev_task = CC_PORT_CURRENT_TASK();
    cc_uintptr prev_ret  = CC_PORT_TASK_RET();

    while (!cc_list_is_empty(&wake, link))
    {
        _future_wake_one(&wake, value, state, cb, arg);
    }

    CC_PORT_SET_TASK_RET(prev_ret);
    CC_PORT_SET_CURRENT_TASK(prev_task);
    return CC_TRUE;
}

//--------------------------------------------------------------------------------------------------------

cc_bool cc_future_link(cc_future_t *future, cc_task_t *task, cc_waiter_t *waiter)
{
    if (CC_UNLIKELY(CHK && waiter->task))
    {
        _future_bug("cc_future: waiter already linked");
    }

    _future_list_init(future);
    if (CC_UNLIKELY(future->state != cc_future_state_pending))
    {
        return CC_FALSE;
    }

    waiter->task = task;
    cc_list_add_tail(&future->waiters, waiter, link);
    return CC_TRUE;
}

void cc_future_unlink(cc_waiter_t *waiter)
{
    if (CC_UNLIKELY(!waiter->task))
    {
        return;
    }

    cc_list_del(waiter, link);
    waiter->task = CC_NULL;
}

cc_bool cc_future_resolve(cc_future_t *future, cc_uintptr value,
                          CC_NULLABLE cc_future_cb cb, void *arg)
{
    return _future_resolve(future, value, cc_future_state_done, cb, arg);
}

cc_bool cc_future_abort(cc_future_t *future, CC_NULLABLE cc_future_cb cb, void *arg)
{
    return _future_resolve(future, 0, cc_future_state_aborted, cb, arg);
}

cc_bool cc_future_reset(cc_future_t *future)
{
    if (CC_UNLIKELY(future->state == cc_future_state_pending))
    {
        return CC_FALSE;
    }

    if (CC_UNLIKELY(CHK && future->waiters.next != 0 && !cc_list_is_empty(&future->waiters, link)))
    {
        _future_bug("cc_future: reset with linked waiters");
    }

    future->waiters = (cc_future_list_t){ 0 };
    future->value   = 0;
    future->state   = cc_future_state_pending;
    return CC_TRUE;
}

#endif // CC_CFG_FUTURE
