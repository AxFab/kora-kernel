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

/* Copy into the buffer data from the blocks of the file */
int ext2_read(inode_t *ino, char *buffer, size_t length, xoff_t offset, int flags)
{
    ext2_volume_t *vol = ino->drv_data;
    ext2_lock(vol, false);
    ext2_ino_t *en = ext2_entry(vol, ino->no, false);
    int ret = en == NULL ? -1 : 0;
    xoff_t size = en == NULL ? 0 : ext2_get_size(en);

    while (length > 0 && ret == 0) {
        size_t off = offset % vol->blocksize;
        size_t cap = MIN(vol->blocksize - off, length);
        uint32_t blkno = 0;
        if (offset < size) {
            cap = (size_t)MIN((xoff_t)cap, size - offset);
            ret = ext2_get_block(vol, en, offset / vol->blocksize, false, &blkno);
        }

        if (blkno != 0) {
            char *data = ext2_map(vol, blkno, false);
            if (data == NULL) {
                ret = -1;
                break;
            }
            memcpy(buffer, &data[off], cap);
            ext2_unmap(vol, data);
        } else
            memset(buffer, 0, cap); // A hole, or the end of the file

        length -= cap;
        offset += cap;
        buffer += cap;
    }

    if (en != NULL)
        ext2_unmap(vol, en);
    return ext2_unlock(vol) != 0 ? -1 : ret;
}

/* Copy the buffer data into the blocks of the file */
int ext2_write(inode_t *ino, const char *buffer, size_t length, xoff_t offset, int flags)
{
    ext2_volume_t *vol = ino->drv_data;
    if (ext2_lock(vol, true) != 0)
        return -1;
    ext2_ino_t *en = ext2_entry(vol, ino->no, true);
    int ret = en == NULL ? -1 : 0;

    while (length > 0 && ret == 0) {
        size_t off = offset % vol->blocksize;
        size_t cap = MIN(vol->blocksize - off, length);
        uint32_t blkno;
        ret = ext2_get_block(vol, en, offset / vol->blocksize, true, &blkno);
        if (ret != 0)
            break;
        char *data = ext2_map(vol, blkno, true);
        if (data == NULL) {
            ret = -1;
            break;
        }
        memcpy(&data[off], buffer, cap);
        ext2_unmap(vol, data);

        length -= cap;
        offset += cap;
        buffer += cap;
        if (ino->length < offset) {
            ino->length = offset;
            ext2_set_size(vol, en, offset);
        }
    }

    if (en != NULL) {
        ext2_update_times(ino, en, xtime_read(XTIME_CLOCK), FT_CREATED | FT_MODIFIED);
        ext2_unmap(vol, en);
    }
    return ext2_unlock(vol) != 0 ? -1 : ret;
}

/* The end of the last block must be zero, in case the file grows later */
static int ext2_clear_tail(ext2_volume_t *vol, ext2_ino_t *en, xoff_t size)
{
    uint32_t blkno;
    size_t off = size % vol->blocksize;
    if (off == 0)
        return 0;
    if (ext2_get_block(vol, en, size / vol->blocksize, false, &blkno) != 0)
        return -1;
    if (blkno == 0)
        return 0;
    char *data = ext2_map(vol, blkno, true);
    if (data == NULL)
        return -1;
    memset(&data[off], 0, vol->blocksize - off);
    ext2_unmap(vol, data);
    return 0;
}

/* Change the size of a file inode and allocate or release blocks.
 * The blocks are allocated here, that way there is always enough space on the
 * device when the pages of the file are written back. */
int ext2_truncate(inode_t *ino, xoff_t offset)
{
    ext2_volume_t *vol = ino->drv_data;
    xoff_t per_block = vol->blocksize / sizeof(uint32_t);
    xoff_t max = EXT2_NDIR_BLOCKS + per_block + per_block * per_block + per_block * per_block * per_block;
    if (offset < 0) {
        errno = EINVAL;
        return -1;
    } else if (offset > max * (xoff_t)vol->blocksize) {
        errno = EFBIG;
        return -1;
    }

    if (ext2_lock(vol, true) != 0)
        return -1;
    ext2_ino_t *en = ext2_entry(vol, ino->no, true);
    if (en == NULL) {
        ext2_unlock(vol);
        return -1;
    }

    int ret = 0;
    xoff_t size = ext2_get_size(en);
    uint32_t before = (size + vol->blocksize - 1) / vol->blocksize;
    uint32_t after = (offset + vol->blocksize - 1) / vol->blocksize;
    if (offset > size) {
        for (uint32_t blk = before; blk < after && ret == 0; ++blk) {
            uint32_t blkno;
            ret = ext2_get_block(vol, en, blk, true, &blkno);
        }
        if (ret != 0) {
            int err = errno;
            ext2_shrink_blocks(vol, en, before);
            errno = err;
        }
    } else if (offset < size) {
        ret = ext2_shrink_blocks(vol, en, after);
        if (ret == 0)
            ret = ext2_clear_tail(vol, en, offset);
    }

    if (ret == 0) {
        ext2_set_size(vol, en, offset);
        ino->length = offset;
        ext2_update_times(ino, en, xtime_read(XTIME_CLOCK), FT_CREATED | FT_MODIFIED);
    }
    ext2_unmap(vol, en);
    return ext2_unlock(vol) != 0 ? -1 : ret;
}
