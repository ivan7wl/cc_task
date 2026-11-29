// SPDX-License-Identifier: Apache-2.0

#include "cc_helper.h"
#include "cc_task.h"
#include "cc_list.h"
#include "cc_types.h"

#include <stdarg.h>

typedef enum _node_flag_e
{
    node_flag_none    = 0,
    node_flag_dynamic = CC_BIT(0),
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
    run_list_t ready;
    run_list_t free;
    cc_u16     alive;
    cc_u16     capacity;
    run_node_t nodes[];
} runner_ctx_t;

CC_STATIC_ASSERT(CC_OFFSETOF(runner_ctx_t, nodes) <= 0xFFFFu, "cc_runner: ctx_size");

//--------------------------------------------------------------------------------------------------------

cc_size cc_runner_size(int n)
{
    if (CC_UNLIKELY(n <= 0))
    {
        return 0;
    }

    cc_size count = (cc_size)n;
    cc_size fixed = CC_OFFSETOF(runner_ctx_t, nodes);
    if (CC_UNLIKELY(count > (0xFFFFu - fixed) / sizeof(run_node_t)))
    {
        return 0; // runner.ctx_size is a cc_u16
    }

    return CC_TASK_SIZE(fixed + count * sizeof(run_node_t));
}

//--------------------------------------------------------------------------------------------------------

static cc_tr_e _runner_body(cc_task_t *runner, void *_, void *ctx);

static runner_ctx_t *_runner_ctx(cc_task_t *runner)
{
    return CC_CTX(runner, runner_ctx_t);
}

static void _ready_push(cc_task_t *runner, run_node_t *node)
{
    node->task->ext = node;
    node->state     = run_state_ready;
    cc_list_add_tail(&_runner_ctx(runner)->ready, node, link);
}

static void _attach_node(cc_task_t *runner, run_node_t *node, cc_task_t *task, node_flag_e flags)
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
    if (CC_UNLIKELY(need == 0 || size < need || !CC_IS_ALIGNED(mem, CC_ALIGNOF(cc_task_t))))
    {
        return CC_NULL;
    }

    return CC_CTX((cc_task_t *)mem, runner_ctx_t);
}

static cc_bool _task_is_valid(const cc_task_t *task, const cc_task_t *owner)
{
    return task->fn != CC_NULL && task->ext == CC_NULL && !cc_task_ended(task) &&
           (task->next == CC_NULL || task == owner);
}

static cc_bool _validate_tasks(const runner_ctx_t *ctx, int n, const cc_task_t *owner,
                               CC_OUT cc_task_t **self)
{
    for (int i = 0; i < n; ++i)
    {
        cc_task_t *task = ctx->nodes[i].task;
        if (CC_UNLIKELY(!_task_is_valid(task, owner)))
        {
            return CC_FALSE;
        }

        if (task == owner) // owner task add self to runner
        {
            *self = task;
        }
    }
    return CC_TRUE;
}

static cc_task_t *_runner_post_init(void *mem, int n, cc_u32 flags)
{
    cc_task_t *runner = (cc_task_t *)mem;
    runner_ctx_t *ctx = CC_CTX(runner, runner_ctx_t);
    cc_task_t *owner  = cc_task_current();
    cc_task_t *self   = CC_NULL; // not null if owner add self to runner

    if (CC_UNLIKELY(!_validate_tasks(ctx, n, owner, &self)))
    {
        return CC_NULL;
    }

    runner->next     = self != CC_NULL ? self->next : CC_NULL; // runner continue owner's next
    runner->ctx_size = (cc_u16)(CC_OFFSETOF(runner_ctx_t, nodes) + (cc_size)n * sizeof(run_node_t));
    runner->flags    = flags | cc_tf_runner;
    runner->fn       = (void (*)(void))_runner_body;
    runner->ext      = CC_NULL;
    CC_LC_INIT(runner->lc);

    cc_list_init(&ctx->ready, link);
    cc_list_init(&ctx->free, link);
    ctx->alive    = (cc_u16)n;
    ctx->capacity = (cc_u16)n;

    for (int i = 0; i < n; ++i)
    {
        run_node_t *node = &ctx->nodes[i];
        _attach_node(runner, node, node->task, node_flag_none);
    }

    if (self != CC_NULL)
    {
        self->next = CC_NULL;
    }
    return runner;
}

//--------------------------------------------------------------------------------------------------------

static cc_task_t *_runner_vinit(void *mem, cc_size size, int n, cc_u32 flags, va_list ap)
{
    runner_ctx_t *ctx = _runner_pre_init(mem, size, n);
    if (CC_UNLIKELY(ctx == CC_NULL))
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
    if (CC_UNLIKELY(ctx == CC_NULL))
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
    if (CC_UNLIKELY(*size == 0))
    {
        return CC_NULL;
    }
    return CC_PORT_MALLOC(*size);
}

cc_task_t *cc_runner_new_n(int n, ...)
{
    cc_size size;
    void *mem = _runner_alloc(n, &size);
    if (CC_UNLIKELY(mem == CC_NULL))
    {
        return CC_NULL;
    }

    va_list ap;
    va_start(ap, n);
    cc_task_t *runner = _runner_vinit(mem, size, n, cc_tf_none, ap);
    va_end(ap);

    if (CC_UNLIKELY(runner == CC_NULL))
    {
        CC_PORT_FREE(mem);
    }
    return runner;
}

cc_task_t *cc_runner_new_a(int n, cc_task_t *const tasks[])
{
    cc_size size;
    void *mem = _runner_alloc(n, &size);
    if (CC_UNLIKELY(mem == CC_NULL))
    {
        return CC_NULL;
    }

    cc_task_t *runner = _runner_ainit(mem, size, n, cc_tf_none, tasks);
    if (CC_UNLIKELY(runner == CC_NULL))
    {
        CC_PORT_FREE(mem);
    }
    return runner;
}

cc_bool cc_runner_add(cc_task_t *runner, cc_task_t *task)
{
    // add do not support add owner self to runner
    if (CC_UNLIKELY(!(runner->flags & cc_tf_runner) || runner == task || cc_task_ended(runner) ||
        !_task_is_valid(task, CC_NULL) || task == cc_task_current()))
    {
        return CC_FALSE;
    }

    runner_ctx_t *ctx = _runner_ctx(runner);
    if (CC_UNLIKELY(ctx->alive == 0 || ctx->alive == (cc_u16)-1)) // runner ending or full
    {
        return CC_FALSE;
    }

    run_node_t *node;
    node_flag_e flags = node_flag_none;

    if (cc_list_is_empty(&ctx->free, link))
    {
        node = (run_node_t *)CC_PORT_MALLOC(sizeof(*node));
        if (CC_UNLIKELY(node == CC_NULL))
        {
            return CC_FALSE;
        }
        flags = node_flag_dynamic;
    }
    else node = _list_pop(&ctx->free);

    _attach_node(runner, node, task, flags);
    ctx->alive++;
    return CC_TRUE;
}

#endif // CC_CFG_USE_MALLOC

//--------------------------------------------------------------------------------------------------------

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

static CC_NORETURN void _runner_bug(const char *what)
{
    CC_PORT_PANIC(what);
    __builtin_unreachable();
}

static cc_tr_e _resume_hook(cc_task_t *task, void *_, void *ctx);
static cc_tr_e _post_run_task(cc_task_t *runner, run_node_t *node, cc_tr_e ret);

// An external wake can enter a descendant without first detaching this runner
// from its owner. Take ownership back before the runner can end or be requeued.
static run_node_t *_detach_from_owner(cc_task_t *runner)
{
    run_node_t *node = (run_node_t *)runner->ext;
    if (node == CC_NULL)
    {
        return CC_NULL;
    }
    if (CC_UNLIKELY(node->task != runner || node->runner == CC_NULL))
    {
        _runner_bug("cc_runner: invalid owner node");
    }

    if (node->state == run_state_ready)
    {
        cc_list_del(node, link);
    }
    else if (node->state == run_state_wait)
    {
        if (CC_UNLIKELY(runner->fn != (void (*)(void))_resume_hook || node->original_fn == CC_NULL))
        {
            _runner_bug("cc_runner: invalid owner hook");
        }
        runner->fn = (void (*)(void))node->original_fn;
    }
    else
    {
        _runner_bug("cc_runner: invalid owner state");
    }

    runner->ext      = CC_NULL;
    node->original_fn = CC_NULL;
    node->state      = run_state_running;
    return node;
}

static cc_tr_e _owner_post(run_node_t *owner, cc_tr_e ret)
{
    return owner != CC_NULL ? _post_run_task(owner->runner, owner, ret) : ret;
}

static cc_tr_e _end_runner(cc_task_t *runner, run_node_t *owner)
{
    cc_task_t *parent = runner->next;
    if (owner != CC_NULL && parent != CC_NULL)
    {
        if (CC_UNLIKELY(parent->ext != CC_NULL || parent->fn == CC_NULL))
        {
            _runner_bug("cc_runner: invalid end continuation");
        }

        owner->task        = parent;
        owner->original_fn = (cc_tconv_func)parent->fn;
        owner->state       = run_state_wait;
        parent->fn         = (void (*)(void))_resume_hook;
        parent->ext        = owner;
        return cc_task_end(runner);
    }

    cc_tr_e ret = cc_task_end(runner);
    return _owner_post(owner, ret);
}

static cc_tr_e _post_run_task(cc_task_t *runner, run_node_t *node, cc_tr_e ret)
{
    runner_ctx_t *ctx  = _runner_ctx(runner);
    run_node_t *owner  = _detach_from_owner(runner);
    cc_task_t *current = cc_task_current();

    node->task = current; // track latest task on task chain
    CC_PORT_SET_CURRENT_TASK(runner);

    switch (ret)
    {
    case cc_tr_yield:
    case cc_tr_wait:
        if (CC_UNLIKELY(current == CC_NULL || current == runner || current->ext != CC_NULL))
        {
            _runner_bug("cc_runner: invalid continuation");
        }

        if (ret == cc_tr_wait)
        {
            node->original_fn = (cc_tconv_func)current->fn;
            node->state       = run_state_wait;
            current->fn       = (void (*)(void))_resume_hook;
            current->ext      = node;
        }
        else _ready_push(runner, node);

        return _owner_post(owner, cc_list_is_empty(&ctx->ready, link) ? cc_tr_wait : cc_tr_yield);

    case cc_tr_end:
        if (CC_UNLIKELY(current != CC_NULL || ctx->alive == 0))
        {
            _runner_bug("cc_runner: invalid end state");
        }

        ctx->alive--;
        _retire_node(node);

        if (ctx->alive == 0) // all end
        {
            return _end_runner(runner, owner);
        }
        else return _owner_post(owner, cc_list_is_empty(&ctx->ready, link) ? cc_tr_wait : cc_tr_yield);

    case cc_tr_error:
        if (CC_UNLIKELY(current == CC_NULL || current->ext != CC_NULL))
        {
            _runner_bug("cc_runner: invalid error continuation");
        }

        _ready_push(runner, node);
        return _owner_post(owner, cc_tr_error);

    case cc_tr_trans:
        _runner_bug("cc_runner: invalid continuation");

    default:
        _runner_bug("cc_runner: invalid task result");
    }
}

static cc_tr_e _resume_hook(cc_task_t *task, void *_, void *ctx_mem)
{
    CC_UNUSED(_, ctx_mem);
    run_node_t *node = (run_node_t *)task->ext;
    if (CC_UNLIKELY(node->task != task || node->state != run_state_wait))
    {
        _runner_bug("cc_runner: invalid resume hook");
    }

    cc_task_t *runner = node->runner;
    cc_tconv_func fn  = node->original_fn;

    task->fn  = (void (*)(void))fn;
    task->ext = CC_NULL;

    node->state = run_state_running;
    cc_tr_e ret = cc_task_call(task, task, task->ctx);
    return _post_run_task(runner, node, ret);
}

static cc_tr_e _runner_body(cc_task_t *runner, void *_, void *ctx_mem)
{
    CC_UNUSED(_);
    runner_ctx_t *ctx = (runner_ctx_t *)ctx_mem;
    if (CC_UNLIKELY(ctx->alive == 0))
    {
        _runner_bug("cc_runner: ended body resumed");
    }

    if (cc_list_is_empty(&ctx->ready, link))
    {
        CC_PORT_SET_CURRENT_TASK(runner);
        return cc_tr_wait;
    }

    run_node_t *node = _list_pop(&ctx->ready);
    cc_task_t *task  = node->task;
    if (CC_UNLIKELY(task->ext != node))
    {
        _runner_bug("cc_runner: invalid ready node");
    }

    task->ext   = CC_NULL;
    node->state = run_state_running;
    cc_tr_e ret = cc_task_call(task, task, task->ctx);
    return _post_run_task(runner, node, ret);
}
