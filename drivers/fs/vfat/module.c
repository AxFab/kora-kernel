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
#include <kernel/mods.h>

#define FAT_ROOT_NO 1

static int fat_drop_page(fat_volume_t *vol, fat_page_t *page)
{
    assert(page->usage == 0);
    kunmap(page->ptr, PAGE_SIZE);
    int ret = vfs_release_page(vol->blkdev, page->off, page->phys, page->dirty);
    memset(page, 0, sizeof(fat_page_t));
    return ret;
}

/* We ask the page to the block cache before mapping it, that way an error of the
 * disk is reported here rather than being a page fault. Pages are kept until the
 * end of the operation, so each of them is written only once. */
void *fat_map(fat_volume_t *vol, xoff_t off, bool write)
{
    fat_page_t *page = NULL;
    xoff_t base = ALIGN_DW(off, (xoff_t)PAGE_SIZE);
    for (int i = 0; i < FAT_MAPS; ++i) {
        fat_page_t *pg = &vol->maps[i];
        if (pg->ptr != NULL && pg->off == base) {
            pg->usage++;
            pg->age = ++vol->age;
            pg->dirty = pg->dirty || write;
            return &pg->ptr[off - base];
        }

        if (pg->usage > 0 || (page != NULL && page->ptr == NULL))
            continue;
        if (page == NULL || pg->ptr == NULL || pg->age < page->age)
            page = pg;
    }

    assert(page != NULL);
    if (page->ptr != NULL && fat_drop_page(vol, page) != 0)
        vol->failed = true;

    size_t phys = vfs_fetch_page(vol->blkdev, base, true);
    if (phys == 0) {
        errno = EIO;
        return NULL;
    }

    page->ptr = kmap(PAGE_SIZE, NULL, phys, VM_RW | VMA_PHYS);
    page->phys = phys;
    page->off = base;
    page->usage = 1;
    page->age = ++vol->age;
    page->dirty = write;
    return &page->ptr[off - base];
}

void fat_unmap(fat_volume_t *vol, void *ptr)
{
    char *base = (char *)ALIGN_DW((size_t)ptr, (size_t)PAGE_SIZE);
    for (int i = 0; i < FAT_MAPS; ++i) {
        if (vol->maps[i].ptr == base) {
            assert(vol->maps[i].usage > 0);
            vol->maps[i].usage--;
            return;
        }
    }
    assert("This page is not mapped" == NULL);
}

int fat_clear(fat_volume_t *vol, xoff_t off, size_t len)
{
    while (len > 0) {
        size_t cap = MIN(len, PAGE_SIZE - (size_t)(off % PAGE_SIZE));
        void *ptr = fat_map(vol, off, true);
        if (ptr == NULL)
            return -1;
        memset(ptr, 0, cap);
        fat_unmap(vol, ptr);
        off += cap;
        len -= cap;
    }
    return 0;
}

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

/* The volume is marked until it's unmounted, so others systems will check it */
static int fat_write_state(fat_volume_t *vol, uint8_t state)
{
    uint8_t *ptr = fat_map(vol, vol->state_off, true);
    if (ptr == NULL)
        return -1;
    *ptr = state;
    fat_unmap(vol, ptr);
    return 0;
}

static int fat_flush(fat_volume_t *vol)
{
    vol->dirty = false;
    if (vol->info_off == 0)
        return 0;
    // A sector is never over two pages
    fat_info_t *info = fat_map(vol, vol->info_off, true);
    if (info == NULL)
        return -1;
    info->FSI_Free_Count = vol->free;
    info->FSI_Nxt_Free = vol->next;
    fat_unmap(vol, info);
    return 0;
}

int fat_lock(fat_volume_t *vol, bool write)
{
    if (write && vol->rdonly) {
        errno = EROFS;
        return -1;
    }
    mtx_lock(&vol->lock);
    if (write && !vol->started) {
        vol->started = true;
        if (fat_write_state(vol, vol->state | FAT_STATE_DIRTY) != 0)
            vol->failed = true;
    }
    return 0;
}

int fat_unlock(fat_volume_t *vol)
{
    int err = errno;
    if (vol->dirty && fat_flush(vol) != 0)
        vol->failed = true;
    for (int i = 0; i < FAT_MAPS; ++i) {
        if (vol->maps[i].ptr != NULL && fat_drop_page(vol, &vol->maps[i]) != 0)
            vol->failed = true;
    }

    int ret = vol->failed ? -1 : 0;
    vol->failed = false;
    mtx_unlock(&vol->lock);
    errno = ret != 0 ? EIO : err;
    return ret;
}

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

static void fat_free_volume(fat_volume_t *vol)
{
    mtx_destroy(&vol->lock);
    kfree(vol);
}

/* Find where everything is on the volume, and check that it's possible */
static int fat_check_boot(fat_volume_t *vol, const fat_bpb_t *bpb)
{
    uint32_t sector = bpb->BPB_BytsPerSec;
    uint32_t per_cluster = bpb->BPB_SecPerClus;
    if ((bpb->BS_jmpBoot[0] != 0xEB && bpb->BS_jmpBoot[0] != 0xE9)
        || !POW2(sector) || sector < 512 || sector > PAGE_SIZE
        || !POW2(per_cluster) || sector * per_cluster > 0x10000
        || bpb->BPB_ResvdSecCnt == 0 || bpb->BPB_NumFATs == 0
        || (bpb->BPB_Media < 0xF8 && bpb->BPB_Media != 0xF0))
        return -1;

    bool is32 = bpb->BPB_FATSz16 == 0;
    uint32_t table = is32 ? bpb->f32.BPB_FATSz32 : bpb->BPB_FATSz16;
    uint32_t total = bpb->BPB_TotSec16 != 0 ? bpb->BPB_TotSec16 : bpb->BPB_TotSec32;
    uint32_t root = (bpb->BPB_RootEntCnt * sizeof(fat_entry_t) + sector - 1) / sector;
    uint64_t data = bpb->BPB_ResvdSecCnt + (uint64_t)table * bpb->BPB_NumFATs + root;
    if (table == 0 || data >= total || (root == 0) != is32)
        return -1;
    if ((xoff_t)total * sector > vol->blkdev->length) {
        kprintf(KL_ERR, "vfat] The volume is larger than the device\n");
        return -1;
    }

    vol->cluster_size = sector * per_cluster;
    vol->clusters = (total - (uint32_t)data) / per_cluster;
    vol->type = is32 ? FAT32 : vol->clusters <= FAT12_MAX_CLUSTERS ? FAT12 : FAT16;
    if (vol->clusters == 0 || vol->clusters > (is32 ? FAT32_MAX_CLUSTERS : FAT16_MAX_CLUSTERS))
        return -1;
    // Some tools make a table which is a bit too short
    uint64_t entries = (uint64_t)table * sector * 8 / vol->type;
    if (entries <= 2)
        return -1;
    if (vol->clusters > entries - 2)
        vol->clusters = (uint32_t)(entries - 2);

    vol->tables = bpb->BPB_NumFATs;
    vol->table_off = (xoff_t)bpb->BPB_ResvdSecCnt * sector;
    vol->table_size = (xoff_t)table * sector;
    vol->root_off = vol->table_off + vol->table_size * vol->tables;
    vol->root_entries = bpb->BPB_RootEntCnt;
    vol->data_off = (xoff_t)data * sector;
    vol->state_off = offsetof(fat_bpb_t, f16.BS_Reserved1);
    vol->state = bpb->f16.BS_Reserved1;
    vol->free = FAT_UNKNOWN;
    vol->next = 2;
    if (!is32)
        return 0;

    vol->state_off = offsetof(fat_bpb_t, f32.BS_Reserved1);
    vol->state = bpb->f32.BS_Reserved1;
    vol->root_cluster = bpb->f32.BPB_RootClus;
    if (bpb->f32.BPB_FSVer != 0 || !fat_is_cluster(vol, vol->root_cluster))
        return -1;
    if (bpb->f32.BPB_ExtFlags & 0x80) {
        // Only one table is used
        unsigned active = bpb->f32.BPB_ExtFlags & 15;
        if (active >= vol->tables)
            return -1;
        vol->table_off += vol->table_size * active;
        vol->tables = 1;
    }
    if (bpb->f32.BPB_FSInfo != 0 && bpb->f32.BPB_FSInfo < bpb->BPB_ResvdSecCnt)
        vol->info_off = (xoff_t)bpb->f32.BPB_FSInfo * sector;
    return 0;
}

/* The counters of FAT32 are only a help, they might be wrong */
static int fat_read_info(fat_volume_t *vol)
{
    if (vol->info_off == 0)
        return 0;
    fat_info_t *info = fat_map(vol, vol->info_off, false);
    if (info == NULL)
        return -1;
    if (info->FSI_LeadSig != FAT_INFO_MAGIC1 || info->FSI_StrucSig != FAT_INFO_MAGIC2)
        vol->info_off = 0;
    else {
        if (info->FSI_Free_Count <= vol->clusters)
            vol->free = info->FSI_Free_Count;
        if (fat_is_cluster(vol, info->FSI_Nxt_Free))
            vol->next = info->FSI_Nxt_Free;
    }
    fat_unmap(vol, info);
    return 0;
}

inode_t *fat_mount(inode_t *dev, const char *options)
{
    if (dev == NULL) {
        errno = ENODEV;
        return NULL;
    }

    fat_volume_t *vol = kalloc(sizeof(fat_volume_t));
    mtx_init(&vol->lock, mtx_plain);
    vol->blkdev = dev;
    vol->rdonly = (dev->dev->flags & FD_RDONLY) != 0;

    fat_lock(vol, false);
    fat_bpb_t bpb;
    fat_bpb_t *ptr = dev->length < 512 ? NULL : fat_map(vol, 0, false);
    if (ptr != NULL) {
        bpb = *ptr;
        fat_unmap(vol, ptr);
    }
    if (ptr == NULL || fat_check_boot(vol, &bpb) != 0 || fat_read_info(vol) != 0) {
        fat_unlock(vol);
        fat_free_volume(vol);
        errno = ptr == NULL ? EIO : EBADF;
        return NULL;
    }

    char label[12];
    memcpy(label, vol->type == FAT32 ? bpb.f32.BS_VolLab : bpb.f16.BS_VolLab, 11);
    int len = 11;
    while (len > 0 && (label[len - 1] == ' ' || label[len - 1] == '\0'))
        --len;
    label[len] = '\0';
    kprintf(KL_FSA, "vfat] FAT%d `%s`, %d clusters of %d bytes\n", vol->type, label, vol->clusters, vol->cluster_size);

    fat_file_t *root = kalloc(sizeof(fat_file_t));
    root->vol = vol;
    root->no = FAT_ROOT_NO;
    root->root = true;
    root->en.DIR_Attr = ATTR_DIRECTORY;
    ll_append(&vol->files, &root->node);
    inode_t *ino = fat_inode(vol, root);

    vfs_open_inode(dev);
    vol->dev->underlying = vfs_open_inode(dev);
    uint32_t volume_id = vol->type == FAT32 ? bpb.f32.BS_VolID : bpb.f16.BS_VolID;
    memcpy(vol->dev->uuid, &volume_id, sizeof(volume_id));
    vol->dev->devname = kstrdup(label);
    vol->dev->devclass = kstrdup(vol->type == FAT32 ? "fat32" : vol->type == FAT16 ? "fat16" : "fat12");
    if (vol->rdonly)
        vol->dev->flags |= FD_RDONLY;

    if (fat_unlock(vol) != 0) {
        vfs_close_inode(ino);
        errno = EIO;
        return NULL;
    }
    errno = 0;
    return ino;
}

void fat_umount(fat_volume_t *vol)
{
    kprintf(KL_FSA, "vfat] Release volume data\n");
    assert(ll_first(&vol->files, fat_file_t, node) == NULL);
    if (vol->started) {
        fat_lock(vol, true);
        if (fat_write_state(vol, vol->state) != 0)
            vol->failed = true;
        if (fat_unlock(vol) != 0)
            kprintf(KL_ERR, "vfat] Unable to write the state of the volume\n");
    }

    vfs_close_inode(vol->dev->underlying);
    vfs_close_inode(vol->blkdev);
    fat_free_volume(vol);
}

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

void fat_setup()
{
    vfs_addfs("fat", fat_mount, fat_format);
    vfs_addfs("vfat", fat_mount, fat_format);
    vfs_addfs("fat12", fat_mount, fat12_format);
    vfs_addfs("fat16", fat_mount, fat16_format);
    vfs_addfs("fat32", fat_mount, fat32_format);
}

void fat_teardown()
{
    vfs_rmfs("fat");
    vfs_rmfs("vfat");
    vfs_rmfs("fat12");
    vfs_rmfs("fat16");
    vfs_rmfs("fat32");
}

EXPORT_MODULE(vfat, fat_setup, fat_teardown);
