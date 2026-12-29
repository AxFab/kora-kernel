#!/usr/bin/env cli_fs
# ---------------------------------------------------------------------------
# What fs_fat_files.sh has written, once the volume is mounted again

ERROR ON
LS Kah 17
STAT Kah/lower.txt REG 0755
STAT Kah/UPPER.TXT REG
STAT Kah/Mixed.Txt REG 0555
STAT Kah/.hidden REG
STAT Kah/été_à_la_plage_€_😀.txt REG
STAT 'Kah/a long name, with spaces.text7' REG
STAT Kah/a+b=[c];d,e REG
STAT Kah/thirteen_char REG
STAT Kah/exactly_twenty_six_letters REG
CRC32 Kah/UPPER.TXT f5ae86f8
CRC32 Kah/part2 3c8fb882
STAT Kah/part2 REG 0555
TIMES Kah/part2 M 1900000000
SIZE Kah/data 1
LS Many 58
STAT Many/a_file_with_a_really_really_really_very_long_name_which_needs_more_entries REG
UNLINK Kah/part2
MKDIR Kah/part2
RMDIR Kah/part2
