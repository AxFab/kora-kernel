#!/usr/bin/env cli_fs
# Paths, links, working directory, root and mount points
ERROR ON

IMG_RM walk.img
IMG_CREATE walk.img 24M
IMG_OPEN walk.img hdd
FORMAT ext2 /hdd
MOUNT /hdd ext2 /mnt/ldk

# ---------------------------------------------------------------------------
# The files of a volume disappear with it, and it can be mounted again
MKDIR /mnt/ldk/Kah
CREATE /mnt/ldk/Kah/Zig 0644
STAT /mnt/ldk/Kah/Zig REG 0644
UMOUNT /mnt/ldk
ERROR ENOENT
STAT /mnt/ldk/Kah/Zig
STAT /mnt/ldk
ERROR ON
MOUNT /hdd ext2 /mnt/ldk
STAT /mnt/ldk/Kah/Zig REG 0644
ERROR EEXIST
MOUNT /hdd ext2 /mnt/ldk

# Not while it's the working directory, and only a mount point can be removed
ERROR ON
CD /mnt/ldk/Kah
PWD /mnt/ldk/Kah
ERROR EBUSY
UMOUNT /mnt/ldk
ERROR ON
CD ..
ERROR EBUSY
UMOUNT /mnt/ldk
ERROR ON
CD /
ERROR EINVAL
UMOUNT /mnt/ldk/Kah
UMOUNT /mnt
UMOUNT /

# A device has one volume at most, which lives until its last file is closed
ERROR EBUSY
MOUNT /hdd ext2 /mnt/again
FORMAT ext2 /hdd
ERROR ON
OPEN /mnt/ldk/Kah/Zig RDWR 0 @open
UMOUNT /mnt/ldk
ERROR EBUSY
MOUNT /hdd ext2 /mnt/again
FORMAT ext2 /hdd
ERROR ON
CLOSE @open
MOUNT /hdd ext2 /mnt/again
STAT /mnt/again/Kah/Zig REG 0644
UMOUNT /mnt/again
MOUNT /hdd ext2 /mnt/ldk

# The names of a directory belong to it: it must be possible to write there
MKDIR /mnt/ldk/Kah/Loc
CREATE /mnt/ldk/Kah/Loc/Zig 0644
CHMOD /mnt/ldk/Kah/Loc 0555
ERROR EACCES
CREATE /mnt/ldk/Kah/Loc/Sto 0644
MKDIR /mnt/ldk/Kah/Loc/Sto
SYMLINK Zig /mnt/ldk/Kah/Loc/Sto
LINK /mnt/ldk/Kah/Zig /mnt/ldk/Kah/Loc/Sto
UNLINK /mnt/ldk/Kah/Loc/Zig
RENAME /mnt/ldk/Kah/Loc/Zig /mnt/ldk/Kah/Sto
RENAME /mnt/ldk/Kah/Zig /mnt/ldk/Kah/Loc/Sto
ERROR ON
CHMOD /mnt/ldk/Kah/Loc 0755
UNLINK /mnt/ldk/Kah/Loc/Zig
RMDIR /mnt/ldk/Kah/Loc
ERROR EBUSY
RMDIR /mnt/ldk
UNLINK /mnt/ldk
RENAME /mnt/ldk /mnt/other
ERROR ON

# ---------------------------------------------------------------------------
# The root is its own parent
CHROOT /mnt/ldk
MOUNT - devfs /dev
PWD /
STAT .. DIR
STAT ../../Kah/Zig REG
CD Kah
PWD /Kah
CD ../../..
PWD /
ERROR EEXIST
MKDIR /
MKDIR .
ERROR EBUSY
RMDIR /
UNLINK /
RENAME / Sto
RENAME Kah /
RMDIR dev
ERROR ON
CHMOD / 0700
STAT / DIR 0700
CHMOD / 0755
ERROR EPERM
CHMOD /dev 0700
UTIMES /dev CM now
CHOWN /dev root
ERROR ON

# ---------------------------------------------------------------------------
# A path with a slash at the end is a directory
STAT Kah/ DIR
STAT Kah/. DIR
STAT Kah//Zig REG
ERROR ENOTDIR
STAT Kah/Zig/
STAT Kah/Zig/.
STAT Kah/Zig/..
ERROR ENOENT
STAT Nop/..
ERROR ON

# ---------------------------------------------------------------------------
# Links, from the root or from their own directory
MKDIR Sto
MKDIR Sto/Blaz
CREATE Sto/Blaz/Dru 0600
SYMLINK /Sto/Blaz Kah/abs
SYMLINK ../Sto/./Blaz/ Kah/rel
SYMLINK /Kah/abs/Dru Sto/file
SYMLINK ../../.. Sto/Blaz/top
SYMLINK / Sto/root
READLINK Kah/abs /Sto/Blaz
READLINK Kah/rel ../Sto/./Blaz/
LSTAT Kah/abs LNK
STAT Kah/abs DIR
STAT Kah/abs/Dru REG 0600
STAT Kah/rel/Dru REG 0600
STAT Kah/rel/../Blaz/Dru REG 0600
STAT Sto/file REG 0600
STAT Sto/root/Sto/root/Kah/Zig REG 0644
STAT Sto/Blaz/top/Kah/Zig REG 0644
CD Kah/abs
PWD /Sto/Blaz
CD ..
PWD /Sto
CD /
ERROR EINVAL
READLINK Kah/Zig nothing
ERROR ON
SYMLINK loop2 loop1
SYMLINK loop1 loop2
ERROR ELOOP
STAT loop1
STAT loop1/file
ERROR ENOTDIR
STAT Sto/file/Dru
ERROR ON

# Opening a link opens its target, and may create it
OPEN Sto/file RDONLY 0 @f1
CLOSE @f1
SYMLINK Later Kah/later
ERROR ENOENT
OPEN Kah/later RDONLY 0 @f2
ERROR EEXIST
OPEN Kah/later RDWR:CREAT:EXCL 0644 @f2
ERROR ON
OPEN Kah/later RDWR:CREAT 0640 @f2
CLOSE @f2
STAT Kah/Later REG 0640
LSTAT Kah/later LNK

ERROR ELOOP
OPEN Kah/later RDONLY:NOFOLLOW
ERROR ON
OPEN Kah/Later RDONLY:NOFOLLOW

# Devices
STAT /dev/null CHR
STAT /dev/disk DIR
LS /dev
LS /dev/disk
RESTART
