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
#include <kernel/threads.h>
#include <limits.h>
#include <stdint.h>
#include <kernel/errno.h>
#include <kernel/stdc.h>
#include <kora/mcrs.h>
#include <bits/atomic.h>


/* creates a condition variable */
int cnd_init(cnd_t *cond)
{
    cond->mtx = NULL;
    atomic_store(&cond->seq, 0);
    cond->flags = 0;
    return 0;
}

/* unblocks one thread blocked on a condition variable */
int cnd_signal(cnd_t *cond)
{
    /* we are waking someone up */
    atomic_inc(&cond->seq);
    futex_wake((int *)&cond->seq, 1, 0);
    return 0;
}

/* unblocks all threads blocked on a condition variable */
int cnd_broadcast(cnd_t *cond)
{
    volatile mtx_t *mutex = cond->mtx;
    /* no mutex means no waiters */
    if (mutex == NULL)
        return 0;

    /* we are waking everyone up */
    atomic_inc(&cond->seq);
    futex_requeue((int *)&cond->seq, 1, INT_MAX, (int *)&mutex->value, cond->flags);
    return 0;
}

/* blocks on a condition variable */
int cnd_wait(cnd_t *cond, mtx_t *mutex)
{
    struct timespec time_point;
    time_point.tv_nsec = 0;
    time_point.tv_sec = -1;
    return cnd_timedwait(cond, mutex, &time_point);
}

static int cnd_wait_flags(cnd_t *cond, mtx_t *mutex, const struct timespec *time_point, int flags)
{
    int ret = 0;
    xtime_t timeout = time_point->tv_sec < 0 ? -1 : TMSPEC_TO_USEC(*time_point);
    int seq = cond->seq;
    if (cond->mtx != mutex) {
        if (cond->mtx)
            return EINVAL;
        /* atomically set mutex inside cond */
        atomic_ptr_cmpxchg((void*)&cond->mtx, NULL, mutex);
        if (cond->mtx != mutex)
            return EINVAL;
    }

    xtime_t start = 0;
    if (time_point->tv_sec >= 0)
        start = xtime_read(XTIME_CLOCK);

    mtx_unlock(mutex);
    if (timeout != 0)
        ret = futex_wait((int *)&cond->seq, seq, timeout, cond->flags | flags);

    /* The caller always gets the mutex back, even after a timeout */
    while (atomic_xchg(&mutex->value, 2))
        futex_wait((int *)&mutex->value, 2, -1, mutex->flags);

    if (time_point->tv_sec >= 0 && cond->seq == seq && xtime_read(XTIME_CLOCK) - start >= timeout)
        return thrd_timedout;
    return ret == EINTR ? EINTR : 0;
}

/* blocks on a condition variable, with a timeout */
int cnd_timedwait(cnd_t *restrict cond, mtx_t *restrict mutex, const struct timespec *restrict time_point)
{
    return cnd_wait_flags(cond, mutex, time_point, 0);
}

/* The same, but a signal can also stop it: returns EINTR. Only for the kernel, to
 * be used when an application waits for something which might never come. Without
 * any `time_point` there is no limit. */
int cnd_wait_intr(cnd_t *cond, mtx_t *mutex, const struct timespec *time_point)
{
    struct timespec endless = { .tv_sec = -1, .tv_nsec = 0 };
    return cnd_wait_flags(cond, mutex, time_point != NULL ? time_point : &endless, FUTEX_INTR);
}


/* destroys a condition variable */
void cnd_destroy(cnd_t *cond)
{
    (void)cond;
}

EXPORT_SYMBOL(cnd_init, 0);
EXPORT_SYMBOL(cnd_signal, 0);
EXPORT_SYMBOL(cnd_broadcast, 0);
EXPORT_SYMBOL(cnd_wait, 0);
EXPORT_SYMBOL(cnd_timedwait, 0);
EXPORT_SYMBOL(cnd_wait_intr, 0);
EXPORT_SYMBOL(cnd_destroy, 0);
