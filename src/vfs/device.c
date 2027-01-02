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
#include <kora/hmap.h>
#include <kernel/errno.h>
#include <assert.h>
#include <kernel/stdc.h>
#include <kernel/vfs.h>
#include <kernel/errno.h>
#include <stdbool.h>
#include <kernel/errno.h>
#include <limits.h>

vfs_share_t *__vfs_share = NULL;
inode_t *devfs_setup();

void devfs_sweep();
void tmpfs_setup(void);
void tmpfs_sweep(void);
int devfs_code_nodes(size_t start, size_t length);

fs_anchor_t *vfs_init()
{
    assert(__vfs_share == NULL);
    fs_anchor_t *fsanchor = kalloc(sizeof(fs_anchor_t));
    __vfs_share = kalloc(sizeof(vfs_share_t));
    atomic_inc(&__vfs_share->rcu);
    hmp_init(&__vfs_share->fs_hmap, 16);
    mtx_init(&__vfs_share->mount_lock, mtx_plain);

    inode_t *ino = devfs_setup();

    fnode_t *node = kalloc(sizeof(fnode_t));
    mtx_init(&node->mtx, mtx_plain);
    hmp_init(&node->map, 8);
    __vfs_share->root = node;
    node->parent = NULL;
    node->ino = ino;
    node->rcu = 3;
    node->mode = FN_OK;

    __vfs_share->fsanchor = fsanchor;
    fsanchor->root = node;
    fsanchor->pwd = node;
    fsanchor->umask = 022;
    fsanchor->rcu = 1;
    tmpfs_setup();
    return fsanchor;
}

fs_anchor_t *vfs_open_vfs(fs_anchor_t *fsanchor)
{
    atomic_inc(&fsanchor->rcu);
    return fsanchor;
}

fs_anchor_t *vfs_clone_vfs(fs_anchor_t *fsanchor)
{
    fs_anchor_t *cpy = kalloc(sizeof(fs_anchor_t));
    cpy->rcu = 1;
    atomic_inc(&__vfs_share->rcu);
    splock_lock(&fsanchor->lock);
    cpy->root = vfs_open_fnode(fsanchor->root);
    cpy->pwd = vfs_open_fnode(fsanchor->pwd);
    splock_unlock(&fsanchor->lock);
    cpy->umask = fsanchor->umask;
    return cpy;
}

void vfs_close_vfs(fs_anchor_t *fsanchor)
{
    if (atomic_xadd(&fsanchor->rcu, -1) != 1)
        return;

    vfs_close_fnode(fsanchor->pwd);
    vfs_close_fnode(fsanchor->root);
    atomic_dec(&__vfs_share->rcu);
    kfree(fsanchor);
}

static void vfs_umount_all(void)
{
    char tmp[16];
    // The last one first, it might be on a directory of the others
    for (;;) {
        fnode_t *node = ll_last(&__vfs_share->mnt_list, fnode_t, nlru);
        if (node == NULL)
            break;
        kprintf(KL_FSA, "Force unmount of '%s/%s'\n", vfs_inokey(node->parent->ino, tmp), node->name);
        vfs_umount_at(node, NULL, VFS_FORCE);
    }
}

/* Unmount everything before to turn off the computer, there must be no process
 * anymore. Returns the number of volumes which are still used: their driver can't
 * tell on the disk that they are clean. */
int vfs_shutdown(void)
{
    vfs_umount_all();
    vfs_scavenge(0);

    int count = 0;
    splock_lock(&__vfs_share->lock);
    device_t *vol = ll_first(&__vfs_share->dev_list, device_t, node);
    for (; vol != NULL; vol = ll_next(&vol->node, device_t, node)) {
        if (vol->underlying == NULL || vfs_disk_of(vol) != NULL)
            continue;
        kprintf(KL_ERR, "The volume %s is still used\n", vol->devname ? vol->devname : "-");
        count++;
    }
    splock_unlock(&__vfs_share->lock);
    return count;
}

static int vfs_lost_devices(void)
{
    int count = 0;
    splock_lock(&__vfs_share->lock);
    device_t *dev = ll_first(&__vfs_share->dev_list, device_t, node);
    for (; dev != NULL; dev = ll_next(&dev->node, device_t, node)) {
        kprintf(KL_ERR, "The device %d (%s) has %d inode(s) which are still open\n",
                dev->no, dev->devclass ? dev->devclass : "-", dev->rcu);
        count++;
    }
    splock_unlock(&__vfs_share->lock);
    return count;
}

int vfs_sweep(fs_anchor_t *fsanchor)
{
    vfs_close_vfs(fsanchor);
    if (__vfs_share->rcu != 0)
        return -1;

    kprintf(-1, "Destroy all VFS data\n");

    vfs_umount_all();
    devfs_sweep(); // Remove all the devices
    tmpfs_sweep();

    assert(__vfs_share->root->rcu == 1);
    fnode_t *root = __vfs_share->root;
    hmp_destroy(&root->map);
    vfs_close_inode(root->ino);
    kfree(root);

    // Those who still use a device will need this structure to close it
    if (vfs_lost_devices() != 0)
        return -1;
    if (__vfs_share->fs_hmap.count != 0)
        return -1;
    hmp_destroy(&__vfs_share->fs_hmap);
    mtx_destroy(&__vfs_share->mount_lock);
    assert(__vfs_share->rcu == 0);
    kfree(__vfs_share);
    __vfs_share = NULL;
    return 0;
}

/* The operations of the driver can't be used anymore on this device. It's also the
 * case of a partition as soon as its disk is removed. */
bool vfs_is_removed(inode_t *ino)
{
    if (ino->dev->removed != 0)
        return true;
    inode_t *disk = vfs_disk_of(ino->dev);
    return disk != NULL && disk->dev->removed != 0;
}

/* Remove a device, and the partitions of a disk. Their names disappear at once, but
 * their inodes live until the last one who uses them, a file or a volume, closes
 * them: each operation on them gives ENODEV without calling the driver. Only its
 * `close` is called at the end, with what was in progress on another task. */
int vfs_rmdev(const char *name)
{
    return devfs_unregister(name);
}
EXPORT_SYMBOL(vfs_rmdev, 0);

void vfs_addfs(const char *name, fsmount_t mount, fsformat_t format)
{
    fsreg_t *reg = kalloc(sizeof(fsreg_t));
    strncpy(reg->name, name, 16);
    reg->mount = mount;
    reg->format = format;
    splock_lock(&__vfs_share->lock);
    hmp_put(&__vfs_share->fs_hmap, name, strlen(name), reg);
    splock_unlock(&__vfs_share->lock);
}
EXPORT_SYMBOL(vfs_addfs, 0);

void vfs_rmfs(const char *name)
{
    splock_lock(&__vfs_share->lock);
    fsreg_t *fs = hmp_get(&__vfs_share->fs_hmap, name, strlen(name));
    if (fs == NULL) {
        splock_unlock(&__vfs_share->lock);
        return;
    }
    hmp_remove(&__vfs_share->fs_hmap, name, strlen(name));
    splock_unlock(&__vfs_share->lock);
    kfree(fs);
}
EXPORT_SYMBOL(vfs_rmfs, 0);

/* How many references are held on the files of a driver, whose code and data are at
 * those addresses? The names of its devices on `/dev` don't count. */
int vfs_code_users(size_t start, size_t length)
{
    int count = 0;
    vfs_scavenge(0); // The names we have kept
    splock_lock(&__vfs_share->lock);
    device_t *dev = ll_first(&__vfs_share->dev_list, device_t, node);
    for (; dev != NULL; dev = ll_next(&dev->node, device_t, node)) {
        // A partition holds a reference on its disk, which isn't a user by itself
        inode_t *disk = vfs_disk_of(dev);
        if (disk == NULL && (size_t)dev->ops - start >= length)
            continue;
        if (disk != NULL && (size_t)disk->dev->ops - start >= length)
            continue;
        int refs = disk != NULL ? -1 : 0;
        splock_lock(&dev->lock);
        inode_t *ino = bbtree_first(&dev->btree, inode_t, bnode);
        for (; ino != NULL; ino = bbtree_next(&ino->bnode, inode_t, bnode))
            refs += ino->rcu;
        splock_unlock(&dev->lock);
        count += disk != NULL ? refs : MAX(1, refs); // Without any inode, the driver is closing the last one
    }
    splock_unlock(&__vfs_share->lock);
    return count - devfs_code_nodes(start, length);
}

/* With the lock of `__vfs_share`. During the umount, `underlying` might be already
 * closed: it can only be compared. */
static bool vfs_has_volume(inode_t *dev)
{
    device_t *vol = ll_first(&__vfs_share->dev_list, device_t, node);
    while (vol != NULL && (vol->underlying != dev || vfs_disk_of(vol) != NULL))
        vol = ll_next(&vol->node, device_t, node);
    return vol != NULL;
}

/* Is there a file system using this device? Even after the umount, that's the case
 * until its last file is closed. A partition is also used when its disk is, and the
 * other way round. The caller must hold `mount_lock`. */
bool vfs_is_volume(inode_t *dev)
{
    splock_lock(&__vfs_share->lock);
    inode_t *disk = vfs_disk_of(dev->dev);
    bool used = vfs_has_volume(dev) || (disk != NULL && vfs_has_volume(disk));
    device_t *part = ll_first(&__vfs_share->dev_list, device_t, node);
    for (; part != NULL && !used; part = ll_next(&part->node, device_t, node)) {
        if (vfs_disk_of(part) != dev)
            continue;
        splock_lock(&part->lock);
        inode_t *ino = bbtree_first(&part->btree, inode_t, bnode);
        splock_unlock(&part->lock);
        used = ino != NULL && vfs_has_volume(ino);
    }
    splock_unlock(&__vfs_share->lock);
    return used;
}

int vfs_format(const char *name, inode_t *dev, const char *options)
{
    int ret = -1;
    mtx_lock(&__vfs_share->mount_lock); // The driver can't be removed until the end
    splock_lock(&__vfs_share->lock);
    fsreg_t *fs = hmp_get(&__vfs_share->fs_hmap, name, strlen(name));
    splock_unlock(&__vfs_share->lock);
    if (fs == NULL || fs->format == NULL)
        errno = ENOSYS;
    else if (vfs_is_removed(dev))
        errno = ENODEV;
    else if (vfs_is_volume(dev))
        errno = EBUSY;
    else
        ret = fs->format(dev, options);
    if (ret == 0 && dev->type == FL_BLK && vfs_disk_of(dev->dev) == NULL) {
        vfs_rescan_locked(dev); // The table might have been erased
        errno = 0;
    }
    mtx_unlock(&__vfs_share->mount_lock);
    return ret;
}
EXPORT_SYMBOL(vfs_format, 0);




int vfs_chdir(fs_anchor_t *fsanchor, const char *path, user_t *user, bool root)
{
    fnode_t *node = vfs_search(fsanchor, path, user, true, true);
    if (node == NULL)
        return -1;
    inode_t *ino = vfs_inodeof(node);
    int err = 0;
    if (ino == NULL)
        err = ENOENT;
    else if (ino->type != FL_DIR)
        err = ENOTDIR;
    else if (vfs_access(ino, user, VM_EX) != 0)
        err = EACCES;
    vfs_close_inode(ino);
    if (err != 0) {
        vfs_close_fnode(node);
        errno = err;
        return -1;
    }

    fnode_t *pwd = NULL;
    splock_lock(&fsanchor->lock);
    if (root) {
        fnode_t *prev = fsanchor->root;
        fsanchor->root = node;
        node = prev;
        // The working directory must stay below the root
        if (vfs_fnode_bellow(fsanchor->root, fsanchor->pwd) != 0) {
            pwd = fsanchor->pwd;
            fsanchor->pwd = vfs_open_fnode(fsanchor->root);
        }
    } else {
        fnode_t *prev = fsanchor->pwd;
        fsanchor->pwd = node;
        node = prev;
    }
    splock_unlock(&fsanchor->lock);
    vfs_close_fnode(node);
    if (pwd != NULL)
        vfs_close_fnode(pwd);
    errno = 0;
    return 0;
}

/* Copy the target of a symbolic link, return its length */
int vfs_readlink(fs_anchor_t *fsanchor, const char *name, user_t *user, char *buf, int len)
{
    inode_t *ino = vfs_search_ino(fsanchor, name, user, false);
    if (ino == NULL)
        return -1;

    int ret = -1;
    int err = EINVAL;
    if (ino->type == FL_LNK) {
        ret = vfs_readsymlink(ino, buf, len);
        err = errno;
    }
    vfs_close_inode(ino);
    errno = err;
    return ret;
}

/* Write the path of a file, from the root or from the working directory. What is
 * out of the root starts by `:/`. */
int vfs_readpath(fs_anchor_t *fsanchor, const char *name, user_t *user, char *buf, int len, bool relative)
{
    fnode_t *node = vfs_search(fsanchor, name, user, true, true);
    if (node == NULL)
        return -1;

    int max = MIN(len, PAGE_SIZE);
    char *path = kalloc(PAGE_SIZE);
    int pos = max - 1; // Written from the end
    const char *start = "";
    bool fits = max > 0;
    splock_lock(&__vfs_share->fnode_lock); // Files might be renamed
    for (fnode_t *it = node; fits; it = it->parent) {
        if (it == fsanchor->root)
            break;
        if (relative && it == fsanchor->pwd) {
            start = ".";
            break;
        }
        if (it->parent == NULL) {
            start = ":";
            break;
        }
        int lg = strlen(it->name);
        fits = pos > lg;
        if (fits) {
            pos -= lg + 1;
            path[pos] = '/';
            memcpy(&path[pos + 1], it->name, lg);
        }
    }
    splock_unlock(&__vfs_share->fnode_lock);
    vfs_close_fnode(node);

    if (fits && pos == max - 1 && *start != '.') {
        fits = pos-- > 0; // The root itself
        if (fits)
            path[pos] = '/';
    }
    int ret = fits && pos >= (int)strlen(start) ? 0 : -1;
    if (ret == 0) {
        size_t lg = strlen(start);
        memcpy(&path[pos - lg], start, lg);
        memcpy(buf, &path[pos - lg], max - pos + lg);
    }
    kfree(path);
    errno = ret == 0 ? 0 : ERANGE;
    return ret;
}

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

static void vfs_pipe_close(inode_t *ino)
{
    // TODO -- release unique NO
}

ino_ops_t pipe_ino_ops = {
    .read = NULL,
    .close = vfs_pipe_close,
};

inode_t *vfs_pipe()
{
    // TODO -- Assign uniq NO -- Keep one device only -- No need to be use in kmap!
    inode_t *ino = vfs_inode(1, FL_PIPE, NULL, &pipe_ino_ops);
    ino->dev->block = 1;
    return ino;
}
EXPORT_SYMBOL(vfs_pipe, 0);
