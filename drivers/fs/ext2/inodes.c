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
#include <kernel/errno.h>

extern ino_ops_t ext2_dir_ops;
extern ino_ops_t ext2_reg_ops;
extern ino_ops_t ext2_lnk_ops;

/* Header of a block of extended attributes */
PACK(struct ext2_xattr {
    uint32_t magic;
    uint32_t refcount;
});

/* Get an inode from the inode table, must be released with `ext2_unmap` */
ext2_ino_t *ext2_entry(ext2_volume_t *vol, uint32_t no, bool write)
{
    if (no == 0 || no > vol->sb->inodes_count) {
        kprintf(KL_ERR, "ext2] Invalid inode number %u\n", no);
        errno = EIO;
        return NULL;
    }
    uint32_t group = (no - 1) / vol->sb->inodes_per_group;
    uint32_t index = (no - 1) % vol->sb->inodes_per_group;
    uint32_t per_block = vol->blocksize / vol->inodesize;
    char *ptr = ext2_map(vol, ext2_group(vol, group)->inode_table + index / per_block, write);
    if (ptr == NULL)
        return NULL;
    return (ext2_ino_t *)&ptr[(index % per_block) * vol->inodesize];
}

xoff_t ext2_get_size(ext2_ino_t *en)
{
    // For the regular files, this field is the higher part of the size
    if ((en->mode & EXT2_S_IFMT) == EXT2_S_IFREG)
        return (xoff_t)(((uint64_t)en->dir_acl << 32) | en->size);
    return en->size;
}

void ext2_set_size(ext2_volume_t *vol, ext2_ino_t *en, xoff_t size)
{
    en->size = (uint32_t)size;
    if ((en->mode & EXT2_S_IFMT) != EXT2_S_IFREG)
        return;
    en->dir_acl = (uint32_t)((uint64_t)size >> 32);
    if (size > 0x7fffffffLL && !(vol->sb->feature_ro_compat & EXT2_RO_COMPAT_LARGE_FILE)) {
        vol->sb->feature_ro_compat |= EXT2_RO_COMPAT_LARGE_FILE;
        ext2_group_dirty(vol, 0);
    }
}

void ext2_update_times(inode_t *ino, ext2_ino_t *en, xtime_t now, int flags)
{
    if (flags & FT_CREATED)
        en->ctime = now / _PwMicro_;
    if (flags & FT_MODIFIED)
        en->mtime = now / _PwMicro_;
    if (flags & FT_ACCESSED)
        en->atime = now / _PwMicro_;

    ino->ctime = (xtime_t)en->ctime * _PwMicro_;
    ino->mtime = (xtime_t)en->mtime * _PwMicro_;
    ino->atime = (xtime_t)en->atime * _PwMicro_;
    ino->btime = ino->ctime;
    ino->links = en->links;
}

/* Get the VFS inode, only for the types of files we know */
inode_t *ext2_inode(ext2_volume_t *vol, uint32_t no)
{
    ext2_ino_t *en = ext2_entry(vol, no, false);
    if (en == NULL)
        return NULL;

    inode_t *ino = NULL;
    int type = en->mode & EXT2_S_IFMT;
    if (en->links == 0) // Removed, nothing should give this number
        errno = EIO;
    else if (type == EXT2_S_IFDIR)
        ino = vfs_inode(no, FL_DIR, vol->dev, &ext2_dir_ops);
    else if (type == EXT2_S_IFREG)
        ino = vfs_inode(no, FL_REG, vol->dev, &ext2_reg_ops);
    else if (type == EXT2_S_IFLNK)
        ino = vfs_inode(no, FL_LNK, vol->dev, &ext2_lnk_ops);
    else
        errno = ENOSYS;

    if (ino != NULL) {
        if (ino->drv_data == NULL) {
            ino->drv_data = vol;
            vol->dev = ino->dev;
            atomic_inc(&vol->rcu);
        }
        ino->length = ext2_get_size(en);
        ino->mode = en->mode & 0xFFF;
        ext2_update_times(ino, en, 0, 0);
    }
    ext2_unmap(vol, en);
    return ino;
}

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

/* Find a free inode, on the same group than `near` if possible */
uint32_t ext2_alloc_inode(ext2_volume_t *vol, uint32_t near, bool is_dir)
{
    uint32_t per_group = vol->sb->inodes_per_group;
    for (unsigned n = 0; n < vol->groupCount; ++n) {
        unsigned group = ((near - 1) / per_group + n) % vol->groupCount;
        ext2_grp_t *grp = ext2_group(vol, group);
        if (grp->free_inodes_count == 0)
            continue;

        uint8_t *bitmap = ext2_map(vol, grp->inode_bitmap, true);
        if (bitmap == NULL)
            return 0;

        // The first inodes are reserved
        uint32_t bit = 0;
        if (group == 0)
            bit = vol->sb->rev_level == 0 ? EXT2_GOOD_OLD_FIRST_INO - 1 : vol->sb->first_ino - 1;
        while (bit < per_group && (bitmap[bit / 8] & (1 << (bit % 8))))
            ++bit;
        if (bit >= per_group) {
            ext2_unmap(vol, bitmap);
            continue;
        }

        bitmap[bit / 8] |= 1 << (bit % 8);
        ext2_unmap(vol, bitmap);
        grp->free_inodes_count--;
        vol->sb->free_inodes_count--;
        if (is_dir)
            grp->used_dirs_count++;
        ext2_group_dirty(vol, group);
        return group * per_group + bit + 1;
    }

    errno = ENOSPC;
    return 0;
}

static void ext2_free_inode(ext2_volume_t *vol, uint32_t no, bool is_dir)
{
    unsigned group = (no - 1) / vol->sb->inodes_per_group;
    unsigned bit = (no - 1) % vol->sb->inodes_per_group;
    ext2_grp_t *grp = ext2_group(vol, group);
    uint8_t *bitmap = ext2_map(vol, grp->inode_bitmap, true);
    if (bitmap == NULL)
        return;

    if (bitmap[bit / 8] & (1 << (bit % 8))) {
        bitmap[bit / 8] &= ~(1 << (bit % 8));
        grp->free_inodes_count++;
        vol->sb->free_inodes_count++;
        if (is_dir && grp->used_dirs_count > 0)
            grp->used_dirs_count--;
        ext2_group_dirty(vol, group);
    } else
        kprintf(KL_ERR, "ext2] The inode %u was already free\n", no);
    ext2_unmap(vol, bitmap);
}

/* Is the path of a symlink written on the inode, at the place of the blocks */
bool ext2_is_fast_symlink(ext2_volume_t *vol, ext2_ino_t *en)
{
    uint32_t xattr = en->file_acl != 0 ? vol->blocksize / 512 : 0;
    return (en->mode & EXT2_S_IFMT) == EXT2_S_IFLNK && en->blocks <= xattr;
}

/* The block of extended attributes might be shared by several inodes */
static void ext2_release_xattr(ext2_volume_t *vol, ext2_ino_t *en)
{
    struct ext2_xattr *xattr = ext2_map(vol, en->file_acl, true);
    if (xattr == NULL)
        return;
    bool last = xattr->magic == EXT2_XATTR_MAGIC && xattr->refcount <= 1;
    if (xattr->magic == EXT2_XATTR_MAGIC && xattr->refcount > 1)
        xattr->refcount--;
    ext2_unmap(vol, xattr);
    if (last)
        ext2_release_block(vol, en, en->file_acl);
    en->file_acl = 0;
}

void ext2_destroy_inode(ext2_volume_t *vol, uint32_t no, ext2_ino_t *en)
{
    if (ext2_is_fast_symlink(vol, en))
        memset(en->block, 0, sizeof(en->block));
    else
        ext2_shrink_blocks(vol, en, 0);
    if (en->file_acl != 0)
        ext2_release_xattr(vol, en);

    ext2_set_size(vol, en, 0);
    en->blocks = 0;
    en->links = 0;
    en->dtime = xtime_read(XTIME_CLOCK) / _PwMicro_;
    ext2_free_inode(vol, no, (en->mode & EXT2_S_IFMT) == EXT2_S_IFDIR);
}

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

int ext2_chmod(inode_t *ino, int mode)
{
    ext2_volume_t *vol = ino->drv_data;
    if (ext2_lock(vol, true) != 0)
        return -1;

    int ret = -1;
    ext2_ino_t *en = ext2_entry(vol, ino->no, true);
    if (en != NULL) {
        en->mode = (en->mode & EXT2_S_IFMT) | (mode & 0xFFF);
        ino->mode = mode & 0xFFF;
        ext2_update_times(ino, en, xtime_read(XTIME_CLOCK), FT_CREATED);
        ext2_unmap(vol, en);
        ret = 0;
    }
    return ext2_unlock(vol) != 0 ? -1 : ret;
}

int ext2_utimes(inode_t *ino, xtime_t time, int flags)
{
    ext2_volume_t *vol = ino->drv_data;
    if (ext2_lock(vol, true) != 0)
        return -1;

    int ret = -1;
    ext2_ino_t *en = ext2_entry(vol, ino->no, true);
    if (en != NULL) {
        ext2_update_times(ino, en, time, flags);
        ext2_unmap(vol, en);
        ret = 0;
    }
    return ext2_unlock(vol) != 0 ? -1 : ret;
}
