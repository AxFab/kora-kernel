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
#include <kernel/threads.h>
#include <kernel/errno.h>
#include <assert.h>
#include <limits.h>

/*
  The devfs is an mandatory embed file system that keep a trace of every registered
  devices.
 */

void pipe_abort(void *pipe);

typedef struct dfs_info dfs_info_t;
typedef struct dfs_table dfs_table_t;
typedef struct dfs_entry dfs_entry_t;
typedef struct dfs_iterator dfs_iterator_t;

struct dfs_info {
    inode_t *root;
    dfs_table_t *table;
    mtx_t mutex; // To reserve an entry, or to release it
    xtime_t ctime;
};

struct dfs_entry {
    int ino;
    int flags;
    char uuid[40];
    char name[32];
    char label[32];
    int show;
    int filter;
    inode_t *dev;
};

struct dfs_table {
    dfs_table_t *next;
    int length;
    dfs_entry_t entries[0];
};

struct dfs_iterator {
    dfs_entry_t *entry;
    int idx;
};

enum {
    DF_ROOT = (1 << 0),
    DF_BUS = (1 << 1),
    DF_DISK = (1 << 2),
    DF_INPUT = (1 << 3),
    DF_MOUNT = (1 << 4),
    DF_NET = (1 << 5),
    DF_SHM = (1 << 6),
    DF_DISK1 = (1 << 7),
    DF_DISK2 = (1 << 8),
    DF_MOUNT1 = (1 << 9),
    DF_MOUNT2 = (1 << 10),
    DF_CSTM1 = (1 << 11),
    DF_CSTM2 = (1 << 12),
    DF_CSTM3 = (1 << 13),
    DF_CSTM4 = (1 << 14),
    DF_CSTM5 = (1 << 15),
    DF_CSTM6 = (1 << 16),
    DF_CSTM7 = (1 << 17),
    DF_CSTM8 = (1 << 18),
};

enum dfs_flags {
    DF_FREE = 0,
    DF_BUSY = 1,
    DF_USED = 2,
    DF_USAGE = 3,

    DF_BY_UUID = 4,
    DF_BY_LABEL = 8
};


/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */
/* Gets and sets file entries */

/* Extends the devfs caching table from one memory page */
static dfs_table_t *devfs_extends(int first)
{
    int i;
    dfs_table_t *table = kmap(PAGE_SIZE, NULL, 0, VM_RW);
    memset(table, 0, PAGE_SIZE);
    int sz = (PAGE_SIZE - sizeof(dfs_table_t)) / sizeof(dfs_entry_t);
    table->length = sz;
    for (i = 0; i < table->length; ++i)
        table->entries[i].ino = first + i;
    return table;
}

/* Get access to free entry from the devfs caching table */
static dfs_entry_t *devfs_fetch_new(dfs_info_t *info)
{
    dfs_entry_t *entry = NULL;
    mtx_lock(&info->mutex);
    dfs_table_t *table = info->table;
    while (entry == NULL) {
        for (int i = 0; i < table->length && entry == NULL; ++i) {
            if ((table->entries[i].flags & DF_USAGE) == DF_FREE)
                entry = &table->entries[i];
        }
        if (table->next == NULL && entry == NULL)
            table->next = devfs_extends(table->entries[0].ino + table->length);
        table = table->next;
    }
    entry->flags = DF_BUSY;
    mtx_unlock(&info->mutex);
    return entry;
}

/* Get an entry by its position, NULL once at the end */
static dfs_entry_t *devfs_entry(dfs_info_t *info, int idx)
{
    dfs_table_t *table = info->table;
    while (table != NULL && idx >= table->length) {
        idx -= table->length;
        table = table->next;
    }
    return table != NULL ? &table->entries[idx] : NULL;
}

/* Get access to a known entry of the devfs caching table */
static dfs_entry_t *devfs_fetch(dfs_info_t *info, int no)
{
    dfs_entry_t *entry = devfs_entry(info, no - 1);
    assert(entry != NULL && (entry->flags & DF_USAGE) == DF_USED);
    return entry;
}

/* Name of an entry in this directory, or NULL if it isn't there */
static const char *devfs_name(dfs_entry_t *dir, dfs_entry_t *entry)
{
    if ((entry->flags & DF_USAGE) != DF_USED || (entry->show & dir->filter) == 0)
        return NULL;
    if (dir->flags & DF_BY_UUID)
        return entry->uuid;
    return dir->flags & DF_BY_LABEL ? entry->label : entry->name;
}

/* Use a new entry to create a new directory */
static int devfs_dir(dfs_info_t *info, const char *name, int parent, int filter, int show, int flg)
{
    dfs_entry_t *entry = devfs_fetch_new(info);
    // entry->prt = prt;
    (void)parent;
    entry->show = show;
    entry->filter = filter;
    strncpy(entry->name, name, 31);
    entry->flags = DF_USED | flg;
    return entry->ino;
}

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */
/* Directories of devfs */

extern ino_ops_t devfs_dir_ops;

/* Access or create the inode of a file entry */
static inode_t *devfs_inode(dfs_info_t *info, dfs_entry_t *entry)
{
    inode_t *ino;
    if (entry->dev) {
        ino = vfs_open_inode(entry->dev);
        ino->atime = xtime_read(XTIME_CLOCK);
        return ino;
    }
    ino = vfs_inode(entry->ino, FL_DIR, info->root->dev, &devfs_dir_ops);
    ino->drv_data = info;
    ino->mode = 0755;
    ino->ctime = info->ctime;
    ino->atime = info->ctime;
    ino->mtime = info->ctime;
    ino->btime = info->ctime;
    return ino;
}

inode_t *devfs_lookup(inode_t *dir, const char *name, void *acl)
{
    dfs_info_t *info = dir->drv_data;
    dfs_entry_t *entry = devfs_fetch(info, dir->no);

    dfs_entry_t *it;
    inode_t *ino = NULL;
    mtx_lock(&info->mutex); // The device might be removed by another task
    for (int idx = 0; ino == NULL && (it = devfs_entry(info, idx)) != NULL; ++idx) {
        const char *en = devfs_name(entry, it);
        if (en != NULL && strcmp(en, name) == 0)
            ino = devfs_inode(info, it);
    }
    mtx_unlock(&info->mutex);
    if (ino == NULL)
        errno = ENOENT;
    return ino;
}

/* Start an iterator to walk on a directory */
dfs_iterator_t *devfs_opendir(inode_t *dir)
{
    dfs_info_t *info = dir->drv_data;
    dfs_entry_t *entry = devfs_fetch(info, dir->no);

    dfs_iterator_t *it = kalloc(sizeof(dfs_iterator_t));
    it->entry = entry;
    it->idx = 0;
    return it;
}

/* Start iterate on a directory */
inode_t *devfs_readdir(inode_t *dir, char *name, dfs_iterator_t *ctx)
{
    dfs_info_t *info = dir->drv_data;
    dfs_entry_t *entry;
    inode_t *ino = NULL;
    mtx_lock(&info->mutex);
    while (ino == NULL && (entry = devfs_entry(info, ctx->idx)) != NULL) {
        ctx->idx++;
        const char *en = devfs_name(ctx->entry, entry);
        if (en != NULL) {
            strcpy(name, en);
            ino = devfs_inode(info, entry);
        }
    }
    mtx_unlock(&info->mutex);
    return ino;
}

/* Close directory iterator */
void devfs_closedir(inode_t *dir, dfs_iterator_t *ctx)
{
    (void)dir;
    kfree(ctx);
}


ino_ops_t devfs_dir_ops = {
    .lookup = devfs_lookup,
    .opendir = (void *)devfs_opendir,
    .readdir = (void *)devfs_readdir,
    .closedir = (void *)devfs_closedir,
};


/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */
/* Bytes devices */

/* Read opertion of '/dev/null */
int null_read(inode_t *ino, char *buf, size_t len, xoff_t off, int flags)
{
    (void)ino;
    (void)buf;
    (void)len;
    (void)off;
    (void)flags;
    errno = 0;
    return 0; // Always at the end of the file
}

/* Write opertion of '/dev/null */
int null_write(inode_t *ino, const char *buf, size_t len, xoff_t off, int flags)
{
    (void)ino;
    (void)buf;
    (void)off;
    (void)flags;
    errno = 0;
    return len;
}

/* Read opertion of '/dev/zero */
int zero_read(inode_t *ino, char *buf, size_t len, xoff_t off, int flags)
{
    (void)ino;
    (void)off;
    memset(buf, 0, len);
    errno = 0;
    return len;
}

/* Write opertion of '/dev/random */
int rand_read(inode_t *ino, char *buf, size_t len, xoff_t off, int flags)
{
    (void)ino;
    (void)off;
    size_t i;
    for (i = 0; i < len; ++i)
        buf[i] = rand8();
    errno = 0;
    return len;
}

ino_ops_t devfs_zero_ops = {
    .read = zero_read,
};

ino_ops_t devfs_null_ops = {
    .read = null_read,
    .write = null_write,
};

ino_ops_t devfs_rand_ops = {
    .read = rand_read,
};

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

inode_t *DEV_INO;

static inode_t *devfs_dev(dfs_info_t *info, const char *name, int type, int show, ino_ops_t *ops)
{
    dfs_entry_t *entry = devfs_fetch_new(info);
    inode_t *ino = vfs_inode(entry->ino, type, NULL, ops);
    // info->dev->devname = strdup(name);
    ino->dev->devclass = kstrdup("Bytes device");
    ino->mode = 0644;
    xtime_t now = xtime_read(XTIME_CLOCK);
    ino->atime = now;
    ino->mtime = now;
    ino->ctime = now;
    ino->btime = now;
    entry->show = show;
    entry->dev = ino;
    strncpy(entry->name, name, 31);
    entry->flags = DF_USED;
    kprintf(KL_MSG, "%s %s <\033[33m%s\033[0m>\n", ino->dev->devclass,
            ino->dev->model ? ino->dev->model : "", name);

    return ino;
}

/* Make an entry available again, with the mutex held */
static void devfs_clear(dfs_entry_t *entry)
{
    int no = entry->ino;
    memset(entry, 0, sizeof(*entry));
    entry->ino = no;
}

int devfs_register(inode_t *ino, const char *name)
{
    if (ino->type != FL_BLK && ino->type != FL_CHR && ino->type != FL_FRM)
        return -1;

    // char tmp[12];
    dfs_info_t *info = DEV_INO->drv_data;
    dfs_entry_t *entry = devfs_fetch_new(info);
    entry->show = DF_ROOT;
    if (ino->type == FL_BLK) {
        entry->show |= DF_DISK;
        if (ino->dev->uuid[0] != 0 || ino->dev->uuid[1] != 0 || ino->dev->uuid[15] != 0) {
            snprintf(entry->uuid, 40, "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
                     ino->dev->uuid[0], ino->dev->uuid[1], ino->dev->uuid[2], ino->dev->uuid[3],
                     ino->dev->uuid[4], ino->dev->uuid[5], ino->dev->uuid[6], ino->dev->uuid[7],
                     ino->dev->uuid[8], ino->dev->uuid[9], ino->dev->uuid[10], ino->dev->uuid[11],
                     ino->dev->uuid[12], ino->dev->uuid[13], ino->dev->uuid[14], ino->dev->uuid[15]);
            entry->show |= DF_DISK1;
        }
        if (ino->dev->devname != NULL) {
            strncpy(entry->label, ino->dev->devname, 31);
            entry->show |= DF_DISK2;
        }
    }
    if (ino->length)
        kprintf(KL_MSG, "%s %s %s <\033[33m%s\033[0m>\n", ino->dev->devclass,
                ino->dev->model ? ino->dev->model : "", sztoa(ino->length), name);
    else
        kprintf(KL_MSG, "%s %s <\033[33m%s\033[0m>\n", ino->dev->devclass,
                ino->dev->model ? ino->dev->model : "", name);

    // Disks aren't given to the programs, unless the driver asks for it
    if (ino->mode == 0 && ino->type != FL_BLK)
        ino->mode = ino->dev->flags & FD_RDONLY ? 0444 : 0666;

    // kprintf(-1, "Device %s\n", vfs_inokey(ino, tmp));
    strncpy(entry->name, name, 31);
    mtx_lock(&info->mutex);
    bool removed = vfs_is_removed(ino); // The disk of this partition has just been removed
    if (removed)
        devfs_clear(entry);
    else {
        entry->dev = vfs_open_inode(ino);
        entry->flags = DF_USED;
    }
    mtx_unlock(&info->mutex);
    if (removed) {
        errno = ENODEV;
        return -1;
    }
    vfs_scavenge(0); // We might remember that this name didn't exist
    return 0;
}

/* Is it a partition of this disk, which has a name? */
static bool devfs_is_part(dfs_entry_t *entry, inode_t *disk)
{
    return (entry->flags & DF_USAGE) == DF_USED && entry->dev != NULL && vfs_disk_of(entry->dev->dev) == disk;
}

/* Release the entry of a device, given by its name or else the first partition of
 * `disk`. Without both, it's the first device which isn't a partition. */
static inode_t *devfs_take(const char *name, inode_t *disk)
{
    dfs_info_t *info = DEV_INO->drv_data;
    dfs_entry_t *entry;
    inode_t *ino = NULL;
    mtx_lock(&info->mutex);
    for (int idx = 0; ino == NULL && (entry = devfs_entry(info, idx)) != NULL; ++idx) {
        if ((entry->flags & DF_USAGE) != DF_USED || entry->dev == NULL || entry->dev == DEV_INO)
            continue;
        if (name == NULL && !devfs_is_part(entry, disk))
            continue;
        if (name != NULL && ((entry->show & DF_ROOT) == 0 || strcmp(entry->name, name) != 0))
            continue;
        ino = entry->dev;
        ino->dev->removed = 1;
        devfs_clear(entry);
    }
    mtx_unlock(&info->mutex);
    return ino;
}

/* Close a device whose entry is released. Returns false if it's still used. */
static bool devfs_remove(inode_t *ino)
{
    if (ino->type == FL_BLK && vfs_disk_of(ino->dev) == NULL)
        devfs_remove_parts(ino);
    else if (ino->type == FL_CHR)
        pipe_abort(ino->fl_data);
    vfs_scavenge(0); // Its name was kept
    bool last = ino->rcu == 1;
    vfs_close_inode(ino);
    return last;
}

/* Remove all the partitions of a disk */
void devfs_remove_parts(inode_t *disk)
{
    inode_t *part;
    while ((part = devfs_take(NULL, disk)) != NULL)
        devfs_remove(part);
}

/* Remove a device, see vfs_rmdev() */
int devfs_unregister(const char *name)
{
    inode_t *ino = devfs_take(name, NULL);
    if (ino == NULL) {
        errno = ENOENT;
        return -1;
    }
    devfs_remove(ino);
    return 0;
}

/* Is there someone using a partition of this disk? */
bool devfs_parts_used(inode_t *disk)
{
    bool used = false;
    dfs_info_t *info = DEV_INO->drv_data;
    dfs_entry_t *entry;
    mtx_lock(&info->mutex);
    for (int idx = 0; !used && (entry = devfs_entry(info, idx)) != NULL; ++idx)
        used = devfs_is_part(entry, disk) && entry->dev->rcu > 1;
    mtx_unlock(&info->mutex);
    return used;
}

/* Find the name of a device, on a buffer of 32 bytes */
int devfs_name_of(inode_t *ino, char *buf)
{
    int ret = -1;
    dfs_info_t *info = DEV_INO->drv_data;
    dfs_entry_t *entry;
    mtx_lock(&info->mutex);
    for (int idx = 0; ret != 0 && (entry = devfs_entry(info, idx)) != NULL; ++idx) {
        if ((entry->flags & DF_USAGE) != DF_USED || entry->dev != ino)
            continue;
        strcpy(buf, entry->name);
        ret = 0;
    }
    mtx_unlock(&info->mutex);
    return ret;
}

/* Count the devices of a driver, see vfs_code_users() */
int devfs_code_nodes(size_t start, size_t length)
{
    int count = 0;
    dfs_info_t *info = DEV_INO->drv_data;
    dfs_entry_t *entry;
    mtx_lock(&info->mutex);
    for (int idx = 0; (entry = devfs_entry(info, idx)) != NULL; ++idx) {
        if ((entry->flags & DF_USAGE) != DF_USED || entry->dev == NULL)
            continue;
        inode_t *disk = vfs_disk_of(entry->dev->dev);
        device_t *dev = disk != NULL ? disk->dev : entry->dev->dev;
        if ((size_t)dev->ops - start < length)
            count++;
    }
    mtx_unlock(&info->mutex);
    return count;
}

inode_t *devfs_mount(inode_t *dev, const char *options)
{
    if (dev != NULL)
        return NULL;

    return vfs_open_inode(DEV_INO);
}

inode_t *devfs_setup()
{
    dfs_info_t *info = kalloc(sizeof(dfs_info_t));
    info->ctime = xtime_read(XTIME_CLOCK);
    info->table = devfs_extends(1);
    mtx_init(&info->mutex, mtx_plain);

    DEV_INO = vfs_inode(1, FL_DIR, NULL, &devfs_dir_ops);
    DEV_INO->mode = 0755;
    xtime_t now = xtime_read(XTIME_CLOCK);
    DEV_INO->atime = now;
    DEV_INO->mtime = now;
    DEV_INO->ctime = now;
    DEV_INO->btime = now;
    DEV_INO->drv_data = info;
    info->root = DEV_INO;


    dfs_entry_t *entry = devfs_fetch_new(info);
    entry->dev = DEV_INO;
    entry->filter = DF_ROOT;
    entry->flags = DF_USED;

    int bus = devfs_dir(info, "bus", 1, DF_BUS, DF_ROOT, 0);
    int dsk = devfs_dir(info, "disk", 1, DF_DISK, DF_ROOT, 0);
    devfs_dir(info, "input", 1, DF_INPUT, DF_ROOT, 0);
    int mnt = devfs_dir(info, "mnt", 1, DF_MOUNT, DF_ROOT, 0);
    devfs_dir(info, "net", 1, DF_NET, DF_ROOT, 0);
    devfs_dir(info, "shm", 1, DF_SHM, DF_ROOT, 0);

    devfs_dir(info, "by-uuid", dsk, DF_DISK1, DF_DISK, DF_BY_UUID);
    devfs_dir(info, "by-label", dsk, DF_DISK2, DF_DISK, DF_BY_LABEL);

    devfs_dir(info, "by-uuid", mnt, DF_MOUNT1, DF_MOUNT, DF_BY_UUID);
    devfs_dir(info, "by-label", mnt, DF_MOUNT2, DF_MOUNT, DF_BY_LABEL);

    devfs_dir(info, "pci", bus, DF_CSTM1, DF_BUS, 0);
    devfs_dir(info, "usb", bus, DF_CSTM2, DF_BUS, 0);

    devfs_dev(info, "zero", FL_CHR, DF_ROOT, &devfs_zero_ops);
    devfs_dev(info, "null", FL_CHR, DF_ROOT, &devfs_null_ops);
    devfs_dev(info, "random", FL_CHR, DF_ROOT, &devfs_rand_ops);

    vfs_addfs("devfs", devfs_mount, NULL);

    return vfs_open_inode(DEV_INO);
}

void devfs_sweep()
{
    char tmp[16];
    dfs_info_t *info = DEV_INO->drv_data;
    assert(info->table != NULL && info->table->entries[0].dev == DEV_INO);

    // Each disk with its partitions, and the root at the end
    inode_t *ino;
    while ((ino = devfs_take(NULL, NULL)) != NULL) {
        vfs_inokey(ino, tmp);
        if (!devfs_remove(ino))
            kprintf(KL_ERR, "The device %s is still used\n", tmp);
    }
    vfs_close_inode(DEV_INO);

    dfs_table_t *table = info->table;
    while (table) {
        dfs_table_t *p = table;
        table = table->next;
        kunmap(p, PAGE_SIZE);
    }

    info->table = NULL;
    DEV_INO = NULL;
    vfs_rmfs("devfs");
    mtx_destroy(&info->mutex);
    kfree(info);
}


/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

// Currently in testing

unsigned entrop_k = 0;
unsigned entrop_arr[2];
unsigned entrop_T0 = 0; // time() % 4219;

void vfs_entropy(unsigned value)
{
    unsigned v = (entrop_k++) & 1;
    entrop_arr[v] = value;
    if (v) {
        unsigned T1 = entrop_arr[0] % 2521;
        unsigned T2 = entrop_arr[1] % 2339;

        unsigned S1 = (entrop_T0 * 3257 + T1 * 5023) % 2833;
        unsigned S2 = (entrop_T0 * 4051 + T2 * 4643) % 3923;

        entrop_T0 = (S1 * S2 * 27737 + 11831) % 4219;
        unsigned R0 = (S1 * S2 * 41263 + 11971) % 65729;
        ((void)R0);
        // pipe_write( , &R0, 2, IO_NO_BLOCK);
    }
}
