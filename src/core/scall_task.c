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
#include <kernel/tasks.h>
#include <kernel/memory.h>
#include <kernel/vfs.h>
#include <kernel/errno.h>
#include <kernel/signum.h>
#include <kernel/syscalls.h>

#include <kernel/mman.h>
#include <bits/io.h>

/* Memory required to start a task: its stacks, its directory and its tables */
#define TASK_PAGES 16

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

void sys_exit(int code)
{
    task_stop(code);
    for (;;)
        scheduler_switch(TS_ZOMBIE);
}

/* Wait for the end of a child, and release it. With -1, that's the first process
 * to end. A thread is only a child of the task which created it, and must be
 * asked by its own id. */
long sys_wait(int pid, struct exitinfo *info, int flags)
{
    if (info != NULL && vmsp_check(__current->vmsp, info, sizeof(struct exitinfo), VM_WR) != 0)
        return -1;
    if (pid == 0 || pid < -1 || (flags & ~WAIT_NOHANG) != 0) {
        errno = EINVAL;
        return -1;
    }

    struct exitinfo result;
    long ret = task_wait(pid, &result, flags);
    if (ret > 0 && info != NULL)
        *info = result;
    return ret;
}

long sys_sleep(xtime_t *timeout, xtime_t *remain)
{
    if (vmsp_check(__current->vmsp, timeout, sizeof(xtime_t), VM_RD) != 0)
        return -1;
    if (remain && vmsp_check(__current->vmsp, remain, sizeof(xtime_t), VM_WR) != 0)
        return -1;

    xtime_t delay = *timeout;
    if (delay <= 0)
        scheduler_switch(TS_READY);
    else {
        xtime_t rest = sleep_timer_intr(delay);
        if (remain)
            *remain = rest;
        if (rest > 0) {
            errno = EINTR;
            return -1;
        }
    }
    errno = 0;
    return 0;
}

/* The value of a futex is read while holding a lock, so it can't wait for the
 * page to be loaded: read it once before. */
static int check_futex(int *addr)
{
    if (vmsp_check(__current->vmsp, addr, sizeof(int), VM_RD) != 0)
        return -1;
    if ((size_t)addr % sizeof(int) != 0) {
        errno = EINVAL;
        return -1;
    }
    (void)*(volatile int *)addr;
    return 0;
}

long sys_futex_wait(int *addr, int val, xtime_t *timeout, int flags)
{
    if (check_futex(addr) != 0)
        return -1;
    if (vmsp_check(__current->vmsp, timeout, sizeof(xtime_t), VM_RD) != 0)
        return -1;
    int ret = futex_wait(addr, val, *timeout, flags | FUTEX_INTR);
    if (ret == 0)
        return 0;
    errno = ret;
    return -1;
}

long sys_futex_requeue(int *addr, int val, int val2, int *addr2, int flags)
{
    if (check_futex(addr) != 0)
        return -1;
    if (addr2 != NULL && check_futex(addr2) != 0)
        return -1;
    return futex_requeue(addr, val, val2, addr2, flags);
}

long sys_futex_wake(int *addr, int val)
{
    if (check_futex(addr) != 0)
        return -1;
    return futex_wake(addr, val, 0);
}


long sys_spawn(const char *program, const char **args, const char **envs, int *streams, int flags)
{
    if (vmsp_check_str(__current->vmsp, program, 4096) != 0)
        return -1;
    if (args != NULL && vmsp_check_strarray(__current->vmsp, args, TASK_PARAMS_MAX) != 0)
        return -1;
    if (envs != NULL && vmsp_check_strarray(__current->vmsp, envs, TASK_PARAMS_MAX) != 0)
        return -1;
    if (vmsp_check(__current->vmsp, streams, 3 * sizeof(int), VM_RD) != 0)
        return -1;
    if (flags & ~(SPW_GROUP | SPW_SIGDFL)) {
        errno = EINVAL;
        return -1;
    }

    if (page_require(TASK_PAGES) != 0)
        return -1;

    file_t *files[3];
    for (int i = 0; i < 3; ++i) {
        files[i] = resx_open(__current->fset, RESX_FILE, streams[i], (void *)file_open);
        if (files[i] == NULL) {
            while (i-- > 0)
                file_close(files[i]);
            errno = EBADF;
            return -1;
        }
    }

    size_t pid = task_spawn(program, args, envs, files, flags);

    int err = errno;
    for (int i = 0; i < 3; ++i)
        file_close(files[i]);
    errno = err;

    return pid != 0 ? (long)pid : -1;
}

long sys_thread(const char *name, void *entry, void *params, size_t len, int flags)
{
    if (name != NULL && vmsp_check_str(__current->vmsp, name, 4096) != 0)
        return -1;
    if (vmsp_check(__current->vmsp, params, len, VM_RD) != 0)
        return -1;
    if (len > PAGE_SIZE) {
        errno = E2BIG;
        return -1;
    }
    if (page_require(TASK_PAGES) != 0)
        return -1;

    return task_thread(name, entry, params, len, KEEP_FS | KEEP_FSET | KEEP_VM);
}

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

/* Send a signal to a process. Zero is our own group, -N is the group N. Without
 * any signal (zero), this only checks if there is someone. */
long sys_kill(int pid, int signum, int flags)
{
    if (signum < 0 || signum >= SIG_COUNT || (flags & ~KILL_THREAD) != 0 || (flags != 0 && pid < 0)) {
        errno = EINVAL;
        return -1;
    }
    if (pid == -1) { // Everyone, that's never a good idea without users
        errno = EPERM;
        return -1;
    }
    if (signum == SIGSTOP) { // A process can't be stopped yet
        errno = ENOSYS;
        return -1;
    }

    if (pid < 0 || (pid == 0 && flags == 0)) {
        if (task_raise_group(pid != 0 ? (size_t)-pid : signal_group(__current), signum))
            return 0;
        errno = ESRCH;
        return -1;
    }

    // The scheduler is locked, so this task can't be released
    scheduler_t *sch = &__scheduler;
    int err = 0;
    splock_lock(&sch->lock);
    task_t *task = pid == 0 ? __current : bbtree_search_eq(&sch->task_tree, pid, task_t, node);
    if (task == NULL)
        err = ESRCH;
    else if (flags & KILL_THREAD && task->signals != __current->signals)
        err = ESRCH; // Only for our own threads
    else if (task->signals == NULL)
        err = EPERM; // A task of the kernel
    else if (signum != 0 && flags & KILL_THREAD)
        task_raise_thread(task, signum);
    else if (signum != 0)
        task_raise(task, signum);
    splock_unlock(&sch->lock);
    errno = err;
    return err == 0 ? 0 : -1;
}

long sys_sigaction(int signum, const struct sigact *action, struct sigact *previous)
{
    if (action != NULL && vmsp_check(__current->vmsp, action, sizeof(*action), VM_RD) != 0)
        return -1;
    if (previous != NULL && vmsp_check(__current->vmsp, previous, sizeof(*previous), VM_WR) != 0)
        return -1;

    struct sigact copy, old;
    if (action != NULL) {
        copy = *action;
        bool caught = copy.handler != SIG_DFL && copy.handler != SIG_IGN;
        if ((copy.flags & ~(SA_RESTART | SA_NODEFER | SA_RESETHAND)) != 0 || (caught && copy.restorer == NULL)) {
            errno = EINVAL;
            return -1;
        }
    }
    if (signum < 0 || signal_action(signum, action != NULL ? &copy : NULL, &old) != 0) {
        errno = EINVAL;
        return -1;
    }
    if (previous != NULL)
        *previous = old;
    return 0;
}

/* Which signals must wait? This is only for the current thread. */
long sys_sigprocmask(int how, const uint32_t *set, uint32_t *previous)
{
    if (set != NULL && vmsp_check(__current->vmsp, set, sizeof(*set), VM_RD) != 0)
        return -1;
    if (previous != NULL && vmsp_check(__current->vmsp, previous, sizeof(*previous), VM_WR) != 0)
        return -1;
    if (set != NULL && (how < SIG_BLOCK || how > SIG_SETMASK)) {
        errno = EINVAL;
        return -1;
    }

    // Both can be the same variable
    uint32_t blocked = __current->blocked;
    uint32_t value = set != NULL ? *set : 0;
    if (previous != NULL)
        *previous = blocked;
    if (set != NULL)
        signal_return(how == SIG_BLOCK ? blocked | value : how == SIG_UNBLOCK ? blocked & ~value : value);
    return 0;
}
