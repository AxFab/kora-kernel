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

/* The table gives for each cluster the next one of the same file. Zero is for a
 * free cluster, and the last values for the end of a file or a bad sector. */

/* Value for the end of the chain: 0xFF8, 0xFFF8 or 0x0FFFFFF8 */
static uint32_t fat_end(fat_volume_t *vol)
{
    switch (vol->type) {
    case FAT12:
        return 0xFF8;
    case FAT16:
        return 0xFFF8;
    default:
        return 0x0FFFFFF8;
    }
}

bool fat_is_cluster(fat_volume_t *vol, uint32_t cluster)
{
    return cluster >= 2 && cluster - 2 < vol->clusters;
}

xoff_t fat_cluster_off(fat_volume_t *vol, uint32_t cluster)
{
    assert(fat_is_cluster(vol, cluster));
    return vol->data_off + (xoff_t)(cluster - 2) * vol->cluster_size;
}

/* The entries of FAT12 can be over two pages, so those are read by bytes */
static int fat_byte(fat_volume_t *vol, xoff_t off, uint8_t mask, uint8_t *value, bool write)
{
    uint8_t *ptr = fat_map(vol, off, write);
    if (ptr == NULL)
        return -1;
    if (write)
        *ptr = (*ptr & ~mask) | (*value & mask);
    else
        *value = *ptr;
    fat_unmap(vol, ptr);
    return 0;
}

static int fat_get(fat_volume_t *vol, uint32_t cluster, uint32_t *value)
{
    if (vol->type == FAT12) {
        uint8_t low, high;
        xoff_t off = vol->table_off + cluster + cluster / 2;
        if (fat_byte(vol, off, 0, &low, false) != 0 || fat_byte(vol, off + 1, 0, &high, false) != 0)
            return -1;
        uint32_t pair = low | (high << 8);
        *value = cluster & 1 ? pair >> 4 : pair & 0xFFF;
        return 0;
    }

    void *ptr = fat_map(vol, vol->table_off + (xoff_t)cluster * (vol->type / 8), false);
    if (ptr == NULL)
        return -1;
    *value = vol->type == FAT16 ? *(uint16_t *)ptr : *(uint32_t *)ptr & 0x0FFFFFFF;
    fat_unmap(vol, ptr);
    return 0;
}

int fat_set(fat_volume_t *vol, uint32_t cluster, uint32_t value)
{
    assert(fat_is_cluster(vol, cluster));
    for (unsigned i = 0; i < vol->tables; ++i) {
        xoff_t table = vol->table_off + vol->table_size * i;
        if (vol->type == FAT12) {
            xoff_t off = table + cluster + cluster / 2;
            uint32_t pair = cluster & 1 ? value << 4 : value;
            uint8_t low = pair & 0xFF;
            uint8_t high = (pair >> 8) & 0xFF;
            if (fat_byte(vol, off, cluster & 1 ? 0xF0 : 0xFF, &low, true) != 0
                || fat_byte(vol, off + 1, cluster & 1 ? 0xFF : 0x0F, &high, true) != 0)
                return -1;
            continue;
        }

        void *ptr = fat_map(vol, table + (xoff_t)cluster * (vol->type / 8), true);
        if (ptr == NULL)
            return -1;
        if (vol->type == FAT16)
            *(uint16_t *)ptr = value;
        else // The four other bits are reserved
            *(uint32_t *)ptr = (*(uint32_t *)ptr & 0xF0000000) | (value & 0x0FFFFFFF);
        fat_unmap(vol, ptr);
    }
    return 0;
}

int fat_set_end(fat_volume_t *vol, uint32_t cluster)
{
    return fat_set(vol, cluster, fat_end(vol) | 7);
}

int fat_next(fat_volume_t *vol, uint32_t cluster, uint32_t *next)
{
    if (!fat_is_cluster(vol, cluster)) {
        kprintf(KL_ERR, "vfat] Invalid cluster number %u\n", cluster);
        errno = EIO;
        return -1;
    }
    if (fat_get(vol, cluster, next) != 0)
        return -1;
    if (*next >= fat_end(vol))
        *next = 0;
    else if (!fat_is_cluster(vol, *next)) {
        kprintf(KL_ERR, "vfat] The cluster %u is followed by %x\n", cluster, *next);
        errno = EIO;
        return -1;
    }
    return 0;
}

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

uint32_t fat_alloc(fat_volume_t *vol, uint32_t previous)
{
    uint32_t cluster = vol->next;
    uint32_t value = 0;
    uint32_t i;
    for (i = 0; i < vol->clusters; ++i, ++cluster) {
        if (!fat_is_cluster(vol, cluster))
            cluster = 2;
        if (fat_get(vol, cluster, &value) != 0)
            return 0;
        if (value == 0)
            break;
    }

    if (i == vol->clusters) {
        if (vol->free != 0 && vol->free != FAT_UNKNOWN) {
            vol->free = 0;
            vol->dirty = true;
        }
        errno = ENOSPC;
        return 0;
    }

    // Link it only once it's ready
    if (fat_clear(vol, fat_cluster_off(vol, cluster), vol->cluster_size) != 0
        || fat_set_end(vol, cluster) != 0)
        return 0;
    if (previous != 0 && fat_set(vol, previous, cluster) != 0) {
        fat_set(vol, cluster, 0);
        return 0;
    }

    vol->next = cluster + 1;
    vol->dirty = true;
    if (vol->free != FAT_UNKNOWN && vol->free > 0)
        vol->free--;
    return cluster;
}

void fat_release(fat_volume_t *vol, uint32_t cluster)
{
    // Clusters are cleared on the way, so a loop gives an error
    while (cluster != 0) {
        uint32_t next;
        if (fat_next(vol, cluster, &next) != 0 || fat_set(vol, cluster, 0) != 0) {
            vol->failed = true;
            return;
        }
        if (cluster < vol->next)
            vol->next = cluster;
        if (vol->free != FAT_UNKNOWN && vol->free < vol->clusters)
            vol->free++;
        vol->dirty = true;
        cluster = next;
    }
}
