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
#include <kernel/vfs.h>
#include <kernel/core.h>
#include <kernel/errno.h>
#include <assert.h>

typedef struct block_file block_file_t;
typedef struct block_page block_page_t;

/* Page cache of a file */
struct block_file {
    bbtree_t tree;
};

struct block_page {
    bool ready;
    bool dirty;
    bool idle; // Nobody uses the page, it's on the LRU list
    bbnode_t node;
    block_file_t *file;
    int rcu;
    size_t phys;
    mtx_t mtx;
    llnode_t nlru;
};

/* Protects the pages of all the files: their trees, `rcu` and `idle`. The heap
 * can't be used with this lock, as it might have to map some memory. */
static splock_t block_lock = INIT_SPLOCK;
/* The pages without any user, they are kept until the memory is required */
static llhead_t block_lru = INIT_LLHEAD;

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

/* Forget a page nobody uses, it must be removed from the lists before */
static void block_free(block_page_t *page)
{
    if (page->phys != 0)
        page_release(page->phys);
    mtx_destroy(&page->mtx);
    kfree(page);
}

/* Forget the pages which are not used since the longest time. Returns how many. */
int block_scavenge(int max)
{
    int count = 0;
    while (count < max) {
        splock_lock(&block_lock);
        block_page_t *page = ll_dequeue(&block_lru, block_page_t, nlru);
        if (page != NULL)
            bbtree_remove(&page->file->tree, page->node.value);
        splock_unlock(&block_lock);
        if (page == NULL)
            break;
        block_free(page);
        ++count;
    }
    return count;
}

static int block_fill(inode_t *ino, block_page_t *page)
{
    char tmp[20];
    assert(can_sleep());

    mtx_lock(&page->mtx);
    if (page->ready) {
        mtx_unlock(&page->mtx);
        return 0;
    }

    if (vfs_is_removed(ino)) {
        mtx_unlock(&page->mtx);
        errno = ENODEV;
        return -1;
    }

    size_t phys = page_alloc();
    if (phys == 0) {
        mtx_unlock(&page->mtx);
        errno = ENOMEM;
        return -1;
    }

    // A device might not end on a page boundary, never read after the last sector
    xoff_t off = (xoff_t)page->node.value * PAGE_SIZE;
    size_t len = PAGE_SIZE;
    if (ino->type == FL_BLK && ino->length - off < PAGE_SIZE)
        len = (size_t)(ino->length - off);
    void *ptr = kmap(PAGE_SIZE, NULL, phys, VM_RW | VMA_PHYS);
    if (len < PAGE_SIZE)
        memset((char *)ptr + len, 0, PAGE_SIZE - len);
    kprintf(KL_BIO, "Alloc page %p for inode %s, read at %llx\n", phys, vfs_inokey(ino, tmp), off);
    int ret = ino->ops->read(ino, ptr, len, off, 0);
    kunmap(ptr, PAGE_SIZE); // This doesn't release the physical page
    if (ret != 0) {
        page_release(phys);
        kprintf(-1, "\033[35mError while reading page: %s, pg:%d\033[0m\n", vfs_inokey(ino, tmp), page->node.value);
        mtx_unlock(&page->mtx);
        errno = EIO;
        return -1;
    }

    page->phys = phys;
    page->ready = true;
    mtx_unlock(&page->mtx);
    return 0;
}

/* Write a modified page, the mutex of the page must be locked */
static int block_writeback(inode_t *ino, block_page_t *page)
{
    // The file might have been truncated since the page is mapped
    xoff_t off = (xoff_t)page->node.value * PAGE_SIZE;
    if (off >= ino->length) {
        page->dirty = false;
        return 0;
    }

    char tmp[20];
    if (vfs_is_removed(ino)) {
        kprintf(KL_ERR, "The device %s is removed, its page %d is lost\n", vfs_inokey(ino, tmp), page->node.value);
        page->dirty = false;
        errno = ENODEV;
        return -1;
    }

    size_t len = (size_t)MIN((xoff_t)PAGE_SIZE, ino->length - off);
    void *ptr = kmap(PAGE_SIZE, NULL, (xoff_t)page->phys, VM_RW | VMA_PHYS);
    kprintf(KL_BIO, "Write back page %p for inode %s at %llx\n", page->phys, vfs_inokey(ino, tmp), off);
    int ret = ino->ops->write(ino, ptr, len, off, 0);
    kunmap(ptr, PAGE_SIZE);
    if (ret != 0) {
        kprintf(-1, "\033[35mError while syncing page: %s, pg:%d\033[0m\n", vfs_inokey(ino, tmp), page->node.value);
        return -1;
    }

    page->dirty = false;
    return 0;
}

/* Take a page already known, with the lock held */
static block_page_t *block_use(block_file_t *file, size_t lba)
{
    block_page_t *page = bbtree_search_eq(&file->tree, lba, block_page_t, node);
    if (page == NULL)
        return NULL;
    page->rcu++;
    if (page->idle)
        ll_remove(&block_lru, &page->nlru);
    page->idle = false;
    return page;
}

static block_page_t *block_get(inode_t *ino, xoff_t off, bool create)
{
    assert(IS_ALIGNED(off, PAGE_SIZE));
    block_file_t *file = ino->fl_data;
    size_t lba = (size_t)(off / PAGE_SIZE);
    splock_lock(&block_lock);
    block_page_t *page = block_use(file, lba);
    splock_unlock(&block_lock);
    if (page != NULL || !create)
        return page;

    block_page_t *fresh = kalloc(sizeof(block_page_t));
    mtx_init(&fresh->mtx, mtx_plain);
    fresh->file = file;
    fresh->rcu = 1;
    fresh->node.value = lba;

    splock_lock(&block_lock);
    page = block_use(file, lba); // Another task might have done it
    if (page == NULL)
        bbtree_insert(&file->tree, &fresh->node);
    splock_unlock(&block_lock);
    if (page == NULL)
        return fresh;
    block_free(fresh);
    return page;
}

/* Release a page, the last user writes it if it's modified.
 * Returns an error if this write failed, the page is then kept as modified. */
static int block_rel(inode_t *ino, block_page_t *page)
{
    int ret = 0;
    for (;;) {
        splock_lock(&block_lock);
        assert(page->rcu > 0);
        if (page->rcu > 1 || !page->dirty || ret != 0) {
            if (--page->rcu == 0 && !page->dirty) {
                ll_enqueue(&block_lru, &page->nlru);
                page->idle = true;
            }
            splock_unlock(&block_lock);
            return ret;
        }
        splock_unlock(&block_lock);

        // We still use the page, so nobody can remove it during the write
        assert(can_sleep());
        mtx_lock(&page->mtx);
        if (page->dirty)
            ret = block_writeback(ino, page);
        mtx_unlock(&page->mtx);
    }
}


size_t block_fetch(inode_t *ino, xoff_t off, bool blocking)
{
    char tmp[20];
    // Check parameters
    if (off < 0 || off / PAGE_SIZE >= (xoff_t)__SSIZE_MAX) {
        kprintf(-1, "\033[35mSettings %lld / %lld / ...\033[0m\n", (xoff_t)PAGE_SIZE, (xoff_t)__SSIZE_MAX);
        kprintf(-1, "\033[35mError while reading page: %s, pg:%d. bad offset\033[0m\n", vfs_inokey(ino, tmp), off / PAGE_SIZE);
        return 0;
    }

    // There is nothing to read after the end of the file
    if (blocking && off >= ino->length)
        return 0;

    block_page_t *page = block_get(ino, off, blocking);
    if (page == NULL)
        return 0;

    // Someone else might be still reading it, but the caller holds a lock
    int ret = page->ready ? 0 : -1;
    if (ret != 0 && !blocking) {
        block_rel(ino, page);
        return 0;
    }

    // An error might be only temporary, but not the lack of memory
    errno = 0;
    for (int i = 0; ret != 0 && errno != ENOMEM && errno != ENODEV && i < 3; ++i)
        ret = block_fill(ino, page);

    if (ret != 0) {
        int err = errno;
        block_rel(ino, page);
        errno = err;
        return 0; // Unable to get the page
    }

    return page->phys;
}

int block_release(inode_t *ino, xoff_t off, size_t pg, bool dirty)
{
    char tmp[20];
    // Check parameters
    if (off < 0 || off / PAGE_SIZE >= (xoff_t)__SSIZE_MAX) {
        kprintf(-1, "\033[35mError while syncing page: %s, pg:%d. bad offset\033[0m\n", vfs_inokey(ino, tmp), off / PAGE_SIZE);
        return -1;
    }

    block_page_t *page = block_get(ino, off, false);
    assert(page != NULL);
    if (dirty) {
        mtx_lock(&page->mtx);
        page->dirty = true;
        mtx_unlock(&page->mtx);
    }
    block_rel(ino, page);
    return block_rel(ino, page);
}

/* The file has been shortened, forget the data after its new end.
 * Otherwise those would come back if the file grows again. */
void block_shorten(inode_t *ino, xoff_t length)
{
    block_file_t *file = ino->fl_data;
    size_t lba = (size_t)(length / PAGE_SIZE);
    size_t start = (size_t)(length % PAGE_SIZE);
    for (;;) {
        splock_lock(&block_lock);
        block_page_t *page = bbtree_search_ge(&file->tree, lba, block_page_t, node);
        if (page != NULL) {
            lba = page->node.value;
            block_use(file, lba);
        }
        splock_unlock(&block_lock);
        if (page == NULL)
            break;

        if (lba != (size_t)(length / PAGE_SIZE))
            start = 0;
        mtx_lock(&page->mtx);
        if (page->ready) {
            char *ptr = kmap(PAGE_SIZE, NULL, page->phys, VM_RW | VMA_PHYS);
            memset(ptr + start, 0, PAGE_SIZE - start);
            kunmap(ptr, PAGE_SIZE);
        }
        mtx_unlock(&page->mtx);
        block_rel(ino, page);
        lba++;
    }
}

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

int block_read(inode_t *ino, char *buf, size_t len, xoff_t off, int flags)
{
    // TODO -- Should we do only one big mapping !!?
    assert(can_sleep());
    if (off > ino->length) {
        errno = EINVAL;
        return -1;
    }

    char *map = NULL;
    int bytes = 0;
    while (len > 0) {
        xoff_t po = ALIGN_DW(off, PAGE_SIZE);
        xoff_t mo = off - po;
        size_t cap = (size_t)MIN3((xoff_t)len, PAGE_SIZE - mo, ino->length - off);
        if (cap == 0)
            break;
        size_t page = block_fetch(ino, po, true);
        if (page == 0) // The errno is already set
            return bytes > 0 ? bytes : -1;
        map = kmap(PAGE_SIZE, NULL, page, VM_RD | VMA_PHYS);
        int ret = io_copy_out(buf, &map[mo], cap, flags);
        int err = errno;
        kunmap(map, PAGE_SIZE);
        block_release(ino, po, page, false);
        if (ret != 0) {
            errno = err;
            return bytes > 0 ? bytes : -1;
        }
        len -= cap;
        off += cap;
        buf += cap;
        bytes += cap;
    }

    return bytes;
}

int block_write(inode_t *ino, const char *buf, size_t len, xoff_t off, int flags)
{
    assert(can_sleep());
    if (ino->length < off + (xoff_t)len) {
        int ret = vfs_truncate(ino, off + (xoff_t)len) != 0;
        if (ret != 0)
            return -1;
    }

    char *map = NULL;
    int bytes = 0;
    while (len > 0) {
        xoff_t po = ALIGN_DW(off, PAGE_SIZE);
        xoff_t mo = off - po;
        size_t cap = (size_t)MIN3((xoff_t)len, PAGE_SIZE - mo, ino->length - off);
        if (cap == 0)
            break;
        size_t page = block_fetch(ino, po, true);
        if (page == 0) // The errno is already set
            return bytes > 0 ? bytes : -1;
        map = kmap(PAGE_SIZE, NULL, page, VM_RW | VMA_PHYS);
        // In case of error, some bytes might be there already
        int ret = io_copy_in(&map[mo], buf, cap, flags);
        int fault = errno;
        kunmap(map, PAGE_SIZE);
        // TODO -- Can we mark only part of the page as dirty !?
        if (block_release(ino, po, page, true) != 0) {
            errno = EIO;
            return -1;
        }
        if (ret != 0) {
            errno = fault;
            return bytes > 0 ? bytes : -1;
        }
        len -= cap;
        off += cap;
        buf += cap;
        bytes += cap;
    }

    assert(len == 0);
    return bytes;
}

void block_destroy(inode_t *ino)
{
    char tmp[16];
    block_file_t *file = ino->fl_data;
    for (;;) {
        splock_lock(&block_lock);
        block_page_t *page = bbtree_first(&file->tree, block_page_t, node);
        if (page != NULL) {
            bbtree_remove(&file->tree, page->node.value);
            if (page->idle)
                ll_remove(&block_lru, &page->nlru);
        }
        splock_unlock(&block_lock);
        if (page == NULL)
            break;

        if (page->dirty)
            kprintf(-1, "Error: dirty page haven't been sync %s\n", vfs_inokey(ino, tmp));
        if (page->rcu != 0)
            kprintf(-1, "Error: page is still mapped\n", vfs_inokey(ino, tmp));
        block_free(page);
    }

    kfree(file);
}


/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

fl_ops_t block_ops = {
    .read = block_read,
    .write = block_write,
    .destroy = block_destroy,
    .user = true,
};

block_file_t *block_create()
{
    block_file_t *file = kalloc(sizeof(block_file_t));
    bbtree_init(&file->tree);
    return file;
}
