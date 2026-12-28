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

/* Size used by an entry */
static unsigned ext2_entry_size(unsigned name_len)
{
    return ALIGN_UP(sizeof(ext2_dir_en_t) + name_len, 4U);
}

static bool ext2_is_dot(ext2_dir_en_t *entry)
{
    return (entry->name_len == 1 && entry->name[0] == '.')
        || (entry->name_len == 2 && entry->name[0] == '.' && entry->name[1] == '.');
}

static int ext2_entry_type(ext2_volume_t *vol, int mode)
{
    if (!vol->filetype)
        return 0;
    switch (mode & EXT2_S_IFMT) {
    case EXT2_S_IFDIR:
        return EXT2_FT_DIR;
    case EXT2_S_IFREG:
        return EXT2_FT_REG;
    case EXT2_S_IFLNK:
        return EXT2_FT_LNK;
    default:
        return 0;
    }
}

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

void ext2_iterator_open(ext2_volume_t *vol, ext2_ino_t *dir, ext2_diterator_t *iter, bool write)
{
    memset(iter, 0, sizeof(ext2_diterator_t));
    iter->vol = vol;
    iter->dir = dir;
    iter->write = write;
}

void ext2_iterator_close(ext2_diterator_t *iter)
{
    if (iter->ptr != NULL)
        ext2_unmap(iter->vol, iter->ptr);
    iter->ptr = NULL;
    iter->entry = NULL;
    iter->previous = NULL;
}

int ext2_iterator_next(ext2_diterator_t *iter)
{
    ext2_volume_t *vol = iter->vol;
    unsigned pos = iter->off % vol->blocksize;
    iter->previous = iter->entry;
    if (pos == 0)
        ext2_iterator_close(iter);

    // Find the next block, there might be holes
    while (iter->ptr == NULL) {
        if (iter->off >= iter->dir->size)
            return 0;
        uint32_t blkno;
        if (ext2_get_block(vol, iter->dir, iter->off / vol->blocksize, false, &blkno) != 0)
            return -1;
        if (blkno == 0) {
            iter->off += vol->blocksize;
            continue;
        }
        iter->ptr = ext2_map(vol, blkno, iter->write);
        if (iter->ptr == NULL)
            return -1;
    }

    ext2_dir_en_t *entry = (ext2_dir_en_t *)&iter->ptr[pos];
    if (entry->rec_len < sizeof(ext2_dir_en_t) || !IS_ALIGNED(entry->rec_len, 4)
        || entry->rec_len > vol->blocksize - pos
        || (entry->ino != 0 && sizeof(ext2_dir_en_t) + entry->name_len > entry->rec_len)) {
        kprintf(KL_ERR, "ext2] Corrupted directory, at offset %u\n", (unsigned)iter->off);
        errno = EIO;
        return -1;
    }

    iter->off += entry->rec_len;
    iter->entry = entry;
    return 1;
}

/* Look for an entry by its name, let the iterator on it */
static int ext2_iterator_find(ext2_diterator_t *iter, const char *name)
{
    unsigned name_len = strnlen(name, 256);
    for (;;) {
        int ret = ext2_iterator_next(iter);
        if (ret <= 0)
            return ret;
        ext2_dir_en_t *entry = iter->entry;
        if (entry->ino != 0 && entry->name_len == name_len && memcmp(name, entry->name, name_len) == 0)
            return 1;
    }
}

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

int ext2_search_inode(ext2_volume_t *vol, ext2_ino_t *dir, const char *name, uint32_t *no)
{
    ext2_diterator_t iter;
    *no = 0;
    ext2_iterator_open(vol, dir, &iter, false);
    int ret = ext2_iterator_find(&iter, name);
    if (ret == 1)
        *no = iter.entry->ino;
    ext2_iterator_close(&iter);
    return ret;
}

int ext2_dir_is_empty(ext2_volume_t *vol, ext2_ino_t *dir)
{
    int ret;
    ext2_diterator_t iter;
    ext2_iterator_open(vol, dir, &iter, false);
    do
        ret = ext2_iterator_next(&iter);
    while (ret == 1 && (iter.entry->ino == 0 || ext2_is_dot(iter.entry)));
    ext2_iterator_close(&iter);
    return ret < 0 ? -1 : 1 - ret;
}

static void ext2_fill_entry(ext2_volume_t *vol, ext2_dir_en_t *entry, uint32_t no, const char *name, unsigned name_len, int mode)
{
    entry->ino = no;
    entry->name_len = name_len;
    entry->type = ext2_entry_type(vol, mode);
    memset(entry->name, 0, ALIGN_UP(name_len, 4U));
    memcpy(entry->name, name, name_len);
}

int ext2_add_link(ext2_volume_t *vol, ext2_ino_t *dir, uint32_t no, const char *name, int mode)
{
    unsigned name_len = strnlen(name, 256);
    unsigned size = ext2_entry_size(name_len);
    if (name_len > 255) {
        errno = ENAMETOOLONG;
        return -1;
    }

    // We don't update the index of the directories created by Linux
    dir->flags &= ~EXT2_INDEX_FL;

    ext2_diterator_t iter;
    ext2_iterator_open(vol, dir, &iter, true);
    for (;;) {
        int ret = ext2_iterator_next(&iter);
        if (ret == 0)
            break;
        if (ret < 0) {
            ext2_iterator_close(&iter);
            return -1;
        }

        ext2_dir_en_t *entry = iter.entry;
        unsigned used = entry->ino != 0 ? ext2_entry_size(entry->name_len) : 0;
        if (entry->rec_len < used + size)
            continue;
        if (used != 0) {
            // Take the space after this entry
            ext2_dir_en_t *next = ADDR_OFF(entry, used);
            next->rec_len = entry->rec_len - used;
            entry->rec_len = used;
            entry = next;
        }
        ext2_fill_entry(vol, entry, no, name, name_len, mode);
        ext2_iterator_close(&iter);
        return 0;
    }
    ext2_iterator_close(&iter);

    // Every block is full, add a new one
    uint32_t blkno;
    uint32_t blk = ALIGN_UP(dir->size, (uint32_t)vol->blocksize) / vol->blocksize;
    if (ext2_get_block(vol, dir, blk, true, &blkno) != 0) {
        ext2_shrink_blocks(vol, dir, blk);
        return -1;
    }
    ext2_dir_en_t *entry = ext2_map(vol, blkno, true);
    if (entry == NULL) {
        ext2_shrink_blocks(vol, dir, blk);
        return -1;
    }
    entry->rec_len = vol->blocksize;
    ext2_fill_entry(vol, entry, no, name, name_len, mode);
    ext2_unmap(vol, entry);
    dir->size = (blk + 1) * vol->blocksize;
    return 0;
}

int ext2_rm_link(ext2_volume_t *vol, ext2_ino_t *dir, const char *name)
{
    ext2_diterator_t iter;
    dir->flags &= ~EXT2_INDEX_FL;
    ext2_iterator_open(vol, dir, &iter, true);
    int ret = ext2_iterator_find(&iter, name);
    if (ret == 1) {
        // The space is given to the previous entry
        iter.entry->ino = 0;
        if (iter.previous != NULL)
            iter.previous->rec_len += iter.entry->rec_len;
    } else if (ret == 0)
        errno = ENOENT;
    ext2_iterator_close(&iter);
    return ret == 1 ? 0 : -1;
}

int ext2_set_link(ext2_volume_t *vol, ext2_ino_t *dir, const char *name, uint32_t no, int mode)
{
    ext2_diterator_t iter;
    ext2_iterator_open(vol, dir, &iter, true);
    int ret = ext2_iterator_find(&iter, name);
    if (ret == 1) {
        iter.entry->ino = no;
        iter.entry->type = ext2_entry_type(vol, mode);
    } else if (ret == 0)
        errno = ENOENT;
    ext2_iterator_close(&iter);
    return ret == 1 ? 0 : -1;
}

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

/* Open a directory context for browsing files */
ext2_dir_iter_t *ext2_opendir(inode_t *dir)
{
    assert(dir != NULL);
    assert(dir->type == FL_DIR);
    return kalloc(sizeof(ext2_dir_iter_t));
}

/* Look for the next entry on a directoy context.
 * The directory might have changed since the last call. As entries can be merged,
 * we always start from the beginning of the block. */
inode_t *ext2_readdir(inode_t *dir, char *name, ext2_dir_iter_t *ctx)
{
    ext2_volume_t *vol = dir->drv_data;
    inode_t *ino = NULL;
    ext2_diterator_t iter;
    ext2_lock(vol, false);
    ext2_ino_t *en = ext2_entry(vol, dir->no, false);
    if (en == NULL) {
        ext2_unlock(vol);
        return NULL;
    }

    ext2_iterator_open(vol, en, &iter, false);
    iter.off = ALIGN_DW(ctx->off, (xoff_t)vol->blocksize);
    while (ino == NULL) {
        int ret = ext2_iterator_next(&iter);
        if (ret == 0)
            errno = ENOENT;
        if (ret <= 0)
            break;

        ext2_dir_en_t *entry = iter.entry;
        if (iter.off <= ctx->off)
            continue;
        ctx->off = iter.off;
        if (entry->ino == 0 || ext2_is_dot(entry))
            continue;

        // Files of unsupported types are ignored
        ino = ext2_inode(vol, entry->ino);
        if (ino != NULL && name != NULL) {
            memcpy(name, entry->name, entry->name_len);
            name[entry->name_len] = '\0';
        }
    }
    ext2_iterator_close(&iter);
    ext2_unmap(vol, en);
    ext2_unlock(vol);
    return ino;
}

/* Close a directory context */
int ext2_closedir(inode_t *dir, ext2_dir_iter_t *ctx)
{
    kfree(ctx);
    return 0;
}
