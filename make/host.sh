#!/bin/sh
#      This file is part of the KoraOS project.
#  Copyright (C) 2018  <Fabien Bavent>
#
#  This program is free software: you can redistribute it and/or modify
#  it under the terms of the GNU Affero General Public License as
#  published by the Free Software Foundation, either version 3 of the
#  License, or (at your option) any later version.
#
#  This program is distributed in the hope that it will be useful,
#  but WITHOUT ANY WARRANTY; without even the implied warranty of
#  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
#  GNU Affero General Public License for more details.
#
#  You should have received a copy of the GNU Affero General Public License
#  along with this program.  If not, see <http://www.gnu.org/licenses/>.
# -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-
#  This build script is generic.
#
#  Print the canonical triplet `arch-vendor-os` of a platform.
#
#    host.sh                 Triplet of the machine running the script
#    host.sh i386-kora       Normalize a (partial) triplet given as argument
#    host.sh x86_64-pc-linux-gnu
#
#  Canonical names:
#    arch    i386, x86_64, arm, aarch64
#    vendor  pc (x86), apple (macOS), unknown (others)
#    os      kora, linux-gnu, linux-musl, linux-android, darwin, win32
#
#  The script is plain POSIX sh (no bash needed, works on Alpine/busybox).
#  UNAME_M / UNAME_S / UNAME_O can be set to emulate another machine.

die () {
    echo "host.sh: $*" >&2
    exit 1
}

lower () {
    echo "$1" | tr 'A-Z' 'a-z'
}

# Canonical architecture name
norm_arch () {
    case "$1" in
        i[3-7]86|x86|ia32)          echo i386 ;;
        x86_64|amd64|x64)           echo x86_64 ;;
        arm|armv[4-7]*|armhf|armel) echo arm ;;
        aarch64|arm64|armv8*)       echo aarch64 ;;
        *) return 1 ;;
    esac
}

# Canonical operating system name
norm_os () {
    case "$(lower "$1")" in
        kora)                       echo kora ;;
        linux-musl*|*-musl)         echo linux-musl ;;
        linux-android*|android)     echo linux-android ;;
        linux*|gnu/linux|*-linux*)  echo linux-gnu ;;
        darwin*|macos*|osx)         echo darwin ;;
        win32|windows*|mingw*|msys*|cygwin*) echo win32 ;;
        *) return 1 ;;
    esac
}

# Default vendor for an arch / os pair
default_vendor () {
    case "$2" in
        darwin) echo apple; return ;;
    esac
    case "$1" in
        i386|x86_64) echo pc ;;
        *) echo unknown ;;
    esac
}

# Detect the C library of a Linux host
linux_libc () {
    if [ "$(uname -o 2>/dev/null)" = "Android" ]; then
        echo linux-android
    elif ls /lib/ld-musl-* >/dev/null 2>&1 || \
         ldd --version 2>&1 | grep -qi musl; then
        echo linux-musl
    else
        echo linux-gnu
    fi
}

if [ -n "$1" ]; then
    # Normalize the triplet given as parameter
    req_arch=${1%%-*}
    rest=${1#*-}
    [ "$rest" = "$1" ] && die "Invalid triplet '$1', expected arch-[vendor-]os"

    arch=$(norm_arch "$req_arch") || die "Unsupported architecture '$req_arch'"

    # Second field is a vendor only if we know it as such
    vendor=''
    case "${rest%%-*}" in
        pc|apple|unknown|none|w64|phone)
            vendor=${rest%%-*}
            [ "$vendor" = "phone" ] && vendor=unknown # Legacy name
            os_part=${rest#*-}
            [ "$os_part" = "$rest" ] && die "Missing operating system in '$1'"
            ;;
        *)
            os_part=$rest
            ;;
    esac

    os=$(norm_os "$os_part") || die "Unsupported platform '$os_part'"
    [ -n "$vendor" ] || vendor=$(default_vendor "$arch" "$os")
else
    # Detect the current machine
    m=${UNAME_M:-$(uname -m)}
    s=${UNAME_S:-$(uname -s)}

    arch=$(norm_arch "$m") || die "Unsupported architecture '$m'"

    case "$(lower "$s")" in
        linux)
            if [ -n "$UNAME_O" ]; then
                os=$(norm_os "$UNAME_O") || die "Unsupported platform '$UNAME_O'"
            else
                os=$(linux_libc)
            fi
            ;;
        *)
            os=$(norm_os "$s") || die "Unsupported platform '$s'"
            ;;
    esac

    vendor=$(default_vendor "$arch" "$os")
fi

echo "$arch-$vendor-$os"
