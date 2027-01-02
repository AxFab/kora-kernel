#include <kernel/vfs.h>
#include <kernel/errno.h>
#include <kernel/fcntl.h>
#include <limits.h>

fnode_t *vfs_fsnode_from(fnode_t *parent, const char *name)
{
    char tmp[16];
    assert(parent);
    int len = strnlen(name, 256);
    if (len >= 256) {
        errno = ENAMETOOLONG;
        return NULL;
    }
    splock_lock(&__vfs_share->fnode_lock);
    fnode_t *node = hmp_get(&parent->map, name, len);
    if (node == NULL) {
        node = kalloc(sizeof(fnode_t));
        kprintf(KL_FSA, "Alloc new fsnode `%s/%s`\n", vfs_inokey(parent->ino, tmp), name);
        mtx_init(&node->mtx, mtx_plain);
        node->parent = vfs_open_fnode(parent);
        ll_append(&parent->clist, &node->cnode);
        hmp_init(&node->map, 8);
        hmp_put(&parent->map, name, len, node);
        strcpy(node->name, name);
    } else if (node->rcu == 0) {
        ll_remove(&__vfs_share->fnode_llru, &node->nlru);
        kprintf(KL_FSA, "Remove fsnode from LRU `%s/%s`\n", vfs_inokey(parent->ino, tmp), name);
    }

    atomic_inc(&node->rcu);
    splock_unlock(&__vfs_share->fnode_lock);
    return node;
}

/* The nodes which aren't used are kept, those in the list have no reference. The
 * last one must be removed with the lock, or two tasks might add the node twice. */
static void vfs_close_fnode_unlocked(fnode_t *node)
{
    char tmp[16];
    assert(node && node->rcu > 0);
    if (atomic_xadd(&node->rcu, -1) != 1)
        return;
    kprintf(KL_FSA, "Add fsnode to LRU `%s/%s`\n", node->parent ? vfs_inokey(node->parent->ino, tmp) : "", node->name);
    ll_enqueue(&__vfs_share->fnode_llru, &node->nlru);
}

void vfs_close_fnode(fnode_t *node)
{
    splock_lock(&__vfs_share->fnode_lock);
    vfs_close_fnode_unlocked(node);
    splock_unlock(&__vfs_share->fnode_lock);
}

/* End of an operation on a node, the errno of a success is zero */
static int vfs_done(fnode_t *node, inode_t *dir, int ret)
{
    int err = errno;
    vfs_close_inode(dir);
    vfs_close_fnode(node);
    errno = ret == 0 ? 0 : err;
    assert(ret == 0 || errno != 0);
    return ret;
}

/* Destroy a node which has been removed from the list, the lock is released
 * while its inode is closed */
static void vfs_destroy_fnode(fnode_t *node)
{
    char tmp[16];
    fnode_t *parent = node->parent;
    assert(!node->is_mount && node->clist.count_ == 0);
    hmp_remove(&parent->map, node->name, strlen(node->name));
    ll_remove(&parent->clist, &node->cnode);
    kprintf(KL_FSA, "Release fsnode `%s/%s`\n", vfs_inokey(parent->ino, tmp), node->name);
    mtx_destroy(&node->mtx);
    hmp_destroy(&node->map);
    vfs_close_fnode_unlocked(parent);
    inode_t *ino = node->ino;
    kfree(node);

    splock_unlock(&__vfs_share->fnode_lock);
    vfs_close_inode(ino);
    splock_lock(&__vfs_share->fnode_lock);
}

void vfs_scavenge(int max)
{
    if (max <= 0)
        max = INT_MAX;
    assert(can_sleep());
    splock_lock(&__vfs_share->fnode_lock);
    while (max-- > 0) {
        fnode_t *node = ll_dequeue(&__vfs_share->fnode_llru, fnode_t, nlru);
        if (node == NULL)
            break;
        vfs_destroy_fnode(node);
    }
    splock_unlock(&__vfs_share->fnode_lock);
}

/* Forget all the nodes below this one. Return false if some of them are used. */
static bool vfs_scavenge_below(fnode_t *root)
{
    splock_lock(&__vfs_share->fnode_lock);
    fnode_t *node = ll_first(&__vfs_share->fnode_llru, fnode_t, nlru);
    while (node != NULL) {
        if (node == root || vfs_fnode_bellow(root, node) != 0) {
            node = ll_next(&node->nlru, fnode_t, nlru);
            continue;
        }
        ll_remove(&__vfs_share->fnode_llru, &node->nlru);
        vfs_destroy_fnode(node);
        // The list has changed, and the parent may have joined it
        node = ll_first(&__vfs_share->fnode_llru, fnode_t, nlru);
    }
    bool empty = root->clist.count_ == 0;
    splock_unlock(&__vfs_share->fnode_lock);
    return empty;
}

fnode_t *vfs_open_fnode(fnode_t *node)
{
    assert(node);
    atomic_inc(&node->rcu);
    // kprintf(KL_FSA, "Open fsnode `%s/%s` (%d)\n", node->parent ? vfs_inokey(node->parent->ino, tmp) : "", node->name, node->rcu);
    return node;
}

static int vfs_clear_fsnode(fnode_t *node, int mode)
{
    char tmp[16];
    assert(mode != FN_OK);
    assert(node->parent);

    // Assertion mutex is locked !!?
    // mtx_lock(&node->mtx); // TODO -- Keep lock, destroy child later (move list)...
    kprintf(KL_FSA, "Unlink fsnode `%s/%s`\n", vfs_inokey(node->parent->ino, tmp), node->name);
    splock_lock(&node->lock);
    inode_t *ino = node->ino;
    node->ino = NULL;
    node->mode = mode;
    splock_unlock(&node->lock);
    vfs_close_inode(ino);
    // mtx_unlock(&node->mtx);
    return 0;
}

/* Is it the name of a device which has been removed? Another one might use it now. */
static bool vfs_is_stale(fnode_t *node)
{
    splock_lock(&node->lock);
    bool stale = node->mode == FN_OK && vfs_is_removed(node->ino);
    splock_unlock(&node->lock);
    return stale;
}

/* Ask the file system for the file of this node, unless it's already known */
int vfs_lookup(fnode_t *node)
{
    int ret = 0;
    if (vfs_is_stale(node)) {
        mtx_lock(&node->mtx);
        if (vfs_is_stale(node))
            vfs_clear_fsnode(node, FN_EMPTY);
        mtx_unlock(&node->mtx);
    }
    if (node->mode == FN_EMPTY) {
        mtx_lock(&node->mtx);
        inode_t *dir = node->mode == FN_EMPTY ? vfs_inodeof(node->parent) : NULL;
        if (dir != NULL && dir->ops->lookup == NULL) {
            errno = ENOTDIR;
            ret = -1;
        } else if (dir != NULL) {
            errno = 0;
            inode_t *ino = dir->ops->lookup(dir, node->name, NULL);
            if (ino != NULL)
                vfs_resolve(node, ino);
            else if (errno == ENOENT || errno == 0)
                node->mode = FN_NOENTRY;
            else
                ret = -1; // The file might exist, look again the next time
            int err = errno;
            vfs_close_inode(ino);
            errno = err;
        }
        vfs_close_inode(dir);
        mtx_unlock(&node->mtx);
    }
    if (ret == 0 && node->mode != FN_OK) {
        errno = ENOENT;
        ret = -1;
    }
    return ret;
}

/* Open the inode of a node, NULL once the file has been removed */
inode_t *vfs_inodeof(fnode_t *node)
{
    assert(node);
    splock_lock(&node->lock);
    inode_t *ino = node->mode == FN_OK ? vfs_open_inode(node->ino) : NULL;
    splock_unlock(&node->lock);
    if (ino == NULL)
        errno = ENOENT;
    return ino;
}

/* Give an inode to a node, its mutex must be locked */
void vfs_resolve(fnode_t *node, inode_t *ino)
{
    char tmp1[16];
    char tmp2[16];
    assert(node && ino && node->mode != FN_OK);
    assert(ino->rcu > 0);
    splock_lock(&node->lock);
    node->ino = vfs_open_inode(ino);
    node->mode = FN_OK;
    splock_unlock(&node->lock);
    kprintf(KL_FSA, "Resolve fnode `%s/%s` to `%s`\n", vfs_inokey(node->parent->ino, tmp1), node->name, vfs_inokey(ino, tmp2));
}

/* Take a reference on the parent, that one changes if the file is renamed */
fnode_t *vfs_parentof(fnode_t *node)
{
    splock_lock(&__vfs_share->fnode_lock);
    fnode_t *parent = node->parent != NULL ? vfs_open_fnode(node->parent) : NULL;
    splock_unlock(&__vfs_share->fnode_lock);
    return parent;
}

/* Open the directory of a node, to change what it contains */
static inode_t *vfs_open_parent(fnode_t *node, user_t *user)
{
    fnode_t *parent = vfs_parentof(node);
    if (parent == NULL) {
        errno = EBUSY; // The root
        return NULL;
    }
    inode_t *dir = vfs_inodeof(parent);
    vfs_close_fnode(parent);
    if (dir != NULL && dir->type != FL_DIR) {
        vfs_close_inode(dir);
        errno = ENOTDIR; // It has just been replaced
        return NULL;
    }
    if (dir != NULL && dir->dev->flags & FD_RDONLY) {
        vfs_close_inode(dir);
        errno = EROFS;
        return NULL;
    }
    if (dir != NULL && vfs_access(dir, user, VM_WR | VM_EX) != 0) {
        vfs_close_inode(dir);
        errno = EACCES;
        return NULL;
    }
    return dir;
}

int vfs_fnode_bellow(fnode_t *root, fnode_t *dir)
{
    while (dir && dir != root)
        dir = dir->parent;
    return dir == NULL ? -1 : 0;
}

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

int vfs_open_access(int options)
{
    int access = 0;
    if (options & O_RDONLY)
        access = VM_RD;
    if (options & O_WRONLY)
        access = access == 0 ? VM_WR : -1;
    if (options & O_RDWR)
        access = access == 0 ? VM_RD | VM_WR : -1;
    if (access < 0)
        errno = EINVAL;
    else if (access == 0)
        access = VM_RD;
    return access;
}


/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

int vfs_mkdir(fs_anchor_t *fsanchor, const char *name, user_t *user, int mode)
{
    int ret = -1;
    errno = 0;
    fnode_t *node = vfs_search(fsanchor, name, user, false, false);
    if (node == NULL)
        return -1;

    vfs_lookup(node);
    mtx_lock(&node->mtx);
    inode_t *dir = NULL;
    if (node->mode == FN_OK)
        errno = EEXIST;
    else
        dir = vfs_open_parent(node, user);

    if (dir != NULL && dir->ops->mkdir == NULL)
        errno = EPERM;
    else if (dir != NULL) {
        errno = 0;
        assert(can_sleep());
        inode_t *ino = dir->ops->mkdir(dir, node->name, mode & (~fsanchor->umask & 07777), user);
        if (ino != NULL) {
            ret = 0;
            vfs_resolve(node, ino);
            vfs_close_inode(ino);
        }
    }
    mtx_unlock(&node->mtx);
    return vfs_done(node, dir, ret);
}
EXPORT_SYMBOL(vfs_mkdir, 0);

int vfs_rmdir(fs_anchor_t *fsanchor, const char *name, user_t *user)
{
    int ret = -1;
    errno = 0;
    fnode_t *node = vfs_search(fsanchor, name, user, true, false);
    if (node == NULL)
        return -1;

    mtx_lock(&node->mtx);
    inode_t *dir = NULL;
    if (node->mode != FN_OK)
        errno = ENOENT;
    else if (node->is_mount || node->mnt.count_ > 0)
        errno = EBUSY;
    else
        dir = vfs_open_parent(node, user);

    if (dir != NULL && dir->ops->rmdir == NULL)
        errno = EPERM;
    else if (dir != NULL) {
        errno = 0;
        ret = dir->ops->rmdir(dir, node->name);
        if (ret == 0)
            vfs_clear_fsnode(node, FN_NOENTRY);
    }
    mtx_unlock(&node->mtx);
    return vfs_done(node, dir, ret);
}
EXPORT_SYMBOL(vfs_rmdir, 0);

static int vfs_create(fnode_t *node, void *user, int mode)
{
    assert(node != NULL);
    int ret = -1;
    mtx_lock(&node->mtx);
    inode_t *dir = NULL;
    if (node->mode == FN_OK)
        errno = EEXIST;
    else
        dir = vfs_open_parent(node, user);

    if (dir != NULL && dir->ops->create == NULL)
        errno = ENOSYS;
    else if (dir != NULL) {
        errno = 0;
        inode_t *ino = dir->ops->create(dir, node->name, user, mode);
        if (ino != NULL) {
            ret = 0;
            vfs_resolve(node, ino);
            vfs_close_inode(ino);
        }
    }
    mtx_unlock(&node->mtx);
    int err = errno;
    vfs_close_inode(dir);
    errno = err;
    return ret;
}

inode_t *vfs_open(fs_anchor_t *fsanchor, const char *name, user_t *user, int mode, int flags)
{
    int access = vfs_open_access(flags);
    if (access <= 0)
        return NULL;

    errno = 0;
    // With both options the name must be free, even a link can't be there
    bool exclusive = flags & O_CREAT && flags & O_EXCL;
    fnode_t *node = vfs_search(fsanchor, name, user, false, !exclusive && (flags & O_NOFOLLOW) == 0);
    if (node == NULL)
        return NULL;

    bool created = false;
    if (vfs_lookup(node) != 0) {
        if (errno != ENOENT) {
            vfs_close_fnode(node);
            return NULL;
        }
        if (flags & O_CREAT) {
            created = true;
            int ret = vfs_create(node, NULL, mode & (~fsanchor->umask & 0777));
            if (ret != 0) {
                if (unlikely(node->mode == FN_OK)) {
                    if (flags & O_EXCL) {
                        vfs_close_fnode(node);
                        errno = EEXIST;
                        return NULL;
                    }
                    created = false; // Another task did it before
                } else {
                    vfs_close_fnode(node);
                    assert(errno);
                    return NULL;
                }
            }
        } else {
            vfs_close_fnode(node);
            errno = ENOENT;
            return NULL;
        }
    } else if (flags & O_EXCL) {
        vfs_close_fnode(node);
        errno = EEXIST;
        return NULL;
    }

    inode_t *ino = vfs_inodeof(node);
    vfs_close_fnode(node);
    if (ino == NULL) {
        errno = ENOENT;
        return NULL;
    }
    if (ino->type == FL_LNK) {
        vfs_close_inode(ino);
        errno = ELOOP;
        return NULL;
    }
    if (!created && vfs_access(ino, user, access) != 0) {
        vfs_close_inode(ino);
        errno = EACCES;
        return NULL;
    }

    if ((access & VM_WR || flags & O_TRUNC) && ino->dev->flags & FD_RDONLY && (ino->type == FL_REG || ino->type == FL_BLK)) {
        vfs_close_inode(ino);
        errno = EROFS;
        return NULL;
    }

    if (ino->type == FL_DIR && (access & VM_WR || flags & O_TRUNC)) {
        vfs_close_inode(ino);
        errno = EISDIR;
        return NULL;
    }

    // Only a file has a length: `>/dev/null` changes nothing
    if (flags & O_TRUNC && ino->type == FL_REG) {
        if (!created && vfs_access(ino, user, VM_RW) != 0) {
            vfs_close_inode(ino);
            errno = EPERM;
            return NULL;
        }
        if (vfs_truncate(ino, 0) != 0) {
            vfs_close_inode(ino);
            assert(errno);
            return NULL;
        }
    }

    if (ino->ops != NULL && ino->ops->open != NULL) {
        inode_t *file = ino->ops->open(ino);
        vfs_close_inode(ino);
        ino = file;
    }
    return ino;
}
EXPORT_SYMBOL(vfs_open, 0);

int vfs_unlink(fs_anchor_t *fsanchor, const char *name, user_t *user)
{
    int ret = -1;
    errno = 0;
    fnode_t *node = vfs_search(fsanchor, name, user, true, false);
    if (node == NULL)
        return -1;

    mtx_lock(&node->mtx);
    inode_t *dir = NULL;
    if (node->mode != FN_OK)
        errno = ENOENT;
    else if (node->is_mount)
        errno = EBUSY;
    else
        dir = vfs_open_parent(node, user);

    if (dir != NULL && dir->ops->unlink == NULL)
        errno = EPERM;
    else if (dir != NULL) {
        errno = 0;
        ret = dir->ops->unlink(dir, node->name);
        if (ret == 0)
            vfs_clear_fsnode(node, FN_NOENTRY);
    }
    mtx_unlock(&node->mtx);
    return vfs_done(node, dir, ret);
}
EXPORT_SYMBOL(vfs_unlink, 0);

int vfs_link(fs_anchor_t *fsanchor, const char *name, user_t *user, const char *path)
{
    int ret = -1;
    errno = 0;
    inode_t *ino = vfs_search_ino(fsanchor, path, user, true);
    if (ino == NULL)
        return -1;

    fnode_t *node = vfs_search(fsanchor, name, user, false, false);
    if (node == NULL) {
        int err = errno;
        vfs_close_inode(ino);
        errno = err;
        return -1;
    }

    vfs_lookup(node);
    mtx_lock(&node->mtx);
    inode_t *dir = NULL;
    if (ino->type == FL_DIR)
        errno = EPERM;
    else if (node->mode == FN_OK)
        errno = EEXIST;
    else
        dir = vfs_open_parent(node, user);

    if (dir != NULL && dir->ops->link == NULL)
        errno = EPERM;
    else if (dir != NULL && dir->dev != ino->dev)
        errno = EXDEV;
    else if (dir != NULL) {
        errno = 0;
        assert(can_sleep());
        ret = dir->ops->link(dir, node->name, ino);
        if (ret == 0)
            vfs_resolve(node, ino);
    }
    mtx_unlock(&node->mtx);
    int err = errno;
    vfs_close_inode(ino);
    errno = err;
    return vfs_done(node, dir, ret);
}
EXPORT_SYMBOL(vfs_link, 0);

int vfs_symlink(fs_anchor_t *fsanchor, const char *name, user_t *user, const char *path)
{
    int ret = -1;
    errno = 0;
    fnode_t *node = vfs_search(fsanchor, name, user, false, false);
    if (node == NULL)
        return -1;

    vfs_lookup(node);
    mtx_lock(&node->mtx);
    inode_t *dir = NULL;
    if (node->mode == FN_OK)
        errno = EEXIST;
    else
        dir = vfs_open_parent(node, user);

    if (dir != NULL && dir->ops->symlink == NULL)
        errno = EPERM;
    else if (dir != NULL) {
        errno = 0;
        assert(can_sleep());
        inode_t *ino = dir->ops->symlink(dir, node->name, user, path);
        if (ino != NULL) {
            ret = 0;
            vfs_resolve(node, ino);
            vfs_close_inode(ino);
        }
    }
    mtx_unlock(&node->mtx);
    return vfs_done(node, dir, ret);
}
EXPORT_SYMBOL(vfs_symlink, 0);

/* Once a file is moved, its node takes the place of the destination.
 * That way, we keep the nodes of its children and those used as working directory. */
static void vfs_swap_fnode(fnode_t *n1, fnode_t *n2)
{
    char *name = kalloc(256);
    splock_lock(&__vfs_share->fnode_lock);
    fnode_t *parent = n1->parent;
    hmp_remove(&n1->parent->map, n1->name, strlen(n1->name));
    hmp_remove(&n2->parent->map, n2->name, strlen(n2->name));
    ll_remove(&n1->parent->clist, &n1->cnode);
    ll_remove(&n2->parent->clist, &n2->cnode);

    strcpy(name, n1->name);
    strcpy(n1->name, n2->name);
    strcpy(n2->name, name);
    n1->parent = n2->parent;
    n2->parent = parent;

    hmp_put(&n1->parent->map, n1->name, strlen(n1->name), n1);
    hmp_put(&n2->parent->map, n2->name, strlen(n2->name), n2);
    ll_append(&n1->parent->clist, &n1->cnode);
    ll_append(&n2->parent->clist, &n2->cnode);
    splock_unlock(&__vfs_share->fnode_lock);
    kfree(name);
}

/* Is it still this file, on this directory? Once the node is locked, that can't
 * change anymore. */
static bool vfs_is_unchanged(fnode_t *node, inode_t *dir, inode_t *ino)
{
    return !node->is_mount && node->parent->ino == dir && (node->mode == FN_OK ? node->ino : NULL) == ino;
}

/* Returns 1 if another task has changed one of the files in the meantime */
static int vfs_try_rename(fs_anchor_t *fsanchor, const char *src, const char *dest, user_t *user)
{
    int ret = -1;
    errno = 0;
    fnode_t *fsrc = vfs_search(fsanchor, src, user, true, false);
    if (fsrc == NULL)
        return -1;
    fnode_t *fdst = vfs_search(fsanchor, dest, user, false, false);
    if (fdst == NULL)
        return vfs_done(fsrc, NULL, -1);

    inode_t *ino = vfs_inodeof(fsrc);
    inode_t *dir_s = NULL;
    inode_t *dir_d = NULL;
    inode_t *prev = NULL;
    if (ino == NULL)
        goto end;

    // The root and the mount points can't be moved
    if (fsrc->parent == NULL || fdst->parent == NULL || fsrc->is_mount || fdst->is_mount) {
        errno = fsrc == fdst ? 0 : EBUSY;
        ret = fsrc == fdst ? 0 : -1;
        goto end;
    }

    // Look if there is a file to replace, or if it's another link to the same one
    if (vfs_lookup(fdst) == 0)
        prev = vfs_inodeof(fdst);
    if (fdst == fsrc || prev == ino) {
        ret = 0;
        goto end;
    }

    dir_s = vfs_open_parent(fsrc, user);
    dir_d = dir_s != NULL ? vfs_open_parent(fdst, user) : NULL;
    if (dir_d == NULL)
        goto end;
    if (dir_d->ops->rename == NULL) {
        errno = EPERM;
        goto end;
    } else if (dir_s->dev != dir_d->dev || ino->dev != dir_s->dev) {
        errno = EXDEV;
        goto end;
    }

    mtx_lock(&dir_s->dev->dual_lock);
    mtx_lock(&fdst->mtx);
    mtx_lock(&fsrc->mtx);
    assert(can_sleep());
    errno = 0;
    if (!vfs_is_unchanged(fsrc, dir_s, ino) || !vfs_is_unchanged(fdst, dir_d, prev))
        ret = 1;
    else if (ino->type == FL_DIR && vfs_fnode_bellow(fsrc, fdst) == 0)
        errno = EINVAL; // A directory can't be moved into itself
    else
        ret = dir_d->ops->rename(dir_s, fsrc->name, dir_d, fdst->name);
    if (ret == 0) {
        if (fdst->mode == FN_OK)
            vfs_clear_fsnode(fdst, FN_NOENTRY);
        fdst->mode = FN_NOENTRY;
        vfs_swap_fnode(fsrc, fdst);
    }
    mtx_unlock(&fsrc->mtx);
    mtx_unlock(&fdst->mtx);
    mtx_unlock(&dir_s->dev->dual_lock);

end:;
    int err = errno;
    vfs_close_inode(prev);
    vfs_close_inode(ino);
    vfs_close_inode(dir_d);
    vfs_close_inode(dir_s);
    vfs_close_fnode(fdst);
    vfs_close_fnode(fsrc);
    errno = ret >= 0 ? 0 : err;
    assert(ret >= 0 || errno != 0);
    return ret;
}

int vfs_rename(fs_anchor_t *fsanchor, const char *src, const char *dest, user_t *user)
{
    int ret;
    do {
        ret = vfs_try_rename(fsanchor, src, dest, user);
    } while (ret > 0);
    return ret;
}
EXPORT_SYMBOL(vfs_rename, 0);

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

/* Put a file system on a free name. The caller gives its reference on the node,
 * it's released by the umount. */
int vfs_mount_at(fnode_t *node, inode_t *ino)
{
    vfs_lookup(node);
    mtx_lock(&node->mtx);
    if (node->mode != FN_NOENTRY || node->parent == NULL)
        errno = EEXIST;
    else if (ino->type != FL_DIR)
        errno = ENOTDIR;
    else {
        vfs_resolve(node, ino);
        fnode_t *dir = node->parent;
        node->is_mount = true;
        splock_lock(&dir->lock);
        ll_append(&dir->mnt, &node->nmt);
        splock_unlock(&dir->lock);
        splock_lock(&__vfs_share->lock);
        ll_append(&__vfs_share->mnt_list, &node->nlru);
        splock_unlock(&__vfs_share->lock);
        mtx_unlock(&node->mtx);
        kprintf(KL_MSG, "Mount drive \033[35m%s\033[0m (%s) at %s\n", ino->dev->devname ? ino->dev->devname : "-", ino->dev->devclass, node->name);
        errno = 0;
        return 0;
    }
    mtx_unlock(&node->mtx);
    return vfs_done(node, NULL, -1);
}

int vfs_early_mount(inode_t *ino, const char *name)
{
    fnode_t *mnt = vfs_fsnode_from(__vfs_share->fsanchor->root, "mnt");
    if (vfs_lookup(mnt) != 0)
        return vfs_done(mnt, NULL, -1);
    fnode_t *node = vfs_fsnode_from(mnt, name);
    vfs_close_fnode(mnt);
    return vfs_mount_at(node, ino);
}

int vfs_mount(fs_anchor_t *fsanchor, const char *dev, const char *fstype, const char *path, user_t *user, const char *options)
{
    assert(fstype != NULL && path != NULL);
    errno = 0;
    fnode_t *node = vfs_search(fsanchor, path, user, false, false);
    if (node == NULL)
        return -1;

    if (vfs_lookup(node) == 0) {
        errno = EEXIST; // Before we change anything on the device
        return vfs_done(node, NULL, -1);
    }

    inode_t *dev_ino = NULL;
    if (dev != NULL) {
        dev_ino = vfs_search_ino(fsanchor, dev, user, true);
        if (dev_ino == NULL) {
            errno = ENODEV;
            return vfs_done(node, NULL, -1);
        }
    }
    // Two volumes on the same device would overwrite each other
    inode_t *ino = NULL;
    mtx_lock(&__vfs_share->mount_lock); // The driver can't be removed until the end
    splock_lock(&__vfs_share->lock);
    fsreg_t *fs = hmp_get(&__vfs_share->fs_hmap, fstype, strlen(fstype));
    splock_unlock(&__vfs_share->lock);
    if (dev_ino != NULL && vfs_is_volume(dev_ino))
        vfs_scavenge(0); // It might be used by names we have kept
    if (fs == NULL || fs->mount == NULL)
        errno = ENOSYS;
    else if (dev_ino != NULL && vfs_is_removed(dev_ino))
        errno = ENODEV; // Since we have found it
    else if (dev_ino != NULL && vfs_is_volume(dev_ino))
        errno = EBUSY;
    else
        ino = fs->mount(dev_ino, options);
    mtx_unlock(&__vfs_share->mount_lock);
    int err = errno;
    vfs_close_inode(dev_ino);
    if (ino == NULL) {
        errno = err != 0 ? err : EINVAL;
        return vfs_done(node, NULL, -1);
    }

    int ret = vfs_mount_at(node, ino);
    err = errno;
    vfs_close_inode(ino);
    errno = err;
    return ret;
}
EXPORT_SYMBOL(vfs_mount, 0);

/* Remove a file system from the tree. The files which are still open stay valid
 * until they are closed, but nobody can have a working directory below. */
int vfs_umount_at(fnode_t *node, user_t *user, int flags)
{
    (void)user;
    mtx_lock(&node->mtx);
    int err = 0;
    if (!node->is_mount)
        err = EINVAL;
    else if ((!vfs_scavenge_below(node) || node->rcu > 2) && (flags & VFS_FORCE) == 0)
        err = EBUSY; // More than the mount, and the caller
    if (err != 0) {
        mtx_unlock(&node->mtx);
        errno = err;
        return -1;
    }

    fnode_t *dir = node->parent;
    splock_lock(&dir->lock);
    ll_remove(&dir->mnt, &node->nmt);
    splock_unlock(&dir->lock);
    splock_lock(&__vfs_share->lock);
    ll_remove(&__vfs_share->mnt_list, &node->nlru);
    splock_unlock(&__vfs_share->lock);
    node->is_mount = false;
    vfs_clear_fsnode(node, FN_EMPTY);
    vfs_scavenge_below(node); // Another task might have looked for a file
    mtx_unlock(&node->mtx);
    vfs_close_fnode(node);
    errno = 0;
    return 0;
}

int vfs_umount(fs_anchor_t *fsanchor, const char *path, user_t *user, int flags)
{
    errno = 0;
    fnode_t *node = vfs_search(fsanchor, path, user, true, true);
    if (node == NULL)
        return -1;
    inode_t *dir = node->parent != NULL ? vfs_inodeof(node->parent) : NULL;
    int ret = -1;
    if (dir != NULL && vfs_access(dir, user, VM_EX | VM_WR) != 0)
        errno = EACCES;
    else
        ret = vfs_umount_at(node, user, flags & ~VFS_FORCE);
    return vfs_done(node, dir, ret);
}
EXPORT_SYMBOL(vfs_umount, 0);
