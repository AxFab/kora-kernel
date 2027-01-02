/*
 *      This file is part of the KoraOS project.
 *  Copyright (C) 2015  <Fabien Bavent>
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU Affero General Public License as
 *  published by the Free Software Foundation, either version 3 of the
 *  License, or (at your option) any later version.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU Affero General Public License for more details.
 *
 *  You should have received a copy of the GNU Affero General Public License
 *  along with this program.  If not, see <http://www.gnu.org/licenses/>.
 *
 *   - - - - - - - - - - - - - - -
 */
#include <kernel/tasks.h>
#include <kernel/memory.h>
#include <kernel/vfs.h>
#include <kernel/errno.h>
#include <kernel/syscalls.h>

#include <kernel/mman.h>
#include <bits/io.h>

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

/* Check the access rights asked by an application */
static int mmap_access(unsigned prot)
{
    if ((prot & PROT_WRITE) && (prot & PROT_EXEC)) {
        errno = ENOTSUP;
        return -1;
    }
    return ((prot & PROT_READ) ? VM_RD : 0)
        | ((prot & PROT_WRITE) ? VM_WR : 0)
        | ((prot & PROT_EXEC) ? VM_EX : 0);
}

/* Look for the kind of mapping to do for a file, or -1 if it's not allowed */
static int mmap_file(file_t *file, int access, unsigned flags)
{
    inode_t *ino = file->ino;
    bool device = ino->ops != NULL && ino->ops->fetch != NULL;
    if (!device && ino->type != FL_REG && ino->type != FL_BLK) {
        errno = ENODEV;
        return -1;
    }

    // The memory of a device (such as the screen) can't be copied
    bool shared = device || (flags & MAP_SHARED);
    int required = access & VM_RX ? VM_RD : 0;
    if (!device)
        required = VM_RD; // Even to write, we need the content first
    if (shared && access & VM_WR)
        required |= VM_WR;
    if ((file->oflags & required) != required) {
        errno = EACCES;
        return -1;
    }

    if (!shared)
        return VMA_FILECPY;
    return VMA_FILE | (file->oflags & VM_WR ? 0 : VMA_RDONLY);
}

void *sys_mmap(void *addr, size_t length, unsigned flags, int fd, size_t off)
{
    inode_t *ino = NULL;
    int vma = mmap_access(flags);
    if (vma < 0)
        return (void *) -1;

    length = ALIGN_UP(length, PAGE_SIZE);
    if (length == 0) {
        errno = EINVAL;
        return (void *) -1;
    }

    // The memory is given on its first use, but don't promise more than there is
    bool anonymous = flags & (MAP_HEAP | MAP_STACK | MAP_ANONYMOUS);
    if (page_require(anonymous && flags & MAP_POPULATE ? length / PAGE_SIZE : 1) != 0)
        return (void *) -1;
    if (anonymous && length / PAGE_SIZE > __mmu.pages_amount) {
        errno = ENOMEM;
        return (void *) -1;
    }

    if (flags & MAP_HEAP)
        vma |= VMA_HEAP;
    else if (flags & MAP_STACK)
        vma |= VMA_STACK;
    else if (flags & MAP_ANONYMOUS)
        vma |= flags & MAP_SHARED ? VMA_SHDANON : VMA_ANON;
    else {
        file_t *file = file_use(__current->fset, fd);
        if (file == NULL)
            return (void *) -1;
        int type = mmap_file(file, vma, flags);
        if (type >= 0)
            ino = vfs_open_inode(file->ino);
        int err = errno;
        file_release(file);
        errno = err;
        if (type < 0)
            return (void *) -1;
        vma |= type;
    }

    if (ino == NULL)
        off = 0;
    if (flags & MAP_FIXED)
        vma |= VMA_FIXED | VMA_REPLACE;
    if (flags & MAP_POPULATE)
        vma |= VM_RESOLVE;

    void *ptr = (void *)vmsp_map(__current->vmsp, (size_t)addr, length, ino, off, vma);

    if (ino != NULL)
        vfs_close_inode(ino);
    return ptr != NULL ? ptr : (void *) -1;
}

long sys_munmap(void *addr, size_t length)
{
    return vmsp_unmap(__current->vmsp, (size_t)addr, length);
}


long sys_mprotect(void *addr, size_t length, unsigned flags)
{
    int access = mmap_access(flags);
    if (access < 0)
        return -1;
    return vmsp_protect(__current->vmsp, (size_t)addr, length, access);
}
