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
#include <kernel/errno.h>

#define TAR_BLOCK_SIZE  512
#define TAR_PATH  260 /* A prefix of 155 and a name of 100 */
typedef struct tar_entry tar_entry_t;
typedef struct tar_info tar_info_t;
typedef struct tar_iterator tar_iterator_t;

struct tar_entry {
    char name[100];
    char filemode[8];
    char user_id[8];
    char group_id[8];
    char file_size[12];
    char last_mode_time[12];
    char checksum[8];
    char type_flag[1];
    char symlink[100];
    char magik[6];
    char version[2];
    char owner_user[32];
    char owner_group[32];
    char dev_major[8];
    char dev_minor[8];
    char filename_prefix[155];
};

struct tar_info {
    void *base;
    size_t length;
    atomic_int rcu;
};

struct tar_iterator {
    size_t idx;
    char prefix[TAR_PATH]; // Path of the directory, empty for the root
};

static uint64_t tar_read_octal(char *count, int len)
{
    uint64_t val = 0;
    for (int i = 0; i < len; ++i) {
        if (count[i] < '0' || count[i] > '7')
            break;
        val = val * 8 + (count[i] - '0');
    }
    return val;
}

static inode_t *tar_inode(inode_t *dir, tar_entry_t *entry);
void tar_close(inode_t *ino);
tar_iterator_t *tar_opendir(inode_t *dir);

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

/* Get the path of an entry, without the "./" that BSD/GNU tar add when archiving
 * "." nor the slash which ends the directories. It has no '\0' when the field is
 * full. */
static void tar_path(const tar_entry_t *entry, char *path)
{
    size_t len = 0;
    // Only a POSIX archive has a prefix, GNU uses this place for something else
    if (entry->magik[5] == '\0' && entry->filename_prefix[0] != '\0') {
        len = strnlen(entry->filename_prefix, sizeof(entry->filename_prefix));
        memcpy(path, entry->filename_prefix, len);
        path[len++] = '/';
    }
    size_t lg = strnlen(entry->name, sizeof(entry->name));
    memcpy(&path[len], entry->name, lg);
    len += lg;
    while (len > 0 && path[len - 1] == '/')
        len--;
    path[len] = '\0';
    if (path[0] == '.' && (path[1] == '/' || path[1] == '\0'))
        memmove(path, &path[path[1] == '/' ? 2 : 1], len);
}

/* Read the next entry of the archive, with its path */
static tar_entry_t *tar_next(tar_info_t *info, size_t *idx, char *path)
{
    size_t count = info->length / TAR_BLOCK_SIZE;
    while (*idx < count) {
        tar_entry_t *entry = ADDR_OFF(info->base, *idx * TAR_BLOCK_SIZE);
        /* Accept both GNU ustar ("ustar  ") and POSIX ustar ("ustar\0").
         * The first 5 bytes are "ustar" in all valid ustar variants. */
        if (memcmp("ustar", entry->magik, 5) != 0)
            return NULL;
        uint64_t length = tar_read_octal(entry->file_size, 12);
        if (length > (count - *idx - 1) * TAR_BLOCK_SIZE)
            return NULL; // The archive is cut
        *idx += 1 + ALIGN_UP((size_t)length, TAR_BLOCK_SIZE) / TAR_BLOCK_SIZE;
        if (strchr("0125", entry->type_flag[0]) == NULL)
            continue; // Extended headers, devices...

        tar_path(entry, path);
        if (path[0] != '\0')
            return entry;
    }
    return NULL;
}

/* A hard link has only the path of the first file */
static tar_entry_t *tar_target(tar_info_t *info, tar_entry_t *link)
{
    size_t idx = 0;
    char *path = kalloc(2 * TAR_PATH);
    char *target = path + TAR_PATH;
    tar_entry_t *entry;
    size_t len = strnlen(link->symlink, sizeof(link->symlink));
    size_t skip = len >= 2 && link->symlink[0] == '.' && link->symlink[1] == '/' ? 2 : 0;
    memcpy(target, &link->symlink[skip], len - skip);
    do
        entry = tar_next(info, &idx, path);
    while (entry != NULL && (entry->type_flag[0] == '1' || strcmp(path, target) != 0));
    kfree(path);
    return entry;
}

static void tar_start_iterate(inode_t *dir, tar_iterator_t *ctx)
{
    tar_info_t *info = dir->drv_data;
    ctx->idx = 0;
    ctx->prefix[0] = '\0';
    if (dir->no >= 2)
        tar_path(ADDR_OFF(info->base, (dir->no - 2) * TAR_BLOCK_SIZE), ctx->prefix);
}

/* Look for the next entry which is right in the directory */
static tar_entry_t *tar_do_iterate(inode_t *dir, char *name, tar_iterator_t *ctx)
{
    tar_entry_t *entry;
    char *path = kalloc(TAR_PATH);
    size_t len = strlen(ctx->prefix);
    while ((entry = tar_next(dir->drv_data, &ctx->idx, path)) != NULL) {
        char *base = strrchr(path, '/');
        size_t lg = base != NULL ? (size_t)(base - path) : 0;
        base = base != NULL ? base + 1 : path;

        /* Skip macOS AppleDouble resource-fork entries ("._filename").
         * These are metadata-only files with no useful content for the kernel. */
        if (base[0] == '.' && base[1] == '_')
            continue;
        if (lg != len || memcmp(path, ctx->prefix, len) != 0)
            continue;
        if (entry->type_flag[0] == '1')
            entry = tar_target(dir->drv_data, entry);
        if (entry != NULL) {
            strncpy(name, base, 255);
            break;
        }
    }
    kfree(path);
    return entry;
}

/* Look for entry visible on a directory */
inode_t *tar_lookup(inode_t *dir, const char *name, void *acl)
{
    tar_iterator_t *ctx = tar_opendir(dir);
    char *found = kalloc(256);
    tar_entry_t *entry;
    do
        entry = tar_do_iterate(dir, found, ctx);
    while (entry != NULL && strcmp(name, found) != 0);
    kfree(found);
    kfree(ctx);
    errno = entry != NULL ? 0 : ENOENT;
    return entry != NULL ? tar_inode(dir, entry) : NULL;
}

/* Start an iterator to walk on a directory */
tar_iterator_t *tar_opendir(inode_t *dir)
{
    tar_iterator_t *ctx = kalloc(sizeof(tar_iterator_t));
    tar_start_iterate(dir, ctx);
    return ctx;
}


/* Start iterate on a directory */
inode_t *tar_readdir(inode_t *dir, char *name, tar_iterator_t *ctx)
{
    tar_entry_t *entry = tar_do_iterate(dir, name, ctx);
    if (entry == NULL)
        return NULL;

    inode_t *ino = tar_inode(dir, entry);
    return ino;
}

/* Close directory iterator */
void tar_closedir(inode_t *dir, tar_iterator_t *ctx)
{
    kfree(ctx);
}

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

/* Fill a page, what is after the end of the file is cleared */
int tar_read(inode_t *ino, char *buf, size_t len, xoff_t off, int flags)
{
    tar_info_t *info = ino->drv_data;
    char *data = ADDR_OFF(info->base, (ino->no - 1) * TAR_BLOCK_SIZE);
    size_t bytes = off < ino->length ? (size_t)MIN((xoff_t)len, ino->length - off) : 0;
    if (bytes > 0)
        memcpy(buf, &data[off], bytes);
    memset(&buf[bytes], 0, len - bytes);
    return 0;
}

/* Copy the target of a link, return its length */
int tar_readlink(inode_t *ino, char *buf, int len)
{
    tar_info_t *info = ino->drv_data;
    tar_entry_t *entry = ADDR_OFF(info->base, (ino->no - 2) * TAR_BLOCK_SIZE);
    int lg = strnlen(entry->symlink, sizeof(entry->symlink));
    if (lg >= len) {
        errno = ERANGE;
        return -1;
    }
    memcpy(buf, entry->symlink, lg);
    buf[lg] = '\0';
    errno = 0;
    return lg;
}

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

ino_ops_t tar_dir_ops = {
    .close = tar_close,
    .lookup = tar_lookup,
    .opendir = (void *)tar_opendir,
    .readdir = (void *)tar_readdir,
    .closedir = (void *)tar_closedir,
};

ino_ops_t tar_reg_ops = {
    .close = tar_close,
    .read = tar_read,
};

ino_ops_t tar_lnk_ops = {
    .close = tar_close,
    .readlink = tar_readlink,
};

static inode_t *tar_inode(inode_t *dir, tar_entry_t *entry)
{
    tar_info_t *info = dir->drv_data;
    int lba = ((char *)entry - (char *)info->base);
    lba = lba / TAR_BLOCK_SIZE + 2;

    inode_t *ino = NULL;
    /* type_flag '\0' is the old V7 tar convention for regular files;
     * '0' is the POSIX/ustar convention — accept both. */
    if (entry->type_flag[0] == '0' || entry->type_flag[0] == '\0')
        ino = vfs_inode(lba, FL_REG, dir->dev, &tar_reg_ops);
    else if (entry->type_flag[0] == '2')
        ino = vfs_inode(lba, FL_LNK, dir->dev, &tar_lnk_ops);
    else if (entry->type_flag[0] == '5')
        ino = vfs_inode(lba, FL_DIR, dir->dev, &tar_dir_ops);

    if (ino == NULL)
        return NULL;

    ino->length = tar_read_octal(entry->file_size, 12);
    ino->mode = tar_read_octal(entry->filemode, 8);
    uint64_t mtime = tar_read_octal(entry->last_mode_time, 12);
    ino->atime = SEC_TO_USEC(mtime);
    ino->mtime = SEC_TO_USEC(mtime);
    ino->ctime = SEC_TO_USEC(mtime);
    ino->btime = SEC_TO_USEC(mtime);
    splock_lock(&ino->lock);
    if (ino->drv_data == NULL)
        atomic_inc(&info->rcu); // This one is new
    ino->drv_data = info;
    splock_unlock(&ino->lock);
    return ino;
}

void tar_close(inode_t *ino)
{
    tar_info_t *info = ino->drv_data;
    if (atomic_xadd(&info->rcu, -1) == 1) {
        // kfree(info->base); -- TODO flags ownership of memory
        kfree(info);
    }
}

inode_t *tar_mount(void *base, size_t length, const char *name)
{
    tar_info_t *info = kalloc(sizeof(tar_info_t));
    info->rcu = 1;
    info->base = base;
    info->length = length;
    inode_t *ino = vfs_inode(1, FL_DIR, NULL, &tar_dir_ops);
    ino->lba = 0;
    ino->mode = 0755;
    ino->drv_data = info;
    ino->dev->devname = name != NULL && *name != '\0' ? kstrdup(name) : NULL;
    ino->dev->devclass = kstrdup("tar");
    ino->dev->flags = FD_RDONLY;
    return ino;
}
