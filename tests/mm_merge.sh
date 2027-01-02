
# ----------------------------------------------------------------------------
# Neighbour mappings of the same kind are merged
# EXPECT gives the count of VMAs, of private pages, then of shared pages
ERROR ON
USPACE_CREATE @um1

# Restrict one page in the middle, and give it back
MMAP ANON 20k rw @mm1
TOUCH @mm1 w
TOUCH @mm1+8k w
EXPECT 1 2 0
MPROTECT @mm1+8k 4k r
EXPECT 3 2 0
MPROTECT @mm1+12k 4k r
EXPECT 3 2 0
MPROTECT @mm1+4k 12k rw
EXPECT 1 2 0
TOUCH @mm1+8k w
TOUCH @mm1+16k w
EXPECT 1 3 0

# A hole, then the same memory again
MUNMAP @mm1+4k 8k
EXPECT 2 2 0
MMAP ANON 4k rw @mm2
EXPECT 2 2 0
MMAP ANON 4k r @mm3
EXPECT 3 2 0
MPROTECT @mm3 4k rw
EXPECT 1 2 0
MUNMAP @mm1 20k
EXPECT 0 0 0

# The heaps and the stacks can't be cut, so they're not merged
MMAP HEAP 8k rw @mm4
MMAP HEAP 8k rw @mm5
MMAP STACK 8k rw @mm6
MMAP STACK 8k rw @mm7
EXPECT 4 0 0
MUNMAP @mm4 32k
EXPECT 0 0 0

# A file: only if that's the same one, and what follows
MMAPX FILE 4k rw lorem_sm.txt 0 @mm8
MMAPX FILE 4k rw @mm8 4k @mm9
EXPECT 1 0 0
MMAPX FILE 4k rw @mm8 4k @mm10
EXPECT 2 0 0
MMAPX FILE 4k rw lorem_sm.txt 8k @mm11
EXPECT 3 0 0
MMAPX FILECPY 4k rw @mm11 12k @mm12
EXPECT 4 0 0
TOUCH @mm8 w
TOUCH @mm9 w
TOUCH @mm10 r
EXPECT 4 0 3
MUNMAP @mm8 20k
EXPECT 0 0 0

# Private and shared pages of a file
MMAPX FILECPY 16k rw lorem_sm.txt 0 @mm13
TOUCH @mm13 w
TOUCH @mm13+4k r
TOUCH @mm13+12k w
EXPECT 1 2 1
MPROTECT @mm13+4k 8k r
EXPECT 3 2 1
MPROTECT @mm13 16k r
EXPECT 1 2 1
MPROTECT @mm13 16k rw
TOUCH @mm13 w
TOUCH @mm13+4k w
EXPECT 1 3 0
MUNMAP @mm13+4k 4k
EXPECT 2 2 0
MUNMAP @mm13 16k
EXPECT 0 0 0
USPACE_CLOSE @um1

# ----------------------------------------------------------------------------
# The last one to use a page shared by a copy doesn't need to copy it
USPACE_CREATE @um1
MMAP ANON 16k rw @mm14
TOUCH @mm14 w
TOUCH @mm14+4k w
TOUCH @mm14+8k w
USPACE_CLONE @um2
EXPECT 1 0 3
SAME_PAGE @mm14 @um1
TOUCH @mm14 w
EXPECT 1 1 2
ERROR ON
USPACE_SELECT @um1
EXPECT 1 0 3
TOUCH @mm14 w
EXPECT 1 1 2

# Cut the mapping on one side only, then protect
MUNMAP @mm14+4k 4k
EXPECT 2 1 1
USPACE_SELECT @um2
EXPECT 1 1 2
MPROTECT @mm14 16k r
MPROTECT @mm14 16k rw
EXPECT 1 2 1
USPACE_CLOSE @um2
USPACE_SELECT @um1
EXPECT 2 1 1
TOUCH @mm14+8k w
EXPECT 2 2 0

# A copy of a copy
USPACE_CLONE @um2
USPACE_CLONE @um3
EXPECT 2 0 2
USPACE_SELECT @um1
USPACE_CLOSE @um1
USPACE_SELECT @um2
USPACE_CLOSE @um2
USPACE_SELECT @um3
EXPECT 2 0 2
USPACE_CLONE @um4
USPACE_SELECT @um3
USPACE_CLOSE @um3
USPACE_SELECT @um4
MUNMAP @mm14 4k
TOUCH @mm14+8k w
EXPECT 1 1 0
USPACE_CLOSE @um4

# Same thing for the private copy of a file
USPACE_CREATE @um1
MMAPX FILECPY 12k rw lorem_sm.txt 0 @mm15
TOUCH @mm15 w
TOUCH @mm15+4k w
TOUCH @mm15+8k r
EXPECT 1 2 1
USPACE_CLONE @um2
EXPECT 1 0 2
USPACE_SELECT @um1
EXPECT 1 0 3
USPACE_CLOSE @um1
USPACE_SELECT @um2
TOUCH @mm15 w
EXPECT 1 1 1
MPROTECT @mm15 12k r
MPROTECT @mm15 12k rw
EXPECT 1 2 0
USPACE_CLOSE @um2

# ----------------------------------------------------------------------------
# Shared anonymous memory
USPACE_CREATE @um1
MMAP SHARED 16k rw @mm16
TOUCH @mm16 w
EXPECT 1 0 1
IS_SHARED @mm16 1
USPACE_CLONE @um2

# Even a page which is used for the first time after the copy, on both sides
TOUCH @mm16 w
TOUCH @mm16+4k w
SAME_PAGE @mm16 @um1
USPACE_SELECT @um1
TOUCH @mm16+4k r
SAME_PAGE @mm16+4k @um2
TOUCH @mm16+8k w
USPACE_SELECT @um2
TOUCH @mm16+8k w
SAME_PAGE @mm16+8k @um1
EXPECT 1 0 3

# Cut, restrict and merge
MPROTECT @mm16+4k 4k r
ERROR ENOMEM
TOUCH @mm16+4k w
ERROR ON
EXPECT 3 0 3
MPROTECT @mm16+4k 4k rw
EXPECT 1 0 3
TOUCH @mm16+4k w
SAME_PAGE @mm16+4k @um1
MUNMAP @mm16+4k 4k
EXPECT 2 0 2
MUNMAP @mm16 4k
EXPECT 1 0 1
TOUCH @mm16+12k w

# Another mapping is another memory
MMAP SHARED 8k rw @mm17
EXPECT 2 0 2
MMAP ANON 4k rw @mm18
IS_SHARED @mm18 0
USPACE_SELECT @um1
USPACE_CLOSE @um1
USPACE_SELECT @um2
TOUCH @mm16+8k w
USPACE_CLOSE @um2

DEL @mm1
DEL @mm2
DEL @mm3
DEL @mm4
DEL @mm5
DEL @mm6
DEL @mm7
DEL @mm8
DEL @mm9
DEL @mm10
DEL @mm11
DEL @mm12
DEL @mm13
DEL @mm14
DEL @mm15
DEL @mm16
DEL @mm17
DEL @mm18
