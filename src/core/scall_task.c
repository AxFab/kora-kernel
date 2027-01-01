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

bool power_stopping(void);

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
 * asked by its own id. WAIT_STOPPED and WAIT_CONTINUED also report the processes
 * which are stopped or go on, those aren't released. */
long sys_wait(int pid, struct exitinfo *info, int flags)
{
    if (info != NULL && check_user(info, sizeof(struct exitinfo), VM_WR) != 0)
        return -1;
    if (pid == 0 || pid < -1 || (flags & ~(WAIT_NOHANG | WAIT_STOPPED | WAIT_CONTINUED)) != 0) {
        errno = EINVAL;
        return -1;
    }

    struct exitinfo result;
    memset(&result, 0, sizeof(result));
    long ret = task_wait(pid, &result, flags);
    if (ret > 0 && info != NULL && copy_to_user(info, &result, sizeof(result)) != 0)
        return -1;
    return ret;
}

long sys_sleep(xtime_t *timeout, xtime_t *remain)
{
    xtime_t delay;
    if (copy_from_user(&delay, timeout, sizeof(xtime_t)) != 0)
        return -1;
    if (remain && check_user(remain, sizeof(xtime_t), VM_WR) != 0)
        return -1;

    if (delay <= 0)
        scheduler_switch(TS_READY);
    else {
        xtime_t rest = sleep_timer_intr(delay);
        if (remain && copy_to_user(remain, &rest, sizeof(xtime_t)) != 0)
            return -1;
        if (rest > 0) {
            errno = EINTR;
            return -1;
        }
    }
    errno = 0;
    return 0;
}

/* Check the address of a futex: it must be a value we can read */
static int check_futex(int *addr)
{
    int value;
    if (copy_from_user(&value, addr, sizeof(int)) != 0)
        return -1;
    if ((size_t)addr % sizeof(int) != 0) {
        errno = EINVAL;
        return -1;
    }
    return 0;
}

long sys_futex_wait(int *addr, int val, xtime_t *timeout, int flags)
{
    xtime_t delay;
    if (check_futex(addr) != 0 || copy_from_user(&delay, timeout, sizeof(xtime_t)) != 0)
        return -1;
    int ret = futex_wait(addr, val, delay, flags | FUTEX_INTR);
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

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

/* Copy an array of strings, which must end by NULL. The new array and its strings
 * are written at `*block`, where `*left` bytes are free. */
static const char **strarray_from_user(const char **array, char **block, size_t *left)
{
    const char **copy = (const char **)*block;
    int count = 0;
    do {
        if (*left < sizeof(char *)) {
            errno = E2BIG;
            return NULL;
        }
        if (copy_from_user(&copy[count], &array[count], sizeof(char *)) != 0)
            return NULL;
        *left -= sizeof(char *);
    } while (copy[count++] != NULL);

    char *text = (char *)&copy[count];
    for (int i = 0; copy[i] != NULL; ++i) {
        size_t max = MIN(*left, SYS_PATH_MAX);
        long len = strncpy_from_user(text, copy[i], max);
        if (len < 0)
            return NULL;
        if ((size_t)len == max) {
            errno = max < SYS_PATH_MAX ? E2BIG : EINVAL;
            return NULL;
        }
        copy[i] = text;
        size_t size = MIN(*left, ALIGN_UP((size_t)len + 1, sizeof(char *)));
        text += size;
        *left -= size;
    }
    *block = text;
    return copy;
}

static long spawn_files(const char *program, const char **args, const char **envs, const int *streams, int flags)
{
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

long sys_spawn(const char *program, const char **args, const char **envs, int *streams, int flags)
{
    int fds[3];
    if (power_stopping()) {
        errno = EAGAIN;
        return -1;
    }
    char *name = strdup_from_user(program, SYS_PATH_MAX);
    if (name == NULL)
        return -1;

    long ret = -1;
    size_t left = TASK_PARAMS_MAX;
    char *block = NULL;
    if (copy_from_user(fds, streams, sizeof(fds)) != 0)
        goto end;
    if (flags & ~(SPW_GROUP | SPW_SIGDFL)) {
        errno = EINVAL;
        goto end;
    }
    if (page_require(TASK_PAGES + TASK_PARAMS_MAX / PAGE_SIZE) != 0)
        goto end;

    block = kmap(TASK_PARAMS_MAX, NULL, 0, VM_RW);
    char *next = block;
    if (args != NULL && (args = strarray_from_user(args, &next, &left)) == NULL)
        goto end;
    if (envs != NULL && (envs = strarray_from_user(envs, &next, &left)) == NULL)
        goto end;
    ret = spawn_files(name, args, envs, fds, flags);

end:;
    int err = errno;
    if (block != NULL)
        kunmap(block, TASK_PARAMS_MAX);
    kfree(name);
    errno = err;
    return ret;
}

long sys_thread(const char *name, void *entry, void *params, size_t len, int flags)
{
    if (len > PAGE_SIZE) {
        errno = check_user(params, len, VM_RD) != 0 ? EFAULT : E2BIG;
        return -1;
    }
    if (page_require(TASK_PAGES) != 0)
        return -1;

    long ret = -1;
    char *copy = kalloc(MAX(len, 1));
    char *label = NULL;
    if (copy_from_user(copy, params, len) == 0 && (name == NULL || (label = strdup_from_user(name, SYS_PATH_MAX)) != NULL))
        ret = task_thread(label, entry, copy, len, KEEP_FS | KEEP_FSET | KEEP_VM);
    int err = errno;
    if (label != NULL)
        kfree(label);
    kfree(copy);
    errno = err;
    return ret;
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

    sigcause_t cause = { .code = SI_USER, .pid = task_process(__current) };
    if (pid < 0 || (pid == 0 && flags == 0)) {
        if (task_raise_group(pid != 0 ? (size_t)-pid : signal_group(__current), signum, &cause))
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
        task_raise_thread(task, signum, &cause);
    else if (signum != 0)
        task_raise(task, signum, &cause);
    splock_unlock(&sch->lock);
    errno = err;
    return err == 0 ? 0 : -1;
}

long sys_sigaction(int signum, const struct sigact *action, struct sigact *previous)
{
    struct sigact copy, old;
    if (previous != NULL && check_user(previous, sizeof(*previous), VM_WR) != 0)
        return -1;
    if (action != NULL) {
        if (copy_from_user(&copy, action, sizeof(copy)) != 0)
            return -1;
        bool caught = copy.handler != SIG_DFL && copy.handler != SIG_IGN;
        const uint32_t known = SA_NOCLDSTOP | SA_SIGINFO | SA_RESTART | SA_NODEFER | SA_RESETHAND;
        if ((copy.flags & ~known) != 0 || (caught && copy.restorer == NULL)) {
            errno = EINVAL;
            return -1;
        }
    }
    if (signum < 0 || signal_action(signum, action != NULL ? &copy : NULL, &old) != 0) {
        errno = EINVAL;
        return -1;
    }
    return previous != NULL ? copy_to_user(previous, &old, sizeof(old)) : 0;
}

/* Which signals must wait? This is only for the current thread. */
long sys_sigprocmask(int how, const uint32_t *set, uint32_t *previous)
{
    uint32_t value = 0;
    if (set != NULL && copy_from_user(&value, set, sizeof(value)) != 0)
        return -1;
    if (set != NULL && (how < SIG_BLOCK || how > SIG_SETMASK)) {
        errno = EINVAL;
        return -1;
    }

    uint32_t blocked = __current->blocked;
    if (previous != NULL && copy_to_user(previous, &blocked, sizeof(blocked)) != 0)
        return -1;
    if (set != NULL)
        signal_return(how == SIG_BLOCK ? blocked | value : how == SIG_UNBLOCK ? blocked & ~value : value);
    return 0;
}

/* Send SIGALRM to this process after a delay. There is only one alarm: it replaces
 * the previous one, and zero only removes it. `remain` is the time which was left, or
 * zero. */
long sys_alarm(const xtime_t *delay, xtime_t *remain)
{
    xtime_t value;
    if (copy_from_user(&value, delay, sizeof(value)) != 0)
        return -1;
    if (remain != NULL && check_user(remain, sizeof(*remain), VM_WR) != 0)
        return -1;
    if (value < 0) {
        errno = EINVAL;
        return -1;
    }
    xtime_t rest = signal_alarm(value);
    return remain != NULL ? copy_to_user(remain, &rest, sizeof(rest)) : 0;
}
