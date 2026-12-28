#!/bin/sh
# Thumb-1 codegen regression for cc_swap_start.
#
# Thumb-1 LDR (immediate) only addresses r0-r7, so cc_swap_start uses r4 as the
# scratch that loads the fifth stack argument. The caller's r4-r7/lr must be
# saved *before* r4 is overwritten, otherwise the saved frame contains arg
# instead of the caller's r4 and cc_swap restores the wrong value.
#
# The check compiles cc_swap_compile_check.c to assembly for both Thumb-1
# targets and asserts the instruction order inside cc_swap_start:
#   push {r4, r5, r6, r7, lr}   must come before   ldr r4, [sp, #20]
# and the unscaled "ldr r4, [sp]" must not appear.

set -eu

CC=${CC:-clang}
SRC=${SRC:-../cc_task}
TEST=${TEST:-.}
OUT=${OUT:-out_dir}
INC=${INC:--I$SRC}
CFLAGS=${CFLAGS:--std=gnu11 -O2 -g -Wall -Wextra -Werror -fblocks}
CFG_FLAGS=${CFG_FLAGS:--DCC_CFG_USE_MALLOC=1 -DCC_CFG_TASK_BLOCK=1 -DCC_CFG_TASK_CONV=1 -DCC_CFG_TASK_STACKFUL=1 -DCC_CFG_FUTURE=1 -DCC_CFG_RUNTIME_CHK=1}

mkdir -p "$OUT"

for t in thumbv6m-none-eabi thumbv8m.base-none-eabi; do
    printf '[check] thumb1 codegen %-28s ' "$t"

    # shellcheck disable=SC2086
    "$CC" $CFG_FLAGS $CFLAGS $INC --target="$t" -S "$TEST/cc_swap_compile_check.c" -o "$OUT/cc_swap_$t.s"

    # keep only the cc_swap_start body (up to the first blank line)
    awk '/^cc_swap_start:/{f=1} f{print} f&&/^$/{exit}' "$OUT/cc_swap_$t.s" > "$OUT/cc_swap_$t.body"

    grep -q 'push[[:space:]]*{r4, r5, r6, r7, lr}' "$OUT/cc_swap_$t.body" || {
        echo "FAIL: no push {r4, r5, r6, r7, lr}"
        cat "$OUT/cc_swap_$t.body"
        exit 1
    }
    grep -q 'ldr[[:space:]]*r4, \[sp, #20\]' "$OUT/cc_swap_$t.body" || {
        echo "FAIL: no ldr r4, [sp, #20]"
        cat "$OUT/cc_swap_$t.body"
        exit 1
    }
    if grep -q 'ldr[[:space:]]*r4, \[sp\]' "$OUT/cc_swap_$t.body"; then
        echo "FAIL: unscaled ldr r4, [sp] (r4 clobbered before save)"
        cat "$OUT/cc_swap_$t.body"
        exit 1
    fi

    first=$(grep -n 'push[[:space:]]*{r4, r5, r6, r7, lr}' "$OUT/cc_swap_$t.body" | head -1 | cut -d: -f1)
    second=$(grep -n 'ldr[[:space:]]*r4, \[sp, #20\]' "$OUT/cc_swap_$t.body" | head -1 | cut -d: -f1)
    if [ -z "$first" ] || [ -z "$second" ] || [ "$first" -ge "$second" ]; then
        echo "FAIL: push {r4-r7, lr} must precede ldr r4, [sp, #20]"
        cat "$OUT/cc_swap_$t.body"
        exit 1
    fi

    echo "ok"
done
