#!/usr/bin/env cli_fs
# ---------------------------------------------------------------------------
# Remove a device while it's used: its name disappears, the files which are still
# open only give errors, and everything is released once they are closed.

IMG_RM rmdev.img
IMG_RM rmdev2.img
ERROR ON
IMG_CREATE rmdev.img 64M
IMG_TABLE rmdev.img mbr 1:83:2048:40000,2:0c:42048:40000
IMG_CREATE rmdev2.img 16M

# ---------------------------------------------------------------------------
# Nobody uses it
IMG_OPEN rmdev.img sda
STAT /sda1
RMDEV sda
ERROR ENOENT
STAT /sda
STAT /sda1
RMDEV sda
RMDEV nothing
# The directories and the root aren't devices
RMDEV disk
ERROR ON

# ---------------------------------------------------------------------------
# A disk and a partition opened by a program
IMG_OPEN rmdev.img sda
OPEN /sda RDWR 0 @disk
OPEN /sda1 RDWR 0 @part
READ @buf @disk 4K 0
READ @buf @part 4K 0
RMDEV sda
ERROR ENOENT
STAT /sda
STAT /sda1
STAT /sda2
ERROR ENODEV
# What was on the cache, or not
READ @buf @disk 4K 0
READ @buf @disk 4K 64K
READ @buf @part 4K 0
READ @buf @part 4K 64K
WRITE @buf @disk 4K 0
WRITE @buf @part 4K 64K
ERROR ON

# Its name is free for another disk, those files don't see it
IMG_OPEN rmdev2.img sda
FORMAT ext2 /sda
MOUNT /sda ext2 /mnt/one
CREATE /mnt/one/file
ERROR ENOENT
STAT /sda1
ERROR ENODEV
READ @buf @disk 4K 0
ERROR ON
CLOSE @disk
ERROR ENODEV
READ @buf @part 4K 0
ERROR ON
CLOSE @part
RMBUF @buf
STAT /mnt/one/file
UMOUNT /mnt/one
RMDEV sda

# ---------------------------------------------------------------------------
# Only one partition
IMG_OPEN rmdev.img sda
OPEN /sda1 RDONLY 0 @part
RMDEV sda1
ERROR ENOENT
STAT /sda1
ERROR ENODEV
READ @buf @part 4K 0
ERROR ON
STAT /sda2
CLOSE @part
RMBUF @buf
RESCAN /sda
STAT /sda1

# ---------------------------------------------------------------------------
# With volumes, which can still be unmounted
FORMAT ext2 /sda1
FORMAT vfat /sda2
MOUNT /sda1 ext2 /mnt/one
MOUNT /sda2 vfat /mnt/two
IMG_OPEN lorem_sm.txt lorem_sm
DD /lorem_sm /mnt/one/file
DD /lorem_sm /mnt/two/file
OPEN /mnt/one/file RDWR 0 @one
RMDEV sda
ERROR EIO
CREATE /mnt/one/new
CREATE /mnt/two/new
ERROR ON
IMG_OPEN rmdev2.img sda
MOUNT /sda ext2 /mnt/three
STAT /mnt/three/file
UMOUNT /mnt/one
UMOUNT /mnt/two
CLOSE @one
UMOUNT /mnt/three
RESTART

# What was written before is there
IMG_OPEN rmdev.img sda
MOUNT /sda1 ext2 /mnt/one
MOUNT /sda2 vfat /mnt/two
CRC32 /mnt/one/file 3c8fb882
CRC32 /mnt/two/file 3c8fb882
# The end removes all the devices, and a volume which is mounted
RESTART

# ---------------------------------------------------------------------------
# The names kept by the kernel
CACHE ON
IMG_OPEN rmdev.img sda
STAT /sda1
RMDEV sda
ERROR ENOENT
STAT /sda1
ERROR ON
DEV_RACE rmdev.img sdb 300
RESTART
