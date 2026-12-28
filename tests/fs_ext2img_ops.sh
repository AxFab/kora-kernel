#!/usr/bin/env cli_fs
# ---------------------------------------------------------------------------
# Part of fs_ext2img.sh, look for the files written by Linux
INCLUDE fs_persist_rd2.sh
LS .
LS Many
CRC32 Links/short 3c8fb882
CRC32 Links/long 3c8fb882
STAT Kah/Bnz/sample_c1.txt REG 0644

# A file with a hole, that we fill
CRC32 Hole 53bb4e14
READ @buf Kah/Bar.txt 5000 0
WRITE @buf Hole 5000 700000
RMBUF @buf
CRC32 Hole 74ede888

# The pipe is ignored, but the directory isn't empty
ERROR ENOTEMPTY
RMDIR Links
ERROR ON

# Indexed directory
CREATE Many/new_file
UNLINK Many/a_file_with_a_long_name_17
RENAME Many/a_file_with_a_long_name_18 Many/other_file
ERROR ENOENT
STAT Many/a_file_with_a_long_name_17
STAT Many/a_file_with_a_long_name_18
ERROR ON
STAT Many/a_file_with_a_long_name_19

# Replace what has been written by Linux
UNLINK Links/short
UNLINK Links/long
UNLINK Kah/Bar.txt
SYMLINK ../Kah/Lorem.txt Links/short
CRC32 Links/short 3c8fb882

# Let the name to the next tests
RENAME Kah Linux
CRC32 Linux/Lorem.txt 3c8fb882
UNLINK Links/short

INCLUDE fs_mkdir.sh
INCLUDE fs_rename.sh
INCLUDE fs_link.sh
INCLUDE fs_symlink.sh
INCLUDE fs_unlink.sh
