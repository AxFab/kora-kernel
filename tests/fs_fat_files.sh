#!/usr/bin/env cli_fs
# ---------------------------------------------------------------------------
# Files on a FAT volume, included by fs_fat*.sh
# There are no rights, no owners and no links on this file system.

ERROR ON
IMG_OPEN lorem_sm.txt lorem_sm
IMG_OPEN lorem_md.txt lorem_md

# Directories and names
MKDIR Kah
STAT Kah DIR 0755
MKDIR Kah/Zig
MKDIR Kah/Zig/Sto
CREATE Kah/lower.txt 0644
STAT Kah/lower.txt REG 0755
CREATE Kah/UPPER.TXT
CREATE Kah/Mixed.Txt 0444
STAT Kah/Mixed.Txt REG 0555
CREATE 'Kah/a long name, with spaces.text'
CREATE 'Kah/a long name, with spaces.text2'
CREATE 'Kah/a long name, with spaces.text3'
CREATE 'Kah/a long name, with spaces.text4'
CREATE 'Kah/a long name, with spaces.text5'
CREATE 'Kah/a long name, with spaces.text6'
CREATE 'Kah/a long name, with spaces.text7'
CREATE Kah/été_à_la_plage_€_😀.txt
CREATE Kah/.hidden
CREATE Kah/a+b=[c];d,e
CREATE Kah/two.dots.gz
CREATE Kah/thirteen_char
CREATE Kah/exactly_twenty_six_letters
LS Kah 18
STAT Kah/été_à_la_plage_€_😀.txt REG

# Names that others systems can't see as different, or can't use
ERROR EEXIST
MKDIR Kah/ZIG
CREATE Kah/LOWER.TXT
CREATE Kah/ALONGN~1.TEX
MKDIR Kah/Zig
ERROR ENOENT
STAT Kah/LOWER.TXT
STAT Kah/ALONGN~1.TEX
STAT Kah/none
ERROR EINVAL
CREATE Kah/a:b
CREATE Kah/a?b
CREATE Kah/end.
CREATE 'Kah/end '
ERROR ENOTDIR
CREATE Kah/lower.txt/foo
ERROR ON

# Remove
ERROR ENOTEMPTY
RMDIR Kah/Zig
RMDIR Kah
ERROR EPERM
UNLINK Kah/Zig
ERROR ENOTDIR
RMDIR Kah/lower.txt
ERROR ENOENT
UNLINK Kah/none
RMDIR Kah/none
ERROR ENOSYS
SYMLINK Kah Lnk
ERROR EPERM
LINK Kah/lower.txt Kah/other
ERROR ON

# Rename
INO Kah/lower.txt - @i1
RENAME Kah/lower.txt Kah/Lower.txt
INO Kah/Lower.txt @i1
RENAME Kah/Lower.txt 'Kah/Zig/this one is now a long name'
ERROR ENOENT
STAT Kah/lower.txt
STAT Kah/Lower.txt
ERROR ON
RENAME 'Kah/Zig/this one is now a long name' Kah/lower.txt
INO Kah/lower.txt @i1
ERROR EEXIST
RENAME Kah/lower.txt Kah/upper.txt
ERROR ENOTDIR
RENAME Kah/Zig Kah/lower.txt
ERROR EISDIR
RENAME Kah/lower.txt Kah/Zig
ERROR EINVAL
RENAME Kah Kah/Zig/Foo
ERROR ON
MKDIR Dru
RENAME Kah/Zig Dru/Goz
STAT Dru/Goz/Sto DIR
MKDIR Bnz
ERROR ENOTEMPTY
RENAME Bnz Dru
ERROR ON
RENAME Dru/Goz Bnz
STAT Bnz/Sto DIR
CREATE Bnz/Sto/foo
UNLINK Bnz/Sto/foo
RMDIR Bnz/Sto
RMDIR Bnz
RMDIR Dru
DD /dev/lorem_sm Kah/two.dots.gz
RENAME Kah/two.dots.gz Kah/UPPER.TXT
CRC32 Kah/UPPER.TXT 3c8fb882
ERROR ENOENT
STAT Kah/two.dots.gz
ERROR ON

# Data
SIZE Kah/UPPER.TXT 18309
DD /dev/lorem_sm Kah/part 32
CRC32 Kah/part 3c8fb882
DD /dev/lorem_md Kah/data 1K 600K
SIZE Kah/data 614400
TRUNCATE Kah/data 234567
SIZE Kah/data 234567
TRUNCATE Kah/UPPER.TXT 5
TRUNCATE Kah/UPPER.TXT 18309
CRC32 Kah/UPPER.TXT f5ae86f8
TRUNCATE Kah/data 0
SIZE Kah/data 0
TRUNCATE Kah/data 123456
TRUNCATE Kah/data 1
ERROR EISDIR
TRUNCATE Kah 123
ERROR ON

# Removed, but still in use
OPEN Kah/part RDWR 0 @fd
UNLINK Kah/part
CREATE Kah/part2
DD /dev/lorem_sm Kah/part2
READ @bf0 /dev/lorem_sm 6000
WRITE @bf0 @fd 6000
READ @bf1 @fd 6000
CRC32 Kah/part2 3c8fb882
CLOSE @fd
RMBUF @bf0
RMBUF @bf1
CRC32 Kah/part2 3c8fb882
MKDIR Goz
CD Goz
RMDIR ../Goz
ERROR ENOENT
CREATE Lrz
MKDIR Lrz
ERROR ON
CD /

# Times and rights
UTIMES Kah/part2 1900000000 M
TIMES Kah/part2 M 1900000000
CHMOD Kah/part2 0444
STAT Kah/part2 REG 0555
CHMOD Kah/part2 0644
STAT Kah/part2 REG 0755
CHMOD Kah/part2 0400

# A directory of several clusters
MKDIR Many
INCLUDE fs_fat_many.sh
LS Many 60
UNLINK Many/a_file_with_a_long_name_10
UNLINK Many/a_file_with_a_long_name_11
UNLINK Many/a_file_with_a_long_name_12
CREATE Many/a_file_with_a_really_really_really_very_long_name_which_needs_more_entries
LS Many 58
