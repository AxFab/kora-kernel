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
#include <kernel/stdc.h>
#include <kernel/vfs.h>
#include <kernel/mods.h>
#include <string.h>
#include <kernel/errno.h>
#include "ext2.h"

#define EXT2_IS_DIR(e)  (((e)->mode & EXT2_S_IFMT) == EXT2_S_IFDIR)

/* Open the inode of a directory that we want to modify */
static ext2_ino_t *ext2_open_dir(ext2_volume_t *vol, inode_t *dir)
{
    ext2_ino_t *en = ext2_entry(vol, dir->no, true);
    if (en != NULL && en->links == 0) {
        // Removed, but someone is still using it
        ext2_unmap(vol, en);
        errno = ENOENT;
        return NULL;
    }
    return en;
}

/* Write the first block of a directory, with the entries `.` and `..` */
static int ext2_make_empty_dir(ext2_volume_t *vol, ext2_ino_t *en, uint32_t no, uint32_t parent)
{
    uint32_t blkno;
    if (ext2_get_block(vol, en, 0, true, &blkno) != 0)
        return -1;
    ext2_dir_en_t *entry = ext2_map(vol, blkno, true);
    if (entry == NULL)
        return -1;
    entry->rec_len = vol->blocksize;
    ext2_unmap(vol, entry);
    en->size = vol->blocksize;
    if (ext2_add_link(vol, en, no, ".", EXT2_S_IFDIR) != 0)
        return -1;
    return ext2_add_link(vol, en, parent, "..", EXT2_S_IFDIR);
}

static int ext2_write_symlink(ext2_volume_t *vol, ext2_ino_t *en, const char *path)
{
    size_t len = strlen(path);
    if (len < EXT2_FAST_SYMLINK)
        memcpy(en->block, path, len);
    else {
        uint32_t blkno;
        if (ext2_get_block(vol, en, 0, true, &blkno) != 0)
            return -1;
        char *data = ext2_map(vol, blkno, true);
        if (data == NULL)
            return -1;
        memcpy(data, path, len);
        ext2_unmap(vol, data);
    }
    en->size = len;
    return 0;
}

/* Unlink an inode, it's destroyed once nobody use it anymore.
 * Returns the inode to close once the volume is unlocked. */
static inode_t *ext2_remove_inode(ext2_volume_t *vol, uint32_t no, ext2_ino_t *en, xtime_t now)
{
    inode_t *ino = ext2_inode(vol, no);
    if (EXT2_IS_DIR(en))
        en->links = 0;
    else
        en->links--;
    if (ino != NULL)
        ext2_update_times(ino, en, now, FT_CREATED);
    else if (en->links == 0)
        ext2_destroy_inode(vol, no, en); // Device or pipe, those can't be open
    return ino;
}

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

inode_t *ext2_lookup(inode_t *dir, const char *name, void *acl)
{
    ext2_volume_t *vol = dir->drv_data;
    uint32_t no;
    inode_t *ino = NULL;
    ext2_lock(vol, false);
    ext2_ino_t *en = ext2_entry(vol, dir->no, false);
    if (en != NULL) {
        int ret = ext2_search_inode(vol, en, name, &no);
        if (ret == 1)
            ino = ext2_inode(vol, no);
        else if (ret == 0)
            errno = ENOENT;
        ext2_unmap(vol, en);
    }
    ext2_unlock(vol);
    if (ino != NULL)
        errno = 0;
    return ino;
}

static inode_t *ext2_mknod(inode_t *dir, const char *name, int mode, const char *data)
{
    ext2_volume_t *vol = dir->drv_data;
    if (ext2_lock(vol, true) != 0)
        return NULL;

    uint32_t no;
    inode_t *ino = NULL;
    ext2_ino_t *en_dir = ext2_open_dir(vol, dir);
    if (en_dir == NULL)
        goto err1;

    int ret = ext2_search_inode(vol, en_dir, name, &no);
    if (ret != 0) {
        if (ret == 1)
            errno = EEXIST;
        goto err2;
    }

    bool is_dir = (mode & EXT2_S_IFMT) == EXT2_S_IFDIR;
    if (is_dir && en_dir->links >= EXT2_LINK_MAX) {
        errno = EMLINK;
        goto err2;
    }

    no = ext2_alloc_inode(vol, dir->no, is_dir);
    if (no == 0)
        goto err2;

    // Create a new inode
    xtime_t now = xtime_read(XTIME_CLOCK);
    ext2_ino_t *en = ext2_entry(vol, no, true);
    if (en == NULL)
        goto err2;
    memset(en, 0, vol->inodesize);
    en->ctime = now / _PwMicro_;
    en->atime = now / _PwMicro_;
    en->mtime = now / _PwMicro_;
    en->mode = mode;
    en->links = is_dir ? 2 : 1;

    ret = 0;
    if (is_dir)
        ret = ext2_make_empty_dir(vol, en, no, dir->no);
    else if (data != NULL)
        ret = ext2_write_symlink(vol, en, data);
    if (ret == 0)
        ret = ext2_add_link(vol, en_dir, no, name, mode);
    if (ret == 0) {
        if (is_dir)
            en_dir->links++;
        dir->length = en_dir->size;
        ext2_update_times(dir, en_dir, now, FT_CREATED | FT_MODIFIED);
        ino = ext2_inode(vol, no);
    } else {
        int err = errno;
        ext2_destroy_inode(vol, no, en);
        errno = err;
    }
    ext2_unmap(vol, en);
err2:
    ext2_unmap(vol, en_dir);
err1:
    ext2_unlock(vol);
    return ino;
}

inode_t *ext2_create(inode_t *dir, const char *name, void *acl, int mode)
{
    return ext2_mknod(dir, name, (mode & 0xFFF) | EXT2_S_IFREG, NULL);
}

inode_t *ext2_mkdir(inode_t *dir, const char *name, int mode, void *acl)
{
    return ext2_mknod(dir, name, (mode & 0xFFF) | EXT2_S_IFDIR, NULL);
}

inode_t *ext2_symlink(inode_t *dir, const char *name, void *acl, const char *content)
{
    ext2_volume_t *vol = dir->drv_data;
    if (strlen(content) >= vol->blocksize) {
        errno = ENAMETOOLONG;
        return NULL;
    }
    return ext2_mknod(dir, name, 0777 | EXT2_S_IFLNK, content);
}

int ext2_link(inode_t *dir, const char *name, inode_t *ino)
{
    ext2_volume_t *vol = dir->drv_data;
    if (ext2_lock(vol, true) != 0)
        return -1;

    int ret = -1;
    uint32_t no;
    ext2_ino_t *en_dir = ext2_open_dir(vol, dir);
    ext2_ino_t *en = ext2_entry(vol, ino->no, true);
    if (en_dir == NULL || en == NULL)
        goto err;

    if (EXT2_IS_DIR(en)) {
        errno = EPERM;
        goto err;
    } else if (en->links == 0) {
        errno = ENOENT;
        goto err;
    } else if (en->links >= EXT2_LINK_MAX) {
        errno = EMLINK;
        goto err;
    }

    ret = ext2_search_inode(vol, en_dir, name, &no);
    if (ret != 0) {
        if (ret == 1)
            errno = EEXIST;
        ret = -1;
        goto err;
    }

    ret = ext2_add_link(vol, en_dir, ino->no, name, en->mode);
    if (ret == 0) {
        xtime_t now = xtime_read(XTIME_CLOCK);
        en->links++;
        dir->length = en_dir->size;
        ext2_update_times(dir, en_dir, now, FT_CREATED | FT_MODIFIED);
        ext2_update_times(ino, en, now, FT_CREATED);
    }
err:
    if (en != NULL)
        ext2_unmap(vol, en);
    if (en_dir != NULL)
        ext2_unmap(vol, en_dir);
    return ext2_unlock(vol) != 0 ? -1 : ret;
}

static int ext2_remove(inode_t *dir, const char *name, bool is_dir)
{
    ext2_volume_t *vol = dir->drv_data;
    if (ext2_lock(vol, true) != 0)
        return -1;

    int ret = -1;
    uint32_t no;
    inode_t *ino = NULL;
    ext2_ino_t *en = NULL;
    ext2_ino_t *en_dir = ext2_open_dir(vol, dir);
    if (en_dir == NULL)
        goto err;

    int found = ext2_search_inode(vol, en_dir, name, &no);
    if (found != 1) {
        if (found == 0)
            errno = ENOENT;
        goto err;
    }

    en = ext2_entry(vol, no, true);
    if (en == NULL)
        goto err;

    if (en->links == 0) {
        errno = EIO;
        goto err;
    } else if (!is_dir && EXT2_IS_DIR(en)) {
        errno = EPERM;
        goto err;
    } else if (is_dir && !EXT2_IS_DIR(en)) {
        errno = ENOTDIR;
        goto err;
    } else if (is_dir) {
        int empty = ext2_dir_is_empty(vol, en);
        if (empty != 1) {
            if (empty == 0)
                errno = ENOTEMPTY;
            goto err;
        }
    }

    ret = ext2_rm_link(vol, en_dir, name);
    if (ret == 0) {
        xtime_t now = xtime_read(XTIME_CLOCK);
        if (is_dir)
            en_dir->links--;
        ext2_update_times(dir, en_dir, now, FT_CREATED | FT_MODIFIED);
        ino = ext2_remove_inode(vol, no, en, now);
    }

err:
    if (en != NULL)
        ext2_unmap(vol, en);
    if (en_dir != NULL)
        ext2_unmap(vol, en_dir);
    if (ext2_unlock(vol) != 0)
        ret = -1;
    int err = errno;
    vfs_close_inode(ino);
    errno = ret == 0 ? 0 : err;
    return ret;
}

int ext2_rmdir(inode_t *dir, const char *name)
{
    return ext2_remove(dir, name, true);
}

int ext2_unlink(inode_t *dir, const char *name)
{
    return ext2_remove(dir, name, false);
}

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

/* Copy the target of a link, return its length */
int ext2_readlink(inode_t *ino, char *buf, size_t len)
{
    int ret = -1;
    ext2_volume_t *vol = ino->drv_data;
    ext2_lock(vol, false);
    ext2_ino_t *en = ext2_entry(vol, ino->no, false);
    if (en == NULL)
        goto err;

    bool fast = ext2_is_fast_symlink(vol, en);
    size_t size = en->size;
    if (size >= (fast ? EXT2_FAST_SYMLINK : vol->blocksize)) {
        errno = EIO;
        goto err;
    } else if (len < size + 1) {
        errno = ERANGE;
        goto err;
    }

    if (fast)
        memcpy(buf, en->block, size);
    else {
        char *data = ext2_map(vol, en->block[0], false);
        if (data == NULL)
            goto err;
        memcpy(buf, data, size);
        ext2_unmap(vol, data);
    }
    buf[size] = '\0';
    ret = (int)size;
err:
    if (en != NULL)
        ext2_unmap(vol, en);
    ext2_unlock(vol);
    return ret;
}

/* Check if the inode `no` can be replaced by the one we are moving */
static int ext2_check_replace(ext2_volume_t *vol, ext2_ino_t *en, ext2_ino_t *en_old)
{
    if (EXT2_IS_DIR(en) && !EXT2_IS_DIR(en_old))
        errno = ENOTDIR;
    else if (!EXT2_IS_DIR(en) && EXT2_IS_DIR(en_old))
        errno = EISDIR;
    else if (EXT2_IS_DIR(en_old)) {
        int empty = ext2_dir_is_empty(vol, en_old);
        if (empty == 1)
            return 0;
        if (empty == 0)
            errno = ENOTEMPTY;
    } else
        return 0;
    return -1;
}

/* Move an entry. The new name can exist, in that case the old file is removed.
 * The VFS checks that a directory isn't moved into itself. */
int ext2_rename(inode_t *dir_src, const char *name_src, inode_t *dir_dst, const char *name_dst)
{
    ext2_volume_t *vol = dir_src->drv_data;
    if (ext2_lock(vol, true) != 0)
        return -1;

    int ret = -1;
    uint32_t no, no_old;
    inode_t *old = NULL;
    ext2_ino_t *en = NULL;
    ext2_ino_t *en_old = NULL;
    ext2_ino_t *en_src = ext2_open_dir(vol, dir_src);
    ext2_ino_t *en_dst = ext2_open_dir(vol, dir_dst);
    if (en_src == NULL || en_dst == NULL)
        goto err;

    int found = ext2_search_inode(vol, en_src, name_src, &no);
    if (found != 1) {
        if (found == 0)
            errno = ENOENT;
        goto err;
    }
    found = ext2_search_inode(vol, en_dst, name_dst, &no_old);
    if (found < 0)
        goto err;
    if (found == 1 && no == no_old) {
        ret = 0; // Two links to the same file, there is nothing to do
        goto err;
    }

    en = ext2_entry(vol, no, true);
    if (en == NULL)
        goto err;
    bool move_dir = EXT2_IS_DIR(en) && dir_src != dir_dst;
    if (found == 1) {
        en_old = ext2_entry(vol, no_old, true);
        if (en_old == NULL || ext2_check_replace(vol, en, en_old) != 0)
            goto err;
        ret = ext2_set_link(vol, en_dst, name_dst, no, en->mode);
    } else if (move_dir && en_dst->links >= EXT2_LINK_MAX)
        errno = EMLINK;
    else
        ret = ext2_add_link(vol, en_dst, no, name_dst, en->mode);
    if (ret != 0)
        goto err;

    ret = ext2_rm_link(vol, en_src, name_src);
    if (ret != 0) {
        // Go back to the previous state
        int err = errno;
        if (found == 1)
            ext2_set_link(vol, en_dst, name_dst, no_old, en_old->mode);
        else
            ext2_rm_link(vol, en_dst, name_dst);
        errno = err;
        goto err;
    }

    // Update the links between directories
    xtime_t now = xtime_read(XTIME_CLOCK);
    if (move_dir && ext2_set_link(vol, en, "..", dir_dst->no, EXT2_S_IFDIR) == 0) {
        en_src->links--;
        en_dst->links++;
    }
    if (en_old != NULL) {
        if (EXT2_IS_DIR(en_old))
            en_dst->links--;
        old = ext2_remove_inode(vol, no_old, en_old, now);
    }

    dir_dst->length = en_dst->size;
    en->ctime = now / _PwMicro_;
    ext2_update_times(dir_dst, en_dst, now, FT_CREATED | FT_MODIFIED);
    ext2_update_times(dir_src, en_src, now, FT_CREATED | FT_MODIFIED);

err:
    if (en_old != NULL)
        ext2_unmap(vol, en_old);
    if (en != NULL)
        ext2_unmap(vol, en);
    if (en_dst != NULL)
        ext2_unmap(vol, en_dst);
    if (en_src != NULL)
        ext2_unmap(vol, en_src);
    if (ext2_unlock(vol) != 0)
        ret = -1;
    int err = errno;
    vfs_close_inode(old);
    errno = ret == 0 ? 0 : err;
    return ret;
}

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

void ext2_close(inode_t *ino)
{
    ext2_volume_t *vol = ino->drv_data;

    // The file has been removed and this was the last user
    if (ino->links == 0 && ext2_lock(vol, true) == 0) {
        ext2_ino_t *en = ext2_entry(vol, ino->no, true);
        if (en != NULL) {
            ext2_destroy_inode(vol, ino->no, en);
            ext2_unmap(vol, en);
        }
        ext2_unlock(vol);
    }

    if (atomic_xadd(&vol->rcu, -1) == 1)
        ext2_umount(vol);
}

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */


ino_ops_t ext2_dir_ops = {
    .lookup = ext2_lookup,
    .create = ext2_create,
    .unlink = ext2_unlink,
    .symlink = ext2_symlink,
    .link = ext2_link,
    .opendir = (void*)ext2_opendir,
    .readdir = (void*)ext2_readdir,
    .closedir = (void*)ext2_closedir,
    .mkdir = ext2_mkdir,
    .rmdir = ext2_rmdir,
    .close = ext2_close,
    .chmod = ext2_chmod,
    .rename = ext2_rename,
    .utimes = ext2_utimes,
};

ino_ops_t ext2_reg_ops = {
    .read = ext2_read,
    .write = ext2_write,
    .close = ext2_close,
    .truncate = ext2_truncate,
    .chmod = ext2_chmod,
    .utimes = ext2_utimes,
};

ino_ops_t ext2_lnk_ops = {
    .close = ext2_close,
    .readlink = (void *)ext2_readlink,
};


void ext2_setup()
{
    vfs_addfs("ext2", ext2_mount, ext2_format);
}


void ext2_teardown()
{
    vfs_rmfs("ext2");
}

EXPORT_MODULE(ext2, ext2_setup, ext2_teardown);
