#!/usr/bin/env bash
# scripts/test-user.sh
#
# Run the programs of tests/user on the kernel, under QEMU.
#
# The kernel and the programs are built inside the axfab/kora-gcc Docker image.
# The programs are packed on a ramdisk (tar), given as a multiboot module: when
# the kernel finds 'bin/init' there, it starts it.
#
# QEMU puts the modules just after the kernel, and a larger ramdisk would overlap
# the video memory (0xA0000). That's why there are only the drivers we need, without
# their symbols.
#
# The tests format and use two disks, those are files of build/user/. The last test
# turns off the computer while programs use both volumes: they must be clean.
#
# Usage:
#   scripts/test-user.sh [-s] [-v] [-c CPUS] [-t SECONDS]
#
# Options:
#   -s          Skip the build of the kernel
#   -v          Show all the log of the kernel
#   -c CPUS     Number of processors, from 1 to 4 (default: 2)
#   -t SECONDS  Stop QEMU after this delay (default: 450)
#
# The leak tests print a line '[LEAK]' with what the kernel didn't release.
#
# The result is 0 when all the tests succeed. The log is on build/user/serial.log
# ------------------------------------------------------------------------------
set -euo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
DOCKER_IMAGE="axfab/kora-gcc:latest"
CROSS="/i386-kora/bin/i386-kora-"
OUT="build/user"
SKIP=false
VERBOSE=false
DELAY=450
CPUS=2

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
mkdir -p "$OUT/bin"

# -- Build ---------------------------------------------------------------------
echo "==> Build"
BUILD="set -e"
if ! $SKIP; then
    . scripts/stale.sh
    BUILD="$BUILD
        make -j4 target=i386-pc-kora CROSS=$CROSS NOCOV=y NODEPS=y"
fi
BUILD="$BUILD
    for file in tests/user/*.c; do
        ${CROSS}gcc -std=gnu99 -Os -fno-inline -Wall -ffreestanding -fPIC -fvisibility=hidden -fno-asynchronous-unwind-tables -mpreferred-stack-boundary=2 \\
            -nostdlib -shared -Wl,-Bsymbolic -Wl,-e,_start -Wl,-s \\
            -o $OUT/bin/\$(basename \$file .c) \$file
    done
    for mod in vga ata ext2 vfat; do
        ${CROSS}strip -s -o $OUT/\$mod.ko lib/\$mod.ko
    done
    ${CROSS}nm bin/kora-i386.krn | sed -n 's/^\([0-9a-f]*\) . end\$/\1/p' >$OUT/end.txt"
if ! docker run --rm -v "$REPO_ROOT:/src" -w /src "$DOCKER_IMAGE" \
        bash -c "$BUILD" >"$OUT/build.log" 2>&1; then
    tail -n 30 "$OUT/build.log"
    exit 1
fi

# -- Ramdisk -------------------------------------------------------------------
# COPYFILE_DISABLE avoids the "._name" entries added by macOS, and `ustar` its
# extended attributes, which take 1 KB for each file
export COPYFILE_DISABLE=1
echo "This is not a program" >"$OUT/bin/invalid"
(cd "$OUT" && tar --format=ustar -b 1 -cf user.tar vga.ko ata.ko ext2.ko vfat.ko bin)
# The next page after the kernel, and 1 KB at the end for the data of the multiboot
FREE=$((0xA0000 - 1024 - (0x$(cat "$OUT/end.txt") + 4095) / 4096 * 4096))
if [ "$(wc -c <"$OUT/user.tar")" -gt $FREE ]; then
    echo "The ramdisk is too large ($(wc -c <"$OUT/user.tar") bytes, limit $FREE), it would overlap the video memory" >&2
    exit 1
fi

# -- Disks ---------------------------------------------------------------------
for disk in sda sdb; do
    dd if=/dev/zero of="$OUT/$disk.img" bs=1048576 count=0 seek=64 2>/dev/null
done

# -- Run -----------------------------------------------------------------------
echo "==> Run"
LOG="$OUT/serial.log"
: >"$LOG"
qemu-system-i386 -kernel bin/kora-i386.krn \
    -initrd "$OUT/user.tar" \
    -drive "file=$OUT/sda.img,format=raw,if=ide,index=0" \
    -drive "file=$OUT/sdb.img,format=raw,if=ide,index=1" \
    -serial "file:$LOG" -display none -vga std -no-reboot -net none -smp "$CPUS" -m 64 \
    >"$OUT/qemu.log" 2>&1 &
QEMU=$!
trap 'kill $QEMU 2>/dev/null || true' EXIT

END=$((SECONDS + DELAY))
while [ $SECONDS -lt $END ] && kill -0 $QEMU 2>/dev/null; do
    grep -aq '\[DONE\]\|Assertion failed' "$LOG" && break
    sleep 0.5
done
# After its last test, the kernel turns off the computer
END=$((SECONDS + 20))
while [ $SECONDS -lt $END ] && kill -0 $QEMU 2>/dev/null && grep -aq '\[DONE\]' "$LOG"; do
    sleep 0.5
done
STOPPED=true
kill -0 $QEMU 2>/dev/null && STOPPED=false
sleep 0.5

# -- Results -------------------------------------------------------------------
if $VERBOSE; then
    cat "$LOG"
fi
grep -a -o '\[ OK \].*\|\[FAIL\].*\|\[LEAK\].*\|Assertion failed.*' "$LOG" || true

# What the programs have written must be right for another system too
kill $QEMU 2>/dev/null || true
wait $QEMU 2>/dev/null || true
if grep -aq '\[DONE\]' "$LOG"; then
    if ! $STOPPED; then
        echo "[FAIL] shutdown: the computer is still on, see $LOG"
        exit 1
    fi
    # The state of an ext2 volume (1 is clean), and the first bit of the one of a FAT
    EXT2="$(od -An -tu1 -j1082 -N1 "$OUT/sda.img" | tr -d ' ')"
    FAT="$(od -An -tu1 -j37 -N1 "$OUT/sdb.img" | tr -d ' ')"
    if [ "$EXT2" != 1 ] || [ $((FAT & 1)) != 0 ]; then
        echo "[FAIL] shutdown: a volume isn't clean (ext2: $EXT2, FAT: $FAT)"
        exit 1
    fi
    # The two programs which were still running had changed those files
    if command -v debugfs >/dev/null; then
        for file in ended:ended polite:X123456789 stubborn:X123456789; do
            if [ "$(debugfs -R "cat /stop/${file%:*}" "$OUT/sda.img" 2>/dev/null)" != "${file#*:}" ]; then
                echo "[FAIL] shutdown: the file '${file%:*}' is wrong"
                exit 1
            fi
        done
    fi
    echo "[ OK ] shutdown: the volumes are clean"
    if command -v e2fsck >/dev/null && ! e2fsck -fn "$OUT/sda.img" >"$OUT/e2fsck.log" 2>&1; then
        echo "[FAIL] e2fsck found errors on the volume, see $OUT/e2fsck.log"
        exit 1
    fi
    if command -v fsck.fat >/dev/null && ! fsck.fat -nv "$OUT/sdb.img" >"$OUT/fsck.log" 2>&1; then
        echo "[FAIL] fsck.fat found errors on the volume, see $OUT/fsck.log"
        exit 1
    fi
fi

# The tests count how many threads really run at once
FOUND="$(grep -a -o '\[CPUS\] [0-9]' "$LOG" | tail -n 1 | cut -c 8- || true)"
if grep -aq '\[DONE\] success' "$LOG" && [ "$FOUND" != "$CPUS" ]; then
    echo "==> The tasks used ${FOUND:-no} processors instead of $CPUS" >&2
elif grep -aq '\[DONE\] success' "$LOG"; then
    echo "==> Success"
    exit 0
elif grep -aq '\[DONE\]' "$LOG"; then
    echo "==> Some tests failed, see $LOG" >&2
else
    echo "==> The kernel didn't finish the tests, last lines of $LOG:" >&2
    tail -n 15 "$LOG" >&2
    cat "$OUT/qemu.log" >&2
fi
exit 1
