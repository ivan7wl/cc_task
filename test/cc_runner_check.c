#include "cc_task.h"

#include <stdio.h>

#if CC_CFG_USE_MALLOC && CC_CFG_TASK_CONV

static int s_fail;
static int s_len;
static char s_trace[128];
static cc_task_t *g_child;

#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); s_fail++; } } while (0)

static void reset_trace(void)
{
    s_len = 0;
    s_trace[0] = '\0';
}

static void mark(char c)
{
    if (s_len < (int)sizeof(s_trace) - 1)
    {
        s_trace[s_len++] = c;
        s_trace[s_len] = '\0';
    }
}

static void expect_trace(const char *want)
{
    const char *got = s_trace;
    int i = 0;
    while (want[i] != '\0' && got[i] == want[i])
    {
        i++;
    }
    if (want[i] != got[i])
    {
        printf("FAIL trace: got '%s', want '%s'\n", got, want);
        s_fail++;
    }
}

static cc_tr_e yield_a(cc_task_t *t, void *_, void *ctx)
{
    CC_UNUSED(ctx);
    CC_BEGIN(t);
    mark('a');
    CC_YIELD(t);
    mark('A');
    CC_END(t, 0xA1);
}

static cc_tr_e yield_b(cc_task_t *t, void *_, void *ctx)
{
    CC_UNUSED(ctx);
    CC_BEGIN(t);
    mark('b');
    CC_YIELD(t);
    mark('B');
    CC_END(t, 0xB1);
}

static void test_ready_fifo(void)
{
    reset_trace();
    cc_task_t *a = cc_tconv_new(yield_a, CC_NULL, 0);
    cc_task_t *b = cc_tconv_new(yield_b, CC_NULL, 0);
    cc_task_t *runner = cc_runner_new(a, b);
    CHECK(a && b && runner);
    CHECK(a->ext && b->ext); // READY tasks link back to their nodes

    cc_task_t *cur = runner;
    CHECK(cc_task_resume(&cur) == cc_tr_yield && cur == runner);
    CHECK(cc_task_resume(&cur) == cc_tr_yield && cur == runner);
    expect_trace("ab");
    CHECK(cc_task_resume(&cur) == cc_tr_yield && cur == runner);
    CHECK(cc_task_resume(&cur) == cc_tr_end && cur && !cc_task_current());
    expect_trace("abAB");
}

static void test_empty_and_capacity(void)
{
    reset_trace();
    cc_task_t *empty = cc_runner_new();
    CHECK(empty != CC_NULL);
    cc_task_t *cur = empty;
    CHECK(cc_task_resume(&cur) == cc_tr_end && cur && !cc_task_current());

    // An empty malloc-backed runner accepts dynamically allocated nodes.
    cc_task_t *a = cc_tconv_new(yield_a, CC_NULL, 0);
    cc_task_t *b = cc_tconv_new(yield_b, CC_NULL, 0);
    empty = cc_runner_new();
    CHECK(empty && a && b);
    CHECK(cc_runner_add(empty, a) == CC_TRUE);
    CHECK(cc_runner_add(empty, b) == CC_TRUE);

    cur = empty;
    CHECK(cc_task_resume(&cur) == cc_tr_yield && cur == empty);
    CHECK(cc_task_resume(&cur) == cc_tr_yield && cur == empty);
    CHECK(cc_task_resume(&cur) == cc_tr_yield && cur == empty);
    CHECK(cc_task_resume(&cur) == cc_tr_end && cur && !cc_task_current());
    expect_trace("abAB");

    static CC_ALIGN(16) cc_u8 mem[512];
    reset_trace();
    a = cc_tconv_new(yield_a, CC_NULL, 0);
    b = cc_tconv_new(yield_a, CC_NULL, 0);
    cc_task_t *c = cc_tconv_new(yield_a, CC_NULL, 0);
    cc_task_t *d = cc_tconv_new(yield_a, CC_NULL, 0);
    cc_task_t *runner = cc_runner_init_n(mem, cc_runner_size(3), 1, a);
    CHECK(a && b && c && d && runner);

    // The supplied storage has three inline slots; a retained runner never allocates more.
    CHECK(cc_runner_add(runner, b) == CC_TRUE);
    CHECK(cc_runner_add(runner, c) == CC_TRUE);
    CHECK(cc_runner_add(runner, d) == CC_FALSE);
    CHECK(!d->ext);

    cur = runner;
    CHECK(cc_task_resume(&cur) == cc_tr_yield && cur == runner);
    CHECK(cc_task_resume(&cur) == cc_tr_yield && cur == runner);
    CHECK(cc_task_resume(&cur) == cc_tr_yield && cur == runner);
    CHECK(cc_task_resume(&cur) == cc_tr_yield && cur == runner);
    CHECK(cc_task_resume(&cur) == cc_tr_yield && cur == runner);
    CHECK(cc_task_resume(&cur) == cc_tr_end && cur && !cc_task_current());
    expect_trace("aaaAAA");
    CHECK(cc_task_ended(runner) == CC_TRUE);
    cc_task_free(d);
}

static void test_ready_direct_resume(void)
{
    static CC_ALIGN(16) cc_u8 task_mem[CC_TASK_SIZE(0)];
    static CC_ALIGN(16) cc_u8 runner_mem[256];

    reset_trace();
    cc_task_t *a = cc_tconv_init(task_mem, sizeof(task_mem), yield_a, CC_NULL, 0);
    cc_task_t *runner = cc_runner_init_n(runner_mem, cc_runner_size(1), 1, a);
    CHECK(a && runner);

    cc_task_t *cur = a;
    CHECK(cc_task_resume(&cur) == cc_tr_yield && cur == runner);
    CHECK(a->ext); // requeued as READY
    expect_trace("a");

    cur = a;
    CHECK(cc_task_resume(&cur) == cc_tr_end && cur && !cc_task_current());
    expect_trace("aA");
    CHECK(cc_task_ended(a) == CC_TRUE && cc_task_ended(runner) == CC_TRUE);
    CHECK(!a->ext && !runner->ext);
}

static cc_tr_e wait_a(cc_task_t *t, void *_, void *ctx)
{
    CC_UNUSED(ctx);
    CC_BEGIN(t);
    mark('a');
    CC_WAIT(t);
    mark('b');
    CC_YIELD(t);
    mark('c');
    CC_END(t, 0xA2);
}

static cc_tr_e wait_b(cc_task_t *t, void *_, void *ctx)
{
    CC_UNUSED(ctx);
    CC_BEGIN(t);
    mark('x');
    CC_WAIT(t);
    mark('y');
    CC_END(t, 0xB2);
}

static void test_wait_wake(void)
{
    reset_trace();
    cc_task_t *a = cc_tconv_new(wait_a, CC_NULL, 0);
    cc_task_t *b = cc_tconv_new(wait_b, CC_NULL, 0);
    cc_task_t *runner = cc_runner_new(a, b);
    CHECK(runner);

    cc_task_t *cur = runner;
    CHECK(cc_task_resume(&cur) == cc_tr_yield && cur == runner);
    CHECK(a->ext);
    CHECK(cc_task_resume(&cur) == cc_tr_wait && cur == runner);
    CHECK(b->ext);
    expect_trace("ax");
    CHECK(cc_task_resume(&cur) == cc_tr_wait && cur == runner);
    expect_trace("ax");

    cur = a;
    CHECK(cc_task_resume(&cur) == cc_tr_yield && cur == runner);
    CHECK(a->ext); // requeued as READY
    expect_trace("axb");
    CHECK(cc_task_resume(&cur) == cc_tr_wait && cur == runner);
    expect_trace("axbc");

    cur = b;
    CHECK(cc_task_resume(&cur) == cc_tr_end && cur && !cc_task_current());
    expect_trace("axbcy");
}

static cc_tr_e await_child(cc_task_t *t, void *_, void *ctx)
{
    CC_UNUSED(ctx);
    CC_BEGIN(t);
    mark('x');
    CC_YIELD(t);
    mark('y');
    CC_WAIT(t);
    mark('z');
    CC_END(t, 0xC3);
}

static cc_tr_e await_parent(cc_task_t *t, void *_, void *ctx)
{
    CC_UNUSED(ctx);
    CC_BEGIN(t);
    mark('a');
    CC_AWAIT(t, g_child);
    mark('b');
    CC_YIELD(t);
    mark('c');
    CC_END(t, 0xA3);
}

static void test_await_migration(void)
{
    reset_trace();
    g_child = cc_tconv_new(await_child, CC_NULL, 0);
    cc_task_t *a = cc_tconv_new(await_parent, CC_NULL, 0);
    cc_task_t *runner = cc_runner_new(a);
    CHECK(g_child && a && runner);

    cc_task_t *cur = runner;
    CHECK(cc_task_resume(&cur) == cc_tr_yield && cur == runner);
    expect_trace("ax");
    CHECK(cc_task_resume(&cur) == cc_tr_wait && cur == runner);
    CHECK(g_child->ext);
    expect_trace("axy");

    cur = g_child;
    CHECK(cc_task_resume(&cur) == cc_tr_yield && cur == runner);
    expect_trace("axyzb");
    CHECK(cc_task_resume(&cur) == cc_tr_end && cur && !cc_task_current());
    expect_trace("axyzbc");
}

static cc_task_t *g_inner;
static cc_task_t *g_target;
static cc_task_t *g_runner;
static cc_task_t *g_added;

static cc_tr_e nested_a(cc_task_t *t, void *_, void *ctx)
{
    CC_UNUSED(ctx);
    CC_BEGIN(t);
    mark('a');
    g_inner = cc_runner_new(
        cc_tconv_new(yield_a, CC_NULL, 0),
        cc_tconv_new(yield_b, CC_NULL, 0));
    CHECK(g_inner);
    CC_AWAIT(t, g_inner);
    mark('N');
    CC_END(t, 0xA4);
}

static void test_nested_runner(void)
{
    reset_trace();
    // Inner children use traces a/A/b/B; the outer A contributes a/N.
    cc_task_t *a = cc_tconv_new(nested_a, CC_NULL, 0);
    cc_task_t *runner = cc_runner_new(a);
    CHECK(runner);

    cc_task_t *cur = runner;
    CHECK(cc_task_resume(&cur) == cc_tr_yield && cur == runner);
    CHECK(cc_task_resume(&cur) == cc_tr_yield && cur == runner);
    CHECK(cc_task_resume(&cur) == cc_tr_yield && cur == runner);
    expect_trace("aabA");
    CHECK(cc_task_resume(&cur) == cc_tr_end && cur && !cc_task_current());
    expect_trace("aabABN");
}

static cc_tr_e nested_wait_parent(cc_task_t *t, void *_, void *ctx)
{
    CC_UNUSED(ctx);
    CC_BEGIN(t);
    mark('p');
    g_child = cc_tconv_new(wait_b, CC_NULL, 0);
    g_inner = cc_runner_new(g_child);
    CC_AWAIT(t, g_inner);
    mark('q');
    CC_YIELD(t);
    mark('r');
    CC_END(t, 0xD4);
}

static void test_nested_wait_end(void)
{
    reset_trace();
    cc_task_t *outer = cc_runner_new(cc_tconv_new(nested_wait_parent, CC_NULL, 0));
    CHECK(outer);

    cc_task_t *cur = outer;
    CHECK(cc_task_resume(&cur) == cc_tr_wait && cur == outer);
    expect_trace("px");

    cur = g_child;
    CHECK(cc_task_resume(&cur) == cc_tr_yield && cur == outer);
    expect_trace("pxyq");
    CHECK(cc_task_resume(&cur) == cc_tr_end && cur && !cc_task_current());
    expect_trace("pxyqr");
}

static void test_nested_direct_child_wait_end(void)
{
    reset_trace();
    g_child = cc_tconv_new(wait_b, CC_NULL, 0);
    cc_task_t *inner = cc_runner_new(g_child);
    cc_task_t *outer = cc_runner_new(inner);
    CHECK(g_child && inner && outer);

    cc_task_t *cur = outer;
    CHECK(cc_task_resume(&cur) == cc_tr_wait && cur == outer);
    cur = g_child;
    CHECK(cc_task_resume(&cur) == cc_tr_end && cur && !cc_task_current());
    expect_trace("xy");
}

static cc_tr_e nested_yield_child(cc_task_t *t, void *_, void *ctx)
{
    CC_UNUSED(ctx);
    CC_BEGIN(t);
    mark('x');
    CC_WAIT(t);
    mark('y');
    CC_YIELD(t);
    mark('z');
    CC_END(t, 0xD5);
}

static cc_tr_e nested_yield_peer(cc_task_t *t, void *_, void *ctx)
{
    CC_UNUSED(ctx);
    CC_BEGIN(t);
    mark('d');
    CC_YIELD(t);
    mark('D');
    CC_END(t, 0xD6);
}

static cc_tr_e nested_yield_parent(cc_task_t *t, void *_, void *ctx)
{
    CC_UNUSED(ctx);
    CC_BEGIN(t);
    g_child = cc_tconv_new(nested_yield_child, CC_NULL, 0);
    g_inner = cc_runner_new(g_child, cc_tconv_new(nested_yield_peer, CC_NULL, 0));
    CC_AWAIT(t, g_inner);
    mark('q');
    CC_END(t, 0xD7);
}

static void test_nested_wait_yield_current(void)
{
    reset_trace();
    cc_task_t *outer = cc_runner_new(cc_tconv_new(nested_yield_parent, CC_NULL, 0));
    CHECK(outer);

    cc_task_t *cur = outer;
    CHECK(cc_task_resume(&cur) == cc_tr_yield && cur == outer);
    cur = g_child;
    CHECK(cc_task_resume(&cur) == cc_tr_yield && cur == outer);
    expect_trace("xy");
    CHECK(cur != g_inner); // inner remains owned by outer, not a detached current
    cc_tr_e ret;
    do
    {
        ret = cc_task_resume(&cur);
    }
    while (ret != cc_tr_end);
    CHECK(cur && !cc_task_current());
    expect_trace("xydzDq");
}

static void test_nested_ready_direct_resume(void)
{
    reset_trace();
    cc_task_t *inner = cc_runner_new(cc_tconv_new(yield_a, CC_NULL, 0),
                                     cc_tconv_new(yield_b, CC_NULL, 0));
    cc_task_t *outer = cc_runner_new(inner);
    CHECK(inner && outer);

    cc_task_t *cur = outer;
    CHECK(cc_task_resume(&cur) == cc_tr_yield && cur == outer);
    CHECK(inner->ext);
    expect_trace("a");

    cur = inner; // bypass outer body while inner is still on outer READY
    CHECK(cc_task_resume(&cur) == cc_tr_yield && cur == outer);
    CHECK(inner->ext);
    expect_trace("ab");

    cc_tr_e ret = cc_tr_yield;
    for (int i = 0; i < 4 && ret != cc_tr_end; ++i)
    {
        ret = cc_task_resume(&cur);
    }
    CHECK(ret == cc_tr_end && cur && !cc_task_current());
    expect_trace("abAB");
}

static void test_nested_ready_direct_end(void)
{
    reset_trace();
    cc_task_t *inner = cc_runner_new(cc_tconv_new(yield_a, CC_NULL, 0));
    cc_task_t *outer = cc_runner_new(inner);
    CHECK(inner && outer);

    cc_task_t *cur = outer;
    CHECK(cc_task_resume(&cur) == cc_tr_yield && cur == outer);
    CHECK(inner->ext);
    expect_trace("a");

    // No await next: inner post_up ends itself, then bubbles end to outer.
    cur = inner;
    CHECK(cc_task_resume(&cur) == cc_tr_end && cur && !cc_task_current());
    expect_trace("aA");
}

static cc_tr_e nested_ready_next(cc_task_t *t, void *_, void *ctx)
{
    CC_UNUSED(ctx);
    CC_BEGIN(t);
    g_inner = cc_runner_new(cc_tconv_new(yield_a, CC_NULL, 0));
    CHECK(g_inner);
    CC_AWAIT(t, g_inner);
    mark('n');
    CC_END(t);
}

static void test_nested_ready_direct_end_next(void)
{
    reset_trace();
    cc_task_t *outer = cc_runner_new(cc_tconv_new(nested_ready_next, CC_NULL, 0));
    CHECK(outer);

    cc_task_t *cur = outer;
    CHECK(cc_task_resume(&cur) == cc_tr_yield && cur == outer);
    CHECK(g_inner && g_inner->ext);
    expect_trace("a");

    // With await next: next's hook takes over the upward post.
    cur = g_inner;
    CHECK(cc_task_resume(&cur) == cc_tr_end && cur && !cc_task_current());
    expect_trace("aAn");
}

static cc_tr_e trans_source(cc_task_t *t, void *_, void *ctx)
{
    CC_UNUSED(ctx);
    CC_BEGIN(t);
    mark('a');
    CC_TRANS(t, g_target);
    mark('T');
    CC_END(t, 0xA5);
}

static cc_tr_e trans_target(cc_task_t *t, void *_, void *ctx)
{
    CC_UNUSED(ctx);
    CC_BEGIN(t);
    mark('x');
    CC_WAIT(t);
    mark('y');
    CC_YIELD(t);
    mark('z');
    CC_END(t, 0xD5);
}

static void test_trans_detaches_source(void)
{
    reset_trace();
    g_target = cc_tconv_new(trans_target, CC_NULL, 0);
    cc_task_t *a = cc_tconv_new(trans_source, CC_NULL, 0);
    cc_task_t *runner = cc_runner_new(a);
    CHECK(runner);

    cc_task_t *cur = runner;
    CHECK(cc_task_resume(&cur) == cc_tr_wait && cur == runner);
    expect_trace("ax");
    cur = g_target;
    CHECK(cc_task_resume(&cur) == cc_tr_yield && cur == runner);
    CHECK(cc_task_resume(&cur) == cc_tr_end && cur && !cc_task_current());
    expect_trace("axyz");

    // The detached source retains its original fn/ext and remains independently
    // resumable, exactly as with ordinary cc_task_resume current-chain transfer.
    CHECK(!a->ext);
    cur = a;
    CHECK(cc_task_resume(&cur) == cc_tr_end && cur && !cc_task_current());
    expect_trace("axyzT");
}

static cc_tr_e end_b(cc_task_t *t, void *_, void *ctx)
{
    CC_UNUSED(ctx);
    CC_BEGIN(t);
    mark('x');
    CC_END(t, 0xB6);
}

static cc_tr_e end_added(cc_task_t *t, void *_, void *ctx)
{
    CC_UNUSED(ctx);
    CC_BEGIN(t);
    mark('m');
    CC_END(t, 0xD6);
}

static cc_tr_e add_parent(cc_task_t *t, void *_, void *ctx)
{
    CC_UNUSED(ctx);
    CC_BEGIN(t);
    mark('a');
    CC_YIELD(t);
#if CC_CFG_RUNTIME_CHK
    CHECK(cc_runner_add(g_runner, t) == CC_FALSE); // RUNNING/current self
#endif
    CHECK(cc_runner_add(g_runner, g_added) == CC_TRUE);
    mark('b');
    CC_YIELD(t);
    mark('c');
    CC_END(t, 0xA6);
}

static void test_add_reuses_inline_node(void)
{
    reset_trace();
    g_added = cc_tconv_new(end_added, CC_NULL, 0);
    cc_task_t *a = cc_tconv_new(add_parent, CC_NULL, 0);
    cc_task_t *b = cc_tconv_new(end_b, CC_NULL, 0);
    g_runner = cc_runner_new(a, b);
    CHECK(g_runner && g_added);
#if CC_CFG_RUNTIME_CHK
    CHECK(cc_runner_add(g_runner, b) == CC_FALSE); // already READY
#endif

    cc_task_t *cur = g_runner;
    CHECK(cc_task_resume(&cur) == cc_tr_yield);
    CHECK(cc_task_resume(&cur) == cc_tr_yield); // B end leaves one inline FREE node
    CHECK(cc_task_resume(&cur) == cc_tr_yield); // A adds C and yields
    CHECK(cc_task_resume(&cur) == cc_tr_yield); // C end
    CHECK(cc_task_resume(&cur) == cc_tr_end && cur && !cc_task_current());
    expect_trace("axbmc");
}

static void test_nested_add_wakes_wait(void)
{
    reset_trace();
    cc_task_t *waiting = cc_tconv_new(wait_b, CC_NULL, 0);
    cc_task_t *added   = cc_tconv_new(end_added, CC_NULL, 0);
    cc_task_t *inner   = cc_runner_new(waiting);
    cc_task_t *outer   = cc_runner_new(inner);
    CHECK(waiting && added && inner && outer);

    cc_task_t *cur = outer;
    CHECK(cc_task_resume(&cur) == cc_tr_wait && cur == outer);
    expect_trace("x");

#if CC_CFG_RUNTIME_CHK
    CHECK(cc_runner_add(inner, inner) == CC_FALSE);
    CHECK(cc_task_resume(&cur) == cc_tr_wait && cur == outer);
    expect_trace("x"); // a failed add must not wake the parked inner runner
#endif

    CHECK(cc_runner_add(inner, added) == CC_TRUE);
    expect_trace("x"); // adding only changes queue state; it does not run the task
    CHECK(cc_task_resume(&cur) == cc_tr_wait && cur == outer);
    expect_trace("xm"); // the added task ran; the original waiter is still pending

    cur = waiting; // finish the remaining waiter and release the whole runner tree
    CHECK(cc_task_resume(&cur) == cc_tr_end && cur && !cc_task_current());
    expect_trace("xmy");
}

static void test_nested_add_wakes_ancestors(void)
{
    reset_trace();
    cc_task_t *waiting = cc_tconv_new(wait_b, CC_NULL, 0);
    cc_task_t *added   = cc_tconv_new(end_added, CC_NULL, 0);
    cc_task_t *inner   = cc_runner_new(waiting);
    cc_task_t *middle  = cc_runner_new(inner);
    cc_task_t *outer   = cc_runner_new(middle);
    CHECK(waiting && added && inner && middle && outer);

    cc_task_t *cur = outer;
    CHECK(cc_task_resume(&cur) == cc_tr_wait && cur == outer);
    expect_trace("x");

    CHECK(cc_runner_add(inner, added) == CC_TRUE);
    CHECK(cc_task_resume(&cur) == cc_tr_wait && cur == outer);
    expect_trace("xm"); // one add promotes both inner and middle through outer

    cur = waiting;
    CHECK(cc_task_resume(&cur) == cc_tr_end && cur && !cc_task_current());
    expect_trace("xmy");
}

static cc_task_t *g_source;

static cc_tr_e self_a(cc_task_t *t, void *_, void *ctx)
{
    CC_UNUSED(ctx);
    CC_BEGIN(t);
    mark('a');
    g_target = cc_tconv_new(end_b, CC_NULL, 0);
    g_runner = cc_runner_new(t, g_target);
    CHECK(g_runner);
    CC_TRANS(t, g_runner);
    mark('b');
    CC_YIELD(t);
    mark('c');
    CC_END(t, 0xA7);
}

static cc_tr_e self_parent(cc_task_t *t, void *_, void *ctx)
{
    CC_UNUSED(ctx);
    CC_BEGIN(t);
    CC_AWAIT(t, g_source);
    mark('p');
    CC_END(t, 0x97);
}

static void test_self_inclusive_runner(void)
{
    reset_trace();
    g_source = cc_tconv_new(self_a, CC_NULL, 0);
    cc_task_t *parent = cc_tconv_new(self_parent, CC_NULL, 0);
    CHECK(g_source && parent);

    cc_task_t *cur = parent;
    CHECK(cc_task_resume(&cur) == cc_tr_yield && cur == g_runner);
    expect_trace("ab");
    CHECK(cc_task_resume(&cur) == cc_tr_yield && cur == g_runner);
    expect_trace("abx");
    CHECK(cc_task_resume(&cur) == cc_tr_end && cur && !cc_task_current());
    expect_trace("abxcp");
    CHECK(cc_task_ret() == 0x97);
}

static void test_init_and_invalid_creation(void)
{
#if CC_CFG_RUNTIME_CHK
    CHECK(cc_runner_size(0) > 0);
    CHECK(cc_runner_size(-1) == 0);
#endif
    CHECK(cc_runner_size(1) > 0);

    static CC_ALIGN(16) cc_u8 mem[4096];
    cc_size size = cc_runner_size(2);
    CHECK(size != 0 && size <= sizeof(mem));
    cc_task_t *a = cc_tconv_new(yield_a, CC_NULL, 0);
    cc_task_t *b = cc_tconv_new(yield_b, CC_NULL, 0);
    cc_task_t *runner = cc_runner_init_n(mem, size, 2, a, b);
    CHECK(runner == (cc_task_t *)mem);
    CHECK(runner && (runner->flags & cc_tf_retain));

    cc_task_t *cur = runner;
    CHECK(cc_task_resume(&cur) == cc_tr_yield);
    CHECK(cc_task_resume(&cur) == cc_tr_yield);
    CHECK(cc_task_resume(&cur) == cc_tr_yield);
    CHECK(cc_task_resume(&cur) == cc_tr_end && cur && !cc_task_current());
    CHECK(cc_task_ended(runner) == CC_TRUE);
    CHECK(!runner->ext);
    cc_runner_cancel(runner); // ended runner: no-op, including no new abort flag
    CHECK(cc_task_aborted(runner) == CC_FALSE);

    cc_task_t *c = cc_tconv_new(yield_a, CC_NULL, 0);
    cc_task_t *d = cc_tconv_new(yield_b, CC_NULL, 0);
#if CC_CFG_RUNTIME_CHK
    void (*cfn)(void) = c->fn;
    CHECK(!cc_runner_init_n(mem, size - 1, 2, c, d));
    CHECK(c->fn == cfn && !c->ext && !c->next);
#endif
    cc_task_t *managed = cc_runner_new(c);
    CHECK(managed);
#if CC_CFG_RUNTIME_CHK
    void (*managed_fn)(void) = c->fn;
    CHECK(!cc_runner_new(c, d)); // already managed by another runner
    CHECK(c->fn == managed_fn && c->ext && !c->next);
#endif
    cur = managed;
    CHECK(cc_task_resume(&cur) == cc_tr_yield && cur == managed);
    CHECK(cc_task_resume(&cur) == cc_tr_end && cur && !cc_task_current());
    cc_task_free(d);
}

static cc_tr_e abort_yield_body(cc_task_t *t, void *_, void *ctx)
{
    CC_UNUSED(ctx);
    CC_BEGIN(t);
    mark('a');
    CC_YIELD(t);
    mark('!'); // normal continuation must be skipped
    CC_CATCH(t):
    mark('A');
    CC_END(t);
}

static cc_tr_e abort_wait_body(cc_task_t *t, void *_, void *ctx)
{
    CC_UNUSED(ctx);
    CC_BEGIN(t);
    mark('w');
    CC_WAIT(t);
    mark('!'); // normal continuation must be skipped
    CC_CATCH(t):
    mark('W');
    CC_END(t);
}

static void test_abort_ready_wait(void)
{
    reset_trace();
    cc_task_t *ready = cc_tconv_new(abort_yield_body, CC_NULL, 0);
    cc_task_t *wait  = cc_tconv_new(abort_wait_body, CC_NULL, 0);
    cc_task_t *runner = cc_runner_new(ready);
    CHECK(ready && wait && runner);
    CHECK(cc_runner_add(runner, wait) == CC_TRUE); // WAIT cleanup also covers a dynamic node

    cc_task_t *cur = runner;
    CHECK(cc_task_resume(&cur) == cc_tr_yield && cur == runner);
    CHECK(cc_task_resume(&cur) == cc_tr_yield && cur == runner);
    expect_trace("aw");

    void (*wait_fn)(void) = wait->fn;
    void *wait_ext = wait->ext;
    cc_task_abort(runner);
    cc_task_abort(runner); // repeated abort is idempotent
    CHECK(cc_task_aborted(runner) == CC_TRUE);
    CHECK(cc_task_aborted(ready) == CC_TRUE && cc_task_aborted(wait) == CC_TRUE);
    CHECK(wait->fn == wait_fn && wait->ext == wait_ext); // marking does not wake WAIT
    CHECK(!cc_task_current());
    expect_trace("aw");

    CHECK(cc_task_resume(&cur) == cc_tr_yield && cur == runner);
    expect_trace("awA");
    CHECK(cc_task_resume(&cur) == cc_tr_end && cur && !cc_task_current());
    expect_trace("awAW");
}

static cc_tr_e abort_await_parent(cc_task_t *t, void *_, void *ctx)
{
    CC_UNUSED(ctx);
    CC_BEGIN(t);
    g_child = cc_tconv_new(abort_wait_body, CC_NULL, 0);
    g_inner = cc_runner_new(g_child);
    CHECK(g_child && g_inner);
    CC_AWAIT(t, g_inner);
    mark('!'); // the aborted inner runner aborts its await parent
    CC_CATCH(t):
    mark('P');
    CC_END(t);
}

static void test_abort_nested_wait(void)
{
    reset_trace();
    cc_task_t *parent = cc_tconv_new(abort_await_parent, CC_NULL, 0);
    cc_task_t *outer  = cc_runner_new(parent);
    CHECK(parent && outer);

    cc_task_t *cur = outer;
    CHECK(cc_task_resume(&cur) == cc_tr_wait && cur == outer);
    expect_trace("w");

    cc_task_abort(outer);
    CHECK(cc_task_aborted(outer) == CC_TRUE && cc_task_aborted(g_inner) == CC_TRUE);
    CHECK(cc_task_aborted(g_child) == CC_TRUE && cc_task_aborted(parent) == CC_FALSE);
    expect_trace("w");

    CHECK(cc_task_resume(&cur) == cc_tr_end && cur && !cc_task_current());
    expect_trace("wWP");
}

static void test_abort_add(void)
{
    reset_trace();
    cc_task_t *wait = cc_tconv_new(abort_wait_body, CC_NULL, 0);
    cc_task_t *runner = cc_runner_new(wait);
    CHECK(wait && runner);

    cc_task_t *cur = runner;
    CHECK(cc_task_resume(&cur) == cc_tr_wait && cur == runner);
    cc_task_abort(runner);

    cc_task_t *late = cc_tconv_new(abort_yield_body, CC_NULL, 0);
    CHECK(late && cc_runner_add(runner, late) == CC_TRUE);
    CHECK(cc_task_aborted(late) == CC_TRUE);
    // abort queued the WAIT member before the late task was added.
    CHECK(cc_task_resume(&cur) == cc_tr_yield && cur == runner);
    expect_trace("wW");
    CHECK(cc_task_resume(&cur) == cc_tr_end && cur && !cc_task_current());
    expect_trace("wWA"); // abort-before-start enters cleanup without running the body
}

static cc_task_t *g_abort_running;

static cc_tr_e abort_running_body(cc_task_t *t, void *_, void *ctx)
{
    CC_UNUSED(ctx);
    CC_BEGIN(t);
    mark('r');
    cc_task_abort(g_abort_running);
    CHECK(cc_task_aborted(t) == CC_FALSE); // RUNNING is marked on the next body/hook entry
    CC_YIELD(t);
    mark('!');
    CC_CATCH(t):
    mark('R');
    CC_END(t);
}

static void test_abort_running_runner(void)
{
    reset_trace();
    cc_task_t *wait = cc_tconv_new(abort_wait_body, CC_NULL, 0);
    cc_task_t *running = cc_tconv_new(abort_running_body, CC_NULL, 0);
    g_abort_running = cc_runner_new(wait, running);
    CHECK(wait && running && g_abort_running);

    cc_task_t *cur = g_abort_running;
    CHECK(cc_task_resume(&cur) == cc_tr_yield && cur == g_abort_running);
    CHECK(cc_task_resume(&cur) == cc_tr_yield && cur == g_abort_running);
    CHECK(cc_task_aborted(running) == CC_TRUE && cc_task_aborted(wait) == CC_TRUE);
    expect_trace("wr");

    // abort queued the WAIT member before the running member yielded.
    CHECK(cc_task_resume(&cur) == cc_tr_yield && cur == g_abort_running);
    expect_trace("wrW");
    CHECK(cc_task_resume(&cur) == cc_tr_end && cur && !cc_task_current());
    expect_trace("wrWR");
}

static void test_cancel_ready_wait_add(void)
{
    reset_trace();
    cc_task_t *ready = cc_tconv_new(abort_yield_body, CC_NULL, 0);
    cc_task_t *wait  = cc_tconv_new(abort_wait_body, CC_NULL, 0);
    cc_task_t *runner = cc_runner_new(ready);
    CHECK(ready && wait && runner);
    CHECK(cc_runner_add(runner, wait) == CC_TRUE);

    cc_task_t *cur = runner;
    CHECK(cc_task_resume(&cur) == cc_tr_yield && cur == runner);
    CHECK(cc_task_resume(&cur) == cc_tr_yield && cur == runner);
    expect_trace("aw");

    void (*wait_fn)(void) = wait->fn;
    void *wait_ext = wait->ext;
    cc_runner_cancel(runner);
    cc_runner_cancel(runner); // repeated cancellation before cleanup is idempotent
    CHECK(cc_task_aborted(runner) == CC_FALSE);
    CHECK(cc_task_aborted(ready) == CC_TRUE && cc_task_aborted(wait) == CC_TRUE);
    CHECK(wait->fn == wait_fn && wait->ext == wait_ext);
    CHECK(!cc_task_current());

    cc_task_t *late = cc_tconv_new(abort_yield_body, CC_NULL, 0);
    CHECK(late && cc_runner_add(runner, late) == CC_TRUE);
    CHECK(cc_task_aborted(late) == CC_TRUE);

    CHECK(cc_task_resume(&cur) == cc_tr_yield && cur == runner);
    expect_trace("awA");
    CHECK(cc_task_resume(&cur) == cc_tr_yield && cur == runner);
    expect_trace("awAW");
    CHECK(cc_task_resume(&cur) == cc_tr_end && cur && !cc_task_current());
    expect_trace("awAWA"); // the late task enters cleanup without running its body
}

static cc_task_t *g_cancel_running;

static cc_tr_e cancel_running_wait_body(cc_task_t *t, void *_, void *ctx)
{
    CC_UNUSED(ctx);
    CC_BEGIN(t);
    mark('r');
    cc_runner_cancel(g_cancel_running);
    CHECK(cc_task_aborted(t) == CC_FALSE); // RUNNING is marked when it suspends
    CC_WAIT(t);
    mark('!');
    CC_CATCH(t):
    mark('R');
    CC_END(t);
}

static void test_cancel_running_wait(void)
{
    reset_trace();
    cc_task_t *running = cc_tconv_new(cancel_running_wait_body, CC_NULL, 0);
    g_cancel_running  = cc_runner_new(running);
    CHECK(running && g_cancel_running);

    cc_task_t *cur = g_cancel_running;
    CHECK(cc_task_resume(&cur) == cc_tr_yield && cur == g_cancel_running);
    CHECK(cc_task_aborted(g_cancel_running) == CC_FALSE);
    CHECK(cc_task_aborted(running) == CC_TRUE);
    expect_trace("r");

    // A running member that waits after cancellation is requeued for cleanup.
    CHECK(cc_task_resume(&cur) == cc_tr_end && cur && !cc_task_current());
    expect_trace("rR");
}

static cc_tr_e cancel_recover_body(cc_task_t *t, void *_, void *ctx)
{
    CC_UNUSED(ctx);
    CC_BEGIN(t);
    mark('w');
    CC_WAIT(t);
    mark('!');
    CC_CATCH(t):
    mark('C');
    cc_task_clear_abort(t);
    CHECK(cc_task_aborted(t) == CC_FALSE);
    CC_YIELD(t);
    mark('c');
    CC_WAIT(t);
    mark('d');
    CC_END(t);
}

static void test_cancel_recovery(void)
{
    reset_trace();
    cc_task_t *task   = cc_tconv_new(cancel_recover_body, CC_NULL, 0);
    cc_task_t *runner = cc_runner_new(task);
    CHECK(task && runner);

    cc_task_t *cur = runner;
    CHECK(cc_task_resume(&cur) == cc_tr_wait && cur == runner);
    cc_runner_cancel(runner);
    CHECK(cc_task_aborted(runner) == CC_FALSE && cc_task_aborted(task) == CC_TRUE);

    CHECK(cc_task_resume(&cur) == cc_tr_yield && cur == runner);
    CHECK(cc_task_aborted(task) == CC_FALSE);
    expect_trace("wC");

    // The consumed cancellation is not delivered again after either kind of suspension.
    CHECK(cc_task_resume(&cur) == cc_tr_wait && cur == runner);
    CHECK(cc_task_aborted(task) == CC_FALSE);
    expect_trace("wCc");

    cur = task; // externally wake the recovered WAIT member
    CHECK(cc_task_resume(&cur) == cc_tr_end && cur && !cc_task_current());
    expect_trace("wCcd");
}

static void test_cancel_nested(void)
{
    reset_trace();
    g_child = cc_tconv_new(abort_wait_body, CC_NULL, 0);
    g_inner = cc_runner_new(g_child);
    cc_task_t *outer = cc_runner_new(g_inner);
    CHECK(g_child && g_inner && outer);

    cc_task_t *cur = outer;
    CHECK(cc_task_resume(&cur) == cc_tr_wait && cur == outer);
    expect_trace("w");

    cc_runner_cancel(outer);
    CHECK(cc_task_aborted(outer) == CC_FALSE);
    CHECK(cc_task_aborted(g_inner) == CC_TRUE && cc_task_aborted(g_child) == CC_TRUE);
    CHECK(cc_task_resume(&cur) == cc_tr_end && cur && !cc_task_current());
    expect_trace("wW");
}

static void test_cancel_parked_inner(void)
{
    reset_trace();
    g_child = cc_tconv_new(abort_wait_body, CC_NULL, 0);
    g_inner = cc_runner_new(g_child);
    cc_task_t *outer = cc_runner_new(g_inner);
    CHECK(g_child && g_inner && outer);

    cc_task_t *cur = outer;
    CHECK(cc_task_resume(&cur) == cc_tr_wait && cur == outer);
    expect_trace("w");

    cc_runner_cancel(g_inner);
    CHECK(cc_task_aborted(g_inner) == CC_FALSE && cc_task_aborted(g_child) == CC_TRUE);
    CHECK(cc_task_resume(&cur) == cc_tr_end && cur && !cc_task_current());
    expect_trace("wW");
}

static void test_abort_parked_inner(void)
{
    reset_trace();
    g_child = cc_tconv_new(abort_wait_body, CC_NULL, 0);
    g_inner = cc_runner_new(g_child);
    cc_task_t *outer = cc_runner_new(g_inner);
    CHECK(g_child && g_inner && outer);

    cc_task_t *cur = outer;
    CHECK(cc_task_resume(&cur) == cc_tr_wait && cur == outer);
    expect_trace("w");

    cc_task_abort(g_inner);
    CHECK(cc_task_aborted(g_inner) == CC_TRUE && cc_task_aborted(g_child) == CC_TRUE);
    CHECK(cc_task_resume(&cur) == cc_tr_end && cur && !cc_task_current());
    expect_trace("wW");
}

static void test_cancel_parked_ancestors(void)
{
    reset_trace();
    g_child = cc_tconv_new(abort_wait_body, CC_NULL, 0);
    g_inner = cc_runner_new(g_child);
    cc_task_t *middle = cc_runner_new(g_inner);
    cc_task_t *outer  = cc_runner_new(middle);
    CHECK(g_child && g_inner && middle && outer);

    cc_task_t *cur = outer;
    CHECK(cc_task_resume(&cur) == cc_tr_wait && cur == outer);
    expect_trace("w");

    cc_runner_cancel(g_inner);
    CHECK(cc_task_resume(&cur) == cc_tr_end && cur && !cc_task_current());
    expect_trace("wW");
}

#if CC_CFG_TASK_STACKFUL
static cc_tr_e runner_stack_body(cc_task_t *t, void *_, void *ctx)
{
    CC_UNUSED(t, _, ctx);
    int local = 7;
    mark('s');
    if (!cc_tstack_yield())
    {
        return cc_tr_end;
    }
    local++;
    mark('t');
    if (!cc_tstack_wait())
    {
        return cc_tr_end;
    }
    if (local != 8)
    {
        s_fail++;
    }
    mark('u');
    cc_tstack_exit(0x57);
}

static void test_stackful_member(void)
{
    reset_trace();
    cc_task_t *task = cc_tstack_conv_new(runner_stack_body, CC_NULL, 0, 2048);
    cc_task_t *runner = cc_runner_new(task);
    CHECK(task && runner);

    cc_task_t *cur = runner;
    CHECK(cc_task_resume(&cur) == cc_tr_yield && cur == runner);
    CHECK(cc_tstack_is_stackful(task) == CC_TRUE && task->ext);
    CHECK(cc_task_resume(&cur) == cc_tr_wait && cur == runner);
    CHECK(cc_tstack_is_stackful(task) == CC_TRUE && task->ext);

    cur = task;
    CHECK(cc_task_resume(&cur) == cc_tr_end && cur && !cc_task_current());
    expect_trace("stu");
    CHECK(cc_task_ret() == 0x57);
}

static void test_stackful_abort(void)
{
    reset_trace();
    cc_task_t *task = cc_tstack_conv_new(runner_stack_body, CC_NULL, 0, 2048);
    cc_task_t *runner = cc_runner_new(task);
    CHECK(task && runner);

    cc_task_t *cur = runner;
    CHECK(cc_task_resume(&cur) == cc_tr_yield && cur == runner);
    CHECK(cc_task_resume(&cur) == cc_tr_wait && cur == runner);
    cc_task_abort(runner);
    CHECK(cc_task_aborted(task) == CC_TRUE);
    CHECK(cc_task_resume(&cur) == cc_tr_end && cur && !cc_task_current());
    expect_trace("st"); // wait task is moved to ready and cc_tstack_wait() returns false
}
#endif // CC_CFG_TASK_STACKFUL

//--------------------------------------------------------------------------------------------------------
// exec replaces a running member without losing its runner ownership

static int s_exec_runs;

static cc_tr_e exec_conv_replacement(cc_task_t *t, void *_, void *ctx)
{
    CC_UNUSED(ctx);
    CC_BEGIN(t);
    s_exec_runs++;
    CC_YIELD(t);
    s_exec_runs++;
    CC_END(t);
}

static cc_tr_e exec_conv_original(cc_task_t *t, void *_, void *ctx)
{
    CC_UNUSED(ctx);
    CC_BEGIN(t);
    return cc_tconv_exec(exec_conv_replacement, CC_NULL, 0);
    CC_END(t);
}

#if CC_CFG_TASK_STACKFUL
static cc_tr_e exec_tstack_conv_replacement(cc_task_t *t, void *_, void *ctx)
{
    CC_UNUSED(t, _, ctx);
    s_exec_runs++;
    if (!cc_tstack_yield())
    {
        return cc_tr_end;
    }
    s_exec_runs++;
    return cc_tr_end;
}

static cc_tr_e exec_tstack_conv_original(cc_task_t *t, void *_, void *ctx)
{
    CC_UNUSED(t, _, ctx);
    return cc_tstack_conv_exec(exec_tstack_conv_replacement, CC_NULL, 0);
}
#endif

static void check_exec_member(cc_task_t *task, cc_bool nested, cc_tr_e first)
{
    static CC_ALIGN(16) cc_u8 inner_mem[512];
    static CC_ALIGN(16) cc_u8 outer_mem[512];

    CHECK(task != CC_NULL);
    if (!task)
    {
        return;
    }
    s_exec_runs = 0;
    cc_task_t *inner = cc_runner_init_n(inner_mem, sizeof(inner_mem), 1, task);
    cc_task_t *runner = inner;
    if (nested)
    {
        runner = cc_runner_init_n(outer_mem, sizeof(outer_mem), 1, inner);
    }
    CHECK(inner && runner);
    if (!inner || !runner)
    {
        return;
    }

    cc_task_t *cur = runner;
    CHECK(cc_task_resume(&cur) == first && cur == runner && !cc_task_current());
    CHECK(s_exec_runs == 1);

    if (first == cc_tr_wait)
    {
        cur = task;
    }
    CHECK(cc_task_resume(&cur) == cc_tr_end && cur == runner && !cc_task_current());
    CHECK(s_exec_runs == 2);
    CHECK(cc_task_ended(inner) && cc_task_ended(runner));
}

static void test_exec_members(void)
{
    cc_task_t *task = cc_tconv_new(exec_conv_original, CC_NULL, 0);
    check_exec_member(task, CC_FALSE, cc_tr_yield);

#if CC_CFG_TASK_BLOCK
    static CC_ALIGN(16) cc_u8 mem[4096];
    task = cc_task_init(mem, sizeof(mem), CC_TASK(t)
    {
        CC_BEGIN(t);
        return cc_task_exec(CC_TASK(t)
        {
            CC_BEGIN(t);
            s_exec_runs++;
            CC_WAIT(t);
            s_exec_runs++;
            CC_END(t);
        });
        CC_END(t);
    });
    check_exec_member(task, CC_TRUE, cc_tr_wait);
    CHECK(task && cc_task_ended(task));
#endif

#if CC_CFG_TASK_STACKFUL
    task = cc_tstack_conv_new(exec_tstack_conv_original, CC_NULL, 0, 4096);
    check_exec_member(task, CC_TRUE, cc_tr_yield);

#if CC_CFG_TASK_BLOCK
    task = cc_tstack_init(mem, sizeof(mem), CC_TASK(t)
    {
        CC_UNUSED(t, _);
        return cc_tstack_exec(CC_TASK(t)
        {
            CC_UNUSED(t, _);
            s_exec_runs++;
            if (!cc_tstack_wait())
            {
                return cc_tr_end;
            }
            s_exec_runs++;
            return cc_tr_end;
        });
    });
    check_exec_member(task, CC_FALSE, cc_tr_wait);
    CHECK(task && cc_task_ended(task));
#endif
#endif
}

static cc_task_t *g_add_early;

static cc_tr_e early_a(cc_task_t *t, void *_, void *ctx)
{
    CC_UNUSED(ctx);
    CC_BEGIN(t);
    mark('a');
    CC_YIELD(t);
    mark('b');
    CC_END(t, 0xA8);
}

static void test_add_allocates_when_free_empty(void)
{
    reset_trace();
    g_add_early = cc_tconv_new(end_added, CC_NULL, 0);
    cc_task_t *a = cc_tconv_new(early_a, CC_NULL, 0);
    cc_task_t *runner = cc_runner_new(a);
    CHECK(runner && g_add_early);
    CHECK(cc_runner_add(runner, g_add_early) == CC_TRUE); // FREE empty: dynamic node
    CHECK(g_add_early->ext);
#if CC_CFG_RUNTIME_CHK
    CHECK(cc_runner_add(runner, g_add_early) == CC_FALSE); // already READY
    CHECK(cc_runner_add(runner, runner) == CC_FALSE);
#endif

    cc_task_t *cur = runner;
    CHECK(cc_task_resume(&cur) == cc_tr_yield);
    CHECK(cc_task_resume(&cur) == cc_tr_yield); // dynamic C ends and is freed
    CHECK(cc_task_resume(&cur) == cc_tr_end && cur && !cc_task_current());
    expect_trace("amb");
}

//--------------------------------------------------------------------------------------------------------
// join-any

static cc_runner_any_t g_any;
static cc_runner_any_t g_any_list[4];
static int g_any_count;
static cc_task_t *g_any_runner;
static cc_task_t *g_any_child;

static cc_tr_e any_end_a(cc_task_t *t, void *_, void *ctx)
{
    CC_UNUSED(ctx);
    CC_BEGIN(t);
    mark('a');
    CC_END(t, 0xA9);
}

static cc_tr_e any_yield_b(cc_task_t *t, void *_, void *ctx)
{
    CC_UNUSED(ctx);
    CC_BEGIN(t);
    mark('b');
    CC_YIELD(t);
    mark('B');
    CC_END(t, 0xB9);
}

static cc_tr_e any_wait_c(cc_task_t *t, void *_, void *ctx)
{
    CC_UNUSED(ctx);
    CC_BEGIN(t);
    mark('w');
    CC_WAIT(t);
    mark('W');
    CC_END(t, 0xC9);
}

static cc_tr_e any_end_m(cc_task_t *t, void *_, void *ctx)
{
    CC_UNUSED(ctx);
    CC_BEGIN(t);
    mark('m');
    CC_END(t, 0xD9);
}

// await g_any_runner and collect every join-any result until the last one
static cc_tr_e any_owner(cc_task_t *t, void *_, void *ctx)
{
    CC_UNUSED(ctx);
    CC_BEGIN(t);
    mark('p');
    for (;;)
    {
        CC_AWAIT(t, g_any_runner);
        if (g_any_count < (int)(sizeof(g_any_list) / sizeof(g_any_list[0])))
        {
            g_any_list[g_any_count++] = g_any;
        }
        mark((char)('0' + g_any.seq));
        if (g_any.last)
        {
            break;
        }
    }

    mark('q');
    CC_END(t, 0xE9);
}

static cc_tr_e any_cancel_owner(cc_task_t *t, void *_, void *ctx)
{
    CC_UNUSED(ctx);
    CC_BEGIN(t);
    mark('p');
    CC_AWAIT(t, g_any_runner);
    CHECK(g_any.ret == 0xB9 && g_any.seq == 0 && !g_any.last);
    mark((char)('0' + g_any.seq));

    cc_runner_set_join_any(g_any_runner, CC_NULL);
    cc_runner_cancel(g_any_runner);
    CHECK(cc_task_aborted(g_any_runner) == CC_FALSE && cc_task_aborted(t) == CC_FALSE);
    CC_AWAIT(t, g_any_runner); // join-all waits for the loser's cleanup
    mark('q');
    CC_CATCH(t):
    mark('X'); // cancellation must not propagate through the runner to this owner
    CC_FINALLY(t):
    CC_END(t, 0xEA);
}

static void test_join_any_cancel_owner(void)
{
    reset_trace();
    cc_task_t *winner = cc_tconv_new(any_yield_b, CC_NULL, 0);
    cc_task_t *loser  = cc_tconv_new(abort_wait_body, CC_NULL, 0);
    g_any_runner      = cc_runner_new(winner, loser);
    CHECK(winner && loser && g_any_runner);
    cc_runner_set_join_any(g_any_runner, &g_any);

    cc_task_t *owner = cc_tconv_new(any_cancel_owner, CC_NULL, 0);
    CHECK(owner);

    cc_task_t *cur = owner;
    CHECK(cc_task_resume(&cur) == cc_tr_yield && cur == g_any_runner);
    expect_trace("pb");
    CHECK(cc_task_resume(&cur) == cc_tr_yield && cur == g_any_runner);
    expect_trace("pbw");

    // The winner wakes the owner, which cancels and re-awaits the waiting loser.
    CHECK(cc_task_resume(&cur) == cc_tr_end && cur && !cc_task_current());
    expect_trace("pbwB0Wq");
    CHECK(cc_task_ret() == 0xEA);
}

static void test_join_any_direct_resume(void)
{
    static CC_ALIGN(16) cc_u8 mem_a[CC_TASK_SIZE(0)];
    static CC_ALIGN(16) cc_u8 mem_b[CC_TASK_SIZE(0)];

    reset_trace();
    // retained tasks stay dereferenceable after they end
    cc_task_t *a = cc_tconv_init(mem_a, sizeof(mem_a), any_end_a, CC_NULL, 0);
    cc_task_t *b = cc_tconv_init(mem_b, sizeof(mem_b), any_yield_b, CC_NULL, 0);
    cc_task_t *runner = cc_runner_new(a, b);
    CHECK(a && b && runner);
    cc_runner_set_join_any(runner, &g_any);

    cc_task_t *cur = runner;
    CHECK(cc_task_resume(&cur) == cc_tr_any && cur == runner);
    expect_trace("a");
    CHECK(g_any.task == a && g_any.ret == 0xA9 && g_any.seq == 0 && !g_any.last);
    CHECK(cc_task_ended(g_any.task) == CC_TRUE);

    CHECK(cc_task_resume(&cur) == cc_tr_yield && cur == runner);
    expect_trace("ab");

    // the last completion writes the output slot and ends the runner directly
    CHECK(cc_task_resume(&cur) == cc_tr_end && cur && !cc_task_current());
    expect_trace("abB");
    CHECK(g_any.task == b && g_any.ret == 0xB9 && g_any.seq == 1 && g_any.last);
}

static void test_join_any_await_owner(void)
{
    reset_trace();
    g_any_count = 0;
    cc_task_t *a = cc_tconv_new(any_end_a, CC_NULL, 0);
    cc_task_t *b = cc_tconv_new(any_yield_b, CC_NULL, 0);
    g_any_runner = cc_runner_new(a, b);
    CHECK(a && b && g_any_runner);
    cc_runner_set_join_any(g_any_runner, &g_any);

    cc_task_t *owner = cc_tconv_new(any_owner, CC_NULL, 0);
    CHECK(owner);

    // the first result wakes the owner and continues in the same call
    cc_task_t *cur = owner;
    CHECK(cc_task_resume(&cur) == cc_tr_yield && cur == g_any_runner);
    expect_trace("pa0b");

    CHECK(cc_task_resume(&cur) == cc_tr_end && cur && !cc_task_current());
    expect_trace("pa0bB1q");
    CHECK(g_any_count == 2);
    CHECK(g_any_list[0].task == a && g_any_list[0].ret == 0xA9 &&
          g_any_list[0].seq == 0 && !g_any_list[0].last);
    CHECK(g_any_list[1].task == b && g_any_list[1].ret == 0xB9 &&
          g_any_list[1].seq == 1 && g_any_list[1].last);
    CHECK(cc_task_ret() == 0xE9);
}

static void test_join_any_await_external_wake(void)
{
    reset_trace();
    g_any_count  = 0;
    g_any_child  = cc_tconv_new(any_wait_c, CC_NULL, 0);
    g_any_runner = cc_runner_new(g_any_child);
    CHECK(g_any_child && g_any_runner);
    cc_runner_set_join_any(g_any_runner, &g_any);

    cc_task_t *owner = cc_tconv_new(any_owner, CC_NULL, 0);
    CHECK(owner);

    cc_task_t *cur = owner;
    CHECK(cc_task_resume(&cur) == cc_tr_wait && cur == g_any_runner);
    expect_trace("pw");
    CHECK(g_any_child->ext); // parked as WAIT

    // an external wake of the member delivers the last result and ends the group
    cur = g_any_child;
    CHECK(cc_task_resume(&cur) == cc_tr_end && cur && !cc_task_current());
    expect_trace("pwW0q");
    CHECK(g_any_count == 1);
    CHECK(g_any_list[0].task == g_any_child && g_any_list[0].ret == 0xC9 &&
          g_any_list[0].seq == 0 && g_any_list[0].last);
    CHECK(cc_task_ret() == 0xE9);
}

static void test_join_any_nested_external_wake(void)
{
    reset_trace();
    g_any_count = 0;
    g_any_child = cc_tconv_new(any_wait_c, CC_NULL, 0);
    cc_task_t *inner = cc_runner_new(g_any_child);
    CHECK(g_any_child && inner);
    cc_runner_set_join_any(inner, &g_any);

    cc_task_t *outer = cc_runner_new(inner); // inner becomes a READY member of outer
    CHECK(outer && inner->ext);
    g_any_runner = inner; // the owner awaits a runner nested in another runner

    cc_task_t *owner = cc_tconv_new(any_owner, CC_NULL, 0);
    CHECK(owner);

    cc_task_t *cur = owner;
    CHECK(cc_task_resume(&cur) == cc_tr_wait && cur == outer);
    expect_trace("pw");
    CHECK(g_any_child->ext && inner->ext); // both parked as WAIT

    // the external wake hands inner->next off to outer and keeps inner alive
    cur = g_any_child;
    CHECK(cc_task_resume(&cur) == cc_tr_end && cur && !cc_task_current());
    expect_trace("pwW0q");
    CHECK(g_any_count == 1);
    CHECK(g_any_list[0].task == g_any_child && g_any_list[0].ret == 0xC9 &&
          g_any_list[0].seq == 0 && g_any_list[0].last);
    CHECK(cc_task_ret() == 0xE9);
}

static void test_join_any_nested_join_all(void)
{
    static CC_ALIGN(16) cc_u8 mem_a[CC_TASK_SIZE(0)];
    static CC_ALIGN(16) cc_u8 mem_b[CC_TASK_SIZE(0)];
    static CC_ALIGN(16) cc_u8 mem_inner[512];
    static CC_ALIGN(16) cc_u8 mem_outer[512];

    reset_trace();
    cc_task_t *a = cc_tconv_init(mem_a, sizeof(mem_a), any_end_a, CC_NULL, 0);
    cc_task_t *b = cc_tconv_init(mem_b, sizeof(mem_b), any_yield_b, CC_NULL, 0);
    cc_task_t *inner = cc_runner_init_n(mem_inner, cc_runner_size(2), 2, a, b);
    CHECK(a && b && inner);
    cc_runner_set_join_any(inner, &g_any);

    cc_task_t *outer = cc_runner_init_n(mem_outer, cc_runner_size(1), 1, inner); // join-all
    CHECK(outer);

    // Inner reports are driveable work, not completion reports from a join-all outer.
    cc_task_t *cur = outer;
    CHECK(cc_task_resume(&cur) == cc_tr_yield && cur == outer);
    expect_trace("a");
    CHECK(g_any.task == a && g_any.ret == 0xA9 && g_any.seq == 0 && !g_any.last);

    CHECK(cc_task_resume(&cur) == cc_tr_yield && cur == outer);
    expect_trace("ab");
    CHECK(cc_task_resume(&cur) == cc_tr_end && cur && !cc_task_current());
    expect_trace("abB");
    CHECK(g_any.task == b && g_any.ret == 0xB9 && g_any.seq == 1 && g_any.last);
    CHECK(cc_task_ended(outer) == CC_TRUE && cc_task_ended(inner) == CC_TRUE);
}

static void test_join_any_nested_no_bubble(void)
{
    static CC_ALIGN(16) cc_u8 mem_a[CC_TASK_SIZE(0)];
    static CC_ALIGN(16) cc_u8 mem_b[CC_TASK_SIZE(0)];
    static CC_ALIGN(16) cc_u8 mem_inner[512];
    static CC_ALIGN(16) cc_u8 mem_outer[512];

    reset_trace();
    cc_task_t *a = cc_tconv_init(mem_a, sizeof(mem_a), any_end_a, CC_NULL, 0);
    cc_task_t *b = cc_tconv_init(mem_b, sizeof(mem_b), any_yield_b, CC_NULL, 0);
    cc_task_t *inner = cc_runner_init_n(mem_inner, cc_runner_size(2), 2, a, b);
    cc_task_t *outer = cc_runner_init_n(mem_outer, cc_runner_size(1), 1, inner);
    CHECK(a && b && inner && outer);

    cc_runner_any_t inner_any = { 0 };
    cc_runner_any_t outer_any = { 0 };
    outer_any.seq = (cc_u16)-1;
    cc_runner_set_join_any(inner, &inner_any);
    cc_runner_set_join_any(outer, &outer_any);

    // The inner completion is only work for the outer runner, not an outer result.
    cc_task_t *cur = outer;
    CHECK(cc_task_resume(&cur) == cc_tr_yield && cur == outer);
    expect_trace("a");
    CHECK(inner_any.task == a && inner_any.ret == 0xA9 && inner_any.seq == 0 && !inner_any.last);
    CHECK(outer_any.task == CC_NULL && outer_any.seq == (cc_u16)-1 && !outer_any.last);

    CHECK(cc_task_resume(&cur) == cc_tr_yield && cur == outer);
    expect_trace("ab");

    // Once inner ends, the outer reports inner as one ordinary completed member.
    CHECK(cc_task_resume(&cur) == cc_tr_end && cur && !cc_task_current());
    expect_trace("abB");
    CHECK(inner_any.task == b && inner_any.ret == 0xB9 && inner_any.seq == 1 && inner_any.last);
    CHECK(outer_any.task == inner && outer_any.ret == 0xB9 && outer_any.seq == 0 && outer_any.last);
    CHECK(cc_task_ended(inner) && cc_task_ended(outer));
}

static void test_join_any_add_between_results(void)
{
    reset_trace();
    cc_task_t *a = cc_tconv_new(any_end_a, CC_NULL, 0);
    cc_task_t *b = cc_tconv_new(any_yield_b, CC_NULL, 0);
    cc_task_t *runner = cc_runner_new(a, b);
    CHECK(a && b && runner);
    cc_runner_set_join_any(runner, &g_any);

    cc_task_t *cur = runner;
    CHECK(cc_task_resume(&cur) == cc_tr_any && cur == runner);
    CHECK(g_any.task == a && g_any.ret == 0xA9 && g_any.seq == 0 && !g_any.last);

    // The runner is still alive after a non-last result and accepts another member.
    cc_task_t *added = cc_tconv_new(any_end_m, CC_NULL, 0);
    CHECK(added && cc_runner_add(runner, added) == CC_TRUE);
    CHECK(cc_task_resume(&cur) == cc_tr_yield && cur == runner);
    expect_trace("ab");

    CHECK(cc_task_resume(&cur) == cc_tr_any && cur == runner);
    CHECK(g_any.task == added && g_any.ret == 0xD9 && g_any.seq == 1 && !g_any.last);
    CHECK(cc_task_resume(&cur) == cc_tr_end && cur && !cc_task_current());
    expect_trace("abmB");
    CHECK(g_any.task == b && g_any.ret == 0xB9 && g_any.seq == 2 && g_any.last);
}

static void test_join_any_disable_restores_join_all(void)
{
    reset_trace();
    cc_task_t *a = cc_tconv_new(any_end_a, CC_NULL, 0);
    cc_task_t *b = cc_tconv_new(any_yield_b, CC_NULL, 0);
    cc_task_t *runner = cc_runner_new(a, b);
    CHECK(a && b && runner);
    cc_runner_set_join_any(runner, &g_any);

    cc_task_t *cur = runner;
    CHECK(cc_task_resume(&cur) == cc_tr_any && cur == runner);
    expect_trace("a");

    // join-all again: completions no longer produce cc_tr_any results
    cc_runner_set_join_any(runner, CC_NULL);
    CHECK(cc_task_resume(&cur) == cc_tr_yield && cur == runner);
    expect_trace("ab");

    CHECK(g_any.task == a && g_any.ret == 0xA9 && g_any.seq == 0 && !g_any.last);
    CHECK(cc_task_resume(&cur) == cc_tr_end && cur && !cc_task_current());
    expect_trace("abB");
}

//--------------------------------------------------------------------------------------------------------
// bounded runner scheduling

static void test_schedule_limits_and_any(void)
{
    reset_trace();
    cc_task_t *runner = cc_runner_new(cc_tconv_new(yield_a, CC_NULL, 0),
                                      cc_tconv_new(yield_b, CC_NULL, 0));
    CHECK(runner != CC_NULL);

    cc_task_t *cur = runner;
    CHECK(cc_task_schedule(&cur, 1) == cc_tr_yield && cur == runner && !cc_task_current());
    expect_trace("a");
    CHECK(cc_task_schedule(&cur, 1) == cc_tr_yield && cur == runner && !cc_task_current());
    expect_trace("ab");

    // Two remaining resumes reach A then B; a non-yield result stops immediately.
    CHECK(cc_task_schedule(&cur, 2) == cc_tr_end && cur && !cc_task_current());
    expect_trace("abAB");
    CHECK(cc_task_ret() == 0xB1);

    reset_trace();
    cc_task_t *a = cc_tconv_new(any_end_a, CC_NULL, 0);
    cc_task_t *b = cc_tconv_new(any_yield_b, CC_NULL, 0);
    runner = cc_runner_new(a, b);
    CHECK(a && b && runner);
    cc_runner_set_join_any(runner, &g_any);

    cur = runner;
    CHECK(cc_task_schedule(&cur, 0) == cc_tr_any && cur == runner && !cc_task_current());
    expect_trace("a");
    CHECK(g_any.task == a && g_any.ret == 0xA9 && g_any.seq == 0 && !g_any.last);

    // Unlimited scheduling crosses B's yield, then ends directly on the last result.
    CHECK(cc_task_schedule(&cur, 0) == cc_tr_end && cur && !cc_task_current());
    expect_trace("abB");
    CHECK(g_any.task == b && g_any.ret == 0xB9 && g_any.seq == 1 && g_any.last);
}

static void test_schedule_wait(void)
{
    reset_trace();
    cc_task_t *a = cc_tconv_new(wait_a, CC_NULL, 0);
    cc_task_t *b = cc_tconv_new(wait_b, CC_NULL, 0);
    cc_task_t *runner = cc_runner_new(a, b);
    CHECK(a && b && runner);

    // The first member parks with another member ready; the second parks with none ready.
    cc_task_t *cur = runner;
    CHECK(cc_task_schedule(&cur, 0) == cc_tr_wait && cur == runner && !cc_task_current());
    expect_trace("ax");

    cc_runner_cancel(runner);
    CHECK(cc_task_schedule(&cur, 0) == cc_tr_end && cur && !cc_task_current());
    expect_trace("ax");
}

static void test_schedule_plain_task(void)
{
    reset_trace();
    cc_task_t *task = cc_tconv_new(yield_a, CC_NULL, 0);
    CHECK(task != CC_NULL);

    cc_task_t *cur = task;
    CHECK(cc_task_schedule(&cur, 1) == cc_tr_yield && cur == task && !cc_task_current());
    expect_trace("a");
    CHECK(cc_task_schedule(&cur, 0) == cc_tr_end && cur && !cc_task_current());
    expect_trace("aA");
    CHECK(cc_task_ret() == 0xA1);
}

static cc_task_t *g_schedule_runner;
static cc_tr_e    g_schedule_result;

static cc_tr_e schedule_owner_body(cc_task_t *t, void *_, void *ctx)
{
    CC_UNUSED(ctx);
    CC_BEGIN(t);
    mark('o');
    g_schedule_result = cc_task_schedule(&g_schedule_runner, 1);
    CHECK(g_schedule_result == cc_tr_yield);
    CHECK(cc_task_current() == t); // nested scheduling restores the outer running task
    CC_YIELD(t);
    mark('O');
    CC_END(t, 0xF1);
}

static void test_schedule_nested(void)
{
    reset_trace();
    g_schedule_runner = cc_runner_new(cc_tconv_new(yield_a, CC_NULL, 0));
    cc_task_t *owner  = cc_tconv_new(schedule_owner_body, CC_NULL, 0);
    CHECK(g_schedule_runner && owner);

    cc_task_t *cur = owner;
    CHECK(cc_task_resume(&cur) == cc_tr_yield && cur == owner && !cc_task_current());
    CHECK(g_schedule_result == cc_tr_yield);
    expect_trace("oa");

    CHECK(cc_task_resume(&cur) == cc_tr_end && cur && !cc_task_current());
    CHECK(cc_task_ret() == 0xF1);
    expect_trace("oaO");

    cur = g_schedule_runner;
    CHECK(cc_task_schedule(&cur, 0) == cc_tr_end && cur && !cc_task_current());
    expect_trace("oaOA");
}

#endif // CC_CFG_USE_MALLOC && CC_CFG_TASK_CONV

int main(void)
{
#if CC_CFG_USE_MALLOC && CC_CFG_TASK_CONV
    test_ready_fifo();
    test_empty_and_capacity();
    test_ready_direct_resume();
    test_wait_wake();
    test_await_migration();
    test_nested_runner();
    test_nested_wait_end();
    test_nested_direct_child_wait_end();
    test_nested_wait_yield_current();
    test_nested_ready_direct_resume();
    test_nested_ready_direct_end();
    test_nested_ready_direct_end_next();
    test_trans_detaches_source();
    test_add_reuses_inline_node();
    test_nested_add_wakes_wait();
    test_nested_add_wakes_ancestors();
    test_add_allocates_when_free_empty();
    test_self_inclusive_runner();
    test_init_and_invalid_creation();
    test_abort_ready_wait();
    test_abort_nested_wait();
    test_abort_add();
    test_abort_running_runner();
    test_cancel_ready_wait_add();
    test_cancel_running_wait();
    test_cancel_recovery();
    test_cancel_nested();
    test_cancel_parked_inner();
    test_abort_parked_inner();
    test_cancel_parked_ancestors();
    test_exec_members();
    test_join_any_direct_resume();
    test_join_any_await_owner();
    test_join_any_cancel_owner();
    test_join_any_await_external_wake();
    test_join_any_nested_external_wake();
    test_join_any_nested_join_all();
    test_join_any_nested_no_bubble();
    test_join_any_add_between_results();
    test_join_any_disable_restores_join_all();
    test_schedule_plain_task();
    test_schedule_limits_and_any();
    test_schedule_wait();
    test_schedule_nested();
#if CC_CFG_TASK_STACKFUL
    test_stackful_member();
    test_stackful_abort();
#endif
    if (s_fail == 0)
    {
        printf("cc_runner: basic checks ok\n");
    }
    return s_fail != 0;
#else
    return 0;
#endif
}
