#!/usr/bin/env cli_fs
# ---------------------------------------------------------------------------

IMG_RM fat32.img
ERROR ON

IMG_CREATE fat32.img 36M
IMG_OPEN fat32.img hdd
FORMAT fat32 /hdd
MOUNT /hdd fat32 /mnt/hdd
CHROOT /mnt/hdd
MOUNT - devfs /dev

INCLUDE fs_fat_files.sh
DD /dev/lorem_md Kah/large 16K
CRC32 Kah/large
RESTART

# ---------------------------------------------------------------------------
IMG_OPEN fat32.img hdd
MOUNT /hdd vfat /mnt/hdd
CHROOT /mnt/hdd
MOUNT - devfs /dev

SIZE Kah/large 5584252
UNLINK Kah/large
INCLUDE fs_fat_read.sh
RESTART
