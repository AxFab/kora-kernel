#!/usr/bin/env cli_fs
# ---------------------------------------------------------------------------
# The files kept in memory, with the same operations as on ext2

ERROR ON

MOUNT - tmpfs /mnt/tmp
CHROOT /mnt/tmp
MOUNT - devfs /dev

# ---------------------------------------------------------------------------

LS .
INCLUDE fs_mkdir.sh
INCLUDE fs_rmdir.sh
INCLUDE fs_open.sh
INCLUDE fs_unlink.sh
INCLUDE fs_symlink.sh
INCLUDE fs_link.sh
INCLUDE fs_chmod.sh
INCLUDE fs_truncate.sh
INCLUDE fs_rename.sh
INCLUDE fs_utimes.sh
INCLUDE fs_readwrite.sh

# What remains must be released with the volume
MKDIR Kah 0755
MKDIR Kah/Zig 0755
CREATE Kah/Zig/Sto 0644
SYMLINK ../Zig/Sto Kah/Zig/Blaz
RESTART
