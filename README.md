# cc_task: C coroutines that fit in a single CPU cache line, with async/await and closures

**English** | [简体中文](README.zh-CN.md)

cc_task brings async/await-style coroutines and closures to C.

A stackless task body can be a closure (a clang block) or a plain function pointer; the state is kept in the closure, so it survives suspension points. A typical task is under 64 bytes — one CPU cache line.

Stackless and stackful coroutines are supported side by side and can be mixed in one program. Closure bodies need clang `-fblocks`, plain function bodies any compiler; dependencies are minimal, from common OSes down to bare metal.

It suits high-performance, highly concurrent, distributed, event-driven, and embedded applications.

**API reference:** every type, macro, and function is documented in the [Development Reference Manual](REFERENCE.md) ([简体中文](REFERENCE.zh-CN.md)).

# Example

```c
#include "cc_task.h"
#include <stdio.h>

cc_task_t *task_b(int c) // c is captured and used as task state
{
    cc_task_t *task = cc_task_new(CC_TASK(t)
    {
        CC_BEGIN(t);
        printf("B: c = %d\n", ++$(c));
        CC_YIELD(t);
        printf("B: c = %d\n", ++$(c));
        CC_END(t, c);
    });

    c = 0; // modifying c does not change the copy captured by the task
    return task;
}

int main(void)
{
    cc_task_t *task_a = cc_task_new(CC_TASK(t)
    {
        CC_BEGIN(t);
        printf("A: await B ...\n");

        cc_uintptr code;
        CC_AWAIT(t, task_b(10), code);
        printf("A: B end, code = %llu\n", (unsigned long long)code);
        CC_END(t);
    });

    while (cc_task_resume(&task_a) != cc_tr_end);
    return 0;
}
```

Output:

```text
A: await B ...
B: c = 11
B: c = 12
A: B end, code = 12
```

In this example, `task_b()` creates coroutine B, which captures the parameter `c` by copying its current value into a closure, so it can continue using `c` after `CC_YIELD()`. Setting `c` to 0 after the task is created does not affect B's captured copy. Coroutine A awaits B's completion and obtains B's return value through `CC_END(t, c)`.

## TCP echo server / client

See `echo.c` in the `examples/` subdirectory for a single-threaded, highly concurrent TCP echo server/client implemented with cc_task, driven by `epoll` on Linux or `kqueue` on macOS (`make -C examples`, then `./examples/echo server 9000`). `echo.cpp` is the standard C++20 coroutine variant (built as `echo_cpp`), and `echo.js` is the corresponding JavaScript implementation using async/await. Both native clients stamp every message with an 8-byte send time and print min/avg/p50/p99/max round-trip times (`rtt:`), so the two implementations can be compared with identical commands; the JavaScript client is unchanged and still interoperates, because the server only echoes bytes.

### C and C++ resource comparison

Measured on Linux x86-64 with Clang 16 at `-O2`, using `bench` mode.

| Metric | C server | C++ server | C client | C++ client | C++ / C (server / client) |
|---|---:|---:|---:|---:|---:|
| Idle RSS | 960 KiB | 1,880 KiB | 960 KiB | 1,880 KiB | 1.96x / 1.96x |
| Added RSS per connection, 64 B | 4.68 KiB | 5.25 KiB | 0.67 KiB | 1.29 KiB | 1.12x / 1.93x |
| Added RSS per connection, 16 KiB | 16.49 KiB | 17.11 KiB | 16.59 KiB | 17.12 KiB | 1.04x / 1.03x |
| Total RSS at 1024 connections, 64 B | 5.62 MiB | 7.09 MiB | 1.61 MiB | 3.13 MiB | 1.26x / 1.94x |
| Total RSS at 1024 connections, 16 KiB | 17.43 MiB | 18.95 MiB | 17.53 MiB | 18.96 MiB | 1.09x / 1.08x |
| User-mode instructions per 64 B message | 401 | 593 | 439 | 979 | 1.48x / 2.23x |
| User-mode instructions per 16 KiB message | 721 | 778 | 518 | 1,166 | 1.08x / 2.25x |

### C and C++ round-trip time comparison

Same machine as above (Linux x86-64, Clang 16, `-O2` for both versions), `bench` mode, median of 15 runs. All runs of C keep `CC_CFG_RUNTIME_CHK` on (argument validation and other runtime sanity checks); turning it off is expected to improve performance further.

| Scenario | C: throughput | C: p50 RTT | C: p99 RTT | C++: throughput | C++: p50 RTT | C++: p99 RTT |
|---|---:|---:|---:|---:|---:|---:|
| 1 connection, 64 B, 2000 rounds | 3.8 MiB/s | 15.6 µs | 21.5 µs | 3.8 MiB/s | 15.6 µs | 22.5 µs |
| 1 connection, 16 KiB, 1000 rounds | 632 MiB/s | 24.1 µs | 30.7 µs | 631 MiB/s | 24.1 µs | 31.2 µs |
| 100 connections, 1 KiB, 500 rounds | 177 MiB/s | 540.7 µs | 1.05 ms | 175 MiB/s | 540.7 µs | 1.08 ms |
| 1000 connections, 64 B, 200 rounds | 11.7 MiB/s | 5.11 ms | 6.29 ms | 11.5 MiB/s | 5.11 ms | 6.55 ms |
| 1000 connections, 16 KiB, 50 rounds | 1047 MiB/s | 14.42 ms | 15.99 ms | 1035 MiB/s | 14.42 ms | 16.78 ms |

# Features

* Supports both stackless and stackful coroutines.
* Task bodies can be C closures (clang blocks) or ordinary functions.
* Async/await-style programming with yield, wait, transfer, task return values, and single-shot futures that support multiple waiters.
* Minimal memory overhead: a stackless task object occupies 32 bytes (LP64) or 20 bytes (ILP32), plus the captured variables.
* Supports throw/catch/finally-style exception handling and external abort.
* Minimal dependencies: no standard library headers are required, and library functions depend only on facilities such as malloc, which can be replaced or trimmed.

# Supported Platforms

Stackful coroutines use architecture-specific assembly to switch contexts. The target platform is detected automatically at compile time. The following platforms are currently supported:

* x86_64: SysV (Linux, macOS, BSD), Windows x64; CET shadow stacks are not supported.
* i386: SysV cdecl (Linux, BSD), Windows i386; CET shadow stacks are not supported.
* AArch64: AAPCS64 (Linux, Android, macOS, bare metal); Arm GCS is not supported.
* ARM32: AAPCS (Linux, Android, bare metal), in both ARM and Thumb-2 modes.
* Thumb-1: Cortex-M0 / M0+ / M23 (bare metal).
* RISC-V: RV64, RV32, RV32E (Linux, bare metal).

Set `CC_CFG_TASK_STACKFUL=0` to disable stackful coroutines and support all platforms. Stackless coroutines require only LP64 or ILP32 (including Windows LLP64).

# Getting Started

Place the `cc_task/` subdirectory in your project and include `cc_task.h`.

```c
#include "cc_task.h"
```

## Build Configuration

Clang is recommended because it supports blocks (`-fblocks`).

```shell
clang -std=gnu11 -O2 -fblocks -DCC_CFG_RUNNER=0 -Icc_task -Wuninitialized -Werror=uninitialized \
    -Wconditional-uninitialized -Werror=conditional-uninitialized your_app.c \
    cc_task/cc_task.c cc_task/cc_task_conv.c cc_task/cc_task_stackful.c \
    cc_task/cc_future.c cc_task/cc_port.c
```

With GCC or another compiler, use `-DCC_CFG_TASK_BLOCK=0` to disable closures, or modify `cc_config.h`.

```shell
gcc -std=gnu11 -O2 -DCC_CFG_TASK_BLOCK=0 -DCC_CFG_RUNNER=0 -Icc_task -Wuninitialized -Werror=uninitialized \
    your_app.c cc_task/cc_task.c cc_task/cc_task_conv.c cc_task/cc_task_stackful.c \
    cc_task/cc_future.c cc_task/cc_port.c
```

See [***Platform Porting and Feature Trimming***](REFERENCE.md#platform-porting-and-feature-trimming) for details.

To catch accidental use of stack variables across suspension points, enable `-Wuninitialized` and its corresponding `-Werror` option. With Clang, also enable `-Wconditional-uninitialized` and `-Werror=conditional-uninitialized`; GCC does not support these Clang-specific options.

```c
CC_BEGIN(t);    // on resume, jump to the last resume point; n = 10 may be skipped
int n = 10;
CC_YIELD(t);    // save the resume point and return; stack variable n is discarded
some_use_of(n); // using n after resume is a compiler error
CC_END(t);
```

## Choosing a Task Type

| Scenario | Recommended interface |
| --- | --- |
| Want simple code and automatic variable capture | `CC_TASK` closure task |
| Cannot use clang blocks, or need to manage context explicitly | `cc_tconv` conventional task |
| Need to suspend inside an ordinary function call chain | `cc_tstack` stackful task |

## Creating Tasks

Tasks are created through the `new` (`cc_task_new()` etc.) and `init` (`cc_task_init()` etc.) interfaces.

* `new` allocates task memory with `CC_PORT_MALLOC()` and releases it when the task ends
* `init` takes caller-provided memory and does not release it when the task ends

`CC_PORT_MALLOC` / `CC_PORT_FREE` can be replaced to customize allocation and deallocation.

If dynamic allocation is unavailable, disable `CC_CFG_USE_MALLOC` and use only the `init` interfaces.

## Running Tasks

Use `cc_task_resume(&t)` to drive task `*t`. The return value reports the result of this run. `cc_tr_end` means the task chain has ended with no continuation, and `*t` is the final ended task that may be automatically freed. Do not dereference such a pointer. On `cc_tr_yield` or `cc_tr_wait`, calling it again resumes from the saved point.

```c
CC_INLINE cc_tr_e cc_task_resume(CC_INOUT cc_task_t **t);
```

The `t` parameter is a pointer-to-pointer used for both input and output. Tasks form chains and may transfer or await other tasks while running, so the next task to drive may no longer be the original one.

## Task Return Values

`CC_EXIT(t[, ret])` and `CC_END(t[, ret])` accept an optional completion value, providing promise/future-like semantics. `CC_END(t, value)` assigns only when normal or abort execution actually reaches `CC_END`; see [***`CC_END` completion-value assignment rules***](REFERENCE.md#cc_end-completion-value-assignment-rules).

The third argument of `CC_AWAIT(t, child[, var])` is optional. When `child` ends, its completion value is assigned to `var`.

`cc_task_ret()` returns the most recently completed task's value on the current thread (thread-local).

## Future

`cc_future_t` is an awaitable single-shot completion object that represents an asynchronous result completed later. The consumer side lets multiple tasks wait asynchronously, and the producer side supports resolve/abort.

Stackless tasks wait with `CC_FUTURE_AWAIT()`; stackful tasks use `cc_tstack_await()`. A stackless task must provide a `cc_waiter_t`, usually kept in the task context.

```c
static cc_future_t s_future; // pending; the waiter list is initialized on first use

cc_task_t *future_demo(void)
{
    cc_waiter_t waiter = { 0 };
    return cc_task_new(CC_TASK(t)
    {
        cc_uintptr value = 0; // used only after await returns, no need to survive a resume point
        CC_BEGIN(t);
        CC_FUTURE_AWAIT(t, &s_future, &$(waiter), value);
        CC_END(t, value);
    });
}
```

The fourth argument of `CC_FUTURE_AWAIT()` is optional and receives the future's value.

`cc_future_resolve()/cc_future_abort()` unlink all waiting tasks and pass each ready task to `cb(task, arg)` so the caller decides when and how to resume it: pass the default `cc_future_wake` for synchronous resume, `cc_runner_wake` to move waiting runner tasks back to the ready queue, or a custom callback to push onto an event-loop queue. A future that is done or aborted can be reset with `cc_future_reset()` and reused.

Futures provide no locking or cross-thread scheduling. Use them within the same cooperative execution context; waking from another thread or an interrupt requires synchronization provided by the caller.

## Task Concurrency

`cc_runner` groups multiple tasks into a task group that runs cooperatively on a single thread. Each resume of the runner advances one ready task; the runner ends only after all tasks in the group have ended.

```c
cc_task_t *runner = cc_runner_new(a, b);
while (cc_task_resume(&runner) != cc_tr_end);
```

A runner is also a task, so `CC_AWAIT(t, runner)` can wait for the entire group to finish. An empty runner can be created first, and while the group is still active `cc_runner_add()` can dynamically add tasks. Runners can be nested: a runner can be added to another runner.

By default a runner has join-all semantics. Call `cc_runner_set_join_any(runner, &any)` to switch it to join-any: each time a child task ends, the runner writes that child's task pointer, end value, completion sequence, and whether it was the last one into `any`. Non-last completions return `cc_tr_any`; the last completion writes `any` with `any.last == CC_TRUE` and ends the runner directly with `cc_tr_end`.

```c
cc_runner_any_t any;
cc_runner_set_join_any(runner, &any);

for (;;)
{
    cc_tr_e ret = cc_task_resume(&runner);
    if (ret == cc_tr_any || ret == cc_tr_end)
    {
        // use any.task, any.ret, any.seq, any.last
    }
    if (ret == cc_tr_end)
    {
        break;
    }
}
```

When driving join-any with `CC_AWAIT(t, runner)` from a stackless coroutine, the `cc_runner_any_t` passed to `cc_runner_set_join_any()` must survive suspension (for example, as a captured variable or a `ctx` member); once `any.last == CC_TRUE`, the runner has already ended and no extra await is needed.

## Important Notes

* Plain stack variables cannot be preserved across suspension points. Enable `-Wuninitialized`; with Clang, also enable `-Wconditional-uninitialized`.
* Store state that must survive suspension in captured variables or in a conventional task's `ctx`. `__block` variables and blocks cannot be captured.
* Arrays cannot be captured directly. Put the array in a struct and capture the struct instead.
* Captured variables are read-only. Use `$()` for writes, for example `for ($(i) = 0; i != 10; $(i)++)`.
* A capture stores the variable's **current value**. Later changes outside the closure do not affect its captured copy.
* Stackless resumption is implemented with switch-case jumps, so do not write another switch-case between `CC_BEGIN()` and `CC_END()`.
* Await and transfer are fundamentally tail calls. Use at least `-O1` to ensure tail-call optimization; otherwise, task transfers may overflow the stack.

# The Design of cc_task

cc_task is designed to be extremely lightweight and efficiency-first: zero abstraction overhead, a small and intuitive interface, and functionality extended through composition.

The main interface consists of just a few calls such as `new/init` and `resume`, and the core code is only a few dozen lines. A stackless coroutine object reuses the clang blocks closure object: its control header is only 32/20 bytes on 64-bit/32-bit platforms, and in most cases the entire coroutine, context included, fits into a single CPU cache line. Control-flow transfer is one indirect tail call and return. Memory usage and instruction dispatch are pushed to their physical limits.

Through the uniform `cc_task_t` object interface, cc_task implements stackless closure coroutines, stackless function-pointer coroutines, stackful coroutines, and concurrent task groups (`cc_runner`). Users drive all of them with the same `resume` or `await` calls.

Features such as stackful coroutines, futures, and concurrent task groups are independent modules that can be composed and trimmed away when unused. Platform-dependent interfaces can likewise be overridden or trimmed. For example, the `new` task-creation interfaces depend on `malloc/free`; they can be overridden with a custom task pool for even better performance, or `CC_CFG_USE_MALLOC` can remove the allocation dependency entirely so that only the `init` interfaces remain, which suits bare metal and other resource-constrained targets.

## Task Objects and Lifecycle

Every cc_task coroutine is a `cc_task_t` object: stackless closure tasks, stackless function-pointer tasks, stackful tasks (closure or function pointer), and runner task groups are all `cc_task_t`. All of a task's context is stored in its `cc_task_t` — including the stack of a stackful coroutine.

Tasks are created through two kinds of interfaces, `new` and `init`. The former allocates all the memory a task needs in a single allocation and frees it automatically when the task ends. The latter creates the task on caller-provided memory and does not depend on any allocation interface.

External code resumes a task to drive it until `cc_tr_end` is returned, at which point the task's lifecycle ends and its resources are released automatically (tasks created with `init` are not freed automatically). A task can await a child task, much like async/await in higher-level languages such as JavaScript and C#; when the child ends, the parent continues running.

Tasks support an optional completion value, with promise/future-like semantics.

Tasks also support structured cancellation (abort) and cleanup. `CC_THROW_ON` raises an exception and jumps to `CC_CATCH`; `CC_FINALLY` provides shared cleanup for both normal completion and abort. External code can likewise cancel a task with `cc_task_abort()`, and the next resume runs the cleanup logic.

## Closures and Function Pointers

The pain point of stackless coroutines is that stack variables cannot be used across suspension points. Writing one means carefully distinguishing state that must survive suspension from other stack variables and managing that context by hand, which is tedious and error-prone.

The benefit of closures is automatic context. The compiler captures and promotes all context variables into the closure, and cc_task then moves the closure into heap memory, so those variables survive suspension points while remaining as natural to use as ordinary stack variables. Take sending data in the echo server from `examples/echo.c` as an example:

```c
static cc_task_t *make_write(void *mem, int fd, const void *buf, size_t len)
{
    cc_size off = 0;
    cc_task_t *task = cc_task_init(mem, 64, CC_TASK(t)
    {
        CC_BEGIN(t);
        while (off < len) {
            cc_intptr n = (cc_intptr)send(fd, (const unsigned char *)buf + off, len - off, SEND_FLAGS);
            if (n > 0) {
                $(off) += (cc_size)n;
                continue;
            }
            if (n < 0 && errno == EINTR)
                continue;
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
                arm(fd, t, IO_WRITE);
                CC_WAIT(t);
                continue;
            }
            break;
        }
        CC_END(t, off == len);
    });

    if (task == NULL)
        die("cc_task_init 64");
    return task;
}
```

The `send` system call may fail or send only part of the data, so the coroutine waits until the socket is ready again. Variables such as `fd`, `buf`, `len`, and `off` record the context of the data sent so far, and the next resume continues from where it left off.

This example shows the convenience of closures: there is no need to manage the context state explicitly; the code simply uses it naturally.

For comparison, here is the equivalent implementation with a plain function pointer and `cc_tconv_init`:

```c
typedef struct
{
    const unsigned char *buf;
    cc_size len;
    cc_size off;
    int fd;
} write_conv_ctx;

static cc_tr_e write_conv_body(cc_task_t *t, void *_, void *ctx)
{
    write_conv_ctx *c = (write_conv_ctx *)ctx;

    CC_BEGIN(t);
    while (c->off < c->len) {
        cc_intptr n = (cc_intptr)send(c->fd, c->buf + c->off, c->len - c->off, SEND_FLAGS);
        if (n > 0) {
            c->off += (cc_size)n;
            continue;
        }
        if (n < 0 && errno == EINTR)
            continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            arm(c->fd, t, IO_WRITE);
            CC_WAIT(t);
            continue;
        }
        break;
    }
    CC_END(t, c->off == c->len);
}

static cc_task_t *make_write_conv(void *mem, int fd, const void *buf, size_t len)
{
    write_conv_ctx ctx = { (const unsigned char *)buf, (cc_size)len, 0, fd };
    cc_task_t *task = cc_tconv_init(mem, 64, write_conv_body, &ctx, sizeof(ctx));

    if (task == NULL)
        die("cc_tconv_init 64");
    return task;
}
```

As shown, a function pointer requires defining and maintaining each task's context by hand, while a closure is much more concise and natural. Underneath, however, the two versions are completely equivalent: the closure is just "syntactic sugar" provided by the compiler.

## Local Continuations

A local continuation (lc) saves the program's resume point in a stackless coroutine. The *set* operation saves the current position into the lc, and *resume* jumps to the position previously saved in the lc and continues running.

In C, an lc is usually implemented with switch-case jumps, as in *protothreads*: *set* stores the current line number into the lc through the `__LINE__` macro and also uses that line number for a `case` label, while *resume* is the `switch` jump that dispatches on the saved lc value to the `case` of the corresponding line. This lets a coroutine save its current position (the resume point) and return, then jump straight back to that resume point on the next call.

cc_task's lc optimizes this further on top of protothreads. The `__COUNTER__` macro generates file-level increasing labels, an enum constant defined in each function serves as the starting value, and the coroutine body uses the relative difference from that start to produce an increasing sequence 0, 1, 2, ... as `case` labels. Because every function's lc is an increasing sequence starting at 0, the compiler can generate denser jump tables and more efficient branch instructions, and the lc's storage can be further compressed to 1 byte.

Through this extreme optimization of local continuations, cc_task squeezes memory and runtime overhead even further.

## Control-Flow Transfer

Control-flow transfer in cc_task is simply a tail call through a function pointer. Combined with the resume points saved in the lc, this implements symmetric transfer (trans), await, exec, and other control flows. Tail-call optimization keeps the stack balanced during transfers so that it does not grow: await can nest to any depth without overflowing the stack, because cc_task flattens the control flow into a task chain.

```text
[A] await [B]:
[A] --(trans)--> [B]; [B] yield, ...; [B] end; [B] --(trans)--> [A]; [A] continue;
```

`cc_task_resume(cc_task_t **t)` is the interface that drives this chain. Each call advances the chain until the last task ends and returns `cc_tr_end`. The parameter `t` is a pointer-to-pointer: on input it is the task to drive, and on return the chain's current task is written back into `t`, so the caller's next call keeps driving the new task pointed to by `t`.

In the diagram above, task A awaits B. After `cc_task_resume(A)`, A saves its lc and tail-calls B; when B yields, `cc_task_resume(A)` returns, and by then the task stored in `t` has been updated to B. Continuing with `cc_task_resume(B)`, B eventually ends and transfers back to A, which resumes from its saved lc.

## Stackful Coroutines

With the help of closures, stackless coroutines already feel close to stackful ones, but they can only return and resume at the top level of the coroutine body. If coroutine A calls an ordinary function B and B needs to yield, B must itself be rewritten as a coroutine and written as A awaiting B — what other languages often call the async contagion problem.

Stackful coroutines solve this: they can return and resume at any function-call depth. The cost is that each coroutine needs its own stack, and switching has to save and restore many CPU registers, so both storage and instruction overhead are orders of magnitude higher than for stackless coroutines. Stackful coroutines therefore suit performance-insensitive code or quickly adapting legacy code.

cc_task's stackful coroutines share the same `cc_task_t` abstraction as stackless ones, so callers need not care whether a task is stackful or stackless. Stackful and stackless coroutines can also transfer to each other seamlessly.

## Concurrent Task Groups

For task concurrency, cc_task does not implement a scheduler. Instead, the runner provides a concurrent task group, and a runner is itself an awaitable `cc_task_t`, unified with ordinary coroutines.

Resuming or awaiting a runner drives the tasks in the group in turn. Runners can be nested — a group member can be another runner — forming a task tree, and aborting a runner aborts every task in the whole tree.

When a task in the group is waiting for an external event, `cc_runner_wake()` appends it to the runner's ready tail without running it immediately; the caller later drives the top-level runner with `cc_task_resume()` or `cc_task_schedule()`. To wake and run a waiting task immediately, call `cc_task_resume()` directly on it instead. Direct resume updates `*t` to the top-level runner.

A runner is join-all by default: it ends only after every task in the group has ended. It also supports join-any mode: the caller provides a `cc_runner_any_t` output slot, and each child completion writes into it — returning `cc_tr_any` for non-last completions and ending directly with `cc_tr_end` on the last completion.

## The cc_list Intrusive Linked List

cc_list is an intrusive doubly linked list. Compared with the classic Linux kernel `list_head`, cc_list's pointers point directly at the outer containers of the list, so traversal never needs `container_of` to recover the container. For the head node, cc_list uses a *shadow container*: the head needs only the list-node entity, not a whole container.

```text
┌─────────────────────────────────────────────┐
└►........... ┌─►┌─────────┐ ┌─►┌─────────┐   │
  :  shadow : │  │container│ │  │container│   │
  :         : │  │         │ │  │         │   │
  :         : │  │         │ │  │         │   │
  ├─────────┤ │  ├─────────┤ │  ├─────────┤   │
  │   head  ├─┘  │   node  │─┘  │   node  │───┘
  ├─────────┤    ├─────────┤    ├─────────┤
  ...........    └─────────┘    └─────────┘
```

# License

cc_task is licensed under [Apache License 2.0](LICENSE), allowing commercial use, modification, closed-source integration, and static linking. Downstream projects distributing products containing this library must comply with the license and retain the copyright and attribution notices in [NOTICE](NOTICE).
