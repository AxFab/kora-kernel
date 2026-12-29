#!/usr/bin/env bash
# scripts/run-app.sh
#
# Run a graphical program (kora-utils/src/ui) alone on the kernel, under QEMU.
#
# The kernel, kora-libc, kora-lgfx and the program are built inside the
# axfab/kora-gcc Docker image, from the repositories next to this one. Without
# compositor, the program uses the whole screen.
#
# The drivers are on a ramdisk, the program and its libraries on a CD-ROM. The
# kernel starts '/krish' on the CD-ROM, so here that's the program.
#
# Usage:
#   scripts/run-app.sh [-s] [-n] [PROGRAM] [-- QEMU OPTIONS]
#
#   PROGRAM     calc (default), mine-sweeper...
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
for repo in kora-libc kora-lgfx kora-utils; do
    [ -d "$SOURCES/$repo" ] || { echo "'$SOURCES/$repo' not found" >&2; exit 1; }
done
[ -f "$SOURCES/kora-utils/src/ui/$APP.c" ] || { echo "Unknown program '$APP'" >&2; exit 1; }

cd "$REPO_ROOT"

# -- Build ---------------------------------------------------------------------
if ! $SKIP; then
    . scripts/stale.sh
    echo "==> Build"
    rm -rf "$OUT"
    mkdir -p "$OUT"/{libc,lgfx,utils,sys/lib}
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
        cd /src/$OUT/utils
        make -f /kora-utils/Makefile \$ARGS CC='${CROSS}gcc -B/src/$OUT/sys/lib' sysdir=\$SYS $APP"
    if ! docker run --rm -v "$REPO_ROOT:/src" -v "$SOURCES/kora-libc:/kora-libc:ro" \
            -v "$SOURCES/kora-lgfx:/kora-lgfx:ro" -v "$SOURCES/kora-utils:/kora-utils:ro" \
            -w /src "$DOCKER_IMAGE" bash -c "$BUILD" >"$OUT/build.log" 2>&1; then
        tail -n 30 "$OUT/build.log"
        exit 1
    fi
fi
[ -f "$OUT/utils/bin/$APP" ] || { echo "'$APP' isn't built, run without -s" >&2; exit 1; }

# -- Images --------------------------------------------------------------------
# COPYFILE_DISABLE avoids the "._name" entries added by macOS
export COPYFILE_DISABLE=1
rm -rf "$OUT/cd"
mkdir -p "$OUT/cd"
# QEMU puts the ramdisk just after the kernel, it has to end before 0xA0000
tar cf "$OUT/drivers.tar" -C lib ata.ko isofs.ko ps2.ko vga.ko
cp "$OUT/utils/bin/$APP" "$OUT/cd/krish"
cp "$OUT/sys/lib/libc.so" "$OUT/sys/lib/libgfx.so" "$OUT/cd/"
$MKISO -quiet -R -o "$OUT/app.iso" "$OUT/cd" >"$OUT/iso.log" 2>&1 || { cat "$OUT/iso.log" >&2; exit 1; }

# -- Run -----------------------------------------------------------------------
$RUN || exit 0
echo "==> Run $APP, the log is on $OUT/serial.log"
exec qemu-system-i386 -kernel bin/kora-i386.krn -initrd "$OUT/drivers.tar" \
    -cdrom "$OUT/app.iso" -vga std -m 64 -smp 2 -net none -no-reboot \
    -serial "file:$OUT/serial.log" "$@"
