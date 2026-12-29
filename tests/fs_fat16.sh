#!/usr/bin/env cli_fs
# ---------------------------------------------------------------------------

IMG_RM fat16.img
ERROR ON

IMG_CREATE fat16.img 40M
IMG_OPEN fat16.img hdd
FORMAT fat16 /hdd
MOUNT /hdd fat16 /mnt/hdd
CHROOT /mnt/hdd
MOUNT - devfs /dev

INCLUDE fs_fat_files.sh
DD /dev/lorem_md Kah/large 16K
CRC32 Kah/large
RESTART

# ---------------------------------------------------------------------------
IMG_OPEN fat16.img hdd
MOUNT /hdd vfat /mnt/hdd
CHROOT /mnt/hdd
MOUNT - devfs /dev

SIZE Kah/large 5584252
UNLINK Kah/large
INCLUDE fs_fat_read.sh
RESTART
