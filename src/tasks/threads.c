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
#include <kernel/memory.h>
#include <kernel/dlib.h>
#include <kernel/tasks.h>
#include <kernel/vfs.h>
#include <kernel/errno.h>
#include <kernel/signum.h>
#include <kernel/syscalls.h>
#include <kora/bbtree.h>
#include <kora/llist.h>



/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

static void task_params_free(task_params_t *info)
{
    if (info->len > PAGE_SIZE)
        kunmap(info->params, ALIGN_UP(info->len, PAGE_SIZE));
    else
        kfree(info->params);
    kfree(info);
}

_Noreturn void task_usermode(task_params_t *info)
{
    assert(info != NULL);
    if (info->start) {
        // TODO -- Find info->func (need remap?)
    }

    // Prepare stack
    void *start = info->func;
    void *stack = (void *)vmsp_map(__current->vmsp, 0, _Mib_, NULL, 0, VMA_STACK | VM_RW);
    __current->ustack = (size_t)stack;
    size_t *args = NULL;
    if (stack != NULL) {
        stack = ADDR_OFF(stack, _Mib_ - sizeof(size_t));
        args = ADDR_PUSH(stack, ALIGN_UP(info->len, sizeof(void *)));
    }
    if (info->start && stack != NULL) {
        // Replace the positions by addresses on this stack, see task_params()
        size_t idx = 3;
        info->params[1] = (size_t)&args[idx];
        for (; info->params[idx] != 0; ++idx)
            info->params[idx] = (size_t)&args[info->params[idx]];
        info->params[2] = (size_t)&args[++idx];
        for (; info->params[idx] != 0; ++idx)
            info->params[idx] = (size_t)&args[info->params[idx]];
    }

    // The other threads can already see this stack
    int ret = stack != NULL ? copy_to_user(args, info->params, info->len) : -1;
    ADDR_PUSH(stack, sizeof(void *));
    task_params_free(info);
    if (ret != 0)
        task_abort(SIGKILL, true); // No memory to start

    kprintf(-1, "Task.%d] Going usermode\n", __current->pid);
    // vmsp_display(NULL);
    cpu_usermode(start, stack);
}

static task_t *task_create(scheduler_t *sch, task_t *parent, const char *name, int flags)
{
    // Allocate
    task_t *task = kalloc(sizeof(task_t));
    task->stack = kmap(KSTACK_PAGES * PAGE_SIZE, NULL, 0, VM_RW | VM_RESOLVE | VMA_STACK);
    task->status = TS_ZOMBIE;
    task->parent = parent;
    task->is_thread = flags & KEEP_VM ? true : false;
    task->name = name != NULL ? kstrdup(name) : NULL;
    fpu_init(&task->fpu, task->is_thread);

    // Register
    splock_lock(&sch->lock);
    task->pid = ++sch->last_pid; // Never use again the id of an ended task
    task->node.value = task->pid;
    bbtree_insert(&sch->task_tree, &task->node);
    splock_unlock(&sch->lock);

    // Setup
    if (parent == NULL) {
        task->fsa = NULL; // vfs_open_vfs(sch->vfs);
        task->fset = stream_create_set();
        task->vmsp = vmsp_create();
        task->net = NULL; // sch->net;
    } else {
        if (parent->fsa != NULL) // The first tasks of the kernel have none
            task->fsa = flags & KEEP_FS ? vfs_open_vfs(parent->fsa) : vfs_clone_vfs(parent->fsa);
        task->fset = flags & KEEP_FSET ? stream_open_set(parent->fset) : stream_create_set();
        task->vmsp = flags & KEEP_VM ? vmsp_open(parent->vmsp) : vmsp_create();
        task->net = parent->net;
    }

    kprintf(-1, "Alloc task %d with stack %p - %s\n", task->pid, (char *)task->stack + KSTACK_PAGES * PAGE_SIZE, name);
    return task;
}

/* Free what remains of a task, once it has been removed from the scheduler */
static void task_free(task_t *task)
{
    // It might still use its stack on another processor, see scheduler_switch()
    scheduler_t *sch = &__scheduler;
    for (bool ended = false; !ended;) {
        splock_lock(&sch->sch_lock);
        ended = task->status == TS_ZOMBIE;
        splock_unlock(&sch->sch_lock);
    }

    signal_release(task);
    kunmap(task->stack, KSTACK_PAGES * PAGE_SIZE);
    if (task->name != NULL)
        kfree(task->name);
    kfree(task);
}

/* Use another memory space for the current task, returns the previous one */
static vmsp_t *task_switch_vmsp(task_t *task, vmsp_t *vmsp)
{
    irq_disable();
    vmsp_t *previous = task->vmsp;
    task->vmsp = vmsp;
    mmu_context(vmsp);
    irq_enable();
    return previous;
}

/* Release all the resources of the current task: its files and its memory */
static void task_release(task_t *task)
{
    // The other side of a pipe might wait for us, so start with the files
    streamset_t *fset = task->fset;
    fs_anchor_t *fsa = task->fsa;
    task->fset = NULL;
    task->fsa = NULL;
    if (fset != NULL)
        stream_close_set(fset);
    if (fsa != NULL)
        vfs_close_vfs(fsa);

    if (task->vmsp == NULL)
        return;
    if (task->ustack != 0)
        vmsp_unmap(task->vmsp, task->ustack, _Mib_);
    vmsp_leave(task->vmsp);
    vmsp_free(task_switch_vmsp(task, NULL));
}

/* Remove a task which has never been started */
static void task_discard(scheduler_t *sch, task_t *task)
{
    splock_lock(&sch->lock);
    bbtree_remove(&sch->task_tree, task->pid);
    splock_unlock(&sch->lock);

    stream_close_set(task->fset);
    vfs_close_vfs(task->fsa);
    vmsp_t *previous = task_switch_vmsp(__current, task->vmsp);
    vmsp_leave(task->vmsp);
    task_switch_vmsp(__current, previous);
    vmsp_free(task->vmsp);
    task_free(task);
}

task_t *task_search(size_t pid)
{
    scheduler_t *sch = &__scheduler;
    splock_lock(&sch->lock);
    task_t *task;
    if (pid == 0)
        task = bbtree_first(&sch->task_tree, task_t, node);
    else
        task = bbtree_search_eq(&sch->task_tree, pid, task_t, node);
    splock_unlock(&sch->lock);
    return task;
}

task_t *task_next(size_t pid)
{
    scheduler_t *sch = &__scheduler;
    splock_lock(&sch->lock);
    task_t *task = bbtree_search_eq(&sch->task_tree, pid, task_t, node);
    if (task != NULL)
        task = bbtree_next(&task->node, task_t, node);
    splock_unlock(&sch->lock);
    return task;
}


/* Threads are known by their process */
size_t task_process(task_t *task)
{
    while (task->is_thread && task->parent != NULL)
        task = task->parent;
    return task->pid;
}

/* Size of an array of strings and its NULL, everything is aligned */
static size_t strarray_length(const char **array, int *count)
{
    size_t len = sizeof(size_t);
    for (*count = 0; array && array[*count]; ++*count)
        len += sizeof(size_t) + ALIGN_UP(strlen(array[*count]) + 1, sizeof(size_t));
    return len;
}

/* Save an array of strings, `idx` is the place of the first pointer and `pos` of
 * the first string. */
static int strarray_save(size_t *params, int *pidx, int pos, const char **array)
{
    for (int i = 0; array && array[i]; ++i) {
        params[(*pidx)++] = pos;
        strcpy((char *)&params[pos], array[i]);
        pos += ALIGN_UP(strlen(array[i]) + 1, sizeof(size_t)) / sizeof(size_t);
    }
    params[(*pidx)++] = 0;
    return pos;
}

/* Save on a single block what main() receives: argc, argv and envp, then both
 * arrays ended by NULL, then the strings. The address isn't known yet, so there
 * are only positions in the block (see task_usermode). */
static task_params_t *task_params(const char *program, const char **args, const char **envs)
{
    int argc, envc;
    const char *first[] = { program, NULL };
    size_t len = 3 * sizeof(size_t) + strarray_length(first, &argc);
    len += strarray_length(args, &argc) - sizeof(size_t);
    len += strarray_length(envs, &envc);
    if (len > TASK_PARAMS_MAX) {
        errno = E2BIG;
        return NULL;
    }

    task_params_t *info = kalloc(sizeof(task_params_t));
    info->start = true;
    info->len = len;
    if (len > PAGE_SIZE) // Too large for the heap
        info->params = kmap(ALIGN_UP(len, PAGE_SIZE), NULL, 0, VM_RW | VM_RESOLVE);
    else
        info->params = kalloc(len);
    info->params[0] = argc + 1;

    int idx = 3;
    int pos = idx + argc + 2 + envc + 1;
    pos = strarray_save(info->params, &idx, pos, first);
    idx--; // The other arguments come next
    pos = strarray_save(info->params, &idx, pos, args);
    pos = strarray_save(info->params, &idx, pos, envs);
    assert(pos * sizeof(size_t) == len);
    return info;
}

/* Look for a variable in what has been saved by task_params() */
static const char *task_getenv(const task_params_t *info, const char *name)
{
    size_t len = strlen(name);
    for (const size_t *str = &info->params[3 + info->params[0] + 1]; *str != 0; ++str) {
        const char *var = (const char *)&info->params[*str];
        if (memcmp(var, name, MIN(len, strlen(var))) == 0 && strlen(var) > len && var[len] == '=')
            return &var[len + 1];
    }
    return NULL;
}

/* Start a program. It shares its three streams with us: the position on a file
 * goes on from one program to the next. The flags are SPW_*. */
size_t task_spawn(const char *program, const char **args, const char **envs, file_t **files, int flags)
{
    const char *name = strrchr(program, '/');
    if (name == NULL)
        name = program;

    if (files == NULL || files[0] == NULL || files[1] == NULL || files[2] == NULL) {
        errno = EBADF;
        return 0;
    }
    task_params_t *info = task_params(program, args, envs);
    if (info == NULL)
        return 0;

    task_t *task = task_create(&__scheduler, __current, name, 0);
    signal_setup(task, __current, flags);
    // task->proc = dlib_process(task->vfs, task->vm);
    for (int i = 0; i < 3; ++i)
        resx_put(task->fset, RESX_FILE, file_open(files[i]), (void *)file_close);

    // Load image, from the memory space of the new task: only the current one
    // can be changed. From there we can't read the pointers of our caller.
    vmsp_t *previous = task_switch_vmsp(__current, task->vmsp);
    int ret = dlib_open(task->vmsp, task->fsa, task->user, (char *)&info->params[info->params[3]],
                        task_getenv(info, "LD_LIBRARY_PATH"));
    int err = errno;
    task_switch_vmsp(__current, previous);
    if (ret != 0) {
        kprintf(-1, "Task.%d] Unable to open executable image %s \n", __current->pid, program);
        task_params_free(info);
        task_discard(&__scheduler, task);
        errno = err;
        return 0;
    }
    info->func = (void *)task->vmsp->proc->exec->entry; // TODO -- Create accessor

    // Schedule
    cpu_prepare(&task->jmpbuf, task->stack, task_usermode, info);
    scheduler_add(&__scheduler, task);
    return task->pid;
}

size_t task_thread(const char *name, void *entry, void *params, size_t len, int flags)
{
    task_t *task = task_create(&__scheduler, __current, name, flags);
    signal_setup(task, __current, 0);

    // Save args
    task_params_t *info = kalloc(sizeof(task_params_t));
    info->func = entry;
    info->start = false;
    info->params = kalloc(len);
    memcpy(info->params, params, len);
    info->len = len;

    // Schedule
    cpu_prepare(&task->jmpbuf, task->stack, task_usermode, info);
    scheduler_add(&__scheduler, task);
    return task->pid;
}


/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

size_t task_start(const char *name, void *func, void *arg)
{
    scheduler_t *sch = &__scheduler;
    task_t *parent = __current;
    task_t *task = task_create(sch, parent, name, 0);
    task->entry = (size_t)func;

    cpu_prepare(&task->jmpbuf, task->stack, func, arg);
    scheduler_add(sch, task);
    return task->pid;
}
EXPORT_SYMBOL(task_start, 0);

/* Is there a task of the kernel whose function is between those addresses? */
bool task_code_used(size_t start, size_t length)
{
    scheduler_t *sch = &__scheduler;
    splock_lock(&sch->lock);
    task_t *task = bbtree_first(&sch->task_tree, task_t, node);
    while (task != NULL && (task->ended || task->entry - start >= length))
        task = bbtree_next(&task->node, task_t, node);
    splock_unlock(&sch->lock);
    return task != NULL;
}

/* End the current task. It releases its own resources, then remains as a zombie
 * until someone calls task_wait(). */
void task_stop(int code)
{
    task_t *task = __current;
    task->ret_code = code;
    task_release(task);
    scheduler_switch(TS_ZOMBIE);
}
EXPORT_SYMBOL(task_stop, 0);

/* The drivers don't have access to `__current` */
fs_anchor_t *task_fsa()
{
    return __current->fsa;
}
EXPORT_SYMBOL(task_fsa, 0);

/* End the current task because of a signal. If the kernel was running, we don't
 * know which locks are held: it's safer to lose the resources than to block. */
void task_abort(unsigned signum, bool clean)
{
    task_t *task = __current;
    task->ret_code = -(int)signum;
    task->ret_signum = signum;
    if (clean)
        task_release(task);
    else
        kprintf(KL_ERR, "Task.%d] Stopped inside the kernel, its resources are lost\n", task->pid);
    scheduler_switch(TS_ZOMBIE);
}

/* Wake up a task blocked by task_wait(), the scheduler must be locked */
void task_notify(scheduler_t *sch, task_t *parent)
{
    if (parent != NULL && parent->waiting) {
        parent->waiting = false;
        scheduler_add(sch, parent);
    }
}

/* Called by scheduler_switch() when the task will never run again */
void task_ended(task_t *task)
{
    scheduler_t *sch = &__scheduler;
    splock_lock(&sch->lock);
    if (task->ended) {
        splock_unlock(&sch->lock);
        return;
    }
    task->ended = true;
    ll_append(&sch->sch_zombie, &task->sch_node);

    // The children of a thread go to its process, the others to kloader
    task_t *heir = task->is_thread && task->parent != NULL ? task->parent : sch->reaper;
    if (task == sch->reaper)
        heir = sch->reaper = NULL;
    task_t *child = bbtree_first(&sch->task_tree, task_t, node);
    for (; child != NULL; child = bbtree_next(&child->node, task_t, node)) {
        if (child->parent != task)
            continue;
        child->parent = heir;
        if (child->ended)
            task_notify(sch, heir);
        else if ((heir == NULL || heir->signals == NULL) && signal_stopped(child)) {
            // Nobody else will do it
            task_raise(child, SIGHUP, NULL);
            task_raise(child, SIGCONT, NULL);
        }
    }

    if (!task->is_thread) {
        sigcause_t cause = { .code = CLD_EXITED, .pid = task->pid, .value = task->ret_code };
        if (task->ret_signum != 0) {
            cause.code = CLD_KILLED;
            cause.value = task->ret_signum;
        }
        task_raise(task->parent, SIGCHLD, &cause);
    }
    task_notify(sch, task->parent);
    // The process might only wait for this thread to be stopped
    if (task->signals != NULL)
        signal_halted(task->signals);
    splock_unlock(&sch->lock);
}

static bool task_wait_match(task_t *task, long pid, int flags)
{
    if (task->parent != __current)
        return false;
    if (pid > 0)
        return task->pid == (size_t)pid;
    return !task->is_thread || (flags & TWAIT_ALL);
}

/* Look for an ended child and release it. Returns its id, or zero when none is
 * ready with WAIT_NOHANG. The id can be -1 for any process. A signal stops the wait
 * with EINTR. With WAIT_STOPPED or WAIT_CONTINUED, a child which has just been
 * stopped or continued is given too, but not released. */
long task_wait(long pid, struct exitinfo *info, int flags)
{
    scheduler_t *sch = &__scheduler;
    task_t *task;
    splock_lock(&sch->lock);
    for (;;) {
        for ll_each(&sch->sch_zombie, task, task_t, sch_node) {
            if (task_wait_match(task, pid, flags))
                break;
        }
        if (task != NULL)
            break;

        bool found = false;
        task = bbtree_first(&sch->task_tree, task_t, node);
        for (; task != NULL; task = bbtree_next(&task->node, task_t, node)) {
            if (!task_wait_match(task, pid, flags))
                continue;
            found = true;
            int signum = signal_status(task, flags);
            if (signum == 0)
                continue;
            pid = task->pid;
            splock_unlock(&sch->lock);
            if (info != NULL) {
                info->code = signum == SIGCONT ? WAIT_CONTINUED : WAIT_STOPPED;
                info->signum = signum;
            }
            return pid;
        }
        if (!found && !(flags & TWAIT_ALL)) {
            splock_unlock(&sch->lock);
            errno = ECHILD;
            return -1;
        }
        if (flags & WAIT_NOHANG) {
            splock_unlock(&sch->lock);
            return 0;
        }

        __current->waiting = true;
        splock_unlock(&sch->lock);
        bool pending = task_pause(true);
        splock_lock(&sch->lock);
        bool notified = !__current->waiting;
        __current->waiting = false;
        scheduler_awake();
        if (pending && !notified) {
            splock_unlock(&sch->lock);
            errno = EINTR;
            return -1;
        }
    }

    ll_remove(&sch->sch_zombie, &task->sch_node);
    bbtree_remove(&sch->task_tree, task->pid);
    splock_unlock(&sch->lock);

    pid = task->pid;
    if (info != NULL) {
        info->code = task->ret_code;
        info->signum = task->ret_signum;
    }
    task_free(task);
    return pid;
}
