#!/usr/bin/env bash
# scripts/test-net.sh
#
# Check the network stack (ip4) and the e1000 driver on the kernel, under QEMU.
#
# The kernel, the drivers and the test (tests/netkrn) are built inside the
# axfab/kora-gcc Docker image. QEMU emulates a network with a DHCP server, a
# gateway which responds to pings and a TFTP server. A port of this computer,
# only reachable from itself, is sent to the kernel: we exchange some datagrams,
# then we open some TCP connections.
#
# Usage:
#   scripts/test-net.sh [-s] [-v] [-c CPUS] [-t SECONDS]
#
# Options:
#   -s          Skip the build of the kernel
#   -v          Show all the log of the kernel
#   -c CPUS     Number of processors, from 1 to 4 (default: 2)
#   -t SECONDS  Stop QEMU after this delay (default: 60)
#
# The result is 0 when all the tests succeed. The logs are on build/net: serial.log
# for the kernel and network.pcap for the packets (it can be read by Wireshark).
# ------------------------------------------------------------------------------
set -euo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
DOCKER_IMAGE="axfab/kora-gcc:latest"
CROSS="/i386-kora/bin/i386-kora-"
OUT="${OUT:-build/net}"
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

cd "$REPO_ROOT"
rm -rf "$OUT"
mkdir -p "$OUT/mods"

# -- Build ---------------------------------------------------------------------
echo "==> Build"
BUILD="set -e"
if ! $SKIP; then
    . scripts/stale.sh
    BUILD="$BUILD
        make -j4 target=i386-pc-kora CROSS=$CROSS NOCOV=y NODEPS=y"
fi
BUILD="$BUILD
    ${CROSS}gcc -Wall -Wextra -Wno-unused-parameter \\
        -DKORA_KMOD -nostdinc -Iinclude/cc -Iinclude -Iarch/i386/include \\
        -ffreestanding -fPIC -shared -nostdlib \\
        -o $OUT/mods/netkrn.ko tests/netkrn/netkrn.c"
if ! docker run --rm -v "$REPO_ROOT:/src" -w /src "$DOCKER_IMAGE" \
        bash -c "$BUILD" >"$OUT/build.log" 2>&1; then
    tail -n 30 "$OUT/build.log"
    exit 1
fi

# -- Data ----------------------------------------------------------------------
# COPYFILE_DISABLE avoids the "._name" entries added by macOS
export COPYFILE_DISABLE=1
cp lib/e1000.ko lib/ip4.ko "$OUT/mods/"
(cd "$OUT/mods" && tar --format=ustar -cf ../net.tar e1000.ko ip4.ko netkrn.ko)
mkdir -p "$OUT/tftp"
awk 'BEGIN { for (i = 0; i < 10000; ++i) printf "0123456789" }' >"$OUT/tftp/data.txt"

# -- Run -----------------------------------------------------------------------
echo "==> Run"
LOG="$OUT/serial.log"
: >"$LOG"
QEMU=""
trap '[ -z "$QEMU" ] || kill $QEMU 2>/dev/null || true' EXIT

# The port might be used already, then QEMU stops at once: try another
for _ in 1 2 3 4 5; do
    PORT=$((20000 + RANDOM % 20000))
    qemu-system-i386 -kernel bin/kora-i386.krn -initrd "$OUT/net.tar" \
        -netdev "user,id=net0,tftp=$OUT/tftp,hostfwd=udp:127.0.0.1:$PORT-:7,hostfwd=tcp:127.0.0.1:$PORT-:7,guestfwd=tcp:10.0.2.100:7-cmd:cat" \
        -device e1000,netdev=net0 \
        -object "filter-dump,id=dump0,netdev=net0,file=$OUT/network.pcap" \
        -serial "file:$LOG" -display none -no-reboot -smp "$CPUS" -m 64 \
        >"$OUT/qemu.log" 2>&1 &
    QEMU=$!
    sleep 0.5
    kill -0 $QEMU 2>/dev/null && break
    QEMU=""
done
if [ -z "$QEMU" ]; then
    cat "$OUT/qemu.log" >&2
    exit 1
fi

# Send messages to the kernel, and check they come back. A datagram must be read at
# once, which `read` doesn't do, and `timeout` doesn't exist on macOS.
exchange() {
    local size reader
    # The last ones have many fragments, but macOS limits them to 9216 bytes
    exec 3<>"/dev/udp/127.0.0.1/$PORT" || return 1
    for size in 1 2 63 500 1001 1400 1473 4000 8000; do
        printf "%${size}s" "" | tr ' ' "$((size % 10))" >"$OUT/sent"
        : >"$OUT/received"
        dd bs=16384 count=1 <&3 >"$OUT/received" 2>/dev/null &
        reader=$!
        dd if="$OUT/sent" bs=16384 count=1 >&3 2>/dev/null
        for _ in $(seq 100); do
            kill -0 $reader 2>/dev/null || break
            sleep 0.05
        done
        kill $reader 2>/dev/null || true
        wait $reader 2>/dev/null || true
        cmp -s "$OUT/sent" "$OUT/received" || return 1
    done
    exec 3>&-
}

# The same with TCP, on one connection for each size. The writer is another process, as
# the kernel stops to read when nobody reads what it sends.
exchange_tcp() {
    local size reader writer ret=0
    for size in 1 1460 30000 1000000; do
        exec 4<>"/dev/tcp/127.0.0.1/$PORT" || return 1
        head -c "$size" /dev/urandom >"$OUT/sent"
        cat "$OUT/sent" >&4 &
        writer=$!
        head -c "$size" <&4 >"$OUT/received" &
        reader=$!
        for _ in $(seq 200); do
            kill -0 $reader 2>/dev/null || break
            sleep 0.05
        done
        kill $reader $writer 2>/dev/null || true
        wait $reader $writer 2>/dev/null || true
        cmp -s "$OUT/sent" "$OUT/received" || ret=1
        exec 4>&-
    done
    return $ret
}

HOST=""
HOST_TCP=""
END=$((SECONDS + DELAY))
while [ $SECONDS -lt $END ] && kill -0 $QEMU 2>/dev/null; do
    if [ -z "$HOST" ] && grep -aq '\[READY\]' "$LOG"; then
        if exchange; then HOST="[ OK ]"; else HOST="[FAIL]"; fi
    fi
    if [ -z "$HOST_TCP" ] && grep -aq '\[READY-TCP\]' "$LOG"; then
        if exchange_tcp; then HOST_TCP="[ OK ]"; else HOST_TCP="[FAIL]"; fi
    fi
    grep -aq '\[DONE\]\|Assertion failed' "$LOG" && break
    sleep 0.2
done
sleep 0.5
kill $QEMU 2>/dev/null || true
wait $QEMU 2>/dev/null || true
QEMU=""

# -- Results -------------------------------------------------------------------
if $VERBOSE; then
    cat "$LOG"
fi
grep -a -o '\[ OK \].*\|\[FAIL\].*\|\[INFO\].*\|Assertion failed.*' "$LOG" || true

if ! grep -aq '\[DONE\]' "$LOG"; then
    echo "==> The kernel didn't finish the tests, last lines of $LOG:" >&2
    tail -n 15 "$LOG" >&2
    cat "$OUT/qemu.log" >&2
    exit 1
fi
echo "${HOST:-[FAIL]} Messages from the host"
echo "${HOST_TCP:-[FAIL]} TCP connections from the host"

if [ "$HOST" = "[ OK ]" ] && [ "$HOST_TCP" = "[ OK ]" ] && grep -aq '\[DONE\] success' "$LOG"; then
    echo "==> Success"
    exit 0
fi
echo "==> Some tests failed, see $LOG" >&2
exit 1
