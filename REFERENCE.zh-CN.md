# 开发参考手册

[English](REFERENCE.md) | **简体中文**

cc_task 的完整 API 参考：数据结构、主要接口、控制原语、future、传统任务与有栈任务、任务并发，以及平台适配和裁剪。概览、示例、编译配置和注意事项见 [README](README.zh-CN.md)。

## 数据结构

### `cc_tr_e`

每次**恢复**任务的返回值，指示了任务的状态。

```c
typedef enum _cc_tr_e
{
    cc_tr_end   = 0,    // task finished, including after an abort
    cc_tr_yield = 1,    // task yielded, resumable
    cc_tr_wait  = 2,    // task wants to be resumed later
    cc_tr_trans = 3,    // used for stackful task trans
    cc_tr_any   = 4,    // runner: a child completion is pending
    cc_tr_error = 5,    // operation rejected, the task is unchanged
} cc_tr_e;
```

| 值 | 含义 |
|---|---|
| `cc_tr_end` | 任务链结束 (end或abort)，且无后继。`*t` 是最终结束的任务，可能已自动释放。 |
| `cc_tr_yield` | 主动让出，可继续恢复 |
| `cc_tr_wait` | 挂起等待，由调用方决定何时恢复 |
| `cc_tr_trans` | 有栈任务转移时在内部使用，外部调用方通常看不到 |
| `cc_tr_any` | 有一笔子任务完成结果已写入 `cc_runner_set_join_any()` 提供的 `cc_runner_any_t` |
| `cc_tr_error` | 操作被拒绝，任务保持原样。例如 `exec` 的参数不满足要求 |

### `cc_task_t`

表示一个任务对象，可以是无栈闭包任务，无栈普通函数指针任务，或者有栈任务。头部按 clang block 字面量排布，所以闭包任务可以直接把 `cc_task_t` 当作 block 调用，捕获变量落在末尾的 `ctx` 里。头部大小是 LP64 下 32 字节，ILP32 下 20 字节。

```c
typedef struct _cc_task_t
{
    struct _cc_task_t *next;    // parent task, resume when ends
    cc_lc_t    lc;              // continuation label
    cc_u16     ctx_size;        // allocated ctx capacity in bytes
    cc_u32     flags;           // cc_tf_e
    void     (*fn)(void);       // block invoke slot, never called directly
    void       *ext;            // extension context, preserves the block descriptor slot
    cc_u8      ctx[];           // user/captured ctx storage
} cc_task_t;
```

| 字段 | 作用 |
|---|---|
| `next` | 后继任务。本任务结束时恢复它；没有后继时任务链结束 |
| `lc` | 恢复点。`0` 是入口，`CC_LC_ABORT`（`0xFFFD`）表示已请求 abort，`CC_LC_FINALLY`（`0xFFFE`）是正常流程转入 finally 的内部状态，`CC_LC_DONE`（`0xFFFF`）表示已结束。 |
| `ctx_size` | `ctx` 大小，单位字节，最大 65535。捕获变量或传统任务中指定的 `ctx` 上下文大小。 |
| `flags` | `cc_tf_abort`：已请求 abort。`cc_tf_retain`：调用方提供的内存，结束时不释放。`cc_tf_stackful`：有栈任务标记。`cc_tf_runner`：runner 标记 |
| `fn` | 保留给 block 的 invoke 槽，调用方不要直接写入 |
| `ext` | 通用扩展上下文；没有库扩展占用时为 NULL |
| `ctx` | 柔性数组，实际大小为 `ctx_size`。是捕获变量或传统任务的上下文。传统任务中可以用 `CC_CTX(t, type)` 访问 |

### 任务存储与上下文对齐

任务对象的基址必须同时满足 `cc_task_t` 和尾随 `ctx` 中数据的最高对齐要求。该要求适用于闭包任务和传统函数任务，包括调用方提供存储的 `*_init()` 接口，以及覆写 `CC_PORT_MALLOC()` 后的 `*_new()` 接口。

无栈任务的默认布局中，`ctx` 紧跟任务头：LP64 的任务头为 32 字节（8字节对齐），`ctx` 默认为 8 字节对齐；ILP32 的任务头为 20 字节（4字节对齐），`ctx` 默认为 4 字节对齐。

闭包任务的捕获区 `ctx` 由编译器排布并由库原样复制，因此任务基址必须满足所有捕获变量的最高对齐要求；比如 LP64 下捕获要求 16 字节对齐的类型时，任务基址也必须按 16 字节对齐；ILP32 下 `cc_u64`、`double` 等类型可能按目标 ABI 要求 8 字节对齐，此时任务基址同样必须满足该要求，并且由于 ILP32 的任务头是 20 字节，编译器会在 `ctx` 中插入 padding，以保证捕获的变量满足对齐要求。

传统函数任务的调用方还必须保证 `ctx` 中各字段相对任务基址的偏移满足字段自身的对齐要求。若字段需要高于默认值的 alignment，需要显式排布字段、插入 padding，并提供足够对齐的任务基址。`CC_CTX()` 不会替调用方完成这些调整。

以 ILP32 中需要 8 字节对齐的 `stamp` 为例：任务基址必须按 8 字节对齐；任务头为 20 字节，所以还需要在 `stamp` 前插入 4 字节 `pad`。结构体使用 packed 属性，避免编译器再按自然对齐插入不同的 padding：

```c
typedef struct __attribute__((packed))
{
    cc_u32 pad;     // 任务偏移 20
    cc_u64 stamp;   // 任务偏移 24
} ctx_t;
```

### `cc_lc_t`

无栈任务的恢复点类型。和 *protothread* 一样，用 `switch` / `case` 实现局部续延 (lc: local continuation)：`CC_LC_RESUME()` 通过 switch 跳转到 lc 标识的 case 处。

protothread 的 lc 保存的是行号。它的主要问题是**不连续**，各个 case 标签的值可能非常离散，导致编译器不好做优化；此外还受源码位置限制，行号超过 65535 就放不进 16 位容器。

`cc_lc_t` 的创新点是用连续递增的 `__COUNTER__` 做编号，每个函数都有自己的起点，lc 保存当前位置到函数起点的偏移。因此每个函数都是从 `0`（入口）单独递增编号，每个 case 标签的值是上一个的值+1，跟它在文件里的位置无关。16 位里 `0xFFFD`（`CC_LC_ABORT`）、`0xFFFE`（`CC_LC_FINALLY`）和 `0xFFFF`（`CC_LC_DONE`）保留给 abort、finally 分派和结束，可用编号到 `0xFFFC`，编译期会检查有没有超。实际上，一个函数内部的协程状态基本不会超过255，因此 lc 容器甚至可以压缩到 8 位大小。

### `cc_port_task_slot_t`

存储当前任务信息的槽位，每个线程一份，同时放着当前任务和最近一次结束值。用线程局部存储：

```c
typedef struct _cc_port_task_slot_t
{
    cc_task_t *current;    // task currently running on this thread
    cc_uintptr ret;        // last end value saved on this thread
} cc_port_task_slot_t;

CC_PORT_THREAD_LOCAL cc_port_task_slot_t cc_port_task_slot_default;
```

`CC_PORT_THREAD_LOCAL` 在 C 里是 `_Thread_local`，在 C++ 里是 `thread_local`。每个线程各有各的槽，一个线程的 `cc_task_resume()` / `cc_task_ret()` 不会看到另一个线程的任务或结束值。

没有线程局部存储的环境，可以定义 `CC_PORT_THREAD_LOCAL` 为空，并重写 `CC_PORT_TASK_SLOT()` 等相关接口。

| 字段 | 作用 |
|---|---|
| `current` | 当前正在运行的任务；没有任务在跑时为 `NULL` |
| `ret` | `CC_END(t, value)`、`CC_EXIT(t, value)`、`cc_tstack_exit(value)` 中指定的可选的任务返回值。通过 `cc_task_ret()` 获取；注意该值有时效性，每次有任务结束时会被覆盖 |

### `cc_future_t` / `cc_waiter_t`

`cc_future_t` 是单次完成对象，任务 await future 时，通过 `cc_waiter_t` 关联到 future，待 future resolve/abort 时恢复。多个任务可以 await 同一个 future。

future 和 waiter 可以静态定义，定义时需用 `{ 0 }` 初始化。future 和已链接 waiter 的存储必须保持有效，直到 resolve/abort 自动摘链，或调用方显式 `cc_future_unlink()`。

## 主要接口

`#include "cc_task.h"` 即可使用本节接口。闭包相关接口在 `CC_CFG_TASK_BLOCK=1` 时声明，并且需要 clang `-fblocks`。`cc_task_new()` 还要求 `CC_CFG_USE_MALLOC=1`。

***控制原语***、***传统任务***和***有栈任务***分别见后面各节。

### `CC_TASK`

```c
#define CC_TASK(t)    ^cc_tr_e (cc_task_t *t, void *_)
```

构造一个闭包任务体，传给 `cc_task_new()`、`cc_task_init()` 或 `cc_task_exec()`。参数 `t` 是当前任务，`_` 为保留参数。

`CC_BEGIN(t)` 不必放在任务体第一行。写在它前面的局部变量，每次进入都会先定义并赋值，然后再跳到恢复点，所以每个恢复点都能用。这些赋值每次进入都会做。可恢复的代码放在 `CC_BEGIN(t)` 和 `CC_END(t)` 之间。

闭包按值捕获外面的变量；不能捕获 `__block` 变量、其他 block，也不能直接捕获数组。需要捕获数组时，可以把数组定义到结构体中，捕获结构体变量。

```c
int step = 0; // captured; changes survive resume points
cc_task_t *task = cc_task_new(CC_TASK(t)
{
    int base = 10; // assigned on every entry, usable at every resume point

    CC_BEGIN(t);
    printf("%d %d\n", base, ++$(step)); // 10 1
    CC_YIELD(t);
    printf("%d %d\n", base, ++$(step)); // 10 2
    CC_END(t);
});
```

### `$(var)`

```c
#define $(var)    (*(__typeof__(&(var)))(&(var)))
```

写闭包里的捕获变量。捕获变量本身是只读的，读直接用变量名，写才用 `$()`，例如 `for ($(i) = 0; i != 10; $(i)++)`。

### `cc_task_size`

```c
cc_size cc_task_size(cc_task_func blk);
```

返回装下闭包任务 `blk` 所需的字节数。捕获不支持（`__block` 或 block）或捕获区大于 65535 字节时返回 `0`。

`cc_task_init()` 的 `size` 不能小于这个值。

### `cc_task_new`

```c
cc_task_t *cc_task_new(cc_task_func blk);
```

分配并返回一个新任务，不立即运行。失败返回 `NULL`，原因与 `cc_task_size()` 返回 `0` 相同，或者 `CC_PORT_MALLOC()` 失败。

任务生命周期结束时库会自动释放内存。如果覆写了 `CC_PORT_MALLOC()`（例如改用内存池），返回地址除满足 `cc_task_t` 对齐外，还必须满足闭包内所有捕获变量的最大对齐要求（例如 ILP32 下捕获 `cc_u64`/`double` 需 8 字节对齐，LP64 下捕获 16 字节对齐类型需 16 字节对齐）。

### `cc_task_init`

```c
cc_task_t *cc_task_init(void *mem, cc_size size, cc_task_func blk);
```

在调用方提供的 `mem` 上初始化任务，不立即运行。成功时返回值就是 `mem`。`size` 小于 `cc_task_size(blk)`，或捕获不支持、过大时，返回 `NULL`，`mem` 不会被改写。

`mem` 在任务整个使用期间必须保持有效，除按 `cc_task_t` 对齐外，还必须满足闭包内所有捕获变量的最大对齐要求（因为库按原样复制编译器生成的捕获区布局，捕获区内部的对齐填充依赖任务基址对齐）。内存完全由调用方管理，任务生命周期结束时不释放内存。

### `cc_task_exec`

```c
cc_tr_e cc_task_exec(cc_task_func blk);
```

在当前无栈任务上换一套闭包任务体，并立刻运行，返回新任务体的 `cc_tr_e`。只能在当前无栈任务体里调用，成功后原任务体必须立刻 `return` 这个结果。不分配新的任务对象，而是复用当前任务已有的内存空间。

以下情况返回 `cc_tr_error`，并且不修改当前任务：

- 当前任务是有栈任务
- 捕获不支持或大于 65535 字节
- 新捕获区大于当前任务现有的 `ctx` 容量

### `cc_task_resume`

```c
cc_tr_e cc_task_resume(cc_task_t **t);
```

协程的**恢复**操作，即推动 `*t` 运行：第一次从入口进入，之后从上次的恢复点继续，直到任务挂起 (yield, wait)，或这条任务链结束。

返回值是这次的运行状态 `cc_tr_e`。`cc_tr_end` 表示任务链结束且无后继，此时 `*t` 是最终结束的任务，可能已自动释放。有后继时不会把 `cc_tr_end` 交回调用方，而是接着运行 `next`。`cc_tr_yield` 或 `cc_tr_wait` 表示还停在恢复点上，再次调用从那里继续。

`t` 是二级指针，既做输入也做输出。transfer 或 await 之后，`*t` 会改成当前应继续推动的任务。不要传入 `NULL`，也不要对已经自动释放的任务调用。这个返回值不是 `CC_END()` 保存的结束值。

在任务体里要推动另一条任务链时，用 `cc_task_resume_nested()`。

### `cc_task_resume_nested`

```c
cc_tr_e cc_task_resume_nested(cc_task_t **t);
```

在正在运行的任务体里恢复 `*t`。语义与 `cc_task_resume()` 相同；返回前会把 current 槽恢复成进入前的外层任务，因此外层的 `cc_task_resume()` 仍能拿到自己的链头。

### `cc_task_schedule`

```c
cc_tr_e cc_task_schedule(cc_task_t **t, cc_size max_steps);
```

在返回值为 `cc_tr_yield` 时连续推动 `*t` 运行，直到返回非 `cc_tr_yield`（如 `cc_tr_wait`、`cc_tr_any`、`cc_tr_end`）或达到 `max_steps` 步为止；`max_steps == 0` 表示不限制步数。内部调用 `cc_task_resume_nested()`，`*t` 的更新规则与 `cc_task_resume()` 相同。

### `cc_task_abort`

```c
void cc_task_abort(cc_task_t *t);
```

标记一个尚未结束的挂起任务，让它在下次 `cc_task_resume()` 时跳转到 `CC_CATCH():`；没有 `CC_CATCH():` 时跳转到 `CC_FINALLY():`。已结束的任务（`lc` 已是完成状态）不做任何事。两个标签都没有时，任务直接结束。

无栈任务要中止自己，用 `CC_THROW_ON()`，不要在正在运行的任务体里调用 `cc_task_abort()`。

有栈任务没有 `CC_CATCH():` 和 `CC_FINALLY():`，`cc_task_abort()` 标记一个挂起任务后，下次恢复时，挂起点 `cc_tstack_yield()`、`cc_tstack_wait()`、`cc_tstack_trans()` 返回 `CC_FALSE`；任务体由此可以判断该任务已被abort，并做对应的清理，比如 `goto cleanup;`。有栈任务要中止自己，不需要调用 `cc_task_abort()`，直接 `goto` 运行清理代码并返回 `cc_tr_end` 就行了。

父任务 await 子任务时，abort 父任务不会沿 await 链向下传播到子任务。任务链场景下，只能 abort 并 resume 最近一次 `cc_task_resume()` 返回的那个任务，也就是当前链头，不能 abort 正在 await 的父任务。

### `cc_task_ret`

```c
cc_uintptr cc_task_ret(void);
```

返回当前线程最近一次保存的任务结束值。任务中通过 `CC_END(t[, value])`、`CC_EXIT(t[, value])` 写入结束值。`value` 是可选参数，不带 `value` 时不改它，表示任务结束值是 `void`。`cc_task_ret()` 类似 `errno`，要在任务结束后马上读取。

### `cc_task_current`

```c
cc_task_t *cc_task_current(void);
```

返回当前线程正在运行的任务；没有任务在跑时返回 `NULL`。

### `cc_task_ended`

```c
cc_bool cc_task_ended(cc_task_t *t);
```

`t` 已经结束返回 `CC_TRUE`，否则返回 `CC_FALSE`。不能传入已自动释放的指针。`cc_task_init()` 的任务结束后指针仍然有效，可以查询。

### `cc_task_aborted`

```c
cc_bool cc_task_aborted(cc_task_t *t);
```

已经对 `t` 请求过 abort 时返回 `CC_TRUE`，否则返回 `CC_FALSE`。`cc_task_exec()` 成功替换任务体后，这个标记会被清掉。

### `cc_task_clear_abort`

```c
void cc_task_clear_abort(cc_task_t *t);
```

清除当前正在运行的任务 `t` 上的 abort 标记（并在 `lc` 为 `CC_LC_ABORT` 时将其复位）。`t` 必须是 `cc_task_current()`。用于在无栈任务的 `CC_CATCH` 或有栈任务的恢复路径中捕获并消化 abort：任务结束时不再向父任务传播 abort，后续也可以继续正常挂起。

### `CC_TASK_SIZE`

```c
#define CC_TASK_SIZE(n)    (CC_OFFSETOF(cc_task_t, ctx) + (cc_size)(n))
```

计算带 `n` 字节捕获区或用户 `ctx` 的任务对象大小。`n` 是 `ctx` 的字节数，不是任务总长。

### `CC_CTX`

```c
#define CC_CTX(t, type)    ((type *)(t)->ctx)
```

把任务的 `ctx` 转成 `type *`。普通函数任务用它访问自己的上下文。对齐是 LP64 下 8 字节，ILP32 下 4 字节。

## 控制原语

控制原语是 `cc_primitive.h` 里用宏定义的一些协程操作，可在无栈任务体里使用，可用于闭包任务和普通函数任务。有栈协程需要使用 `cc_tstack_*` 的函数接口。

### `CC_BEGIN`

```c
CC_BEGIN(t);
```

协程任务体代码块开始，跳转到之前保存的恢复点。示例见 `CC_TASK()`。

`CC_BEGIN()` 本质是 switch-case 跳转语句，因此 `CC_BEGIN()` 到 `CC_END()` 之间不能再写 switch-case。

### `CC_END`

```c
CC_END(t);
CC_END(t, value);
```

协程任务体代码块结束，并写入可选的任务结束值。`value` 不指定时任务结束值为 `void`。返回值可以通过 `cc_task_ret()` 读取。`CC_END(t, value)` 是否赋值，见下一节。

`CC_END()` 后如果有后继任务，会尾调用运行后继（参见[***注意事项***](README.zh-CN.md#%E6%B3%A8%E6%84%8F%E4%BA%8B%E9%A1%B9)章节），否则返回 `cc_tr_end` 给调用 `cc_task_resume()` 的调用者。

### `CC_END` 结束值赋值规则

`CC_END(t, value)` 只有在正常流程或 abort 流程实际执行到 `CC_END` 时才会写入结束值：

| 任务体组合 | 正常流程 | abort 流程 |
|---|---|---|
| 无 `CC_CATCH`，无 `CC_FINALLY` | 运行到 `CC_END`，赋值 | 直接结束，不经过 `CC_END`，不赋值 |
| 仅 `CC_CATCH` | 运行到 `CC_CATCH` 后结束，不赋值 | 跳到 `CC_CATCH`，再运行到 `CC_END`，赋值 |
| 有 `CC_FINALLY` | 跳到 `CC_FINALLY`，再运行到 `CC_END`，赋值 | 跳到 `CC_FINALLY`，再运行到 `CC_END`，赋值 |

仅有 `CC_CATCH`、没有 `CC_FINALLY` 时，正常结束如需指定结束值，在到达 `CC_CATCH` 之前手动 `CC_EXIT(t, value)`。`CC_EXIT` 立刻结束，不走上面的 `CC_END` 路径。

### `CC_EXIT`

```c
CC_EXIT(t);
CC_EXIT(t, value);
```

立刻结束，可以在任务体代码块中间任意位置使用，结束值的规则和 `CC_END` 相同。它不会进入 `CC_FINALLY`。需要提前结束但仍走 `CC_FINALLY` 时，用 `CC_FINALIZE()`。

### `CC_FINALIZE`

```c
CC_FINALIZE(t);
```

提前结束当前任务，并进入 `CC_FINALLY():`。没有 `CC_FINALLY():` 时，效果与走到不带结束值的 `CC_END()` 相同。`CC_FINALIZE()` 不带结束值；有 `CC_FINALLY` 时，结束值由随后的 `CC_END` 决定。`CC_EXIT()` 不会进入 `CC_FINALLY():`。

### `CC_YIELD`

```c
CC_YIELD(t);
```

保存恢复点，向 `cc_task_resume()` 返回 `cc_tr_yield`。下次再调用 `cc_task_resume()` 时从恢复点继续运行。适用于主动出让时间片，先让其他任务运行的场景。

### `CC_WAIT`

```c
CC_WAIT(t);
```

与 `CC_YIELD()` 类似，只是返回的是 `cc_tr_wait`。适用于异步等待场景，协程提交操作并等待完成，在操作完成时调用者通过 `cc_task_resume()` 唤醒协程继续运行。

```c
CC_BEGIN(t);
uart_tx_start(buf, len);     // submit io
CC_WAIT(t);                  // on tx done, call cc_task_resume() to wake this task
CC_END(t, uart_tx_nbytes());
```

### `CC_YIELD_UNTIL`

```c
CC_YIELD_UNTIL(t, cond);
```

`cond` 为假就 `CC_YIELD()`，适用于非阻塞轮询某个条件。

### `CC_YIELD_WHILE`

```c
CC_YIELD_WHILE(t, cond);
```

`cond` 为真就 `CC_YIELD()`。

### `CC_TRANS`

```c
CC_TRANS(t, next);
```

协程的对称迁移：暂停并保存当前任务的恢复点，迁移到 `next` 继续运行。

迁移是直接尾调用 `next`，不会返回到 `cc_task_resume()` 的调用者，参见[***注意事项***](README.zh-CN.md#%E6%B3%A8%E6%84%8F%E4%BA%8B%E9%A1%B9)章节。

### `CC_AWAIT`

```c
CC_AWAIT(t, child);
CC_AWAIT(t, child, var);
```

协程的 await 操作：先保存当前任务的恢复点，迁移到 `child`，等 `child` 生命周期结束后，迁移回当前任务继续运行。

`var` 是可选参数，可用于接收 `child` 任务的结束值。

`child` 是 abort 结束的话，会导致父任务也被 abort。

迁移是直接尾调用 `next`，不会返回到 `cc_task_resume()` 的调用者，参见[***注意事项***](README.zh-CN.md#%E6%B3%A8%E6%84%8F%E4%BA%8B%E9%A1%B9)章节。

```c
cc_uintptr got;
CC_AWAIT(t, cc_task_new(CC_TASK(t)
{
    CC_BEGIN(t);
    CC_YIELD_UNTIL(t, uart_rx_ready());
    CC_END(t, uart_rx_byte());
}), got);
```

### `CC_THROW_ON`

```c
CC_THROW_ON(t, cond);
```

抛出”异常“：`cond` 为真时，当前无栈任务中止自己，跳到 `CC_CATCH():`；没有 `CC_CATCH():` 时跳到 `CC_FINALLY():`。两个标签都没有就直接结束。参见 `cc_task_abort()`。

### `CC_CATCH`

```c
CC_CATCH(t):
```

承接”异常“：写在可选的 `CC_FINALLY` 和 `CC_END` 前面。注意冒号不能省掉。`CC_CATCH():` 之后是 abort 处理流程。结束值规则见[***`CC_END` 结束值赋值规则***](#cc_end-结束值赋值规则)。参见 `cc_task_abort()`。

### `CC_FINALLY`

```c
CC_FINALLY(t):
```

正常完成和 abort 都执行后面的代码。写在可选的 `CC_CATCH` 后面、`CC_END` 前面，注意冒号不能省掉。

同时有两个标签时，abort 先执行 `CC_CATCH`，再自然落入 `CC_FINALLY`；正常完成跳过 CATCH 代码，只执行 `CC_FINALLY`。没有 `CC_CATCH` 时，正常完成和 abort 都直接进入 `CC_FINALLY`。一个任务体最多写一个 `CC_FINALLY`。

清理代码不能再次挂起或迁移。`CC_EXIT` 和直接 `return` 不会进入 `CC_FINALLY`。提前结束但仍要走公共清理时，用 `CC_FINALIZE()`。结束值规则见[***`CC_END` 结束值赋值规则***](#cc_end-结束值赋值规则)。

```c
    CC_BEGIN(t);
    CC_YIELD_UNTIL(t, uart_tx_done()); // 等待硬件发送完成
CC_CATCH(t):
    uart_tx_cancel();                  // 仅 abort 执行的清理
CC_FINALLY(t):
    uart_tx_release();                 // 正常和 abort 都执行的清理
    CC_END(t, result);                 // 两种路径共用的结束值
```

## Future

future 用于等待一次异步操作完成，并允许多个任务等待同一个结果。接口在 `CC_CFG_FUTURE=1` 时可用，不依赖 `CC_CFG_USE_MALLOC`。`#include "cc_task.h"` 会包含相关声明。

### `cc_future_wake`

```c
void cc_future_wake(cc_task_t *task, void *arg);
```

默认的 future 唤醒回调，内部调用 `cc_task_resume_nested()` 同步恢复 `task`。仅适用于等待任务未由 `cc_runner` 或外部事件循环管理、且不关心其后续 `cc_tr_yield` 调度的简单场景；若等待任务属于 `cc_runner`，请改用 `cc_runner_wake`。

### `cc_future_resolve`

```c
typedef void (*cc_future_cb)(cc_task_t *task, void *arg);

cc_bool cc_future_resolve(cc_future_t *future, cc_uintptr value, cc_future_cb cb, void *arg);
```

把 `pending` 的 future 置为 `done`，保存 `value`，按等待顺序摘除所有 waiter 并把结果写入各自的 waiter，然后依次调用 `cb(task, arg)`。首次完成返回 `CC_TRUE`；future 已经是 `done` 或 `aborted` 时返回 `CC_FALSE`，状态和原值不变。

`cb` 必须非 `NULL`：
- 传入 `cc_future_wake`：按等待顺序同步恢复所有 waiter 任务。
- 传入 `cc_runner_wake`：将 `cc_runner` 中处于等待的 waiter 任务（及外层等待中的 runner）放回就绪队列，避免同步重入。
- 传入自定义回调：由调用方推入自己的事件循环或就绪队列择机恢复。

### `cc_future_abort`

```c
cc_bool cc_future_abort(cc_future_t *future, cc_future_cb cb, void *arg);
```

把 `pending` 的 future 置为 `aborted`，摘除所有 waiter 并为这些任务打上 abort 标记，然后依次交给 `cb(task, arg)` 处理。首次 abort 返回 `CC_TRUE`；已经完成时返回 `CC_FALSE`。`cb` 约定与 `cc_future_resolve()` 相同。

### `cc_future_reset`

```c
cc_bool cc_future_reset(cc_future_t *future);
```

把已经 `done` 或 `aborted` 的 future 复位成 `pending`，同时清空结果，以便下一轮操作重新等待它。复位成功返回 `CC_TRUE`；future 还是 `pending` 时返回 `CC_FALSE`，不做任何修改，正在等待它的任务不受影响。

### `cc_future_ready` / `cc_future_aborted` / `cc_future_value`

```c
cc_bool     cc_future_ready(const cc_future_t *future);
cc_bool     cc_future_aborted(const cc_future_t *future);
cc_uintptr  cc_future_value(const cc_future_t *future);
```

- `cc_future_ready()`：`done` 或 `aborted` 都返回 `CC_TRUE`，`pending` 返回 `CC_FALSE`。
- `cc_future_aborted()`：仅 `aborted` 返回 `CC_TRUE`。
- `cc_future_value()`：返回 resolve 保存的结果。

### `CC_FUTURE_AWAIT`

```c
CC_FUTURE_AWAIT(t, future, waiter);
CC_FUTURE_AWAIT(t, future, waiter, var);
```

无栈任务等待 `future`。`waiter` 是这个任务独占的 `cc_waiter_t *`，通常指向任务捕获区或 `ctx` 中的对象。`var` 可选，是接收 `cc_uintptr` 结果的可写变量。

`waiter` 指向的 `cc_waiter_t` 必须能跨挂起存活，建议放在任务捕获区或 `ctx` 中，不能是栈上的局部变量。`CC_FUTURE_AWAIT` 是宏，`waiter` 会被多次求值，不要传入带副作用的表达式。

执行规则：

- future 为 `done`：不挂起，继续运行；指定 `var` 时写入结果。
- future 为 `pending`：把当前任务加入等待链并执行 `CC_WAIT(t)`，返回 `cc_tr_wait`。
- future 为 `aborted`：任务进入 abort 流程。
- 等待期间 future resolve：恢复当前任务，正常继续并读取同一个结果。
- 等待期间 future abort：恢复当前任务并传播 abort。

正常 resolve/abort 唤醒时会自动摘除 waiter。如果任务可能在等待期间被外部 `cc_task_abort()`，无栈任务必须在 `CC_CATCH` 或 `CC_FINALLY` 中显式摘链，避免 future 留下指向已结束任务上下文的节点：

```c
cc_waiter_t waiter = { 0 };
cc_task_t *task = cc_task_new(CC_TASK(t)
{
    CC_BEGIN(t);
    CC_FUTURE_AWAIT(t, &s_future, &$(waiter));
CC_CATCH(t):
    cc_future_unlink(&$(waiter)); // 等待期间被外部 abort 时摘链
CC_FINALLY(t):
    CC_END(t);
});
```

### `cc_future_link` / `cc_future_unlink`

```c
cc_bool cc_future_link(cc_future_t *future, cc_task_t *task, cc_waiter_t *waiter);
void    cc_future_unlink(cc_waiter_t *waiter);
```

`cc_future_link()` 通常由 `CC_FUTURE_AWAIT()` 或有栈 await 内部调用，把指定的 `task` 加入等待链。future 仍为 `pending` 时链接成功并返回 `CC_TRUE`，否则返回 `CC_FALSE`。

`cc_future_unlink()` 从所属 future 摘除 waiter 并清空其任务指针；waiter 原本没有链接时不做任何事。因此可以在公共清理路径中重复调用。

future 不提供锁或跨线程调度。同一 future 的链接、完成和摘链应在同一个协作式执行上下文中进行；跨线程或中断场景需要上层同步。

## 传统任务

传统任务用普通函数做任务体，适用更广，编译时不需要 clang `-fblocks`。跨恢复点的状态放在 `ctx` 里，用 `CC_CTX(t, type)` 访问。控制原语和闭包任务相同。接口在 `CC_CFG_TASK_CONV=1` 时声明，`cc_tconv_new()` 还要求 `CC_CFG_USE_MALLOC=1`。

```c
typedef cc_tr_e (*cc_tconv_func)(cc_task_t *t, void *_, void *ctx);
```

传统任务和闭包任务本质上是一样的，一个闭包可以看作一个 `cc_tconv_func` 函数指针，加上大小为 `ctx_size` 的 `ctx` 作为任务上下文。

相比于闭包任务的自动捕获变量，传统任务需要手动管理 `ctx`。以下例子和 `CC_TASK` 章节的示例是等价的。

```c
typedef struct
{
    int step;
} step_ctx;

static cc_tr_e step_body(cc_task_t *t, void *_, void *ctx)
{
    step_ctx *c = CC_CTX(t, step_ctx);
    int base = 10; // assigned on every entry, usable at every resume point

    CC_BEGIN(t);
    printf("%d %d\n", base, ++c->step); // 10 1
    CC_YIELD(t);
    printf("%d %d\n", base, ++c->step); // 10 2
    CC_END(t);
}

static cc_task_t *start_step(void)
{
    step_ctx st = { 0 };
    return cc_tconv_new(step_body, &st, sizeof(st));
}
```

### `cc_tconv_new`

```c
cc_task_t *cc_tconv_new(cc_tconv_func func, const void *ctx, cc_size ctx_size);
```

分配并返回一个新任务，不立即运行。`ctx != NULL` 时把 `ctx_size` 字节复制进任务；`ctx == NULL` 时把这段清零。`ctx_size` 大于 65535，或 `CC_PORT_MALLOC()` 失败时返回 `NULL`。

任务生命周期结束时库会自动释放内存。

### `cc_tconv_init`

```c
cc_task_t *cc_tconv_init(void *mem, cc_size size, cc_tconv_func func,
                         const void *ctx, cc_size ctx_size);
```

在调用方提供的 `mem` 上初始化任务，不立即运行。成功时返回值就是 `mem`。`ctx` 的复制或清零和 `cc_tconv_new()` 相同。`ctx_size` 大于 65535，或 `size` 小于 `CC_TASK_SIZE(ctx_size)` 时返回 `NULL`，`mem` 不会被改写。

`mem` 在任务整个使用期间必须保持有效，并按 `cc_task_t` 对齐。内存完全由调用方管理，任务生命周期结束时不释放内存。

### `cc_tconv_exec`

```c
cc_tr_e cc_tconv_exec(cc_tconv_func func, const void *ctx, cc_size ctx_size);
```

在当前无栈任务上换一个函数，并立刻运行，返回新任务体的 `cc_tr_e`。只能在当前无栈任务体里调用，成功后原任务体必须立刻 `return` 这个结果。不分配新的任务对象。

`ctx_size == 0` 时保留现有 `ctx`。非 0 时按上面的规则复制或清零，但不能大于当前任务现有的 `ctx` 容量。`ctx` 可以与当前任务的 `ctx` 重叠。替换会重置恢复点、清掉 abort 标记。`cc_tf_retain` 和后继链接保持不变，`ctx` 容量不缩小。

当前任务是有栈任务，或 `ctx_size` 大于现有容量时，返回 `cc_tr_error`，并且不修改当前任务。

## 有栈任务

有栈任务适合需要在普通函数调用链中挂起的代码。局部变量和嵌套调用帧会保留在独立栈上。任务体不要写 `CC_BEGIN()`、`CC_YIELD()`、`CC_AWAIT()` 这些无栈宏。函数返回时只能返回 `cc_tr_end`。仍用 `cc_task_resume()` 推动。

接口在 `CC_CFG_TASK_STACKFUL=1` 时声明。闭包那一组还要 `CC_CFG_TASK_BLOCK=1`。`cc_tstack_new()` 和 `cc_tstack_conv_new()` 还要 `CC_CFG_USE_MALLOC=1`。`CC_CFG_TASK_STACKFUL=0` 时仍保留 `cc_tstack_is_stackful()`，它始终返回 `CC_FALSE`。支持的架构见[***支持平台***](README.zh-CN.md#%E6%94%AF%E6%8C%81%E5%B9%B3%E5%8F%B0)。

挂起接口返回 `CC_FALSE` 表示这个任务已被 abort。这时清理资源并返回 `cc_tr_end`，不要再次挂起。有栈任务要中止自己，直接走清理并返回 `cc_tr_end`，见 `cc_task_abort()`。等待子任务或 future 时使用 `cc_tstack_await()`，不要在有栈任务体中使用无栈的 `CC_AWAIT()` / `CC_FUTURE_AWAIT()`。

有栈协程可以在任意深度的嵌套调用函数里挂起，没有无栈协程 async/await 传染的问题。下面这个例子等价于[***示例***](README.zh-CN.md#%E7%A4%BA%E4%BE%8B)章节，但是 `func_b` 是普通函数也可以挂起，不必做成子协程。

```c
static int func_b(int *c)
{
    printf("B: c = %d\n", ++*c);
    if (!cc_tstack_yield())
    {
        cc_tstack_exit((cc_uintptr)-1);
    }
    printf("B: c = %d\n", ++*c);
    return *c;
}

int main(void)
{
    int c = 10; // copied into the task and used as task state
    cc_task_t *task_a = cc_tstack_new(4096, CC_TASK(t)
    {
        int state = c;
        int code;

        CC_UNUSED(_);
        printf("A: call B ...\n");
        code = func_b(&state);
        printf("A: B return, code = %d\n", code);
        return cc_tr_end;
    });

    c = 0; // modifying c does not change the copy in task_a
    cc_task_t *cur = task_a;
    cc_tr_e ret;
    do
    {
        ret = cc_task_resume(&cur);
    }
    while (ret != cc_tr_end);

    return 0;
}
```

输出：

```text
A: call B ...
B: c = 11
B: c = 12
A: B return, code = 12
```

### `cc_tstack_is_stackful`

```c
cc_bool cc_tstack_is_stackful(const cc_task_t *t);
```

`t` 是有栈任务返回 `CC_TRUE`，否则返回 `CC_FALSE`。有栈支持打开时不要传 `NULL`。

### `cc_tstack_size`

```c
cc_size cc_tstack_size(cc_size stack_size, cc_task_func blk);
```

返回装下闭包有栈任务所需的字节数，含任务头、捕获区和 `stack_size` 字节的栈。捕获不支持（`__block` 或 block）或捕获区大于 65535 字节，或 `stack_size` 为 0、总长溢出时返回 `0`。

`cc_tstack_init()` 的 `size` 不能小于这个值。

### `cc_tstack_new`

```c
cc_task_t *cc_tstack_new(cc_size stack_size, cc_task_func blk);
```

分配并返回一个新任务，不立即运行。失败返回 `NULL`，原因与 `cc_tstack_size()` 返回 `0` 相同，或者 `CC_PORT_MALLOC()` 失败。

任务生命周期结束时库会自动释放内存。闭包捕获规则和 `cc_task_new()` 相同。

### `cc_tstack_init`

```c
cc_task_t *cc_tstack_init(void *mem, cc_size size, cc_task_func blk);
```

在调用方提供的 `mem` 上初始化任务，不立即运行。成功时返回值就是 `mem`。`mem` 必须至少按 8 字节对齐，且不小于闭包内所有捕获变量的最大对齐要求（如 LP64 下捕获 16 字节对齐类型时需 16 字节对齐）。`size` 小于 `cc_tstack_size()` 给出的大小，或捕获不支持、过大时，返回 `NULL`，`mem` 不会被改写。

`mem` 在任务整个使用期间必须保持有效。内存完全由调用方管理，任务生命周期结束时不释放内存。

### `cc_tstack_exec`

```c
cc_tr_e cc_tstack_exec(cc_task_func blk);
```

在当前有栈任务上换一套闭包任务体，并在同一栈上重新启动。只能在当前有栈任务体里调用。成功时不会返回到原任务体。不分配新的任务对象，栈的容量不变。

以下情况返回 `cc_tr_error`，并且不修改当前任务：

- 当前任务不是正在运行的有栈任务
- 捕获不支持或大于 65535 字节
- 新捕获区大于当前任务现有的 `ctx` 容量

### `cc_tstack_conv_new`

```c
cc_task_t *cc_tstack_conv_new(cc_tconv_func func, const void *ctx,
                              cc_size ctx_size, cc_size stack_size);
```

分配并返回一个新任务，不立即运行。`ctx != NULL` 时把 `ctx_size` 字节复制进任务；`ctx == NULL` 时把这段清零。`ctx_size` 大于 65535，`stack_size` 为 0，总长溢出，或 `CC_PORT_MALLOC()` 失败时返回 `NULL`。

任务生命周期结束时库会自动释放内存。

### `cc_tstack_conv_init`

```c
cc_task_t *cc_tstack_conv_init(void *mem, cc_size size, cc_tconv_func func,
                               const void *ctx, cc_size ctx_size);
```

在调用方提供的 `mem` 上初始化任务，不立即运行。成功时返回值就是 `mem`。`ctx` 的复制或清零和 `cc_tconv_new()` 相同。`mem` 必须按 8 字节对齐。`ctx_size` 大于 65535，或 `size` 不够放下任务、`ctx` 和栈时，返回 `NULL`，`mem` 不会被改写。

`mem` 在任务整个使用期间必须保持有效。内存完全由调用方管理，任务生命周期结束时不释放内存。

### `cc_tstack_conv_exec`

```c
cc_tr_e cc_tstack_conv_exec(cc_tconv_func func, const void *ctx, cc_size ctx_size);
```

在当前有栈任务上换一个函数，并在同一栈上重新启动。只能在当前有栈任务体里调用。成功时不会返回到原任务体。不分配新的任务对象，栈的容量不变。

`ctx_size == 0` 时保留现有 `ctx`。非 0 时按上面的规则复制或清零，但不能大于当前任务现有的 `ctx` 容量。`ctx` 可以与当前任务的 `ctx` 重叠。替换会重置恢复点、清掉 abort 标记。`cc_tf_retain` 和后继链接保持不变，`ctx` 容量不缩小。

当前任务不是正在运行的有栈任务，或 `ctx_size` 大于现有容量时，返回 `cc_tr_error`，并且不修改当前任务。

### `cc_tstack_yield`

```c
cc_bool cc_tstack_yield(void);
```

保存恢复点，向 `cc_task_resume()` 返回 `cc_tr_yield`。下次再调用 `cc_task_resume()` 时从恢复点继续运行。适用于主动出让时间片，先让其他任务运行的场景。可以写在嵌套函数里。

正常恢复返回 `CC_TRUE`。任务已被 abort 时返回 `CC_FALSE`。

### `cc_tstack_wait`

```c
cc_bool cc_tstack_wait(void);
```

与 `cc_tstack_yield()` 类似，只是返回的是 `cc_tr_wait`。适用于异步等待场景，协程提交操作并等待完成，在操作完成时调用者通过 `cc_task_resume()` 唤醒协程继续运行。

```c
uart_tx_start(buf, len); // submit io
if (!cc_tstack_wait())   // on tx done, call cc_task_resume() to wake this task
{
    uart_tx_cancel();               // someone abort transfer
    cc_tstack_exit((cc_uintptr)-1); // return aborted to caller
}
cc_tstack_exit(uart_tx_nbytes());
```

### `cc_tstack_yield_until`

```c
cc_bool cc_tstack_yield_until(cond);
```

`cond` 为假就 `cc_tstack_yield()`，适用于非阻塞轮询某个条件。`cond` 为真返回 `CC_TRUE`。被 abort 返回 `CC_FALSE`。

### `cc_tstack_yield_while`

```c
cc_bool cc_tstack_yield_while(cond);
```

`cond` 为真就 `cc_tstack_yield()`。`cond` 变成假返回 `CC_TRUE`。被 abort 返回 `CC_FALSE`。

### `cc_tstack_trans`

```c
cc_bool cc_tstack_trans(cc_task_t *next);
```

协程的对称迁移：暂停并保存当前任务的恢复点，迁移到 `next` 继续运行。

正常恢复返回 `CC_TRUE`。被 abort 返回 `CC_FALSE`。`next` 如果也是有栈任务，不能正在运行，也不能已经结束。

### `cc_tstack_await_task`

```c
cc_bool cc_tstack_await_task(cc_task_t *child, cc_uintptr *value);
```

在有栈任务中等待子任务 `child` 结束。

子任务正常结束返回 `CC_TRUE`；`value != NULL` 时把子任务结束值写入 `*value`。子任务或当前任务 abort 时返回 `CC_FALSE`。

### `cc_tstack_await_future`

```c
cc_bool cc_tstack_await_future(cc_future_t *future, cc_uintptr *value);
```

在有栈任务中等待 future，声明和实现由 `CC_CFG_FUTURE=1` 提供。future 已经 done 时直接返回 `CC_TRUE` 并可选地取出结果存入 `value`；pending 时使用当前有栈任务栈上的局部 waiter 挂起，resolve 后恢复并返回 `CC_TRUE`。

future 或当前任务 abort 时返回 `CC_FALSE`，此时不需要再调用 `cc_future_unlink()`。

### `cc_tstack_await`

```c
cc_tstack_await(x);
cc_tstack_await(x, &value);
```

有栈任务的泛型 await。`x` 可以为 `cc_task_t *` 任务或 `cc_future_t *` future，根据参数类型分派到 `cc_tstack_await_task()` 或 `cc_tstack_await_future()`。第二个参数是用于接收结束值的可选的 `cc_uintptr *`。

### `cc_tstack_exit`

```c
void cc_tstack_exit(cc_uintptr ret);
```

立刻结束，可以在任意调用深度使用。`ret` 为任务结束值，规则和 `CC_END(t, value)` 相同，可以通过 `cc_task_ret()` 读取。函数不返回。被跳过的 C 帧不会展开。

### `cc_tstack_eh`

```c
cc_tstack_eh(op, label);
```

执行一次 `op`。结果是 `CC_FALSE` 就 `goto label`。

```c
cc_tstack_eh(cc_tstack_wait(), cleanup);
cleanup:
    return cc_tr_end;
```

### `cc_tstack_canary_hit`

```c
cc_bool cc_tstack_canary_hit(cc_task_t *t);
```

栈底 16 字节标记被覆盖时返回 `CC_TRUE`，否则返回 `CC_FALSE`。只用于发现栈已使用到底部区域，不能替代完整的栈溢出防护。

## 任务并发

`cc_runner` 把多个无栈或有栈任务组成一个可 await 的任务组，在单线程内协作式并发运行。接口在 `CC_CFG_RUNNER=1` 时声明，`new` 接口还要求 `CC_CFG_USE_MALLOC=1`。可以创建空 runner（`n == 0`），之后再用 `cc_runner_add()` 加入任务。

runner 本身也是 `cc_task_t`，用 `cc_task_resume()` 推动。每次恢复 runner 会运行就绪队列头部的一个任务，任务 yield 后回到就绪队列尾部。

任务进入 wait 后，`cc_runner_wake()` 会把它以及沿途处于 wait 的外层 runner 追加到各自的就绪队尾，但不会立即执行；调用方随后再通过 `cc_task_resume()` 或 `cc_task_schedule()` 驱动顶层 runner。这种纯通知路径适合外部调度器驱动任务的场景。

也可以用 `cc_task_resume(&member)` 唤醒并立即恢复 runner 中 wait 的任务。直接 resume 会把 `*t` 更新为顶层 runner。

任务结束后从组内移除。没有就绪任务但仍有等待任务时，runner 返回 `cc_tr_wait`；所有组内任务结束后，runner 才结束。

在其他任务中用 `CC_AWAIT(t, runner)` 可以等待整组结束，即 join-all。runner 可以嵌套。await 只等待任务组，不汇总各子任务的返回值。

runner 默认是 join-all 语义。用 `cc_runner_set_join_any(runner, &any)` 切换成 join-any 后，runner 会逐个把子任务完成结果写入 `any`，而不是等整组结束：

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

在另一个无栈任务里驱动 runner 的写法（`any` 必须跨恢复点存活，如捕获变量或 `ctx` 成员）：

```c
cc_runner_set_join_any(runner, &$(any));
do
{
    CC_AWAIT(t, runner); // 非最后一项返回后 runner 继续存活；最后一项写入 any.last == CC_TRUE 并直接结束 runner
    // use any.task, any.ret, any.seq, any.last
} while (!any.last);
```

`cc_task_abort(runner)` 会立刻 abort 整棵 runner 树中的任务，并把处于 wait 的任务移到就绪队列；之后恢复 runner，这些任务会以 abort 被唤醒，runner 结束时也会把 abort 传播给 await 它的父任务。如果只希望取消组内剩余任务、而不让 runner 自身向父任务传播 abort（例如 join-any 拿到首个结果后取消其余竞争任务），使用 `cc_runner_cancel()`。正在等待 future 或其他事件的任务，需要在 `CC_CATCH` 等路径里自行清理，例如 `cc_future_unlink()`。

创建时，每个任务必须尚未结束、未加入其他 runner，添加到 runner 中的任务不能重复。除当前任务外，输入任务还不能有后继任务。当前任务可以把自己加入新 runner，但创建后必须用 `CC_TRANS(t, runner)` 交出执行权。

在 join-any 模式下，非最后一个子任务完成时 runner 写入 `*any` 并返回 `cc_tr_any`（或唤醒正在 await 它的父任务）；最后一个子任务完成时 runner 写入 `*any`（`last == CC_TRUE`）并直接返回 `cc_tr_end` 结束自身。完成序号 `seq` 从 `0` 开始逐次递增。结果中的任务指针可能已经自动释放，只作为身份标识，能否解引用由调用方保证。嵌套时，内层 runner 的 join-any 不会向外层冒泡，外层收到内层的 `cc_tr_any` 会直接转为 `cc_tr_yield` 继续推进（因此被嵌套的子 runner 不建议开启 join-any），等内层彻底结束时再由外层按普通成员上报。

### `cc_runner_any_t`

```c
typedef struct _cc_runner_any_t
{
    cc_task_t *task; // completed task; caller guarantees dereference safety
    cc_uintptr ret;  // completed task end value
    cc_u16     seq;  // zero-based join-any sequence
    cc_bool    last; // CC_TRUE while no live tasks remain after this completion
} cc_runner_any_t;
```

最后一个存活任务完成时，`last` 为 `CC_TRUE` 且 runner 随之结束，不再需要额外的 resume 或 `CC_AWAIT`。

### `cc_runner_cancel`

```c
void cc_runner_cancel(cc_task_t *runner);
```

立刻 abort 整棵 runner 树中的任务，并把处于 wait 的任务移到就绪队列，但不给 `runner` 本身设置 `cc_tf_abort` 标记；对已结束的 runner 调用不做任何事。因此 runner 结束时不会把 abort 传播给 await 它的父任务。在 join-any 竞速场景下拿到首个结果后，可配合切回 join-all 来等待剩余任务完成清理：

```c
cc_runner_set_join_any(runner, CC_NULL);
cc_runner_cancel(runner);
CC_AWAIT(t, runner); // 等待组内剩余任务清理结束，且不 abort 当前任务 t
```

### `cc_runner_wake`

```c
void cc_runner_wake(cc_task_t *task, void *arg);
```

将处于 `wait` 状态的 `task` 以及沿途处于 `wait` 状态的外层嵌套 runner 追加到各自的就绪队尾，不立即执行；调用方随后再驱动顶层 runner。与直接 `cc_task_resume()` 不同，这种纯通知路径不会立即运行成员，也不会更新 `*t`。可直接作为 `cc_future_resolve()` / `cc_future_abort()` 的 `cb` 参数使用。

### `cc_runner_set_join_any`

```c
void cc_runner_set_join_any(cc_task_t *runner, CC_OUT CC_NULLABLE cc_runner_any_t *any);
```

设置尚未结束的 runner 的 join-any 输出槽。`any != NULL` 时开启 join-any 并在每次子任务完成时写入 `*any`（`any` 指向的内存必须在 join-any 开启且 runner 未结束期间保持有效）；`any == NULL` 恢复 join-all 语义。

### `cc_runner_size`

```c
cc_size cc_runner_size(int n);
```

返回创建包含 `n` 个初始任务的 runner 所需的字节数，包括任务头和内部节点。`n` 可以为 `0`。`n < 0` 或内部上下文大于 65535 字节时返回 `0`。

`cc_runner_init_n()` 和 `cc_runner_init_a()` 的 `size` 不能小于这个值。`size` 更大时，多出来且能放下完整节点的空间会进入空闲节点池，供后续 `cc_runner_add()` 使用。

### `cc_runner_new`

```c
#define cc_runner_new(...) cc_runner_new_n(CC_NARG(__VA_ARGS__), ##__VA_ARGS__)
```

变参便捷宏，自动计算任务数量。分配并返回一个包含这些任务的新 runner，不立即运行。可以写成 `cc_runner_new()` 创建空 runner。失败返回 `NULL`，输入任务保持不变。

runner 生命周期结束时库会自动释放它的内存；组内任务仍按各自的创建方式管理内存。

### `cc_runner_new_n`

```c
cc_task_t *cc_runner_new_n(int n, ...);
```

功能与 `cc_runner_new()` 相同，但显式指定任务数量，`n` 后面必须跟 `n` 个任务指针。`n` 可以为 `0`。`n < 0`、任务不满足创建要求或 `CC_PORT_MALLOC()` 失败时返回 `NULL`。

### `cc_runner_new_a`

```c
cc_task_t *cc_runner_new_a(int n, cc_task_t *const tasks[]);
```

`cc_runner_new_n()` 的数组形式，`tasks` 指向 `n` 个任务指针。其余规则相同。

### `cc_runner_init_n`

```c
cc_task_t *cc_runner_init_n(void *mem, cc_size size, int n, ...);
```

在调用方提供的 `mem` 上初始化 runner，不立即运行，`n` 后面必须跟 `n` 个任务指针。`n` 可以为 `0`。成功时返回值就是 `mem`。`size` 小于 `cc_runner_size(n)`、任务不满足创建要求时返回 `NULL`，输入任务保持不变。`size` 大于 `cc_runner_size(n)` 时，多出来且能放下完整节点的空间进入空闲节点池。

`mem` 在 runner 整个使用期间必须保持有效，并按 `cc_task_t` 对齐。此接口本身不分配内存，runner 结束时也不释放 `mem`。

### `cc_runner_init_a`

```c
cc_task_t *cc_runner_init_a(void *mem, cc_size size, int n, cc_task_t *const tasks[]);
```

`cc_runner_init_n()` 的数组形式，`tasks` 指向 `n` 个任务指针。其余规则相同。

### `cc_runner_add`

```c
cc_bool cc_runner_add(cc_task_t *runner, cc_task_t *task);
```

把 `task` 加入尚未结束的 `runner`，成功返回 `CC_TRUE`。`task` 不能是 runner 本身、当前正在运行的任务或已加入其他 runner 的任务，其余要求与创建时相同。向已 abort 或已 cancel 的 runner 添加任务时，新任务会立即被标记为 abort。

添加时优先复用空闲内部节点。由 `cc_runner_new*()` 创建的 runner 在没有空闲节点时通过 `CC_PORT_MALLOC()` 分配；由 `cc_runner_init*()` 创建的 retained runner，以及 `CC_CFG_USE_MALLOC=0` 时，只使用空闲节点，池空则返回 `CC_FALSE`。runner 已结束、任务不满足要求、任务数达到上限或无法取得节点时返回 `CC_FALSE`，不修改 `task`。外部在 runner 等待时添加任务后，需要再次恢复 runner。

## 平台适配和裁剪

### `cc_config.h`

功能开关，默认都是 `1`，只能是 `0` 或 `1`。开关可以在编译时用 `-D` 覆盖，比如`-DCC_CFG_TASK_STACKFUL=0`。

`CC_CONFIG_INCLUDE` 可以引入自己工程的配置文件，例如 `-DCC_CONFIG_INCLUDE='"my_config.h"'`。

| 宏 | 为 `0` 时 |
|---|---|
| `CC_CFG_USE_MALLOC` | 没有 `new`，只剩 `init`。不依赖 malloc/free |
| `CC_CFG_TASK_BLOCK` | 没有闭包任务 |
| `CC_CFG_TASK_CONV` | 没有传统任务 |
| `CC_CFG_TASK_STACKFUL` | 没有有栈任务。`cc_tstack_is_stackful()` 仍在，始终返回 `CC_FALSE`。`cc_swap.h` 为空 |
| `CC_CFG_RUNNER` | 没有 runner 任务组及 `cc_runner_*` 接口 |
| `CC_CFG_FUTURE` | 不声明 `cc_future_t` / `cc_waiter_t` 等类型，不提供 `cc_future_*` 实现和 `cc_tstack_await_future()`；使用 `CC_FUTURE_AWAIT()` 会编译失败，`cc_tstack_await()` 只接受任务 |
| `CC_CFG_RUNTIME_CHK` | 跳过公共接口的参数、任务状态检查及部分内部运行时检查。调用方必须满足全部前置条件，违反时行为未定义 |

`CC_CFG_TASK_BLOCK=1` 需要 clang `-fblocks`。没有 `__BLOCKS__` 时编译失败。

`CC_CFG_TASK_STACKFUL=0` 时不再用架构汇编。无栈协程只要求 LP64 或 ILP32（含 Windows LLP64）。打开时的架构见[***支持平台***](README.zh-CN.md#%E6%94%AF%E6%8C%81%E5%B9%B3%E5%8F%B0)。

`CC_CFG_RUNTIME_CHK=0` 适用于输入可信、追求代码尺寸或速度的场景。内存分配失败仍会正常处理，编译期检查仍然有效，任务正确运行所需的控制流保持不变。

### `cc_port.h`

库用到的平台服务都走这些宏。默认是 C 运行库的 `malloc`、`free`，以及编译器的 `__builtin_memcpy`、`__builtin_memmove`、`__builtin_memset`。失败时 trap。

`-D` 可以覆盖单个宏。用 `-DCC_PORT_INCLUDE='"my_port.h"'` 可以引入自己工程的 port 文件。

| 宏 | 默认 | 作用 |
|---|---|---|
| `CC_PORT_MALLOC(n)` | `malloc(n)` | 分配内存。仅 `CC_CFG_USE_MALLOC=1` |
| `CC_PORT_FREE(p)` | `free(p)` | 释放内存 |
| `CC_PORT_MEMCPY(d, s, n)` | `__builtin_memcpy` | 复制内存 |
| `CC_PORT_MEMMOVE(d, s, n)` | `__builtin_memmove` | 复制内存，允许源与目标重叠 |
| `CC_PORT_MEMSET(d, c, n)` | `__builtin_memset` | 清零内存 |
| `CC_PORT_THREAD_LOCAL` | C 里 `_Thread_local`，C++ 里 `thread_local` | 任务槽的存储类 |
| `CC_PORT_TASK_SLOT()` | 默认槽 `cc_port_task_slot_default` | 本线程的任务槽 |
| `CC_PORT_CURRENT_TASK()` | 槽里的 `current` | 当前任务 |
| `CC_PORT_SET_CURRENT_TASK(t)` | 写入 `current`，返回原来的值 | 设置当前任务 |
| `CC_PORT_TASK_RET()` | 槽里的 `ret` | 最近一次结束值 |
| `CC_PORT_SET_TASK_RET(ret)` | 写入 `ret` | 设置结束值 |
| `CC_PORT_PANIC(e)` | `cc_port_panic(__FILE__, __LINE__, (e))` | 失败出口，带上调用点的文件和行 |
| `CC_PORT_ASSERT(c)` | 条件为假时 `CC_PORT_PANIC` | `-DCC_NDEBUG` 后为空 |

槽的字段见 `cc_port_task_slot_t`。没有线程局部存储的环境，可以定义 `CC_PORT_THREAD_LOCAL` 为空，并重写 `CC_PORT_TASK_SLOT()` 等相关接口。只替换 `CC_PORT_TASK_SLOT()` 时，`current` 和 `ret` 都从新槽取。

`cc_port.c` 提供默认槽，以及 weak 的 `cc_port_panic()`：不打印，直接 `__builtin_trap()`。工程里可以提供同名强符号，打印位置后复位。`CC_PORT_TASK_SLOT()` 和 `CC_PORT_PANIC()` 都换成自己的之后，可以不链接 `cc_port.c`。

### `cc_swap.h`

`CC_CFG_TASK_STACKFUL=1` 时按编译目标展开。有栈任务内部用它切换上下文，不调用操作系统。`CC_CFG_TASK_STACKFUL=0` 时这个头是空的。架构清单见[***支持平台***](README.zh-CN.md#%E6%94%AF%E6%8C%81%E5%B9%B3%E5%8F%B0)。

`cc_swap(save, load, arg)` 把被调用者保存寄存器压到当前栈，把栈指针写进 `*save`，再恢复 `load` 指向的上下文。`arg` 是这次调用的返回值。`cc_swap_start(save, top, size, entry, arg)` 同样先保存当前上下文，然后在新栈上进入 `entry(arg)`。`top` 按 16 字节对齐，栈区间是 `[top - size, top)`。`entry` 不能返回。`size` 在 Windows 上用来填写 TEB 的栈范围，其他平台忽略。

保存下来的上下文只能在原来的线程上恢复。不切换 CET 影子栈和 Arm GCS。x86 上的 `endbr` 只做 IBT。

不认识的架构编译失败，报 `cc_swap: unsupported architecture`。RISC-V 的 `__riscv_flen` 既不是 32 也不是 64 时，报 `cc_swap: unsupported RISC-V FLEN`。F（`flen == 32`）和 D（`flen == 64`）会保存 `fs0`–`fs11`。RV32E 不保存浮点寄存器。AArch64 在有 `__ARM_FP` 时保存 `d8`–`d15`。ARM32 在有 `__ARM_FP` 且没有 `__SOFTFP__` 时保存 VFP。
