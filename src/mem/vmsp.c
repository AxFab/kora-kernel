#include <kernel/stdc.h>
#include <kora/bbtree.h>
#include <kora/splock.h>
#include <kernel/memory.h>
#include <kernel/dlib.h>
#include <bits/atomic.h>
#include <kernel/errno.h>
#include <assert.h>


int vma_resolve(vmsp_t *vmsp, vma_t *vma, size_t vaddr, bool missing, bool write);
void vma_unmap(vmsp_t *vmsp, vma_t *vma);

// -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=

extern vma_ops_t vma_ops_anon;
extern vma_ops_t vma_ops_stack;
extern vma_ops_t vma_ops_heap;
extern vma_ops_t vma_ops_pipe;
extern vma_ops_t vma_ops_phys;
extern vma_ops_t vma_ops_filecpy;
extern vma_ops_t vma_ops_file;
extern vma_ops_t vma_ops_dlib;

int vma_resolve(vmsp_t *vmsp, vma_t *vma, size_t vaddr, bool missing, bool write);

/* Some operations have to release the lock of the memory space, because those
 * might sleep. Once done, check the VMA still covers an address. */
static bool vma_is_valid(vma_t *vma, size_t vaddr)
{
    return (vma->flags & VM_UNMAPED) == 0 && vaddr >= vma->node.value
           && vaddr - vma->node.value < vma->length;
}

/* Stop using a VMA, the last user frees it */
static void vma_release(vmsp_t *vmsp, vma_t *vma)
{
    assert(splock_locked(&vmsp->lock));
    if (atomic_xadd(&vma->usage, -1) != 1)
        return;
    splock_unlock(&vmsp->lock);
    if (vma->ops->close)
        vma->ops->close(vma);
    kfree(vma);
    splock_lock(&vmsp->lock);
}

/* The lock of a memory space must not be held while using the heap: growing it,
 * or touching one of its pages for the first time, requires to lock the kernel
 * memory space. So the VMAs an operation might need are allocated before. */
#define VMA_SPARES  3
typedef struct vma_spares {
    vma_t *vma[VMA_SPARES];
} vma_spares_t;

static void vma_spares_fill(vma_spares_t *spares, int count)
{
    for (int i = 0; i < VMA_SPARES; ++i)
        spares->vma[i] = i < count ? kalloc(sizeof(vma_t)) : NULL;
}

static vma_t *vma_spares_take(vma_spares_t *spares)
{
    for (int i = 0; i < VMA_SPARES; ++i) {
        vma_t *vma = spares->vma[i];
        spares->vma[i] = NULL;
        if (vma != NULL)
            return vma;
    }
    assert(false);
    return NULL;
}

static void vma_spares_free(vma_spares_t *spares)
{
    for (int i = 0; i < VMA_SPARES; ++i) {
        if (spares->vma[i] != NULL)
            kfree(spares->vma[i]);
    }
}

static void vma_create(vmsp_t *vmsp, vma_t *vma, size_t address, size_t length, void *ptr, xoff_t offset, int flags)
{
    assert(splock_locked(&vmsp->lock));
    vma->node.value = address;
    vma->length = length;
    vma->usage = 1;
    int type = flags & VMA_TYPE;
    int mask = ((flags & VM_EX) ? VM_RX : VM_RW);
    int opts = vmsp == __mmu.kspace ? VM_FAST_ALLOC : VMA_CLEAN;

    switch (type) {
    case VMA_ANON:
        vma->flags = opts | (flags & mask) | VMA_COW;
        vma->ops = &vma_ops_anon;
        break;
    //case VMA_SHDANON:
    //    vma_open_anon(vmsp, vma, ptr, offset, flags);
    //    vma->flags |= VM_SHARED; // TODO
    //    break;
    case VMA_STACK:
        vma->flags = opts | VM_RW;
        vma->tsk = ptr;
        vma->ops = &vma_ops_stack;
        break;
    case VMA_HEAP:
        vma->flags = opts | VM_RW;
        vma->ops = &vma_ops_heap;
        break;
    case VMA_PIPE:
        assert(vmsp == __mmu.kspace);
        // TODO -- assert(ptr != NULL);
        vma->flags = VM_FAST_ALLOC | VM_RW;
        vma->ino = ptr;
        vma->ops = &vma_ops_pipe;
        break;
    case VMA_PHYS:
        assert(vmsp == __mmu.kspace);
        flags |= VM_RESOLVE;
        vma->flags = (flags & (VM_RW | VM_UNCACHABLE));
        vma->offset = offset;
        vma->ops = &vma_ops_phys;
        break;
    case VMA_FILECPY:
        assert(ptr != NULL);
        vma->flags = (flags & VM_RWX) | VMA_COW | VMA_BACKEDUP;
        vma->ino = vfs_open_inode(ptr);
        vma->offset = offset;
        vma->ops = &vma_ops_filecpy;
        break;
    case VMA_FILE:
        assert(ptr != NULL);
        vma->flags = (flags & (VM_RWX | VMA_RDONLY)) | VMA_BACKEDUP;
        vma->ino = vfs_open_inode(ptr);
        vma->offset = offset;
        vma->ops = &vma_ops_file;
        break;
    case VMA_DLIB:
        assert(ptr != NULL);
        vma->flags = VMA_COW | VMA_BACKEDUP; // No access until vmsp_protect()
        vma->lib = ptr;
        vma->offset = offset;
        vma->ops = &vma_ops_dlib;
        break;
    default:
        assert(false);
        break;
    }

    bbtree_insert(&vmsp->tree, &vma->node);
    vmsp->v_size += length / PAGE_SIZE;
    // kprintf(KL_VMA, "On %s%p, add vma %s\n", VMS_NAME(vmsp), vmsp, vma->ops->print(vma, tmp, 32));

    if (flags & VM_RESOLVE) {
        atomic_inc(&vma->usage);
        while (length > 0 && vma_is_valid(vma, address)) {
            int ret = vma_resolve(vmsp, vma, address, true, false);
            if (ret != 0) {
                // TODO -- Cancel and unmap !?
                break;
            }
            address += PAGE_SIZE;
            length -= PAGE_SIZE;
        }
        vma_release(vmsp, vma);
    }
}


/* Get the page of an address, and map it */
static int vma_resolve_missing(vmsp_t *vmsp, vma_t *vma, size_t vaddr)
{
    xoff_t offset = vma->offset + (xoff_t)(vaddr - vma->node.value);
    size_t page = vma->ops->fetch(vmsp, vma, offset, false);
    if (page == 0) {
        page = vma->ops->fetch(vmsp, vma, offset, true);
        if (page == 0) {
            kprintf(KL_PF, PF_ERR"Mapping can't retrieve the page at '%p'%s\n", (void *)vaddr, errno == ENOMEM ? ", there is no more memory" : "");
            return -1;
        }

        // Another thread might have removed the mapping, or resolved the page.
        // Forget this page, if it's still missing there will be another fault.
        if (!vma_is_valid(vma, vaddr) || mmu_read(vaddr) != 0) {
            splock_unlock(&vmsp->lock);
            vma->ops->release(vmsp, vma, offset, page);
            splock_lock(&vmsp->lock);
            return 0;
        }
    }

    vma->ops->resolve(vmsp, vma, vaddr, page);
    return 0;
}

/* Give its own copy of a page, before the first write on it */
static int vma_resolve_copy(vmsp_t *vmsp, vma_t *vma, size_t vaddr)
{
    xoff_t offset = vma->offset + (xoff_t)(vaddr - vma->node.value);
    size_t old = mmu_read(vaddr);
    if (old == 0)
        return 0;

    splock_unlock(&vmsp->lock);
    size_t page = vmsp == __mmu.kspace ? page_new() : page_alloc();
    if (page == 0) {
        splock_lock(&vmsp->lock);
        return -1;
    }
    void *ptr = kmap(PAGE_SIZE, NULL, page, VMA_PHYS | VM_RW);
    int status = VPG_SHARED;
    if (vma->flags & VMA_BACKEDUP)
        status = vma->ops->shared(vmsp, vma, vaddr, old);
    splock_lock(&vmsp->lock);

    // Nothing to do if another thread changed something meanwhile
    bool copied = false;
    if (vma_is_valid(vma, vaddr) && (vma->flags & VM_WR) && mmu_read(vaddr) == old) {
        if (status != VPG_BACKEDUP)
            status = page_shared(vmsp->share, old, 0) ? VPG_PRIVATE : VPG_SHARED;
        if (status == VPG_PRIVATE)
            mmu_protect(vaddr, vma->flags & VM_RWX);
        else {
#ifdef KORA_KRN
            memcpy(ptr, (void *)vaddr, PAGE_SIZE);
#endif
            vmsp->s_size--;
            vmsp->p_size++;
            mmu_drop(vaddr);
            mmu_resolve(vaddr, page, vma->flags & VM_RWX);
            copied = true;
        }
    }
    splock_unlock(&vmsp->lock);

    // Release the previous page, or the new one if it's useless
    kunmap(ptr, PAGE_SIZE);
    if (!copied)
        page_release(page);
    else if (status == VPG_BACKEDUP)
        vma->ops->release(vmsp, vma, offset, old);
    else if (page_shared(vmsp->share, old, -1))
        page_release(old);
    splock_lock(&vmsp->lock);
    return 0;
}

/* Handle a page fault. The lock of the memory space might be released for a
 * while, the VMA must not be used after that. */
int vma_resolve(vmsp_t *vmsp, vma_t *vma, size_t vaddr, bool missing, bool write)
{
    // We should check vmsp is locked, but irq_semaphore == 1 !
    int ret = 0;
    atomic_inc(&vma->usage);
    if (missing && mmu_read(vaddr) == 0)
        ret = vma_resolve_missing(vmsp, vma, vaddr);

    if (ret == 0 && (!missing || (vma->flags & VMA_BACKEDUP)) && write && (vma->flags & VMA_COW))
        ret = vma_resolve_copy(vmsp, vma, vaddr);

    vma_release(vmsp, vma);
    return ret;
}

/* Remove a VMA. Releasing a page might sleep, and the lock is then released:
 * until the end the VMA keeps its addresses, but can't be used anymore. */
void vma_unmap(vmsp_t *vmsp, vma_t *vma)
{
    // char tmp[32];
    assert(splock_locked(&vmsp->lock));
    if (vma->flags & VM_UNMAPED)
        return;

    // kprintf(KL_VMA, "On %s%p, close vma %s\n", VMS_NAME(vmsp), vmsp, vma->ops->print(vma, tmp, 32));
    vma->flags |= VM_UNMAPED;
    size_t length = vma->length;
    size_t address = vma->node.value;
    while (length > 0) {
        vma->ops->unmap(vmsp, vma, address);
        length -= PAGE_SIZE;
        address += PAGE_SIZE;
    }

    bbtree_remove(&vmsp->tree, vma->node.value);
    vmsp->v_size -= vma->length / PAGE_SIZE;
    vma_release(vmsp, vma);
}

vma_t *vma_clone(vmsp_t *vmsp1, vmsp_t *vmsp2, vma_t *vma)
{
    // char tmp[32];
    vma_t *cpy = kalloc(sizeof(vma_t));
    cpy->node.value = vma->node.value;
    cpy->length = vma->length;
    cpy->usage = 1;
    cpy->flags = vma->flags;
    cpy->ops = vma->ops;
    if (vma->ops->clone)
        vma->ops->clone(vmsp1, vmsp2, cpy, vma);

    if (vma->flags & VMA_COW) {
        size_t length = vma->length;
        size_t address = vma->node.value;
        while (length > 0) {
            size_t page = mmu_read(address);
            if (page != 0) {
                int status = 0;
                if (vma->flags & VMA_BACKEDUP)
                    status = vma->ops->shared(vmsp1, vma, address, page);
                else {
                    status = page_shared(vmsp1->share, page, 0) ? VPG_PRIVATE : VPG_SHARED;
                }

                if (status == VPG_PRIVATE) {
                    mmu_set(vmsp1->directory, address, page, vma->flags & VM_RX);
                    vmsp1->s_size++;
                    mmu_protect(address, vma->flags & VM_RX);
                    vmsp2->s_size++;
                    vmsp2->p_size--;
                    page_shared(vmsp1->share, page, 2);
                } else if (status == VPG_SHARED) {
                    mmu_set(vmsp1->directory, address, page, vma->flags & VM_RX);
                    vmsp1->s_size++;
                    page_shared(vmsp1->share, page, 1);
                }
                // Else nothing to do, need to fetch anyway...
            }
            length -= PAGE_SIZE;
            address += PAGE_SIZE;
        }
    }

    bbtree_insert(&vmsp1->tree, &cpy->node);
    vmsp1->v_size += vma->length / PAGE_SIZE;
    // kprintf(KL_VMA, "On %s%p, clone vma %s from\n", VMS_NAME(vmsp1), vmsp1, cpy->ops->print(cpy, tmp, 32));
    return vma;
}

// -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=

static size_t vmsp_find_slot(vmsp_t *vmsp, size_t length)
{
    assert(splock_locked(&vmsp->lock));
    if (length > vmsp->upper_bound - vmsp->lower_bound)
        return 0;
    vma_t *vma = bbtree_first(&vmsp->tree, vma_t, node);
    if (vma == NULL || vmsp->lower_bound + length <= vma->node.value)
        return vmsp->lower_bound;

    for (;;) {
        if (vma->node.value + vma->length + length > vmsp->upper_bound) {
            errno = ENOMEM;
            return 0;
        }

        vma_t *next = bbtree_next(&vma->node, vma_t, node);
        if (next == NULL || vma->node.value + vma->length + length <= next->node.value) {
            return vma->node.value + vma->length;
        }
        vma = next;
    }
}

/* Check a range is on the memory space, without any overflow */
static bool vmsp_is_inside(vmsp_t *vmsp, size_t address, size_t length)
{
    return address >= vmsp->lower_bound && address < vmsp->upper_bound
           && length <= vmsp->upper_bound - address;
}

static size_t vmsp_slot_address(vmsp_t *vmsp, size_t address, size_t length)
{
    if (!vmsp_is_inside(vmsp, address, length))
        return 0;
    vma_t *vma = bbtree_search_le(&vmsp->tree, address, vma_t, node);
    if (vma == NULL) {
        vma = bbtree_first(&vmsp->tree, vma_t, node);
        if (vma != NULL && address + length > vma->node.value)
        	return 0;
    } else {
        if (vma->node.value + vma->length > address)
        	return 0;
        vma = bbtree_next(&vma->node, vma_t, node);
        if (vma != NULL && address + length > vma->node.value)
        	return 0;
    }
    return address;
}

vma_t *vmsp_find_area(vmsp_t *vmsp, size_t address)
{
    assert(splock_locked(&vmsp->lock));
    if (address < vmsp->lower_bound || address >= vmsp->upper_bound)
        return NULL;
    vma_t *vma = bbtree_search_le(&vmsp->tree, address, vma_t, node);
    if (vma == NULL || !vma_is_valid(vma, address))
        return NULL;
    return vma;
}

/* Is this address the same memory for all the processes which map it ? */
bool vmsp_is_shared(vmsp_t *vmsp, size_t address)
{
    splock_lock(&vmsp->lock);
    vma_t *vma = vmsp_find_area(vmsp, address);
    bool shared = vma != NULL && vma->ops == &vma_ops_file;
    splock_unlock(&vmsp->lock);
    return shared;
}

/* Cut a VMA in two parts, returns the second one which starts at `address` */
static vma_t *vma_split(vmsp_t *vmsp, vma_t *vma, size_t address, vma_spares_t *spares)
{
    assert(splock_locked(&vmsp->lock));
    assert(address > vma->node.value && vma_is_valid(vma, address));
    size_t length = address - vma->node.value;
    vma_t *sec = vma_spares_take(spares);
    sec->usage = 1;
    sec->node.value = address;
    sec->length = vma->length - length;
    sec->ops = vma->ops;
    vma->length = length;
    vma->ops->split(vma, sec);
    bbtree_insert(&vmsp->tree, &sec->node);
    return sec;
}

/* Some kinds of VMA (heap, stack, pipe...) can't be cut. Check it's possible to
 * do it at an address, or that there is nothing to cut. */
static bool vmsp_can_split(vmsp_t *vmsp, size_t address)
{
    vma_t *vma = vmsp_find_area(vmsp, address);
    return vma == NULL || vma->node.value == address || vma->ops->split != NULL;
}

/* Remove everything between two addresses, there might be nothing */
static int vmsp_unmap_range(vmsp_t *vmsp, size_t base, size_t length, vma_spares_t *spares)
{
    assert(splock_locked(&vmsp->lock));
    size_t limit = base + length;
    if (!vmsp_can_split(vmsp, base) || !vmsp_can_split(vmsp, limit)) {
        errno = EINVAL;
        return -1;
    }

    while (base < limit) {
        // The lock is released by vma_unmap(), so search again each time
        vma_t *vma = bbtree_search_le(&vmsp->tree, base, vma_t, node);
        if (vma == NULL)
            vma = bbtree_first(&vmsp->tree, vma_t, node);
        while (vma != NULL && (vma->flags & VM_UNMAPED || vma->node.value + vma->length <= base))
            vma = bbtree_next(&vma->node, vma_t, node);
        if (vma == NULL || vma->node.value >= limit)
            break;

        if (vma->node.value < base)
            vma = vma_split(vmsp, vma, base, spares);
        base = vma->node.value + vma->length;
        if (base > limit)
            vma_split(vmsp, vma, limit, spares);
        // TODO -- Can we merge front, can we merge back if last one close it
        vma_unmap(vmsp, vma);
    }
    return 0;
}

size_t vmsp_map(vmsp_t *vmsp, size_t address, size_t length, void *ptr, xoff_t offset, int flags)
{
    // Check parameters
    if (length == 0 || (length & (PAGE_SIZE - 1)) != 0 || (offset & (PAGE_SIZE - 1)) != 0) {
        errno = EINVAL;
        return 0;
    } else if (length > vmsp->max_size) {
        errno = E2BIG;
        return 0;
    }

    if (flags & VMA_FIXED) {
        if ((address & (PAGE_SIZE - 1)) != 0) {
            errno = EINVAL;
            return 0;
        } else if (!vmsp_is_inside(vmsp, address, length)) {
            errno = ENOMEM;
            return 0;
        }
    } else
        address = ALIGN_DW(address, PAGE_SIZE); // That's only an advice

    // Look for a slot
    vma_spares_t spares;
    vma_spares_fill(&spares, flags & VMA_REPLACE ? 3 : 1);
    splock_lock(&vmsp->lock);
    if (flags & VMA_REPLACE && vmsp_unmap_range(vmsp, address, length, &spares) != 0) {
        int err = errno;
        splock_unlock(&vmsp->lock);
        vma_spares_free(&spares);
        errno = err;
        return 0;
    }

    // If we have an address, check availability
    size_t base = 0;
    if (address != 0) {
        base = vmsp_slot_address(vmsp, address, length);
        if (base == 0 && flags & VMA_FIXED) {
            splock_unlock(&vmsp->lock);
            vma_spares_free(&spares);
            errno = ERANGE;
            return 0;
        }
    }

    // If we don't have address yet, look for a new spot
    if (base == 0)
        base = vmsp_find_slot(vmsp, length);

    if (base == 0) {
        splock_unlock(&vmsp->lock);
        vma_spares_free(&spares);
        errno = ENOMEM;
        return 0;
    }

    // Create the VMA
    vma_create(vmsp, vma_spares_take(&spares), base, length, ptr, offset, flags);
    splock_unlock(&vmsp->lock);
    vma_spares_free(&spares);
    errno = 0;
    return base;
}

/* Remove all the pages of a range, holes are allowed */
int vmsp_unmap(vmsp_t *vmsp, size_t base, size_t length)
{
    if (length == 0 || !IS_ALIGNED(base, PAGE_SIZE) || !vmsp_is_inside(vmsp, base, length)) {
        errno = EINVAL;
        return -1;
    }

    vma_spares_t spares;
    vma_spares_fill(&spares, 2);
    splock_lock(&vmsp->lock);
    int ret = vmsp_unmap_range(vmsp, base, ALIGN_UP(length, PAGE_SIZE), &spares);
    int err = errno;
    splock_unlock(&vmsp->lock);
    vma_spares_free(&spares);
    errno = err;
    return ret;
}

/* Change the access rights of all the pages of a range */
int vmsp_protect(vmsp_t *vmsp, size_t base, size_t length, int flags)
{
    vma_t *vma;
    if (!IS_ALIGNED(base, PAGE_SIZE)) {
        errno = EINVAL;
        return -1;
    } else if (length == 0)
        return 0;
    else if (!vmsp_is_inside(vmsp, base, length)) {
        errno = ENOMEM;
        return -1;
    }

    // Check all of it first, to change nothing in case of error
    size_t limit = base + ALIGN_UP(length, PAGE_SIZE);
    size_t address = base;
    vma_spares_t spares;
    vma_spares_fill(&spares, 2);
    splock_lock(&vmsp->lock);
    while (address < limit) {
        vma = vmsp_find_area(vmsp, address);
        int err = 0;
        if (vma == NULL)
            err = ENOMEM;
        else if (vma->ops->protect == NULL)
            err = EINVAL;
        else if (flags & VM_WR && vma->flags & VMA_RDONLY)
            err = EACCES;
        if (err != 0) {
            splock_unlock(&vmsp->lock);
            vma_spares_free(&spares);
            errno = err;
            return -1;
        }
        address = vma->node.value + vma->length;
    }

    while (base < limit) {
        vma = vmsp_find_area(vmsp, base);
        if (vma->node.value < base)
            vma = vma_split(vmsp, vma, base, &spares);
        base = vma->node.value + vma->length;
        if (base > limit)
            vma_split(vmsp, vma, limit, &spares);
        // TODO -- Can we merge front, can we merge back
        vma->ops->protect(vmsp, vma, flags);
    }

    splock_unlock(&vmsp->lock);
    vma_spares_free(&spares);
    return 0;
}

// -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=

static vmsp_t *vmsp_build()
{
    vmsp_t *vmsp = kalloc(sizeof(vmsp_t));
    bbtree_init(&vmsp->tree);
    bbtree_init(&vmsp->futexes);
    splock_init(&vmsp->lock);
    vmsp->usage = 1;
    vmsp->holders = 1;
    vmsp->max_size = VMSP_MAX_SIZE; // TODO -- configurable
    mmu_create_uspace(vmsp);
    return vmsp;
}

vmsp_t *vmsp_create()
{
    vmsp_t *vmsp = vmsp_build();
    vmsp->share = kalloc(sizeof(page_sharing_t));
    vmsp->share->usage = 1;
    hmp_init(&vmsp->share->map, 16);
    return vmsp;
}

vmsp_t *vmsp_open(vmsp_t *vmsp)
{
    assert(vmsp != __mmu.kspace);
    atomic_inc(&vmsp->usage);
    atomic_inc(&vmsp->holders);
    return vmsp;
}

vmsp_t *vmsp_clone(vmsp_t *vmsp)
{
    assert(vmsp != __mmu.kspace);
    splock_lock(&vmsp->lock);
    vmsp_t *copy = vmsp_build();
    assert(vmsp->lower_bound == copy->lower_bound);
    assert(vmsp->upper_bound == copy->upper_bound);

    copy->share = vmsp->share;
    atomic_inc(&copy->share->usage);
    vma_t *vma = bbtree_first(&vmsp->tree, vma_t, node);
    while (vma != NULL) {
    	vma_clone(copy, vmsp, vma);
        vma = bbtree_next(&vma->node, vma_t, node);
    }
    splock_unlock(&vmsp->lock);
    return copy;
}

/* Release all VMAs */
void vmsp_sweep(vmsp_t *vmsp)
{
	splock_lock(&vmsp->lock);
	vma_t *vma = bbtree_first(&vmsp->tree, vma_t, node);
	while (vma != NULL) {
        vma_unmap(vmsp, vma);
		vma = bbtree_first(&vmsp->tree, vma_t, node);
	}
	splock_unlock(&vmsp->lock);
}

/* First step to close a memory space: the last user releases the content. This
 * must be done from this memory space, as only the current one can be changed. */
void vmsp_leave(vmsp_t *vmsp)
{
    assert(vmsp != __mmu.kspace);
    if (atomic_xadd(&vmsp->usage, -1) == 1)
        vmsp_sweep(vmsp);
}

/* Second step, once the processor uses another directory: free the structures.
 * Another task might be there between the two steps, so this has its own counter. */
void vmsp_free(vmsp_t *vmsp)
{
    if (atomic_xadd(&vmsp->holders, -1) != 1)
        return;
    if (atomic_xadd(&vmsp->share->usage, -1) == 1) {
        assert(vmsp->share->map.count == 0);
        hmp_destroy(&vmsp->share->map);
        kfree(vmsp->share);
    }
    mmu_destroy_uspace(vmsp);
    if (vmsp->proc)
        dlib_destroy(vmsp->proc);
    kfree(vmsp);
}

void vmsp_close(vmsp_t *vmsp)
{
    vmsp_leave(vmsp);
    vmsp_free(vmsp);
}

// -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=

int vmsp_fault(const char *message, size_t address)
{
    kprintf(KL_PF, message, (void *)address);
    errno = EFAULT;
    return -1;
}

bool vmsp_mapped(vmsp_t *vmsp, size_t address)
{
    splock_lock(&vmsp->lock);
    bool mapped = vmsp_find_area(vmsp, address) != NULL;
    splock_unlock(&vmsp->lock);
    return mapped;
}

int vmsp_resolve(vmsp_t *vmsp, size_t address, bool missing, bool write)
{
    if (vmsp == NULL)
        return vmsp_fault(PF_ERR"Address is outside of addressable space '%p'\n", address);

    splock_lock(&vmsp->lock);
    vma_t *vma = vmsp_find_area(vmsp, address);
    if (vma == NULL) {
        splock_unlock(&vmsp->lock);
        return vmsp_fault(PF_ERR"No mapping at this address '%p'\n", address);
    }

    if (write && !(vma->flags & VM_WR)) {
        splock_unlock(&vmsp->lock);
        return vmsp_fault(PF_ERR"Can't write on read-only memory at '%p'\n", address);
    }

    if ((vma->flags & VM_RWX) == 0) {
        splock_unlock(&vmsp->lock);
        return vmsp_fault(PF_ERR"No access to the memory at '%p'\n", address);
    }

    errno = 0;
    size_t vaddr = ALIGN_DW(address, PAGE_SIZE);
    int ret = vma_resolve(vmsp, vma, vaddr, missing, write);
    splock_unlock(&vmsp->lock);
    return ret;
}

char *vma_print(vma_t *vma, char *buf, int len)
{
    static char *rights[] = { "---", "--x", "-w-", "-wx", "r--", "r-x", "rw-", "rwx" };
    char sh = vma->flags & VMA_COW ? (vma->flags & VM_SHARED ? 'W' : 'w')
        : (vma->flags & VM_SHARED ? 'S' : 'p');
    // TODO -- Issue with xoff_t on print !
    int i = snprintf(buf, len, "%p-%p %s%c %012"XOFF_FX" {%04x} <%s>  ",
        (void *)vma->node.value, (void *)(vma->node.value + vma->length),
        rights[vma->flags & 7], sh, vma->offset, vma->flags, sztoa(vma->length));
    vma->ops->print(vma, &buf[i], len - i);
    return buf;
}

void vma_debug(vma_t *vma)
{
    char rgs[4];
    int sz = vma->length / PAGE_SIZE;
    size_t address = vma->node.value;
    rgs[3] = '\0';
    for (int i = 0; i < sz; ++i) {
        if ((i % 8) == 0)
            kprintf(-1, "\n  ");
        size_t pg = mmu_read(address + i * PAGE_SIZE);
        int flg = mmu_read_flags(address + i * PAGE_SIZE);
        rgs[0] = (flg & VM_RD ? 'r' : '-');
        rgs[1] = (flg & VM_WR ? 'w' : '-');
        rgs[2] = (flg & VM_EX ? 'x' : '-');
        if (pg == 0)
            kprintf(-1, "  .........");
        else
            kprintf(-1, "  %05x.%s", pg >> 12, rgs);
    }
    kprintf(-1, "\n");
}

void vmsp_display(vmsp_t *vmsp)
{
    if (vmsp == NULL)
        return;
    char *buf = kalloc(512);
    splock_lock(&vmsp->lock);
    kprintf(KL_DBG, "------------------------------------------------\n");
    kprintf(KL_DBG,
        "%p-%p virtual: %d KB   private: %d KB   shared: %d KB   table: %d KB\n",
        vmsp->lower_bound, vmsp->upper_bound,
        vmsp->v_size * KB, vmsp->p_size * KB, vmsp->s_size * KB, vmsp->t_size * KB);
    kprintf(KL_DBG, "------------------------------------------------\n");
    vma_t *vma = bbtree_first(&vmsp->tree, vma_t, node);
    while (vma) {
    vma_print(vma, buf, 512);
    if (vma->length <= 128 * _Kib_) {
        kprintf(KL_DBG, "%s", buf);
        vma_debug(vma);
    } else {
        kprintf(KL_DBG, "%s\n", buf);
    }
    vma = bbtree_next(&vma->node, vma_t, node);
    }
    splock_unlock(&vmsp->lock);
    kfree(buf);
}
