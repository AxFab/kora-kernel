#!/usr/bin/env cli_fs
# ---------------------------------------------------------------------------
# Volumes written by dosfstools and mtools: see make_fat() on scripts/check.sh

ERROR ON
IMG_OPEN img12.img img12
MOUNT /img12 vfat /mnt/img
CHROOT /mnt/img
MOUNT - devfs /dev
INCLUDE fs_fat_img.sh
RESTART

# Clusters of 32 Kb
IMG_OPEN img16.img img16
MOUNT /img16 vfat /mnt/img
CHROOT /mnt/img
MOUNT - devfs /dev
INCLUDE fs_fat_img.sh
RESTART

IMG_OPEN img32.img img32
MOUNT /img32 vfat /mnt/img
CHROOT /mnt/img
MOUNT - devfs /dev
INCLUDE fs_fat_img.sh
RESTART

# Sectors of 4 Kb
IMG_OPEN img4k.img img4k
MOUNT /img4k vfat /mnt/img
CHROOT /mnt/img
MOUNT - devfs /dev
INCLUDE fs_fat_img.sh
RESTART

# Those aren't valid
IMG_OPEN lorem_md.img bad
ERROR EBADF
MOUNT /bad vfat /mnt/img
ERROR ON
RESTART
