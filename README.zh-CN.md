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

输出：

```text
A: await B ...
B: c = 11
B: c = 12
A: B end, code = 12
```

这个例子里，协程 B 捕获变量 `c`，把当时的值复制进闭包，因此可以跨越 `CC_YIELD()` 继续使用；之后在外面把 `c` 改成 0，不会影响 B 里的副本。协程 A 通过 await 等待 B 结束，并取得 B 用 `CC_END(t, c)` 返回的值。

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
* async/await 调用风格，支持 yield、wait、transfer，以及可选的返回值（promise/future）
* 内存开销极小，无栈协程对象为 32 字节（LP64）/ 20 字节（ILP32），再加上实际捕获变量的大小
* 支持类似 throw/catch 的异常处理，以及外部 abort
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
clang -std=gnu11 -O2 -fblocks -Icc_task -Wuninitialized -Werror=uninitialized \
    -Wconditional-uninitialized -Werror=conditional-uninitialized your_app.c \
    cc_task/cc_task.c cc_task/cc_task_conv.c cc_task/cc_task_stackful.c cc_task/cc_port.c
```

如果使用 gcc 等其他编译器，需要用 `-DCC_CFG_TASK_BLOCK=0` 关闭闭包，或修改 `cc_config.h`。

```shell
gcc -std=gnu11 -O2 -DCC_CFG_TASK_BLOCK=0 -Icc_task -Wuninitialized -Werror=uninitialized \
    -Wconditional-uninitialized -Werror=conditional-uninitialized your_app.c \
    cc_task/cc_task.c cc_task/cc_task_conv.c cc_task/cc_task_stackful.c cc_task/cc_port.c
```

更多说明见[***平台适配和裁剪***](REFERENCE.zh-CN.md#%E5%B9%B3%E5%8F%B0%E9%80%82%E9%85%8D%E5%92%8C%E8%A3%81%E5%89%AA)。

为避免跨越恢复点误用栈变量，建议添加 `-Wuninitialized` 和 `-Wconditional-uninitialized` 和对应的`-Werror`。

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

`CC_EXIT(t[, ret])` 和 `CC_END(t[, ret])` 可以带一个可选参数，作为任务结束后的返回值，用来实现类似 promise 或 future 的语义。

`CC_AWAIT(t, child[, var])` 的第 3 个参数可选。子任务 `child` 结束后，它的返回值会写入 `var`。

`cc_task_ret()` 返回当前线程（thread local）上最近结束的任务的返回值。

## 任务并发

`cc_runner` 把多个任务组成一个任务组，在单线程内协作式并发运行。每次 resume runner 推进一个就绪任务；所有组内任务结束后，runner 才结束。

```c
cc_task_t *runner = cc_runner_new(a, b);
while (cc_task_resume(&runner) != cc_tr_end);
```

runner 也是一个任务，可以用 `CC_AWAIT(t, runner)` 等待整组结束。任务组尚未结束时，可以用 `cc_runner_add()` 动态添加任务。runner 可以嵌套，即可以把 runner 加入到另一个 runner 中。

runner 默认是 join-all 语义。调用 `cc_runner_set_join_any()` 切换成 join-any：只要有子任务结束，runner 就返回 `cc_tr_any`，调用方用 `cc_runner_get_any()` 取出该子任务的任务指针、结束值、完成序号以及是否已是最后一个。其余任务继续运行。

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

`cc_tr_any` 只表示有结果可取，不表示 runner 已经结束。**即使 `any.last` 为真（组内已无存活任务），runner 本身仍未结束**：`CC_AWAIT(t, runner)` 只是把这次完成当作一次正常返回交给 owner，owner 用 `cc_runner_get_any()` 取完结果后必须**再 await 一次**（手动驱动时再 `cc_task_resume()` 一次）让 runner 结束。

## 注意事项

* 普通栈变量无法跨越恢复点保留。建议编译时打开 `-Wuninitialized` 和 `-Wconditional-uninitialized`。
* 要跨恢复点保存的状态，用捕获变量，或放在普通函数任务的 `ctx` 里。不能捕获 `__block` 变量或 block。
* 不能捕获数组。可以把数组放进结构体，再捕获这个结构体。
* 捕获变量是只读的，写入要用 `$()`，例如 `for ($(i) = 0; i != 10; $(i)++)`。
* 捕获的是变量的**当前值**：之后在闭包外修改它，不会影响闭包里的副本。
* 无栈协程恢复用 switch-case 跳转实现，`CC_BEGIN()` 和 `CC_END()` 之间不能再写 switch-case。
* await 和 transfer 本质上是函数尾调用，建议至少使用 `-O1`，以保证尾调用优化；否则任务转移可能导致爆栈。

# 开源协议

cc_task 采用 [Apache License 2.0](LICENSE)，允许商用、修改、闭源集成和静态链接。下游项目分发包含本库的产品时，应遵守协议并保留 [NOTICE](NOTICE) 中的版权与归属说明。
