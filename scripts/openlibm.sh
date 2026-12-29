#!/usr/bin/env bash
# scripts/openlibm.sh
#
# Build openlibm for Kora, as 'libm.so', and its own tests. This script is called
# inside the axfab/kora-gcc Docker image by run-app.sh and test-libm.sh.
#
# Usage: openlibm.sh SOURCES OUTPUT SYSROOT CROSS
#
#   SOURCES   repository of openlibm, never modified: its Makefile only builds
#             next to the sources, so we work on a copy
#   OUTPUT    directory for this copy and the programs test-double, test-float
#   SYSROOT   where kora-libc has been installed, the library goes to its 'lib'.
#             The headers are the ones of kora-libc.
#   CROSS     prefix of the compiler
# ------------------------------------------------------------------------------
set -euo pipefail

SOURCES="$1"
OUTPUT="$2"
SYSROOT="$3"
CROSS="$4"

rm -rf "$OUTPUT"
mkdir -p "$OUTPUT/src"
tar cf - -C "$SOURCES" --exclude=.git --exclude='*.o' --exclude='*.a' --exclude='*.so*' --exclude='*.dylib' . \
    | tar xf - -C "$OUTPUT/src"

# OS isn't the one of the container
make -C "$OUTPUT/src" -j4 OS=Kora ARCH=i387 "TOOLPREFIX=$CROSS" CFLAGS=-O2 \
    "CPPFLAGS=-isystem $SYSROOT/include" libopenlibm.a

CC="${CROSS}gcc -B$SYSROOT/lib"
$CC -shared -nostdlib -Wl,-soname,libm.so -o "$SYSROOT/lib/libm.so" \
    -Wl,--whole-archive "$OUTPUT/src/libopenlibm.a" -Wl,--no-whole-archive -L"$SYSROOT/lib" -lc -lgcc

cd "$OUTPUT/src/test"
for name in test-double test-float; do
    $CC -std=c99 -O1 -fno-builtin -D__BSD_VISIBLE -isystem "$SYSROOT/include" -I../include -I../src \
        -L"$SYSROOT/lib" -o "$OUTPUT/$name" "$name.c" -lm
done
