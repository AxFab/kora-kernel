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

#define FAT_SECTOR 512
#define FAT_MAX_CLUSTER 64 // 32 Kb, more isn't supported everywhere

struct fat_layout {
    int type;
    uint32_t sectors;
    uint32_t per_cluster;
    uint32_t reserved;
    uint32_t root_entries;
    uint32_t table;
    uint32_t clusters;
};

/* First size of the clusters to try, small volumes don't waste space */
static uint32_t fat_default_cluster(int type, uint32_t sectors)
{
    uint32_t megas = sectors / 2048;
    if (type == FAT12)
        return 1;
    if (type == FAT16)
        return megas <= 16 ? 2 : megas <= 128 ? 4 : megas <= 256 ? 8 : 16;
    return megas <= 260 ? 1 : megas <= 8192 ? 8 : megas <= 16384 ? 16 : megas <= 32768 ? 32 : 64;
}

/* Compute the size of the tables, those also use the space of some clusters */
static int fat_compute(struct fat_layout *lay)
{
    uint32_t root = lay->root_entries * sizeof(fat_entry_t) / FAT_SECTOR;
    lay->table = 1;
    for (;;) {
        uint64_t used = (uint64_t)lay->reserved + root + 2ULL * lay->table;
        if (used + lay->per_cluster > lay->sectors)
            return -1;
        lay->clusters = (lay->sectors - (uint32_t)used) / lay->per_cluster;
        uint64_t bytes = ((uint64_t)(lay->clusters + 2) * lay->type + 7) / 8;
        uint32_t table = (uint32_t)((bytes + FAT_SECTOR - 1) / FAT_SECTOR);
        if (table <= lay->table)
            return 0;
        lay->table = table;
    }
}

static int fat_choose(struct fat_layout *lay)
{
    // Some systems don't agree on the exact limits, so stay away from them
    uint32_t min = lay->type == FAT12 ? 1 : lay->type == FAT16 ? FAT12_MAX_CLUSTERS + 17 : FAT16_MAX_CLUSTERS + 17;
    uint32_t max = lay->type == FAT12 ? FAT12_MAX_CLUSTERS - 16 : lay->type == FAT16 ? FAT16_MAX_CLUSTERS - 16 : FAT32_MAX_CLUSTERS - 16;
    lay->reserved = lay->type == FAT32 ? 32 : 1;
    lay->root_entries = lay->type == FAT32 ? 0 : lay->sectors <= 1440 ? 112 : lay->sectors <= 5760 ? 224 : 512;
    lay->per_cluster = fat_default_cluster(lay->type, lay->sectors);
    bool larger = false;
    for (;;) {
        int ret = fat_compute(lay);
        if (ret == 0 && lay->clusters >= min && lay->clusters <= max)
            return 0;
        if (ret == 0 && lay->clusters > max && lay->per_cluster < FAT_MAX_CLUSTER) {
            larger = true;
            lay->per_cluster *= 2;
        } else if ((ret != 0 || lay->clusters < min) && lay->per_cluster > 1 && !larger)
            lay->per_cluster /= 2;
        else {
            errno = EINVAL; // This size is impossible for the format
            return -1;
        }
    }
}

static void fat_fill_boot(struct fat_layout *lay, uint8_t *sector)
{
    // hlt and loop, as there is nothing to start on this volume
    static const uint8_t code[] = { 0xF4, 0xEB, 0xFD };
    fat_bpb_t *bpb = (fat_bpb_t *)sector;
    bool is32 = lay->type == FAT32;
    bool floppy = lay->sectors <= 5760;
    bpb->BS_jmpBoot[0] = 0xEB;
    bpb->BS_jmpBoot[1] = is32 ? 0x58 : 0x3C;
    bpb->BS_jmpBoot[2] = 0x90;
    memcpy(&sector[2 + bpb->BS_jmpBoot[1]], code, sizeof(code));
    memcpy(bpb->BS_OEMName, "KORAOS  ", 8);
    bpb->BPB_BytsPerSec = FAT_SECTOR;
    bpb->BPB_SecPerClus = lay->per_cluster;
    bpb->BPB_ResvdSecCnt = lay->reserved;
    bpb->BPB_NumFATs = 2;
    bpb->BPB_RootEntCnt = lay->root_entries;
    if (lay->sectors < 0x10000 && !is32)
        bpb->BPB_TotSec16 = lay->sectors;
    else
        bpb->BPB_TotSec32 = lay->sectors;
    bpb->BPB_Media = floppy ? 0xF0 : 0xF8;
    bpb->BPB_FATSz16 = is32 ? 0 : lay->table;
    bpb->BPB_SecPerTrk = floppy ? (lay->sectors <= 1440 ? 9 : lay->sectors <= 2880 ? 18 : 36) : 63;
    bpb->BPB_NumHeads = floppy ? 2 : 255;

    uint32_t volume_id = (uint32_t)(xtime_read(XTIME_CLOCK) / 1000);
    if (is32) {
        bpb->f32.BPB_FATSz32 = lay->table;
        bpb->f32.BPB_RootClus = 2;
        bpb->f32.BPB_FSInfo = 1;
        bpb->f32.BPB_BkBootSec = 6;
        bpb->f32.BS_DrvNum = 0x80;
        bpb->f32.BS_BootSig = 0x29;
        bpb->f32.BS_VolID = volume_id;
        memcpy(bpb->f32.BS_VolLab, "NO NAME    ", 11);
        memcpy(bpb->f32.BS_FilSysType, "FAT32   ", 8);
    } else {
        bpb->f16.BS_DrvNum = floppy ? 0 : 0x80;
        bpb->f16.BS_BootSig = 0x29;
        bpb->f16.BS_VolID = volume_id;
        memcpy(bpb->f16.BS_VolLab, "NO NAME    ", 11);
        memcpy(bpb->f16.BS_FilSysType, lay->type == FAT12 ? "FAT12   " : "FAT16   ", 8);
    }
    sector[510] = 0x55;
    sector[511] = 0xAA;
}

static int fat_write_sector(inode_t *dev, const uint8_t *sector, uint32_t no)
{
    int ret = vfs_write(dev, (const char *)sector, FAT_SECTOR, (xoff_t)no * FAT_SECTOR, 0);
    return ret == FAT_SECTOR ? 0 : -1;
}

/* First entries of a table: the media, the end of a file, and the root of FAT32 */
static void fat_fill_table(struct fat_layout *lay, uint8_t *sector)
{
    uint8_t media = lay->sectors <= 5760 ? 0xF0 : 0xF8;
    memset(sector, 0, FAT_SECTOR);
    memset(sector, 0xFF, lay->type == FAT12 ? 3 : lay->type == FAT16 ? 4 : 12);
    sector[0] = media;
    if (lay->type == FAT32) {
        sector[3] = 0x0F;
        sector[7] = 0x0F;
        sector[11] = 0x0F;
    }
}

static int fat_write_layout(inode_t *dev, struct fat_layout *lay, uint8_t *sector)
{
    // Clear everything before the data, and the first cluster
    uint32_t start = lay->reserved + 2 * lay->table + lay->root_entries * sizeof(fat_entry_t) / FAT_SECTOR;
    if (lay->type == FAT32)
        start += lay->per_cluster;
    for (uint32_t no = 0; no < start; no += PAGE_SIZE / FAT_SECTOR) {
        int len = MIN(start - no, PAGE_SIZE / FAT_SECTOR) * FAT_SECTOR;
        if (vfs_write(dev, (const char *)sector, len, (xoff_t)no * FAT_SECTOR, 0) != len)
            return -1;
    }

    fat_fill_table(lay, sector);
    if (fat_write_sector(dev, sector, lay->reserved) != 0
        || fat_write_sector(dev, sector, lay->reserved + lay->table) != 0)
        return -1;

    if (lay->type == FAT32) {
        fat_info_t *info = (fat_info_t *)sector;
        memset(sector, 0, FAT_SECTOR);
        info->FSI_LeadSig = FAT_INFO_MAGIC1;
        info->FSI_StrucSig = FAT_INFO_MAGIC2;
        info->FSI_Free_Count = lay->clusters - 1;
        info->FSI_Nxt_Free = 3;
        info->FSI_TrailSig = 0xAA550000;
        if (fat_write_sector(dev, sector, 1) != 0 || fat_write_sector(dev, sector, 7) != 0)
            return -1;
    }

    // The volume is valid once this one is written
    memset(sector, 0, FAT_SECTOR);
    fat_fill_boot(lay, sector);
    if (lay->type == FAT32 && fat_write_sector(dev, sector, 6) != 0)
        return -1;
    return fat_write_sector(dev, sector, 0);
}

static int fat_format_type(inode_t *dev, int type)
{
    xoff_t sectors = dev->length / FAT_SECTOR;
    if (sectors > 0xFFFFFFFFLL) {
        errno = EFBIG;
        return -1;
    }
    struct fat_layout lay;
    memset(&lay, 0, sizeof(lay));
    lay.sectors = (uint32_t)sectors;
    lay.type = type != 0 ? type : sectors <= 8400 ? FAT12 : sectors <= 1048576 ? FAT16 : FAT32;
    if (fat_choose(&lay) != 0)
        return -1;

    uint8_t *sector = kalloc(PAGE_SIZE);
    int ret = fat_write_layout(dev, &lay, sector);
    kfree(sector);
    return ret;
}

int fat_format(inode_t *dev, const char *options)
{
    return fat_format_type(dev, 0);
}

int fat12_format(inode_t *dev, const char *options)
{
    return fat_format_type(dev, FAT12);
}

int fat16_format(inode_t *dev, const char *options)
{
    return fat_format_type(dev, FAT16);
}

int fat32_format(inode_t *dev, const char *options)
{
    return fat_format_type(dev, FAT32);
}
