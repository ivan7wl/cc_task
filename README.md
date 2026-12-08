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

int main(void)
{
    int c = 10; // task_b captures c and uses it as task state
    cc_task_t *task_b = cc_task_new(CC_TASK(t)
    {
        CC_BEGIN(t);
        printf("B: c = %d\n", ++$(c));
        CC_YIELD(t);
        printf("B: c = %d\n", ++$(c));
        CC_END(t, c);
    });

    cc_task_t *task_a = cc_task_new(CC_TASK(t)
    {
        CC_BEGIN(t);
        printf("A: await B ...\n");

        cc_uintptr code;
        CC_AWAIT(t, task_b, code);
        printf("A: B end, code = %llu\n", (unsigned long long)code);
        CC_END(t);
    });

    c = 0; // modifying c does not change the copy captured by task_b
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

In this example, coroutine B captures variable `c` by copying its current value into a closure, so it can continue using `c` after `CC_YIELD()`. Setting `c` to 0 outside the coroutine later does not affect B's captured copy. Coroutine A awaits B's completion and obtains B's return value through `CC_END(t, c)`.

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
* Async/await-style programming with yield, wait, transfer, and optional return values (promise/future).
* Minimal memory overhead: a stackless task object occupies 32 bytes (LP64) or 20 bytes (ILP32), plus the captured variables.
* Supports throw/catch-style exception handling and external abort.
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
clang -std=gnu11 -O2 -fblocks -Icc_task -Wuninitialized -Werror=uninitialized \
    -Wconditional-uninitialized -Werror=conditional-uninitialized your_app.c \
    cc_task/cc_task.c cc_task/cc_task_conv.c cc_task/cc_task_stackful.c cc_task/cc_port.c
```

With GCC or another compiler, use `-DCC_CFG_TASK_BLOCK=0` to disable closures, or modify `cc_config.h`.

```shell
gcc -std=gnu11 -O2 -DCC_CFG_TASK_BLOCK=0 -Icc_task -Wuninitialized -Werror=uninitialized \
    -Wconditional-uninitialized -Werror=conditional-uninitialized your_app.c \
    cc_task/cc_task.c cc_task/cc_task_conv.c cc_task/cc_task_stackful.c cc_task/cc_port.c
```

See [***Platform Porting and Feature Trimming***](REFERENCE.md#platform-porting-and-feature-trimming) for details.

To catch accidental use of stack variables across suspension points, add `-Wuninitialized` and `-Wconditional-uninitialized`, together with their corresponding `-Werror` options.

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

`CC_EXIT(t[, ret])` and `CC_END(t[, ret])` accept an optional completion value, providing promise/future-like semantics.

The third argument of `CC_AWAIT(t, child[, var])` is optional. When `child` ends, its completion value is assigned to `var`.

`cc_task_ret()` returns the most recently completed task's value on the current thread (thread-local).

## Task Concurrency

`cc_runner` groups multiple tasks into a task group that runs cooperatively on a single thread. Each resume of the runner advances one ready task; the runner ends only after all tasks in the group have ended.

```c
cc_task_t *runner = cc_runner_new(a, b);
while (cc_task_resume(&runner) != cc_tr_end);
```

A runner is also a task, so `CC_AWAIT(t, runner)` can wait for the entire group to finish. While the group is still active, `cc_runner_add()` can dynamically add tasks. Runners can be nested: a runner can be added to another runner.

By default a runner has join-all semantics. Call `cc_runner_set_join_any()` to switch it to join-any: the runner then returns `cc_tr_any` as soon as one child task ends, and the caller reads that child's task pointer, end value, completion sequence and whether it was the last one with `cc_runner_get_any()`. The remaining tasks keep running.

```c
cc_runner_set_join_any(runner, CC_TRUE);

for (;;)
{
    cc_tr_e ret = cc_task_resume(&runner);
    if (ret == cc_tr_end)
    {
        break;
    }
    if (ret == cc_tr_any)
    {
        cc_runner_any_t any;
        cc_runner_get_any(runner, &any); // any.task, any.ret, any.seq, any.last
    }
}
```

`cc_tr_any` reports that a result is available; it does not mean the runner has ended. **Even when `any.last` is true (no live child remains), the runner itself has not ended**: `CC_AWAIT(t, runner)` only delivers that completion as a normal return, so after reading the result with `cc_runner_get_any()` the owner must **await again** (or call `cc_task_resume()` once more when driving the runner manually) to end the runner.

## Important Notes

* Plain stack variables cannot be preserved across suspension points. Enable `-Wuninitialized` and `-Wconditional-uninitialized` when compiling.
* Store state that must survive suspension in captured variables or in a conventional task's `ctx`. `__block` variables and blocks cannot be captured.
* Arrays cannot be captured directly. Put the array in a struct and capture the struct instead.
* Captured variables are read-only. Use `$()` for writes, for example `for ($(i) = 0; i != 10; $(i)++)`.
* A capture stores the variable's **current value**. Later changes outside the closure do not affect its captured copy.
* Stackless resumption is implemented with switch-case jumps, so do not write another switch-case between `CC_BEGIN()` and `CC_END()`.
* Await and transfer are fundamentally tail calls. Use at least `-O1` to ensure tail-call optimization; otherwise, task transfers may overflow the stack.

# License

cc_task is licensed under [Apache License 2.0](LICENSE), allowing commercial use, modification, closed-source integration, and static linking. Downstream projects distributing products containing this library must comply with the license and retain the copyright and attribution notices in [NOTICE](NOTICE).
