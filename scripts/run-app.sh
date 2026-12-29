#!/usr/bin/env bash
# scripts/run-app.sh
#
# Run a graphical program alone on the kernel, under QEMU: one of kora-utils
# (src/ui), or the terminal with a shell and some commands.
#
# The kernel, kora-libc, kora-lgfx and the programs are built inside the
# axfab/kora-gcc Docker image, from the repositories next to this one. Without
# compositor, the program uses the whole screen.
#
# The drivers are on a ramdisk, the programs and their libraries on a CD-ROM. The
# kernel starts '/terminal' on the CD-ROM, or else '/krish': without terminal,
# that's the name given to the program.
#
# Usage:
#   scripts/run-app.sh [-s] [-n] [PROGRAM] [-- QEMU OPTIONS]
#
#   PROGRAM     terminal (kora-desktop, with kora-krish and the commands of
#               kora-utils), calc (default), mine-sweeper...
#   -s          Skip the build
#   -n          Prepare the files, but don't run QEMU
#
# On the window of QEMU: click to give the mouse to Kora, Ctrl+Alt+G to get it
# back (Ctrl+Option+G on macOS). Alt+F4 closes the program.
#
# The log of the kernel is on build/app/serial.log
# ------------------------------------------------------------------------------
set -euo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
SOURCES="${KORA_SOURCES:-$(dirname "$REPO_ROOT")}"
DOCKER_IMAGE="axfab/kora-gcc:latest"
CROSS="/i386-kora/bin/i386-kora-"
OUT="build/app"
COMMANDS="cat ls wc pwd sleep true false yes basename dirname cal hd"
SKIP=false
RUN=true

while getopts "snh" opt; do
    case "$opt" in
        s) SKIP=true ;;
        n) RUN=false ;;
        *) sed -n '/^# Usage:/,/^# ---/p' "$0" | sed 's/^# \{0,1\}//'; exit 1 ;;
    esac
done
shift $((OPTIND - 1))
APP=calc
if [ $# -gt 0 ] && [ "$1" != "--" ]; then
    APP="$1"
    shift
fi
[ "${1:-}" = "--" ] && shift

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
REPOS="kora-libc kora-lgfx kora-utils"
[ "$APP" = "terminal" ] && REPOS="$REPOS kora-desktop kora-krish"
for repo in $REPOS; do
    [ -d "$SOURCES/$repo" ] || { echo "'$SOURCES/$repo' not found" >&2; exit 1; }
done
[ "$APP" = "terminal" ] || [ -f "$SOURCES/kora-utils/src/ui/$APP.c" ] || { echo "Unknown program '$APP'" >&2; exit 1; }

cd "$REPO_ROOT"

# -- Build ---------------------------------------------------------------------
if ! $SKIP; then
    . scripts/stale.sh
    echo "==> Build"
    rm -rf "$OUT"
    mkdir -p "$OUT"/{libc,lgfx,utils,krish,desktop,sys/lib}
    # The kernel has no libm yet, those are the only functions used by lgfx
    cat >"$OUT/libm.c" <<'EOF'
double floor(double x)
{
    double t = (double)(long)x;
    return t > x ? t - 1 : t;
}
double ceil(double x)
{
    double t = (double)(long)x;
    return t < x ? t + 1 : t;
}
EOF
    BUILD="set -ex
        ARGS='target=i386-pc-kora CROSS=$CROSS NODEPS=y'
        SYS=/src/$OUT/sys
        make -j4 \$ARGS NOCOV=y
        cd /src/$OUT/libc
        make -j4 -f /kora-libc/Makefile \$ARGS prefix=\$SYS install
        ${CROSS}gcc -O1 -fPIC -fno-builtin -c ../libm.c -o ../libm.o
        ${CROSS}ar rcs \$SYS/lib/libm.a ../libm.o
        cd /src/$OUT/lgfx
        make -j4 -f /kora-lgfx/Makefile \$ARGS disto=kora use_ft=n use_png=n sysdir=\$SYS prefix=\$SYS install
        CC='${CROSS}gcc -B/src/$OUT/sys/lib'"
    if [ "$APP" = "terminal" ]; then
        BUILD="$BUILD
        cd /src/$OUT/desktop
        make -f /kora-desktop/Makefile \$ARGS CC=\"\$CC\" sysdir=\$SYS terminal
        cd /src/$OUT/krish
        make -f /kora-krish/Makefile \$ARGS CC=\"\$CC\" sysdir=\$SYS krish
        cd /src/$OUT/utils
        make -f /kora-utils/Makefile \$ARGS CC=\"\$CC\" sysdir=\$SYS $COMMANDS"
    else
        BUILD="$BUILD
        cd /src/$OUT/utils
        make -f /kora-utils/Makefile \$ARGS CC=\"\$CC\" sysdir=\$SYS $APP"
    fi
    MOUNTS=()
    for repo in $REPOS; do
        MOUNTS+=(-v "$SOURCES/$repo:/$repo:ro")
    done
    if ! docker run --rm -v "$REPO_ROOT:/src" "${MOUNTS[@]}" \
            -w /src "$DOCKER_IMAGE" bash -c "$BUILD" >"$OUT/build.log" 2>&1; then
        tail -n 30 "$OUT/build.log"
        exit 1
    fi
fi
BIN="$OUT/utils/bin/$APP"
[ "$APP" = "terminal" ] && BIN="$OUT/desktop/bin/terminal"
[ -f "$BIN" ] || { echo "'$APP' isn't built, run without -s" >&2; exit 1; }

# -- Images --------------------------------------------------------------------
# COPYFILE_DISABLE avoids the "._name" entries added by macOS
export COPYFILE_DISABLE=1
rm -rf "$OUT/cd"
mkdir -p "$OUT/cd"
# QEMU puts the ramdisk just after the kernel, it has to end before 0xA0000
tar cf "$OUT/drivers.tar" -C lib ata.ko isofs.ko ps2.ko vga.ko
if [ "$APP" = "terminal" ]; then
    cp "$BIN" "$OUT/krish/bin/krish" "$OUT/cd/"
    cp -R "$OUT/utils/bin" "$OUT/cd/bin"
    printf 'Hello from Kora!\n' >"$OUT/cd/readme.txt"
else
    cp "$BIN" "$OUT/cd/krish"
fi
cp "$OUT/sys/lib/libc.so" "$OUT/sys/lib/libgfx.so" "$OUT/cd/"
$MKISO -quiet -R -o "$OUT/app.iso" "$OUT/cd" >"$OUT/iso.log" 2>&1 || { cat "$OUT/iso.log" >&2; exit 1; }

# -- Run -----------------------------------------------------------------------
$RUN || exit 0
echo "==> Run $APP, the log is on $OUT/serial.log"
exec qemu-system-i386 -kernel bin/kora-i386.krn -initrd "$OUT/drivers.tar" \
    -cdrom "$OUT/app.iso" -vga std -m 64 -smp 2 -net none -no-reboot \
    -serial "file:$OUT/serial.log" "$@"
