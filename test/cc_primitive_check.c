#include "cc_primitive.h"
#include "cc_task.h"

// a conventional (no block literal) body driven by the shared primitives: the
// caller calls it exactly like a task body, the primitives do not care

static int s_steps;
static int s_value_evals;

static cc_uintptr body_end_value(cc_uintptr value)
{
    s_value_evals++;
    return value;
}

static cc_tr_e body(cc_task_t *t, void *_, void *ctx)
{
    cc_uintptr rc = 0x33;

    CC_BEGIN(t);

    s_steps++;
    CC_YIELD(t);

    s_steps++;
    if (!ctx)
    {
        rc = 0xBAD;
    }

    CC_END(t, body_end_value(rc));
}

static int s_catch_steps;
static int s_finally_steps;
static int s_throw;

static void init_task(cc_task_t *t, cc_tr_e (*fn)(cc_task_t *, void *, void *))
{
    t->lc    = 0;
    t->next  = CC_NULL;
    t->flags = cc_tf_retain;
    t->fn    = (void (*)(void))fn;
}

static cc_tr_e finally_body(cc_task_t *t, void *_, void *ctx)
{
    CC_UNUSED(ctx);
    CC_BEGIN(t);
    CC_THROW_ON(t, s_throw);
    CC_YIELD(t);
    CC_CATCH(t):
    s_catch_steps++;
    CC_FINALLY(t):
    s_finally_steps++;
    CC_END(t, 0x42);
}

static cc_tr_e finally_only_body(cc_task_t *t, void *_, void *ctx)
{
    CC_UNUSED(ctx);
    CC_BEGIN(t);
    CC_FINALLY(t):
    s_finally_steps++;
    CC_END(t, 0x43);
}

static cc_tr_e catch_only_body(cc_task_t *t, void *_, void *ctx)
{
    CC_UNUSED(ctx);
    CC_BEGIN(t);
    CC_EXIT(t, 0x44); // normal CATCH-only completion uses EXIT for its end value
    CC_CATCH(t):
    s_catch_steps++;
    CC_END(t, 0x45);
}

static int check_finally(void)
{
    static cc_task_t t;

    // normal CATCH + FINALLY: the catch body is skipped, finally runs once
    s_throw = 0;
    s_catch_steps = s_finally_steps = 0;
    init_task(&t, finally_body);
    if (cc_task_call(&t, &t, t.ctx) != cc_tr_yield || s_catch_steps != 0 || s_finally_steps != 0)
    {
        return 1;
    }
    if (cc_task_call(&t, &t, t.ctx) != cc_tr_end || s_catch_steps != 0 ||
        s_finally_steps != 1 || cc_task_ret() != 0x42)
    {
        return 1;
    }
    if (cc_task_call(&t, &t, t.ctx) != cc_tr_end || s_finally_steps != 1) // done must bypass default
    {
        return 1;
    }

    // self abort: CATCH runs before the shared cleanup and uses the abort end value
    s_throw = 1;
    s_catch_steps = s_finally_steps = 0;
    init_task(&t, finally_body);
    if (cc_task_call(&t, &t, t.ctx) != cc_tr_end || s_catch_steps != 1 ||
        s_finally_steps != 1 || cc_task_ret() != 0x42)
    {
        return 1;
    }

    // external abort before the first start enters CATCH and then FINALLY
    s_throw = 0;
    s_catch_steps = s_finally_steps = 0;
    init_task(&t, finally_body);
    cc_task_abort(&t);
    if (cc_task_call(&t, &t, t.ctx) != cc_tr_end || s_catch_steps != 1 ||
        s_finally_steps != 1 || cc_task_ret() != 0x42)
    {
        return 1;
    }

    // external abort after a suspension point follows the same CATCH -> FINALLY path
    s_throw = 0;
    s_catch_steps = s_finally_steps = 0;
    init_task(&t, finally_body);
    if (cc_task_call(&t, &t, t.ctx) != cc_tr_yield)
    {
        return 1;
    }
    cc_task_abort(&t);
    if (cc_task_call(&t, &t, t.ctx) != cc_tr_end || s_catch_steps != 1 ||
        s_finally_steps != 1 || cc_task_ret() != 0x42)
    {
        return 1;
    }

    // FINALLY without CATCH handles both normal completion and abort-before-start
    s_finally_steps = 0;
    init_task(&t, finally_only_body);
    if (cc_task_call(&t, &t, t.ctx) != cc_tr_end || s_finally_steps != 1 || cc_task_ret() != 0x43)
    {
        return 1;
    }
    if (cc_task_call(&t, &t, t.ctx) != cc_tr_end || s_finally_steps != 1)
    {
        return 1;
    }
    s_finally_steps = 0;
    init_task(&t, finally_only_body);
    cc_task_abort(&t);
    if (cc_task_call(&t, &t, t.ctx) != cc_tr_end || s_finally_steps != 1 || cc_task_ret() != 0x43)
    {
        return 1;
    }

    // CATCH-only normal completion remains compatible with the old immediate-exit behavior
    s_catch_steps = 0;
    init_task(&t, catch_only_body);
    if (cc_task_call(&t, &t, t.ctx) != cc_tr_end || s_catch_steps != 0 || cc_task_ret() != 0x44)
    {
        return 1;
    }
    s_catch_steps = 0;
    init_task(&t, catch_only_body);
    cc_task_abort(&t);
    if (cc_task_call(&t, &t, t.ctx) != cc_tr_end || s_catch_steps != 1 || cc_task_ret() != 0x45)
    {
        return 1;
    }

    return 0;
}

int main(void)
{
    static cc_task_t t;
    int              ctx = 1;

    t.lc    = 0;
    t.next  = CC_NULL;
    t.flags = cc_tf_retain;

    if (body(&t, CC_NULL, &ctx) != cc_tr_yield || s_steps != 1 || s_value_evals != 0)
    {
        return 1;
    }

    if (body(&t, CC_NULL, &ctx) != cc_tr_end || s_steps != 2 ||
        s_value_evals != 1 || cc_task_ret() != 0x33)
    {
        return 1;
    }

    if (cc_task_ended(&t) != CC_TRUE)
    {
        return 1;
    }

    CC_PORT_SET_TASK_RET(0x34);
    if (body(&t, CC_NULL, &ctx) != cc_tr_end || s_steps != 2 ||
        s_value_evals != 1 || cc_task_ret() != 0x34) // done: no body, value evaluation, or ret overwrite
    {
        return 1;
    }

    if (check_finally() != 0)
    {
        return 2;
    }

    return 0;
}
