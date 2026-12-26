// SPDX-License-Identifier: Apache-2.0

#include "cc_helper.h"
#include "cc_task.h"
#include "cc_list.h"
#include "cc_types.h"

#include <stdarg.h>

#if CC_CFG_RUNNER

#define CHK (1 && CC_CFG_RUNTIME_CHK)

typedef enum _node_flag_e
{
    node_flag_none      = 0,
    node_flag_dynamic   = CC_BIT(0),
    node_flag_cancelled = CC_BIT(1),
} node_flag_e;

typedef enum _run_state_e
{
    run_state_free = 0,
    run_state_ready,
    run_state_running,
    run_state_wait,
} run_state_e;

typedef struct _run_node_t run_node_t;
typedef cc_list_head_t(_run_node_t) run_list_t;

struct _run_node_t
{
    run_list_t     link;
    cc_task_t     *task;
    cc_tconv_func  original_fn;
    cc_task_t     *runner;
    cc_u8          flags; // node_flag_e
    cc_u8          state; // run_state_e
};

typedef struct _runner_ctx_t
{
    run_list_t       ready;
    run_list_t       wait;
    run_list_t       free;
    cc_runner_any_t *any;
    cc_u16           alive;
    cc_u16           capacity;
    cc_u16           seq;
    cc_bool          cancelled;
    cc_bool          running;
    run_node_t       nodes[];
} runner_ctx_t;

CC_STATIC_ASSERT(CC_OFFSETOF(runner_ctx_t, nodes) <= 0xFFFFu, "cc_runner: ctx_size");

//--------------------------------------------------------------------------------------------------------

static runner_ctx_t *_runner_ctx(cc_task_t *runner)
{
    return CC_CTX(runner, runner_ctx_t);
}

static CC_NORETURN void _runner_bug(const char *what)
{
    CC_PORT_PANIC(what);
    __builtin_unreachable();
}

void cc_runner_set_join_any(cc_task_t *runner, CC_OUT CC_NULLABLE cc_runner_any_t *any)
{
    if (CC_UNLIKELY(CHK && (!runner || cc_task_ended(runner))))
    {
        _runner_bug("cc_runner: set_join_any on ended runner");
    }
    _runner_ctx(runner)->any = any;
}

cc_size cc_runner_size(int n)
{
    if (CC_UNLIKELY(CHK && n < 0))
    {
        return 0;
    }

    cc_size count = (cc_size)n;
    cc_size fixed = CC_OFFSETOF(runner_ctx_t, nodes);
    if (CC_UNLIKELY(CHK && count > (0xFFFFu - fixed) / sizeof(run_node_t)))
    {
        return 0; // runner.ctx_size is a cc_u16
    }

    return CC_TASK_SIZE(fixed + count * sizeof(run_node_t));
}

//--------------------------------------------------------------------------------------------------------

static cc_tr_e _runner_body(cc_task_t *runner, void *_, void *ctx);
static cc_tr_e _resume_hook(cc_task_t *task, void *_, void *ctx);

static void _ready_push(cc_task_t *runner, run_node_t *node)
{
    cc_task_t *task   = node->task;
    node->original_fn = (cc_tconv_func)task->fn;
    task->fn          = (void (*)(void))_resume_hook;
    task->ext         = node;
    node->state       = run_state_ready;
    cc_list_add_tail(&_runner_ctx(runner)->ready, node, link);
}

static void _wait_push(cc_task_t *runner, run_node_t *node)
{
    node->state = run_state_wait;
    cc_list_add_tail(&_runner_ctx(runner)->wait, node, link);
}

static void _attach_node(cc_task_t *runner, run_node_t *node, cc_task_t *task, cc_u8 flags)
{
    node->task        = task;
    node->original_fn = CC_NULL;
    node->runner      = runner;
    node->flags       = flags;
    _ready_push(runner, node);
}

static run_node_t *_list_pop(run_list_t *head)
{
    run_node_t *node = cc_list_first(head);
    cc_list_del(node, link);
    return node;
}

//--------------------------------------------------------------------------------------------------------

static runner_ctx_t *_runner_pre_init(void *mem, cc_size size, int n)
{
    cc_size need = cc_runner_size(n);
    if (CC_UNLIKELY(CHK && (need == 0 || size < need || !CC_IS_ALIGNED(mem, CC_ALIGNOF(cc_task_t)))))
    {
        return CC_NULL;
    }

    return CC_CTX((cc_task_t *)mem, runner_ctx_t);
}

static cc_bool _task_is_valid(const cc_task_t *task, const cc_task_t *current)
{
    return task->fn && !task->ext && !cc_task_ended(task) && (!task->next || task == current);
}

static cc_bool _validate_tasks(const runner_ctx_t *ctx, int n, const cc_task_t *current,
                               CC_OUT cc_task_t **self_task)
{
    for (int i = 0; i < n; ++i)
    {
        cc_task_t *task = ctx->nodes[i].task;
        if (CC_UNLIKELY(CHK && !_task_is_valid(task, current)))
        {
            return CC_FALSE;
        }

        if (task == current) // current task includes itself in the new runner
        {
            *self_task = task;
        }
    }
    return CC_TRUE;
}

static cc_task_t *_runner_post_init(void *mem, cc_size size, int n, cc_u32 flags)
{
    cc_task_t *runner    = (cc_task_t *)mem;
    runner_ctx_t *ctx    = CC_CTX(runner, runner_ctx_t);
    cc_task_t *current   = cc_task_current();
    cc_task_t *self_task = CC_NULL; // non-NULL when current add self to runner

    cc_bool valid = _validate_tasks(ctx, n, current, &self_task); // also finds current adding itself
    if (CC_UNLIKELY(CHK && !valid))
    {
        return CC_NULL;
    }

    cc_size fixed     = CC_OFFSETOF(runner_ctx_t, nodes);
    cc_size max_nodes = (0xFFFFu - fixed) / sizeof(run_node_t);
    cc_size cap       = (cc_size)n;
    if (size >= CC_TASK_SIZE(fixed))
    {
        cap = cc_max(cap, (size - CC_TASK_SIZE(fixed)) / sizeof(run_node_t));
    }
    cap = cc_min(cap, max_nodes);

    // add current to runner, handover next
    runner->next     = self_task ? self_task->next : CC_NULL;
    runner->ctx_size = (cc_u16)(fixed + cap * sizeof(run_node_t));
    runner->flags    = flags | cc_tf_runner;
    runner->fn       = (void (*)(void))_runner_body;
    runner->ext      = CC_NULL;
    CC_LC_INIT(runner->lc);

    cc_list_init(&ctx->ready, link);
    cc_list_init(&ctx->wait, link);
    cc_list_init(&ctx->free, link);

    ctx->any       = CC_NULL;
    ctx->alive     = (cc_u16)n;
    ctx->capacity  = (cc_u16)cap;
    ctx->seq       = (cc_u16)-1;
    ctx->cancelled = CC_FALSE;
    ctx->running   = CC_FALSE;

    for (int i = 0; i < n; ++i)
    {
        run_node_t *node = &ctx->nodes[i];
        _attach_node(runner, node, node->task, node_flag_none);
    }

    for (cc_size i = (cc_size)n; i < cap; ++i)
    {
        run_node_t *node  = &ctx->nodes[i];
        node->task        = CC_NULL;
        node->original_fn = CC_NULL;
        node->runner      = runner;
        node->flags       = node_flag_none;
        node->state       = run_state_free;
        cc_list_add(&ctx->free, node, link);
    }

    if (self_task)
    {
        self_task->next = CC_NULL;
    }
    return runner;
}

//--------------------------------------------------------------------------------------------------------

static cc_task_t *_runner_vinit(void *mem, cc_size size, int n, cc_u32 flags, va_list ap)
{
    runner_ctx_t *ctx = _runner_pre_init(mem, size, n);
    if (CC_UNLIKELY(CHK && !ctx))
    {
        return CC_NULL;
    }

    for (int i = 0; i < n; ++i)
    {
        ctx->nodes[i].task = va_arg(ap, cc_task_t *);
    }
    return _runner_post_init(mem, size, n, flags);
}

cc_task_t *cc_runner_init_n(void *mem, cc_size size, int n, ...)
{
    va_list ap;
    va_start(ap, n);
    cc_task_t *runner = _runner_vinit(mem, size, n, cc_tf_retain, ap);
    va_end(ap);
    return runner;
}

//--------------------------------------------------------------------------------------------------------

static cc_task_t *_runner_ainit(void *mem, cc_size size, int n, cc_u32 flags,
                                   cc_task_t *const tasks[])
{
    runner_ctx_t *ctx = _runner_pre_init(mem, size, n);
    if (CC_UNLIKELY(CHK && !ctx))
    {
        return CC_NULL;
    }

    for (int i = 0; i < n; ++i)
    {
        ctx->nodes[i].task = tasks[i];
    }
    return _runner_post_init(mem, size, n, flags);
}

cc_task_t *cc_runner_init_a(void *mem, cc_size size, int n, cc_task_t *const tasks[])
{
    return _runner_ainit(mem, size, n, cc_tf_retain, tasks);
}

//--------------------------------------------------------------------------------------------------------

#if CC_CFG_USE_MALLOC

static void *_runner_alloc(int n, CC_OUT cc_size *size)
{
    *size = cc_runner_size(n);
    if (CC_UNLIKELY(CHK && *size == 0))
    {
        return CC_NULL;
    }
    return CC_PORT_MALLOC(*size);
}

cc_task_t *cc_runner_new_n(int n, ...)
{
    cc_size size;
    void *mem = _runner_alloc(n, &size);
    if (CC_UNLIKELY(!mem))
    {
        return CC_NULL;
    }

    va_list ap;
    va_start(ap, n);
    cc_task_t *runner = _runner_vinit(mem, size, n, cc_tf_none, ap);
    va_end(ap);

    if (CC_UNLIKELY(CHK && !runner))
    {
        CC_PORT_FREE(mem);
    }
    return runner;
}

cc_task_t *cc_runner_new_a(int n, cc_task_t *const tasks[])
{
    cc_size size;
    void *mem = _runner_alloc(n, &size);
    if (CC_UNLIKELY(!mem))
    {
        return CC_NULL;
    }

    cc_task_t *runner = _runner_ainit(mem, size, n, cc_tf_none, tasks);
    if (CC_UNLIKELY(CHK && !runner))
    {
        CC_PORT_FREE(mem);
    }
    return runner;
}

#endif // CC_CFG_USE_MALLOC

cc_bool cc_runner_add(cc_task_t *runner, cc_task_t *task)
{
    // do not support runner add self or current task
    if (CC_UNLIKELY(CHK && (runner == task || cc_task_ended(runner) ||
                            !_task_is_valid(task, CC_NULL) || task == cc_task_current())))
    {
        return CC_FALSE;
    }

    runner_ctx_t *ctx = _runner_ctx(runner);
    if (CC_UNLIKELY(CHK && ctx->alive == (cc_u16)-1)) // runner full
    {
        return CC_FALSE;
    }

    run_node_t *node;
    cc_u8 flags = node_flag_none;

    if (!cc_list_is_empty(&ctx->free, link))
    {
        node = _list_pop(&ctx->free);
    }
    else
    {
#if CC_CFG_USE_MALLOC
        if (runner->flags & cc_tf_retain)
        {
            return CC_FALSE;
        }

        node = (run_node_t *)CC_PORT_MALLOC(sizeof(*node));
        if (CC_UNLIKELY(!node))
        {
            return CC_FALSE;
        }

        flags = node_flag_dynamic;
#else
        return CC_FALSE;
#endif
    }

    if (CC_UNLIKELY(ctx->cancelled))
    {
        cc_task_abort(task);
        flags |= node_flag_cancelled;
    }

    _attach_node(runner, node, task, flags);
    ctx->alive++;
    if (runner->ext)
    {
        cc_runner_wake(runner, CC_NULL);
    }
    return CC_TRUE;
}

//--------------------------------------------------------------------------------------------------------

void cc_runner_abort(cc_task_t *runner)
{
    if (CC_UNLIKELY(CHK && (!runner || !(runner->flags & cc_tf_runner) || cc_task_ended(runner))))
    {
        _runner_bug("cc_runner: invalid abort");
    }

    runner->flags |= cc_tf_abort;
    cc_runner_cancel(runner);
}

void cc_runner_cancel(cc_task_t *runner)
{
    if (CC_UNLIKELY(CHK && (!runner || !(runner->flags & cc_tf_runner))))
    {
        _runner_bug("cc_runner: invalid cancel");
    }

    if (CC_UNLIKELY(cc_task_ended(runner)))
    {
        return;
    }

    runner_ctx_t *ctx = _runner_ctx(runner);
    if (CC_UNLIKELY(ctx->cancelled))
    {
        return;
    }
    ctx->cancelled = CC_TRUE;

    run_node_t *node;
    cc_list_foreach(&ctx->ready, node, link)
    {
        node->flags |= node_flag_cancelled;
        cc_task_abort(node->task);
    }

    while (!cc_list_is_empty(&ctx->wait, link))
    {
        node = _list_pop(&ctx->wait);
        node->flags |= node_flag_cancelled;
        node->state  = run_state_ready; // unlinked; nested abort must not delete this node again
        cc_task_abort(node->task);
        cc_list_add_tail(&ctx->ready, node, link);
    }

    // parked on a parent wait queue: promote this runner and its ancestors, as cc_runner_add does
    if (runner->ext && ((run_node_t *)runner->ext)->state == run_state_wait)
    {
        cc_runner_wake(runner, CC_NULL);
    }
}

void cc_runner_wake(cc_task_t *task, void *arg)
{
    CC_UNUSED(arg);
    if (CC_UNLIKELY(CHK && (!task || !task->ext)))
    {
        _runner_bug("cc_runner: wake task not in runner");
    }

    run_node_t *node = (run_node_t *)task->ext;
    while (node)
    {
        if (CC_UNLIKELY(CHK && (node->task != task || !node->runner)))
        {
            _runner_bug("cc_runner: invalid wake node");
        }

        cc_task_t *runner = node->runner;
        if (node->state == run_state_wait)
        {
            cc_list_del(node, link);
            node->state = run_state_ready; // already hooked, must not go through _ready_push()
            cc_list_add_tail(&_runner_ctx(runner)->ready, node, link);
        }
        else if (CC_UNLIKELY(CHK && node->state != run_state_ready))
        {
            _runner_bug("cc_runner: invalid wake state");
        }

        task = runner;
        node = (run_node_t *)runner->ext;
    }
}

static void _retire_node(run_node_t *node)
{
    cc_task_t *runner = node->runner;
    node->task        = CC_NULL;
    node->original_fn = CC_NULL;

    if (node->flags & node_flag_dynamic)
    {
#if CC_CFG_USE_MALLOC
        CC_PORT_FREE(node);
#else
        CC_UNUSED(node);
#endif
    }
    else
    {
        node->state = run_state_free;
        cc_list_add(&_runner_ctx(runner)->free, node, link);
    }
}

//--------------------------------------------------------------------------------------------------------

static cc_tr_e _update_runner(cc_task_t *runner, run_node_t *node, cc_tr_e ret)
{
    runner_ctx_t *ctx     = _runner_ctx(runner);
    cc_task_t    *current = cc_task_current();

    node->task = current; // track latest task on task chain, including the final ended task
    CC_PORT_SET_CURRENT_TASK(runner);

    // a member that was running when the runner was aborted/cancelled is marked once it suspends
    if (CC_UNLIKELY(ret != cc_tr_end && ctx->cancelled && !(node->flags & node_flag_cancelled)))
    {
        node->flags |= node_flag_cancelled;
        cc_task_abort(current);
        ret = (ret == cc_tr_wait) ? cc_tr_yield : ret;
    }

    switch (ret)
    {
    case cc_tr_yield:
    case cc_tr_wait:
        if (CC_UNLIKELY(CHK && (current == runner || current->ext)))
        {
            _runner_bug("cc_runner: invalid continuation");
        }

        if (ret == cc_tr_wait)
        {
            node->original_fn = (cc_tconv_func)current->fn;
            current->fn  = (void (*)(void))_resume_hook;
            current->ext = node;
            _wait_push(runner, node);
        }
        else _ready_push(runner, node);

        return cc_list_is_empty(&ctx->ready, link) ? cc_tr_wait : cc_tr_yield;

    case cc_tr_end:
        if (CC_UNLIKELY(CHK && ctx->alive == 0))
        {
            _runner_bug("cc_runner: invalid end state");
        }

        ctx->alive--;
        _retire_node(node);

        if (ctx->any)
        {
            ctx->any->seq  = ++ctx->seq;
            ctx->any->task = current;
            ctx->any->ret  = cc_task_ret();
            ctx->any->last = CC_UNLIKELY(ctx->alive == 0) ? CC_TRUE : CC_FALSE;
            return (ctx->alive == 0) ? cc_tr_end : cc_tr_any;
        }

        if (ctx->alive == 0)
        {
            return cc_tr_end;
        }
        return cc_list_is_empty(&ctx->ready, link) ? cc_tr_wait : cc_tr_yield;

    case cc_tr_any:
        if (CC_UNLIKELY(CHK && (current == runner || current->ext ||
                                current->fn != (void (*)(void))_runner_body)))
        {
            _runner_bug("cc_runner: invalid any continuation");
        }

        _ready_push(runner, node); // an inner runner has not ended
        return cc_tr_yield;

    case cc_tr_error:
        if (CC_UNLIKELY(CHK && current->ext))
        {
            _runner_bug("cc_runner: invalid error continuation");
        }

        _ready_push(runner, node);
        return cc_tr_error;

    case cc_tr_trans:
        if (CC_UNLIKELY(CHK))
        {
            _runner_bug("cc_runner: invalid continuation");
        }
        return cc_tr_error;

    default:
        if (CC_UNLIKELY(CHK))
        {
            _runner_bug("cc_runner: invalid task result");
        }
        return cc_tr_error;
    }
}

static cc_tr_e _wake_owner(cc_task_t *runner)
{
    cc_task_t *owner = runner->next;
    if (!owner)
    {
        return cc_tr_any;
    }

    runner->next = CC_NULL;
    return cc_task_call(owner, owner, owner->ctx);
}

// normal outer-to-inner calls already have an outer C frame to receive the result
static cc_tr_e _post_down(cc_task_t *runner, run_node_t *node, cc_tr_e ret)
{
    ret = _update_runner(runner, node, ret);
    if (ret == cc_tr_end)
    {
        return cc_task_end(runner);
    }

    if (ret == cc_tr_any && _runner_ctx(runner)->any)
    {
        return _wake_owner(runner);
    }

    return ret;
}

//--------------------------------------------------------------------------------------------------------

static cc_tr_e _resume_hook(cc_task_t *task, void *_, void *ctx_mem)
{
    CC_UNUSED(_, ctx_mem);
    run_node_t *node = (run_node_t *)task->ext;
    if (CC_UNLIKELY(CHK && (!node || node->task != task || !node->runner ||
                            (node->state != run_state_ready && node->state != run_state_wait))))
    {
        _runner_bug("cc_runner: invalid resume hook");
    }

    cc_task_t *runner = node->runner;
    cc_list_del(node, link);
    node->state = run_state_ready; // already hooked, must not go through _ready_push()
    cc_list_add(&_runner_ctx(runner)->ready, node, link);

    if (CC_UNLIKELY(_runner_ctx(runner)->running))
    {
        CC_PORT_SET_CURRENT_TASK(runner);
        return cc_tr_yield;
    }

    CC_MUSTTAIL return cc_task_call(runner, runner, runner->ctx);
}

static cc_tr_e _runner_body(cc_task_t *runner, void *_, void *ctx_mem)
{
    CC_UNUSED(_);
    runner_ctx_t *ctx = (runner_ctx_t *)ctx_mem;
    if (CC_UNLIKELY(CHK && (cc_task_ended(runner) || ctx->running)))
    {
        _runner_bug("cc_runner: invalid runner body resume");
    }

    if (CC_UNLIKELY(ctx->alive == 0))
    {
        if (ctx->any)
        {
            ctx->any->task = CC_NULL;
            ctx->any->ret  = 0;
            ctx->any->seq  = ctx->seq;
            ctx->any->last = CC_TRUE;
        }

        cc_task_t *up = cc_task_finish(runner);
        if (!up)
        {
            return cc_tr_end;
        }
        CC_MUSTTAIL return cc_task_call(up, up, up->ctx);
    }

    if (cc_list_is_empty(&ctx->ready, link))
    {
        CC_PORT_SET_CURRENT_TASK(runner);
        return cc_tr_wait;
    }

    run_node_t *node = _list_pop(&ctx->ready);
    cc_task_t *task  = node->task;
    if (CC_UNLIKELY(CHK && (task->ext != node || task->fn != (void (*)(void))_resume_hook ||
                            !node->original_fn)))
    {
        _runner_bug("cc_runner: invalid ready node");
    }

    task->fn     = (void (*)(void))node->original_fn;
    task->ext    = CC_NULL;
    node->state  = run_state_running;

    ctx->running = CC_TRUE;
    cc_tr_e ret  = cc_task_call(task, task, task->ctx);
    ctx->running = CC_FALSE;

    return _post_down(runner, node, ret);
}

#endif // CC_CFG_RUNNER
