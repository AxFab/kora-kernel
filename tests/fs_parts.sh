#!/usr/bin/env cli_fs
# ---------------------------------------------------------------------------
# Partition tables, MBR and GPT. Look at the log: `PART` gives the first sector and
# the number of sectors of a partition.

IMG_RM parts.img
IMG_RM parts4k.img
ERROR ON

# ---------------------------------------------------------------------------
# MBR, the first partition isn't on a page boundary
IMG_CREATE parts.img 64M
IMG_TABLE parts.img mbr 1:83:63:40001,3:0c:42000:30000
IMG_OPEN parts.img sda
PART /sda1 63 40001
PART /sda3 42000 30000
ERROR ENOENT
STAT /sda2
STAT /sda4
ERROR EINVAL
RESCAN /sda1
ERROR ON

FORMAT ext2 /sda1
FORMAT vfat /sda3
MOUNT /sda1 ext2 /mnt/one
MOUNT /sda3 vfat /mnt/two
# The disk is used
ERROR EBUSY
RESCAN /sda
MOUNT /sda vfat /mnt/all
MOUNT /sda1 ext2 /mnt/all
FORMAT vfat /sda
FORMAT vfat /sda3
ERROR ON
IMG_OPEN lorem_sm.txt lorem_sm
IMG_OPEN lorem_md.txt lorem_md
DD /lorem_sm /mnt/one/file
DD /lorem_md /mnt/one/large 16K
DD /lorem_sm /mnt/two/file
DD /lorem_md /mnt/two/large 16K
CRC32 /mnt/one/file 3c8fb882
CRC32 /mnt/two/file 3c8fb882
RESTART

# Everything is on the disk, each partition at its own place
IMG_OPEN parts.img hd0
PART /hd0p1 63 40001
PART /hd0p3 42000 30000
MOUNT /hd0p1 ext2 /mnt/one
MOUNT /hd0p3 vfat /mnt/two
CRC32 /mnt/one/file 3c8fb882
CRC32 /mnt/two/file 3c8fb882
CRC32 /mnt/one/large b69a152f
CRC32 /mnt/two/large b69a152f
UMOUNT /mnt/one
UMOUNT /mnt/two
RESTART

# ---------------------------------------------------------------------------
# Logical partitions, and the table changes
IMG_RM parts.img
IMG_CREATE parts.img 64M
IMG_TABLE parts.img mbr 1:83:2048:2048,2:05:10000:60000,5:83:10063:1000,6:82:20063:3000,7:83:30063:40
IMG_OPEN parts.img sda
PART /sda1 2048 2048
PART /sda5 10063 1000
PART /sda6 20063 3000
PART /sda7 30063 40
ERROR ENOENT
STAT /sda2
STAT /sda8
ERROR ON
IMG_TABLE parts.img gpt 1:83:2048:4096
RESCAN /sda
PART /sda1 2048 4096
ERROR ENOENT
STAT /sda5
ERROR ON
# A partition opened by a program
OPEN /sda1 RDONLY 0 @part
ERROR EBUSY
RESCAN /sda
ERROR ON
CLOSE @part
RESCAN /sda
# A volume on the whole disk removes the table
FORMAT vfat /sda
ERROR ENOENT
STAT /sda1
ERROR ON
MOUNT /sda vfat /mnt/all
RESTART

# ---------------------------------------------------------------------------
# GPT: 131072 sectors, the last partition is up to the copy of the table
IMG_RM parts.img
IMG_CREATE parts.img 64M
IMG_TABLE parts.img gpt 1:28:34:2000:EFI,2:af:2048:100000:Kora_root,128:af:102048:28991:a/b
IMG_OPEN parts.img sda
PART /sda1 34 2000
PART /sda2 2048 100000
PART /sda128 102048 28991
LS /disk/by-label
LS /disk/by-uuid
FORMAT ext2 /sda2
MOUNT /sda2 ext2 /mnt/one
CREATE /mnt/one/file
RESTART

# The first header is damaged, then an entry of the first table
IMG_POKE parts.img 552 1
IMG_OPEN parts.img sda
PART /sda2 2048 100000
MOUNT /sda2 ext2 /mnt/one
STAT /mnt/one/file
RESTART
IMG_TABLE parts.img gpt 1:28:34:2000,2:af:2048:100000
IMG_POKE parts.img 1060 7
IMG_OPEN parts.img sda
PART /sda1 34 2000
# And both
IMG_POKE parts.img -500 9
RESCAN /sda
ERROR ENOENT
STAT /sda1
ERROR ON
RESTART

# Sectors of 4 Kb
IMG_CREATE parts4k.img 64M
IMG_TABLE parts4k.img gpt4k 1:af:6:1000,2:af:1006:15372
IMG_OPEN parts4k.img sdb 4096
PART /sdb1 6 1000
PART /sdb2 1006 15372
FORMAT ext2 /sdb2
MOUNT /sdb2 ext2 /mnt/one
CREATE /mnt/one/file
RESTART
IMG_TABLE parts4k.img mbr4k 1:83:1:10,2:0f:100:8000,5:83:200:300
IMG_OPEN parts4k.img sdb 4096
PART /sdb1 1 10
PART /sdb5 200 300
RESTART

# ---------------------------------------------------------------------------
# Wrong tables: out of the disk, on each other, on the table, or endless
IMG_RM parts.img
IMG_CREATE parts.img 64M
IMG_TABLE parts.img mbr 1:83:131000:73,2:83:131000:72,3:83:130000:1001,4:83:0:50
IMG_OPEN parts.img sda
PART /sda2 131000 72
ERROR ENOENT
STAT /sda1
STAT /sda3
STAT /sda4
ERROR ON
IMG_TABLE parts.img mbr 1:83:4294967295:4294967295,2:05:10000:60000,5:83:10063:100,6:83:20000:100
# The table of the second logical partition gives the first one again
IMG_POKE parts.img 10239954 5
IMG_POKE parts.img 10239958 62
RESCAN /sda
PART /sda5 10063 100
PART /sda6 20000 100
ERROR ENOENT
STAT /sda1
STAT /sda7
STAT /sda8
ERROR ON
IMG_TABLE parts.img gpt 1:83:33:10,2:83:131038:2,3:83:131000:39,4:83:200:0
RESCAN /sda
PART /sda3 131000 39
ERROR ENOENT
STAT /sda1
STAT /sda2
STAT /sda4
ERROR ON
# The first sector of a volume: it isn't a table
IMG_TABLE parts.img mbr 1:83:2048:2048
IMG_POKE parts.img 446 0x31
RESCAN /sda
ERROR ENOENT
STAT /sda1
ERROR ON
RESTART
