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
#include <kora/splock.h>
#include <kora/bbtree.h>
#include <kernel/tasks.h>
#include <kernel/errno.h>

struct streamset {
    splock_t lock;
    bbtree_t tree;
    atomic_int rcu;
};

typedef struct fstream resx_t;
struct fstream
{
    void *data;
    int type;
    bbnode_t node;
    void(*close)(void *);
};

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */


static void resx_insert(streamset_t *strms, resx_t *resx, int handle, int type, void *data, void(*close)(void *))
{
    resx->node.value = handle;
    resx->type = type;
    resx->data = data;
    resx->close = close;
    bbtree_insert(&strms->tree, &resx->node);
}

/* Give the first free handle, from this one. The resource is closed if there are
 * too many of them. */
int resx_put_from(streamset_t *strms, int first, int type, void *data, void(*close)(void *))
{
    resx_t *resx = kalloc(sizeof(resx_t));
    splock_lock(&strms->lock);
    int handle = first;
    while (handle < RESX_MAX && bbtree_search_eq(&strms->tree, handle, resx_t, node) != NULL)
        handle++;
    if (handle >= RESX_MAX) {
        splock_unlock(&strms->lock);
        kfree(resx);
        if (close)
            close(data);
        errno = EMFILE;
        return -1;
    }
    resx_insert(strms, resx, handle, type, data, close);
    splock_unlock(&strms->lock);
    return handle;
}

/* The new handle is the first one which is free */
int resx_put(streamset_t *strms, int type, void *data, void(*close)(void *))
{
    return resx_put_from(strms, 0, type, data, close);
}

int resx_put_at(streamset_t *strms, int handle, int type, void *data, void(*close)(void *))
{
    resx_t *resx = kalloc(sizeof(resx_t));
    splock_lock(&strms->lock);
    resx_t *previous = bbtree_search_eq(&strms->tree, handle, resx_t, node);
    if (previous != NULL)
        bbtree_remove(&strms->tree, handle);
    resx_insert(strms, resx, handle, type, data, close);
    splock_unlock(&strms->lock);
    if (previous != NULL) {
        if (previous->close)
            previous->close(previous->data);
        kfree(previous);
    }
    return handle;
}

/* Get a resource with a new reference, taken before another thread can close it */
void *resx_open(streamset_t *strms, int type, int handle, void *(*open)(void *))
{
    void *data = NULL;
    splock_lock(&strms->lock);
    resx_t *resx = bbtree_search_eq(&strms->tree, handle, resx_t, node);
    if (resx != NULL && resx->type == type)
        data = open(resx->data);
    splock_unlock(&strms->lock);
    if (data == NULL)
        errno = EBADF;
    return data;
}

int resx_remove(streamset_t *strms, int handle)
{
    splock_lock(&strms->lock);
    resx_t *resx = bbtree_search_eq(&strms->tree, handle, resx_t, node);
    if (resx != NULL)
        bbtree_remove(&strms->tree, resx->node.value);
    splock_unlock(&strms->lock);
    if (resx != NULL) {
        if (resx->close)
            resx->close(resx->data);
        kfree(resx);
    }
    return resx != NULL ? 0 : -1;
}

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

streamset_t *stream_create_set()
{
    streamset_t *strms = kalloc(sizeof(streamset_t));
    splock_init(&strms->lock);
    bbtree_init(&strms->tree);
    strms->rcu = 1;
    return strms;
}

streamset_t *stream_open_set(streamset_t *strms)
{
    atomic_inc(&strms->rcu);
    return strms;
}

void stream_close_set(streamset_t *strms)
{
    if (atomic_xadd(&strms->rcu, -1) > 1)
        return;

    while (strms->tree.count_ > 0) {
        resx_t *resx = bbtree_first(&strms->tree, resx_t, node);
        bbtree_remove(&strms->tree, resx->node.value);
        if (resx->close)
            resx->close(resx->data);
        kfree(resx);
    }
    kfree(strms);
}

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

file_t *file_from_inode(inode_t *ino, int flags)
{
    file_t *file = kalloc(sizeof(file_t));
    file->ino = vfs_open_inode(ino);
    file->off = 0;
    file->oflags = flags & (VM_RW);
    file->append = false;
    file->refs = 1;
    file->uses = 1;
    vfs_usage(ino, file->oflags, 1);
    return file;
}

/* Share a file, with its position */
file_t *file_open(file_t *file)
{
    atomic_inc(&file->refs);
    return file;
}

/* The other side of a pipe, or our own threads, are told about it at once */
void file_close(file_t *file)
{
    if (atomic_xadd(&file->refs, -1) != 1)
        return;
    vfs_usage(file->ino, file->oflags, -1);
    // if (flags & O_CLOSE_EXEC)
    file_release(file);
}

static void *file_hold(void *data)
{
    file_t *file = data;
    atomic_inc(&file->uses);
    return file;
}

file_t *file_use(streamset_t *strms, int fd)
{
    return resx_open(strms, RESX_FILE, fd, file_hold);
}

void file_release(file_t *file)
{
    if (atomic_xadd(&file->uses, -1) != 1)
        return;
    vfs_close_inode(file->ino);
    kfree(file);
}
