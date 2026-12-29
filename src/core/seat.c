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
#include <kernel/seat.h>
#include <kernel/input.h>
#include <kernel/tasks.h>
#include <kernel/memory.h>
#include <kernel/vfs.h>
#include <kernel/errno.h>
#include <limits.h>

#define SEAT_QUEUE 128

typedef struct seat_client seat_client_t;
struct seat_client {
    size_t pid; // Process which opened the seat
    size_t heir; // Process which gets the seat as soon as it opens it
    int files; // Descriptors, the client leaves the seat with the last one
    bool stacked;
    llnode_t node;
    llnode_t stack;

    uint32_t *pixels; // Picture of the client, shared with its mappings
    size_t length;
    bool drawn; // Something has been drawn on the picture

    xtime_t timeout;
    int ticket; // Futex, changed by each event
    int first;
    int count;
    evmsg_t queue[SEAT_QUEUE];
};

/* The mutex is held to change the owner or to use the screen. The lock protects
 * what is used by the interruptions: the owner, the queues and the mouse. */
static struct seat {
    mtx_t mutex;
    splock_t lock;
    inode_t *ino;
    unsigned last_no;
    seat_screen_t *screen;
    llhead_t clients;
    llhead_t stack;
    seat_client_t *owner; // Last one of the stack
    int mouse_x;
    int mouse_y;
    bool mouse_moved;
    uint32_t modifiers; // Keys such as shift, see keymod_t
} seat0;

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */
/* Events */

/* Add an event to a client, the seat must be locked. The oldest one is lost when
 * nobody reads them. */
static void seat_push(seat_client_t *client, int type, uint32_t param1, uint32_t param2)
{
    evmsg_t *msg = NULL;
    if (client->count > 0)
        msg = &client->queue[(client->first + client->count - 1) % SEAT_QUEUE];
    if (msg == NULL || type != GFX_EV_MOUSEMOVE || msg->message != GFX_EV_MOUSEMOVE) {
        if (client->count == SEAT_QUEUE) {
            client->first = (client->first + 1) % SEAT_QUEUE;
            client->count--;
        }
        msg = &client->queue[(client->first + client->count) % SEAT_QUEUE];
        client->count++;
    }
    msg->message = type;
    msg->window = 0;
    msg->param1 = param1;
    msg->param2 = param2;
    client->ticket++;
}

static bool seat_pop(seat_client_t *client, evmsg_t *msg, int *ticket)
{
    splock_lock(&seat0.lock);
    bool found = client->count > 0;
    *ticket = client->ticket;
    if (found) {
        *msg = client->queue[client->first];
        client->first = (client->first + 1) % SEAT_QUEUE;
        client->count--;
    }
    splock_unlock(&seat0.lock);
    return found;
}

/* Send an event to the owner of the seat */
void seat_event(int type, uint32_t param1, uint32_t param2)
{
    splock_lock(&seat0.lock);
    if (type == GFX_EV_KEYDOWN || type == GFX_EV_KEYUP)
        seat0.modifiers = param1 >> 16;
    seat_client_t *owner = seat0.owner;
    if (owner != NULL) {
        seat_push(owner, type, param1, param2);
        // Still locked, the client can't be released
        futex_wake(&owner->ticket, INT_MAX, 0);
    }
    splock_unlock(&seat0.lock);
}
EXPORT_SYMBOL(seat_event, 0);

/* The mouse moved, its position is kept inside of the screen */
void seat_motion(int dx, int dy)
{
    splock_lock(&seat0.lock);
    int width = seat0.screen ? seat0.screen->width : 1;
    int height = seat0.screen ? seat0.screen->height : 1;
    seat0.mouse_x = MIN(width - 1, MAX(0, seat0.mouse_x + dx));
    seat0.mouse_y = MIN(height - 1, MAX(0, seat0.mouse_y + dy));
    seat0.mouse_moved = true;
    uint32_t position = seat0.mouse_x | (seat0.mouse_y << 16);
    splock_unlock(&seat0.lock);
    seat_event(GFX_EV_MOUSEMOVE, position, 0);
}
EXPORT_SYMBOL(seat_motion, 0);

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */
/* Screen and owners, everything here is called with the mutex */

static void seat_paint(seat_client_t *client, int x, int y, int w, int h)
{
    seat_screen_t *screen = seat0.screen;
    if (screen != NULL)
        screen->paint(screen, client != NULL ? client->pixels : NULL, x, y, w, h);
}

/* Show the whole picture of the owner */
static void seat_refresh()
{
    // Until the new owner draws, keep the picture of the previous one
    seat_client_t *owner = seat0.owner;
    if (seat0.screen != NULL && (owner == NULL || owner->drawn))
        seat_paint(owner, 0, 0, seat0.screen->width, seat0.screen->height);
}

/* The stack has changed: tell it to both clients, and show the right picture */
static void seat_switch()
{
    seat_client_t *next = ll_last(&seat0.stack, seat_client_t, stack);
    seat_client_t *prev = seat0.owner;
    if (prev == next)
        return;

    splock_lock(&seat0.lock);
    seat0.owner = next;
    if (prev != NULL) {
        prev->heir = 0;
        seat_push(prev, GFX_EV_SEAT, 0, 0);
        futex_wake(&prev->ticket, INT_MAX, 0);
    }
    if (next != NULL) {
        seat_push(next, GFX_EV_SEAT, 1, seat0.modifiers);
        if (seat0.mouse_moved)
            seat_push(next, GFX_EV_MOUSEMOVE, seat0.mouse_x | (seat0.mouse_y << 16), 0);
        futex_wake(&next->ticket, INT_MAX, 0);
    }
    splock_unlock(&seat0.lock);
    seat_refresh();
}

static void seat_unstack(seat_client_t *client)
{
    if (client->stacked)
        ll_remove(&seat0.stack, &client->stack);
    client->stacked = false;
}

/* Put this client on the top of the stack */
static void seat_enter(seat_client_t *client)
{
    seat_unstack(client);
    ll_append(&seat0.stack, &client->stack);
    client->stacked = true;
    seat_switch();
}

static void seat_leave(seat_client_t *client)
{
    seat_unstack(client);
    seat_switch();
}

static int seat_give(seat_client_t *client, size_t pid)
{
    if (client != seat0.owner) {
        errno = EPERM;
        return -1;
    }
    if (pid == 0 || pid == client->pid) {
        errno = EINVAL;
        return -1;
    }

    seat_client_t *other;
    for ll_each_reverse(&seat0.clients, other, seat_client_t, node) {
        if (other->pid == pid) {
            seat_enter(other);
            return 0;
        }
    }

    if (task_search(pid) == NULL) {
        errno = ESRCH;
        return -1;
    }
    client->heir = pid;
    return 0;
}

static int seat_damage(seat_client_t *client, uint32_t position, uint32_t size)
{
    if (seat0.screen == NULL || client->pixels == NULL) {
        errno = ENODEV;
        return -1;
    }
    int width = seat0.screen->width;
    int height = seat0.screen->height;
    int x = position & 0xffff;
    int y = position >> 16;
    int w = size & 0xffff;
    int h = size >> 16;
    if (x >= width || y >= height) {
        errno = EINVAL;
        return -1;
    }
    w = w == 0 ? width - x : MIN(w, width - x);
    h = h == 0 ? height - y : MIN(h, height - y);

    // The others might draw, that's shown when they get the seat
    bool first = !client->drawn;
    client->drawn = true;
    if (client != seat0.owner)
        return 0;
    if (first)
        seat_refresh();
    else
        seat_paint(client, x, y, w, h);
    return 0;
}

void seat_set_screen(seat_screen_t *screen)
{
    mtx_lock(&seat0.mutex);
    // The pictures of the clients can't be resized
    if (seat0.screen == NULL) {
        splock_lock(&seat0.lock);
        seat0.screen = screen;
        seat0.mouse_x = screen->width / 2;
        seat0.mouse_y = screen->height / 2;
        splock_unlock(&seat0.lock);
        seat_refresh();
    }
    mtx_unlock(&seat0.mutex);
}
EXPORT_SYMBOL(seat_set_screen, 0);

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */
/* Files of the clients */

static int seat_read(inode_t *ino, char *buf, size_t len, xoff_t off, int flags)
{
    (void)off;
    seat_client_t *client = ino->drv_data;
    if (len < sizeof(evmsg_t)) {
        errno = EINVAL;
        return -1;
    }

    evmsg_t msg;
    int ticket;
    xtime_t timeout = client->timeout > 0 ? client->timeout : -1;
    xtime_t limit = timeout > 0 ? clock_read(&__clock, XTIME_CLOCK) + timeout : 0;
    while (!seat_pop(client, &msg, &ticket)) {
        if (flags & IO_NOBLOCK) {
            errno = EWOULDBLOCK;
            return -1;
        }
        int ret = futex_wait(&client->ticket, ticket, timeout, FUTEX_INTR);
        if (ret == ETIMEDOUT || ret == EINTR) {
            errno = ret;
            return -1;
        }
        if (timeout > 0)
            timeout = MAX(0, limit - clock_read(&__clock, XTIME_CLOCK));
    }

    // Give all we have, without any wait
    size_t bytes = 0;
    do {
        memcpy(&buf[bytes], &msg, sizeof(msg));
        bytes += sizeof(msg);
    } while (len - bytes >= sizeof(msg) && seat_pop(client, &msg, &ticket));
    errno = 0;
    return bytes;
}

static int seat_ioctl(inode_t *ino, int cmd, void **params)
{
    int ret = -1;
    seat_client_t *client = ino->drv_data;
    if (cmd == SEAT_DAMAGE && vmsp_check(__current->vmsp, params, 2 * sizeof(void *), VM_RD) != 0)
        return -1;
    // Reading those might be a page fault, do it before the mutex
    size_t param1 = (size_t)params[0];
    size_t param2 = cmd == SEAT_DAMAGE ? (size_t)params[1] : 0;

    mtx_lock(&seat0.mutex);
    switch (cmd) {
    case SEAT_SIZE:
        if (seat0.screen != NULL)
            ret = seat0.screen->width | (seat0.screen->height << 16);
        else
            errno = ENODEV;
        break;
    case SEAT_DAMAGE:
        ret = seat_damage(client, param1, param2);
        break;
    case SEAT_GIVE:
        ret = seat_give(client, param1);
        break;
    case SEAT_LEAVE:
        if (client->stacked) {
            seat_leave(client);
            ret = 0;
        } else
            errno = EPERM;
        break;
    case SEAT_TIMEOUT:
        if ((int)param1 >= 0) {
            client->timeout = MSEC_TO_USEC((xtime_t)param1);
            ret = 0;
        } else
            errno = EINVAL;
        break;
    default:
        errno = EINVAL;
        break;
    }
    mtx_unlock(&seat0.mutex);
    return ret;
}

/* Allocate the picture, all its pages at once as it's used without any fault */
static int seat_picture(seat_client_t *client)
{
    mtx_lock(&seat0.mutex);
    if (client->pixels == NULL && seat0.screen != NULL) {
        size_t length = ALIGN_UP(seat0.screen->width * seat0.screen->height * 4, PAGE_SIZE);
        uint32_t *pixels = kmap(length, NULL, 0, VM_RW);
        if (pixels != NULL) {
            memset(pixels, 0, length);
            client->length = length;
            atomic_barrier();
            client->pixels = pixels;
        }
    }
    mtx_unlock(&seat0.mutex);
    return client->pixels != NULL ? 0 : -1;
}

static page_t seat_fetch(inode_t *ino, xoff_t off, bool blocking)
{
    seat_client_t *client = ino->drv_data;
    if (client->pixels == NULL && (!blocking || seat_picture(client) != 0))
        return 0;
    if (off < 0 || off >= (xoff_t)client->length)
        return 0;
    volatile char *ptr = (char *)client->pixels + (size_t)off;
    (void)*ptr; // The page table might be missing on this memory space
    return mmu_read((size_t)ptr);
}

/* The pages are released with the client, once all is unmapped */
static int seat_release(inode_t *ino, xoff_t off, page_t pg, bool dirty)
{
    (void)ino;
    (void)off;
    (void)pg;
    (void)dirty;
    return 0;
}

static void seat_usage(inode_t *ino, int flags, int use)
{
    (void)flags;
    seat_client_t *client = ino->drv_data;
    mtx_lock(&seat0.mutex);
    client->files += use;
    if (use > 0 && client->files == use) {
        ll_append(&seat0.clients, &client->node);
        seat_client_t *owner = seat0.owner;
        if (owner == NULL || (owner->heir != 0 && owner->heir == client->pid))
            seat_enter(client);
    } else if (client->files == 0) {
        ll_remove(&seat0.clients, &client->node);
        seat_leave(client);
    }
    mtx_unlock(&seat0.mutex);
}

static void seat_destroy(inode_t *ino)
{
    seat_client_t *client = ino->drv_data;
    if (client->pixels != NULL)
        kunmap(client->pixels, client->length);
    kfree(client);
}

static fl_ops_t seat_client_fops = {
    .read = seat_read,
    .usage = seat_usage,
    .destroy = seat_destroy,
};

static ino_ops_t seat_client_ops = {
    .ioctl = seat_ioctl,
    .fetch = seat_fetch,
    .release = seat_release,
};

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */
/* Device */

/* Each open of the device gives a new client */
static inode_t *seat_open(inode_t *ino)
{
    // Threads are known by their process
    task_t *task = __current;
    while (task->is_thread && task->parent != NULL)
        task = task->parent;

    seat_client_t *client = kalloc(sizeof(seat_client_t));
    client->pid = task->pid;

    mtx_lock(&seat0.mutex);
    unsigned no = ++seat0.last_no;
    mtx_unlock(&seat0.mutex);
    inode_t *file = vfs_inode(no, FL_FRM, ino->dev, &seat_client_ops);
    file->mode = ino->mode;
    file->fops = &seat_client_fops;
    file->drv_data = client;
    return file;
}

static ino_ops_t seat_ops = {
    .open = seat_open,
};

void seat_setup()
{
    mtx_init(&seat0.mutex, mtx_plain);
    splock_init(&seat0.lock);
    llist_init(&seat0.clients);
    llist_init(&seat0.stack);
    seat0.last_no = 1;
    seat0.ino = vfs_inode(1, FL_FRM, NULL, &seat_ops);
    seat0.ino->dev->devclass = kstrdup("Seat");
    vfs_mkdev(seat0.ino, "seat0");
}
