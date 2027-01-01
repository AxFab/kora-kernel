#!/usr/bin/env cli_fs
# ---------------------------------------------------------------------------
# Disks partitioned by sfdisk, with volumes of mke2fs: see make_parts() on
# scripts/check.sh, which also checks them at the end.
ERROR ON

IMG_OPEN partmbr.img sda
PART /sda1 2048 8192
PART /sda5 12288 32768
PART /sda6 47104 10000
PART /sda7 59392 71680
MOUNT /sda5 ext2 /mnt/img
CRC32 /mnt/img/Kah/Bar.txt 3c8fb882
MKDIR /mnt/img/New
RENAME /mnt/img/Kah/Bar.txt /mnt/img/New/Bar.txt
CRC32 /mnt/img/New/Bar.txt 3c8fb882
RESTART

IMG_OPEN partgpt.img sda
PART /sda1 2048 8192
PART /sda2 40 8
MOUNT - devfs /mnt/dev
STAT /mnt/dev/disk/by-uuid/01234567-89ab-cdef-0123-456789abcdef
STAT /mnt/dev/disk/by-label/Kora
STAT /mnt/dev/disk/by-label/Système_€
MOUNT /sda3 ext2 /mnt/img
CRC32 /mnt/img/Kah/Bar.txt 3c8fb882
SYMLINK Kah/Bar.txt /mnt/img/link
CRC32 /mnt/img/link 3c8fb882
RESTART

# More than 2 Tb, which doesn't fit on a MBR
IMG_OPEN partbig.img sda
PART /sda1 2048 6000000000
PART /sda2 6000002048 8192
RESTART
