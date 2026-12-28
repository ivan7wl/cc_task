#!/bin/sh
# Thumb-1 execution regression for cc_swap_start, run under qemu-system-arm.
#
# Thumb-1 LDR (immediate) only addresses r0-r7, so cc_swap_start uses r4 as the
# scratch that loads the fifth stack argument. The caller's r4-r7/lr must be
# saved *before* r4 is overwritten, otherwise the saved frame contains arg
# instead of the caller's r4 and cc_swap restores the wrong value.
#
# cc_swap_thumb1_qemu.c is a bare-metal program (no libc, no semihosting) that
# puts a live magic value in r4 across cc_swap_start, switches straight back
# with cc_swap, and writes 1 (pass) or 2 (fail) to a fixed RAM address. This
# script builds it for both Thumb-1 targets, boots it under qemu-system-arm and
# reads the result word through the QEMU monitor (xp /x).
#
# qemu-system-arm and socat are optional: when either is missing the check is
# skipped, so host-only builds keep working.
#
# Usage: cc_swap_thumb1_qemu.sh
#   CC, SRC, TEST, OUT, INC, CFLAGS, CFG_FLAGS, QEMU, SOCAT, RUN_SECS

set -eu

CC=${CC:-clang}
SRC=${SRC:-../cc_task}
TEST=${TEST:-.}
OUT=${OUT:-out_dir}
INC=${INC:--I$SRC}
CFLAGS=${CFLAGS:--std=gnu11 -O2 -g -Wall -Wextra -Werror -fblocks}
CFG_FLAGS=${CFG_FLAGS:--DCC_CFG_USE_MALLOC=1 -DCC_CFG_TASK_BLOCK=1 -DCC_CFG_TASK_CONV=1 -DCC_CFG_TASK_STACKFUL=1 -DCC_CFG_FUTURE=1 -DCC_CFG_RUNTIME_CHK=1}
QEMU=${QEMU:-qemu-system-arm}
SOCAT=${SOCAT:-socat}
RESULT_ADDR=0x20000008
RUN_SECS=${RUN_SECS:-1}

mkdir -p "$OUT"

if ! command -v "$QEMU" >/dev/null 2>&1; then
    echo "[check] thumb1 qemu: $QEMU not found, skipping"
    exit 0
fi

if ! command -v "$SOCAT" >/dev/null 2>&1; then
    echo "[check] thumb1 qemu: $SOCAT not found, skipping"
    exit 0
fi

# run_one <target> <machine> <cpu>
#
# thumbv6m -> Cortex-M0 (micro:bit): a real Thumb-1-only core.
# thumbv8m.base -> Cortex-M3 (mps2-an385): the Thumb-1 cc_swap path is identical,
# and Cortex-M3 executes it.  The Cortex-M33 machines in QEMU 6.2 (mps2-an505,
# mps2-an521, musca-b1, ...) do not boot bare-metal M-profile images -- they
# execute the vector table as code -- so they cannot be used here.
run_one() {
    target=$1
    machine=$2
    cpu=$3
    printf '[check] thumb1 qemu %-28s ' "$target"

    elf="$OUT/cc_swap_thumb1_qemu_$target.elf"
    # shellcheck disable=SC2086
    "$CC" $CFG_FLAGS $CFLAGS $INC --target="$target" -mthumb -nostdlib \
        -T "$TEST/cc_swap_thumb1_qemu.ld" -o "$elf" "$TEST/cc_swap_thumb1_qemu.c"

    mon="$OUT/qemu_$target.mon"
    # QEMU's unix monitor needs an absolute socket path.
    case "$mon" in
        /*) ;;
        *) mon="$(pwd)/$mon" ;;
    esac
    rm -f "$mon"
    "$QEMU" -machine "$machine" -cpu "$cpu" -kernel "$elf" -S \
        -display none -serial none -monitor "unix:$mon,server,nowait" \
        </dev/null >/dev/null 2>&1 &
    qpid=$!

    i=0
    while [ ! -S "$mon" ] && [ "$i" -lt 50 ]; do
        sleep 0.1
        i=$((i + 1))
    done
    if [ ! -S "$mon" ]; then
        kill "$qpid" 2>/dev/null || true
        wait "$qpid" 2>/dev/null || true
        echo "FAIL: qemu monitor socket did not appear"
        exit 1
    fi

    # continue, let the test run, stop, read the result word, quit
    result=$(
        {
            echo "cont"
            sleep "$RUN_SECS"
            echo "stop"
            echo "xp /x $RESULT_ADDR"
            echo "quit"
        } | timeout 15 "$SOCAT" - "UNIX-CONNECT:$mon" 2>/dev/null \
          | tr -d '\r' \
          | grep -E '^[0-9a-fA-F]{16}:' \
          | sed 's/^[0-9a-fA-F]*: *//' \
          | sed -n '1p'
    )
    kill "$qpid" 2>/dev/null || true
    wait "$qpid" 2>/dev/null || true

    if [ -z "$result" ]; then
        echo "FAIL: no result at $RESULT_ADDR"
        exit 1
    fi
    if [ "$result" != "0x00000001" ]; then
        echo "FAIL: result $result (want 0x00000001)"
        exit 1
    fi
    echo "ok"
}

run_one thumbv6m-none-eabi microbit cortex-m0
run_one thumbv8m.base-none-eabi mps2-an385 cortex-m3