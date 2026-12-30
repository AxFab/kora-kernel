#include <kernel/vfs.h>
#include <kernel/errno.h>

void vfs_createfile(inode_t *ino);


/* An inode must be created by the driver using a call to `vfs_inode()' */
inode_t *vfs_inode(unsigned no, ftype_t type, device_t *device, const ino_ops_t *ops)
{
    char tmp[16];
    if (device == NULL) {
        device = kalloc(sizeof(device_t));
        // TODO -- Give UniqueID / Register on
        device->no = atomic_xadd(&__vfs_share->dev_no, 1);
        device->ops = ops;
        splock_lock(&__vfs_share->lock);
        ll_append(&__vfs_share->dev_list, &device->node);
        splock_unlock(&__vfs_share->lock);
        kprintf(KL_FSA, "Alloc new device `%d`\n", device->no);
        bbtree_init(&device->btree);
        //hmp_init(&device->map, 16);
        mtx_init(&device->dual_lock, mtx_plain);
    }

    splock_lock(&device->lock);
    inode_t *inode = bbtree_search_eq(&device->btree, no, inode_t, bnode);
    if (inode != NULL) {
        assert(inode->no == no && inode->type == type);
        inode = vfs_open_inode(inode);
        splock_unlock(&device->lock);
        return inode;
    }

    inode = (inode_t *)kalloc(sizeof(inode_t));
    inode->no = no;
    inode->type = type;
    inode->dev = device;
    inode->ops = ops;
    inode->rcu = 1;
    atomic_inc(&__vfs_share->inode_refs);
    kprintf(KL_FSA, "Alloc new inode `%s`\n", vfs_inokey(inode, tmp));
    vfs_createfile(inode);
    atomic_inc(&device->rcu);

    inode->bnode.value = no;
    bbtree_insert(&device->btree, &inode->bnode);
    splock_unlock(&device->lock);
    return inode;
}
EXPORT_SYMBOL(vfs_inode, 0);

inode_t *vfs_open_inode(inode_t *ino)
{
    char tmp[16];
    assert(ino);
    atomic_inc(&ino->rcu);
    atomic_inc(&__vfs_share->inode_refs);
    // if (ino->type == FL_BLK || ino->type == FL_CHR || ino->dev->no == 1)
    kprintf(KL_FSA, "Open inode `%s` (%d)\n", vfs_inokey(ino, tmp), ino->rcu);
    return ino;
}
EXPORT_SYMBOL(vfs_open_inode, 0);

void vfs_close_inode(inode_t *ino)
{
    char tmp[16];
    if (ino == NULL)
        return;

    assert(can_sleep());
    device_t *device = ino->dev;
    splock_lock(&device->lock);
    // if (ino->type == FL_BLK || ino->type == FL_CHR || ino->dev->no == 1)
    kprintf(KL_FSA, "Close inode `%s` (%d)\n", vfs_inokey(ino, tmp), ino->rcu - 1);
    atomic_dec(&__vfs_share->inode_refs);
    if (atomic_xadd(&ino->rcu, -1) != 1) {
        splock_unlock(&device->lock);
        return;
    }

    kprintf(KL_FSA, "Release inode `%s`\n", vfs_inokey(ino, tmp));
    bbtree_remove(&device->btree, ino->bnode.value);
    splock_unlock(&device->lock);

    if (ino->fops && ino->fops->destroy)
        ino->fops->destroy(ino);

    if (ino->ops->close)
        ino->ops->close(ino);

    kfree(ino);

    if (atomic_xadd(&device->rcu, -1) != 1)
        return;

    if (device->devclass)
        kfree(device->devclass);
    if (device->devname)
        kfree(device->devname);
    if (device->model)
        kfree(device->model);
    if (device->vendor)
        kfree(device->vendor);
    splock_lock(&__vfs_share->lock);
    ll_remove(&__vfs_share->dev_list, &device->node);
    splock_unlock(&__vfs_share->lock);
    kprintf(KL_FSA, "Release device `%d`\n", device->no);
    kfree(device);
}
EXPORT_SYMBOL(vfs_close_inode, 0);

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */


/* Find a file to change its properties. Those of a mounted file system, or of the
 * root, don't belong to the directory which contains them. */
static inode_t *vfs_open_change(fs_anchor_t *fsanchor, const char *name, user_t *user, inode_t **pdir)
{
    fnode_t *node = vfs_search(fsanchor, name, user, true, true);
    if (node == NULL)
        return NULL;
    inode_t *ino = vfs_inodeof(node);
    fnode_t *parent = vfs_parentof(node);
    inode_t *dir = ino == NULL ? NULL : parent == NULL ? vfs_open_inode(ino) : vfs_inodeof(parent);
    if (parent != NULL)
        vfs_close_fnode(parent);
    vfs_close_fnode(node);
    if (dir != NULL && dir->dev != ino->dev) {
        vfs_close_inode(dir);
        dir = vfs_open_inode(ino);
    }

    int err = 0;
    if (dir == NULL)
        err = ENOENT;
    else if (ino->dev->flags & FD_RDONLY)
        err = EROFS;
    else if (vfs_access(dir, user, VM_WR) != 0)
        err = EACCES;
    if (err != 0) {
        vfs_close_inode(dir);
        vfs_close_inode(ino);
        errno = err;
        return NULL;
    }
    *pdir = dir;
    assert(can_sleep());
    return ino;
}

static int vfs_close_change(inode_t *ino, inode_t *dir, int ret)
{
    int err = errno;
    vfs_close_inode(dir);
    vfs_close_inode(ino);
    errno = ret == 0 ? 0 : err;
    assert(ret == 0 || errno != 0);
    return ret;
}

int vfs_chmod(fs_anchor_t *fsanchor, const char *name, user_t *user, int mode)
{
    inode_t *dir;
    inode_t *ino = vfs_open_change(fsanchor, name, user, &dir);
    if (ino == NULL)
        return -1;
    errno = EPERM;
    int ret = dir->ops->chmod != NULL ? dir->ops->chmod(ino, mode) : -1;
    return vfs_close_change(ino, dir, ret);
}
EXPORT_SYMBOL(vfs_chmod, 0);

int vfs_chown(fs_anchor_t *fsanchor, const char *name, user_t *user, user_t *nacl)
{
    inode_t *dir;
    inode_t *ino = vfs_open_change(fsanchor, name, user, &dir);
    if (ino == NULL)
        return -1;
    errno = EPERM;
    int ret = dir->ops->chown != NULL ? dir->ops->chown(ino, nacl) : -1;
    return vfs_close_change(ino, dir, ret);
}
EXPORT_SYMBOL(vfs_chown, 0);

int vfs_utimes(fs_anchor_t *fsanchor, const char *name, user_t *user, xtime_t time, int flags)
{
    inode_t *dir;
    inode_t *ino = vfs_open_change(fsanchor, name, user, &dir);
    if (ino == NULL)
        return -1;
    errno = EPERM;
    int ret = dir->ops->utimes != NULL ? dir->ops->utimes(ino, time, flags) : -1;
    return vfs_close_change(ino, dir, ret);
}
EXPORT_SYMBOL(vfs_utimes, 0);


/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

int vfs_readsymlink(inode_t *ino, char *buf, int len)
{
    assert(len > 0);
    if (ino->ops->readlink == NULL) {
        errno = EPERM;
        return -1;
    }

    return ino->ops->readlink(ino, buf, len);
}

int vfs_access(inode_t *ino, user_t *user, int flags)
{
    int us = 2;
    int md = ino->mode >> (us * 3);
    if ((md & flags) == flags)
        return 0;
    errno = EACCES;
    return -1;
}
EXPORT_SYMBOL(vfs_access, 0);


void vfs_usage(inode_t *ino, int access, int count)
{
    if (ino->fops && ino->fops->usage != NULL)
        ino->fops->usage(ino, access, count);
}
EXPORT_SYMBOL(vfs_usage, 0);
