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
#include <kernel/memory.h>
#include <kernel/errno.h>

/* Those routines check what an application gives to a system call, before the
 * kernel uses it. The memory might not be resolved yet, the page faults will do
 * it. Nothing prevents another thread to unmap the memory after the check. */

/* Look for the VMA of an address, and check its access rights (VM_RD, VM_WR).
 * Returns the end of the VMA, or zero if this can't be used. */
static size_t vmsp_check_area(vmsp_t *vmsp, size_t address, int flags)
{
    size_t end = 0;
    splock_lock(&vmsp->lock);
    vma_t *vma = vmsp_find_area(vmsp, address);
    if (vma != NULL && (vma->flags & flags & VM_RWX) == (flags & VM_RWX))
        end = vma->node.value + vma->length;
    splock_unlock(&vmsp->lock);
    if (end == 0)
        errno = EFAULT;
    return end;
}

/* Load a page right now. There might be no memory left, or nothing on the file:
 * that's an error here, but the kernel can't recover from a page fault. */
static int vmsp_check_page(vmsp_t *vmsp, size_t address, int flags)
{
    bool write = (flags & VM_WR) != 0;
    address = ALIGN_DW(address, PAGE_SIZE);
    for (;;) {
        bool missing = mmu_read(address) == 0;
        if (!missing && (!write || (mmu_read_flags(address) & VM_WR) != 0))
            return 0;
        if (vmsp_resolve(vmsp, address, missing, write) != 0) {
            if (errno != ENOMEM)
                errno = EFAULT;
            return -1;
        }
    }
}

/* Check a buffer can be used, it might be over several VMAs */
int vmsp_check(vmsp_t *vmsp, const void *ptr, size_t len, int flags)
{
    size_t address = (size_t)ptr;
    size_t limit = address + len;
    if (limit < address) {
        errno = EFAULT;
        return -1;
    }

    size_t end = 0;
    while (address < limit) {
        if (address >= end)
            end = vmsp_check_area(vmsp, address, flags);
        if (end == 0 || vmsp_check_page(vmsp, address, flags) != 0)
            return -1;
        address = ALIGN_DW(address, PAGE_SIZE) + PAGE_SIZE;
    }
    return 0;
}

/* Check a string can be read, and is ended before `max` characters */
int vmsp_check_str(vmsp_t *vmsp, const char *str, size_t max)
{
    while (max > 0) {
        size_t len = MIN(max, PAGE_SIZE - (size_t)str % PAGE_SIZE);
        if (vmsp_check(vmsp, str, len, VM_RD) != 0)
            return -1;
        if (strnlen(str, len) < len)
            return 0;
        str += len;
        max -= len;
    }

    errno = EINVAL;
    return -1;
}

/* Check an array of strings, which must end by NULL. All of it can't be larger
 * than `max` bytes. */
int vmsp_check_strarray(vmsp_t *vmsp, const char **str, size_t max)
{
    for (;; ++str) {
        if (vmsp_check(vmsp, str, sizeof(char *), VM_RD) != 0)
            return -1;
        if (*str == NULL)
            return 0;
        if (vmsp_check_str(vmsp, *str, 4096) != 0)
            return -1;

        size_t len = sizeof(char *) + strlen(*str) + 1;
        if (len > max) {
            errno = E2BIG;
            return -1;
        }
        max -= len;
    }
}
