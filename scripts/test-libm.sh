#!/usr/bin/env bash
# scripts/test-libm.sh
#
# Check the mathematical functions on the kernel, under QEMU: tests/libm/libm.c
# (results, FPU with several threads and processes), then the tests of openlibm.
#
# The kernel, kora-libc, openlibm, kora-krish (for system()) and the programs are
# built inside the axfab/kora-gcc Docker image, from the repositories next to this
# one.
# Everything is on a CD-ROM, where the kernel starts '/terminal': the name given
# to libm.c.
#
# Usage:
#   scripts/test-libm.sh [-s] [-v] [-t SECONDS]
#
# Options:
#   -s          Skip the build of the kernel
#   -v          Show all the log of the kernel
#   -t SECONDS  Stop QEMU after this delay (default: 90)
#
# The result is 0 when all the tests succeed. The log is on build/libm/serial.log
# ------------------------------------------------------------------------------
set -euo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
SOURCES="${KORA_SOURCES:-$(dirname "$REPO_ROOT")}"
DOCKER_IMAGE="axfab/kora-gcc:latest"
CROSS="/i386-kora/bin/i386-kora-"
OUT="build/libm"
SKIP=false
VERBOSE=false
DELAY=90

while getopts "svt:h" opt; do
    case "$opt" in
        s) SKIP=true ;;
        v) VERBOSE=true ;;
        t) DELAY="$OPTARG" ;;
        *) sed -n '/^# Usage:/,/^# ---/p' "$0" | sed 's/^# \{0,1\}//'; exit 1 ;;
    esac
done

for tool in docker qemu-system-i386; do
    command -v "$tool" >/dev/null || { echo "'$tool' not found" >&2; exit 1; }
done
if command -v xorriso >/dev/null; then
    MKISO="xorriso -as mkisofs"
elif command -v mkisofs >/dev/null; then
    MKISO="mkisofs"
else
    echo "'xorriso' not found (brew install xorriso)" >&2
    exit 1
fi
for repo in kora-libc kora-krish openlibm; do
    [ -d "$SOURCES/$repo" ] || { echo "'$SOURCES/$repo' not found" >&2; exit 1; }
done

cd "$REPO_ROOT"
rm -rf "$OUT"
mkdir -p "$OUT"/{libc,krish,sys/lib,cd}

# -- Build ---------------------------------------------------------------------
echo "==> Build"
BUILD="set -ex
    ARGS='target=i386-pc-kora CROSS=$CROSS NODEPS=y'
    SYS=/src/$OUT/sys"
if ! $SKIP; then
    . scripts/stale.sh
    BUILD="$BUILD
        make -j4 \$ARGS NOCOV=y"
fi
BUILD="$BUILD
    cd /src/$OUT/libc
    make -j4 -f /kora-libc/Makefile \$ARGS prefix=\$SYS install
    CC='${CROSS}gcc -B/src/$OUT/sys/lib'
    cd /src/$OUT/krish
    make -j4 -f /kora-krish/Makefile \$ARGS CC=\"\$CC\" sysdir=\$SYS krish
    /src/scripts/openlibm.sh /openlibm /src/$OUT/openlibm \$SYS $CROSS
    \$CC -std=gnu11 -Wall -fno-builtin -isystem \$SYS/include -L\$SYS/lib \
        -DPROGRAMS='\"/test-double\", \"/test-float\"' -o /src/$OUT/cd/terminal /src/tests/libm/libm.c -lm"
if ! docker run --rm -v "$REPO_ROOT:/src" -v "$SOURCES/kora-libc:/kora-libc:ro" \
        -v "$SOURCES/kora-krish:/kora-krish:ro" -v "$SOURCES/openlibm:/openlibm:ro" -w /src "$DOCKER_IMAGE" \
        bash -c "$BUILD" >"$OUT/build.log" 2>&1; then
    tail -n 30 "$OUT/build.log"
    exit 1
fi

# -- Images --------------------------------------------------------------------
# COPYFILE_DISABLE avoids the "._name" entries added by macOS
export COPYFILE_DISABLE=1
tar --format=ustar -cf "$OUT/drivers.tar" -C lib ata.ko isofs.ko vga.ko
cp "$OUT/krish/bin/krish" "$OUT/sys/lib/libc.so" "$OUT/sys/lib/libm.so" "$OUT/cd/"
cp "$OUT/openlibm/test-double" "$OUT/openlibm/test-float" "$OUT/cd/"
$MKISO -quiet -R -o "$OUT/libm.iso" "$OUT/cd" >"$OUT/iso.log" 2>&1 || { cat "$OUT/iso.log" >&2; exit 1; }

# -- Run -----------------------------------------------------------------------
echo "==> Run"
LOG="$OUT/serial.log"
: >"$LOG"
qemu-system-i386 -kernel bin/kora-i386.krn -initrd "$OUT/drivers.tar" \
    -cdrom "$OUT/libm.iso" -serial "file:$LOG" -display none -vga std \
    -no-reboot -net none -smp 2 -m 64 >"$OUT/qemu.log" 2>&1 &
QEMU=$!
trap 'kill $QEMU 2>/dev/null || true' EXIT

END=$((SECONDS + DELAY))
while [ $SECONDS -lt $END ] && kill -0 $QEMU 2>/dev/null; do
    grep -aq '\[DONE\]\|Assertion failed' "$LOG" && break
    sleep 0.5
done
sleep 0.5

# -- Results -------------------------------------------------------------------
if $VERBOSE; then
    cat "$LOG"
fi
RESULTS='\[ OK \] libm.*\|\[FAIL\] libm.*\|Failure: .*\|Assertion failed.*'
grep -a -o "$RESULTS" "$LOG" || true

if ! grep -aq '\[DONE\]' "$LOG"; then
    echo "==> The kernel didn't finish the tests, last lines of $LOG:" >&2
    tail -n 15 "$LOG" >&2
    cat "$OUT/qemu.log" >&2
    exit 1
elif grep -aq '\[DONE\] success' "$LOG"; then
    echo "==> Success"
    exit 0
fi

# The instruction FPREM1 is wrong on some versions of QEMU, and only there: it's
# the case of remquo() when nothing else fails
OTHERS="$(grep -a -o '\[FAIL\] libm.*\|Failure: .*' "$LOG" | grep -v 'remquo\|libm: /test-' || true)"
if [ -z "$OTHERS" ] && [ "$(grep -ac 'Test suite completed' "$LOG")" = 2 ]; then
    echo "==> Success, except for remquo() which is emulated wrongly by QEMU"
    exit 0
fi
echo "==> Some tests failed, see $LOG" >&2
exit 1
