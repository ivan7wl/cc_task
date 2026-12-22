// SPDX-License-Identifier: Apache-2.0

#include "cc_task_conv.h"
#include "cc_port.h"
#include "cc_task.h"

#if CC_CFG_TASK_CONV

#define CHK (1 && CC_CFG_RUNTIME_CHK)

//--------------------------------------------------------------------------------------------------------
// internal api

// fill task header, copy or zero the ctx
static cc_task_t *_cc_tconv_init(cc_task_t *t, cc_tconv_func func, CC_NULLABLE const void *ctx,
                                 cc_size n, cc_tf_e flags)
{
    t->next     = CC_NULL;
    t->ctx_size = (cc_u16)n;
    t->flags    = flags;
    t->fn       = (void (*)(void))func;  // the invoke slot, read by the block call
    t->ext      = CC_NULL;
    CC_LC_INIT(t->lc);

    if (n != 0)
    {
        if (ctx)
        {
            CC_PORT_MEMCPY(t->ctx, ctx, n);
        }
        else CC_PORT_MEMSET(t->ctx, 0, n);
    }

    return t;
}

//--------------------------------------------------------------------------------------------------------
// public api

#if CC_CFG_USE_MALLOC
cc_task_t *cc_tconv_new(cc_tconv_func func, CC_NULLABLE const void *ctx, cc_size ctx_size)
{
    if (CC_UNLIKELY(CHK && ctx_size > 0xFFFFu)) // ctx_size is a cc_u16
    {
        return CC_NULL;
    }

    cc_task_t *t = (cc_task_t *)CC_PORT_MALLOC(CC_TASK_SIZE(ctx_size));
    if (CC_UNLIKELY(!t))
    {
        return CC_NULL;
    }

    return _cc_tconv_init(t, func, ctx, ctx_size, cc_tf_none);
}
#endif // CC_CFG_USE_MALLOC

cc_task_t *cc_tconv_init(void *mem, cc_size size, cc_tconv_func func,
                         CC_NULLABLE const void *ctx, cc_size ctx_size)
{
    if (CC_UNLIKELY(CHK && (ctx_size > 0xFFFFu || size < CC_TASK_SIZE(ctx_size) ||
                            !CC_IS_ALIGNED(mem, CC_ALIGNOF(cc_task_t)))))
    {
        return CC_NULL;
    }

    return _cc_tconv_init((cc_task_t *)mem, func, ctx, ctx_size, cc_tf_retain);
}

cc_tr_e cc_tconv_exec(cc_tconv_func func, CC_NULLABLE const void *ctx, cc_size ctx_size)
{
    cc_task_t *t = cc_task_current();
    if (CC_UNLIKELY(CHK && (cc_tstack_is_stackful(t) || ctx_size > t->ctx_size)))
    {
        return cc_tr_error; // stackful, or ctx does not fit: leave the task untouched
    }

    t->fn     = (void (*)(void))func;
    t->flags &= cc_tf_retain; // preserve ownership and parent link, clear the old abort
    CC_LC_INIT(t->lc);

    if (ctx_size != 0)
    {
        if (ctx)
        {
            CC_PORT_MEMMOVE(t->ctx, ctx, ctx_size);
        }
        else CC_PORT_MEMSET(t->ctx, 0, ctx_size);
    }

    return cc_task_call(t, t, t->ctx);
}

#endif // CC_CFG_TASK_CONV
