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

extern ino_ops_t fat_dir_ops;
extern ino_ops_t fat_reg_ops;

/* Copy the entry of a file on the directory */
int fat_write_entry(fat_volume_t *vol, fat_file_t *file)
{
    if (file->root || file->deleted)
        return 0;
    fat_entry_t *ptr = fat_map(vol, file->pos, true);
    if (ptr == NULL)
        return -1;
    *ptr = file->en;
    fat_unmap(vol, ptr);
    return 0;
}

/* Get the structure of a file, only one exists for each entry */
fat_file_t *fat_file(fat_volume_t *vol, xoff_t pos, const fat_entry_t *en)
{
    fat_file_t *file;
    for ll_each(&vol->files, file, fat_file_t, node) {
        if (file->pos == pos && !file->deleted && !file->root)
            return file;
    }

    // Use the position as number, it's stable. But after a rename, the file which
    // was at this place keeps the number while it's open.
    unsigned no = (unsigned)(pos / sizeof(fat_entry_t)) & 0x7FFFFFFF;
    bool used = no < 2;
    for ll_each(&vol->files, file, fat_file_t, node)
        used = used || file->no == no;
    while (used) {
        no = 0x80000000 | ++vol->last_no;
        used = false;
        for ll_each(&vol->files, file, fat_file_t, node)
            used = used || file->no == no;
    }

    file = kalloc(sizeof(fat_file_t));
    file->vol = vol;
    file->no = no;
    file->pos = pos;
    file->en = *en;
    ll_append(&vol->files, &file->node);
    return file;
}

void fat_close_file(fat_volume_t *vol, fat_file_t *file)
{
    if (file->refs > 0)
        return;
    if (file->deleted && !vol->rdonly)
        fat_release(vol, fat_first(&file->en));
    ll_remove(&vol->files, &file->node);
    kfree(file);
}

/* Rights are only `read-only` or not. Any file can be a program. */
static int fat_mode(fat_file_t *file)
{
    bool is_dir = file->root || (file->en.DIR_Attr & ATTR_DIRECTORY);
    return !is_dir && (file->en.DIR_Attr & ATTR_READ_ONLY) ? 0555 : 0755;
}

inode_t *fat_inode(fat_volume_t *vol, fat_file_t *file)
{
    bool is_dir = file->root || (file->en.DIR_Attr & ATTR_DIRECTORY);
    inode_t *ino = vfs_inode(file->no, is_dir ? FL_DIR : FL_REG, vol->dev, is_dir ? &fat_dir_ops : &fat_reg_ops);
    if (ino->drv_data != NULL)
        return ino;

    ino->drv_data = file;
    file->refs++;
    vol->dev = ino->dev;
    atomic_inc(&vol->rcu);
    ino->length = is_dir ? 0 : file->en.DIR_FileSize;
    ino->mode = fat_mode(file);
    ino->links = 1;
    ino->mtime = fat_get_time(file->en.DIR_WrtDate, file->en.DIR_WrtTime);
    ino->ctime = ino->mtime;
    ino->atime = fat_get_time(file->en.DIR_LstAccDate, 0);
    ino->btime = fat_get_time(file->en.DIR_CrtDate, file->en.DIR_CrtTime);
    return ino;
}

/* The content of a directory has changed */
static void fat_touch_dir(fat_volume_t *vol, inode_t *dir)
{
    fat_file_t *file = dir->drv_data;
    dir->mtime = xtime_read(XTIME_CLOCK);
    dir->ctime = dir->mtime;
    fat_set_time(&file->en.DIR_WrtDate, &file->en.DIR_WrtTime, dir->mtime);
    if (fat_write_entry(vol, file) != 0)
        vol->failed = true;
}

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

/* Names must be given with the right case, as everywhere else on Kora. But we
 * refuse to create two files with names that others systems can't distinguish. */
inode_t *fat_lookup(inode_t *dir, const char *name, void *acl)
{
    fat_file_t *file_dir = dir->drv_data;
    fat_volume_t *vol = file_dir->vol;
    inode_t *ino = NULL;
    fat_lock(vol, false);
    int ret = fat_find(vol, file_dir, name, false);
    if (ret == 1)
        ino = fat_inode(vol, fat_file(vol, vol->iter.slots.pos[vol->iter.slots.count - 1], &vol->iter.en));
    else if (ret == 0)
        errno = ENOENT;
    fat_unlock(vol);
    if (ino != NULL)
        errno = 0;
    return ino;
}

static inode_t *fat_mknod(inode_t *dir, const char *name, int mode, bool is_dir)
{
    fat_file_t *file_dir = dir->drv_data;
    fat_volume_t *vol = file_dir->vol;
    if (fat_lock(vol, true) != 0)
        return NULL;

    inode_t *ino = NULL;
    int ret = fat_find(vol, file_dir, name, true);
    if (ret == 1)
        errno = EEXIST;
    if (ret != 0)
        goto err;

    xoff_t pos;
    fat_entry_t en;
    xtime_t now = xtime_read(XTIME_CLOCK);
    memset(&en, 0, sizeof(en));
    fat_set_time(&en.DIR_CrtDate, &en.DIR_CrtTime, now);
    en.DIR_CrtTimeTenth = now / 10000 % 200;
    en.DIR_WrtDate = en.DIR_CrtDate;
    en.DIR_WrtTime = en.DIR_CrtTime;
    en.DIR_LstAccDate = en.DIR_CrtDate;
    en.DIR_Attr = is_dir ? ATTR_DIRECTORY : ATTR_ARCHIVE;
    if (!is_dir && (mode & 0222) == 0)
        en.DIR_Attr |= ATTR_READ_ONLY;

    if (is_dir && fat_make_dir(vol, file_dir, &en) != 0)
        goto err;
    if (fat_add(vol, file_dir, name, &en, &pos) != 0) {
        int err = errno;
        if (is_dir)
            fat_release(vol, fat_first(&en));
        errno = err;
        goto err;
    }

    ino = fat_inode(vol, fat_file(vol, pos, &en));
    ino->btime = now;
    ino->atime = now;
    ino->mtime = now;
    ino->ctime = now;
    fat_touch_dir(vol, dir);
err:
    if (fat_unlock(vol) != 0 && ino != NULL) {
        vfs_close_inode(ino);
        ino = NULL;
        errno = EIO;
    }
    return ino;
}

inode_t *fat_create(inode_t *dir, const char *name, void *acl, int mode)
{
    return fat_mknod(dir, name, mode, false);
}

inode_t *fat_mkdir(inode_t *dir, const char *name, int mode, void *acl)
{
    return fat_mknod(dir, name, mode, true);
}

/* The entry of this file doesn't exist any more */
static void fat_drop_file(fat_volume_t *vol, fat_file_t *file)
{
    file->deleted = true;
    fat_close_file(vol, file);
}

static int fat_unlink_any(inode_t *dir, const char *name, bool is_dir)
{
    fat_file_t *file_dir = dir->drv_data;
    fat_volume_t *vol = file_dir->vol;
    fat_iterator_t *it = &vol->iter;
    if (fat_lock(vol, true) != 0)
        return -1;

    int ret = fat_find(vol, file_dir, name, false);
    if (ret != 1) {
        if (ret == 0)
            errno = ENOENT;
        ret = -1;
        goto err;
    }

    ret = -1;
    fat_slots_t slots = it->slots;
    fat_file_t *file = fat_file(vol, slots.pos[slots.count - 1], &it->en);
    if (is_dir != ((file->en.DIR_Attr & ATTR_DIRECTORY) != 0))
        errno = is_dir ? ENOTDIR : EPERM;
    else if (is_dir) {
        int empty = fat_is_empty(vol, file);
        if (empty == 1)
            ret = 0;
        else if (empty == 0)
            errno = ENOTEMPTY;
    } else
        ret = 0;

    if (ret == 0)
        ret = fat_remove(vol, &slots);
    if (ret == 0) {
        fat_drop_file(vol, file);
        fat_touch_dir(vol, dir);
    } else
        fat_close_file(vol, file);

err:
    return fat_unlock(vol) != 0 ? -1 : ret;
}

int fat_unlink(inode_t *dir, const char *name)
{
    return fat_unlink_any(dir, name, false);
}

int fat_rmdir(inode_t *dir, const char *name)
{
    return fat_unlink_any(dir, name, true);
}

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

/* Check if `old` can be replaced by the file we are moving */
static int fat_check_replace(fat_volume_t *vol, fat_file_t *file, fat_file_t *old)
{
    bool is_dir = (file->en.DIR_Attr & ATTR_DIRECTORY) != 0;
    bool old_dir = (old->en.DIR_Attr & ATTR_DIRECTORY) != 0;
    if (is_dir && !old_dir)
        errno = ENOTDIR;
    else if (!is_dir && old_dir)
        errno = EISDIR;
    else if (is_dir) {
        int empty = fat_is_empty(vol, old);
        if (empty == 1)
            return 0;
        if (empty == 0)
            errno = ENOTEMPTY;
    } else
        return 0;
    return -1;
}

/* Give the entry of another file to this one, then remove its own entries */
static int fat_replace(fat_volume_t *vol, fat_file_t *file, fat_slots_t *slots, fat_file_t *old)
{
    fat_entry_t en = file->en;
    memcpy(en.DIR_Name, old->en.DIR_Name, 11);
    en.DIR_NTRes = old->en.DIR_NTRes;
    fat_entry_t *ptr = fat_map(vol, old->pos, true);
    if (ptr == NULL)
        return -1;
    *ptr = en;
    fat_unmap(vol, ptr);
    if (fat_remove(vol, slots) != 0) {
        fat_write_entry(vol, old);
        return -1;
    }
    file->en = en;
    file->pos = old->pos;
    return 0;
}

/* Write new entries for a file, then remove the previous ones. The order is
 * reversed when only the case of the name changes: both can't exist. */
static int fat_move(fat_volume_t *vol, fat_file_t *file, fat_slots_t *slots, fat_file_t *dir, const char *name, bool same)
{
    xoff_t pos;
    fat_entry_t en = file->en;
    if (same && fat_remove(vol, slots) != 0)
        return -1;
    if (fat_add(vol, dir, name, &en, &pos) != 0) {
        int err = errno;
        if (same)
            fat_restore(vol, slots);
        errno = err;
        return -1;
    }
    if (!same && fat_remove(vol, slots) != 0) {
        vol->failed = true; // The device doesn't work, there are two entries
        return -1;
    }
    file->en = en;
    file->pos = pos;
    return 0;
}

/* Move an entry. The new name can exist, in that case the old file is removed.
 * The VFS checks that a directory isn't moved into itself. */
int fat_rename(inode_t *dir_src, const char *name_src, inode_t *dir_dst, const char *name_dst)
{
    fat_file_t *file_src = dir_src->drv_data;
    fat_file_t *file_dst = dir_dst->drv_data;
    fat_volume_t *vol = file_src->vol;
    fat_iterator_t *it = &vol->iter;
    if (fat_lock(vol, true) != 0)
        return -1;

    int ret = -1;
    fat_file_t *file = NULL;
    fat_file_t *old = NULL;
    int found = fat_find(vol, file_src, name_src, false);
    if (found != 1) {
        if (found == 0)
            errno = ENOENT;
        goto err;
    }
    fat_slots_t slots = it->slots;
    file = fat_file(vol, slots.pos[slots.count - 1], &it->en);

    found = fat_find(vol, file_dst, name_dst, true);
    if (found < 0)
        goto err;
    bool same = found == 1 && it->slots.pos[it->slots.count - 1] == file->pos;
    if (found == 1 && !same) {
        if (strcmp(it->name, name_dst) != 0) {
            errno = EEXIST; // Not the name we were asked for, so don't remove it
            goto err;
        }
        old = fat_file(vol, it->slots.pos[it->slots.count - 1], &it->en);
        if (fat_check_replace(vol, file, old) != 0)
            goto err;
        ret = fat_replace(vol, file, &slots, old);
    } else if (same && strcmp(it->name, name_dst) == 0)
        ret = 0; // Nothing to do
    else
        ret = fat_move(vol, file, &slots, file_dst, name_dst, same);
    if (ret != 0)
        goto err;

    if (old != NULL) {
        fat_drop_file(vol, old);
        old = NULL;
    }
    if (dir_src != dir_dst && (file->en.DIR_Attr & ATTR_DIRECTORY) && fat_set_parent(vol, file, file_dst) != 0)
        vol->failed = true;
    fat_touch_dir(vol, dir_dst);
    if (dir_src != dir_dst)
        fat_touch_dir(vol, dir_src);

err:
    if (old != NULL)
        fat_close_file(vol, old);
    if (file != NULL)
        fat_close_file(vol, file);
    return fat_unlock(vol) != 0 ? -1 : ret;
}

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

int fat_chmod(inode_t *ino, int mode)
{
    fat_file_t *file = ino->drv_data;
    fat_volume_t *vol = file->vol;
    if (fat_lock(vol, true) != 0)
        return -1;
    // Directories are always writable, the attribute has another meaning for them
    if (ino->type == FL_REG) {
        file->en.DIR_Attr &= ~ATTR_READ_ONLY;
        if ((mode & 0222) == 0)
            file->en.DIR_Attr |= ATTR_READ_ONLY;
    }
    ino->mode = fat_mode(file);
    ino->ctime = xtime_read(XTIME_CLOCK);
    int ret = fat_write_entry(vol, file);
    return fat_unlock(vol) != 0 ? -1 : ret;
}

int fat_utimes(inode_t *ino, xtime_t time, int flags)
{
    fat_file_t *file = ino->drv_data;
    fat_volume_t *vol = file->vol;
    if (fat_lock(vol, true) != 0)
        return -1;
    if (flags & FT_CREATED)
        ino->ctime = time;
    if (flags & FT_BIRTH) {
        ino->btime = time;
        fat_set_time(&file->en.DIR_CrtDate, &file->en.DIR_CrtTime, time);
    }
    if (flags & FT_MODIFIED) {
        ino->mtime = time;
        fat_set_time(&file->en.DIR_WrtDate, &file->en.DIR_WrtTime, time);
    }
    if (flags & FT_ACCESSED) {
        ino->atime = time;
        fat_set_time(&file->en.DIR_LstAccDate, NULL, time);
    }
    int ret = fat_write_entry(vol, file);
    return fat_unlock(vol) != 0 ? -1 : ret;
}

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

/* Open a directory context for browsing files */
void *fat_opendir(inode_t *dir)
{
    fat_file_t *file = dir->drv_data;
    fat_cursor_t *ctx = kalloc(sizeof(fat_cursor_t));
    fat_lock(file->vol, false);
    int ret = fat_open_dir(file->vol, file, ctx);
    fat_unlock(file->vol);
    if (ret == 0)
        return ctx;
    kfree(ctx);
    return NULL;
}

/* Look for the next entry on a directoy context */
inode_t *fat_readdir(inode_t *dir, char *name, void *ptr)
{
    fat_file_t *file = dir->drv_data;
    fat_volume_t *vol = file->vol;
    fat_iterator_t *it = &vol->iter;
    fat_cursor_t *ctx = ptr;
    inode_t *ino = NULL;
    fat_lock(vol, false);
    if (file->deleted) // The clusters are still there, but they are empty
        errno = ENOENT;
    else {
        it->cur = *ctx;
        int ret = fat_iterate(vol);
        *ctx = it->cur;
        if (ret == 1) {
            ino = fat_inode(vol, fat_file(vol, it->slots.pos[it->slots.count - 1], &it->en));
            if (name != NULL)
                strcpy(name, it->name);
        } else if (ret == 0)
            errno = ENOENT;
    }
    fat_unlock(vol);
    return ino;
}

/* Close a directory context */
void fat_closedir(inode_t *dir, void *ctx)
{
    kfree(ctx);
}

void fat_close(inode_t *ino)
{
    fat_file_t *file = ino->drv_data;
    fat_volume_t *vol = file->vol;
    fat_lock(vol, false);
    file->refs--;
    fat_close_file(vol, file);
    fat_unlock(vol);
    if (atomic_xadd(&vol->rcu, -1) == 1)
        fat_umount(vol);
}

ino_ops_t fat_dir_ops = {
    .lookup = fat_lookup,
    .create = fat_create,
    .unlink = fat_unlink,
    .opendir = fat_opendir,
    .readdir = fat_readdir,
    .closedir = fat_closedir,
    .mkdir = fat_mkdir,
    .rmdir = fat_rmdir,
    .rename = fat_rename,
    .close = fat_close,
    .chmod = fat_chmod,
    .utimes = fat_utimes,
};

ino_ops_t fat_reg_ops = {
    .read = fat_read,
    .write = fat_write,
    .truncate = fat_truncate,
    .close = fat_close,
    .chmod = fat_chmod,
    .utimes = fat_utimes,
};
