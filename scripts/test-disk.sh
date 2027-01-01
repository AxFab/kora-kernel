#!/usr/bin/env bash
# scripts/test-disk.sh
#
# Check the disk drivers (ata, ext2 and vfat) on the kernel, under QEMU.
#
# The kernel, the drivers and the test (tests/disk) are built inside the
# axfab/kora-gcc Docker image. The drivers are packed on a ramdisk, and the
# test starts as soon as it's loaded. It only writes on images created here:
#   - sda, an ext2 volume of 64 Mb, checked by e2fsck at the end
#   - sdb, an empty disk of 160 Gb (the file has holes, it uses less than 1 Mb)
#   - sdc, an empty disk of 64 Mb, that the kernel formats as FAT. It's checked by
#     fsck.fat at the end, if it's available
#   - sdd, a disk of 64 Mb with a MBR: the kernel formats its two partitions, as ext2
#     and as FAT. They are checked at the end too. A GPT is written on sdb.
#
# It needs mke2fs, debugfs and e2fsck. On macOS: brew install e2fsprogs dosfstools
#
# Usage:
#   scripts/test-disk.sh [-s] [-v] [-t SECONDS]
#
# Options:
#   -s          Skip the build of the kernel
#   -v          Show all the log of the kernel
#   -t SECONDS  Stop QEMU after this delay (default: 120)
#
# The result is 0 when all the tests succeed. The log is on build/disk/serial.log
# ------------------------------------------------------------------------------
set -euo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
DOCKER_IMAGE="axfab/kora-gcc:latest"
CROSS="/i386-kora/bin/i386-kora-"
OUT="build/disk"
SKIP=false
VERBOSE=false
DELAY=120

while getopts "svt:h" opt; do
    case "$opt" in
        s) SKIP=true ;;
        v) VERBOSE=true ;;
        t) DELAY="$OPTARG" ;;
        *) sed -n '/^# Usage:/,/^# ---/p' "$0" | sed 's/^# \{0,1\}//'; exit 1 ;;
    esac
done

# With homebrew, those tools aren't on the PATH
for dir in /opt/homebrew/opt/e2fsprogs/sbin /usr/local/opt/e2fsprogs/sbin \
    /opt/homebrew/sbin /usr/local/sbin; do
    [ -d "$dir" ] && PATH="$PATH:$dir"
done
for tool in docker qemu-system-i386 mke2fs debugfs e2fsck; do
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
        -o $OUT/mods/disk.ko tests/disk/disk.c
    for mod in ata ext2 vfat; do
        ${CROSS}strip -g -o $OUT/mods/\$mod.ko lib/\$mod.ko
    done"
if ! docker run --rm -v "$REPO_ROOT:/src" -w /src "$DOCKER_IMAGE" \
        bash -c "$BUILD" >"$OUT/build.log" 2>&1; then
    tail -n 30 "$OUT/build.log"
    exit 1
fi

# -- Data ----------------------------------------------------------------------
# The drivers are loaded in this order
# COPYFILE_DISABLE avoids the "._name" entries added by macOS
export COPYFILE_DISABLE=1
# QEMU puts them right after the kernel: without `strip`, they reach the video memory
(cd "$OUT/mods" && tar --format=ustar -b 1 -cf ../disk.tar ata.ko ext2.ko vfat.ko disk.ko)

dd if=/dev/zero of="$OUT/sda.img" bs=1048576 count=0 seek=64 2>/dev/null
dd if=/dev/zero of="$OUT/sdb.img" bs=1048576 count=0 seek=163840 2>/dev/null
dd if=/dev/zero of="$OUT/sdc.img" bs=1048576 count=0 seek=64 2>/dev/null
# A partition at the sector 63, and a logical one on an extended partition
dd if=/dev/zero of="$OUT/sdd.img" bs=1048576 count=0 seek=64 2>/dev/null
poke() {
    printf "$2" | dd of="$OUT/sdd.img" bs=1 seek="$1" conv=notrunc 2>/dev/null
}
poke 446 '\200\0\0\0\203\0\0\0\077\0\0\0\141\352\0\0'
poke 462 '\0\0\0\0\005\0\0\0\110\356\0\0\160\021\1\0'
poke 510 '\125\252'
poke $((61000 * 512 + 446)) '\0\0\0\0\014\0\0\0\077\0\0\0\140\352\0\0'
poke $((61000 * 512 + 510)) '\125\252'
echo "Hello from host" >"$OUT/hello.txt"
mke2fs -q -t ext2 -b 1024 "$OUT/sda.img"
debugfs -w -R "write $OUT/hello.txt hello.txt" "$OUT/sda.img" >/dev/null 2>&1

# -- Run -----------------------------------------------------------------------
echo "==> Run"
LOG="$OUT/serial.log"
: >"$LOG"
qemu-system-i386 -kernel bin/kora-i386.krn -initrd "$OUT/disk.tar" \
    -drive "file=$OUT/sda.img,format=raw,if=ide,index=0" \
    -drive "file=$OUT/sdb.img,format=raw,if=ide,index=1" \
    -drive "file=$OUT/sdc.img,format=raw,if=ide,index=2" \
    -drive "file=$OUT/sdd.img,format=raw,if=ide,index=3" \
    -serial "file:$LOG" -display none -no-reboot -net none -smp 2 -m 64 \
    >"$OUT/qemu.log" 2>&1 &
QEMU=$!
trap 'kill $QEMU 2>/dev/null || true' EXIT

END=$((SECONDS + DELAY))
while [ $SECONDS -lt $END ] && kill -0 $QEMU 2>/dev/null; do
    grep -aq '\[DONE\]\|Assertion failed\|: Halt' "$LOG" && break
    sleep 0.5
done
sleep 0.5
kill $QEMU 2>/dev/null || true
wait $QEMU 2>/dev/null || true

# -- Results -------------------------------------------------------------------
if $VERBOSE; then
    cat "$LOG"
fi
grep -a -o '\[ OK \].*\|\[FAIL\].*\|Assertion failed.*' "$LOG" || true

if ! grep -aq '\[DONE\]' "$LOG"; then
    echo "==> The kernel didn't finish the tests, last lines of $LOG:" >&2
    tail -n 15 "$LOG" >&2
    cat "$OUT/qemu.log" >&2
    exit 1
fi

if ! e2fsck -fn "$OUT/sda.img" >"$OUT/e2fsck.log" 2>&1; then
    echo "[FAIL] e2fsck found errors on the volume, see $OUT/e2fsck.log"
    exit 1
fi
if ! debugfs -R "ls -l /old" "$OUT/sda.img" 2>/dev/null | grep -q "file0"; then
    echo "[FAIL] The files are not on the disk"
    exit 1
fi
echo "[ OK ] Check of the volume by e2fsck"

dd if="$OUT/sdd.img" of="$OUT/sdd1.img" bs=512 skip=63 count=60001 2>/dev/null
dd if="$OUT/sdd.img" of="$OUT/sdd5.img" bs=512 skip=61063 count=60000 2>/dev/null
if ! e2fsck -fn "$OUT/sdd1.img" >"$OUT/e2fsck.log" 2>&1; then
    echo "[FAIL] e2fsck found errors on the partition, see $OUT/e2fsck.log"
    exit 1
fi
echo "[ OK ] Check of the partition by e2fsck"

if command -v fsck.fat >/dev/null; then
    for img in sdc sdd5; do
        if ! fsck.fat -nv "$OUT/$img.img" >"$OUT/fsck.log" 2>&1; then
            echo "[FAIL] fsck.fat found errors on $img, see $OUT/fsck.log"
            exit 1
        fi
    done
    echo "[ OK ] Check of the volume by fsck.fat"
fi

if grep -aq '\[DONE\] success' "$LOG"; then
    echo "==> Success"
    exit 0
fi
echo "==> Some tests failed, see $LOG" >&2
exit 1
