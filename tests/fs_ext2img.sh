#!/usr/bin/env cli_fs
# ---------------------------------------------------------------------------
# Work on the volumes created by the Linux tools, with several block sizes. The
# images are built by scripts/check.sh, which runs e2fsck on them at the end.
ERROR ON

# ---------------------------------------------------------------------------
# Volume created by mke2fs, 1 Kb blocks and inodes of 128 bytes
IMG_OPEN ext1k.img hdd
MOUNT /hdd ext2 /mnt/ldk
CHROOT /mnt/ldk
MOUNT - devfs /dev

INCLUDE fs_ext2img_ops.sh

# Use the three levels of indirect blocks
TRUNCATE Large 72000000
READ @buf Large 2000 71998000
WRITE @buf Large 2000 71990000
RMBUF @buf
TRUNCATE Large 69000000
TRUNCATE Large 300000
CRC32 Large 621e23cc

RESTART

# ---------------------------------------------------------------------------
# Volume created by mke2fs, 2 Kb blocks
IMG_OPEN ext2k.img hdd
MOUNT /hdd ext2 /mnt/ldk
CHROOT /mnt/ldk
MOUNT - devfs /dev

INCLUDE fs_ext2img_ops.sh
RESTART

# ---------------------------------------------------------------------------
# Volume created by mke2fs, 4 Kb blocks and inodes of 256 bytes
IMG_OPEN ext4k.img hdd
MOUNT /hdd ext2 /mnt/ldk
CHROOT /mnt/ldk
MOUNT - devfs /dev

INCLUDE fs_ext2img_ops.sh
RESTART

# ---------------------------------------------------------------------------
# Those have features that we don't support
IMG_OPEN ext4.img hdd
ERROR EBADF
MOUNT /hdd ext2 /mnt/ldk
ERROR ON
RESTART

IMG_OPEN extro.img hdd
MOUNT /hdd ext2 /mnt/ldk
CHROOT /mnt/ldk
CRC32 Kah/Bar.txt 3c8fb882
ERROR EROFS
MKDIR Zig
CREATE Zig
UNLINK Kah/Bar.txt
RENAME Kah/Bar.txt Zig
ERROR ON
RESTART
