# Development Reference Manual

**English** | [简体中文](REFERENCE.zh-CN.md)

Complete cc_task API reference: data structures, interfaces, control primitives, futures, conventional and stackful tasks, task concurrency, and platform porting. For an overview, examples, build configuration, and important notes, see the [README](README.md).

## Data Structures

### `cc_tr_e`

The value returned each time a task is **resumed**, indicating its state.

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

| Value | Meaning |
|---|---|
| `cc_tr_end` | Task chain ended (end or abort), with no continuation. `*t` is the final ended task that may be automatically freed. |
| `cc_tr_yield` | Voluntarily yielded; can be resumed. |
| `cc_tr_wait` | Suspended; the caller decides when to resume. |
| `cc_tr_trans` | Used internally during stackful transfers and normally invisible to external callers. |
| `cc_tr_any` | A child completion has been written to the `cc_runner_any_t` provided to `cc_runner_set_join_any()`. |
| `cc_tr_error` | Operation rejected and task left unchanged, such as invalid `exec` arguments. |

### `cc_task_t`

Represents a task object: a stackless closure task, a conventional function-pointer task, or a stackful task. Its header follows the clang block-literal layout, allowing a closure task to be invoked directly as a block, with captured variables in the trailing `ctx`. The header is 32 bytes on LP64 and 20 bytes on ILP32.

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

| Field | Purpose |
|---|---|
| `next` | Continuation resumed when this task ends. The chain ends if there is no continuation. |
| `lc` | Resume point. `0` is the entry, `CC_LC_ABORT` (`0xFFFD`) means abort requested, `CC_LC_FINALLY` (`0xFFFE`) is the internal normal-to-finally dispatch state, and `CC_LC_DONE` (`0xFFFF`) means ended. |
| `ctx_size` | Size of `ctx` in bytes, up to 65535: captured-variable storage or a conventional task's explicit context size. |
| `flags` | `cc_tf_abort`: abort requested. `cc_tf_retain`: caller-provided memory, not freed on completion. `cc_tf_stackful`: stackful task marker. `cc_tf_runner`: runner marker |
| `fn` | Reserved for the block invoke slot; callers must not write it directly. |
| `ext` | Generic extension context; NULL unless a library extension owns it. |
| `ctx` | Flexible array of `ctx_size` bytes holding captures or conventional-task context. Use `CC_CTX(t, type)` for conventional tasks. |

### Task Storage and Context Alignment

The base address of the task object must satisfy both the alignment of `cc_task_t` and the strictest alignment of the data in its trailing `ctx`. This applies to closure and conventional-function tasks, including caller-provided storage for `*_init()` and storage returned by an overridden `CC_PORT_MALLOC()` for `*_new()`.

For stackless tasks, `ctx` immediately follows the task header in the default layout: on LP64, the header is 32 bytes (8-byte aligned), giving `ctx` a default alignment of 8 bytes; on ILP32, the header is 20 bytes (4-byte aligned), giving `ctx` a default alignment of 4 bytes.

A closure task's capture area `ctx` is laid out by the compiler and copied verbatim by the library, so the task base address must satisfy the strictest alignment of all captured variables. For example, capturing a type requiring 16-byte alignment on LP64 also requires a 16-byte-aligned task base. On ILP32, types such as `cc_u64` and `double` may require 8-byte alignment under the target ABI; the task base must satisfy that requirement as well, and because the ILP32 task header is 20 bytes, the compiler inserts padding in `ctx` to ensure that the captured variables are correctly aligned.

For conventional-function tasks, the caller must also ensure that each context field's offset from the task base satisfies that field's alignment. Fields requiring stricter-than-default alignment need explicit layout, padding, and a sufficiently aligned task base. `CC_CTX()` does not perform these adjustments.

For example, when `stamp` requires 8-byte alignment on ILP32, the task base must be 8-byte aligned. Since the header is 20 bytes, a 4-byte `pad` is also needed before `stamp`. The packed attribute prevents the compiler from inserting different natural-alignment padding:

```c
typedef struct __attribute__((packed))
{
    cc_u32 pad;     // task offset 20
    cc_u64 stamp;   // task offset 24
} ctx_t;
```

### `cc_lc_t`

The resume-point type for stackless tasks. Like *protothreads*, it implements local continuations (lc) with `switch` / `case`: `CC_LC_RESUME()` jumps through a switch to the case identified by lc.

Protothreads store source line numbers in lc. Their main problem is that these values are **not consecutive** and may be widely dispersed, making compiler optimization more difficult. They are also constrained by source location: line numbers above 65535 do not fit in a 16-bit container.

`cc_lc_t` instead uses consecutive `__COUNTER__` values. Each function has its own starting point, and lc stores the offset from that point. Thus every function numbers its cases independently from `0` (the entry), and each case label is one greater than the previous one, regardless of its location in the file. In 16 bits, `0xFFFD` (`CC_LC_ABORT`), `0xFFFE` (`CC_LC_FINALLY`), and `0xFFFF` (`CC_LC_DONE`) are reserved, leaving values through `0xFFFC`; overflow is checked at compile time. In practice, a function rarely has more than 255 coroutine states, so the lc container could even be reduced to 8 bits.

### `cc_port_task_slot_t`

A per-thread slot containing both the current task and the most recent completion value, using thread-local storage:

```c
typedef struct _cc_port_task_slot_t
{
    cc_task_t *current;    // task currently running on this thread
    cc_uintptr ret;        // last end value saved on this thread
} cc_port_task_slot_t;

CC_PORT_THREAD_LOCAL cc_port_task_slot_t cc_port_task_slot_default;
```

`CC_PORT_THREAD_LOCAL` is `_Thread_local` in C and `thread_local` in C++. Each thread has its own slot, so one thread's `cc_task_resume()` / `cc_task_ret()` does not observe another thread's task or completion value.

For environments without thread-local storage, define `CC_PORT_THREAD_LOCAL` as empty and override `CC_PORT_TASK_SLOT()` and the related APIs.

| Field | Purpose |
|---|---|
| `current` | Task currently running on this thread, or `NULL` when no task is running. |
| `ret` | Optional completion value set by `CC_END(t, value)`, `CC_EXIT(t, value)`, or `cc_tstack_exit(value)`, obtained with `cc_task_ret()`. This value is transient and is overwritten whenever a task ends. |

### `cc_future_t` / `cc_waiter_t`

`cc_future_t` is a single-shot completion object. When a task awaits a future it is associated with it through a `cc_waiter_t` and resumed when the future is resolved or aborted. Multiple tasks can await the same future.

Futures and waiters can be defined statically and must be initialized with `{ 0 }`. The storage of a future and of any linked waiter must remain valid until resolve/abort unlinks the waiter automatically, or the caller calls `cc_future_unlink()` explicitly.

## Main Interfaces

Include `cc_task.h` to use this section's interfaces. Closure-related interfaces are declared when `CC_CFG_TASK_BLOCK=1` and require clang `-fblocks`. `cc_task_new()` also requires `CC_CFG_USE_MALLOC=1`.

See ***Control Primitives***, ***Conventional Tasks***, and ***Stackful Tasks*** in the following sections.

### `CC_TASK`

```c
#define CC_TASK(t)    ^cc_tr_e (cc_task_t *t, void *_)
```

Constructs a closure task body for `cc_task_new()`, `cc_task_init()`, or `cc_task_exec()`. `t` is the current task, and `_` is reserved.

`CC_BEGIN(t)` does not have to be the first line of the body. Local variables defined before it are declared and initialized on every entry before jumping to the resume point, making them usable at every resume point. These assignments run on every entry. Resumable code belongs between `CC_BEGIN(t)` and `CC_END(t)`.

Closures capture outer variables by value. They cannot capture `__block` variables, other blocks, or arrays directly. To capture an array, put it in a struct and capture the struct variable.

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

Writes a captured variable in a closure. Captures themselves are read-only: read them directly by name, and use `$()` only for writes, for example `for ($(i) = 0; i != 10; $(i)++)`.

### `cc_task_size`

```c
cc_size cc_task_size(cc_task_func blk);
```

Returns the bytes required to store closure task `blk`. Returns `0` for unsupported captures (`__block` or block) or a capture area larger than 65535 bytes.

The `size` passed to `cc_task_init()` must not be smaller than this value.

### `cc_task_new`

```c
cc_task_t *cc_task_new(cc_task_func blk);
```

Allocates and returns a new task without running it immediately. Returns `NULL` on failure, for the same reasons as `cc_task_size()` returning 0 or when `CC_PORT_MALLOC()` fails.

The library automatically releases task memory when the task's lifecycle ends. If `CC_PORT_MALLOC()` is overridden (for example with a custom pool), the returned address must satisfy not only `cc_task_t` alignment, but also the strictest alignment of all captured variables in the closure (e.g., 8-byte alignment when capturing `cc_u64`/`double` on ILP32, or 16-byte alignment when capturing 16-byte-aligned types on LP64).

### `cc_task_init`

```c
cc_task_t *cc_task_init(void *mem, cc_size size, cc_task_func blk);
```

Initializes a task in caller-provided `mem` without running it immediately. On success, the return value is `mem`. Returns `NULL` without modifying `mem` if `size` is smaller than `cc_task_size(blk)` or the captures are unsupported or oversized.

`mem` must remain valid throughout the task's use and satisfy both `cc_task_t` alignment and the strictest alignment of all captured variables in the closure (the library copies the compiler-generated capture layout verbatim, whose internal padding assumes the base address is aligned accordingly). The caller fully owns this memory; it is not released when the task ends.

### `cc_task_exec`

```c
cc_tr_e cc_task_exec(cc_task_func blk);
```

Replaces the current stackless task's closure body and runs it immediately, returning the new body's `cc_tr_e`. Call it only from the current stackless task body, and return that result immediately on success. No new task object is allocated; the current task's existing storage is reused.

Returns `cc_tr_error` without modifying the current task in these cases:

- The current task is stackful.
- Captures are unsupported or exceed 65535 bytes.
- The new capture area exceeds the current task's existing ctx capacity.

### `cc_task_resume`

```c
cc_tr_e cc_task_resume(cc_task_t **t);
```

The coroutine **resume** operation drives `*t`: the first call enters at the task entry, and subsequent calls continue from the latest resume point until the task suspends (yield or wait) or the chain ends.

The return value is the run's `cc_tr_e` state. `cc_tr_end` means the chain has ended with no continuation, and `*t` is the final ended task that may be automatically freed. With a continuation, `cc_tr_end` is not returned to the caller; `next` runs instead. `cc_tr_yield` or `cc_tr_wait` means the task remains at a resume point and can continue from there on the next call.

`t` is a pointer-to-pointer used for both input and output. After transfer or await, `*t` is updated to the task that should be driven next. Do not pass `NULL` or a pointer to an automatically freed task. This return value is not the completion value saved by `CC_END()`.

To drive another task chain from inside a task body, use `cc_task_resume_nested()`.

### `cc_task_resume_nested`

```c
cc_tr_e cc_task_resume_nested(cc_task_t **t);
```

Resumes `*t` from inside a running task body. The semantics are the same as `cc_task_resume()`; before returning, the current-task slot is restored to the outer task from before the call, so the outer `cc_task_resume()` can still obtain its own chain head.

### `cc_task_schedule`

```c
cc_tr_e cc_task_schedule(cc_task_t **t, cc_size max_steps);
```

Repeatedly drives `*t` while the result is `cc_tr_yield`, stopping on a non-yield result (such as `cc_tr_wait`, `cc_tr_any`, or `cc_tr_end`) or when `max_steps` steps have been executed; `max_steps == 0` means unlimited. Calls `cc_task_resume_nested()` internally and updates `*t` in the same way as `cc_task_resume()`.

### `cc_task_abort`

```c
void cc_task_abort(cc_task_t *t);
```

Marks a suspended, unfinished task so that its next `cc_task_resume()` jumps to `CC_CATCH():` when present, or directly to `CC_FINALLY():` otherwise. It has no effect on an ended task (`lc` is done). If the body has neither handler, the task simply ends.

Stackless tasks should abort themselves with `CC_THROW_ON()`, not by calling `cc_task_abort()` from within a running body.

Stackful tasks have no `CC_CATCH():` or `CC_FINALLY():`. After a suspended stackful task is marked, its suspension point `cc_tstack_yield()`, `cc_tstack_wait()`, or `cc_tstack_trans()` returns `CC_FALSE` on the next resume. The body can then detect the abort and clean up, for example with `goto cleanup;`. A stackful task can abort itself without `cc_task_abort()` by jumping directly to cleanup and returning `cc_tr_end`.

When a parent task is awaiting a child, aborting the parent does not propagate down the await chain to the child. In a task-chain scenario, you can only abort and resume the task returned by the most recent `cc_task_resume()`, that is, the current chain head; you cannot abort a parent that is awaiting.

### `cc_task_ret`

```c
cc_uintptr cc_task_ret(void);
```

Returns the most recently saved task completion value on this thread. Tasks set it through `CC_END(t[, value])` and `CC_EXIT(t[, value])`. The optional `value` leaves it unchanged when omitted, representing a `void` completion. Like `errno`, read `cc_task_ret()` immediately after the task ends.

### `cc_task_current`

```c
cc_task_t *cc_task_current(void);
```

Returns the task currently running on this thread, or `NULL` when no task is running.

### `cc_task_ended`

```c
cc_bool cc_task_ended(cc_task_t *t);
```

Returns `CC_TRUE` if `t` has ended, otherwise `CC_FALSE`. Do not pass a pointer that has been automatically freed. A pointer to a task created by `cc_task_init()` remains valid and can be queried after completion.

### `cc_task_aborted`

```c
cc_bool cc_task_aborted(cc_task_t *t);
```

Returns `CC_TRUE` if abort has been requested for `t`, otherwise `CC_FALSE`. This flag is cleared after `cc_task_exec()` successfully replaces the task body.

### `cc_task_clear_abort`

```c
void cc_task_clear_abort(cc_task_t *t);
```

Clears the abort flag on the current running task `t` (and resets `lc` when it is `CC_LC_ABORT`). `t` must be `cc_task_current()`. Use this in a stackless task's `CC_CATCH` handler or a stackful task's recovery path to handle and consume an abort so it does not propagate to the parent on completion and the task may suspend again normally.

### `CC_TASK_SIZE`

```c
#define CC_TASK_SIZE(n)    (CC_OFFSETOF(cc_task_t, ctx) + (cc_size)(n))
```

Computes the size of a task object with `n` bytes of captures or user ctx. `n` is the ctx size in bytes, not the total task length.

### `CC_CTX`

```c
#define CC_CTX(t, type)    ((type *)(t)->ctx)
```

Casts a task's `ctx` to `type *`. Conventional tasks use it to access their context. Alignment is 8 bytes on LP64 and 4 bytes on ILP32.

## Control Primitives

Control primitives are coroutine operations defined as macros in `cc_primitive.h`. They can be used in both closure and conventional stackless task bodies. Stackful coroutines use the `cc_tstack_*` function interfaces instead.

### `CC_BEGIN`

```c
CC_BEGIN(t);
```

Starts a coroutine body and jumps to the previously saved resume point. See `CC_TASK()` for an example.

`CC_BEGIN()` is fundamentally a switch-case jump, so do not write another switch-case between `CC_BEGIN()` and `CC_END()`.

### `CC_END`

```c
CC_END(t);
CC_END(t, value);
```

Ends a coroutine body and assigns the optional completion value, which goes to `cc_task_ret()`. The optional `value` is omitted for a `void` completion. Whether `CC_END(t, value)` assigns is described in the next section.

If a continuation exists after `CC_END()`, it is tail-called (see [***Important Notes***](README.md#important-notes)); otherwise, `cc_tr_end` is returned to the caller of `cc_task_resume()`.

### `CC_END` completion-value assignment rules

`CC_END(t, value)` writes the completion value only when normal or abort execution actually reaches `CC_END`:

| Body combination | Normal flow | Abort flow |
|---|---|---|
| No `CC_CATCH`, no `CC_FINALLY` | Reaches `CC_END` and assigns | Ends without `CC_END`, does not assign |
| `CC_CATCH` only | Runs to `CC_CATCH` and ends, does not assign | Jumps to `CC_CATCH`, then reaches `CC_END` and assigns |
| With `CC_FINALLY` | Jumps to `CC_FINALLY`, then reaches `CC_END` and assigns | Jumps to `CC_FINALLY`, then reaches `CC_END` and assigns |

With `CC_CATCH` and no `CC_FINALLY`, use `CC_EXIT(t, value)` before `CC_CATCH` if normal completion needs a completion value. `CC_EXIT` ends immediately and does not follow the `CC_END` paths above.

### `CC_EXIT`

```c
CC_EXIT(t);
CC_EXIT(t, value);
```

Ends immediately from anywhere in the task body. Completion values follow the same rules as `CC_END`. It does not enter `CC_FINALLY`. To end early and still run `CC_FINALLY`, use `CC_FINALIZE()`.

### `CC_FINALIZE`

```c
CC_FINALIZE(t);
```

Ends the current task early and enters `CC_FINALLY():`. Without `CC_FINALLY():`, this is the same as reaching `CC_END()` with no completion value. `CC_FINALIZE()` takes no completion value; when `CC_FINALLY` is present, the completion value comes from the following `CC_END`. `CC_EXIT()` does not enter `CC_FINALLY():`.

### `CC_YIELD`

```c
CC_YIELD(t);
```

Saves the resume point and returns `cc_tr_yield` to `cc_task_resume()`. The next `cc_task_resume()` continues from that point. Use it to voluntarily yield a time slice so other tasks can run first.

### `CC_WAIT`

```c
CC_WAIT(t);
```

Similar to `CC_YIELD()`, but returns `cc_tr_wait`. For asynchronous waiting, a coroutine submits an operation and suspends; the caller wakes it with `cc_task_resume()` when the operation completes.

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

Calls `CC_YIELD()` while `cond` is false. Useful for non-blocking polling of a condition.

### `CC_YIELD_WHILE`

```c
CC_YIELD_WHILE(t, cond);
```

Calls `CC_YIELD()` while `cond` is true.

### `CC_TRANS`

```c
CC_TRANS(t, next);
```

Symmetric coroutine transfer: suspends the current task, saves its resume point, and transfers to `next`.

The transfer directly tail-calls `next` instead of returning to the caller of `cc_task_resume()`; see [***Important Notes***](README.md#important-notes).

### `CC_AWAIT`

```c
CC_AWAIT(t, child);
CC_AWAIT(t, child, var);
```

Coroutine await: saves the current task's resume point and transfers to `child`. When `child`'s lifecycle ends, control transfers back to the current task.

The optional `var` receives `child`'s completion value.

If `child` ends through abort, its parent is aborted as well.

The transfer directly tail-calls `next` instead of returning to the caller of `cc_task_resume()`; see [***Important Notes***](README.md#important-notes).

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

Throws an "exception": when `cond` is true, the current stackless task aborts itself and jumps to `CC_CATCH():` when present, or to `CC_FINALLY():` otherwise. Without either handler, it simply ends. See `cc_task_abort()`.

### `CC_CATCH`

```c
CC_CATCH(t):
```

Catches an "exception". Place it before the optional `CC_FINALLY` and `CC_END`, and do not omit the colon. Code after `CC_CATCH():` handles abort. Completion-value rules are in [***`CC_END` completion-value assignment rules***](#cc_end-completion-value-assignment-rules). See `cc_task_abort()`.

### `CC_FINALLY`

```c
CC_FINALLY(t):
```

Runs the following code for both normal completion and abort. Place it after the optional `CC_CATCH` and before `CC_END`, and do not omit the colon.

When both handlers are present, abort runs `CC_CATCH` first and then falls through to `CC_FINALLY`; normal completion skips the CATCH body and runs only `CC_FINALLY`. Without `CC_CATCH`, both normal completion and abort enter `CC_FINALLY` directly. A task body can have at most one `CC_FINALLY`.

Cleanup code must not suspend or transfer again. `CC_EXIT` and direct `return` bypass `CC_FINALLY`. To end early and still run shared cleanup, use `CC_FINALIZE()`. Completion-value rules are in [***`CC_END` completion-value assignment rules***](#cc_end-completion-value-assignment-rules).

```c
    CC_BEGIN(t);
    CC_YIELD_UNTIL(t, uart_tx_done()); // yield while hardware busy
CC_CATCH(t):
    uart_tx_cancel();                  // abort-only cleanup
CC_FINALLY(t):
    uart_tx_release();                 // normal and abort cleanup
    CC_END(t, result);                 // completion value for either path
```

## Future

A future waits for a single asynchronous operation to complete and allows multiple tasks to wait for the same result. The interfaces are available when `CC_CFG_FUTURE=1` and do not depend on `CC_CFG_USE_MALLOC`. `#include "cc_task.h"` includes the related declarations.

### `cc_future_wake`

```c
void cc_future_wake(cc_task_t *task, void *arg);
```

Default future wake callback. Resumes `task` synchronously via `cc_task_resume_nested()`. Use only for simple cases where waiters are not managed by a `cc_runner` or external event loop and subsequent `cc_tr_yield` scheduling is not needed; for tasks inside a `cc_runner`, pass `cc_runner_wake` instead.

### `cc_future_resolve`

```c
typedef void (*cc_future_cb)(cc_task_t *task, void *arg);

cc_bool cc_future_resolve(cc_future_t *future, cc_uintptr value, cc_future_cb cb, void *arg);
```

Marks a `pending` future as `done`, stores `value`, unlinks all waiters in waiting order, delivers `value` into each waiter, and invokes `cb(task, arg)` for each waiter. Returns `CC_TRUE` on the first completion; if the future is already `done` or `aborted`, returns `CC_FALSE` and leaves the state and stored value unchanged.

`cb` must be non-`NULL`:
- Pass `cc_future_wake`: resumes all waiter tasks synchronously in waiting order.
- Pass `cc_runner_wake`: moves waiting runner-managed tasks (and any waiting ancestor runners) back to their ready queues without synchronous re-entry.
- Pass a custom callback: enqueues tasks into the caller's event loop or ready queue for deferred resumption.

### `cc_future_abort`

```c
cc_bool cc_future_abort(cc_future_t *future, cc_future_cb cb, void *arg);
```

Marks a `pending` future as `aborted`, unlinks all waiters, marks each waiter task for abort, and invokes `cb(task, arg)` for each waiter. Returns `CC_TRUE` on the first abort; returns `CC_FALSE` if the future has already completed. The `cb` contract is the same as `cc_future_resolve()`.

### `cc_future_reset`

```c
cc_bool cc_future_reset(cc_future_t *future);
```

Resets a future that is already `done` or `aborted` back to `pending` and clears the result, so the next round of operations can wait on it again. Returns `CC_TRUE` on success; if the future is still `pending`, returns `CC_FALSE`, makes no change, and leaves waiting tasks unaffected.

### `cc_future_ready` / `cc_future_aborted` / `cc_future_value`

```c
cc_bool     cc_future_ready(const cc_future_t *future);
cc_bool     cc_future_aborted(const cc_future_t *future);
cc_uintptr  cc_future_value(const cc_future_t *future);
```

- `cc_future_ready()`: returns `CC_TRUE` for both `done` and `aborted`, and `CC_FALSE` for `pending`.
- `cc_future_aborted()`: returns `CC_TRUE` only for `aborted`.
- `cc_future_value()`: returns the value stored by resolve.

### `CC_FUTURE_AWAIT`

```c
CC_FUTURE_AWAIT(t, future, waiter);
CC_FUTURE_AWAIT(t, future, waiter, var);
```

A stackless task waits for `future`. `waiter` is a `cc_waiter_t *` owned exclusively by this task, usually pointing to an object in the task's capture area or in `ctx`. `var` is optional and is a writable variable that receives the `cc_uintptr` result.

The `cc_waiter_t` that `waiter` points to must survive suspension. It is recommended to keep it in the task's capture area or in `ctx`; it must not be a stack local. `CC_FUTURE_AWAIT` is a macro, and `waiter` is evaluated more than once, so do not pass an expression with side effects.

Rules:

- future is `done`: does not suspend and keeps running; writes the result into `var` when given.
- future is `pending`: adds the current task to the waiter list and runs `CC_WAIT(t)`, returning `cc_tr_wait`.
- future is `aborted`: the task enters the abort path.
- future is resolved while waiting: resumes the current task, which continues normally and reads the same result.
- future is aborted while waiting: resumes the current task and propagates the abort.

A normal resolve/abort wake-up unlinks the waiter automatically. If the task may be aborted externally with `cc_task_abort()` while waiting, a stackless task must unlink explicitly in `CC_CATCH` or `CC_FINALLY` so the future does not keep a node that points into an ended task's context:

```c
cc_waiter_t waiter = { 0 };
cc_task_t *task = cc_task_new(CC_TASK(t)
{
    CC_BEGIN(t);
    CC_FUTURE_AWAIT(t, &s_future, &$(waiter));
CC_CATCH(t):
    cc_future_unlink(&$(waiter)); // unlink when aborted externally while waiting
CC_FINALLY(t):
    CC_END(t);
});
```

### `cc_future_link` / `cc_future_unlink`

```c
cc_bool cc_future_link(cc_future_t *future, cc_task_t *task, cc_waiter_t *waiter);
void    cc_future_unlink(cc_waiter_t *waiter);
```

`cc_future_link()` is normally called internally by `CC_FUTURE_AWAIT()` or the stackful await; it adds the specified `task` to the waiter list. It links successfully and returns `CC_TRUE` while the future is still `pending`, and returns `CC_FALSE` otherwise.

`cc_future_unlink()` removes the waiter from its future and clears its task pointer; it does nothing when the waiter is not linked. It can therefore be called repeatedly in a shared cleanup path.

Futures provide no locking or cross-thread scheduling. Linking, completing, and unlinking the same future should happen within the same cooperative execution context; cross-thread or interrupt scenarios require synchronization provided by the caller.

## Conventional Tasks

Conventional tasks use ordinary functions as bodies and are more portable; clang `-fblocks` is not required. State preserved across resume points lives in `ctx`, accessed with `CC_CTX(t, type)`. They use the same control primitives as closure tasks. Their interfaces are declared when `CC_CFG_TASK_CONV=1`, and `cc_tconv_new()` also requires `CC_CFG_USE_MALLOC=1`.

```c
typedef cc_tr_e (*cc_tconv_func)(cc_task_t *t, void *_, void *ctx);
```

Conventional and closure tasks share the same underlying model: a closure can be viewed as a `cc_tconv_func` function pointer plus a `ctx` of `ctx_size` bytes as task context.

Unlike automatic closure captures, conventional tasks require explicit ctx management. This example is equivalent to the one in the `CC_TASK` section.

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

Allocates and returns a new task without running it immediately. If `ctx != NULL`, copies `ctx_size` bytes into the task; otherwise, zero-fills that area. Returns `NULL` if `ctx_size` exceeds 65535 or `CC_PORT_MALLOC()` fails.

The library automatically releases task memory when the task's lifecycle ends.

### `cc_tconv_init`

```c
cc_task_t *cc_tconv_init(void *mem, cc_size size, cc_tconv_func func,
                         const void *ctx, cc_size ctx_size);
```

Initializes a task in caller-provided `mem` without running it immediately. On success, the return value is `mem`. Context copying and zero-filling follow `cc_tconv_new()`. Returns `NULL` without modifying `mem` if `ctx_size` exceeds 65535 or `size` is smaller than `CC_TASK_SIZE(ctx_size)`.

`mem` must remain valid throughout the task's use and be aligned for `cc_task_t`. The caller fully owns this memory; it is not released when the task ends.

### `cc_tconv_exec`

```c
cc_tr_e cc_tconv_exec(cc_tconv_func func, const void *ctx, cc_size ctx_size);
```

Replaces the current stackless task's function and runs it immediately, returning the new body's `cc_tr_e`. Call it only from the current stackless task body, and return that result immediately on success. No new task object is allocated.

`ctx_size == 0` preserves the existing ctx. A nonzero size copies or zero-fills as described above but must not exceed the current task's ctx capacity. `ctx` may overlap the current task's ctx. Replacement resets the resume point and clears the abort flag. `cc_tf_retain` and continuation links are preserved, and ctx capacity does not shrink.

Returns `cc_tr_error` without modifying the current task if it is stackful or `ctx_size` exceeds its current capacity.

## Stackful Tasks

Stackful tasks are suitable when suspension is needed inside an ordinary function call chain. Local variables and nested call frames are preserved on an independent stack. Do not use stackless macros such as `CC_BEGIN()`, `CC_YIELD()`, or `CC_AWAIT()` in a stackful body. A body can return only `cc_tr_end`. Execution is still driven by `cc_task_resume()`.

Interfaces are declared when `CC_CFG_TASK_STACKFUL=1`. Closure variants also require `CC_CFG_TASK_BLOCK=1`. `cc_tstack_new()` and `cc_tstack_conv_new()` additionally require `CC_CFG_USE_MALLOC=1`. With `CC_CFG_TASK_STACKFUL=0`, `cc_tstack_is_stackful()` remains available and always returns `CC_FALSE`. See [***Supported Platforms***](README.md#supported-platforms) for supported architectures.

A suspension API returning `CC_FALSE` means the task has been aborted. Clean up resources and return `cc_tr_end`; do not suspend again. A stackful task can abort itself by proceeding directly to cleanup and returning `cc_tr_end`; see `cc_task_abort()`. Use `cc_tstack_await()` when waiting for a child task or a future; do not use the stackless `CC_AWAIT()` / `CC_FUTURE_AWAIT()` in a stackful task body.

Stackful coroutines can suspend in nested functions at any call depth, avoiding the async/await propagation requirement of stackless coroutines. This example is equivalent to the one in [***Example***](README.md#example), but `func_b` is an ordinary function that can suspend without becoming a child coroutine.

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

Output:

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

Returns `CC_TRUE` if `t` is stackful, otherwise `CC_FALSE`. Do not pass `NULL` when stackful support is enabled.

### `cc_tstack_size`

```c
cc_size cc_tstack_size(cc_size stack_size, cc_task_func blk);
```

Returns the bytes required for a closure stackful task, including the task header, capture area, and `stack_size` bytes of stack. Returns `0` for unsupported captures (`__block` or block), captures larger than 65535 bytes, zero `stack_size`, or total-size overflow.

The `size` passed to `cc_tstack_init()` must not be smaller than this value.

### `cc_tstack_new`

```c
cc_task_t *cc_tstack_new(cc_size stack_size, cc_task_func blk);
```

Allocates and returns a new task without running it immediately. Returns `NULL` on failure, for the same reasons as `cc_tstack_size()` returning 0 or when `CC_PORT_MALLOC()` fails.

The library automatically releases task memory when the task's lifecycle ends. Closure capture rules are the same as for `cc_task_new()`.

### `cc_tstack_init`

```c
cc_task_t *cc_tstack_init(void *mem, cc_size size, cc_task_func blk);
```

Initializes a task in caller-provided `mem` without running it immediately. On success, the return value is `mem`. `mem` must be at least 8-byte aligned and also satisfy the strictest alignment of any captured variables in the closure (for example, 16-byte alignment when capturing 16-byte-aligned types on LP64). Returns `NULL` without modifying `mem` if `size` is smaller than `cc_tstack_size()` or the captures are unsupported or oversized.

`mem` must remain valid throughout the task's use. The caller fully owns this memory; it is not released when the task ends.

### `cc_tstack_exec`

```c
cc_tr_e cc_tstack_exec(cc_task_func blk);
```

Replaces the current stackful task's closure body and restarts it on the same stack. Call it only from the current stackful task body. Success does not return to the original body. No new task object is allocated, and the stack capacity is unchanged.

Returns `cc_tr_error` without modifying the current task in these cases:

- The current task is not a running stackful task.
- Captures are unsupported or exceed 65535 bytes.
- The new capture area exceeds the current task's existing ctx capacity.

### `cc_tstack_conv_new`

```c
cc_task_t *cc_tstack_conv_new(cc_tconv_func func, const void *ctx,
                              cc_size ctx_size, cc_size stack_size);
```

Allocates and returns a new task without running it immediately. If `ctx != NULL`, copies `ctx_size` bytes into the task; otherwise, zero-fills that area. Returns `NULL` if `ctx_size` exceeds 65535, `stack_size` is zero, the total size overflows, or `CC_PORT_MALLOC()` fails.

The library automatically releases task memory when the task's lifecycle ends.

### `cc_tstack_conv_init`

```c
cc_task_t *cc_tstack_conv_init(void *mem, cc_size size, cc_tconv_func func,
                               const void *ctx, cc_size ctx_size);
```

Initializes a task in caller-provided `mem` without running it immediately. On success, the return value is `mem`. Context copying and zero-filling follow `cc_tconv_new()`. `mem` must be 8-byte aligned. Returns `NULL` without modifying `mem` if `ctx_size` exceeds 65535 or `size` cannot hold the task, ctx, and stack.

`mem` must remain valid throughout the task's use. The caller fully owns this memory; it is not released when the task ends.

### `cc_tstack_conv_exec`

```c
cc_tr_e cc_tstack_conv_exec(cc_tconv_func func, const void *ctx, cc_size ctx_size);
```

Replaces the current stackful task's function and restarts it on the same stack. Call it only from the current stackful task body. Success does not return to the original body. No new task object is allocated, and the stack capacity is unchanged.

`ctx_size == 0` preserves the existing ctx. A nonzero size copies or zero-fills as described above but must not exceed the current task's ctx capacity. `ctx` may overlap the current task's ctx. Replacement resets the resume point and clears the abort flag. `cc_tf_retain` and continuation links are preserved, and ctx capacity does not shrink.

Returns `cc_tr_error` without modifying the current task if it is not a running stackful task, or `ctx_size` exceeds its current capacity.

### `cc_tstack_yield`

```c
cc_bool cc_tstack_yield(void);
```

Saves the resume point and returns `cc_tr_yield` to `cc_task_resume()`. The next `cc_task_resume()` continues from that point. Use it to voluntarily yield a time slice so other tasks can run first. It can be used in nested functions.

Returns `CC_TRUE` on normal resume and `CC_FALSE` if the task was aborted.

### `cc_tstack_wait`

```c
cc_bool cc_tstack_wait(void);
```

Similar to `cc_tstack_yield()`, but returns `cc_tr_wait`. For asynchronous waiting, a coroutine submits an operation and suspends; the caller wakes it with `cc_task_resume()` when the operation completes.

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

Calls `cc_tstack_yield()` while `cond` is false, making it useful for non-blocking polling. Returns `CC_TRUE` when `cond` becomes true and `CC_FALSE` on abort.

### `cc_tstack_yield_while`

```c
cc_bool cc_tstack_yield_while(cond);
```

Calls `cc_tstack_yield()` while `cond` is true. Returns `CC_TRUE` when `cond` becomes false and `CC_FALSE` on abort.

### `cc_tstack_trans`

```c
cc_bool cc_tstack_trans(cc_task_t *next);
```

Symmetric coroutine transfer: suspends and saves the current task's resume point, then transfers to `next`.

Returns `CC_TRUE` on normal resume and `CC_FALSE` on abort. If `next` is also stackful, it must not be running or already ended.

### `cc_tstack_await_task`

```c
cc_bool cc_tstack_await_task(cc_task_t *child, cc_uintptr *value);
```

Waits in a stackful task for the child task `child` to end.

Returns `CC_TRUE` when the child ends normally; when `value != NULL`, the child's end value is written to `*value`. Returns `CC_FALSE` when the child or the current task is aborted.

### `cc_tstack_await_future`

```c
cc_bool cc_tstack_await_future(cc_future_t *future, cc_uintptr *value);
```

Waits in a stackful task for a future; the declaration and implementation are provided when `CC_CFG_FUTURE=1`. When the future is already done, returns `CC_TRUE` directly and optionally stores the result into `*value`; when pending, it suspends with a local waiter on the current stackful task's stack, then resumes after resolve and returns `CC_TRUE`.

Returns `CC_FALSE` when the future or the current task is aborted; in that case there is no need to call `cc_future_unlink()`.

### `cc_tstack_await`

```c
cc_tstack_await(x);
cc_tstack_await(x, &value);
```

Generic await for stackful tasks. `x` can be a `cc_task_t *` task or a `cc_future_t *` future, dispatched to `cc_tstack_await_task()` or `cc_tstack_await_future()` according to the argument type. The second argument is an optional `cc_uintptr *` that receives the completion value.

### `cc_tstack_exit`

```c
void cc_tstack_exit(cc_uintptr ret);
```

Ends immediately at any call depth. `ret` follows the same completion-value rules as `CC_END(t, value)` and can be read with `cc_task_ret()`. This function does not return, and skipped C frames are not unwound.

### `cc_tstack_eh`

```c
cc_tstack_eh(op, label);
```

Evaluates `op` once. If its result is `CC_FALSE`, executes `goto label`.

```c
cc_tstack_eh(cc_tstack_wait(), cleanup);
cleanup:
    return cc_tr_end;
```

### `cc_tstack_canary_hit`

```c
cc_bool cc_tstack_canary_hit(cc_task_t *t);
```

Returns `CC_TRUE` if the 16-byte canary at the bottom of the coroutine stack has been overwritten, otherwise `CC_FALSE`. This only detects that stack usage has reached the bottom region and does not replace full stack-overflow protection.

## Task Concurrency

`cc_runner` combines multiple stackless or stackful tasks into an awaitable task group that runs cooperatively on a single thread. The interfaces are declared when `CC_CFG_RUNNER=1`. The `new` interfaces also require `CC_CFG_USE_MALLOC=1`. An empty runner (`n == 0`) can be created and later filled with `cc_runner_add()`.

A runner is itself a `cc_task_t` and is driven with `cc_task_resume()`. Each resume of a runner runs the task at the head of the ready queue. After a task yields, it returns to the tail of the ready queue.

After a task waits, `cc_runner_wake()` appends the task and any waiting ancestor runners to their ready tails without executing them immediately; the caller later drives the top-level runner with `cc_task_resume()` or `cc_task_schedule()`. Use this notification-only path when an external scheduler drives the tasks.

Alternatively, call `cc_task_resume(&member)` to wake and immediately resume a waiting task in the runner. Direct resume updates `*t` to the top-level runner.

A task that ends is removed from the group. If no ready tasks remain but waiting tasks are still present, the runner returns `cc_tr_wait`. The runner ends only after every task in the group has ended.

From another task, use `CC_AWAIT(t, runner)` to wait for the entire group, providing join-all semantics. Runners can be nested. Awaiting a runner only waits for the group; it does not aggregate the completion values of its child tasks.

A runner has join-all semantics by default. Switch it to join-any with `cc_runner_set_join_any(runner, &any)`, and the runner writes each child completion individually into `any` instead of waiting for the whole group:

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

Driving the runner from another stackless task (`any` must survive suspension, e.g. as a captured variable or `ctx` field):

```c
cc_runner_set_join_any(runner, &$(any));
do
{
    CC_AWAIT(t, runner); // non-last returns keep runner alive; last sets any.last == CC_TRUE and ends runner
    // use any.task, any.ret, any.seq, any.last
} while (!any.last);
```

`cc_task_abort(runner)` immediately aborts every task in the runner tree and moves waiting tasks onto the ready queue; after the runner is resumed, those tasks are woken with abort, and when the runner ends it also propagates abort to its awaiting parent. To cancel the remaining tasks in the group without marking the runner itself aborted (for example, cancelling losers after the first result arrives in join-any mode), use `cc_runner_cancel()`. Tasks that were waiting on a future or another event must clean up themselves on paths such as `CC_CATCH`, for example with `cc_future_unlink()`.

At creation, each task must not have ended and must not already belong to another runner. Tasks added to a runner must be distinct. Except for the current task, input tasks must also have no continuation. The current task can include itself in a new runner, but must then use `CC_TRANS(t, runner)` to transfer execution to it.

In join-any mode, each non-last child completion writes `*any` and returns `cc_tr_any` (or resumes the awaiting parent); the last child completion writes `*any` with `last == CC_TRUE` and ends the runner directly with `cc_tr_end`. The completion sequence `seq` starts at `0` and increments per result. The task pointer in the result may already have been auto-freed; it serves only as an identity, and the caller decides whether it can be dereferenced. When runners are nested, inner join-any reports do not bubble to an outer runner: the outer runner converts an inner `cc_tr_any` into `cc_tr_yield` and keeps driving it (so enabling join-any on a nested inner runner is not recommended), reporting the inner runner as a regular member when it ends.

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

When the last live child ends, `last` is set to `CC_TRUE` and the runner ends directly; no extra resume or `CC_AWAIT` is required.

### `cc_runner_cancel`

```c
void cc_runner_cancel(cc_task_t *runner);
```

Immediately aborts every task in the runner tree and moves waiting tasks onto the ready queue without setting `cc_tf_abort` on `runner` itself; it is a no-op if the runner has already ended. When the runner ends, abort does not propagate to its awaiting parent. In a join-any race, after taking the first result, switch back to join-all and cancel to wait for the remaining tasks to clean up:

```c
cc_runner_set_join_any(runner, CC_NULL);
cc_runner_cancel(runner);
CC_AWAIT(t, runner); // wait for remaining members to clean up without aborting t
```

### `cc_runner_wake`

```c
void cc_runner_wake(cc_task_t *task, void *arg);
```

Appends a waiting `task` and every waiting ancestor runner to their ready tails without resuming them immediately. The caller drives the top-level runner later. Unlike direct `cc_task_resume()`, this notification-only path neither runs the member immediately nor updates `*t`. It can be passed directly as the `cb` argument to `cc_future_resolve()` / `cc_future_abort()`.

### `cc_runner_set_join_any`

```c
void cc_runner_set_join_any(cc_task_t *runner, CC_OUT CC_NULLABLE cc_runner_any_t *any);
```

Sets the join-any output slot of a runner that has not ended. Passing a non-`NULL` `any` enables join-any and writes each child completion into `*any` (the storage of `*any` must remain valid while join-any is enabled and the runner has not ended); passing `CC_NULL` restores join-all semantics.

### `cc_runner_size`

```c
cc_size cc_runner_size(int n);
```

Returns the number of bytes required to create a runner with `n` initial tasks, including the task header and internal nodes. `n` may be `0`. Returns `0` if `n < 0` or the internal context exceeds 65535 bytes.

The `size` passed to `cc_runner_init_n()` and `cc_runner_init_a()` must not be smaller than this value. Extra bytes that fit whole nodes become free slots for later `cc_runner_add()`.

### `cc_runner_new`

```c
#define cc_runner_new(...) cc_runner_new_n(CC_NARG(__VA_ARGS__), ##__VA_ARGS__)
```

A variadic convenience macro that counts the tasks automatically. Allocates and returns a new runner containing these tasks without running it immediately. `cc_runner_new()` creates an empty runner. Returns `NULL` on failure, leaving the input tasks unchanged.

When the runner's lifecycle ends, the library automatically frees its memory; tasks in the group retain the memory-management semantics of their respective creation functions.

### `cc_runner_new_n`

```c
cc_task_t *cc_runner_new_n(int n, ...);
```

Works like `cc_runner_new()`, but takes an explicit task count. The `n` argument must be followed by `n` task pointers. `n` may be `0`. Returns `NULL` if `n < 0`, a task does not meet the creation requirements, or `CC_PORT_MALLOC()` fails.

### `cc_runner_new_a`

```c
cc_task_t *cc_runner_new_a(int n, cc_task_t *const tasks[]);
```

Array form of `cc_runner_new_n()`, where `tasks` points to `n` task pointers. All other rules are the same.

### `cc_runner_init_n`

```c
cc_task_t *cc_runner_init_n(void *mem, cc_size size, int n, ...);
```

Initializes a runner in caller-provided `mem` without running it immediately. The `n` argument must be followed by `n` task pointers. `n` may be `0`. On success, returns `mem`. Returns `NULL`, leaving the input tasks unchanged, if `size` is smaller than `cc_runner_size(n)` or a task does not meet the creation requirements. Extra bytes beyond `cc_runner_size(n)` that fit whole nodes become free slots.

`mem` must remain valid for the runner's entire lifetime and be aligned to `cc_task_t`. This interface performs no allocation itself and does not free `mem` when the runner ends.

### `cc_runner_init_a`

```c
cc_task_t *cc_runner_init_a(void *mem, cc_size size, int n, cc_task_t *const tasks[]);
```

Array form of `cc_runner_init_n()`, where `tasks` points to `n` task pointers. All other rules are the same.

### `cc_runner_add`

```c
cc_bool cc_runner_add(cc_task_t *runner, cc_task_t *task);
```

Adds `task` to a `runner` that has not ended, returning `CC_TRUE` on success. `task` must not be the runner itself, the currently running task, or a task already managed by another runner; all other creation requirements apply. When adding to an aborted or cancelled runner, the new task is immediately marked for abort.

When adding a task, the runner preferentially reuses a free internal node. A runner created by `cc_runner_new*()` allocates a node with `CC_PORT_MALLOC()` when none is free; a retained runner created by `cc_runner_init*()`, and any runner when `CC_CFG_USE_MALLOC=0`, uses only free nodes and returns `CC_FALSE` when the pool is empty. Returns `CC_FALSE`, without modifying `task`, if the runner has ended, the task does not meet the requirements, the task count reaches the limit, or no node is available. If external code adds a task while the runner is waiting, it must resume the runner again.

## Platform Porting and Feature Trimming

### `cc_config.h`

Feature switches default to `1` and must be either `0` or `1`. Override them at compile time with `-D`, for example `-DCC_CFG_TASK_STACKFUL=0`.

`CC_CONFIG_INCLUDE` can include a project-provided configuration file, for example `-DCC_CONFIG_INCLUDE='"my_config.h"'`.

| Macro | Effect when set to `0` |
|---|---|
| `CC_CFG_USE_MALLOC` | No `new`; only `init` remains. malloc/free are not required |
| `CC_CFG_TASK_BLOCK` | No closure tasks |
| `CC_CFG_TASK_CONV` | No conventional tasks |
| `CC_CFG_TASK_STACKFUL` | No stackful tasks. `cc_tstack_is_stackful()` remains available and always returns `CC_FALSE`; `cc_swap.h` is empty |
| `CC_CFG_RUNNER` | No runner task groups or `cc_runner_*` interfaces |
| `CC_CFG_FUTURE` | No `cc_future_t` / `cc_waiter_t` or other future types, and no `cc_future_*` implementations or `cc_tstack_await_future()`; using `CC_FUTURE_AWAIT()` fails to compile, and `cc_tstack_await()` accepts only tasks |
| `CC_CFG_RUNTIME_CHK` | Skip public-API argument/task-state validation and selected internal runtime sanity checks. The caller must satisfy all preconditions; violations have undefined behavior |

`CC_CFG_TASK_BLOCK=1` requires clang `-fblocks`; compilation fails when `__BLOCKS__` is unavailable.

With `CC_CFG_TASK_STACKFUL=0`, no architecture assembly is used. Stackless coroutines require only LP64 or ILP32 (including Windows LLP64). When enabled, supported architectures are listed under [***Supported Platforms***](README.md#supported-platforms).

`CC_CFG_RUNTIME_CHK=0` is intended for trusted inputs and size- or speed-critical builds. Allocation failures are still handled, compile-time checks remain active, and control flow required for correct task execution is unchanged.

### `cc_port.h`

All platform services used by the library go through these macros. Defaults are the C runtime's `malloc` and `free`, plus the compiler's `__builtin_memcpy`, `__builtin_memmove`, and `__builtin_memset`. Failure traps.

Individual macros can be overridden with `-D`, or a project port file can be included with `-DCC_PORT_INCLUDE='"my_port.h"'`.

| Macro | Default | Purpose |
|---|---|---|
| `CC_PORT_MALLOC(n)` | `malloc(n)` | Allocates memory. Used only with `CC_CFG_USE_MALLOC=1` |
| `CC_PORT_FREE(p)` | `free(p)` | Frees memory |
| `CC_PORT_MEMCPY(d, s, n)` | `__builtin_memcpy` | Copies memory |
| `CC_PORT_MEMMOVE(d, s, n)` | `__builtin_memmove` | Copies memory; source and destination may overlap |
| `CC_PORT_MEMSET(d, c, n)` | `__builtin_memset` | Zero-fills memory |
| `CC_PORT_THREAD_LOCAL` | `_Thread_local` in C, `thread_local` in C++ | Storage class for the task slot |
| `CC_PORT_TASK_SLOT()` | Default slot `cc_port_task_slot_default` | Per-thread task slot |
| `CC_PORT_CURRENT_TASK()` | `current` in the slot | Returns the current task |
| `CC_PORT_SET_CURRENT_TASK(t)` | Writes `current` and returns the previous value | Sets the current task |
| `CC_PORT_TASK_RET()` | `ret` in the slot | Most recent completion value |
| `CC_PORT_SET_TASK_RET(ret)` | Writes `ret` | Sets the completion value |
| `CC_PORT_PANIC(e)` | `cc_port_panic(__FILE__, __LINE__, (e))` | Failure exit with file and line information |
| `CC_PORT_ASSERT(c)` | Calls `CC_PORT_PANIC` if the condition is false | Empty when `-DCC_NDEBUG` is defined |

The slot fields are defined by `cc_port_task_slot_t`. In environments without thread-local storage, define `CC_PORT_THREAD_LOCAL` as empty and override `CC_PORT_TASK_SLOT()` and the related APIs. If only `CC_PORT_TASK_SLOT()` is replaced, `current` and `ret` both use the new slot.

`cc_port.c` provides the default slot and a weak `cc_port_panic()` that prints nothing and immediately executes `__builtin_trap()`. A project can provide a strong function with the same name that prints the location and then resets. If both `CC_PORT_TASK_SLOT()` and `CC_PORT_PANIC()` are replaced, `cc_port.c` does not need to be linked.

### `cc_swap.h`

When `CC_CFG_TASK_STACKFUL=1`, this header expands for the compilation target. Stackful tasks use it internally to switch contexts without calling the operating system. It is empty when `CC_CFG_TASK_STACKFUL=0`. See [***Supported Platforms***](README.md#supported-platforms) for the architecture list.

`cc_swap(save, load, arg)` saves the callee-saved registers to the current stack, writes the stack pointer to `*save`, and then resumes the `load` context. `arg` is the value returned by this swap. `cc_swap_start(save, top, size, entry, arg)` also saves the current context and then enters `entry(arg)` on the new stack. `top` is 16-byte aligned, and the stack range is `[top - size, top)`. `entry` must not return. On Windows, `size` is used to populate the TEB stack limits; other platforms ignore it.

A saved context can be resumed only on its original thread. CET shadow stacks and Arm GCS are not switched. On x86, `endbr` is emitted only for IBT.

An unsupported architecture causes a compile-time `cc_swap: unsupported architecture` error. If RISC-V `__riscv_flen` is neither 32 nor 64, compilation fails with `cc_swap: unsupported RISC-V FLEN`. With F (`flen == 32`) and D (`flen == 64`), registers `fs0`–`fs11` are saved. RV32E never saves floating-point registers. AArch64 saves `d8`–`d15` when `__ARM_FP` is defined. ARM32 saves VFP registers when `__ARM_FP` is defined and `__SOFTFP__` is not.
