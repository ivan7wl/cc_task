// SPDX-License-Identifier: Apache-2.0

#ifndef CC_RUNNER_H
#define CC_RUNNER_H

// A runner runs several tasks concurrently as one awaitable task group.
// Resume it with cc_task_resume() to advance one task in the group at a time,
// or use CC_AWAIT(t, runner) to wait until any/all tasks end. Default join-all.
//
// Join-any mode:
// set cc_runner_set_join_any() true, then CC_AWAIT or cc_task_resume() as normal.
// On cc_tr_any or CC_AWAIT resumed, call cc_runner_get_any() for the completed task.
// After last task completed, do one final CC_AWAIT or cc_task_resume() until cc_tr_end.
// A nested join-any runner bubbles reports only while the outer runner is also join-any.

#include "cc_pp.h"
#include "cc_types.h"

#ifdef __cplusplus
extern "C" {
#endif

#if CC_CFG_RUNNER

typedef struct _cc_runner_any_t
{
    cc_task_t *task; // completed task; caller guarantees dereference safety
    cc_uintptr ret;  // completed task end value
    cc_u16     seq;  // zero-based join-any sequence
    cc_bool    last; // CC_TRUE while no live tasks remain after this completion
} cc_runner_any_t;

void cc_runner_abort(cc_task_t *runner);

/** Abort all tasks in runner without marking runner itself aborted. No-op if already ended. */
void cc_runner_cancel(cc_task_t *runner);

/** Append a waiting task and any waiting ancestor runners to their ready tails without resuming.
 *  The caller drives the runner later; matches cc_future_cb. No-op if already ready. */
void cc_runner_wake(cc_task_t *task, void *arg);

/** Advance *runner repeatedly while it yields, up to max_steps (0 means unlimited).
 *  Stops on a non-yield result or when max_steps is reached, updating *runner like cc_task_resume(). */
cc_tr_e cc_runner_schedule(CC_INOUT cc_task_t **runner, cc_size max_steps);

/** Set the join-any mode of a runner that has not ended. */
void cc_runner_set_join_any(cc_task_t *runner, cc_bool enable);

/** Read the latest join-any result after a completion notification. */
void cc_runner_get_any(cc_task_t *runner, CC_OUT cc_runner_any_t *out);

/** Return bytes required for n initial tasks, or 0 on failure. */
cc_size cc_runner_size(int n);

/** Initialize a retained runner on mem, with n variadic tasks.
 *  size must be >= cc_runner_size(n). Input tasks must be distinct and not
 *  already managed by a runner. Return NULL on failure. */
cc_task_t *cc_runner_init_n(void *mem, cc_size size, int n, ...);

/** Array form of cc_runner_init_n(). Return NULL on failure. */
cc_task_t *cc_runner_init_a(void *mem, cc_size size, int n, cc_task_t *const tasks[]);

#if CC_CFG_USE_MALLOC

/** Return a runner with n variadic tasks, or NULL on failure.
 *  Input tasks must be distinct and not already managed by a runner. */
cc_task_t *cc_runner_new_n(int n, ...);

/** Array form of cc_runner_new_n(). Return NULL on failure. */
cc_task_t *cc_runner_new_a(int n, cc_task_t *const tasks[]);

/** Convenience wrapper of cc_runner_new_n() for a variadic task list */
#define cc_runner_new(...) cc_runner_new_n(CC_NARG(__VA_ARGS__), ##__VA_ARGS__)

/** Add a task into runner. Return CC_FALSE on failure.
 *  Input task must not already managed by any runner.
 *  A task added to an aborted or cancelled runner is immediately marked for abort. */
cc_bool cc_runner_add(cc_task_t *runner, cc_task_t *task);

#endif // CC_CFG_USE_MALLOC

#endif // CC_CFG_RUNNER

#ifdef __cplusplus
}
#endif

#endif // CC_RUNNER_H
