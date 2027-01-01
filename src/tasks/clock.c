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
#include <kora/splock.h>
#include <kora/llist.h>
#include <kora/bbtree.h>
#include <string.h>
#include <time.h>
#include <kernel/tasks.h>
#include <kernel/input.h>
#include <kernel/irq.h>

typedef struct ftx ftx_t;

/* The tasks waiting on the same address, that exists as long as there is one */
struct ftx {
    bbnode_t bnode;
    bbtree_t *tree;
    llhead_t queue; // By order of arrival
};

/* Time between two updates of the clock */
#define CLOCK_TICK 10000

/* All timers and all futexes are protected by `__clock.lock` */
masterclock_t __clock;

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

/* Ask to be called later. The clock must be locked.
 * Zero, a negative or an endless delay doesn't use any timer. */
static void advent_register(masterclock_t *clock, advent_t *advent, xtime_t timeout)
{
    assert(splock_locked(&clock->lock));
    assert(__current != NULL);
    advent->task = __current;
    advent->until = 0;
    if (timeout <= 0)
        return;

    // The current tick already started, so it can't count
    xtime_t until = (xtime_t)((uint64_t)clock->monotonic + CLOCK_TICK + (uint64_t)timeout);
    if (until < clock->monotonic)
        return;
    advent->until = until;
    if (clock->next_advent == 0 || until < clock->next_advent)
        clock->next_advent = until;
    ll_append(&clock->list, &advent->tm_node);
}

static void advent_unregister(masterclock_t *clock, advent_t *advent)
{
    assert(splock_locked(&clock->lock));
    if (advent->until != 0) {
        ll_remove(&clock->list, &advent->tm_node);
        advent->until = 0;
    }
}

/* Wake up the task. Once the clock is unlocked, `advent` can't be used anymore */
static void advent_wake_task(masterclock_t *clock, advent_t *advent)
{
    advent_unregister(clock, advent);
    scheduler_add(&__scheduler, advent->task);
}

/* Block the current task until the delay, or a call to advent_resume_task() */
void advent_pause_task(masterclock_t *clock, advent_t *advent, xtime_t timeout, bool intr)
{
    assert(can_sleep());
    splock_lock(&clock->lock);
    advent_register(clock, advent, timeout);
    splock_unlock(&clock->lock);
    task_pause(intr);
    assert(can_sleep());
#ifdef KORA_KRN
    // Someone else might have woken us up
    splock_lock(&clock->lock);
    advent_unregister(clock, advent);
    splock_unlock(&clock->lock);
    scheduler_awake();
#endif
}

void advent_resume_task(masterclock_t *clock, advent_t *advent)
{
    splock_lock(&clock->lock);
    advent_wake_task(clock, advent);
    splock_unlock(&clock->lock);
}

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

/* A futex is known by its address, on the memory space of the process or on the
 * kernel. If it's on a shared mapping, that's the physical address. */
static int futex_resolve(int *addr, bbtree_t **tree, size_t *key)
{
    vmsp_t *vmsp = __current != NULL ? __current->vmsp : NULL;
    *key = (size_t)addr;
    *tree = &__clock.tree;
    if (vmsp == NULL || *key < vmsp->lower_bound || *key >= vmsp->upper_bound)
        return 0;

    *tree = &vmsp->futexes;
    if (!vmsp_is_shared(vmsp, *key))
        return 0;

    size_t page = mmu_read(*key);
    if (page == 0)
        return EFAULT;
    *tree = &__clock.shared;
    *key = page | (*key & (PAGE_SIZE - 1));
    return 0;
}

/* Read the value of a futex, once the clock is locked. We can't wait for the page
 * there, so it might fail even with a good address. */
static int futex_load(int *addr, int *value)
{
    vmsp_t *vmsp = __current != NULL ? __current->vmsp : NULL;
    if (vmsp != NULL && (size_t)addr >= vmsp->lower_bound && (size_t)addr < vmsp->upper_bound)
        return copy_from_user(value, addr, sizeof(int));
    *value = *(volatile int *)addr;
    return 0;
}

static ftx_t *futex_open(bbtree_t *tree, size_t key)
{
    ftx_t *futex = bbtree_search_eq(tree, key, ftx_t, bnode);
    if (futex != NULL)
        return futex;
    futex = kalloc(sizeof(ftx_t));
    futex->bnode.value = key;
    futex->tree = tree;
    llist_init(&futex->queue);
    bbtree_insert(tree, &futex->bnode);
    return futex;
}

/* The task doesn't wait on this futex anymore */
static void futex_leave(advent_t *advent)
{
    ftx_t *futex = advent->object;
    if (futex == NULL)
        return;
    advent->object = NULL;
    ll_remove(&futex->queue, &advent->node);
    if (futex->queue.count_ == 0) {
        bbtree_remove(futex->tree, futex->bnode.value);
        kfree(futex);
    }
}

static void futex_wake_advent(masterclock_t *clock, advent_t *advent)
{
    futex_leave(advent);
    advent_wake_task(clock, advent);
}

/* Block the current task while the value at this address is `val`. A negative
 * timeout is endless. Returns zero, or the code of an error: EAGAIN if the value
 * is not the same, ETIMEDOUT, or EINTR for a signal with FUTEX_INTR. The task might
 * be awake without any reason. */
int futex_wait(int *addr, int val, xtime_t timeout, int flags)
{
    size_t key;
    bbtree_t *tree;
    int value;
    assert(can_sleep());
    advent_t advent;
    memset(&advent, 0, sizeof(advent));
    advent.wake = futex_wake_advent;

    int ret = futex_resolve(addr, &tree, &key);
    if (ret != 0)
        return ret;
    splock_lock(&__clock.lock);
    while (futex_load(addr, &value) != 0) {
        // Load the page without the lock, or give up if it doesn't exist anymore
        splock_unlock(&__clock.lock);
        if (copy_from_user(&value, addr, sizeof(int)) != 0)
            return errno;
        ret = futex_resolve(addr, &tree, &key);
        if (ret != 0)
            return ret;
        splock_lock(&__clock.lock);
    }

    if (value != val)
        ret = EAGAIN;
    else if (timeout == 0)
        ret = ETIMEDOUT;
    if (ret != 0) {
        splock_unlock(&__clock.lock);
        return ret;
    }

    ftx_t *futex = futex_open(tree, key);
    advent.object = futex;
    ll_append(&futex->queue, &advent.node);
    advent_register(&__clock, &advent, timeout);
    splock_unlock(&__clock.lock);
    bool pending = task_pause(flags & FUTEX_INTR);

    // Nothing remains here, unless someone else woke us up
    splock_lock(&__clock.lock);
    bool interrupted = pending && advent.object != NULL;
    futex_leave(&advent);
    advent_unregister(&__clock, &advent);
    splock_unlock(&__clock.lock);
    scheduler_awake();
    return advent.did_timeout ? ETIMEDOUT : interrupted ? EINTR : 0;
}

/* Wake up to `val` tasks, then move up to `val2` others to the second futex.
 * Returns the number of tasks which are awake, or -1 with errno. */
int futex_requeue(int *addr, int val, int val2, int *addr2, int flags)
{
    (void)flags;
    int count = 0;
    size_t key, key2;
    bbtree_t *tree, *tree2 = NULL;
    int ret = futex_resolve(addr, &tree, &key);
    if (ret == 0 && addr2 != NULL && val2 > 0)
        ret = futex_resolve(addr2, &tree2, &key2);
    if (ret != 0) {
        errno = ret;
        return -1;
    }

    splock_lock(&__clock.lock);
    ftx_t *origin = bbtree_search_eq(tree, key, ftx_t, bnode);
    int waiters = origin != NULL ? origin->queue.count_ : 0;
    while (waiters > 0 && val-- > 0) {
        futex_wake_advent(&__clock, ll_first(&origin->queue, advent_t, node));
        waiters--;
        count++;
    }

    if (tree2 != NULL && waiters > 0 && (tree != tree2 || key != key2)) {
        ftx_t *target = futex_open(tree2, key2);
        while (waiters-- > 0 && val2-- > 0) {
            advent_t *advent = ll_first(&origin->queue, advent_t, node);
            futex_leave(advent);
            advent->object = target;
            ll_append(&target->queue, &advent->node);
        }
    }
    splock_unlock(&__clock.lock);
    return count;
}

int futex_wake(int *addr, int val, int flags)
{
    return futex_requeue(addr, val, 0, NULL, flags);
}


/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

static void itimer_wake_advent(masterclock_t *clock, advent_t *advent)
{
    evmsg_t msg;
    memset(&msg, 0, sizeof(evmsg_t));
    msg.message = GFX_EV_TIMER;
    inode_t *ino = advent->object;

    // This might wake up a task, which needs the lock
    splock_unlock(&clock->lock);
    vfs_write(ino, (void *)&msg, sizeof(msg), 0, IO_ATOMIC | IO_NOBLOCK);
    if (advent->repeat == 0) {
        vfs_close_inode(ino);
        kfree(advent);
    }
    splock_lock(&clock->lock);
}

/* Send a message to this inode after a delay, then at each interval. Without any
 * interval it's sent only once, without any delay it starts by the interval. */
void itimer_create(inode_t *ino, long delay, long interval)
{
    interval = MAX(0, interval);
    if (delay <= 0)
        delay = interval;
    if (delay <= 0)
        return;

    advent_t *advent = kalloc(sizeof(advent_t));
    advent->object = vfs_open_inode(ino);
    advent->wake = itimer_wake_advent;
    advent->repeat = interval;

    splock_lock(&__clock.lock);
    advent_register(&__clock, advent, delay);
    splock_unlock(&__clock.lock);
}

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

/* Start a timer again, or only stop it without any delay. Returns the time which was
 * left, or zero. Its function `wake` must be set before. */
xtime_t advent_alarm(advent_t *advent, xtime_t delay)
{
    splock_lock(&__clock.lock);
    // Without the tick added by advent_register()
    xtime_t rest = advent->until != 0 ? MAX(1, advent->until - __clock.monotonic - CLOCK_TICK) : 0;
    advent_unregister(&__clock, advent);
    if (delay > 0)
        advent_register(&__clock, advent, delay);
    splock_unlock(&__clock.lock);
    return rest;
}

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

/* The clock is updated by an interruption, and a 32 bits cpu needs two reads */
static xtime_t clock_load(const xtime_t *time)
{
    xtime_t value;
    do {
        value = *(const volatile xtime_t *)time;
    } while (value != *(const volatile xtime_t *)time);
    return value;
}

static xtime_t sleep_until(xtime_t timeout, bool intr)
{
    if (timeout <= 0) {
        scheduler_switch(TS_READY);
        return 0;
    }
    advent_t advent;
    memset(&advent, 0, sizeof(advent));
    advent.wake = advent_wake_task;
    xtime_t start = clock_load(&__clock.monotonic);
    advent_pause_task(&__clock, &advent, timeout, intr);
    if (advent.did_timeout)
        return 0;
    xtime_t elapsed = clock_load(&__clock.monotonic) - start;
    return MAX(0, timeout - elapsed);
}

/* Block the current task, returns the remaining time if it's awake before */
xtime_t sleep_timer(xtime_t timeout)
{
    return sleep_until(timeout, false);
}

/* The same, but a signal also wakes it up */
xtime_t sleep_timer_intr(xtime_t timeout)
{
    return sleep_until(timeout, true);
}

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

masterclock_t *clock_init(xtime_t now)
{
    // masterclock_t*clock = kalloc(sizeof(masterclock_t));
    splock_init(&__clock.lock);
    bbtree_init(&__clock.tree);
    bbtree_init(&__clock.shared);
    llist_init(&__clock.list);
    __clock.wall = now;

    return &__clock;
}

void clock_adjtime(masterclock_t *clock, xtime_t now)
{
    xtime_t diff = now - clock->wall;
    clock->wall = now;
    clock->boot += diff;
    // TODO -- Use adjustement algorithm
}

xtime_t clock_read(masterclock_t *clock, xtime_name_t name)
{
    switch (name) {
    case XTIME_CLOCK:
    case XTIME_UTC:
    case XTIME_LOCAL: // There is no time zone in the kernel
        return clock_load(&clock->wall);
    case XTIME_MONOTONIC:
    case XTIME_UPTIME:
        return clock_load(&clock->monotonic);
    default:
        return 0;
    }
}

/* Find a timer to run now, or update the time of the next one */
static advent_t *clock_expired(masterclock_t *clock)
{
    advent_t *advent;
    xtime_t next = 0;
    for ll_each(&clock->list, advent, advent_t, tm_node) {
        if (advent->until <= clock->monotonic)
            return advent;
        if (next == 0 || advent->until < next)
            next = advent->until;
    }
    clock->next_advent = next;
    return NULL;
}

void clock_ticks(masterclock_t *clock, unsigned elapsed)
{
    splock_lock(&clock->lock);
    clock->wall += elapsed;
    clock->boot += elapsed;
    clock->monotonic += elapsed;

    if (clock->next_advent != 0 && clock->next_advent <= clock->monotonic) {
        // The list can change each time, so start again from the first one
        advent_t *advent;
        while ((advent = clock_expired(clock)) != NULL) {
            advent->did_timeout = true;
            if (advent->repeat == 0)
                advent_unregister(clock, advent);
            else {
                advent->until += advent->repeat;
                if (advent->until <= clock->monotonic) // Don't try to catch up
                    advent->until = clock->monotonic + advent->repeat;
            }
            advent->wake(clock, advent);
        }
    }
    splock_unlock(&clock->lock);
}


/* What each processor is doing */
#define CLOCK_CPUS 16
static struct {
    int last_state;
    xtime_t last_time;
} clock_cpus[CLOCK_CPUS];

int clock_state(int state)
{
    irq_disable();
#ifdef KORA_KRN
    int no = cpu_no();
#else
    int no = 0;
#endif
    int prev = clock_cpus[no].last_state;
    assert(state >= CKS_NONE && state < CKS_MAX);
    // static char *__state_names[] = { "none", "idle", "user", "system", "irq" };
    xtime_t now = xtime_read(XTIME_CLOCK);
    if (clock_cpus[no].last_state != CKS_NONE) {
        xtime_t elapsed = now - clock_cpus[no].last_time;
        __clock.elapsed_counters[0] += elapsed;
        __clock.elapsed_counters[clock_cpus[no].last_state] += elapsed;
        if (clock_cpus[no].last_state == CKS_SYS || clock_cpus[no].last_state == CKS_USER) {
            assert(__current != NULL);
            __current->elapsed_counters[0] += elapsed;
            __current->elapsed_counters[clock_cpus[no].last_state] += elapsed;
            // kprintf(-1, "Last state was '%s on %d', elapsed %d us... going %s\n",
            //     __state_names[clock_cpus[no].last_state], __current->pid, (int)elapsed, __state_names[state]);
        } else if (clock_cpus[no].last_state != CKS_IDLE || state != CKS_IDLE) {
            // kprintf(-1, "Last state was '%s', elapsed %d us... going %s\n",
            //     __state_names[clock_cpus[no].last_state], (int)elapsed, __state_names[state]);
        }
    }
    clock_cpus[no].last_time = now;
    clock_cpus[no].last_state = state;
    irq_enable();
    return prev;
}


void clock_handler(masterclock_t *clock)
{
    if (clock == NULL)
        clock = &__clock;
    clock_ticks(clock, CLOCK_TICK);
#ifdef KORA_KRN
    cpu_tick();
#endif
    scheduler_switch(TS_READY);
}


EXPORT_SYMBOL(itimer_create, 0);
EXPORT_SYMBOL(sleep_timer, 0);
EXPORT_SYMBOL(futex_wait, 0);
EXPORT_SYMBOL(futex_wake, 0);
