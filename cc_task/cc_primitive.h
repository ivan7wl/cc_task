// SPDX-License-Identifier: Apache-2.0

#ifndef CC_PRIMITIVE_H
#define CC_PRIMITIVE_H

// task body control primitives

#include "cc_port.h"

//--------------------------------------------------------------------------------------------------------
// body primitives

// begin of the task body, jump to yield or wait location
#define CC_BEGIN(t)                 CC_UNUSED(_); { CC_REDISP_: __attribute__((unused)); CC_LC_RESUME((t)->lc)

// internal: finish t and tail-call its parent directly from the 3-arg task body
#define CC_RETURN_END_(t)           do                                                              \
                                    {                                                               \
                                        cc_task_t *cc_up_ = cc_task_finish((t));                    \
                                        if (!cc_up_) { return cc_tr_end; }                          \
                                        return cc_task_call(cc_up_, cc_up_, cc_up_->ctx);           \
                                    } while (0)

// end of the task body, and assign the optional end value which goes to cc_task_ret()
// usage: CC_END(t) or CC_END(t, end_value)
// CC_END(t, value) assigns value only when [normal, abort] execution reaches CC_END:
//   no CATCH/FINALLY: [normal] reach CC_END and assign; [abort] end task without CC_END, no assign
//   CATCH only:       [normal] run to CATCH then end, no assign; [abort] jump to CATCH, then reach CC_END and assign
//   with FINALLY:     [normal] and [abort] both jump to FINALLY, then reach CC_END and assign
#define CC_END(t, ...)              __VA_OPT__(CC_PORT_SET_TASK_RET((cc_uintptr)(__VA_ARGS__));)    \
                                    break;                                                          \
                                    case CC_LC_DONE: return cc_tr_end;                              \
                                    CC_LC_END((t)->lc);                                             \
                                    CC_RETURN_END_(t); }

// exit the task right here, the optional end value goes to cc_task_ret()
// usage: CC_EXIT(t) or CC_EXIT(t, end_value)
// CC_END() still has to close the body at the end
#define CC_EXIT(t, ...)             do                                                              \
                                    {                                                               \
                                        __VA_OPT__(CC_PORT_SET_TASK_RET((cc_uintptr)(__VA_ARGS__));)\
                                        CC_RETURN_END_(t);                                          \
                                    } while (0)

//--------------------------------------------------------------------------------------------------------

// throw an abort from inside a stackless task when condition is true, jump to CC_CATCH() or CC_FINALLY():
#define CC_THROW_ON(t, condition)   do if (CC_UNLIKELY(condition))                                  \
                                    {                                                               \
                                        cc_task_abort(t);                                           \
                                        goto CC_REDISP_;                                            \
                                    } while (0)

// catch an abort from cc_task_abort() and CC_THROW_ON()
// normal completion that reaches CC_CATCH ends the task and skips CC_END,
// unless CC_FINALLY is present: then it jumps to CC_FINALLY and still runs CC_END
// use CC_EXIT() beforehand when a normal end value is needed without CC_FINALLY
// usage: CC_CATCH(t):
// cc_task_abort(target) marks a suspended target; resume it to jump to CC_CATCH()
// for self abort use CC_THROW_ON()
#define CC_CATCH(t)                 do                                                              \
                                    {                                                               \
                                        (t)->lc = CC_LC_FINALLY;                                    \
                                        goto CC_REDISP_;                                            \
                                    } while (0);                                                    \
                                    case CC_LC_ABORT

// leave the body early and still run CC_FINALLY(); CC_EXIT() does not
// usage: CC_FINALIZE(t)
#define CC_FINALIZE(t)              do                                                              \
                                    {                                                               \
                                        (t)->lc = CC_LC_FINALLY;                                    \
                                        goto CC_REDISP_;                                            \
                                    } while (0)

// run the following code on both normal completion and abort
// usage: CC_FINALLY(t): place it after CC_CATCH() and before CC_END()
#define CC_FINALLY(t)               CC_FALLTHROUGH; default

//--------------------------------------------------------------------------------------------------------

// yield to the owner, the task stays resumable
#define CC_YIELD(t)                 CC_LC_SET_AND_YIELD((t)->lc, cc_tr_yield)

// park until the owner resumes the task again
#define CC_WAIT(t)                  CC_LC_SET_AND_YIELD((t)->lc, cc_tr_wait)

// keep yielding to the owner until cond is true
#define CC_YIELD_UNTIL(t, cond)     do                                                              \
                                    {                                                               \
                                        CC_LC_SET((t)->lc);                                         \
                                        if (!(cond)) { return cc_tr_yield; }                        \
                                    } while (0)

#define CC_YIELD_WHILE(t, cond)     CC_YIELD_UNTIL((t), !(cond))

//--------------------------------------------------------------------------------------------------------

// symmetric transfer to nxt task with best effort tail call
#define CC_TRANS(t, nxt)            do                                                              \
                                    {                                                               \
                                        cc_task_t *cc_nxt_ = (nxt);                                 \
                                        CC_LC_SET_AND_YIELD((t)->lc,                                \
                                            cc_task_call(cc_nxt_, cc_nxt_, cc_nxt_->ctx));          \
                                    } while (0)

// await child completion and continue here, optionally acquire the child's end value
// usage: CC_AWAIT(t, child) or CC_AWAIT(t, child, var) to assign child's end value to var
#define CC_AWAIT(t, child, ...)     do                                                              \
                                    {                                                               \
                                        cc_task_t *cc_child_ = (child);                             \
                                        cc_child_->next = (t);                                      \
                                        CC_TRANS((t), cc_child_);                                   \
                                        __VA_OPT__((__VA_ARGS__) = cc_task_ret();)                  \
                                    } while (0)

#endif // CC_PRIMITIVE_H
