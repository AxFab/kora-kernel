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
#include "ext2.h"
#include <kernel/memory.h>
#include <kernel/errno.h>

extern ino_ops_t ext2_dir_ops;

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

static int ext2_drop_page(ext2_volume_t *vol, ext2_page_t *page)
{
    assert(page->usage == 0);
    kunmap(page->ptr, PAGE_SIZE);
    int ret = vfs_release_page(vol->blkdev, page->off, page->phys, page->dirty);
    memset(page, 0, sizeof(ext2_page_t));
    return ret;
}

/* Get a page of the device.
 * We ask it to the block cache before mapping it, that way an error of the disk
 * is reported here rather than being a page fault. Pages are kept until the end
 * of the operation, so each of them is written only once. */
static void *ext2_map_page(ext2_volume_t *vol, xoff_t off, bool write)
{
    ext2_page_t *page = NULL;
    for (int i = 0; i < EXT2_MAPS; ++i) {
        ext2_page_t *pg = &vol->maps[i];
        if (pg->ptr != NULL && pg->off == off) {
            pg->usage++;
            pg->age = ++vol->age;
            pg->dirty = pg->dirty || write;
            return pg->ptr;
        }

        if (pg->usage > 0 || (page != NULL && page->ptr == NULL))
            continue;
        if (page == NULL || pg->ptr == NULL || pg->age < page->age)
            page = pg;
    }

    assert(page != NULL);
    if (page->ptr != NULL && ext2_drop_page(vol, page) != 0)
        vol->failed = true;

    size_t phys = vfs_fetch_page(vol->blkdev, off, true);
    if (phys == 0) {
        errno = EIO;
        return NULL;
    }

    page->ptr = kmap(PAGE_SIZE, NULL, phys, VM_RW | VMA_PHYS);
    page->phys = phys;
    page->off = off;
    page->usage = 1;
    page->age = ++vol->age;
    page->dirty = write;
    return page->ptr;
}

void *ext2_map(ext2_volume_t *vol, uint32_t blkno, bool write)
{
    if (blkno < vol->sb->first_data_block || blkno >= vol->sb->blocks_count) {
        kprintf(KL_ERR, "ext2] Invalid block number %u\n", blkno);
        errno = EIO;
        return NULL;
    }

    xoff_t off = (xoff_t)blkno * vol->blocksize;
    xoff_t base = ALIGN_DW(off, (xoff_t)PAGE_SIZE);
    char *ptr = ext2_map_page(vol, base, write);
    return ptr == NULL ? NULL : ptr + (size_t)(off - base);
}

void ext2_unmap(ext2_volume_t *vol, void *ptr)
{
    char *base = (char *)ALIGN_DW((size_t)ptr, (size_t)PAGE_SIZE);
    for (int i = 0; i < EXT2_MAPS; ++i) {
        if (vol->maps[i].ptr == base) {
            assert(vol->maps[i].usage > 0);
            vol->maps[i].usage--;
            return;
        }
    }
    assert("This block is not mapped" == NULL);
}

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

ext2_grp_t *ext2_group(ext2_volume_t *vol, unsigned no)
{
    assert(no < vol->groupCount);
    return &vol->grps[no / EXT2_GRP_PER_PAGE][no % EXT2_GRP_PER_PAGE];
}

void ext2_group_dirty(ext2_volume_t *vol, unsigned no)
{
    if (!vol->dirty || no < vol->dirty_first)
        vol->dirty_first = no;
    if (!vol->dirty || no > vol->dirty_last)
        vol->dirty_last = no;
    vol->dirty = true;
}

/* Write the super block and the modified group descriptors.
 * The backups aren't updated, those are for the repair tools. */
static int ext2_flush(ext2_volume_t *vol)
{
    unsigned per_block = vol->blocksize / sizeof(ext2_grp_t);
    vol->sb->wtime = xtime_read(XTIME_CLOCK) / _PwMicro_;

    char *ptr = ext2_map_page(vol, 0, true);
    if (ptr == NULL)
        return -1;
    memcpy(&ptr[1024], vol->sb, sizeof(ext2_sb_t));
    ext2_unmap(vol, ptr);

    for (unsigned i = vol->dirty_first; i <= vol->dirty_last; ++i) {
        ext2_grp_t *grp = ext2_map(vol, vol->sb->first_data_block + 1 + i / per_block, true);
        if (grp == NULL)
            return -1;
        grp[i % per_block] = *ext2_group(vol, i);
        ext2_unmap(vol, grp);
    }
    vol->dirty = false;
    return 0;
}

int ext2_lock(ext2_volume_t *vol, bool write)
{
    if (write && vol->rdonly) {
        errno = EROFS;
        return -1;
    }
    mtx_lock(&vol->lock);
    return 0;
}

int ext2_unlock(ext2_volume_t *vol)
{
    int err = errno;
    if (vol->dirty && ext2_flush(vol) != 0)
        vol->failed = true;
    for (int i = 0; i < EXT2_MAPS; ++i) {
        if (vol->maps[i].ptr != NULL && ext2_drop_page(vol, &vol->maps[i]) != 0)
            vol->failed = true;
    }

    int ret = vol->failed ? -1 : 0;
    vol->failed = false;
    mtx_unlock(&vol->lock);
    errno = ret != 0 ? EIO : err;
    return ret;
}

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

static void ext2_free_volume(ext2_volume_t *vol)
{
    if (vol->grps) {
        for (unsigned i = 0; i < vol->groupCount; i += EXT2_GRP_PER_PAGE) {
            if (vol->grps[i / EXT2_GRP_PER_PAGE])
                kfree(vol->grps[i / EXT2_GRP_PER_PAGE]);
        }
        kfree(vol->grps);
    }
    if (vol->sb)
        kfree(vol->sb);
    mtx_destroy(&vol->lock);
    kfree(vol);
}

/* Check that we know how to handle this volume */
static int ext2_check_super(ext2_volume_t *vol)
{
    ext2_sb_t *sb = vol->sb;
    if (sb->magic != EXT2_SUPER_MAGIC || sb->log_block_size > 2)
        return -1;

    vol->blocksize = 1024 << sb->log_block_size;
    vol->inodesize = sb->rev_level == 0 ? sizeof(ext2_ino_t) : sb->inode_size;
    size_t bits = vol->blocksize * 8;
    if (sb->first_data_block != (vol->blocksize == 1024 ? 1 : 0)
        || sb->blocks_per_group == 0 || sb->blocks_per_group > bits
        || sb->inodes_per_group == 0 || sb->inodes_per_group > bits
        || sb->blocks_count <= sb->first_data_block + 1
        || !POW2(vol->inodesize) || vol->inodesize < sizeof(ext2_ino_t)
        || vol->inodesize > vol->blocksize)
        return -1;

    if (((xoff_t)sb->blocks_count * (xoff_t)vol->blocksize) > vol->blkdev->length) {
        kprintf(KL_ERR, "ext2] The volume is larger than the device\n");
        return -1;
    }

    vol->groupCount = (sb->blocks_count - sb->first_data_block - 1) / sb->blocks_per_group + 1;
    if (vol->groupCount > EXT2_GRP_PER_PAGE * (PAGE_SIZE / sizeof(void *))
        || sb->inodes_count > vol->groupCount * sb->inodes_per_group)
        return -1;

    if (sb->rev_level == 0)
        return 0;

    if (sb->feature_incompat & ~EXT2_INCOMPAT_SUPPORTED) {
        kprintf(KL_ERR, "ext2] Unsupported features: %x\n", sb->feature_incompat & ~EXT2_INCOMPAT_SUPPORTED);
        return -1;
    }

    if (sb->feature_ro_compat & ~EXT2_RO_COMPAT_SUPPORTED) {
        kprintf(KL_ERR, "ext2] Mount as read-only, unsupported features: %x\n", sb->feature_ro_compat & ~EXT2_RO_COMPAT_SUPPORTED);
        vol->rdonly = true;
    }

    vol->filetype = (sb->feature_incompat & EXT2_INCOMPAT_FILETYPE) != 0;
    return 0;
}

/* Get a copy of the group descriptors */
static int ext2_read_groups(ext2_volume_t *vol)
{
    ext2_sb_t *sb = vol->sb;
    unsigned per_block = vol->blocksize / sizeof(ext2_grp_t);
    uint32_t table = (sb->inodes_per_group * vol->inodesize + vol->blocksize - 1) / vol->blocksize;
    vol->grps = kalloc(PAGE_SIZE);
    for (unsigned i = 0; i < vol->groupCount; ++i) {
        if (i % EXT2_GRP_PER_PAGE == 0)
            vol->grps[i / EXT2_GRP_PER_PAGE] = kalloc(PAGE_SIZE);

        ext2_grp_t *ptr = ext2_map(vol, sb->first_data_block + 1 + i / per_block, false);
        if (ptr == NULL)
            return -1;
        ext2_grp_t *grp = ext2_group(vol, i);
        *grp = ptr[i % per_block];
        ext2_unmap(vol, ptr);

        if (grp->block_bitmap <= sb->first_data_block || grp->block_bitmap >= sb->blocks_count
            || grp->inode_bitmap <= sb->first_data_block || grp->inode_bitmap >= sb->blocks_count
            || grp->inode_table <= sb->first_data_block || grp->inode_table >= sb->blocks_count
            || sb->blocks_count - grp->inode_table < table) {
            kprintf(KL_ERR, "ext2] Invalid descriptor for the group %d\n", i);
            return -1;
        }
        kprintf(KL_FSA, "Group %d :: %d blocks bitmap, %d inodes bitmap, %d inodes table\n", i, grp->block_bitmap, grp->inode_bitmap, grp->inode_table);
    }
    return 0;
}

inode_t *ext2_mount(inode_t *dev, const char *options)
{
    if (dev == NULL) {
        errno = ENODEV;
        return NULL;
    }

    ext2_volume_t *vol = kalloc(sizeof(ext2_volume_t));
    mtx_init(&vol->lock, mtx_plain);
    vol->sb = kalloc(sizeof(ext2_sb_t));
    vol->blkdev = dev;
    vol->rdonly = (dev->dev->flags & FD_RDONLY) != 0;

    ext2_lock(vol, false);
    char *ptr = ext2_map_page(vol, 0, false);
    if (ptr == NULL) {
        ext2_unlock(vol);
        ext2_free_volume(vol);
        errno = EIO;
        return NULL;
    }
    memcpy(vol->sb, &ptr[1024], sizeof(ext2_sb_t));
    ext2_unmap(vol, ptr);

    ext2_sb_t *sb = vol->sb;
    if (ext2_check_super(vol) != 0 || ext2_read_groups(vol) != 0) {
        ext2_unlock(vol);
        ext2_free_volume(vol);
        errno = EBADF;
        return NULL;
    }

    vol->state = sb->state;
    char label[17];
    memcpy(label, sb->volume_name, 16);
    label[16] = '\0';
    kprintf(KL_FSA, "File system label = %s\n", label);
    kprintf(KL_FSA, "Block size = %d\n", vol->blocksize);
    kprintf(KL_FSA, "%d inodes, %d blocks\n", sb->inodes_count, sb->blocks_count);
    kprintf(KL_FSA, "%d blocks reserved for super user\n", sb->rsvd_blocks_count);
    kprintf(KL_FSA, "First data block = %d\n", sb->first_data_block);
    kprintf(KL_FSA, "%d block groups\n", vol->groupCount);
    kprintf(KL_FSA, "%d blocks per group\n", sb->blocks_per_group);
    kprintf(KL_FSA, "%d inodes per group\n", sb->inodes_per_group);

    inode_t *ino = ext2_inode(vol, EXT2_ROOT_INO);
    if (ino == NULL || ino->type != FL_DIR) {
        ext2_unlock(vol);
        if (ino != NULL) {
            // Closing the last inode releases the volume
            vfs_open_inode(dev);
            vol->dev->underlying = vfs_open_inode(dev);
            vfs_close_inode(ino);
        } else
            ext2_free_volume(vol);
        errno = EBADF;
        return NULL;
    }

    vfs_open_inode(dev);
    vol->dev->underlying = vfs_open_inode(dev);
    memcpy(vol->dev->uuid, sb->uuid, 16);
    vol->dev->devname = kstrdup(label);
    vol->dev->devclass = kstrdup("ext2");
    if (vol->rdonly)
        vol->dev->flags |= FD_RDONLY;
    else {
        // The volume isn't valid until it's unmounted
        sb->state &= ~EXT2_VALID_FS;
        sb->mtime = xtime_read(XTIME_CLOCK) / _PwMicro_;
        sb->mnt_count++;
        ext2_group_dirty(vol, 0);
    }

    if (ext2_unlock(vol) != 0) {
        vfs_close_inode(ino);
        errno = EIO;
        return NULL;
    }
    errno = 0;
    return ino;
}

void ext2_umount(ext2_volume_t *vol)
{
    kprintf(KL_FSA, "ext2] Release volume data\n");
    if (!vol->rdonly && ext2_lock(vol, true) == 0) {
        vol->sb->state = vol->state;
        ext2_group_dirty(vol, 0);
        if (ext2_unlock(vol) != 0)
            kprintf(KL_ERR, "ext2] Unable to write the super block\n");
    }

    vfs_close_inode(vol->dev->underlying);
    vfs_close_inode(vol->blkdev);
    ext2_free_volume(vol);
}
