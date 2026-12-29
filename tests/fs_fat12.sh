#!/usr/bin/env cli_fs
# ---------------------------------------------------------------------------

IMG_RM fat12.img
ERROR ON

IMG_CREATE fat12.img 1440K
IMG_OPEN fat12.img fpy
FORMAT fat12 /fpy
MOUNT /fpy fat12 /mnt/lfp
CHROOT /mnt/lfp
MOUNT - devfs /dev

INCLUDE fs_fat_files.sh

# Fill the volume
ERROR ENOSPC
DD /dev/lorem_md full
ERROR ON
UNLINK full
DD /dev/lorem_sm Kah/after
CRC32 Kah/after 3c8fb882
UNLINK Kah/after
RESTART

# ---------------------------------------------------------------------------
IMG_OPEN fat12.img fpy
MOUNT /fpy vfat /mnt/lfp
CHROOT /mnt/lfp
MOUNT - devfs /dev

INCLUDE fs_fat_read.sh
RESTART
