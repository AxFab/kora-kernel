
# ----------------------------------------------------------------------------
# Cut and remove mappings
ERROR ON

# Lengths are rounded up
KMAP ANON 12k rw @mu1
TOUCH @mu1 w
TOUCH @mu1+4k w
TOUCH @mu1+8k w
KUNMAP @mu1 1
ERROR ENOMEM
TOUCH @mu1 r
ERROR ON
TOUCH @mu1+4k w

# Remove the middle, then over the hole
KMAP ANON 4k rw @mu2
TOUCH @mu2 w
KUNMAP @mu1+4k 4k
TOUCH @mu1+8k w
KUNMAP @mu1 12k
ERROR ENOMEM
TOUCH @mu1+8k r
ERROR ON

# Several kinds of mappings at once
USPACE_CREATE @us1
MMAP ANON 8k rw @mu3
MMAPX FILECPY 8k rw lorem_sm.txt 0 @mu4
MMAPX FILE 8k rw lorem_sm.txt 0 @mu5
MMAP HEAP 8k rw @mu6
TOUCH @mu3+4k w
TOUCH @mu4 r
TOUCH @mu4+4k w
TOUCH @mu5 w
TOUCH @mu5+4k r
TOUCH @mu6 w
SHOW

# Cut in the middle of private and shared pages
MPROTECT @mu4+4k 8k r
TOUCH @mu4 w
TOUCH @mu5+4k w
ERROR ENOMEM
TOUCH @mu4+4k w
TOUCH @mu5 w
ERROR ON
MPROTECT @mu4 12k rw
TOUCH @mu4+4k w
TOUCH @mu5 w

# Nothing is changed when a part of the range is wrong
ERROR EINVAL
MPROTECT @mu5 12k r
MUNMAP @mu5 12k
MPROTECT @mu5+1 4k r
MUNMAP @mu5+1 4k
MUNMAP @mu5 0
ERROR ON
TOUCH @mu5 w

# No access at all
MPROTECT @mu3 8k -
ERROR ENOMEM
TOUCH @mu3 r
TOUCH @mu3+4k r
ERROR ON
MPROTECT @mu3 8k rw
TOUCH @mu3 w
TOUCH @mu3+4k w

MUNMAP @mu3+4k 8k
MUNMAP @mu3 32k
SHOW
ERROR ENOMEM
MPROTECT @mu3 4k r
ERROR ON
USPACE_CLOSE @us1

DEL @mu1
DEL @mu2
DEL @mu3
DEL @mu4
DEL @mu5
DEL @mu6
