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
#include <kernel/core.h>
#include <kernel/memory.h>
#include <bits/atomic.h>

#define MMU_KRN(vaddr)  (size_t*)(0xFFBFF000 | (((vaddr) >> 20) & ~3))
#define MMU_DIR(vaddr)  (size_t*)(0xFFFFF000 | (((vaddr) >> 20) & ~3))
#define MMU_TBL(vaddr)  (size_t*)(0xFFC00000 | (((vaddr) >> 10) & ~3))

#define MMU_KRN_DIR_PG  ((size_t*)0x2000)
#define MMU_KRN_TBL_PG  ((size_t*)0x3000)

#define MMU_BOUND_ULOWER  0x00400000
#define MMU_BOUND_UUPPER  0xC0000000
#define MMU_BOUND_KLOWER  0xC0000000
#define MMU_BOUND_KUPPER  0xFF000000

void mboot_memory();


/* Page entry flags:
 *  bit0: Is present
 *  bit1: R/W - Allow write operations
 *  bit2: U/S - Accesible into user mode
 *  bit3: PWT - Page write throught
 *  bit4: PCD - Uncachable page
 *  bit5: A - Have been accessed
 *  bit6: D - Have been written (PT only)
 *  bit7: PAT (PT only) or Big page (PD only)
 *  bit8: G - Global page (if CR4.PGE = 1)
 */

#define PG_PRESENT 0x001
#define PG_WRITABLE 0x002
#define PG_USERMODE 0x004
#define PG_PWT 0x008
#define PG_PCD 0x010
#define PG_ACCESSED 0x020
#define PG_DIRTY 0x040
#define PG_BIGPAGE 0x080
#define PG_GLOBAL 0x100

void setup_allocator(void *ptr, size_t len);
void x86_set_cr3(size_t cr3);
void smp_uspace(vmsp_t *vmsp);
void smp_shootdown(bool kernel);

// -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=

void mmu_setup(sys_info_t *sysinfo)
{
    // Setup first heap arena [3Mib - 4Mib]
    setup_allocator((void *)(3 * _Mib_), 1 * _Mib_);
    memory_initialize(); // TODO -- Refactor memory code
}

void mmu_enable()
{
    __mmu.kspace->lower_bound = MMU_BOUND_KLOWER;
    __mmu.kspace->upper_bound = MMU_BOUND_KUPPER;
    __mmu.kspace->directory = (size_t)0x2000;
    __mmu.kspace->t_size = 2; // Directory + Table 0
    __mmu.kspace->p_size = 1024; // First-4Mb (cf. x86_paging)
    // Record physical available memory, the heap might have to grow for it
    mboot_memory();
}

void mmu_leave()
{
}

// -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=

/* Without any memory space, there is only the one of the kernel */
void mmu_context(vmsp_t *vmsp)
{
    x86_set_cr3(mmu_switch(vmsp));
}

/* The same, but the caller has to load this directory */
size_t mmu_switch(vmsp_t *vmsp)
{
    smp_uspace(vmsp);
    return vmsp != NULL ? vmsp->directory : __mmu.kspace->directory;
}

/* The entry of a page has been changed, forget the previous one */
static void mmu_invalidate(size_t vaddr)
{
    invalidate_page(vaddr);
    smp_shootdown(vaddr >= MMU_BOUND_KLOWER);
}

/* Find the entry of a page, or NULL without any table for it. Each directory
 * takes its copy of the kernel tables only when it's needed. */
static size_t *mmu_entry(size_t vaddr)
{
    size_t *dir = MMU_DIR(vaddr);
    if (*dir == 0 && vaddr >= MMU_BOUND_KLOWER && vaddr < MMU_BOUND_KUPPER)
        *dir = *MMU_KRN(vaddr);
    return (*dir & PG_PRESENT) ? MMU_TBL(vaddr) : NULL;
}

void mmu_create_uspace(vmsp_t *vmsp)
{
    unsigned i;
    page_t dir_pg = page_new();
    page_t *dir = (page_t *)kmap(PAGE_SIZE, NULL, dir_pg, VMA_PHYS | VM_RW);
    memset(dir, 0,  PAGE_SIZE);
    dir[1023] = dir_pg | (PG_PRESENT | PG_WRITABLE);
    dir[1022] = (page_t)MMU_KRN_DIR_PG | (PG_PRESENT | PG_WRITABLE | PG_GLOBAL);
    dir[0] = (page_t)MMU_KRN_TBL_PG | (PG_PRESENT | PG_WRITABLE | PG_GLOBAL);
    // Copy kernel heap table pages
    for (i = MMU_BOUND_KLOWER >> 22; i < MMU_BOUND_KUPPER >> 22; ++i)
        dir[i] = ((page_t *)0xFFBFF000)[i];
    kunmap(dir, PAGE_SIZE);

    vmsp->t_size++; // TODO g_size
    vmsp->lower_bound = MMU_BOUND_ULOWER;
    vmsp->upper_bound = MMU_BOUND_UUPPER;
    vmsp->directory = dir_pg;
}

void mmu_destroy_uspace(vmsp_t *vmsp)
{
    unsigned i;
    page_t dir_pg = vmsp->directory;
    page_t *dir = (page_t *)kmap(PAGE_SIZE, NULL, dir_pg, VMA_PHYS | VM_RW);

    for (i = MMU_BOUND_ULOWER >> 22; i < MMU_BOUND_UUPPER >> 22; ++i) {
        if (dir[i]) {
            vmsp->t_size--;
            page_release(dir[i] & ~(PAGE_SIZE - 1));
        }
    }
    kunmap(dir, PAGE_SIZE);
    vmsp->t_size--;
    page_release(dir_pg);
}


// -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=

static int mmu_flags(size_t vaddr, int flags)
{
    int pgf = PG_PRESENT;
    if (flags & VM_WR)
        pgf |= PG_WRITABLE;
    if (vaddr < MMU_BOUND_KLOWER)
        pgf |= (flags & VM_RWX) ? PG_USERMODE : 0; // Without any access, keep the page
    else
        pgf |= PG_GLOBAL;
    if (flags & VM_UNCACHABLE)
        pgf |= PG_PCD;
    return pgf;
}

size_t mmu_protect(size_t vaddr, int flags)
{
    size_t *tbl = mmu_entry(vaddr);
    if (tbl == NULL || (*tbl & PG_PRESENT) == 0)
        return 0;
    // Another processor might write on the page right now, which changes the entry
    atomic_int *entry = (atomic_int *)tbl;
    int prev = *entry, last;
    size_t pg = prev & ~(PAGE_SIZE - 1);
    while ((last = atomic_cmpxchg(entry, prev, pg | mmu_flags(vaddr, flags) | (prev & (PG_ACCESSED | PG_DIRTY)))) != prev)
        prev = last;
    mmu_invalidate(vaddr);
    return pg;
}


/* Get physical address for virtual provided one */
size_t mmu_read(size_t vaddr)
{
    size_t *tbl = mmu_entry(vaddr);
    if (tbl == NULL || (*tbl & PG_PRESENT) == 0)
        return 0;
    return *tbl & ~(PAGE_SIZE - 1);
}

/* Release a virtual page, returns physical one in case release is required */
size_t mmu_drop(size_t vaddr)
{
    // size_t cr3 = x86_get_cr3();
    // kprintf(-1, " - %08x\n", vaddr);
    size_t *tbl = mmu_entry(vaddr);
    if (tbl == NULL || (*tbl & PG_PRESENT) == 0)
        return 0;
    size_t pg = *tbl & ~(PAGE_SIZE - 1);
    // if (vaddr < 0x500000)
    //     kprintf(-1, "[MMU] Drop page at %p using %p {%p.%p}\n", vaddr, pg, cr3, tbl);
    *tbl = 0;
    mmu_invalidate(vaddr);
    return pg;
}


size_t mmu_set(size_t directory, size_t vaddr, size_t phys, int flags)
{
    return 0;
}

/* Resolve a single missing virtual page */
size_t mmu_resolve(size_t vaddr, size_t phys, int flags)
{
    int pages = 0;
    // size_t cr3 = x86_get_cr3();
    size_t *dir = MMU_DIR(vaddr);
    size_t *tbl = MMU_TBL(vaddr);
    if (*dir == 0) {
        if (vaddr >= MMU_BOUND_KLOWER) {
            size_t *krn = MMU_KRN(vaddr);
            if (*krn == 0) {
                pages++;
                *krn = page_new() | (PG_PRESENT | PG_WRITABLE | PG_GLOBAL);
                *dir = *krn;
                memset((void *)ALIGN_DW((size_t)tbl, PAGE_SIZE), 0, PAGE_SIZE);
            }
            *dir = *krn;
        } else {
            pages++;
            size_t pgd = page_new();
            *dir = pgd | (PG_PRESENT | PG_WRITABLE | PG_USERMODE);
            // if (vaddr < 0x500000)
            //     kprintf(-1, "[MMU] Missing table %p using %p {%p.%p}\n", vaddr, pgd, cr3, dir);
            memset((void *)ALIGN_DW((size_t)tbl, PAGE_SIZE), 0, PAGE_SIZE);
        }
    }

    if (*tbl == 0) {
        if (phys == 0) {
            pages++;
            phys = page_new();
        }
        // if (vaddr < 0x500000)
        //     kprintf(-1, "[MMU] Resolve at %p using %p {%p.%p}\n", vaddr, phys, cr3, tbl);
        *tbl = phys | mmu_flags(vaddr, flags);
    } else
        assert(vaddr >= MMU_BOUND_KLOWER);
    return pages; //(*tbl) & ~(PAGE_SIZE - 1);
}

/* Check if a page has been written since it's mapped */
bool mmu_dirty(size_t vaddr)
{
    size_t *tbl = mmu_entry(vaddr);
    return tbl != NULL && (*tbl & PG_PRESENT) && (*tbl & PG_DIRTY);
}

/* Get the access rights of a page */
int mmu_read_flags(size_t vaddr)
{
    size_t *tbl = mmu_entry(vaddr);
    if (tbl == NULL || (*tbl & PG_PRESENT) == 0)
        return 0;
    if (vaddr < MMU_BOUND_KLOWER && (*tbl & PG_USERMODE) == 0)
        return 0;
    return (*tbl & PG_WRITABLE) ? VM_RWX : VM_RX;
}


// -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=

void x86_paging()
{
    // size_t *pd0 = (void *)0x2000;
    // pd0[0] = (size_t)0 | (PG_PRESENT | PG_WRITABLE | PG_BIGPAGE | PG_GLOBAL);
    // pd0[1023] = (size_t)pd0 | (PG_PRESENT | PG_WRITABLE | PG_GLOBAL);

    int i;
    size_t *pd0 = MMU_KRN_DIR_PG;
    size_t *pt0 = MMU_KRN_TBL_PG;
    for (i = 0; i < 1024; ++i) {
        pt0[i] = (i << 12) | (PG_PRESENT | PG_WRITABLE | PG_GLOBAL);
        pd0[i] = 0;
    }
    pt0[0] = 0; // A null pointer must be a fault
    pd0[0] = (size_t)pt0 | (PG_PRESENT | PG_WRITABLE | PG_GLOBAL);
    pd0[1022] = (size_t)pd0 | (PG_PRESENT | PG_WRITABLE | PG_GLOBAL);
    pd0[1023] = (size_t)pd0 | (PG_PRESENT | PG_WRITABLE); // Each directory has its own
}
