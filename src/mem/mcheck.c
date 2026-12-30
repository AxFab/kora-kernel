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
#include <kernel/stdc.h>
#include <kernel/tasks.h>
#include <kernel/memory.h>
#include <kernel/errno.h>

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

/* Load a page right now. There might be no memory left, or nothing on the file */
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

/* Check a buffer can be used and load its pages, it might be over several VMAs */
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

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

/* A pointer given by an application might be wrong, or become wrong at any time
 * as another thread can unmap the memory. So the kernel only uses copies, and a
 * page fault during a copy gives an error (see cpu_copy_user).
 *
 * Those functions might wait for a page, a mutex can be held but not a spin-lock.
 * As an exception, copy_from_user() can be used with a spin-lock but it fails when
 * the page isn't loaded: try again without the lock (see futex_wait). */

/* Is this buffer on the memory of the current application, and not of the kernel? */
static bool is_user(const void *ptr, size_t len)
{
    vmsp_t *vmsp = __current != NULL ? __current->vmsp : NULL;
    size_t address = (size_t)ptr;
    if (vmsp != NULL && address >= vmsp->lower_bound && address < vmsp->upper_bound
            && len <= vmsp->upper_bound - address)
        return true;
    errno = EFAULT;
    return false;
}

/* Check the access rights of a buffer, without loading its pages. That's useful
 * before an operation which can't be cancelled, but the copy can still fail. */
int check_user(const void *ptr, size_t len, int flags)
{
    if (len == 0)
        return 0;
    if (!is_user(ptr, len))
        return -1;
    size_t address = (size_t)ptr;
    size_t limit = address + len;
    while (address < limit) {
        address = vmsp_check_area(__current->vmsp, address, flags);
        if (address == 0)
            return -1;
    }
    return 0;
}

/* Prepare a copy. A page already loaded with those rights needs nothing more, so
 * most of the time there is no lock. The kernel isn't stopped by the pages without
 * any access, so those must be checked there. */
static int prepare_user(const void *ptr, size_t len, int flags)
{
    if (!is_user(ptr, len))
        return -1;
    size_t address = (size_t)ptr;
    size_t limit = address + len;
    while (address < limit) {
        size_t next = MIN(limit, ALIGN_DW(address, PAGE_SIZE) + PAGE_SIZE);
        if ((mmu_read_flags(address) & flags) != flags
                && (!can_sleep() || check_user((void *)address, next - address, flags) != 0)) {
            errno = EFAULT;
            return -1;
        }
        address = next;
    }
    return 0;
}

int copy_from_user(void *buf, const void *ptr, size_t len)
{
    if (len == 0)
        return 0;
    return prepare_user(ptr, len, VM_RD) != 0 ? -1 : cpu_copy_user(buf, ptr, len);
}
EXPORT_SYMBOL(copy_from_user, 0);

int copy_to_user(void *ptr, const void *buf, size_t len)
{
    if (len == 0)
        return 0;
    return prepare_user(ptr, len, VM_WR) != 0 ? -1 : cpu_copy_user(ptr, buf, len);
}
EXPORT_SYMBOL(copy_to_user, 0);

/* Copy a string. Returns its length, or `max` if its end isn't there: `buf` isn't
 * terminated in this case. */
long strncpy_from_user(char *buf, const char *str, size_t max)
{
    size_t done = 0;
    while (done < max) {
        // What comes after the string might not be mapped
        size_t len = MIN(max - done, PAGE_SIZE - (size_t)&str[done] % PAGE_SIZE);
        if (copy_from_user(&buf[done], &str[done], len) != 0)
            return -1;
        size_t found = strnlen(&buf[done], len);
        done += found;
        if (found < len)
            break;
    }
    return done;
}
EXPORT_SYMBOL(strncpy_from_user, 0);

/* Copy a string on the heap, it must be ended before `max` characters. */
char *strdup_from_user(const char *str, size_t max)
{
    char *buf = kalloc(max);
    long len = strncpy_from_user(buf, str, max);
    if (len >= 0 && (size_t)len < max)
        return buf;
    int err = len < 0 ? errno : EINVAL;
    kfree(buf);
    errno = err;
    return NULL;
}
EXPORT_SYMBOL(strdup_from_user, 0);
