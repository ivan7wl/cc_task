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
    run_list_t      ready;
    run_list_t      wait;
    run_list_t      free;
    cc_runner_any_t any;
    cc_u16          alive;
    cc_u16          capacity;
    cc_bool         join_any;
    cc_bool         cancelled;
    run_node_t      nodes[];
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

void cc_runner_set_join_any(cc_task_t *runner, cc_bool enable)
{
    if (CC_UNLIKELY(CHK && (!runner || cc_task_ended(runner))))
    {
        _runner_bug("cc_runner: set_join_any on ended runner");
    }
    _runner_ctx(runner)->join_any = enable;
}

void cc_runner_get_any(cc_task_t *runner, CC_OUT cc_runner_any_t *out)
{
    if (CC_UNLIKELY(CHK && (!runner || !out || cc_task_ended(runner))))
    {
        _runner_bug("cc_runner: invalid get_any arguments");
    }
    *out = _runner_ctx(runner)->any;
}

cc_size cc_runner_size(int n)
{
    if (CC_UNLIKELY(CHK && n <= 0))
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

static cc_task_t *_runner_post_init(void *mem, int n, cc_u32 flags)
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

    // add current to runner, handover next
    runner->next     = self_task ? self_task->next : CC_NULL;
    runner->ctx_size = (cc_u16)(CC_OFFSETOF(runner_ctx_t, nodes) + (cc_size)n * sizeof(run_node_t));
    runner->flags    = flags | cc_tf_runner;
    runner->fn       = (void (*)(void))_runner_body;
    runner->ext      = CC_NULL;
    CC_LC_INIT(runner->lc);

    cc_list_init(&ctx->ready, link);
    cc_list_init(&ctx->wait, link);
    cc_list_init(&ctx->free, link);

    ctx->any.task = CC_NULL;
    ctx->any.ret  = 0;
    ctx->any.seq  = (cc_u16)-1;
    ctx->any.last = CC_FALSE;

    ctx->alive     = (cc_u16)n;
    ctx->capacity  = (cc_u16)n;
    ctx->join_any  = CC_FALSE;
    ctx->cancelled = CC_FALSE;

    for (int i = 0; i < n; ++i)
    {
        run_node_t *node = &ctx->nodes[i];
        _attach_node(runner, node, node->task, node_flag_none);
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
    return _runner_post_init(mem, n, flags);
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
    return _runner_post_init(mem, n, flags);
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

    if (cc_list_is_empty(&ctx->free, link))
    {
        node = (run_node_t *)CC_PORT_MALLOC(sizeof(*node));
        if (CC_UNLIKELY(!node))
        {
            return CC_FALSE;
        }
        flags = node_flag_dynamic;
    }
    else node = _list_pop(&ctx->free);

    if (CC_UNLIKELY(ctx->cancelled))
    {
        cc_task_abort(task);
        flags |= node_flag_cancelled;
    }

    _attach_node(runner, node, task, flags);
    ctx->alive++;
    ctx->any.last = CC_FALSE;
    return CC_TRUE;
}

#endif // CC_CFG_USE_MALLOC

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
        cc_task_abort(node->task);
        node->state = run_state_ready; // already hooked, must not go through _ready_push()
        cc_list_add_tail(&ctx->ready, node, link);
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

cc_tr_e cc_runner_schedule(CC_INOUT cc_task_t **runner, cc_size max_steps)
{
    cc_size steps = 0;

    while (1)
    {
        cc_tr_e ret = cc_task_resume_nested(runner);
        if (ret != cc_tr_yield)
        {
            return ret;
        }

        if (max_steps != 0 && ++steps >= max_steps)
        {
            return cc_tr_yield;
        }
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

        if (ctx->join_any)
        {
            ctx->any.seq++;
            ctx->any.task = current;
            ctx->any.ret  = cc_task_ret();
            ctx->any.last = CC_UNLIKELY(ctx->alive == 0) ? CC_TRUE : CC_FALSE;
            return cc_tr_any;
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

        if (!ctx->join_any)
        {
            return cc_tr_yield;
        }

        // bubble the member's completion up; last stays clear, the member is still alive
        ctx->any.seq++;
        ctx->any.task = _runner_ctx(current)->any.task;
        ctx->any.ret  = _runner_ctx(current)->any.ret;
        ctx->any.last = CC_FALSE;
        return cc_tr_any;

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

    if (ret == cc_tr_any && _runner_ctx(runner)->join_any)
    {
        return _wake_owner(runner);
    }

    return ret;
}

//--------------------------------------------------------------------------------------------------------
// up: handle an external wake bypasses outer frames, so detach and explicitly post upwards

static run_node_t *_detach_from_outer(cc_task_t *runner)
{
    run_node_t *outer = (run_node_t *)runner->ext;
    if (!outer)
    {
        return CC_NULL;
    }

    if (CC_UNLIKELY(CHK && (outer->task != runner || !outer->runner)))
    {
        _runner_bug("cc_runner: invalid outer node");
    }

    if (outer->state == run_state_ready || outer->state == run_state_wait)
    {
        if (CC_UNLIKELY(CHK && (runner->fn != (void (*)(void))_resume_hook || !outer->original_fn)))
        {
            _runner_bug("cc_runner: invalid outer hook");
        }

        runner->fn = (void (*)(void))outer->original_fn;
        cc_list_del(outer, link);
    }
    else if (CC_UNLIKELY(CHK))
    {
        _runner_bug("cc_runner: invalid outer state");
    }

    runner->ext        = CC_NULL;
    outer->original_fn = CC_NULL;
    outer->state       = run_state_running;
    return outer;
}

static cc_tr_e _post_up(cc_task_t *runner, run_node_t *node, cc_tr_e ret);

static cc_tr_e _bubble_result(run_node_t *outer, cc_tr_e ret)
{
    return outer ? _post_up(outer->runner, outer, ret) : ret;
}

static cc_tr_e _resume_next(run_node_t *outer, cc_task_t *next, const char *what)
{
    if (CC_UNLIKELY(CHK && (next->ext || !next->fn)))
    {
        _runner_bug(what);
    }

    if (!outer)
    {
        return cc_task_call(next, next, next->ctx);
    }

    outer->task = next;
    cc_tr_e ret = cc_task_call(next, next, next->ctx);
    return _post_up(outer->runner, outer, ret);
}

static cc_tr_e _post_up(cc_task_t *runner, run_node_t *node, cc_tr_e ret)
{
    run_node_t *outer = _detach_from_outer(runner);
    ret = _update_runner(runner, node, ret);

    if (ret == cc_tr_any && _runner_ctx(runner)->join_any && runner->next)
    {
        cc_task_t *next = runner->next;
        runner->next    = CC_NULL;
        return _resume_next(outer, next, "cc_runner: invalid any continuation");
    }

    if (ret == cc_tr_end)
    {
        cc_task_t *next = cc_task_finish(runner);
        if (next)
        {
            return _resume_next(outer, next, "cc_runner: invalid end continuation");
        }
    }

    return _bubble_result(outer, ret);
}

//--------------------------------------------------------------------------------------------------------

static cc_tr_e _resume_hook(cc_task_t *task, void *_, void *ctx_mem)
{
    CC_UNUSED(_, ctx_mem);
    run_node_t *node = (run_node_t *)task->ext;
    if (CC_UNLIKELY(CHK && (node->task != task ||
                            (node->state != run_state_ready && node->state != run_state_wait))))
    {
        _runner_bug("cc_runner: invalid resume hook");
    }

    cc_task_t *runner = node->runner;
    cc_tconv_func fn  = node->original_fn;

    cc_list_del(node, link);
    task->fn  = (void (*)(void))fn;
    task->ext = CC_NULL;

    node->state = run_state_running;
    cc_tr_e ret = cc_task_call(task, task, task->ctx);
    return _post_up(runner, node, ret);
}

static cc_tr_e _runner_body(cc_task_t *runner, void *_, void *ctx_mem)
{
    CC_UNUSED(_);
    runner_ctx_t *ctx = (runner_ctx_t *)ctx_mem;
    if (CC_UNLIKELY(CHK && cc_task_ended(runner)))
    {
        _runner_bug("cc_runner: ended body resumed");
    }

    if (CC_UNLIKELY(ctx->alive == 0)) // final resume after join-any's last complete
    {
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

    task->fn    = (void (*)(void))node->original_fn;
    task->ext   = CC_NULL;
    node->state = run_state_running;
    cc_tr_e ret = cc_task_call(task, task, task->ctx);

    // _post_up handle a nested inner runner resumed externally, not by outer runner
    return CC_UNLIKELY(runner->ext) ? _post_up(runner, node, ret) : _post_down(runner, node, ret);
}

#endif // CC_CFG_RUNNER
