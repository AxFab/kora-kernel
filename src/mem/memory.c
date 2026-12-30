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
#include <kernel/vfs.h>
#include <kora/mcrs.h>
#include <assert.h>
#include <kernel/errno.h>
#include <string.h>
#include <kernel/dlib.h>
#include <kernel/tasks.h>


vmsp_t kernel_space;
struct kMmu __mmu;

void memory_initialize()
{
    __mmu.max_vma_size = _Gib_;
    __mmu.upper_physical_page = 0;
    __mmu.pages_amount = 0;
    __mmu.free_pages = 0;
    __mmu.page_size = PAGE_SIZE;

    /* Init Kernel memory space structure */
    memset(&kernel_space, 0, sizeof(kernel_space));
    bbtree_init(&kernel_space.tree);
    splock_init(&kernel_space.lock);
    kernel_space.max_size = VMSP_MAX_SIZE;
    __mmu.kspace = &kernel_space;

    /* Enable MMU */
    mmu_enable();

    char tmp[20];
    kprintf(KL_MSG, "Memory available %s\n", sztoa_r(__mmu.pages_amount * PAGE_SIZE, tmp));
}

void memory_sweep()
{
    vmsp_sweep(__mmu.kspace);
    mmu_leave();
    page_teardown();

}

/* Memory of the current application, or NULL */
vmsp_t *memory_uspace(void)
{
#ifdef KORA_KRN
    // Each processor has its own
    return __current != NULL ? __current->vmsp : NULL;
#else
    return __mmu.uspace;
#endif
}

vmsp_t *memory_space_at(size_t address)
{
    if (address >= __mmu.kspace->lower_bound && address < __mmu.kspace->upper_bound)
        return __mmu.kspace;
    vmsp_t *uspace = memory_uspace();
    if (uspace == NULL)
        return NULL;
    if (address >= uspace->lower_bound && address < uspace->upper_bound)
        return uspace;
    return NULL;
}

void memory_info()
{
    kprintf(KL_DBG, "MemTotal:      %9s (%dK)\n", sztoa(__mmu.upper_physical_page * PAGE_SIZE), __mmu.upper_physical_page * 4);
    kprintf(KL_DBG, "MemFree:       %9s (%dK)\n", sztoa(__mmu.free_pages * PAGE_SIZE), __mmu.free_pages * 4);
    kprintf(KL_DBG, "MemAvailable:  %9s (%dK)\n", sztoa(__mmu.pages_amount * PAGE_SIZE), __mmu.pages_amount * 4);
    kprintf(KL_DBG, "MemDetected:   %9s (%dK)\n", sztoa(__mmu.upper_physical_page * PAGE_SIZE), __mmu.upper_physical_page * 4);
    kprintf(KL_DBG, "MemUsed:       %9s (%dK)\n", sztoa((__mmu.pages_amount - __mmu.free_pages) * PAGE_SIZE), (__mmu.pages_amount - __mmu.free_pages) * 4);
}

#ifdef KORA_KRN
void power_poll(void);

/* Names of files we remember for the next time they are opened */
#define FNODES_MAX 1024

/* Reduce the caches before to miss some memory. The pages of the files can be
 * released at any time (see page_require), but not the names and the inodes: a
 * driver might be called, so we can't have any lock. */
_Noreturn void memory_deamon()
{
    for (;;) {
        sleep_timer(500 * 1000);
        power_poll();
        if (page_require(__mmu.pages_amount / 16) != 0)
            vfs_scavenge(64);
        int names = __vfs_share->fnode_llru.count_;
        if (names > FNODES_MAX)
            vfs_scavenge(names - FNODES_MAX * 3 / 4);
    }
}
#endif
