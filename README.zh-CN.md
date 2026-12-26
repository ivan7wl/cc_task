# cc_task：一条 CPU cache line 放得下的 C 语言协程，async/await 与闭包

[English](README.md) | **简体中文**

cc_task 给 C 语言带来 async/await 风格的协程和闭包。

无栈任务体可以是闭包（clang block）或普通函数指针；协程状态存在闭包捕获变量里，可以跨恢复点。典型任务不到 64B，一条 CPU cache line 就可以放下。

无栈和有栈协程可以混用。闭包任务体需要 clang `-fblocks`，普通函数体任何编译器都行；依赖极小，从常见操作系统到裸机都能跑。

适用于高性能、高并发、分布式、事件驱动、嵌入式等场景。

**接口参考：** 全部数据结构、宏和函数的说明见[开发参考手册](REFERENCE.zh-CN.md)（[English](REFERENCE.md)）。

# 示例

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

输出：

```text
A: await B ...
B: c = 11
B: c = 12
A: B end, code = 12
```

这个例子里，`task_b()` 创建协程 B，B 捕获参数 `c`，把当时的值复制进闭包，因此可以跨越 `CC_YIELD()` 继续使用；创建任务之后再把 `c` 改成 0，不会影响 B 里的副本。协程 A 通过 await 等待 B 结束，并取得 B 用 `CC_END(t, c)` 返回的值。

## TCP echo server / client

见 `examples/` 子目录中的 `echo.c`，是用 cc_task 实现的单线程多并发 TCP echo server / client，Linux 上由 `epoll` 驱动、macOS 上由 `kqueue` 驱动（`make -C examples`，然后 `./examples/echo server 9000`）。`echo.cpp` 是标准 C++20 coroutine 版本（构建为 `echo_cpp`），`echo.js` 是对应的使用 async/await 实现的 JavaScript 版本。两个原生版本的 client 都会在每条消息前写入 8 字节发送时间，并输出 min/avg/p50/p99/max 往返时延（`rtt:`），因此可以用同一套命令对比两种实现；JS client 未做改动，由于 server 只是原样回显字节，仍可互通。

### C 与 C++ 资源占用对比

以下为 Linux x86-64、Clang 16、`-O2` 下使用 `bench` 模式测得的对比。

| 指标 | C 服务端 | C++ 服务端 | C 客户端 | C++ 客户端 | C++ / C（服务端 / 客户端） |
|---|---:|---:|---:|---:|---:|
| 空闲 RSS | 960 KiB | 1,880 KiB | 960 KiB | 1,880 KiB | 1.96x / 1.96x |
| 64 B 每连接新增 RSS | 4.68 KiB | 5.25 KiB | 0.67 KiB | 1.29 KiB | 1.12x / 1.93x |
| 16 KiB 每连接新增 RSS | 16.49 KiB | 17.11 KiB | 16.59 KiB | 17.12 KiB | 1.04x / 1.03x |
| 64 B、1024 连接总 RSS | 5.62 MiB | 7.09 MiB | 1.61 MiB | 3.13 MiB | 1.26x / 1.94x |
| 16 KiB、1024 连接总 RSS | 17.43 MiB | 18.95 MiB | 17.53 MiB | 18.96 MiB | 1.09x / 1.08x |
| 每 64 B 消息用户态指令数 | 401 | 593 | 439 | 979 | 1.48x / 2.23x |
| 每 16 KiB 消息用户态指令数 | 721 | 778 | 518 | 1,166 | 1.08x / 2.25x |

### C 与 C++ 往返时延（RTT）对比

与上表同一台机器（Linux x86-64，Clang 16，两个版本都用 `-O2`），`bench` 模式，取 15 次运行的中位数。C 测试均开启 `CC_CFG_RUNTIME_CHK`（参数校验等运行时检查），关掉它预计性能会更好。

| 场景 | C：吞吐 | C：p50 RTT | C：p99 RTT | C++：吞吐 | C++：p50 RTT | C++：p99 RTT |
|---|---:|---:|---:|---:|---:|---:|
| 1 连接，64 B，2000 轮 | 3.8 MiB/s | 15.6 µs | 21.5 µs | 3.8 MiB/s | 15.6 µs | 22.5 µs |
| 1 连接，16 KiB，1000 轮 | 632 MiB/s | 24.1 µs | 30.7 µs | 631 MiB/s | 24.1 µs | 31.2 µs |
| 100 连接，1 KiB，500 轮 | 177 MiB/s | 540.7 µs | 1.05 ms | 175 MiB/s | 540.7 µs | 1.08 ms |
| 1000 连接，64 B，200 轮 | 11.7 MiB/s | 5.11 ms | 6.29 ms | 11.5 MiB/s | 5.11 ms | 6.55 ms |
| 1000 连接，16 KiB，50 轮 | 1047 MiB/s | 14.42 ms | 15.99 ms | 1035 MiB/s | 14.42 ms | 16.78 ms |

# 特点

* 支持无栈协程和有栈协程
* 任务体可以是 C 语言闭包（clang blocks），也可以是普通函数
* async/await 调用风格，支持 yield、wait、transfer、任务返回值，以及可多等待者的单次完成 future
* 内存开销极小，无栈协程对象为 32 字节（LP64）/ 20 字节（ILP32），再加上实际捕获变量的大小
* 支持类似 throw/catch/finally 的异常处理，以及外部 abort
* 依赖极少，不包含标准库头文件；库函数只依赖 malloc 等，可替换或裁剪

# 支持平台

有栈协程使用架构相关汇编指令切换上下文，编译时自动识别目标平台，目前支持以下平台：

* x86_64：SysV（Linux、macOS、BSD）、Windows x64，不支持 CET 影子栈
* i386：SysV cdecl（Linux、BSD）、Windows i386，不支持 CET 影子栈
* AArch64：AAPCS64（Linux、Android、macOS、裸机），不支持 Arm GCS
* ARM32：AAPCS（Linux、Android、裸机）的 ARM 和 Thumb-2
* Thumb-1：Cortex-M0 / M0+ / M23（裸机）
* RISC-V：RV64、RV32、RV32E（Linux、裸机）

`CC_CFG_TASK_STACKFUL=0` 关掉有栈协程，可以支持所有平台。无栈协程只要求 LP64 或 ILP32（含 Windows LLP64）。

# 快速开始

把 `cc_task/` 子目录放进工程，include `cc_task.h` 即可。

```c
#include "cc_task.h"
```

## 编译配置

建议使用 clang 编译，因为 clang 支持 blocks 闭包（`-fblocks`）。

```shell
clang -std=gnu11 -O2 -fblocks -DCC_CFG_RUNNER=0 -Icc_task -Wuninitialized -Werror=uninitialized \
    -Wconditional-uninitialized -Werror=conditional-uninitialized your_app.c \
    cc_task/cc_task.c cc_task/cc_task_conv.c cc_task/cc_task_stackful.c \
    cc_task/cc_future.c cc_task/cc_port.c
```

如果使用 gcc 等其他编译器，需要用 `-DCC_CFG_TASK_BLOCK=0` 关闭闭包，或修改 `cc_config.h`。

```shell
gcc -std=gnu11 -O2 -DCC_CFG_TASK_BLOCK=0 -DCC_CFG_RUNNER=0 -Icc_task -Wuninitialized -Werror=uninitialized \
    your_app.c cc_task/cc_task.c cc_task/cc_task_conv.c cc_task/cc_task_stackful.c \
    cc_task/cc_future.c cc_task/cc_port.c
```

更多说明见[***平台适配和裁剪***](REFERENCE.zh-CN.md#%E5%B9%B3%E5%8F%B0%E9%80%82%E9%85%8D%E5%92%8C%E8%A3%81%E5%89%AA)。

为避免跨越恢复点误用栈变量，建议添加 `-Wuninitialized` 和对应的 `-Werror`。使用 Clang 时还应添加 `-Wconditional-uninitialized` 和 `-Werror=conditional-uninitialized`；GCC 不支持这两个 Clang 专有参数。

```c
CC_BEGIN(t);    // on resume, jump to the last resume point; n = 10 may be skipped
int n = 10;
CC_YIELD(t);    // save the resume point and return; stack variable n is discarded
some_use_of(n); // using n after resume is a compiler error
CC_END(t);
```

## 任务类型选择

| 类型 | 创建接口 | 状态保存方式 | 挂起位置 | 编译要求 |
|---|---|---|---|---|
| 闭包无栈任务 | `cc_task_new()` | `CC_TASK()` 捕获变量 | 任务体内，使用无栈原语 | clang，`-fblocks` |
| 普通函数无栈任务 | `cc_tconv_new()` | `cc_tconv_new()` 提供的 `ctx` | 任务体内，使用无栈原语 | 无额外要求 |
| 有栈任务 | `cc_tstack_new()` | 独立栈，另可带捕获区或 `ctx` | 任意函数调用深度 | 目标架构须支持 `cc_swap`（见[***平台适配和裁剪***](REFERENCE.zh-CN.md#%E5%B9%B3%E5%8F%B0%E9%80%82%E9%85%8D%E5%92%8C%E8%A3%81%E5%89%AA)） |

## 创建任务

创建任务有 `new`（`cc_task_new()` 等）和 `init`（`cc_task_init()` 等）两种接口。

* `new`：内部调用 `CC_PORT_MALLOC()` 分配任务内存，任务结束后自动释放
* `init`：由调用者提供任务内存，任务结束后不会自动释放

可以替换 `CC_PORT_MALLOC`、`CC_PORT_FREE` 宏，用来自定义内存分配和释放。

如果系统不支持动态内存分配，可以关闭 `CC_CFG_USE_MALLOC`，只使用 `init` 接口。

## 运行任务

用 `cc_task_resume(&t)` 推动任务 `*t`，返回值是这次的运行状态。`cc_tr_end` 表示任务链结束且无后继，此时 `*t` 是最终结束的任务，可能已自动释放，不能解引用。返回 `cc_tr_yield` 或 `cc_tr_wait` 时，再次调用从恢复点继续。

```c
CC_INLINE cc_tr_e cc_task_resume(CC_INOUT cc_task_t **t);
```

参数 `t` 是二级指针，既是输入也是输出。任务是链式的，在运行中可能 transfer 或 await 到其他任务，接下来要继续推动的可能已经不是原来的任务。

## 任务返回值

`CC_EXIT(t[, ret])` 和 `CC_END(t[, ret])` 可以带一个可选参数，作为任务结束后的返回值，用来实现类似 promise 或 future 的语义。`CC_END(t, value)` 只有在正常流程或 abort 流程实际执行到 `CC_END` 时才会写入结束值，详见[***`CC_END` 结束值赋值规则***](REFERENCE.zh-CN.md#cc_end-结束值赋值规则)。

`CC_AWAIT(t, child[, var])` 的第 3 个参数可选。子任务 `child` 结束后，它的返回值会写入 `var`。

`cc_task_ret()` 返回当前线程（thread local）上最近结束的任务的返回值。

## Future

`cc_future_t` 是可 await 的单次完成对象，表示一个在未来完成的异步结果。消费端支持多个任务异步等待，生产端支持 resolve/abort。

无栈任务通过 `CC_FUTURE_AWAIT()` 等待，有栈任务使用 `cc_tstack_await()`。无栈任务需要指定 `cc_waiter_t`，一般将 waiter 放在任务上下文中。

```c
static cc_future_t s_future; // pending，等待链首次使用时自动初始化

cc_task_t *future_demo(void)
{
    cc_waiter_t waiter = { 0 };
    return cc_task_new(CC_TASK(t)
    {
        cc_uintptr value = 0; // 栈变量只在 await 返回后使用，无需跨恢复点保存
        CC_BEGIN(t);
        CC_FUTURE_AWAIT(t, &s_future, &$(waiter), value);
        CC_END(t, value);
    });
}
```

`CC_FUTURE_AWAIT()` 的第 4 个参数可选，用于接收 future 的值。

`cc_future_resolve()/cc_future_abort()` 会摘除所有等待任务并依次交给 `cb(task, arg)` 决定何时以及如何恢复：可直接传入默认回调 `cc_future_wake` 同步恢复，传入 `cc_runner_wake` 将 runner 内的等待任务放回就绪队列，或传入自定义回调推入事件循环队列。已完成或已 abort 的 future 用 `cc_future_reset()` 复位后可重新使用。

future 不提供锁或跨线程调度。请在同一个协作式执行上下文中使用；跨线程或中断唤醒需要由上层完成同步。

## 任务并发

`cc_runner` 把多个任务组成一个任务组，在单线程内协作式并发运行。每次 resume runner 推进一个就绪任务；所有组内任务结束后，runner 才结束。

```c
cc_task_t *runner = cc_runner_new(a, b);
while (cc_task_resume(&runner) != cc_tr_end);
```

runner 也是一个任务，可以用 `CC_AWAIT(t, runner)` 等待整组结束。可以先创建空 runner，任务组尚未结束时再用 `cc_runner_add()` 动态添加任务。runner 可以嵌套，即可以把 runner 加入到另一个 runner 中。

runner 默认是 join-all 语义。调用 `cc_runner_set_join_any(runner, &any)` 切换成 join-any：每当有子任务结束，runner 都会把该子任务信息写入 `any`；非最后一个任务结束时返回 `cc_tr_any`，最后一个任务结束时写完 `any`（`any.last == CC_TRUE`）并直接返回 `cc_tr_end` 结束 runner。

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

在无栈协程里使用 `CC_AWAIT(t, runner)` 驱动 join-any 时，传给 `cc_runner_set_join_any()` 的 `cc_runner_any_t` 必须跨恢复点存活（例如捕获变量或 `ctx` 成员）；最后一个子任务结束写入 `any.last == CC_TRUE` 时 runner 已随之结束，无需再额外 await。

## 注意事项

* 普通栈变量无法跨越恢复点保留。建议编译时打开 `-Wuninitialized`；使用 Clang 时再打开 `-Wconditional-uninitialized`。
* 要跨恢复点保存的状态，用捕获变量，或放在普通函数任务的 `ctx` 里。不能捕获 `__block` 变量或 block。
* 不能捕获数组。可以把数组放进结构体，再捕获这个结构体。
* 捕获变量是只读的，写入要用 `$()`，例如 `for ($(i) = 0; i != 10; $(i)++)`。
* 捕获的是变量的**当前值**：之后在闭包外修改它，不会影响闭包里的副本。
* 无栈协程恢复用 switch-case 跳转实现，`CC_BEGIN()` 和 `CC_END()` 之间不能再写 switch-case。
* await 和 transfer 本质上是函数尾调用，建议至少使用 `-O1`，以保证尾调用优化；否则任务转移可能导致爆栈。

# cc_task 的设计

cc_task 的设计原则是极致轻量，效率第一，0抽象开销，接口简洁，符合直觉，通过组合实现功能扩展。

cc_task 的主要接口只有 `new/init` , `resume` 等几个，核心代码只有几十行；无栈协程对象复用 clang blocks 闭包对象，控制头在64位和32位平台下只有 32/20 字节，大部分场景中整个协程的所有上下文能塞进单条 CPU cache line 中；协程控制流转移就是1次函数指针尾调用和返回。内存占用和指令分发都压榨到了物理极限。

cc_task 通过统一的 `cc_task_t` 对象接口，实现了无栈闭包协程，无栈函数指针协程，有栈协程，并发协程组（`cc_runner`）。使用者通过统一的 `resume` 或 `await` 调用即可。

cc_task 的有栈协程、future、并发协程组等功能都是独立的模块，可以组合使用，不用时可以裁剪。平台依赖接口也可以覆写或裁剪。比如创建协程的 `new` 接口依赖 `malloc/free`，可以覆写为自己实现的 task pool 接口，进一步提升性能；也可以通过 `CC_CFG_USE_MALLOC` 关掉内存分配依赖，只使用 `init` 接口，适用于裸机等资源受限场景。

## 任务对象与生命周期

cc_task 的协程任务为 `cc_task_t` 对象，无论是无栈闭包任务，无栈函数指针任务，有栈协程任务（闭包，指针），还是 runner 并发任务组，所有的任务都是 `cc_task_t`；任务的所有上下文都保存在 `cc_task_t` 中，有栈协程的栈也在里面。

任务创建有 `new` 和 `init` 2种接口，前者创建任务时1次分配任务需要的内存，任务结束后自动释放。后者使用调用者提供的内存创建任务，不依赖内存分配接口。

外部可以 resume 任务，即推动任务运转，直到返回 `cc_tr_end`，任务生命周期结束，自动释放资源（ `init` 接口创建的任务不会自动释放）。一个任务可以 await 子任务，类似 JavaScript, C# 等高级语言中的 async/await，子任务结束后，父任务继续运行。

任务支持可选的结束值，类似 promise/future 的语义。

任务支持结构化取消 (abort) 和清理，`CC_THROW_ON` 可以抛出异常并跳转到 `CC_CATCH`，`CC_FINALLY` 则提供正常完成和 abort 都会执行的公共清理；外部也可以通过 `cc_task_abort()` 取消任务，再次 resume 时运行对应的清理逻辑。

## 闭包与函数指针

无栈协程的痛点是栈变量无法跨协程恢复点使用，写协程时需要谨慎区分需要跨恢复点的状态变量和其他栈变量，手动进行上下文管理，代码繁杂而且容易出错。

闭包的好处是自动上下文。所有的上下文变量，由编译器自动捕获和提升到闭包中，cc_task 再将闭包转移到堆内存上，这些变量就可以跨协程恢复点使用了，而且使用起来就像普通栈变量一样自然。以 `examples/echo.c` 中 echo 服务器发送数据为例：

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

`send` 系统调用发送数据，但是发送可能失败，也可能只发送了部分数据，协程要 wait，等下次 socket 就绪时继续；`fd`, `buf`, `len`, `off` 等变量记录了已经发送的数据的上下文状态，下次协程恢复时要从上层的位置继续。

从这个例子可以看出闭包的方便之处，代码中不需要显式管理这些上下文状态，直接自然的使用就可以了。

作为对照，使用普通函数指针和 `cc_tconv_init` 的等价实现如下：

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

可以看出，使用函数指针需要手动定义并维护每个 task 的上下文，而闭包就更加简洁自然。但在底层，这2个版本是完全等价的，闭包只是编译器提供的“语法糖”。

## 本地续体

本地续体 (local continuation, lc) 用于在无栈协程中保存程序恢复点。*set* 操作保存程序当前位置到 lc，*resume* 操作跳转到 lc 之前保存的位置继续运行。

在 C 语言中，lc 一般可以通过 switch-case 跳转实现，例如 *protothreads*，*set* 通过宏 `__LINE__` 把当前行号保存在 lc 中，同时用当前行号设置一个 `case` 标签；*resume* 就是 `switch` 跳转，根据 lc 保存的值，跳转到对应的行号 `case` 处。这样就实现了一个协程保存当前位置（恢复点）并返回，下次调用时直接跳到恢复点继续运行。

cc_task 的 lc 在 protothreads 的基础上做了进一步优化，通过 `__COUNTER__` 宏生成文件级递增标签，在每个函数中定义枚举常量作为起始值，每个协程的函数体中使用与起始值的相对差，生成 0, 1, 2, ... 的递增序列作为 `case` 标签。每个函数的 lc 都是从0开始的递增序列，编译器可以生成更紧密的跳转表和更高效的分支指令，同时 lc 的存储空间可以进一步压缩至 1 byte。

cc_task 通过对本地续体的极致优化，进一步压榨了内存和运行开销。

## 控制流转移

cc_task 的控制流转移就是函数指针的尾调用。与 lc 保存恢复点组合，就实现了对称转移 (trans)，await，exec 等控制流。尾调用优化保证了协程在转移时，栈是平衡的，不会增加；await 可以有任意多级，不会爆栈，cc_task 会把控制流平坦化形成一条任务链。

```
[A] await [B]:
[A] --(trans)--> [B]; [B] yield, ...; [B] end; [B] --(trans)--> [A]; [A] continue;
```

`cc_task_resume(cc_task_t **t)` 就是推动这条任务链的接口。调用者每次调用 `cc_task_resume` 推动任务链运转，直到最后一个任务结束，返回 `cc_tr_end`；参数 `t` 是一个二级指针，做输入时是要推动的任务，返回时会把任务链中的当前任务输出到 `t` 中，调用者下次继续推动 `t` 指向的新任务。

如上图中，任务 A await B，`cc_task_resume(A)` 后，A 保存 lc，直接尾调用 B，B yield，`cc_task_resume(A)` 返回，此时参数 `t` 指向的任务已经更新为了 B；继续调用 `cc_task_resume(B)`，B 结束后会转移回 A，A 从保存的 lc 处继续运行。

## 有栈协程

无栈协程在闭包的帮助下，使用起来已经很接近有栈协程了；但是无栈协程的问题是，只能在协程顶层中返回和恢复，如果协程 A 调用了普通函数 B，想要在 B 中 yield 返回，那么就必须把 B 也改造为协程，然后写成 A await B 的形式；这也就是其他语言中经常提到的 async 传染性。

有栈协程解决了这个问题，可以在函数调用的任意深度返回并恢复；但是代价是，每个协程都需要独立的栈，切换时需要保存和恢复很多 CPU 寄存器，存储空间和指令开销与无栈协程相比，都大了几个数量级。因此有栈协程适用于性能不敏感，或者快速适配遗留代码的场景。

cc_task 的有栈协程使用与无栈协程统一的 `cc_task_t` 任务抽象，调用者使用时无需关心任务是有栈协程还是无栈协程。有栈协程和无栈协程也能无缝互相转移。

## 并发任务组

针对任务的并发，cc_task 没有实现调度器，而是通过 runner 提供了一个并发任务组，且 runner 自身也是一个可 await 的 `cc_task_t` 任务，与普通协程统一。

resume 或 await runner，可以推动组内的任务轮流运转。runner 可以嵌套级联，即 runner 组内的任务可以是另一个 runner 任务组，形成一颗任务树。abort runner 会 abort 整棵树中的所有任务。

当组内某个任务处于 wait 状态等待外部事件时，`cc_runner_wake()` 会把它追加到 runner 的就绪队尾，但不会立即执行；调用方随后再通过 `cc_task_resume()` 或 `cc_task_schedule()` 驱动顶层 runner。需要立唤醒并运行 wait 的任务时，可直接对任务调用 `cc_task_resume()`。直接 resume 会把任务链头更新为顶层 runner。

runner 默认是 join-all 模式，即组内所有的任务全部结束后，runner 才结束自身。也支持 join-any 模式，调用方传入 `cc_runner_any_t` 输出槽，组内每有任务结束就会写入结果：非最后一个任务返回 `cc_tr_any`，最后一个任务写完结果后直接结束 runner 并返回 `cc_tr_end`。

## cc_list 侵入式链表

cc_list 是一个侵入式双向链表实现。与经典的 Linux 内核 list_head 相比，cc_list 的指针直接指向链表的外层容器，遍历时无需再通过 `container_of` 反推容器；在头节点的处理上，cc_list 使用 *shadow container* 作为头节点，头节点只需要链表节点实体，不需要整个容器。

```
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

# 开源协议

cc_task 采用 [Apache License 2.0](LICENSE)，允许商用、修改、闭源集成和静态链接。下游项目分发包含本库的产品时，应遵守协议并保留 [NOTICE](NOTICE) 中的版权与归属说明。
