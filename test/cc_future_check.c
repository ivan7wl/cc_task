#include "cc_task.h"

#if CC_CFG_FUTURE && CC_CFG_TASK_CONV

static int s_fail;

#define CHECK(c) do { if (!(c)) { s_fail++; } } while (0)

static cc_future_t s_future;
static int         s_future_evals;

static cc_future_t *counted_future(void)
{
    s_future_evals++;
    return &s_future;
}

typedef struct
{
    cc_future_t *future;
    cc_waiter_t  waiter;
    cc_uintptr   value;
    int          after;
    int          catches;
    int          finals;
    cc_bool      yield_after;
} waiter_ctx_t;

static cc_tr_e single_eval_body(cc_task_t *t, void *_, void *ctx)
{
    waiter_ctx_t *c = (waiter_ctx_t *)ctx;

    CC_BEGIN(t);
    CC_FUTURE_AWAIT(t, counted_future(), &c->waiter, c->value);
    c->after++;
    CC_CATCH(t):
    c->catches++;
    cc_future_unlink(&c->waiter);
    CC_FINALLY(t):
    c->finals++;
    CC_END(t, c->value);
}

static cc_tr_e waiter_body(cc_task_t *t, void *_, void *ctx)
{
    waiter_ctx_t *c = (waiter_ctx_t *)ctx;

    CC_BEGIN(t);
    CC_FUTURE_AWAIT(t, c->future, &c->waiter, c->value);
    c->after++;
    if (c->yield_after)
    {
        CC_YIELD(t);
    }
    CC_CATCH(t):
    c->catches++;
    cc_future_unlink(&c->waiter);
    CC_FINALLY(t):
    c->finals++;
    CC_END(t, c->value);
}

static cc_task_t *make_waiter(void *mem, cc_size size, cc_future_t *future)
{
    waiter_ctx_t init = { 0 };
    init.future = future;
    return cc_tconv_init(mem, size, waiter_body, &init, sizeof(init));
}

static void test_multi_waiter(void)
{
    static CC_ALIGN(16) cc_u8 am[CC_TASK_SIZE(sizeof(waiter_ctx_t))];
    static CC_ALIGN(16) cc_u8 bm[CC_TASK_SIZE(sizeof(waiter_ctx_t))];

    s_future = (cc_future_t){ 0 };
    cc_task_t *a = make_waiter(am, sizeof(am), &s_future);
    cc_task_t *b = make_waiter(bm, sizeof(bm), &s_future);
    CHECK(a && b);

    cc_task_t *cur = a;
    CHECK(cc_task_resume(&cur) == cc_tr_wait);
    cur = b;
    CHECK(cc_task_resume(&cur) == cc_tr_wait);
    CHECK(CC_CTX(a, waiter_ctx_t)->after == 0 && CC_CTX(b, waiter_ctx_t)->after == 0);

    CC_PORT_SET_TASK_RET(0x70);
    CHECK(cc_future_resolve(&s_future, 0x1234, cc_future_wake, CC_NULL) == CC_TRUE);
    CHECK(cc_task_current() == CC_NULL && cc_task_ret() == 0x70);
    CHECK(CC_CTX(a, waiter_ctx_t)->after == 1 && CC_CTX(b, waiter_ctx_t)->after == 1);
    CHECK(CC_CTX(a, waiter_ctx_t)->value == 0x1234 && CC_CTX(b, waiter_ctx_t)->value == 0x1234);
    CHECK(CC_CTX(a, waiter_ctx_t)->catches == 0 && CC_CTX(b, waiter_ctx_t)->catches == 0);
    CHECK(CC_CTX(a, waiter_ctx_t)->finals == 1 && CC_CTX(b, waiter_ctx_t)->finals == 1);
    CHECK(cc_task_ended(a) && cc_task_ended(b));
    CHECK(cc_future_ready(&s_future) && !cc_future_aborted(&s_future));
    CHECK(cc_future_value(&s_future) == 0x1234);

    CHECK(cc_future_resolve(&s_future, 0x55, cc_future_wake, CC_NULL) == CC_FALSE);
    CHECK(cc_future_value(&s_future) == 0x1234);
}

typedef struct
{
    int        count;
    cc_task_t *task[2];
    cc_tr_e    ret[2];
} callback_log_t;

static void record_callback(cc_task_t *task, void *arg)
{
    callback_log_t *log = (callback_log_t *)arg;
    CHECK(cc_task_current() == CC_NULL);
    CHECK(log->count < 2);
    if (log->count >= 2)
    {
        return;
    }
    log->task[log->count] = task;
    log->count++;
}

static void resume_callbacks(callback_log_t *log)
{
    for (int i = 0; i < log->count; ++i)
    {
        cc_task_t *task = log->task[i];
        log->ret[i] = cc_task_resume(&task);
    }
}

static void test_resolve_callback(void)
{
    static CC_ALIGN(16) cc_u8 am[CC_TASK_SIZE(sizeof(waiter_ctx_t))];
    static CC_ALIGN(16) cc_u8 bm[CC_TASK_SIZE(sizeof(waiter_ctx_t))];

    s_future = (cc_future_t){ 0 };
    cc_task_t *a = make_waiter(am, sizeof(am), &s_future);
    cc_task_t *b = make_waiter(bm, sizeof(bm), &s_future);
    CHECK(a && b);
    if (!a || !b)
    {
        return;
    }
    CC_CTX(a, waiter_ctx_t)->yield_after = CC_TRUE;

    cc_task_t *cur = a;
    CHECK(cc_task_resume(&cur) == cc_tr_wait);
    cur = b;
    CHECK(cc_task_resume(&cur) == cc_tr_wait);

    callback_log_t log = { 0 };
    CC_PORT_SET_TASK_RET(0x70);
    CHECK(cc_future_resolve(&s_future, 0x91, record_callback, &log) == CC_TRUE);
    CHECK(log.count == 2 && log.task[0] == a && log.task[1] == b);
    CHECK(cc_task_current() == CC_NULL && cc_task_ret() == 0x70);

    // The callback only receives ready tasks; it does not resume them.
    CHECK(CC_CTX(a, waiter_ctx_t)->after == 0 && CC_CTX(b, waiter_ctx_t)->after == 0);
    CHECK(CC_CTX(a, waiter_ctx_t)->value == 0 && CC_CTX(b, waiter_ctx_t)->value == 0);
    CHECK(CC_CTX(a, waiter_ctx_t)->waiter.value == 0x91);
    CHECK(CC_CTX(b, waiter_ctx_t)->waiter.value == 0x91);
    CHECK(CC_CTX(a, waiter_ctx_t)->waiter.task == CC_NULL);
    CHECK(CC_CTX(b, waiter_ctx_t)->waiter.task == CC_NULL);
    CHECK(CC_CTX(a, waiter_ctx_t)->finals == 0 && CC_CTX(b, waiter_ctx_t)->finals == 0);
    CHECK(!cc_task_ended(a) && !cc_task_ended(b));

    // Deferred waiters own their results, so the completed future can be reset now.
    CHECK(cc_future_reset(&s_future) == CC_TRUE);
    CHECK(!cc_future_ready(&s_future) && cc_future_value(&s_future) == 0);
    resume_callbacks(&log);
    CHECK(log.ret[0] == cc_tr_yield && log.ret[1] == cc_tr_end);
    CHECK(CC_CTX(a, waiter_ctx_t)->after == 1 && CC_CTX(b, waiter_ctx_t)->after == 1);
    CHECK(CC_CTX(a, waiter_ctx_t)->value == 0x91 && CC_CTX(b, waiter_ctx_t)->value == 0x91);
    CHECK(CC_CTX(a, waiter_ctx_t)->finals == 0 && CC_CTX(b, waiter_ctx_t)->finals == 1);
    CHECK(!cc_task_ended(a) && cc_task_ended(b));
    CHECK(cc_task_current() == CC_NULL);

    cur = a;
    CHECK(cc_task_resume(&cur) == cc_tr_end && cur == a);
    CHECK(CC_CTX(a, waiter_ctx_t)->finals == 1 && cc_task_ended(a));
    CHECK(log.count == 2 && cc_task_current() == CC_NULL);
}

static void test_abort_callback(void)
{
    static CC_ALIGN(16) cc_u8 am[CC_TASK_SIZE(sizeof(waiter_ctx_t))];
    static CC_ALIGN(16) cc_u8 bm[CC_TASK_SIZE(sizeof(waiter_ctx_t))];

    s_future = (cc_future_t){ 0 };
    cc_task_t *a = make_waiter(am, sizeof(am), &s_future);
    cc_task_t *b = make_waiter(bm, sizeof(bm), &s_future);
    CHECK(a && b);
    if (!a || !b)
    {
        return;
    }

    cc_task_t *cur = a;
    CHECK(cc_task_resume(&cur) == cc_tr_wait);
    cur = b;
    CHECK(cc_task_resume(&cur) == cc_tr_wait);

    callback_log_t log = { 0 };
    CC_PORT_SET_TASK_RET(0x71);
    CHECK(cc_future_abort(&s_future, record_callback, &log) == CC_TRUE);
    CHECK(log.count == 2 && log.task[0] == a && log.task[1] == b);
    CHECK(cc_task_current() == CC_NULL && cc_task_ret() == 0x71);

    // Abort is marked and delivered to the callback, but cleanup runs on explicit resume.
    CHECK(CC_CTX(a, waiter_ctx_t)->after == 0 && CC_CTX(b, waiter_ctx_t)->after == 0);
    CHECK(CC_CTX(a, waiter_ctx_t)->catches == 0 && CC_CTX(b, waiter_ctx_t)->catches == 0);
    CHECK(CC_CTX(a, waiter_ctx_t)->finals == 0 && CC_CTX(b, waiter_ctx_t)->finals == 0);
    CHECK(!cc_task_ended(a) && !cc_task_ended(b));
    CHECK(cc_task_aborted(a) && cc_task_aborted(b));
    CHECK(CC_CTX(a, waiter_ctx_t)->waiter.task == CC_NULL);
    CHECK(CC_CTX(b, waiter_ctx_t)->waiter.task == CC_NULL);

    resume_callbacks(&log);
    CHECK(log.ret[0] == cc_tr_end && log.ret[1] == cc_tr_end);
    CHECK(CC_CTX(a, waiter_ctx_t)->catches == 1 && CC_CTX(b, waiter_ctx_t)->catches == 1);
    CHECK(CC_CTX(a, waiter_ctx_t)->finals == 1 && CC_CTX(b, waiter_ctx_t)->finals == 1);
    CHECK(cc_task_ended(a) && cc_task_ended(b));
    CHECK(cc_task_aborted(a) && cc_task_aborted(b));
    CHECK(cc_future_aborted(&s_future) && cc_task_current() == CC_NULL);
}

#if CC_CFG_USE_MALLOC
static void test_auto_free_callback(void)
{
    s_future = (cc_future_t){ 0 };
    waiter_ctx_t init = { 0 };
    init.future = &s_future;

    cc_task_t *task = cc_tconv_new(waiter_body, &init, sizeof(init));
    CHECK(task != CC_NULL);
    if (!task)
    {
        return;
    }

    cc_task_t *cur = task;
    CHECK(cc_task_resume(&cur) == cc_tr_wait);

    callback_log_t log = { 0 };
    CHECK(cc_future_resolve(&s_future, 0x92, record_callback, &log) == CC_TRUE);
    CHECK(log.count == 1 && log.task[0] == task);
    CHECK(CC_CTX(task, waiter_ctx_t)->after == 0 && !cc_task_ended(task));
    CHECK(CC_CTX(task, waiter_ctx_t)->waiter.value == 0x92);
    CHECK(cc_task_current() == CC_NULL);

    resume_callbacks(&log);
    CHECK(log.ret[0] == cc_tr_end && cc_task_current() == CC_NULL);
    // the callback retained only its identity; explicit resume has now released the task.
}
#endif

static void test_link_explicit_task(void)
{
    static CC_ALIGN(16) cc_u8 mem[CC_TASK_SIZE(sizeof(waiter_ctx_t))];

    s_future = (cc_future_t){ 0 };
    cc_task_t *task = make_waiter(mem, sizeof(mem), &s_future);
    CHECK(task != CC_NULL);

    cc_waiter_t waiter = { 0 };
    CHECK(cc_task_current() != task);
    CHECK(cc_future_link(&s_future, task, &waiter) == CC_TRUE);
    CHECK(waiter.task == task);
    cc_future_unlink(&waiter);
    CHECK(waiter.task == CC_NULL);
}

static void test_ready_before_await(void)
{
    static CC_ALIGN(16) cc_u8 mem[CC_TASK_SIZE(sizeof(waiter_ctx_t))];

    s_future = (cc_future_t){ 0 };
    CHECK(cc_future_resolve(&s_future, 0x77, cc_future_wake, CC_NULL) == CC_TRUE);

    cc_task_t *t = make_waiter(mem, sizeof(mem), &s_future);
    CHECK(t != CC_NULL);
    cc_task_t *cur = t;
    CHECK(cc_task_resume(&cur) == cc_tr_end);
    CHECK(CC_CTX(t, waiter_ctx_t)->after == 1);
    CHECK(CC_CTX(t, waiter_ctx_t)->value == 0x77);
    CHECK(CC_CTX(t, waiter_ctx_t)->catches == 0 && CC_CTX(t, waiter_ctx_t)->finals == 1);
    CHECK(cc_task_ended(t));
}

static void test_future_presuspend_evaluation(void)
{
    static CC_ALIGN(16) cc_u8 mem[CC_TASK_SIZE(sizeof(waiter_ctx_t))];

    s_future = (cc_future_t){ 0 };
    CHECK(cc_future_resolve(&s_future, 0x66, cc_future_wake, CC_NULL) == CC_TRUE);
    cc_task_t *task = cc_tconv_init(mem, sizeof(mem), single_eval_body, CC_NULL, sizeof(waiter_ctx_t));
    CHECK(task != CC_NULL);

    s_future_evals = 0;
    cc_task_t *cur = task;
    CHECK(cc_task_resume(&cur) == cc_tr_end);
    CHECK(s_future_evals == 1);
    CHECK(CC_CTX(task, waiter_ctx_t)->value == 0x66);

    s_future = (cc_future_t){ 0 };
    task = cc_tconv_init(mem, sizeof(mem), single_eval_body, CC_NULL, sizeof(waiter_ctx_t));
    CHECK(task != CC_NULL);

    s_future_evals = 0;
    cur = task;
    CHECK(cc_task_resume(&cur) == cc_tr_wait);
    CHECK(s_future_evals == 1);
    CHECK(cc_future_resolve(&s_future, 0x67, cc_future_wake, CC_NULL) == CC_TRUE);
    CHECK(s_future_evals == 1);
    CHECK(CC_CTX(task, waiter_ctx_t)->value == 0x67);
    CHECK(cc_task_ended(task));
}

static void test_abort_before_await(void)
{
    static CC_ALIGN(16) cc_u8 mem[CC_TASK_SIZE(sizeof(waiter_ctx_t))];

    s_future = (cc_future_t){ 0 };
    CHECK(cc_future_abort(&s_future, cc_future_wake, CC_NULL) == CC_TRUE);

    cc_task_t *t = make_waiter(mem, sizeof(mem), &s_future);
    CHECK(t != CC_NULL);
    cc_task_t *cur = t;
    CHECK(cc_task_resume(&cur) == cc_tr_end);
    CHECK(CC_CTX(t, waiter_ctx_t)->after == 0);
    CHECK(CC_CTX(t, waiter_ctx_t)->catches == 1);
    CHECK(CC_CTX(t, waiter_ctx_t)->finals == 1);
    CHECK(cc_task_ended(t) && cc_task_aborted(t));
    CHECK(cc_future_aborted(&s_future) && cc_future_ready(&s_future));
}

static void test_abort_while_waiting(void)
{
    static CC_ALIGN(16) cc_u8 am[CC_TASK_SIZE(sizeof(waiter_ctx_t))];
    static CC_ALIGN(16) cc_u8 bm[CC_TASK_SIZE(sizeof(waiter_ctx_t))];

    s_future = (cc_future_t){ 0 };
    cc_task_t *a = make_waiter(am, sizeof(am), &s_future);
    cc_task_t *b = make_waiter(bm, sizeof(bm), &s_future);
    CHECK(a && b);

    cc_task_t *cur = a;
    CHECK(cc_task_resume(&cur) == cc_tr_wait);
    cur = b;
    CHECK(cc_task_resume(&cur) == cc_tr_wait);

    CHECK(cc_future_abort(&s_future, cc_future_wake, CC_NULL) == CC_TRUE);
    CHECK(CC_CTX(a, waiter_ctx_t)->after == 0 && CC_CTX(b, waiter_ctx_t)->after == 0);
    CHECK(CC_CTX(a, waiter_ctx_t)->catches == 1 && CC_CTX(b, waiter_ctx_t)->catches == 1);
    CHECK(CC_CTX(a, waiter_ctx_t)->finals == 1 && CC_CTX(b, waiter_ctx_t)->finals == 1);
    CHECK(cc_task_ended(a) && cc_task_ended(b));
    CHECK(cc_task_aborted(a) && cc_task_aborted(b));
    CHECK(cc_future_resolve(&s_future, 1, cc_future_wake, CC_NULL) == CC_FALSE);
}

static void test_spurious_wake(void)
{
    static CC_ALIGN(16) cc_u8 mem[CC_TASK_SIZE(sizeof(waiter_ctx_t))];

    s_future = (cc_future_t){ 0 };
    cc_task_t *t = make_waiter(mem, sizeof(mem), &s_future);
    CHECK(t != CC_NULL);
    cc_task_t *cur = t;
    CHECK(cc_task_resume(&cur) == cc_tr_wait && cur == t);

    // Resuming a still-linked waiter is only a spurious wake: park it again.
    cur = t;
    CHECK(cc_task_resume(&cur) == cc_tr_wait && cur == t);
    CHECK(CC_CTX(t, waiter_ctx_t)->after == 0 && CC_CTX(t, waiter_ctx_t)->finals == 0);
    CHECK(CC_CTX(t, waiter_ctx_t)->waiter.task == t && !cc_task_ended(t));

    CHECK(cc_future_resolve(&s_future, 0x68, cc_future_wake, CC_NULL) == CC_TRUE);
    CHECK(CC_CTX(t, waiter_ctx_t)->after == 1);
    CHECK(CC_CTX(t, waiter_ctx_t)->value == 0x68 && CC_CTX(t, waiter_ctx_t)->finals == 1);
    CHECK(cc_task_ended(t));
}

static void test_external_abort_cleanup(void)
{
    static CC_ALIGN(16) cc_u8 mem[CC_TASK_SIZE(sizeof(waiter_ctx_t))];

    s_future = (cc_future_t){ 0 };
    cc_task_t *t = make_waiter(mem, sizeof(mem), &s_future);
    CHECK(t != CC_NULL);
    cc_task_t *cur = t;
    CHECK(cc_task_resume(&cur) == cc_tr_wait);

    cc_task_abort(t);
    CHECK(cc_task_resume(&cur) == cc_tr_end);
    CHECK(CC_CTX(t, waiter_ctx_t)->catches == 1 && CC_CTX(t, waiter_ctx_t)->finals == 1);
    CHECK(CC_CTX(t, waiter_ctx_t)->after == 0);
    CHECK(CC_CTX(t, waiter_ctx_t)->waiter.task == CC_NULL);

    CHECK(cc_future_resolve(&s_future, 0x42, cc_future_wake, CC_NULL) == CC_TRUE);
    CHECK(cc_future_value(&s_future) == 0x42);
}

static void test_runner_waiters(void)
{
    static CC_ALIGN(16) cc_u8 am[CC_TASK_SIZE(sizeof(waiter_ctx_t))];
    static CC_ALIGN(16) cc_u8 bm[CC_TASK_SIZE(sizeof(waiter_ctx_t))];
    static CC_ALIGN(16) cc_u8 rm[512];

    s_future = (cc_future_t){ 0 };
    cc_task_t *a = make_waiter(am, sizeof(am), &s_future);
    cc_task_t *b = make_waiter(bm, sizeof(bm), &s_future);
    cc_task_t *runner = cc_runner_init_n(rm, sizeof(rm), 2, a, b);
    CHECK(a && b && runner);

    cc_task_t *cur = runner;
    CHECK(cc_task_resume(&cur) == cc_tr_yield && cur == runner);
    CHECK(cc_task_resume(&cur) == cc_tr_wait && cur == runner);

    CHECK(cc_future_resolve(&s_future, 0x66, cc_runner_wake, CC_NULL) == CC_TRUE);
    CHECK(CC_CTX(a, waiter_ctx_t)->after == 0 && CC_CTX(b, waiter_ctx_t)->after == 0);
    CHECK(CC_CTX(a, waiter_ctx_t)->value == 0 && CC_CTX(b, waiter_ctx_t)->value == 0);
    CHECK(!cc_task_ended(a) && !cc_task_ended(b) && !cc_task_ended(runner));

    CHECK(cc_task_schedule(&cur, 0) == cc_tr_end && cur == runner && !cc_task_current());
    CHECK(CC_CTX(a, waiter_ctx_t)->after == 1 && CC_CTX(b, waiter_ctx_t)->after == 1);
    CHECK(CC_CTX(a, waiter_ctx_t)->value == 0x66 && CC_CTX(b, waiter_ctx_t)->value == 0x66);
    CHECK(cc_task_ended(a) && cc_task_ended(b) && cc_task_ended(runner));
}

static void test_nested_runner_wake(void)
{
    static CC_ALIGN(16) cc_u8 am[CC_TASK_SIZE(sizeof(waiter_ctx_t))];
    static CC_ALIGN(16) cc_u8 inner_mem[512];
    static CC_ALIGN(16) cc_u8 outer_mem[512];

    s_future = (cc_future_t){ 0 };
    cc_task_t *a = make_waiter(am, sizeof(am), &s_future);
    cc_task_t *inner = cc_runner_init_n(inner_mem, sizeof(inner_mem), 1, a);
    cc_task_t *outer = cc_runner_init_n(outer_mem, sizeof(outer_mem), 1, inner);
    CHECK(a && inner && outer);

    cc_task_t *cur = outer;
    CHECK(cc_task_resume(&cur) == cc_tr_wait && cur == outer);
    CHECK(cc_future_resolve(&s_future, 0x77, cc_runner_wake, CC_NULL) == CC_TRUE);

    // Both the member and its waiting ancestor runner are ready, but neither ran synchronously.
    CHECK(CC_CTX(a, waiter_ctx_t)->after == 0 && !cc_task_ended(a));
    CHECK(!cc_task_ended(inner) && !cc_task_ended(outer) && !cc_task_current());
    CHECK(CC_CTX(a, waiter_ctx_t)->waiter.task == CC_NULL);
    CHECK(CC_CTX(a, waiter_ctx_t)->waiter.value == 0x77);

    cc_runner_wake(a, CC_NULL); // already ready: idempotent, without duplicate queue insertion
    CHECK(cc_task_schedule(&cur, 0) == cc_tr_end && cur == outer && !cc_task_current());
    CHECK(CC_CTX(a, waiter_ctx_t)->after == 1);
    CHECK(CC_CTX(a, waiter_ctx_t)->value == 0x77);
    CHECK(CC_CTX(a, waiter_ctx_t)->finals == 1);
    CHECK(cc_task_ended(a) && cc_task_ended(inner) && cc_task_ended(outer));
}

static void test_runner_abort_wake(void)
{
    static CC_ALIGN(16) cc_u8 am[CC_TASK_SIZE(sizeof(waiter_ctx_t))];
    static CC_ALIGN(16) cc_u8 rm[512];

    s_future = (cc_future_t){ 0 };
    cc_task_t *a = make_waiter(am, sizeof(am), &s_future);
    cc_task_t *runner = cc_runner_init_n(rm, sizeof(rm), 1, a);
    CHECK(a && runner);

    cc_task_t *cur = runner;
    CHECK(cc_task_resume(&cur) == cc_tr_wait && cur == runner);
    CHECK(cc_future_abort(&s_future, cc_runner_wake, CC_NULL) == CC_TRUE);

    CHECK(CC_CTX(a, waiter_ctx_t)->after == 0);
    CHECK(CC_CTX(a, waiter_ctx_t)->catches == 0 && CC_CTX(a, waiter_ctx_t)->finals == 0);
    CHECK(cc_task_aborted(a) == CC_TRUE && !cc_task_ended(a) && !cc_task_ended(runner));
    CHECK(CC_CTX(a, waiter_ctx_t)->waiter.task == CC_NULL);

    cc_runner_wake(a, CC_NULL); // abort delivery and ready wake are both idempotent here
    CHECK(cc_task_schedule(&cur, 0) == cc_tr_end && cur == runner && !cc_task_current());
    CHECK(CC_CTX(a, waiter_ctx_t)->catches == 1 && CC_CTX(a, waiter_ctx_t)->finals == 1);
    CHECK(cc_task_ended(a) && cc_task_aborted(a) && cc_task_ended(runner));
}

static cc_task_t *s_reentry_runner;
static cc_waiter_t s_reentry_waiter;
static cc_runner_any_t s_reentry_any;
static int s_reentry_parent_runs;
static int s_reentry_parent_during_resolve;
static int s_reentry_b_runs;
static int s_reentry_a_after_yield;
static int s_reentry_a_cleanup;

static cc_tr_e reentry_resolver(cc_task_t *t, void *_, void *ctx)
{
    CC_UNUSED(ctx);
    CC_BEGIN(t);
    CHECK(cc_future_resolve(&s_future, 1, cc_future_wake, CC_NULL) == CC_TRUE);
    s_reentry_parent_during_resolve = s_reentry_parent_runs;
    CC_YIELD(t);
    s_reentry_a_after_yield++;
    CC_CATCH(t):
    s_reentry_a_cleanup++;
    CC_END(t);
}

static cc_tr_e reentry_waiter(cc_task_t *t, void *_, void *ctx)
{
    CC_UNUSED(ctx);
    CC_BEGIN(t);
    CC_FUTURE_AWAIT(t, &s_future, &s_reentry_waiter);
    s_reentry_b_runs++;
    CC_END(t, 0xB);
}

static cc_tr_e reentry_parent(cc_task_t *t, void *_, void *ctx)
{
    CC_UNUSED(ctx);
    CC_BEGIN(t);
    CC_AWAIT(t, s_reentry_runner);
    s_reentry_parent_runs++;
    cc_task_abort(s_reentry_runner);
    CC_AWAIT(t, s_reentry_runner);
    CC_END(t);
}

static void test_sibling_resolve_no_reentry(void)
{
    static CC_ALIGN(16) cc_u8 am[CC_TASK_SIZE(0)];
    static CC_ALIGN(16) cc_u8 bm[CC_TASK_SIZE(0)];
    static CC_ALIGN(16) cc_u8 rm[512];
    static CC_ALIGN(16) cc_u8 pm[CC_TASK_SIZE(0)];

    s_future = (cc_future_t){ 0 };
    s_reentry_waiter = (cc_waiter_t){ 0 };
    s_reentry_any = (cc_runner_any_t){ 0 };
    s_reentry_parent_runs = 0;
    s_reentry_parent_during_resolve = 0;
    s_reentry_b_runs = 0;
    s_reentry_a_after_yield = 0;
    s_reentry_a_cleanup = 0;

    cc_task_t *a = cc_tconv_init(am, sizeof(am), reentry_resolver, CC_NULL, 0);
    cc_task_t *b = cc_tconv_init(bm, sizeof(bm), reentry_waiter, CC_NULL, 0);
    s_reentry_runner = cc_runner_init_n(rm, sizeof(rm), 2, b, a);
    cc_task_t *parent = cc_tconv_init(pm, sizeof(pm), reentry_parent, CC_NULL, 0);
    CHECK(a && b && s_reentry_runner && parent);
    if (!a || !b || !s_reentry_runner || !parent)
    {
        return;
    }
    cc_runner_set_join_any(s_reentry_runner, &s_reentry_any);

    cc_task_t *cur = parent;
    CHECK(cc_task_resume(&cur) == cc_tr_yield && cur == s_reentry_runner);
    CHECK(cc_task_resume(&cur) == cc_tr_yield && cur == s_reentry_runner);
    CHECK(s_reentry_parent_runs == 0 && s_reentry_b_runs == 0);

    CHECK(cc_task_resume(&cur) == cc_tr_end && cur && !cc_task_current());
    CHECK(s_reentry_parent_runs == 1);
    CHECK(s_reentry_parent_during_resolve == 0);
    CHECK(s_reentry_b_runs == 1);
    CHECK(s_reentry_a_after_yield == 0);
    CHECK(s_reentry_a_cleanup == 1);
}

static void test_reset_reuse(void)
{
    static CC_ALIGN(16) cc_u8 am[CC_TASK_SIZE(sizeof(waiter_ctx_t))];
    static CC_ALIGN(16) cc_u8 bm[CC_TASK_SIZE(sizeof(waiter_ctx_t))];

    s_future = (cc_future_t){ 0 };
    CHECK(cc_future_reset(&s_future) == CC_FALSE); // pending 不能 reset

    CHECK(cc_future_resolve(&s_future, 0x11, cc_future_wake, CC_NULL) == CC_TRUE);
    CHECK(cc_future_reset(&s_future) == CC_TRUE);
    CHECK(!cc_future_ready(&s_future) && !cc_future_aborted(&s_future));
    CHECK(cc_future_value(&s_future) == 0);
    CHECK(cc_future_reset(&s_future) == CC_FALSE); // 复位后是 pending

    cc_task_t *a = make_waiter(am, sizeof(am), &s_future);
    cc_task_t *b = make_waiter(bm, sizeof(bm), &s_future);
    CHECK(a && b);
    cc_task_t *cur = a;
    CHECK(cc_task_resume(&cur) == cc_tr_wait);
    cur = b;
    CHECK(cc_task_resume(&cur) == cc_tr_wait);
    CHECK(cc_future_reset(&s_future) == CC_FALSE); // 等待中不能 reset

    CHECK(cc_future_resolve(&s_future, 0x22, cc_future_wake, CC_NULL) == CC_TRUE);
    CHECK(CC_CTX(a, waiter_ctx_t)->value == 0x22 && CC_CTX(b, waiter_ctx_t)->value == 0x22);
    CHECK(CC_CTX(a, waiter_ctx_t)->catches == 0 && CC_CTX(a, waiter_ctx_t)->finals == 1);
    CHECK(cc_task_ended(a) && cc_task_ended(b));

    CHECK(cc_future_reset(&s_future) == CC_TRUE); // done 后复位
    CHECK(!cc_future_ready(&s_future) && !cc_future_aborted(&s_future) &&
          cc_future_value(&s_future) == 0);

    CHECK(cc_future_abort(&s_future, cc_future_wake, CC_NULL) == CC_TRUE);
    CHECK(cc_future_reset(&s_future) == CC_TRUE); // aborted 后复位
    CHECK(!cc_future_ready(&s_future) && !cc_future_aborted(&s_future) &&
          cc_future_value(&s_future) == 0);

    a = make_waiter(am, sizeof(am), &s_future);
    CHECK(a != CC_NULL);
    cur = a;
    CHECK(cc_task_resume(&cur) == cc_tr_wait);
    CHECK(cc_future_resolve(&s_future, 0x33, cc_future_wake, CC_NULL) == CC_TRUE);
    CHECK(CC_CTX(a, waiter_ctx_t)->value == 0x33);
    CHECK(cc_task_ended(a));
}


#if CC_CFG_TASK_STACKFUL

typedef struct
{
    cc_future_t *future;
    cc_uintptr   value;
    int          ok;
} ts_ctx_t;

static CC_ALIGN(16) cc_u8 s_child_mem[CC_TASK_SIZE(0)];
static int s_child_abort;

static cc_tr_e ts_child_ok(cc_task_t *t, void *_, void *ctx)
{
    CC_UNUSED(ctx);
    CC_BEGIN(t);
    CC_YIELD(t);
    CC_END(t, 0xAB);
}

static cc_tr_e ts_child_abort(cc_task_t *t, void *_, void *ctx)
{
    CC_UNUSED(ctx);
    CC_BEGIN(t);
    CC_THROW_ON(t, 1);
    CC_END(t, 0xBAD);
}

static cc_tr_e ts_parent_task(cc_task_t *t, void *_, void *ctx)
{
    ts_ctx_t *c = (ts_ctx_t *)ctx;
    cc_tconv_func fn = s_child_abort ? ts_child_abort : ts_child_ok;
    cc_task_t *child = cc_tconv_init(s_child_mem, sizeof(s_child_mem), fn, CC_NULL, 0);

    CC_UNUSED(t, _);
    c->ok = cc_tstack_await(child, &c->value);
    return cc_tr_end;
}

static cc_tr_e ts_parent_future(cc_task_t *t, void *_, void *ctx)
{
    ts_ctx_t *c = (ts_ctx_t *)ctx;

    CC_UNUSED(t, _);
    c->ok = cc_tstack_await(c->future, &c->value);
    return cc_tr_end;
}

static cc_task_t *make_ts_parent(void *mem, cc_size size, cc_tconv_func body, cc_future_t *future)
{
    ts_ctx_t init = { 0 };
    init.future = future;
    return cc_tstack_conv_init(mem, size, body, &init, sizeof(init));
}

static void test_tstack_await_task(void)
{
    static CC_ALIGN(16) cc_u8 mem[8192];

    s_child_abort = 0;
    cc_task_t *p = make_ts_parent(mem, sizeof(mem), ts_parent_task, CC_NULL);
    CHECK(p != CC_NULL);
    cc_task_t *cur = p;
    CHECK(cc_task_resume(&cur) == cc_tr_yield);
    CHECK(cc_task_resume(&cur) == cc_tr_end);
    CHECK(CC_CTX(p, ts_ctx_t)->ok == 1);
    CHECK(CC_CTX(p, ts_ctx_t)->value == 0xAB);
    CHECK(cc_task_ended(p));
}

static void test_tstack_await_task_abort(void)
{
    static CC_ALIGN(16) cc_u8 mem[8192];

    s_child_abort = 1;
    cc_task_t *p = make_ts_parent(mem, sizeof(mem), ts_parent_task, CC_NULL);
    CHECK(p != CC_NULL);
    cc_task_t *cur = p;
    CHECK(cc_task_resume(&cur) == cc_tr_end);
    CHECK(CC_CTX(p, ts_ctx_t)->ok == 0);
    CHECK(cc_task_ended(p));
    s_child_abort = 0;
}


static void test_tstack_future_ready(void)
{
    static CC_ALIGN(16) cc_u8 mem[8192];

    s_future = (cc_future_t){ 0 };
    CHECK(cc_future_resolve(&s_future, 0x88, cc_future_wake, CC_NULL) == CC_TRUE);
    cc_task_t *p = make_ts_parent(mem, sizeof(mem), ts_parent_future, &s_future);
    CHECK(p != CC_NULL);
    cc_task_t *cur = p;
    CHECK(cc_task_resume(&cur) == cc_tr_end);
    CHECK(CC_CTX(p, ts_ctx_t)->ok == 1);
    CHECK(CC_CTX(p, ts_ctx_t)->value == 0x88);
}

static void test_tstack_future_wait(void)
{
    static CC_ALIGN(16) cc_u8 mem[8192];

    s_future = (cc_future_t){ 0 };
    cc_task_t *p = make_ts_parent(mem, sizeof(mem), ts_parent_future, &s_future);
    CHECK(p != CC_NULL);
    cc_task_t *cur = p;
    CHECK(cc_task_resume(&cur) == cc_tr_wait);

    // A spurious wake keeps the task suspended until the future unlinks its waiter.
    cur = p;
    CHECK(cc_task_resume(&cur) == cc_tr_wait);
    CHECK(CC_CTX(p, ts_ctx_t)->ok == 0 && !cc_task_ended(p));

    callback_log_t log = { 0 };
    CHECK(cc_future_resolve(&s_future, 0x55, record_callback, &log) == CC_TRUE);
    CHECK(log.count == 1 && log.task[0] == p);
    CHECK(CC_CTX(p, ts_ctx_t)->ok == 0 && !cc_task_ended(p));
    CHECK(cc_future_reset(&s_future) == CC_TRUE); // the deferred waiter owns the result

    resume_callbacks(&log);
    CHECK(log.ret[0] == cc_tr_end);
    CHECK(CC_CTX(p, ts_ctx_t)->ok == 1);
    CHECK(CC_CTX(p, ts_ctx_t)->value == 0x55);
    CHECK(cc_task_ended(p));
}

static void test_tstack_future_abort(void)
{
    static CC_ALIGN(16) cc_u8 mem[8192];

    s_future = (cc_future_t){ 0 };
    cc_task_t *p = make_ts_parent(mem, sizeof(mem), ts_parent_future, &s_future);
    CHECK(p != CC_NULL);
    cc_task_t *cur = p;
    CHECK(cc_task_resume(&cur) == cc_tr_wait);

    CHECK(cc_future_abort(&s_future, cc_future_wake, CC_NULL) == CC_TRUE);
    CHECK(CC_CTX(p, ts_ctx_t)->ok == 0);
    CHECK(cc_task_ended(p) && cc_task_aborted(p));
}

static void test_tstack_external_abort(void)
{
    static CC_ALIGN(16) cc_u8 mem[8192];

    s_future = (cc_future_t){ 0 };
    cc_task_t *p = make_ts_parent(mem, sizeof(mem), ts_parent_future, &s_future);
    CHECK(p != CC_NULL);
    cc_task_t *cur = p;
    CHECK(cc_task_resume(&cur) == cc_tr_wait);

    cc_task_abort(p);
    CHECK(cc_task_resume(&cur) == cc_tr_end);
    CHECK(CC_CTX(p, ts_ctx_t)->ok == 0);
    CHECK(cc_future_resolve(&s_future, 0x11, cc_future_wake, CC_NULL) == CC_TRUE);
}

static void test_tstack_future_reset(void)
{
    static CC_ALIGN(16) cc_u8 mem[8192];

    s_future = (cc_future_t){ 0 };
    cc_task_t *p = make_ts_parent(mem, sizeof(mem), ts_parent_future, &s_future);
    CHECK(p != CC_NULL);
    cc_task_t *cur = p;
    CHECK(cc_task_resume(&cur) == cc_tr_wait);
    CHECK(cc_future_resolve(&s_future, 0x33, cc_future_wake, CC_NULL) == CC_TRUE);
    CHECK(CC_CTX(p, ts_ctx_t)->ok == 1 && CC_CTX(p, ts_ctx_t)->value == 0x33);
    CHECK(cc_task_ended(p));

    CHECK(cc_future_reset(&s_future) == CC_TRUE);
    p = make_ts_parent(mem, sizeof(mem), ts_parent_future, &s_future);
    CHECK(p != CC_NULL);
    cur = p;
    CHECK(cc_task_resume(&cur) == cc_tr_wait);
    CHECK(cc_future_resolve(&s_future, 0x44, cc_future_wake, CC_NULL) == CC_TRUE);
    CHECK(CC_CTX(p, ts_ctx_t)->ok == 1 && CC_CTX(p, ts_ctx_t)->value == 0x44);
    CHECK(cc_task_ended(p));
}

#endif // CC_CFG_TASK_STACKFUL

int main(void)
{
    test_multi_waiter();
    test_resolve_callback();
    test_abort_callback();
#if CC_CFG_USE_MALLOC
    test_auto_free_callback();
#endif
    test_link_explicit_task();
    test_ready_before_await();
    test_future_presuspend_evaluation();
    test_abort_before_await();
    test_abort_while_waiting();
    test_spurious_wake();
    test_external_abort_cleanup();
    test_runner_waiters();
    test_nested_runner_wake();
    test_runner_abort_wake();
    test_sibling_resolve_no_reentry();
    test_reset_reuse();
#if CC_CFG_TASK_STACKFUL
    test_tstack_await_task();
    test_tstack_await_task_abort();
    test_tstack_future_ready();
    test_tstack_future_wait();
    test_tstack_future_abort();
    test_tstack_external_abort();
    test_tstack_future_reset();
#endif

    return s_fail != 0;
}

#else

int main(void)
{
    return 0;
}

#endif

