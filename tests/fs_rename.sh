#!/usr/bin/env cli_fs
# ---------------------------------------------------------------------------
# Highly inspirated from `pjdfstest` testing program
# ---------------------------------------------------------------------------
# License for all REGression tests available with pjdfstest:
#
# Copyright (c) 2006-2012 Pawel Jakub Dawidek <pawel@dawidek.net>
# All rights reserved.
#
# Redistribution and use in source and binary forms, with or without
# modification, are permitted provided that the following conditions
# are met:
# 1. Redistributions of source code must retain the above copyright
#    notice, this list of conditions and the following disclaimer.
# 2. Redistributions in binary form must reproduce the above copyright
#    notice, this list of conditions and the following disclaimer in the
#    documentation and/or other materials provided with the distribution.
#
# THIS SOFTWARE IS PROVIDED BY THE AUTHORS AND CONTRIBUTORS ``AS IS'' AND
# ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
# IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
# ARE DISCLAIMED.  IN NO EVENT SHALL THE AUTHORS OR CONTRIBUTORS BE LIABLE
# FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
# DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS
# OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION)
# HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT
# LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY
# OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF
# SUCH DAMAGE.
# ---------------------------------------------------------------------------
ERROR ON

# ---------------------------------------------------------------------------
# rename changes file name

CREATE Kah 0644
LSTAT Kah REG 0644
LINKS Kah 1
INO Kah - @i1
RENAME Kah Zig
ERROR ENOENT
LSTAT Kah REG 0644
ERROR ON
LSTAT Zig REG 0644
LINKS Zig 1
INO Zig @i1
LINK Zig Kah
LSTAT Kah REG 0644
LINKS Kah 2
INO Kah @i1
LSTAT Zig REG 0644
LINKS Zig 2
INO Zig @i1
UNLINK Kah
UNLINK Zig


MKDIR Sto 0755
LSTAT Sto DIR 0755
LINKS Sto 2
INO Sto - @i2
RENAME Sto Blaz
ERROR ENOENT
LSTAT Sto DIR 0755
ERROR ON
LSTAT Blaz DIR 0755
LINKS Blaz 2
RMDIR Blaz

# ---------------------------------------------------------------------------
# rename changes the directory of a file, the content of a directory follows it
CACHE ON
MKDIR Kah
MKDIR Kah/Zig
MKDIR Kah/Zig/Sto
CREATE Kah/Zig/Sto/Blaz
MKDIR Dru
LINKS Kah 3
LINKS Dru 2
RENAME Kah/Zig Dru/Goz
LINKS Kah 2
LINKS Dru 3
STAT Dru/Goz/Sto/Blaz REG
STAT Dru/Goz/../../Kah DIR
ERROR ENOENT
STAT Kah/Zig/Sto/Blaz
ERROR ON
MKDIR Kah/Zig
ERROR ENOENT
STAT Kah/Zig/Sto
ERROR ON

# The working directory can be moved
CD Dru/Goz/Sto
RENAME ../../../Dru ../../../Lrz
STAT Blaz REG
CREATE Poo
CD ../../..
STAT Lrz/Goz/Sto/Poo REG
UNLINK Lrz/Goz/Sto/Poo

# ---------------------------------------------------------------------------
# rename replaces an existing file
CREATE Kah/Tbz
CREATE Lrz/Gnee
LINK Lrz/Gnee Lrz/Bnz
RENAME Kah/Tbz Lrz/Gnee
LINKS Lrz/Bnz 1
ERROR ENOENT
STAT Kah/Tbz
ERROR ON
UNLINK Lrz/Gnee

# rename does nothing if both names are links to the same file
LINK Lrz/Bnz Kah/Tbz
RENAME Kah/Tbz Lrz/Bnz
LINKS Kah/Tbz 2
UNLINK Kah/Tbz

# rename a symlink, not its target
SYMLINK Lrz/Bnz Tbz
RENAME Tbz Glap
LSTAT Glap LNK
STAT Glap REG
LINKS Lrz/Bnz 1
UNLINK Glap

# rename returns ENOTDIR when the 'from' argument is a directory, but 'to' is not a directory
ERROR ENOTDIR
RENAME Kah Lrz/Bnz

# rename returns EISDIR when the 'to' argument is a directory, but 'from' is not a directory
ERROR EISDIR
RENAME Lrz/Bnz Kah

# rename returns EINVAL when the 'from' argument is a parent directory of 'to'
ERROR EINVAL
RENAME Lrz Lrz/Goz/Zig

# rename returns EEXIST or ENOTEMPTY if the 'to' argument is a directory and is not empty
ERROR ENOTEMPTY
RENAME Kah Lrz/Goz
ERROR ON

# rename replaces an empty directory
RMDIR Kah/Zig
RENAME Lrz/Goz Kah
LINKS Lrz 2
LINKS Kah 3
STAT Kah/Sto/Blaz REG
UNLINK Kah/Sto/Blaz
RMDIR Kah/Sto
RMDIR Kah
UNLINK Lrz/Bnz
RMDIR Lrz
CACHE OFF

# ---------------------------------------------------------------------------
# rename returns ENAMETOOLONG if a component of either pathname exceeded {NAME_MAX} characters
# rename returns ENOENT if a component of the 'from' path does not exist, or a path prefix of 'to' does not exist
# rename returns EACCES when a component of either path prefix denies search permission
# rename returns EACCES when the requested link requires writing in a directory with a mode that denies write permission
# rename returns EPERM if the file pointed at by the 'from' argument has its immutable, undeletable or append-only flag set
# rename returns EPERM if the parent directory of the file pointed at by the 'from' argument has its immutable or append-only flag set
# rename returns EPERM if the parent directory of the file pointed at by the 'to' argument has its immutable flag set
# rename returns EACCES or EPERM if the directory containing 'from' is marked sticky, and neither the containing directory nor 'from' are owned by the effective user ID
# rename returns EACCES or EPERM if the file pointed at by the 'to' argument exists, the directory containing 'to' is marked sticky, and neither the containing directory nor 'to' are owned by the effective user ID
# rename returns ELOOP if too many symbolic links were encountered in translating one of the pathnames
# rename returns ENOTDIR if a component of either path prefix is not a directory
# rename returns EXDEV if the link named by 'to' and the file named by 'from' are on different file systems
# rename returns EINVAL/EBUSY when an attempt is made to rename '.' or '..'
# write access to subdirectory is required to move it to another directory
# rename changes file ctime
# unsuccefull rename does not changes file ctime
# rename succeeds when to is multiply linked

# ---------------------------------------------------------------------------
