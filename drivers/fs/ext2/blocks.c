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

/* Number of blocks of a group, the last one can be shorter */
static uint32_t ext2_blocks_on_group(ext2_volume_t *vol, unsigned group)
{
    uint32_t start = vol->sb->first_data_block + group * vol->sb->blocks_per_group;
    return MIN(vol->sb->blocks_per_group, vol->sb->blocks_count - start);
}

/* Take a free block of the device, and fill it with zeros */
static uint32_t ext2_alloc_block(ext2_volume_t *vol, ext2_ino_t *en)
{
    for (unsigned n = 0; n < vol->groupCount; ++n) {
        unsigned group = (vol->last_group + n) % vol->groupCount;
        ext2_grp_t *grp = ext2_group(vol, group);
        if (grp->free_blocks_count == 0)
            continue;

        uint8_t *bitmap = ext2_map(vol, grp->block_bitmap, true);
        if (bitmap == NULL)
            return 0;

        uint32_t count = ext2_blocks_on_group(vol, group);
        uint32_t bit = 0;
        while (bit < count && bitmap[bit / 8] == 0xff)
            bit += 8;
        while (bit < count && (bitmap[bit / 8] & (1 << (bit % 8))))
            bit++;
        if (bit >= count) {
            // The counter of this group was wrong
            ext2_unmap(vol, bitmap);
            continue;
        }

        uint32_t block = vol->sb->first_data_block + group * vol->sb->blocks_per_group + bit;
        char *data = ext2_map(vol, block, true);
        if (data == NULL) {
            ext2_unmap(vol, bitmap);
            return 0;
        }
        memset(data, 0, vol->blocksize);
        ext2_unmap(vol, data);

        bitmap[bit / 8] |= 1 << (bit % 8);
        ext2_unmap(vol, bitmap);
        grp->free_blocks_count--;
        vol->sb->free_blocks_count--;
        ext2_group_dirty(vol, group);
        vol->last_group = group;
        en->blocks += vol->blocksize / 512;
        return block;
    }

    errno = ENOSPC;
    return 0;
}

void ext2_release_block(ext2_volume_t *vol, ext2_ino_t *en, uint32_t block)
{
    if (block <= vol->sb->first_data_block || block >= vol->sb->blocks_count) {
        kprintf(KL_ERR, "ext2] Can't release the invalid block %u\n", block);
        return;
    }

    unsigned group = (block - vol->sb->first_data_block) / vol->sb->blocks_per_group;
    unsigned bit = (block - vol->sb->first_data_block) % vol->sb->blocks_per_group;
    ext2_grp_t *grp = ext2_group(vol, group);
    uint8_t *bitmap = ext2_map(vol, grp->block_bitmap, true);
    if (bitmap == NULL)
        return; // The block is lost until the volume is repaired

    if (bitmap[bit / 8] & (1 << (bit % 8))) {
        bitmap[bit / 8] &= ~(1 << (bit % 8));
        grp->free_blocks_count++;
        vol->sb->free_blocks_count++;
        ext2_group_dirty(vol, group);
    } else
        kprintf(KL_ERR, "ext2] The block %u was already free\n", block);
    ext2_unmap(vol, bitmap);
    en->blocks -= MIN(en->blocks, vol->blocksize / 512);
}

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

int ext2_get_block(ext2_volume_t *vol, ext2_ino_t *en, uint32_t blk, bool alloc, uint32_t *blkno)
{
    // Look for the number of indirections, and the first block of this level
    uint32_t per_block = vol->blocksize / sizeof(uint32_t);
    uint32_t span = 1;
    int depth = 0;
    *blkno = 0;
    if (blk >= EXT2_NDIR_BLOCKS) {
        blk -= EXT2_NDIR_BLOCKS;
        for (depth = 1; depth <= 3; ++depth) {
            if (blk / span < per_block)
                break;
            blk -= span * per_block;
            span *= per_block;
        }
        if (depth > 3) {
            errno = EFBIG;
            return -1;
        }
    }

    // Go through the indirect blocks
    uint32_t *table = NULL;
    uint32_t *slot = depth == 0 ? &en->block[blk] : &en->block[EXT2_NDIR_BLOCKS + depth - 1];
    for (;; --depth) {
        uint32_t no = *slot;
        if (no == 0 && alloc) {
            no = ext2_alloc_block(vol, en);
            if (no != 0)
                *slot = no;
        }
        if (table != NULL)
            ext2_unmap(vol, table);
        if (no == 0)
            return alloc ? -1 : 0;
        if (depth == 0) {
            *blkno = no;
            return 0;
        }

        table = ext2_map(vol, no, alloc);
        if (table == NULL)
            return -1;
        slot = &table[blk / span];
        blk %= span;
        span /= per_block;
    }
}

/* Release a block and all those reached from it, except the `count` first blocks
 * of the file. `first` is the position of this block on the file. */
static int ext2_shrink_slot(ext2_volume_t *vol, ext2_ino_t *en, uint32_t *slot, uint64_t first, int depth, uint32_t count)
{
    uint32_t per_block = vol->blocksize / sizeof(uint32_t);
    uint64_t span = 1;
    for (int i = 0; i < depth; ++i)
        span *= per_block;
    if (*slot == 0 || first + span <= count)
        return 0;

    if (depth > 0) {
        uint32_t *table = ext2_map(vol, *slot, true);
        if (table == NULL)
            return -1;
        int ret = 0;
        span /= per_block;
        for (uint32_t i = 0; i < per_block; ++i) {
            if (ext2_shrink_slot(vol, en, &table[i], first + i * span, depth - 1, count) != 0)
                ret = -1;
        }
        ext2_unmap(vol, table);
        if (ret != 0)
            return -1;
    }

    if (first >= count) {
        ext2_release_block(vol, en, *slot);
        *slot = 0;
    }
    return 0;
}

int ext2_shrink_blocks(ext2_volume_t *vol, ext2_ino_t *en, uint32_t count)
{
    int ret = 0;
    uint64_t per_block = vol->blocksize / sizeof(uint32_t);
    uint64_t first = EXT2_NDIR_BLOCKS;
    uint64_t span = per_block;
    for (int i = 0; i < EXT2_NDIR_BLOCKS; ++i)
        ret |= ext2_shrink_slot(vol, en, &en->block[i], i, 0, count);
    for (int i = 0; i < 3; ++i) {
        ret |= ext2_shrink_slot(vol, en, &en->block[EXT2_NDIR_BLOCKS + i], first, i + 1, count);
        first += span;
        span *= per_block;
    }
    return ret;
}
