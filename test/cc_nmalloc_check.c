#include "cc_nmalloc_port.h"
#include "cc_task.h"

#if CC_CFG_USE_MALLOC
#error "cc_nmalloc_check must be built with CC_CFG_USE_MALLOC=0"
#endif

static cc_port_task_slot_t s_slot;
static int s_fail;

#define CHECK(c)    do { if (!(c)) { s_fail++; } } while (0)

cc_port_task_slot_t *cc_nmalloc_task_slot(void)
{
    return &s_slot;
}

CC_NORETURN void cc_nmalloc_panic(const char *file, int line, const char *expr)
{
    CC_UNUSED(file, line, expr);
    __builtin_trap();
}

#if CC_CFG_TASK_BLOCK

static void test_block_init(void)
{
    static CC_ALIGN(16) cc_u8 mem[256];
    int value = 0x10;

    cc_task_func blk = CC_TASK(t)
    {
        CC_BEGIN(t);
        $(value)++;
        CC_YIELD(t);
        CC_END(t, value);
    };

    cc_task_t *retained = cc_task_init(mem, sizeof(mem), blk);
    cc_task_t *t = retained;
    CHECK(retained);
    if (!retained)
    {
        return;
    }

    CHECK(cc_task_resume(&t) == cc_tr_yield);
    CHECK(cc_task_resume(&t) == cc_tr_end && t && !cc_task_current());
    CHECK(cc_task_ret() == 0x11 && value == 0x10);
    CHECK(cc_task_ended(retained) == CC_TRUE);
}

#endif // CC_CFG_TASK_BLOCK

#if CC_CFG_TASK_CONV || CC_CFG_TASK_STACKFUL
typedef struct
{
    cc_uintptr value;
} nm_ctx;
#endif

#if CC_CFG_TASK_CONV

static cc_tr_e conv_body(cc_task_t *t, void *_, void *ctx)
{
    nm_ctx *c = (nm_ctx *)ctx;

    CC_BEGIN(t);
    CC_UNUSED(_);
    c->value++;
    CC_END(t, c->value);
}

static void test_conv_init(void)
{
    static CC_ALIGN(16) cc_u8 mem[CC_TASK_SIZE(sizeof(nm_ctx))];
    nm_ctx initial = { 0x20 };
    cc_task_t *retained = cc_tconv_init(mem, sizeof(mem), conv_body, &initial, sizeof(initial));
    cc_task_t *t = retained;

    CHECK(retained);
    if (!retained)
    {
        return;
    }

    CHECK(cc_task_resume(&t) == cc_tr_end && t && !cc_task_current());
    CHECK(cc_task_ret() == 0x21);
    CHECK(cc_task_ended(retained) == CC_TRUE);
}

#endif // CC_CFG_TASK_CONV

#if CC_CFG_TASK_STACKFUL

static cc_tr_e stack_body(cc_task_t *t, void *_, void *ctx)
{
    nm_ctx *c = (nm_ctx *)ctx;
    cc_uintptr local = c->value;

    CC_UNUSED(t, _);
    if (!cc_tstack_yield())
    {
        return cc_tr_end;
    }
    cc_tstack_exit(local + 1);
}

static void test_stack_conv_init(void)
{
    static CC_ALIGN(16) cc_u8 mem[4096];
    nm_ctx initial = { 0x30 };
    cc_task_t *retained = cc_tstack_conv_init(mem, sizeof(mem), stack_body, &initial, sizeof(initial));
    cc_task_t *t = retained;

    CHECK(retained);
    if (!retained)
    {
        return;
    }

    CHECK(cc_task_resume(&t) == cc_tr_yield);
    CHECK(cc_task_resume(&t) == cc_tr_end && t && !cc_task_current());
    CHECK(cc_task_ret() == 0x31);
    CHECK(cc_task_ended(retained) == CC_TRUE);
}

#if CC_CFG_TASK_BLOCK

static void test_stack_block_init(void)
{
    static CC_ALIGN(16) cc_u8 mem[4096];
    int value = 0x40;

    cc_task_func blk = CC_TASK(t)
    {
        CC_UNUSED(t, _);
        $(value)++;
        if (!cc_tstack_yield())
        {
            return cc_tr_end;
        }
        cc_tstack_exit(value);
    };

    cc_size size = cc_tstack_size(2048, blk);
    CHECK(size != 0 && size <= sizeof(mem));
    cc_task_t *retained = (size == 0) ? CC_NULL : cc_tstack_init(mem, size, blk);
    cc_task_t *t = retained;
    CHECK(retained);
    if (!retained)
    {
        return;
    }

    CHECK(cc_task_resume(&t) == cc_tr_yield);
    CHECK(cc_task_resume(&t) == cc_tr_end && t && !cc_task_current());
    CHECK(cc_task_ret() == 0x41 && value == 0x40);
    CHECK(cc_task_ended(retained) == CC_TRUE);
}


static cc_uintptr s_defer_trace;

static void test_stack_defer_init(void)
{
    static CC_ALIGN(16) cc_u8 mem[8192];
    s_defer_trace = 0;
    cc_task_func blk = CC_TASK(t)
    {
        CC_UNUSED(t, _);
        int fd = 5;
        CC_TSTACK_DEFER(s_defer_trace = s_defer_trace * 10 + (cc_uintptr)fd);
        CC_TSTACK_DEFER(s_defer_trace = s_defer_trace * 10 + 3);
        cc_tstack_exit(0x21);
    };

    cc_size size = cc_tstack_size(2048, blk);
    CHECK(size != 0 && size <= sizeof(mem));
    cc_task_t *retained = (size == 0) ? CC_NULL : cc_tstack_init(mem, size, blk);
    cc_task_t *t = retained;
    CHECK(retained);
    if (!retained)
    {
        return;
    }

    CHECK(cc_task_resume(&t) == cc_tr_end);
    CHECK(s_defer_trace == 35 && cc_task_ret() == 0x21); // LIFO: 3 runs first, then 5 -> 3*10+5
    CHECK(cc_task_ended(retained) == CC_TRUE);
}

#endif // CC_CFG_TASK_BLOCK
#endif // CC_CFG_TASK_STACKFUL

#if CC_CFG_TASK_CONV
static cc_tr_e nm_runner_body(cc_task_t *t, void *_, void *ctx)
{
    nm_ctx *c = (nm_ctx *)ctx;
    CC_BEGIN(t);
    CC_UNUSED(_);
    c->value++;
    CC_YIELD(t);
    c->value++;
    CC_END(t);
}

static void test_runner_init(void)
{
    static CC_ALIGN(16) cc_u8 ma[CC_TASK_SIZE(sizeof(nm_ctx))];
    static CC_ALIGN(16) cc_u8 mb[CC_TASK_SIZE(sizeof(nm_ctx))];
    static CC_ALIGN(16) cc_u8 storage[2048];
    nm_ctx ca = { 0 }, cb = { 10 };
    cc_task_t *a = cc_tconv_init(ma, sizeof(ma), nm_runner_body, &ca, sizeof(ca));
    cc_task_t *b = cc_tconv_init(mb, sizeof(mb), nm_runner_body, &cb, sizeof(cb));
    cc_size size = cc_runner_size(2);
    CHECK(size != 0 && size <= sizeof(storage));
    cc_task_t *runner = cc_runner_init_n(storage, size, 2, a, b);
    CHECK(runner == (cc_task_t *)storage);
    CHECK(a && b && runner);
    CHECK(a->ext && b->ext);

    cc_task_t *cur = runner;
    CHECK(cc_task_resume(&cur) == cc_tr_yield);
    CHECK(cc_task_resume(&cur) == cc_tr_yield);
    CHECK(cc_task_resume(&cur) == cc_tr_yield);
    CHECK(cc_task_resume(&cur) == cc_tr_end && cur && !cc_task_current());
    CHECK(CC_CTX(a, nm_ctx)->value == 2 && CC_CTX(b, nm_ctx)->value == 12);
    CHECK(cc_task_ended(a) == CC_TRUE && cc_task_ended(b) == CC_TRUE);
    CHECK(!a->ext && !b->ext);
    CHECK(cc_task_ended(runner) == CC_TRUE && !runner->ext);
}

static void test_runner_empty_add(void)
{
    static CC_ALIGN(16) cc_u8 ma[CC_TASK_SIZE(sizeof(nm_ctx))];
    static CC_ALIGN(16) cc_u8 mb[CC_TASK_SIZE(sizeof(nm_ctx))];
    static CC_ALIGN(16) cc_u8 mc[CC_TASK_SIZE(sizeof(nm_ctx))];
    static CC_ALIGN(16) cc_u8 storage[2048];
    nm_ctx ca = { 0 }, cb = { 10 }, cc = { 20 };
    cc_task_t *a = cc_tconv_init(ma, sizeof(ma), nm_runner_body, &ca, sizeof(ca));
    cc_task_t *b = cc_tconv_init(mb, sizeof(mb), nm_runner_body, &cb, sizeof(cb));
    cc_task_t *c = cc_tconv_init(mc, sizeof(mc), nm_runner_body, &cc, sizeof(cc));
    cc_task_t *runner = cc_runner_init_n(storage, cc_runner_size(2), 0);
    CHECK(a && b && c && runner);

    // Two inline nodes are available without an allocator; the third add must fail cleanly.
    CHECK(cc_runner_add(runner, a) == CC_TRUE);
    CHECK(cc_runner_add(runner, b) == CC_TRUE);
    CHECK(cc_runner_add(runner, c) == CC_FALSE);
    CHECK(a->ext && b->ext && !c->ext);

    cc_task_t *cur = runner;
    CHECK(cc_task_resume(&cur) == cc_tr_yield);
    CHECK(cc_task_resume(&cur) == cc_tr_yield);
    CHECK(cc_task_resume(&cur) == cc_tr_yield);
    CHECK(cc_task_resume(&cur) == cc_tr_end && cur && !cc_task_current());
    CHECK(CC_CTX(a, nm_ctx)->value == 2 && CC_CTX(b, nm_ctx)->value == 12);
    CHECK(CC_CTX(c, nm_ctx)->value == 20 && !cc_task_ended(c));
    CHECK(cc_task_ended(a) && cc_task_ended(b) && cc_task_ended(runner));
}

static cc_tr_e nm_abort_body(cc_task_t *t, void *_, void *ctx)
{
    nm_ctx *c = (nm_ctx *)ctx;
    CC_BEGIN(t);
    CC_UNUSED(_);
    CC_WAIT(t);
    c->value = 0x50; // normal continuation must be skipped
    CC_CATCH(t):
    c->value = 0x51;
    CC_END(t);
}

static void test_runner_abort(void)
{
    static CC_ALIGN(16) cc_u8 ma[CC_TASK_SIZE(sizeof(nm_ctx))];
    static CC_ALIGN(16) cc_u8 storage[2048];
    nm_ctx initial = { 0 };
    cc_task_t *a = cc_tconv_init(ma, sizeof(ma), nm_abort_body, &initial, sizeof(initial));
    cc_task_t *runner = cc_runner_init_n(storage, cc_runner_size(1), 1, a);
    CHECK(a && runner);

    cc_task_t *cur = runner;
    CHECK(cc_task_resume(&cur) == cc_tr_wait && cur == runner);
    cc_task_abort(runner);
    CHECK(cc_task_aborted(runner) == CC_TRUE && cc_task_aborted(a) == CC_TRUE);
    CHECK(CC_CTX(a, nm_ctx)->value == 0);

    cur = a; // wait member was already aborted and moved to ready
    CHECK(cc_task_resume(&cur) == cc_tr_end && cur && !cc_task_current());
    CHECK(cc_task_aborted(a) == CC_TRUE);
    CHECK(CC_CTX(a, nm_ctx)->value == 0x51);
    CHECK(cc_task_ended(a) == CC_TRUE && cc_task_ended(runner) == CC_TRUE);
    CHECK(!a->ext && !runner->ext);
}
#endif // CC_CFG_TASK_CONV

int main(void)
{
#if CC_CFG_TASK_BLOCK
    test_block_init();
#endif
#if CC_CFG_TASK_CONV
    test_conv_init();
    test_runner_init();
    test_runner_empty_add();
    test_runner_abort();
#endif
#if CC_CFG_TASK_STACKFUL
    test_stack_conv_init();
#if CC_CFG_TASK_BLOCK
    test_stack_block_init();
    test_stack_defer_init();
#endif
#endif

    return s_fail != 0;
}
