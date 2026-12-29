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

int fat_open_dir(fat_volume_t *vol, fat_file_t *dir, fat_cursor_t *cur)
{
    memset(cur, 0, sizeof(fat_cursor_t));
    if (dir->deleted) {
        // Removed, but someone is still using it
        errno = ENOENT;
        return -1;
    }

    if (dir->root && vol->type != FAT32) {
        cur->left = vol->root_entries;
        cur->off = vol->root_off;
        return 0;
    }

    cur->cluster = dir->root ? vol->root_cluster : fat_first(&dir->en);
    if (!fat_is_cluster(vol, cur->cluster)) {
        kprintf(KL_ERR, "vfat] A directory starts on the cluster %u\n", cur->cluster);
        errno = EIO;
        return -1;
    }
    cur->left = vol->cluster_size / sizeof(fat_entry_t);
    cur->off = fat_cluster_off(vol, cur->cluster);
    return 0;
}

/* Go to the next entry, its position was `cur->off`. Returns 0 if the directory
 * is full. */
static int fat_step(fat_volume_t *vol, fat_cursor_t *cur)
{
    if (cur->left == 0) {
        uint32_t next = 0;
        if (cur->cluster == 0)
            return 0;
        if (fat_next(vol, cur->cluster, &next) != 0)
            return -1;
        if (next == 0)
            return 0;
        if (cur->index >= FAT_DIR_ENTRIES) {
            kprintf(KL_ERR, "vfat] A directory is too large, or never ends\n");
            errno = EIO;
            return -1;
        }
        cur->cluster = next;
        cur->left = vol->cluster_size / sizeof(fat_entry_t);
        cur->off = fat_cluster_off(vol, next);
    }
    cur->left--;
    cur->index++;
    cur->off += sizeof(fat_entry_t);
    return 1;
}

static int fat_write_raw(fat_volume_t *vol, xoff_t pos, const void *en)
{
    void *ptr = fat_map(vol, pos, true);
    if (ptr == NULL)
        return -1;
    memcpy(ptr, en, sizeof(fat_entry_t));
    fat_unmap(vol, ptr);
    return 0;
}

static bool fat_is_dot(const fat_entry_t *en)
{
    return memcmp(en->DIR_Name, ".          ", 11) == 0 || memcmp(en->DIR_Name, "..         ", 11) == 0;
}

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

/* Keep a part of the long name, returns the number of parts still expected or -1 */
static int fat_read_long(fat_iterator_t *it, const fat_long_t *en, int expected, uint8_t *checksum)
{
    int ord = en->LDIR_Ord & ~FAT_LONG_LAST;
    if (en->LDIR_Ord & FAT_LONG_LAST) {
        if (ord < 1 || ord > 20)
            return -1;
        *checksum = en->LDIR_Chksum;
        it->slots.count = 0;
        it->buf[ord * FAT_LONG_CHARS] = 0;
    } else if (expected <= 0 || ord != expected || en->LDIR_Chksum != *checksum)
        return -1;

    uint16_t *part = &it->buf[(ord - 1) * FAT_LONG_CHARS];
    memcpy(&part[0], en->LDIR_Name1, 10);
    memcpy(&part[5], en->LDIR_Name2, 12);
    memcpy(&part[11], en->LDIR_Name3, 4);
    return ord - 1;
}

int fat_iterate(fat_volume_t *vol)
{
    fat_iterator_t *it = &vol->iter;
    uint8_t checksum = 0;
    int expected = -1; // Without any long name
    it->slots.count = 0;
    for (;;) {
        fat_cursor_t last = it->cur;
        int ret = fat_step(vol, &it->cur);
        if (ret <= 0)
            return ret;

        xoff_t pos = it->cur.off - sizeof(fat_entry_t);
        fat_entry_t *ptr = fat_map(vol, pos, false);
        if (ptr == NULL)
            return -1;
        it->en = *ptr;
        fat_unmap(vol, ptr);

        if (it->en.DIR_Name[0] == FAT_ENTRY_END) {
            it->cur = last; // Some files might be added here later
            return 0;
        } else if (it->en.DIR_Name[0] == FAT_ENTRY_FREE) {
            expected = -1;
            continue;
        } else if ((it->en.DIR_Attr & ATTR_LONG_NAME_MASK) == ATTR_LONG_NAME) {
            expected = fat_read_long(it, (fat_long_t *)&it->en, expected, &checksum);
            if (expected >= 0)
                it->slots.pos[it->slots.count++] = pos;
            continue;
        } else if ((it->en.DIR_Attr & ATTR_VOLUME_ID) || fat_is_dot(&it->en)) {
            expected = -1;
            continue;
        }

        // The long name is only used if it was written with this entry
        it->alias[0] = '\0';
        if (expected == 0 && checksum == fat_checksum(it->en.DIR_Name)) {
            int len = 0;
            while (it->buf[len] != 0)
                ++len;
            fat_read_short(&it->en, it->name, false);
            strncpy(it->alias, it->name, sizeof(it->alias) - 1);
            if (len == 0 || fat_to_utf8(it->buf, len, it->name) < 0) {
                // We have no way to give this name, so use the alias
                fat_read_short(&it->en, it->name, false);
            }
        } else {
            it->slots.count = 0;
            fat_read_short(&it->en, it->name, true);
        }
        it->slots.pos[it->slots.count++] = pos;
        return 1;
    }
}

int fat_find(fat_volume_t *vol, fat_file_t *dir, const char *name, bool any)
{
    fat_iterator_t *it = &vol->iter;
    if (fat_open_dir(vol, dir, &it->cur) != 0)
        return -1;
    for (;;) {
        int ret = fat_iterate(vol);
        if (ret <= 0)
            return ret;
        if (strcmp(it->name, name) == 0)
            return 1;
        if (any && (fat_same_name(it->name, name) || fat_same_name(it->alias, name)))
            return 1;
    }
}

int fat_is_empty(fat_volume_t *vol, fat_file_t *dir)
{
    if (fat_open_dir(vol, dir, &vol->iter.cur) != 0)
        return -1;
    int ret = fat_iterate(vol);
    return ret < 0 ? -1 : 1 - ret;
}

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

/* Is a short name already used on this directory */
static int fat_has_alias(fat_volume_t *vol, fat_file_t *dir, const uint8_t *name)
{
    fat_iterator_t *it = &vol->iter;
    if (fat_open_dir(vol, dir, &it->cur) != 0)
        return -1;
    for (;;) {
        int ret = fat_iterate(vol);
        if (ret <= 0)
            return ret;
        if (memcmp(it->en.DIR_Name, name, 11) == 0)
            return 1;
    }
}

/* Find some free entries in a row, the directory grows if it's required */
static int fat_find_free(fat_volume_t *vol, fat_file_t *dir, fat_slots_t *slots, int count)
{
    fat_cursor_t cur;
    bool end = false;
    slots->count = 0;
    if (fat_open_dir(vol, dir, &cur) != 0)
        return -1;

    while (slots->count < count) {
        int ret = fat_step(vol, &cur);
        if (ret < 0)
            return -1;
        if (ret == 0) {
            // The root of FAT12 and FAT16 has a fixed size
            if (cur.cluster == 0 || cur.index >= FAT_DIR_ENTRIES) {
                errno = ENOSPC;
                return -1;
            }
            if (fat_alloc(vol, cur.cluster) == 0)
                return -1;
            continue;
        }

        xoff_t pos = cur.off - sizeof(fat_entry_t);
        uint8_t *ptr = fat_map(vol, pos, false);
        if (ptr == NULL)
            return -1;
        uint8_t first = *ptr;
        fat_unmap(vol, ptr);
        end = end || first == FAT_ENTRY_END;
        if (!end && first != FAT_ENTRY_FREE)
            slots->count = 0;
        else
            slots->pos[slots->count++] = pos;
    }

    // We use the entry which was the end of the directory: put it after us, what
    // follows might be anything.
    if (end) {
        int ret = fat_step(vol, &cur);
        if (ret < 0)
            return -1;
        if (ret == 1) {
            uint8_t *ptr = fat_map(vol, cur.off - sizeof(fat_entry_t), true);
            if (ptr == NULL)
                return -1;
            *ptr = FAT_ENTRY_END;
            fat_unmap(vol, ptr);
        }
    }
    return 0;
}

int fat_add(fat_volume_t *vol, fat_file_t *dir, const char *name, fat_entry_t *en, xoff_t *pos)
{
    bool lossy;
    int len = 0;
    int longs = 0;
    uint16_t *buf = vol->iter.buf;
    len = fat_from_utf8(name, buf); // Check it, even if the short name is enough
    if (len < 0)
        return -1;

    if (!fat_short_name(name, en, &lossy)) {
        longs = (len + FAT_LONG_CHARS - 1) / FAT_LONG_CHARS;
        fat_entry_t base = *en;
        for (unsigned no = lossy ? 1 : 0;; ++no) {
            *en = base;
            if (no > 0)
                fat_alias(en, name, no);
            en->DIR_NTRes = 0;
            int ret = fat_has_alias(vol, dir, en->DIR_Name);
            if (ret < 0)
                return -1;
            if (ret == 0)
                break;
        }
    }

    fat_slots_t slots;
    if (fat_find_free(vol, dir, &slots, longs + 1) != 0)
        return -1;

    fat_long_t part;
    uint8_t checksum = fat_checksum(en->DIR_Name);
    fat_from_utf8(name, buf); // The buffer was used to look for the aliases
    for (int i = 0; i < longs; ++i) {
        fat_write_long(&part, buf, len, longs - i, checksum);
        if (fat_write_raw(vol, slots.pos[i], &part) != 0) {
            slots.count = i;
            fat_remove(vol, &slots);
            return -1;
        }
    }
    *pos = slots.pos[longs];
    if (fat_write_raw(vol, *pos, en) != 0) {
        slots.count = longs;
        fat_remove(vol, &slots);
        return -1;
    }
    return 0;
}

int fat_remove(fat_volume_t *vol, fat_slots_t *slots)
{
    // From the last one, which is the real entry
    for (int i = slots->count - 1; i >= 0; --i) {
        uint8_t *ptr = fat_map(vol, slots->pos[i], true);
        if (ptr == NULL) {
            if (i == slots->count - 1)
                return -1;
            vol->failed = true; // Only the long name is left, everyone ignores it
            return 0;
        }
        slots->saved[i] = *ptr;
        *ptr = FAT_ENTRY_FREE;
        fat_unmap(vol, ptr);
    }
    return 0;
}

void fat_restore(fat_volume_t *vol, fat_slots_t *slots)
{
    for (int i = 0; i < slots->count; ++i) {
        uint8_t *ptr = fat_map(vol, slots->pos[i], true);
        if (ptr == NULL) {
            vol->failed = true;
            return;
        }
        *ptr = slots->saved[i];
        fat_unmap(vol, ptr);
    }
}

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

/* The root is always the cluster zero here, even for FAT32 */
static uint32_t fat_parent_cluster(fat_file_t *parent)
{
    return parent->root ? 0 : fat_first(&parent->en);
}

/* Allocate the content of a new directory, with the entries `.` and `..` */
int fat_make_dir(fat_volume_t *vol, fat_file_t *parent, fat_entry_t *en)
{
    uint32_t cluster = fat_alloc(vol, 0);
    if (cluster == 0)
        return -1;
    fat_set_first(en, cluster);

    fat_entry_t dot = *en;
    xoff_t off = fat_cluster_off(vol, cluster);
    memcpy(dot.DIR_Name, ".          ", 11);
    int ret = fat_write_raw(vol, off, &dot);
    memcpy(dot.DIR_Name, "..         ", 11);
    fat_set_first(&dot, fat_parent_cluster(parent));
    if (ret == 0)
        ret = fat_write_raw(vol, off + sizeof(fat_entry_t), &dot);
    if (ret != 0)
        fat_release(vol, cluster);
    return ret;
}

/* Change the entry `..` of a directory which has been moved */
int fat_set_parent(fat_volume_t *vol, fat_file_t *dir, fat_file_t *parent)
{
    fat_cursor_t cur;
    if (fat_open_dir(vol, dir, &cur) != 0)
        return -1;
    fat_entry_t *ptr = fat_map(vol, cur.off + sizeof(fat_entry_t), true);
    if (ptr == NULL)
        return -1;
    if (memcmp(ptr->DIR_Name, "..         ", 11) == 0)
        fat_set_first(ptr, fat_parent_cluster(parent));
    fat_unmap(vol, ptr);
    return 0;
}
