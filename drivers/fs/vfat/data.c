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
#include "vfat.h"

/* Find a cluster of a file. With `alloc`, new ones can be added at the end. */
static uint32_t fat_file_cluster(fat_volume_t *vol, fat_file_t *file, uint32_t index, bool alloc)
{
    uint32_t cluster = fat_first(&file->en);
    uint32_t no = 0;
    if (cluster == 0 && alloc) {
        cluster = fat_alloc(vol, 0);
        if (cluster == 0)
            return 0;
        fat_set_first(&file->en, cluster);
    } else if (file->cur_cluster != 0 && file->cur_index <= index) {
        cluster = file->cur_cluster;
        no = file->cur_index;
    }

    if (!fat_is_cluster(vol, cluster)) {
        kprintf(KL_ERR, "vfat] A file starts on the cluster %u\n", cluster);
        errno = EIO;
        return 0;
    }

    while (no < index) {
        uint32_t next;
        if (fat_next(vol, cluster, &next) != 0)
            return 0;
        if (next == 0 && alloc) {
            next = fat_alloc(vol, cluster);
            if (next == 0)
                return 0;
        } else if (next == 0) {
            kprintf(KL_ERR, "vfat] A file is larger than its clusters\n");
            errno = EIO;
            return 0;
        }
        cluster = next;
        ++no;
    }
    file->cur_index = index;
    file->cur_cluster = cluster;
    return cluster;
}

/* Keep only the first clusters of a file */
static int fat_shrink(fat_volume_t *vol, fat_file_t *file, uint32_t count)
{
    uint32_t cluster = fat_first(&file->en);
    if (file->cur_index >= count) {
        file->cur_cluster = 0;
        file->cur_index = 0;
    }
    if (cluster == 0)
        return 0;
    if (count == 0) {
        fat_set_first(&file->en, 0);
        fat_release(vol, cluster);
        return 0;
    }

    uint32_t next;
    cluster = fat_file_cluster(vol, file, count - 1, false);
    if (cluster == 0 || fat_next(vol, cluster, &next) != 0)
        return -1;
    if (next == 0)
        return 0;
    if (fat_set_end(vol, cluster) != 0)
        return -1;
    fat_release(vol, next);
    return 0;
}

/* There are no holes: all the clusters are allocated when the size changes, and
 * the new part is full of zeros. */
int fat_resize(fat_volume_t *vol, fat_file_t *file, uint32_t size)
{
    uint32_t old = file->en.DIR_FileSize;
    uint32_t before = old / vol->cluster_size + (old % vol->cluster_size != 0 ? 1 : 0);
    uint32_t after = size / vol->cluster_size + (size % vol->cluster_size != 0 ? 1 : 0);
    if (size < old) {
        if (fat_shrink(vol, file, after) != 0)
            return -1;
    } else if (size > old) {
        // Another system might have reserved some clusters, or let anything after
        // the end of the file.
        uint32_t tail = old % vol->cluster_size;
        if (fat_shrink(vol, file, before) != 0)
            return -1;
        if (tail != 0) {
            uint32_t cluster = fat_file_cluster(vol, file, before - 1, false);
            if (cluster == 0 || fat_clear(vol, fat_cluster_off(vol, cluster) + tail, vol->cluster_size - tail) != 0)
                return -1;
        }

        for (uint32_t index = before; index < after; ++index) {
            if (fat_file_cluster(vol, file, index, true) == 0) {
                int err = errno;
                fat_shrink(vol, file, before);
                fat_write_entry(vol, file);
                errno = err;
                return -1;
            }
        }
    }
    file->en.DIR_FileSize = size;
    return fat_write_entry(vol, file);
}

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

static int fat_copy(fat_volume_t *vol, fat_file_t *file, char *buffer, size_t length, uint32_t offset, bool write)
{
    while (length > 0) {
        uint32_t off = offset % vol->cluster_size;
        uint32_t cluster = fat_file_cluster(vol, file, offset / vol->cluster_size, false);
        if (cluster == 0)
            return -1;
        xoff_t pos = fat_cluster_off(vol, cluster) + off;
        size_t cap = MIN(vol->cluster_size - off, PAGE_SIZE - (size_t)(pos % PAGE_SIZE));
        cap = MIN(cap, length);
        char *data = fat_map(vol, pos, write);
        if (data == NULL)
            return -1;
        if (write)
            memcpy(data, buffer, cap);
        else
            memcpy(buffer, data, cap);
        fat_unmap(vol, data);

        length -= cap;
        offset += cap;
        buffer += cap;
    }
    return 0;
}

/* Copy into the buffer data from the clusters of the file */
int fat_read(inode_t *ino, char *buffer, size_t length, xoff_t offset, int flags)
{
    fat_file_t *file = ino->drv_data;
    fat_volume_t *vol = file->vol;
    fat_lock(vol, false);
    xoff_t size = file->en.DIR_FileSize;
    size_t cap = offset >= size ? 0 : (size_t)MIN((xoff_t)length, size - offset);
    int ret = fat_copy(vol, file, buffer, cap, (uint32_t)offset, false);
    if (ret == 0)
        memset(&buffer[cap], 0, length - cap);
    return fat_unlock(vol) != 0 ? -1 : ret;
}

static void fat_modified(inode_t *ino, fat_file_t *file)
{
    ino->mtime = xtime_read(XTIME_CLOCK);
    ino->ctime = ino->mtime;
    ino->length = file->en.DIR_FileSize;
    fat_set_time(&file->en.DIR_WrtDate, &file->en.DIR_WrtTime, ino->mtime);
    fat_set_time(&file->en.DIR_LstAccDate, NULL, ino->mtime);
    file->en.DIR_Attr |= ATTR_ARCHIVE; // Tells the tools of backup to save it
}

/* Copy the buffer data into the clusters of the file */
int fat_write(inode_t *ino, const char *buffer, size_t length, xoff_t offset, int flags)
{
    fat_file_t *file = ino->drv_data;
    fat_volume_t *vol = file->vol;
    if (offset < 0 || offset + (xoff_t)length > 0xFFFFFFFFLL) {
        errno = EFBIG;
        return -1;
    }
    if (fat_lock(vol, true) != 0)
        return -1;
    int ret = 0;
    if (offset + (xoff_t)length > (xoff_t)file->en.DIR_FileSize)
        ret = fat_resize(vol, file, (uint32_t)(offset + length));
    if (ret == 0)
        ret = fat_copy(vol, file, (char *)buffer, length, (uint32_t)offset, true);
    fat_modified(ino, file);
    if (fat_write_entry(vol, file) != 0)
        ret = -1;
    return fat_unlock(vol) != 0 ? -1 : ret;
}

/* Change the size of a file and allocate or release its clusters. As they are
 * allocated here, there is always enough space to write the pages of a file. */
int fat_truncate(inode_t *ino, xoff_t offset)
{
    fat_file_t *file = ino->drv_data;
    fat_volume_t *vol = file->vol;
    if (offset < 0) {
        errno = EINVAL;
        return -1;
    } else if (offset > 0xFFFFFFFFLL) {
        errno = EFBIG;
        return -1;
    }

    if (fat_lock(vol, true) != 0)
        return -1;
    int ret = fat_resize(vol, file, (uint32_t)offset);
    if (ret == 0) {
        fat_modified(ino, file);
        ret = fat_write_entry(vol, file);
    }
    return fat_unlock(vol) != 0 ? -1 : ret;
}
