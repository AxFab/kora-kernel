#!/usr/bin/env bash
# scripts/test-libc.sh
#
# Run three programs of kora-libc on the kernel, under QEMU:
#   spec/signal.c   functions of C89 which need the signals and the processes
#   spec/files.c    changes on files, on a disk (a file of build/libc/)
#   spec/socket.c   UDP and TCP, on the loopback and with the servers of QEMU
#
# The kernel, kora-libc, kora-krish (for system()) and the programs are built
# inside the axfab/kora-gcc Docker image, from the repositories next to this one.
# Each program is on its own CD-ROM, where the kernel starts '/terminal': the name
# given to the program.
#
# Usage:
#   scripts/test-libc.sh [-s] [-v] [-c CPUS] [-t SECONDS]
#
# Options:
#   -s          Skip the build of the kernel
#   -v          Show all the log of the kernel
#   -c CPUS     Number of processors, from 1 to 4 (default: 2)
#   -t SECONDS  Stop QEMU after this delay (default: 60 for each program)
#
# The result is 0 when all the tests succeed. The logs are on build/libc/*.log
# ------------------------------------------------------------------------------
set -euo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
SOURCES="${KORA_SOURCES:-$(dirname "$REPO_ROOT")}"
DOCKER_IMAGE="axfab/kora-gcc:latest"
CROSS="/i386-kora/bin/i386-kora-"
OUT="${OUT:-build/libc}"
SKIP=false
VERBOSE=false
CPUS=2
DELAY=60

while getopts "svc:t:h" opt; do
    case "$opt" in
        s) SKIP=true ;;
        v) VERBOSE=true ;;
        c) CPUS="$OPTARG" ;;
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
for repo in kora-libc kora-krish; do
    [ -d "$SOURCES/$repo" ] || { echo "'$SOURCES/$repo' not found" >&2; exit 1; }
done

cd "$REPO_ROOT"
rm -rf "$OUT"
mkdir -p "$OUT"/{libc,krish,sys/lib,signal,files,socket,tftp}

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
    \$CC -std=c89 -Wall -fno-builtin -isystem \$SYS/include -L\$SYS/lib -o ../signal/terminal /kora-libc/spec/signal.c
    \$CC -std=c99 -Wall -fno-builtin -isystem \$SYS/include -L\$SYS/lib -o ../files/terminal /kora-libc/spec/files.c
    \$CC -std=c99 -Wall -fno-builtin -isystem \$SYS/include -L\$SYS/lib -o ../socket/terminal /kora-libc/spec/socket.c
    for mod in ata isofs vga ext2 ip4 e1000; do
        ${CROSS}strip -g -o ../\$mod.ko /src/lib/\$mod.ko
    done"
if ! docker run --rm -v "$REPO_ROOT:/src" -v "$SOURCES/kora-libc:/kora-libc:ro" \
        -v "$SOURCES/kora-krish:/kora-krish:ro" -w /src "$DOCKER_IMAGE" \
        bash -c "$BUILD" >"$OUT/build.log" 2>&1; then
    tail -n 30 "$OUT/build.log"
    exit 1
fi

# -- Images --------------------------------------------------------------------
# COPYFILE_DISABLE avoids the "._name" entries added by macOS
export COPYFILE_DISABLE=1
tar --format=ustar -cf "$OUT/drivers.tar" -C "$OUT" ata.ko isofs.ko vga.ko ext2.ko
tar --format=ustar -cf "$OUT/network.tar" -C "$OUT" ata.ko isofs.ko vga.ko ip4.ko e1000.ko
awk 'BEGIN { for (i = 0; i < 10000; ++i) printf "0123456789" }' >"$OUT/tftp/data.txt"
for name in signal files socket; do
    cp "$OUT/krish/bin/krish" "$OUT/sys/lib/libc.so" "$OUT/$name/"
    $MKISO -quiet -R -o "$OUT/$name.iso" "$OUT/$name" >"$OUT/iso.log" 2>&1 || { cat "$OUT/iso.log" >&2; exit 1; }
done
# A server which says hello, its command can't have any space
HELLO="$OUT/hello.sh"
printf '#!/bin/sh\necho hello\n' >"$HELLO"
chmod +x "$HELLO"
dd if=/dev/zero of="$OUT/disk.img" bs=1048576 count=0 seek=32 2>/dev/null

# -- Run -----------------------------------------------------------------------
QEMU=
trap 'if [ -n "$QEMU" ]; then kill $QEMU 2>/dev/null || true; fi' EXIT

# Wait until QEMU has ended, or for a text on the log
wait_qemu() {
    local end=$((SECONDS + $1))
    while [ $SECONDS -lt $end ] && kill -0 $QEMU 2>/dev/null; do
        [ -n "$2" ] && grep -aq "$2" "$LOG" && break
        sleep 0.5
    done
}

FAILED=false
for name in signal files socket; do
    echo "==> Run $name"
    LOG="$OUT/$name.log"
    : >"$LOG"
    INITRD="$OUT/drivers.tar"
    NETWORK="-net none"
    if [ $name = socket ]; then
        INITRD="$OUT/network.tar"
        NETWORK="-netdev user,id=net0,tftp=$OUT/tftp,guestfwd=tcp:10.0.2.100:7-cmd:cat,guestfwd=tcp:10.0.2.100:8-cmd:$HELLO -device e1000,netdev=net0"
    fi
    # shellcheck disable=SC2086 # NETWORK has many words
    qemu-system-i386 -kernel bin/kora-i386.krn -initrd "$INITRD" \
        -cdrom "$OUT/$name.iso" -drive "file=$OUT/disk.img,format=raw,if=ide,index=0" \
        -serial "file:$LOG" -display none -vga std \
        -no-reboot $NETWORK -smp "$CPUS" -m 64 >"$OUT/qemu.log" 2>&1 &
    QEMU=$!
    wait_qemu "$DELAY" '\[DONE\]\|Assertion failed'
    # This one turns off the computer
    [ $name = files ] && wait_qemu 15 ''
    STOPPED=true
    kill -0 $QEMU 2>/dev/null && STOPPED=false
    sleep 0.5
    kill $QEMU 2>/dev/null || true
    wait $QEMU 2>/dev/null || true
    QEMU=

    if $VERBOSE; then
        cat "$LOG"
    fi
    grep -a -o '\[ OK \] libc.*\|\[FAIL\] libc.*\|Assertion failed.*' "$LOG" || true
    if ! grep -aq '\[DONE\]' "$LOG"; then
        echo "==> The kernel didn't finish the tests, last lines of $LOG:" >&2
        tail -n 15 "$LOG" >&2
        cat "$OUT/qemu.log" >&2
        FAILED=true
    elif ! grep -aq '\[DONE\] success' "$LOG"; then
        echo "==> Some tests failed, see $LOG" >&2
        FAILED=true
    elif [ $name = files ]; then
        # The state of the volume, 1 when it's clean
        STATE="$(od -An -tu1 -j1082 -N1 "$OUT/disk.img" | tr -d ' ')"
        if ! $STOPPED || [ "$STATE" != 1 ]; then
            echo "[FAIL] The computer isn't off, or its volume isn't clean ($STATE)" >&2
            FAILED=true
        elif command -v e2fsck >/dev/null && ! e2fsck -fn "$OUT/disk.img" >"$OUT/e2fsck.log" 2>&1; then
            echo "[FAIL] e2fsck found errors on the volume, see $OUT/e2fsck.log" >&2
            FAILED=true
        fi
    fi
done

$FAILED && exit 1
echo "==> Success"
