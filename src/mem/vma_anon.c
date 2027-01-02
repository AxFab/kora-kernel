#include <kernel/stdc.h>
#include <kora/bbtree.h>
#include <kora/splock.h>
#include <kernel/memory.h>
#include <kernel/dlib.h>
#include <bits/atomic.h>
#include <kernel/errno.h>
#include <assert.h>


size_t vma_fetch_blank(vmsp_t *vmsp, vma_t *vma, xoff_t offset, bool blocking)
{
    size_t page;
    if (vma->flags & VM_FAST_ALLOC) {
        page = page_new();
    } else if (!blocking) {
        return 0; // The lock is released below: vma_resolve_missing() has to check again
    } else {
        splock_unlock(&vmsp->lock);
        page = page_alloc();
        if (page != 0) {
            void *ptr = kmap(PAGE_SIZE, NULL, page, VMA_PHYS | VM_RW);
#ifdef KORA_KRN
            memset(ptr, 0, PAGE_SIZE);
#endif
            kunmap(ptr, PAGE_SIZE);
        }
        splock_lock(&vmsp->lock);
    }
    return page;
}

void vma_release_blank(vmsp_t *vmsp, vma_t *vma, xoff_t offset, size_t page)
{
    page_release(page);
}

void vma_resolve_blank(vmsp_t *vmsp, vma_t *vma, size_t vaddr, size_t page)
{
    vmsp->p_size++;
    int t = mmu_resolve(vaddr, page, vma->flags & VM_RW);
    vmsp->t_size += t;
}

void vma_unmap_blank(vmsp_t *vmsp, vma_t *vma, size_t address)
{
    size_t pg = mmu_drop(address);
    if (pg == 0)
        return;
    if (!page_is_shared(vmsp->share, pg)) {
        vmsp->p_size--;
        page_release(pg);
    } else {
        vmsp->s_size--;
        if (page_unshare(vmsp->share, pg))
            page_release(pg);
    }
}

/* Can we write on this page, which doesn't belong to a file ? If the others have
 * left it since the memory space was copied, it's ours again. */
bool vma_own_page(vmsp_t *vmsp, size_t page)
{
    assert(splock_locked(&vmsp->lock));
    if (!page_is_shared(vmsp->share, page))
        return true;
    if (!page_claim(vmsp->share, page))
        return false;
    vmsp->s_size--;
    vmsp->p_size++;
    return true;
}

int vma_protect_anon(vmsp_t *vmsp, vma_t *vma, int flags)
{
    size_t length = vma->length;
    size_t address = vma->node.value;
    vma->flags = (vma->flags & ~VM_RWX) | (flags & VM_RWX);
    while (length) {
        size_t pg = mmu_read(address);
        if (pg != 0)
            mmu_protect(address, flags & (vma_own_page(vmsp, pg) ? VM_RWX : VM_RX));
        length -= PAGE_SIZE;
        address += PAGE_SIZE;
    }
    return 0;
}

void vma_split_anon(vma_t *va1, vma_t *va2)
{
    va2->flags = va1->flags;
}

char *vma_print_anon(vma_t *vma, char *buf, size_t len)
{
    strncpy(buf, "-", len);
    return buf;
}

vma_ops_t vma_ops_anon = {
    .fetch = vma_fetch_blank,
    .release = vma_release_blank,
    .resolve = vma_resolve_blank,
    .unmap = vma_unmap_blank,
    .protect = vma_protect_anon,
    .split = vma_split_anon,
    .print = vma_print_anon,
};

// -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=


char *vma_print_stack(vma_t *vma, char *buf, size_t len)
{
    snprintf(buf, len, "[stack.#%d]", 0);// vma->tsk->pid);
    return buf;
}

char *vma_print_heap(vma_t *vma, char *buf, size_t len)
{
    strncpy(buf, "[heap]", len);
    return buf;
}

vma_ops_t vma_ops_stack = {
    .fetch = vma_fetch_blank,
    .release = vma_release_blank,
    .resolve = vma_resolve_blank,
    .unmap = vma_unmap_blank,
    .print = vma_print_stack,

};

vma_ops_t vma_ops_heap = {
    .fetch = vma_fetch_blank,
    .release = vma_release_blank,
    .resolve = vma_resolve_blank,
    .unmap = vma_unmap_blank,
    .print = vma_print_heap,
};

// -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=

/* Shared anonymous memory. The pages belong to an object that all the mappings
 * use, so they see the same content even for a page which is used for the first
 * time after the copy of the memory space. Those are released with the last
 * mapping: until then, what is unmapped by one can still be used by another. */
struct shmem
{
    atomic_int usage;
    splock_t lock;  // Protects the pages, the heap can't be used with it
    bbtree_t pages;
};

typedef struct shmem_page
{
    bbnode_t node;
    size_t phys;
} shmem_page_t;

shmem_t *shmem_create(void)
{
    shmem_t *shm = kalloc(sizeof(shmem_t));
    splock_init(&shm->lock);
    bbtree_init(&shm->pages);
    shm->usage = 1;
    return shm;
}

shmem_t *shmem_open(shmem_t *shm)
{
    atomic_inc(&shm->usage);
    return shm;
}

void shmem_close(shmem_t *shm)
{
    if (atomic_xadd(&shm->usage, -1) != 1)
        return;
    shmem_page_t *page = bbtree_first(&shm->pages, shmem_page_t, node);
    while (page != NULL) {
        bbtree_remove(&shm->pages, page->node.value);
        page_release(page->phys);
        kfree(page);
        page = bbtree_first(&shm->pages, shmem_page_t, node);
    }
    kfree(shm);
}

static size_t shmem_find(shmem_t *shm, size_t index)
{
    splock_lock(&shm->lock);
    shmem_page_t *page = bbtree_search_eq(&shm->pages, index, shmem_page_t, node);
    splock_unlock(&shm->lock);
    return page != NULL ? page->phys : 0;
}

size_t vma_fetch_shared(vmsp_t *vmsp, vma_t *vma, xoff_t offset, bool blocking)
{
    shmem_t *shm = vma->shm;
    size_t index = (size_t)(offset / PAGE_SIZE);
    if (!blocking)
        return shmem_find(shm, index);

    // The flag VM_FAST_ALLOC is never used, so that the page is filled with zeros
    size_t phys = vma_fetch_blank(vmsp, vma, offset, true);
    if (phys == 0)
        return 0;
    splock_unlock(&vmsp->lock);
    shmem_page_t *fresh = kalloc(sizeof(shmem_page_t));
    fresh->node.value = index;
    fresh->phys = phys;
    splock_lock(&shm->lock);
    shmem_page_t *page = bbtree_search_eq(&shm->pages, index, shmem_page_t, node);
    if (page == NULL)
        bbtree_insert(&shm->pages, &fresh->node);
    else
        phys = page->phys; // Another task did it before
    splock_unlock(&shm->lock);
    if (page != NULL) {
        page_release(fresh->phys);
        kfree(fresh);
    }
    splock_lock(&vmsp->lock);
    return phys;
}

void vma_release_shared(vmsp_t *vmsp, vma_t *vma, xoff_t offset, size_t page)
{
    // Nothing to do, the page belongs to the object
}

void vma_resolve_shared(vmsp_t *vmsp, vma_t *vma, size_t vaddr, size_t page)
{
    vmsp->s_size++;
    int t = mmu_resolve(vaddr, page, vma->flags & VM_RWX);
    vmsp->t_size += t;
}

void vma_unmap_shared(vmsp_t *vmsp, vma_t *vma, size_t address)
{
    if (mmu_drop(address) != 0)
        vmsp->s_size--;
}

void vma_split_shared(vma_t *va1, vma_t *va2)
{
    va2->flags = va1->flags;
    va2->shm = shmem_open(va1->shm);
    va2->offset = va1->offset + va1->length;
}

void vma_clone_shared(vmsp_t *vmsp1, vmsp_t *vmsp2, vma_t *va1, vma_t *va2)
{
    va1->shm = shmem_open(va2->shm);
    va1->offset = va2->offset;
}

void vma_close_shared(vma_t *vma)
{
    shmem_close(vma->shm);
}

char *vma_print_shared(vma_t *vma, char *buf, size_t len)
{
    snprintf(buf, len, "[shared] @%ld", (long)(vma->offset / PAGE_SIZE));
    return buf;
}

int vma_protect_file(vmsp_t *vmsp, vma_t *vma, int flags);

vma_ops_t vma_ops_shared = {
    .fetch = vma_fetch_shared,
    .release = vma_release_shared,
    .resolve = vma_resolve_shared,
    .unmap = vma_unmap_shared,
    .protect = vma_protect_file,
    .split = vma_split_shared,
    .clone = vma_clone_shared,
    .close = vma_close_shared,
    .print = vma_print_shared,
};
