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
#include <kernel/memory.h>
#include <kernel/errno.h>


typedef struct pipe pipe_t;

struct pipe {
    char *base;
    char *rpen;
    char *wpen;
    char *end;
    size_t size;
    size_t max_size;
    size_t avail;
    bool hangup; // Nobody writes anymore
    bool broken; // Nobody reads anymore

    mtx_t mutex;
    cnd_t rd_cond;
    cnd_t wr_cond;

    atomic_int readers;
    atomic_int writers;
};

/* Give twice more space to the pipe, its content is moved at the start */
static int pipe_grow(pipe_t *pipe)
{
    size_t size = MIN(pipe->size * 2, pipe->max_size);
    if (size <= pipe->size)
        return -1;
    char *base = kmap(size, NULL, 0, VMA_PIPE | VM_RW);
    if (base == NULL)
        return -1;

    size_t first = MIN(pipe->avail, (size_t)(pipe->end - pipe->rpen));
    memcpy(base, pipe->rpen, first);
    memcpy(base + first, pipe->base, pipe->avail - first);
    kunmap(pipe->base, pipe->size);
    pipe->base = base;
    pipe->size = size;
    pipe->end = base + size;
    pipe->rpen = base;
    pipe->wpen = base + pipe->avail;
    return 0;
}

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

void pipe_hangup(pipe_t *pipe)
{
    mtx_lock(&pipe->mutex);
    pipe->hangup = true;
    cnd_broadcast(&pipe->rd_cond);
    mtx_unlock(&pipe->mutex);
}

/* Without any reader, the ones waiting for some space have to give up */
static void pipe_break(pipe_t *pipe)
{
    mtx_lock(&pipe->mutex);
    pipe->broken = true;
    cnd_broadcast(&pipe->wr_cond);
    mtx_unlock(&pipe->mutex);
}

/* The device is removed: wake up everyone, nothing will come anymore */
void pipe_abort(pipe_t *pipe)
{
    pipe_hangup(pipe);
    pipe_break(pipe);
}

/* An interruption can't wait for the task it has interrupted, so it must give up
 * when the pipe is already in use. */
static int pipe_lock(pipe_t *pipe, int flags)
{
    if ((flags & IO_NOBLOCK) == 0)
        return mtx_lock(&pipe->mutex);
    // The task might be on another processor, then it's done with it very soon
    int tries = 20;
    while (tries-- > 0) {
        if (mtx_trylock(&pipe->mutex) == thrd_success)
            return 0;
    }
    errno = EWOULDBLOCK;
    return -1;
}

/* We can't go on: give what is already done, or an error */
static int pipe_stopped(pipe_t *pipe, int bytes, int err)
{
    mtx_unlock(&pipe->mutex);
    errno = bytes > 0 ? 0 : err;
    return bytes > 0 ? bytes : -1;
}

int pipe_write(inode_t *ino, const char *buf, size_t len, xoff_t off, int flags)
{
    pipe_t *pipe = ino->fl_data;
    (void)off;
    if (pipe->hangup || pipe->broken) {
        errno = EPIPE;
        return -1;
    }
    int bytes = 0;
    if (pipe_lock(pipe, flags) != 0)
        return -1;
    // Without waiting we might be in an interruption, where nothing can be mapped
    if (flags & IO_ATOMIC && flags & IO_NOBLOCK) {
        if (len > pipe->size - pipe->avail) {
            mtx_unlock(&pipe->mutex);
            errno = EWOULDBLOCK;
            return -1;
        }
    } else if (flags & IO_ATOMIC) {
        if (len > pipe->max_size) {
            mtx_unlock(&pipe->mutex);
            errno = E2BIG;
            return -1;
        }
        while (len > pipe->size - pipe->avail && !pipe->broken) {
            if (pipe_grow(pipe) == 0)
                continue;
            if (cnd_wait_intr(&pipe->wr_cond, &pipe->mutex, NULL) == EINTR)
                return pipe_stopped(pipe, 0, EINTR);
        }
    }
    while (len > 0) {
        if (pipe->broken) {
            mtx_unlock(&pipe->mutex);
            errno = bytes > 0 ? 0 : EPIPE;
            return bytes > 0 ? bytes : -1;
        }
        int cap = MIN3(len, (size_t)(pipe->end - pipe->wpen), pipe->size - pipe->avail);
        if (cap == 0) {
            if (flags & IO_NOBLOCK) {
                mtx_unlock(&pipe->mutex);
                errno = bytes > 0 ? 0 : EWOULDBLOCK;
                return bytes > 0 ? bytes : -1;
            }
            if (pipe_grow(pipe) == 0)
                continue;
            cnd_broadcast(&pipe->rd_cond);
            if (cnd_wait_intr(&pipe->wr_cond, &pipe->mutex, NULL) == EINTR)
                return pipe_stopped(pipe, bytes, EINTR);
            continue;
        }
        if (io_copy_in(pipe->wpen, buf, cap, flags) != 0) {
            int err = errno;
            cnd_broadcast(&pipe->rd_cond);
            return pipe_stopped(pipe, bytes, err);
        }
        pipe->wpen += cap;
        pipe->avail += cap;
        len -= cap;
        bytes += cap;
        buf += cap;
        if (pipe->wpen == pipe->end)
            pipe->wpen = pipe->base;
    }
    // cnd_signal(&pipe->rd_cond);
    cnd_broadcast(&pipe->rd_cond);
    mtx_unlock(&pipe->mutex);
    errno = 0;
    return bytes;
}

int pipe_read(inode_t *ino, char *buf, size_t len, xoff_t off, int flags)
{
    pipe_t *pipe = ino->fl_data;
    (void)off;
    int bytes = 0;
    if (pipe_lock(pipe, flags) != 0)
        return -1;
    size_t wanted = flags & IO_ATOMIC ? len : MIN(len, 1);
    if (flags & IO_NOBLOCK && wanted > pipe->avail && !pipe->hangup) {
        mtx_unlock(&pipe->mutex);
        errno = EWOULDBLOCK;
        return -1;
    } else if (flags & IO_ATOMIC) {
        if (len > pipe->max_size) {
            mtx_unlock(&pipe->mutex);
            errno = E2BIG;
            return -1;
        }
        while (len > pipe->avail && !pipe->hangup) {
            if (cnd_wait_intr(&pipe->rd_cond, &pipe->mutex, NULL) == EINTR)
                return pipe_stopped(pipe, 0, EINTR);
        }
    }
    while (len > 0) {
        int cap = MIN3(len, (size_t)(pipe->end - pipe->rpen), pipe->avail);
        if (cap == 0) {
            if (bytes > 0) // TODO -- flags !?
                break;
            if (pipe->hangup && pipe->avail == 0)
                break;
            cnd_broadcast(&pipe->wr_cond);
            if (cnd_wait_intr(&pipe->rd_cond, &pipe->mutex, NULL) == EINTR)
                return pipe_stopped(pipe, bytes, EINTR);
            continue;
        }
        if (io_copy_out(buf, pipe->rpen, cap, flags) != 0) {
            int err = errno; // Nothing is lost, it can be read again
            cnd_broadcast(&pipe->wr_cond);
            return pipe_stopped(pipe, bytes, err);
        }
        pipe->rpen += cap;
        pipe->avail -= cap;
        len -= cap;
        bytes += cap;
        buf += cap;
        if (pipe->rpen == pipe->end)
            pipe->rpen = pipe->base;
    }
    // cnd_signal(&pipe->wr_cond);
    cnd_broadcast(&pipe->wr_cond);
    mtx_unlock(&pipe->mutex);
    errno = 0;
    return bytes;
}

void pipe_usage(inode_t *ino, int flags, int use)
{
    pipe_t *pipe = ino->fl_data;
    if (use > 0) {
        if (flags & VM_RD)
            atomic_inc(&pipe->readers);
        if (flags & VM_WR)
            atomic_inc(&pipe->writers);
    } else {
        if (flags & VM_RD && atomic_xadd(&pipe->readers, -1) == 1)
            pipe_break(pipe);
        if (flags & VM_WR && atomic_xadd(&pipe->writers, -1) == 1)
            pipe_hangup(pipe);
    }
}

void pipe_destroy(inode_t *ino)
{
    pipe_t *pipe = ino->fl_data;
    mtx_destroy(&pipe->mutex);
    cnd_destroy(&pipe->wr_cond);
    cnd_destroy(&pipe->rd_cond);
    kunmap(pipe->base, pipe->size);
    kfree(pipe);
}


/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */


int chr_write(inode_t *ino, const char *buf, size_t len, xoff_t off, int flags)
{
    if (ino->ops->write)
        return ino->ops->write(ino, buf, len, off, flags);
    else
        return pipe_write(ino, buf, len, off, flags);
}

int chr_read(inode_t *ino, char *buf, size_t len, xoff_t off, int flags)
{
    if (ino->ops->read)
        return ino->ops->read(ino, buf, len, off, flags);
    else
        return pipe_read(ino, buf, len, off, flags);
}

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

fl_ops_t pipe_ops = {
    .read = pipe_read,
    .write = pipe_write,
    .usage = pipe_usage,
    .destroy = pipe_destroy,
    .user = true,
};

fl_ops_t chr_ops = {
    .read = chr_read,
    .write = chr_write,
    .destroy = pipe_destroy
};

pipe_t *pipe_create()
{
    pipe_t *pipe = (pipe_t *)kalloc(sizeof(pipe_t));
    pipe->size = PAGE_SIZE; // TODO -- Read config!
    pipe->max_size = 64 * PAGE_SIZE;
    pipe->base = kmap(pipe->size, NULL, 0, VMA_PIPE | VM_RW); // TODO -- find name ?
    pipe->avail = 0;
    pipe->rpen = pipe->base;
    pipe->wpen = pipe->base;
    pipe->end = pipe->base + pipe->size;
    mtx_init(&pipe->mutex, mtx_plain);
    cnd_init(&pipe->wr_cond);
    cnd_init(&pipe->rd_cond);
    return pipe;
}
