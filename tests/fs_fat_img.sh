#!/usr/bin/env cli_fs
# ---------------------------------------------------------------------------
# Content of the volumes used by fs_fatimg.sh

ERROR ON
LS .
LS Kah
CRC32 Kah/Bar.txt 3c8fb882
CRC32 Kah/Lorem.txt 3c8fb882
CRC32 Kah/Lrz/Foo.txt 3c8fb882
CRC32 Kah/Sto/Lorem.txt 3c8fb882
SIZE Kah/Foo.blank 0
STAT Kah/Bnz/sample_k1.txt REG
LS 'A directory with a long name' 1
CRC32 'A directory with a long name/été 2026 €.text' 3c8fb882
CRC32 SHORT.TXT 3c8fb882
CRC32 lower.txt 3c8fb882

# Change it
UNLINK Kah/Sto/Lorem.txt
RENAME Kah/Lrz 'Kah/Bnz/moved directory'
RENAME 'A directory with a long name/été 2026 €.text' Kah/Sto/other.txt
RMDIR 'A directory with a long name'
RENAME Kah/Bar.txt Kah/Lorem.txt
IMG_OPEN lorem_sm.txt lorem_sm
DD /dev/lorem_sm Kah/new.txt 1K 100K
TRUNCATE Kah/Sto/other.txt 100
TRUNCATE Kah/Sto/other.txt 50000
SIZE Kah/Sto/other.txt 50000
CRC32 'Kah/Bnz/moved directory/Foo.txt' 3c8fb882
MKDIR 'Another directory'
MKDIR 'Another directory/sub'
