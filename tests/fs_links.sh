#!/usr/bin/env cli_fs
# Included by fs_tarfs.sh and fs_isofs.sh, see make_links in scripts/check.sh
ERROR ON

LS .
LS Links
CRC32 Links/short 3c8fb882
CRC32 Links/hard 3c8fb882
CRC32 Links/dots 3c8fb882
CRC32 Links/directory/Bar.txt 3c8fb882
CRC32 a_directory_with_a_very_long_name_xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx/a_directory_with_a_very_long_name_xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx/file.txt 3c8fb882
LSTAT Links/short LNK
READLINK Links/short ../Kah/Bar.txt
READLINK Links/dots ./../Links/../Kah/Sto/Lorem.txt
STAT Links/directory DIR
STAT Links/empty1 REG 0644
STAT Links/empty2 REG 0644
SIZE Links/empty2 0
CD Links/directory
PWD /Kah
CD /
CD a_directory_with_a_very_long_name_xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx/a_directory_with_a_very_long_name_xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx
PWD /a_directory_with_a_very_long_name_xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx/a_directory_with_a_very_long_name_xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx
CD /
ERROR ENOENT
STAT Links/broken
STAT Links/nothing
ERROR ON
LSTAT Links/broken LNK
ERROR EROFS
OPEN Links/short WRONLY
OPEN Links/new RDWR:CREAT
CREATE Links/new
MKDIR Links/new
SYMLINK here Links/new
UNLINK Links/short
RMDIR Links
RENAME Links Other
CHMOD Links 0700
ERROR ON
