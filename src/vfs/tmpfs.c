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
#include <kernel/memory.h>
#include <kernel/errno.h>
#include <assert.h>

/*
  The tmpfs keeps files in memory, until they are removed or unmounted. It gives a
  writable directory when the system is on a CD-ROM, and it's also the place of the
  shared memory (`shm_open`).

  Each entry of a directory owns a reference on its inode, so the tree lives as long
  as its root. The pages belong to the inode: they are never on the page cache, which
  could forget them.
 */

#define TMP_DEFAULT_PAGES 4096 /* 16 Mb */

typedef struct tmp_volume tmp_volume_t;
typedef struct tmp_file tmp_file_t;
typedef struct tmp_entry tmp_entry_t;
typedef struct tmp_page tmp_page_t;

struct tmp_volume {
    mtx_t lock; // Protects all the directories
    unsigned next_no; // Of the inodes, and of the entries
    atomic_int files; // The last one frees the volume
    atomic_int pages;
    int max_pages;
};

struct tmp_file {
    tmp_volume_t *volume;
    llhead_t entries; // Directory only
    bool removed; // Nothing can be added on this directory anymore
    char *link; // Symbolic link only
    splock_t lock; // Protects the pages, the heap can't be used with it
    bbtree_t pages;
};

struct tmp_entry {
    llnode_t node;
    unsigned order; // Always increases on the list, see tmp_readdir()
    inode_t *ino;
    char name[256];
};

struct tmp_page {
    bbnode_t node;
    size_t phys;
    int refs; // Those which are mapped or being copied can't be released
};

static const ino_ops_t tmp_dir_ops;
static const ino_ops_t tmp_reg_ops;
static const ino_ops_t tmp_lnk_ops;
static const fl_ops_t tmp_file_ops;

void block_destroy(inode_t *ino);

static inode_t *tmp_inode(tmp_volume_t *volume, device_t *dev, ftype_t type, int mode)
{
    const ino_ops_t *ops = type == FL_DIR ? &tmp_dir_ops : type == FL_LNK ? &tmp_lnk_ops : &tmp_reg_ops;
    tmp_file_t *file = kalloc(sizeof(tmp_file_t));
    file->volume = volume;
    bbtree_init(&file->pages);
    atomic_inc(&volume->files);

    inode_t *ino = vfs_inode(++volume->next_no, type, dev, ops);
    ino->drv_data = file;
    ino->mode = mode;
    ino->links = type == FL_DIR ? 2 : 1;
    ino->btime = ino->ctime = ino->mtime = ino->atime = xtime_read(XTIME_CLOCK);
    if (type == FL_REG)
        ino->fops = &tmp_file_ops;
    return ino;
}

static void tmp_changed(inode_t *ino)
{
    ino->ctime = ino->mtime = xtime_read(XTIME_CLOCK);
}

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

/* Take a page, a new one is filled with zeros. Without `create` it never waits. */
static tmp_page_t *tmp_use_page(inode_t *ino, size_t lba, bool create)
{
    tmp_file_t *file = ino->drv_data;
    tmp_volume_t *volume = file->volume;
    splock_lock(&file->lock);
    tmp_page_t *page = bbtree_search_eq(&file->pages, lba, tmp_page_t, node);
    if (page != NULL)
        page->refs++;
    splock_unlock(&file->lock);
    if (page != NULL || !create)
        return page;

    if (atomic_xadd(&volume->pages, 1) >= volume->max_pages) {
        atomic_dec(&volume->pages);
        errno = ENOSPC;
        return NULL;
    }
    size_t phys = page_alloc();
    if (phys == 0) {
        atomic_dec(&volume->pages);
        errno = ENOMEM;
        return NULL;
    }
    void *ptr = kmap(PAGE_SIZE, NULL, phys, VM_RW | VMA_PHYS);
    memset(ptr, 0, PAGE_SIZE);
    kunmap(ptr, PAGE_SIZE);

    tmp_page_t *fresh = kalloc(sizeof(tmp_page_t));
    fresh->node.value = lba;
    fresh->phys = phys;
    fresh->refs = 1;
    splock_lock(&file->lock);
    page = bbtree_search_eq(&file->pages, lba, tmp_page_t, node);
    if (page != NULL)
        page->refs++; // Another task did it before
    else
        bbtree_insert(&file->pages, &fresh->node);
    splock_unlock(&file->lock);
    if (page == NULL)
        return fresh;
    atomic_dec(&volume->pages);
    page_release(phys);
    kfree(fresh);
    return page;
}

static void tmp_free_page(tmp_file_t *file, tmp_page_t *page)
{
    atomic_dec(&file->volume->pages);
    page_release(page->phys);
    kfree(page);
}

static void tmp_leave_page(inode_t *ino, size_t lba)
{
    tmp_file_t *file = ino->drv_data;
    splock_lock(&file->lock);
    tmp_page_t *page = bbtree_search_eq(&file->pages, lba, tmp_page_t, node);
    assert(page != NULL && page->refs > 0);
    // The file might have been truncated since
    bool forget = --page->refs == 0 && (xoff_t)lba * PAGE_SIZE >= ino->length;
    if (forget)
        bbtree_remove(&file->pages, lba);
    splock_unlock(&file->lock);
    if (forget)
        tmp_free_page(file, page);
}

static page_t tmp_fetch(inode_t *ino, xoff_t off, bool blocking)
{
    if (off < 0 || (blocking && off >= ino->length))
        return 0;
    tmp_page_t *page = tmp_use_page(ino, (size_t)(off / PAGE_SIZE), blocking);
    return page != NULL ? page->phys : 0;
}

static int tmp_release(inode_t *ino, xoff_t off, page_t pg, bool dirty)
{
    tmp_leave_page(ino, (size_t)(off / PAGE_SIZE));
    return 0;
}

static int tmp_read(inode_t *ino, char *buf, size_t len, xoff_t off, int flags)
{
    static const char zeros[512];
    int bytes = 0;
    if (off > ino->length) {
        errno = EINVAL;
        return -1;
    }
    while (len > 0 && off < ino->length) {
        size_t lba = (size_t)(off / PAGE_SIZE);
        size_t start = (size_t)(off % PAGE_SIZE);
        size_t cap = (size_t)MIN3((xoff_t)len, (xoff_t)(PAGE_SIZE - start), ino->length - off);
        tmp_page_t *page = tmp_use_page(ino, lba, false);
        int ret;
        if (page == NULL) { // Nothing has been written there
            cap = MIN(cap, sizeof(zeros));
            ret = io_copy_out(buf, zeros, cap, flags);
        } else {
            char *map = kmap(PAGE_SIZE, NULL, page->phys, VM_RD | VMA_PHYS);
            ret = io_copy_out(buf, &map[start], cap, flags);
            int err = errno;
            kunmap(map, PAGE_SIZE);
            tmp_leave_page(ino, lba);
            errno = err;
        }
        if (ret != 0)
            return bytes > 0 ? bytes : -1;
        len -= cap;
        off += cap;
        buf += cap;
        bytes += cap;
    }
    return bytes;
}

static int tmp_write(inode_t *ino, const char *buf, size_t len, xoff_t off, int flags)
{
    int bytes = 0;
    if (ino->length < off + (xoff_t)len && vfs_truncate(ino, off + (xoff_t)len) != 0)
        return -1;
    while (len > 0) {
        size_t lba = (size_t)(off / PAGE_SIZE);
        size_t start = (size_t)(off % PAGE_SIZE);
        size_t cap = MIN(len, PAGE_SIZE - start);
        tmp_page_t *page = tmp_use_page(ino, lba, true);
        if (page == NULL)
            return bytes > 0 ? bytes : -1;
        char *map = kmap(PAGE_SIZE, NULL, page->phys, VM_RW | VMA_PHYS);
        int ret = io_copy_in(&map[start], buf, cap, flags);
        int err = errno;
        kunmap(map, PAGE_SIZE);
        tmp_leave_page(ino, lba);
        errno = err;
        if (ret != 0)
            return bytes > 0 ? bytes : -1;
        len -= cap;
        off += cap;
        buf += cap;
        bytes += cap;
    }
    tmp_changed(ino);
    return bytes;
}

/* A longer file has holes, which don't use any memory */
static int tmp_truncate(inode_t *ino, xoff_t length)
{
    tmp_file_t *file = ino->drv_data;
    xoff_t previous = ino->length;
    size_t last = (size_t)(length / PAGE_SIZE);
    size_t start = (size_t)(length % PAGE_SIZE);
    ino->length = length;
    tmp_changed(ino);
    if (length >= previous)
        return 0;

    for (size_t lba = last; ; ++lba) {
        splock_lock(&file->lock);
        tmp_page_t *page = bbtree_search_ge(&file->pages, lba, tmp_page_t, node);
        bool forget = page != NULL && page->refs == 0 && (page->node.value != last || start == 0);
        if (page != NULL)
            lba = page->node.value;
        if (forget)
            bbtree_remove(&file->pages, lba);
        else if (page != NULL)
            page->refs++;
        splock_unlock(&file->lock);
        if (page == NULL)
            return 0;
        if (forget) {
            tmp_free_page(file, page);
            continue;
        }
        // A program might have it, and the file can grow again
        size_t from = lba == last ? start : 0;
        char *map = kmap(PAGE_SIZE, NULL, page->phys, VM_RW | VMA_PHYS);
        memset(&map[from], 0, PAGE_SIZE - from);
        kunmap(map, PAGE_SIZE);
        tmp_leave_page(ino, lba);
    }
}

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

static tmp_entry_t *tmp_find(inode_t *dir, const char *name)
{
    tmp_file_t *file = dir->drv_data;
    tmp_entry_t *entry;
    for ll_each(&file->entries, entry, tmp_entry_t, node) {
        if (strcmp(entry->name, name) == 0)
            return entry;
    }
    return NULL;
}

/* Put a file on a directory, the lock of the volume must be held */
static void tmp_insert(inode_t *dir, tmp_entry_t *entry, const char *name)
{
    tmp_file_t *file = dir->drv_data;
    strncpy(entry->name, name, sizeof(entry->name) - 1);
    entry->order = ++file->volume->next_no;
    ll_append(&file->entries, &entry->node);
    if (entry->ino->type == FL_DIR)
        dir->links++;
    tmp_changed(dir);
}

static void tmp_remove(inode_t *dir, tmp_entry_t *entry)
{
    tmp_file_t *file = dir->drv_data;
    ll_remove(&file->entries, &entry->node);
    if (entry->ino->type == FL_DIR)
        dir->links--;
    tmp_changed(dir);
}

/* The entry is removed already. It might be the end of the file, so the lock of the
 * volume can't be held. */
static void tmp_free_entry(tmp_entry_t *entry)
{
    entry->ino->ctime = xtime_read(XTIME_CLOCK);
    vfs_close_inode(entry->ino);
    kfree(entry);
}

static inode_t *tmp_lookup(inode_t *dir, const char *name, void *acl)
{
    tmp_volume_t *volume = ((tmp_file_t *)dir->drv_data)->volume;
    mtx_lock(&volume->lock);
    tmp_entry_t *entry = tmp_find(dir, name);
    inode_t *ino = entry != NULL ? vfs_open_inode(entry->ino) : NULL;
    mtx_unlock(&volume->lock);
    errno = ino != NULL ? 0 : ENOENT;
    return ino;
}

static inode_t *tmp_add(inode_t *dir, const char *name, ftype_t type, int mode, char *link)
{
    tmp_volume_t *volume = ((tmp_file_t *)dir->drv_data)->volume;
    tmp_entry_t *entry = kalloc(sizeof(tmp_entry_t));
    inode_t *ino = NULL;
    int err = 0;
    mtx_lock(&volume->lock);
    if (((tmp_file_t *)dir->drv_data)->removed)
        err = ENOENT;
    else if (tmp_find(dir, name) != NULL)
        err = EEXIST;
    else {
        ino = tmp_inode(volume, dir->dev, type, mode);
        ((tmp_file_t *)ino->drv_data)->link = link;
        ino->length = link != NULL ? strlen(link) : 0;
        entry->ino = vfs_open_inode(ino);
        tmp_insert(dir, entry, name);
    }
    mtx_unlock(&volume->lock);
    if (ino == NULL)
        kfree(entry);
    errno = err;
    return ino;
}

static inode_t *tmp_create(inode_t *dir, const char *name, void *acl, int mode)
{
    return tmp_add(dir, name, FL_REG, mode, NULL);
}

static inode_t *tmp_mkdir(inode_t *dir, const char *name, int mode, void *acl)
{
    return tmp_add(dir, name, FL_DIR, mode, NULL);
}

static inode_t *tmp_symlink(inode_t *dir, const char *name, void *acl, const char *link)
{
    if (strlen(link) >= PAGE_SIZE) {
        errno = ENAMETOOLONG;
        return NULL;
    }
    char *copy = kstrdup(link);
    inode_t *ino = tmp_add(dir, name, FL_LNK, 0777, copy);
    if (ino == NULL)
        kfree(copy);
    return ino;
}

static int tmp_readlink(inode_t *ino, char *buf, int len)
{
    const char *link = ((tmp_file_t *)ino->drv_data)->link;
    int lg = strlen(link);
    if (lg >= len) {
        errno = ERANGE;
        return -1;
    }
    memcpy(buf, link, lg + 1);
    errno = 0;
    return lg;
}

static int tmp_link(inode_t *dir, const char *name, inode_t *ino)
{
    tmp_volume_t *volume = ((tmp_file_t *)dir->drv_data)->volume;
    tmp_entry_t *entry = kalloc(sizeof(tmp_entry_t));
    int err = 0;
    mtx_lock(&volume->lock);
    if (((tmp_file_t *)dir->drv_data)->removed || ino->links == 0)
        err = ENOENT;
    else if (tmp_find(dir, name) != NULL)
        err = EEXIST;
    else {
        entry->ino = vfs_open_inode(ino);
        ino->links++;
        tmp_insert(dir, entry, name);
    }
    mtx_unlock(&volume->lock);
    if (err != 0)
        kfree(entry);
    errno = err;
    return err == 0 ? 0 : -1;
}

static bool tmp_is_empty(inode_t *dir)
{
    return ((tmp_file_t *)dir->drv_data)->entries.count_ == 0;
}

/* The file loses this name, the lock of the volume must be held */
static void tmp_forget(inode_t *dir, tmp_entry_t *entry)
{
    inode_t *ino = entry->ino;
    tmp_remove(dir, entry);
    ino->links = ino->type == FL_DIR ? 0 : ino->links - 1;
    if (ino->type == FL_DIR)
        ((tmp_file_t *)ino->drv_data)->removed = true;
}

static int tmp_drop(inode_t *dir, const char *name, bool directory)
{
    tmp_volume_t *volume = ((tmp_file_t *)dir->drv_data)->volume;
    int err = 0;
    mtx_lock(&volume->lock);
    tmp_entry_t *entry = tmp_find(dir, name);
    if (entry == NULL)
        err = ENOENT;
    else if (directory && entry->ino->type != FL_DIR)
        err = ENOTDIR;
    else if (!directory && entry->ino->type == FL_DIR)
        err = EPERM;
    else if (directory && !tmp_is_empty(entry->ino))
        err = ENOTEMPTY;
    else
        tmp_forget(dir, entry);
    mtx_unlock(&volume->lock);
    if (err == 0)
        tmp_free_entry(entry);
    errno = err;
    return err == 0 ? 0 : -1;
}

static int tmp_unlink(inode_t *dir, const char *name)
{
    return tmp_drop(dir, name, false);
}

static int tmp_rmdir(inode_t *dir, const char *name)
{
    return tmp_drop(dir, name, true);
}

static int tmp_rename(inode_t *dir_src, const char *name_src, inode_t *dir_dst, const char *name_dst)
{
    tmp_volume_t *volume = ((tmp_file_t *)dir_src->drv_data)->volume;
    int err = 0;
    mtx_lock(&volume->lock);
    tmp_entry_t *entry = tmp_find(dir_src, name_src);
    tmp_entry_t *prev = tmp_find(dir_dst, name_dst);
    if (entry == NULL || ((tmp_file_t *)dir_dst->drv_data)->removed)
        err = ENOENT;
    else if (prev != NULL && entry->ino->type == FL_DIR && prev->ino->type != FL_DIR)
        err = ENOTDIR;
    else if (prev != NULL && entry->ino->type != FL_DIR && prev->ino->type == FL_DIR)
        err = EISDIR;
    else if (prev != NULL && prev->ino->type == FL_DIR && !tmp_is_empty(prev->ino))
        err = ENOTEMPTY;
    else {
        if (prev != NULL)
            tmp_forget(dir_dst, prev);
        tmp_remove(dir_src, entry);
        tmp_insert(dir_dst, entry, name_dst);
        entry->ino->ctime = xtime_read(XTIME_CLOCK);
    }
    mtx_unlock(&volume->lock);
    if (err == 0 && prev != NULL)
        tmp_free_entry(prev);
    errno = err;
    return err == 0 ? 0 : -1;
}

/* The iterator is the order of the last entry given: files can be added or removed
 * meanwhile, the others are given once. */
static void *tmp_opendir(inode_t *dir)
{
    return kalloc(sizeof(unsigned));
}

static inode_t *tmp_readdir(inode_t *dir, char *name, void *iterator)
{
    tmp_file_t *file = dir->drv_data;
    unsigned *last = iterator;
    inode_t *ino = NULL;
    tmp_entry_t *entry;
    mtx_lock(&file->volume->lock);
    for ll_each(&file->entries, entry, tmp_entry_t, node) {
        if (entry->order <= *last)
            continue;
        *last = entry->order;
        strcpy(name, entry->name);
        ino = vfs_open_inode(entry->ino);
        break;
    }
    mtx_unlock(&file->volume->lock);
    return ino;
}

static void tmp_closedir(inode_t *dir, void *iterator)
{
    kfree(iterator);
}

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

static int tmp_chmod(inode_t *ino, int mode)
{
    ino->mode = mode;
    ino->ctime = xtime_read(XTIME_CLOCK);
    return 0;
}

static int tmp_utimes(inode_t *ino, xtime_t time, int flags)
{
    if (flags & FT_CREATED)
        ino->ctime = time;
    if (flags & FT_MODIFIED)
        ino->mtime = time;
    if (flags & FT_ACCESSED)
        ino->atime = time;
    if (flags & FT_BIRTH)
        ino->btime = time;
    return 0;
}

/* Nobody can reach this file anymore. For a directory, its files lose their entry:
 * that's how all of them are released once the root is unmounted. */
static void tmp_close(inode_t *ino)
{
    tmp_file_t *file = ino->drv_data;
    tmp_volume_t *volume = file->volume;
    tmp_entry_t *entry;
    while ((entry = ll_dequeue(&file->entries, tmp_entry_t, node)) != NULL) {
        vfs_close_inode(entry->ino);
        kfree(entry);
    }

    tmp_page_t *page;
    while ((page = bbtree_first(&file->pages, tmp_page_t, node)) != NULL) {
        assert(page->refs == 0);
        bbtree_remove(&file->pages, page->node.value);
        tmp_free_page(file, page);
    }

    if (file->link != NULL)
        kfree(file->link);
    kfree(file);
    if (atomic_xadd(&volume->files, -1) != 1)
        return;
    assert(volume->pages == 0);
    mtx_destroy(&volume->lock);
    kfree(volume);
}

static const fl_ops_t tmp_file_ops = {
    .read = tmp_read,
    .write = tmp_write,
    .destroy = block_destroy, // Always empty
    .user = true,
};

static const ino_ops_t tmp_reg_ops = {
    .close = tmp_close,
    .truncate = tmp_truncate,
    .fetch = tmp_fetch,
    .release = tmp_release,
};

static const ino_ops_t tmp_lnk_ops = {
    .close = tmp_close,
    .readlink = tmp_readlink,
};

static const ino_ops_t tmp_dir_ops = {
    .close = tmp_close,
    .lookup = tmp_lookup,
    .create = tmp_create,
    .unlink = tmp_unlink,
    .link = tmp_link,
    .symlink = tmp_symlink,
    .mkdir = tmp_mkdir,
    .rmdir = tmp_rmdir,
    .rename = tmp_rename,
    .opendir = tmp_opendir,
    .readdir = tmp_readdir,
    .closedir = tmp_closedir,
    .chmod = tmp_chmod,
    .utimes = tmp_utimes,
};

/* The option `size=n` limits the memory used by the files, in pages */
static inode_t *tmp_mount(inode_t *dev, const char *options)
{
    if (dev != NULL) {
        errno = EINVAL;
        return NULL;
    }
    tmp_volume_t *volume = kalloc(sizeof(tmp_volume_t));
    mtx_init(&volume->lock, mtx_plain);
    volume->max_pages = TMP_DEFAULT_PAGES;
    if (options != NULL && strncmp(options, "size=", 5) == 0)
        volume->max_pages = strtol(&options[5], NULL, 10);
    inode_t *ino = tmp_inode(volume, NULL, FL_DIR, 0777);
    ino->dev->devclass = kstrdup("tmpfs");
    errno = 0;
    return ino;
}

void tmpfs_setup(void)
{
    vfs_addfs("tmpfs", tmp_mount, NULL);
}

void tmpfs_sweep(void)
{
    vfs_rmfs("tmpfs");
}
