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
    stack = ADDR_OFF(stack, _Mib_ - sizeof(size_t));
    size_t *args = ADDR_PUSH(stack, ALIGN_UP(info->len, sizeof(void *)));
    memcpy(args, info->params, info->len);
    if (info->start) {
        args[1] = (size_t)&args[3];
        int i, argc = args[0];
        for (i = 0; i < argc; ++i)
            args[i + 3] = (size_t)&args[args[i + 3]];
    }
    ADDR_PUSH(stack, sizeof(void *));

    // Free info
    kfree(info->params);
    kfree(info);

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


size_t task_spawn(const char *program, const char **args, inode_t **nodes)
{
    const char *name = strrchr(program, '/');
    if (name == NULL)
        name = program;

    // The arguments are saved on a single block
    int i, count = 1;
    size_t len = ALIGN_UP(strlen(program) + 1, 4);
    for (i = 0; args && args[i]; ++i) {
        count++;
        len += ALIGN_UP(strlen(args[i]) + 1, 4);
    }
    len += sizeof(void *) * (count + 4); // argv ends with a NULL
    if (len > PAGE_SIZE) {
        errno = E2BIG;
        return 0;
    }
    if (nodes == NULL || nodes[0] == NULL || nodes[1] == NULL || nodes[2] == NULL) {
        errno = EBADF;
        return 0;
    }

    task_t *task = task_create(&__scheduler, __current, name, 0);
    // task->proc = dlib_process(task->vfs, task->vm);

    // Init stream
    int flags = 0;
    resx_put(task->fset, RESX_FILE, file_from_inode(nodes[0], flags | VM_RD), (void *)file_close);
    resx_put(task->fset, RESX_FILE, file_from_inode(nodes[1], flags | VM_WR), (void *)file_close);
    resx_put(task->fset, RESX_FILE, file_from_inode(nodes[2], flags | VM_WR), (void *)file_close);

    // Save args
    task_params_t *info = kalloc(sizeof(task_params_t));
    info->start = true;
    info->len = len;
    info->params = kalloc(len);
    info->params[0] = count;
    info->params[1] = 0; // &info->params[4];
    info->params[2] = 0; // environ

    info->params[3 + count] = 0;
    len = 4 + count;
    info->params[3] = len; //(size_t)(&info->params[len]);
    strcpy((char *)&info->params[len], program);
    len += ALIGN_UP(strlen(program) + 1, 4) / 4;

    if (args) {
        for (i = 0; args[i]; ++i) {
            info->params[i + 4] = len; //(size_t)(&info->params[len]);
            strcpy((char *)&info->params[len], args[i]);
            len += ALIGN_UP(strlen(args[i]) + 1, 4) / 4;
        }
    }

    // Load image, from the memory space of the new task: only the current one
    // can be changed. From there we can't read the pointers of our caller.
    vmsp_t *previous = task_switch_vmsp(__current, task->vmsp);
    int ret = dlib_open(task->vmsp, task->fsa, task->user, (char *)&info->params[info->params[3]]);
    int err = errno;
    task_switch_vmsp(__current, previous);
    if (ret != 0) {
        kprintf(-1, "Task.%d] Unable to open executable image %s \n", __current->pid, program);
        kfree(info->params);
        kfree(info);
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

    cpu_prepare(&task->jmpbuf, task->stack, func, arg);
    scheduler_add(sch, task);
    return task->pid;
}
EXPORT_SYMBOL(task_start, 0);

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
static void task_notify(scheduler_t *sch, task_t *parent)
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
    }

    task_raise(task->parent, SIGCHLD);
    task_notify(sch, task->parent);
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
 * ready with WAIT_NOHANG. The id can be -1 for any process. */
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

        task = bbtree_first(&sch->task_tree, task_t, node);
        while (task != NULL && !task_wait_match(task, pid, flags))
            task = bbtree_next(&task->node, task_t, node);
        if (task == NULL && !(flags & TWAIT_ALL)) {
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
        scheduler_switch(TS_BLOCKED);
        splock_lock(&sch->lock);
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

void task_raise(task_t *task, unsigned signum)
{
    scheduler_t *sch = &__scheduler;
    assert(signum > 0 && signum < 31);
    if (task == NULL)
        return;

    splock_lock(&task->lock);
    task->raised |= 1 << signum;
    if (task->status == TS_INTERRUPTIBLE)
        scheduler_add(sch, task);

    splock_unlock(&task->lock);
}
