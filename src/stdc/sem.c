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
#include <sem.h>
#include <assert.h>
#include <kernel/mods.h>
#include <kernel/errno.h>

int sem_init(sem_t *sem, int count)
{
    if (sem == NULL)
        return thrd_error;

    sem->count = count;
    int res = mtx_init(&sem->mtx, mtx_plain);
    if (res == thrd_success)
        res = cnd_init(&sem->cv);
    return res;
}

void sem_destroy(sem_t *sem)
{
    assert(sem != NULL);
    mtx_destroy(&sem->mtx);
    cnd_destroy(&sem->cv);
}

void sem_acquire(sem_t *sem)
{
    assert(sem != NULL);
    mtx_lock(&sem->mtx);
    while (sem->count == 0)
        cnd_wait(&sem->cv, &sem->mtx);
    --sem->count;
    mtx_unlock(&sem->mtx);
}

int sem_timedacquire(sem_t *sem, const struct timespec *xt)
{
    assert(sem != NULL);
    mtx_lock(&sem->mtx);
    while (sem->count == 0) {
        if (cnd_timedwait(&sem->cv, &sem->mtx, xt) != thrd_success) {
            mtx_unlock(&sem->mtx);
            return thrd_busy;
        }
    }
    --sem->count;
    mtx_unlock(&sem->mtx);
    return thrd_success;
}

/* The same, but a signal can also stop it: returns EINTR. There is no limit without `xt`. */
int sem_acquire_intr(sem_t *sem, const struct timespec *xt)
{
    assert(sem != NULL);
    int ret = thrd_success;
    mtx_lock(&sem->mtx);
    while (sem->count == 0 && ret == thrd_success)
        ret = cnd_wait_intr(&sem->cv, &sem->mtx, xt);
    if (sem->count > 0) {
        --sem->count;
        ret = thrd_success;
    }
    mtx_unlock(&sem->mtx);
    if (ret == thrd_timedout)
        return thrd_busy;
    return ret;
}

void sem_acquire_many(sem_t *sem, int count)
{
    assert(sem != NULL);
    mtx_lock(&sem->mtx);
    while (sem->count < count)
        cnd_wait(&sem->cv, &sem->mtx);
    sem->count -= count;
    mtx_unlock(&sem->mtx);
}

int sem_tryacquire(sem_t *sem)
{
    assert(sem != NULL);
    mtx_lock(&sem->mtx);
    if (sem->count == 0) {
        mtx_unlock(&sem->mtx);
        return thrd_busy;
    }
    --sem->count;
    mtx_unlock(&sem->mtx);
    return thrd_success;
}

void sem_release(sem_t *sem)
{
    assert(sem != NULL);
    mtx_lock(&sem->mtx);
    ++sem->count;
    cnd_signal(&sem->cv);
    mtx_unlock(&sem->mtx);
}


void sem_release_many(sem_t *sem, int count)
{
    assert(sem != NULL);
    mtx_lock(&sem->mtx);
    sem->count += count;
    cnd_broadcast(&sem->cv);
    mtx_unlock(&sem->mtx);
}

int sem_drain(sem_t *sem)
{
    int count;
    assert(sem != NULL);
    mtx_lock(&sem->mtx);
    count = sem->count;
    sem->count = 0;
    if (count < 0)
        cnd_broadcast(&sem->cv);
    mtx_unlock(&sem->mtx);
    return count;
}

EXPORT_SYMBOL(sem_init, 0);
EXPORT_SYMBOL(sem_destroy, 0);
EXPORT_SYMBOL(sem_acquire, 0);
EXPORT_SYMBOL(sem_acquire_many, 0);
EXPORT_SYMBOL(sem_tryacquire, 0);
EXPORT_SYMBOL(sem_timedacquire, 0);
EXPORT_SYMBOL(sem_acquire_intr, 0);
EXPORT_SYMBOL(sem_release, 0);
EXPORT_SYMBOL(sem_release_many, 0);
EXPORT_SYMBOL(sem_drain, 0);
