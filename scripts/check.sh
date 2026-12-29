#!/usr/bin/env bash
# scripts/check.sh
#
# Run the test scenarios (tests/*.sh) with the cli-* programs, on the host.
# Use `make check` to build the programs and run everything.
#
# Each scenario runs under valgrind when it's available. It fails on a command
# error, on an invalid memory access, on a memory leak, or when it's too long.
#
# Usage:
#   scripts/check.sh [-b DIR] [-o DIR] [-m MODE] [-t SECONDS] [SCENARIO...]
#
# Options:
#   -b DIR      Directory of the programs (default: <repo-root>/bin)
#   -o DIR      Working directory, for the images and logs (default: build/check)
#   -m MODE     'val' to use valgrind, 'run' without it (default: if available)
#   -t SECONDS  Stop a scenario after this delay (default: 180)
#
# SCENARIO is a name, such as 'fs_ext2' or 'net_ping0' (default: all of them).
# The result is 0 when no scenario fails. The logs are on build/check/<name>.log
# ------------------------------------------------------------------------------
set -uo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BIN="$REPO_ROOT/bin"
OUT="$REPO_ROOT/build/check"
MODE=run
command -v valgrind >/dev/null && MODE=val
DELAY=180

# The scenarios to run. Others files of tests/ are parts, included by those.
SCENARIOS="mm_start mm_elf net_ip0 net_ping0 net_ping1 net_udp0 net_udp1
net_dhcp0 net_dns0 net_fuzz0 tsk_main"
SCENARIOS="$SCENARIOS fs_main fs_ext2 fs_ext2img fs_fat12 fs_tarfs fs_isofs"

while getopts "b:o:m:t:h" opt; do
    case "$opt" in
        b) BIN="$(cd "$OPTARG" && pwd)" || exit 1 ;;
        o) OUT="$OPTARG" ;;
        m) MODE="$OPTARG" ;;
        t) DELAY="$OPTARG" ;;
        *) sed -n '/^# Usage:/,/^# ---/p' "$0" | sed 's/^# \{0,1\}//'; exit 1 ;;
    esac
done
shift $((OPTIND - 1))
[ $# -gt 0 ] && SCENARIOS="$*"

VALGRIND="valgrind --error-exitcode=9 --leak-check=full
    --show-leak-kinds=definite,indirect,possible --suppressions=threads.supp"

# With homebrew, those tools aren't on the PATH
for dir in /opt/homebrew/opt/e2fsprogs/sbin /usr/local/opt/e2fsprogs/sbin; do
    [ -d "$dir" ] && PATH="$PATH:$dir"
done

# -- Data ----------------------------------------------------------------------
# The scenarios use the files of the current directory: work on a copy, to never
# touch the disk images which are on tests/.
rm -rf "$OUT"
mkdir -p "$OUT/bootrd" || exit 1
cd "$OUT" || exit 1
cp "$REPO_ROOT"/tests/*.sh "$REPO_ROOT"/resx/tests/lorem_*.txt .

# The glibc keeps a block for each thread still running when the program exits
cat >threads.supp <<'EOF'
{
   Thread still running at exit
   Memcheck:Leak
   match-leak-kinds: possible
   fun:calloc
   ...
   fun:_dl_allocate_tls
   ...
   fun:pthread_create*
}
EOF

# A large text (5.5 Mb), the last word is there to get the expected checksum
for i in $(seq 305); do cat lorem_sm.txt; done >lorem_md.txt
echo 'QvHtpj' >>lorem_md.txt

# Same content as what fs_persist_wr.sh creates, without the large files
make_tree() {
    local name
    rm -rf tree
    mkdir -p tree/Kah/Bnz tree/Kah/Lrz tree/Kah/Sto tree/Kah/Zig
    for name in Bar.txt Lorem.txt Lrz/Foo.txt Sto/Lorem.txt; do
        cp lorem_sm.txt "tree/Kah/$name"
    done
    for name in a b c d e f g h i j k l m n o p q r s t u v w x y z; do
        echo "$name" >"tree/Kah/Bnz/sample_${name}1.txt"
    done
    : >tree/Kah/Foo.blank
    find tree -type d -exec chmod 755 {} +
    find tree -type f -exec chmod 644 {} +
}

# Volumes for ext2 written by the Linux tools: large directories (with an index),
# holes, long and short symlinks, a pipe...
make_ext2() {
    local i
    make_tree
    mkdir tree/Links tree/Many
    chmod 444 tree/Kah/Lorem.txt
    chmod 640 tree/Kah/Foo.blank
    for ((i = 0; i < 300; ++i)); do
        echo "$i" >"tree/Many/a_file_with_a_long_name_$i"
    done
    ln -s ../Kah/Bar.txt tree/Links/short
    ln -s "$(printf './%.0s' $(seq 40))../Kah/Bar.txt" tree/Links/long
    mkfifo tree/Links/pipe
    cp lorem_sm.txt tree/Hole
    dd if=lorem_sm.txt of=tree/Hole bs=1024 seek=2000 conv=notrunc 2>/dev/null
    chmod 644 tree/Hole

    rm -f ./*.img
    for i in ext1k:80 ext2k:24 ext4k:24 ext4:24 extro:24; do
        dd if=/dev/zero of="${i%:*}.img" bs=1048576 count=0 seek="${i#*:}" 2>/dev/null
    done
    mke2fs -q -t ext2 -b 2048 -I 256 -d tree ext2k.img \
        && mke2fs -q -t ext2 -b 4096 -I 256 -d tree ext4k.img \
        && mke2fs -q -t ext4 -d tree ext4.img \
        && mke2fs -q -t ext2 -O metadata_csum -d tree extro.img || return 1
    head -c 400000 lorem_md.txt >tree/Large
    mke2fs -q -t ext2 -b 1024 -I 128 -d tree ext1k.img || return 1
    # Create the index of the directories
    for i in ext1k ext2k ext4k; do
        e2fsck -fyD "$i.img" >/dev/null
        [ $? -le 1 ] || return 1
    done
}

# Fill MISSING with the reason when a scenario can't run
prepare() {
    MISSING=
    case "$1" in
        fs_fat12)
            MISSING="known, FORMAT isn't written yet for FAT12" ;;
        mm_elf)
            # An i386 module, from a build of the kernel
            if [ -f "$REPO_ROOT/lib/ata.ko" ]; then
                cp "$REPO_ROOT/lib/ata.ko" bootrd/
            else
                MISSING="lib/ata.ko is missing, build the i386 kernel first"
            fi ;;
        fs_ext2img)
            if ! command -v mke2fs >/dev/null || ! command -v e2fsck >/dev/null; then
                MISSING="needs mke2fs and e2fsck, from e2fsprogs"
            else
                make_ext2 >ext2.log 2>&1 || MISSING="mke2fs failed, see $OUT/ext2.log"
            fi ;;
        fs_main | fs_tarfs)
            make_tree
            chmod 444 tree/Kah/Lorem.txt
            chmod 640 tree/Kah/Foo.blank
            # Without the extended attributes of macOS (busybox has no --format)
            export COPYFILE_DISABLE=1
            tar --format=ustar -C tree -cf dsk.tar . 2>/dev/null \
                || tar -C tree -cf dsk.tar . || MISSING="tar failed" ;;
        fs_isofs)
            make_tree
            if command -v xorriso >/dev/null; then
                xorriso -as mkisofs -quiet -R -o dsk.iso tree >iso.log 2>&1
            elif command -v mkisofs >/dev/null; then
                mkisofs -quiet -R -o dsk.iso tree >iso.log 2>&1
            else
                MISSING="needs xorriso or mkisofs"
            fi ;;
    esac
}

# -- Run -----------------------------------------------------------------------
# macOS has no `timeout` command
run_limited() {
    "$@" &
    local pid=$! end=$((SECONDS + DELAY))
    while kill -0 $pid 2>/dev/null; do
        if [ $SECONDS -ge $end ]; then
            kill -9 $pid 2>/dev/null
            wait $pid 2>/dev/null
            return 124
        fi
        sleep 0.2
    done
    wait $pid
}

# Indent the lines of a log, without the colors
show() {
    sed -e "s/$(printf '\033')\[[0-9;]*m//g" -e 's/^/         /'
}

# Check the volumes that the scenario has written, if the tool is available
check_images() {
    local img
    case "$1" in fs_ext2*) ;; *) return 0 ;; esac
    command -v e2fsck >/dev/null || return 0
    for img in ./*.img; do
        e2fsck -fn "$img" >>"$1.log" 2>&1 || return 1
    done
}

FAILS=0
for name in $SCENARIOS; do
    name="$(basename "$name" .sh)"
    case "$name" in
        mm_*) cli=cli-mem ;;
        net_*) cli=cli-net ;;
        tsk_*) cli=cli-tsk ;;
        fs_*) cli=cli-vfs ;;
        *) echo "Unknown scenario '$name'" >&2; exit 1 ;;
    esac

    prepare "$name"
    if [ -n "$MISSING" ]; then
        echo "[SKIP] $name: $MISSING"
        continue
    fi

    start=$SECONDS
    if [ "$MODE" = val ]; then
        run_limited $VALGRIND --errors-for-leak-kinds=definite,possible \
            "$BIN/$cli" "$name.sh" >"$name.log" 2>&1 </dev/null
    else
        run_limited "$BIN/$cli" "$name.sh" >"$name.log" 2>&1 </dev/null
    fi
    ret=$?

    if [ $ret -eq 0 ] && ! check_images "$name"; then
        FAILS=$((FAILS + 1))
        echo "[FAIL] $name: e2fsck found errors on the volume"
        tail -n 6 "$name.log" | show
        continue
    fi
    if [ $ret -eq 0 ]; then
        echo "[ OK ] $name ($((SECONDS - start))s)"
        continue
    fi
    FAILS=$((FAILS + 1))
    if [ $ret -eq 124 ]; then
        echo "[FAIL] $name: stopped after ${DELAY}s"
    else
        echo "[FAIL] $name: exit code $ret"
    fi
    grep -a -E 'Error with|Expected an error|Unknown command|Command abort|Assertion|Ending session: ([1-9-]|0 alloc, [1-9-])|(definitely|possibly) lost: [1-9]|ERROR SUMMARY: [1-9]' \
        "$name.log" | sort -u | tail -n 6 | show
    [ $ret -eq 124 ] && tail -n 3 "$name.log" | show
done

if [ $FAILS -ne 0 ]; then
    echo "==> $FAILS scenario(s) failed, see the logs on $OUT" >&2
    exit 1
fi
echo "==> Success"
