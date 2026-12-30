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
#include <kernel/tasks.h>
#include <kernel/errno.h>
#include <kernel/signum.h>
#include <kernel/syscalls.h>
#include <bits/atomic.h>

/* What the threads of a process share about signals. A signal sent to a process
 * is on `raised` until one of the threads which don't block it takes it; the ones
 * for a single thread are on `task_t::raised`.
 *
 * The lock also protects `raised`, `blocked` and `interruptible` of those tasks.
 * It's taken after the lock of the scheduler, and never held while waiting. */
struct sigtable {
    splock_t lock;
    atomic_int refs;
    size_t group; /* Processes which receive the signals of a terminal */
    unsigned fatal; /* The process must end because of this one */
    uint32_t raised;
    sigact_t actions[SIG_COUNT];
};

/* A program can neither catch, ignore nor block those */
#define SIG_FORCED (SIGBIT(SIGKILL) | SIGBIT(SIGSTOP))
/* Caused by the code itself, the handler should see them before any other */
#define SIG_FAULTS (SIGBIT(SIGILL) | SIGBIT(SIGTRAP) | SIGBIT(SIGBUS) | SIGBIT(SIGFPE) | SIGBIT(SIGSEGV))
/* Those do nothing by default. A process can't be stopped yet, so the signals
 * which should do it are there too. */
#define SIG_QUIET (SIGBIT(SIGCHLD) | SIGBIT(SIGCONT) | SIGBIT(SIGURG) | SIGBIT(SIGWINCH) \
    | SIGBIT(SIGSTOP) | SIGBIT(SIGTSTP) | SIGBIT(SIGTTIN) | SIGBIT(SIGTTOU))

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

/* Prepare a new task. Its own threads share everything, but a program only keeps
 * what is ignored or blocked: the handlers don't exist anymore. */
void signal_setup(task_t *task, task_t *parent, int flags)
{
    sigtable_t *origin = parent != NULL ? parent->signals : NULL;
    if (task->is_thread) {
        if (origin != NULL)
            atomic_inc(&origin->refs);
        task->signals = origin;
        task->blocked = parent->blocked;
        return;
    }

    sigtable_t *set = kalloc(sizeof(sigtable_t));
    splock_init(&set->lock);
    set->refs = 1;
    set->group = origin != NULL && (flags & SPW_GROUP) == 0 ? origin->group : task->pid;
    if (origin != NULL && (flags & SPW_SIGDFL) == 0) {
        splock_lock(&origin->lock);
        for (int i = 1; i < SIG_COUNT; ++i) {
            if (origin->actions[i].handler == SIG_IGN)
                set->actions[i].handler = SIG_IGN;
        }
        task->blocked = parent->blocked;
        splock_unlock(&origin->lock);
    }
    task->signals = set;
}

void signal_release(task_t *task)
{
    sigtable_t *set = task->signals;
    task->signals = NULL;
    if (set != NULL && atomic_xadd(&set->refs, -1) == 1)
        kfree(set);
}

size_t signal_group(task_t *task)
{
    return task->signals != NULL ? task->signals->group : 0;
}

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */
/* Everything here is called with the lock of the signals */

static bool signal_ignored(sigtable_t *set, unsigned signum)
{
    sighandler_t handler = set->actions[signum].handler;
    return handler == SIG_IGN || (handler == SIG_DFL && SIGBIT(signum) & SIG_QUIET);
}

/* Is there something to do before going on? */
static bool signal_pending(task_t *task)
{
    sigtable_t *set = task->signals;
    if (set->fatal != 0)
        return true;
    uint32_t ready = (task->raised | set->raised) & ~task->blocked;
    for (unsigned i = 1; ready >> (i - 1) != 0; ++i) {
        if (ready & SIGBIT(i) && !signal_ignored(set, i))
            return true;
        if (i == SIG_COUNT - 1)
            break;
    }
    return false;
}

static void signal_wake(task_t *task)
{
    if (!task->interruptible)
        return;
    task->interruptible = false;
    scheduler_add(&__scheduler, task);
}

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

/* The next task of the same process, after this one or from the first. The
 * scheduler must be locked. */
static task_t *signal_next_task(sigtable_t *set, task_t *task)
{
    task = task == NULL ? bbtree_first(&__scheduler.task_tree, task_t, node)
           : bbtree_next(&task->node, task_t, node);
    while (task != NULL && (task->signals != set || task->ended))
        task = bbtree_next(&task->node, task_t, node);
    return task;
}

/* Send a signal to a process. The scheduler must be locked. */
void task_raise(task_t *task, unsigned signum)
{
    assert(signum > 0 && signum < SIG_COUNT);
    sigtable_t *set = task != NULL ? task->signals : NULL;
    if (set == NULL) // The tasks of the kernel have no signals
        return;

    splock_lock(&set->lock);
    if ((set->raised & SIGBIT(signum)) == 0 && !signal_ignored(set, signum)) {
        set->raised |= SIGBIT(signum);
        // One of them is enough, unless a thread which is running takes it first
        task_t *thread = signal_next_task(set, NULL);
        while (thread != NULL && (!thread->interruptible || thread->blocked & SIGBIT(signum)))
            thread = signal_next_task(set, thread);
        if (thread != NULL)
            signal_wake(thread);
    }
    splock_unlock(&set->lock);
}

/* Send a signal to only one thread. The scheduler must be locked. */
void task_raise_thread(task_t *task, unsigned signum)
{
    assert(signum > 0 && signum < SIG_COUNT);
    sigtable_t *set = task->signals;
    if (set == NULL)
        return;

    splock_lock(&set->lock);
    if (!signal_ignored(set, signum)) {
        task->raised |= SIGBIT(signum);
        if ((task->blocked & SIGBIT(signum)) == 0)
            signal_wake(task);
    }
    splock_unlock(&set->lock);
}

/* Send a signal to all the processes of a group, returns false if it's empty */
bool task_raise_group(size_t group, unsigned signum)
{
    bool found = false;
    scheduler_t *sch = &__scheduler;
    if (group == 0)
        return false;
    splock_lock(&sch->lock);
    task_t *task = bbtree_first(&sch->task_tree, task_t, node);
    for (; task != NULL; task = bbtree_next(&task->node, task_t, node)) {
        if (task->signals == NULL || task->ended || task->signals->group != group)
            continue;
        found = true;
        if (signum != 0)
            task_raise(task, signum);
    }
    splock_unlock(&sch->lock);
    return found;
}

/* Send a signal to all the processes, or only count them with zero. Returns how
 * many of their tasks haven't ended yet. */
int task_raise_all(unsigned signum)
{
    int count = 0;
    scheduler_t *sch = &__scheduler;
    splock_lock(&sch->lock);
    task_t *task = bbtree_first(&sch->task_tree, task_t, node);
    for (; task != NULL; task = bbtree_next(&task->node, task_t, node)) {
        if (task->signals == NULL || task->ended)
            continue;
        count++;
        if (signum != 0 && !task->is_thread)
            task_raise(task, signum);
    }
    splock_unlock(&sch->lock);
    return count;
}

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

/* End the process of the current task, all its threads must do the same */
_Noreturn static void signal_terminate(sigtable_t *set, unsigned signum)
{
    scheduler_t *sch = &__scheduler;
    splock_lock(&sch->lock);
    splock_lock(&set->lock);
    if (set->fatal == 0)
        set->fatal = signum;
    signum = set->fatal;
    task_t *task = signal_next_task(set, NULL);
    for (; task != NULL; task = signal_next_task(set, task))
        signal_wake(task);
    splock_unlock(&set->lock);
    splock_unlock(&sch->lock);
    kprintf(-1, "Task.%d] Ended by the signal %d\n", __current->pid, signum);
    task_abort(signum, true);
    for (;;);
}

/* The current task did something forbidden. It can't go on, so this can't be
 * ignored nor wait for the signal to be unblocked. */
void signal_fault(unsigned signum)
{
    task_t *task = __current;
    sigtable_t *set = task->signals;
    if (set == NULL) {
        task_abort(signum, true);
        return;
    }

    splock_lock(&set->lock);
    sighandler_t handler = set->actions[signum].handler;
    bool caught = handler != SIG_DFL && handler != SIG_IGN && (task->blocked & SIGBIT(signum)) == 0;
    if (caught)
        task->raised |= SIGBIT(signum);
    splock_unlock(&set->lock);
    if (!caught)
        signal_terminate(set, signum);
}

/* The current task goes back to its program: which handler must it run before?
 * Returns the signal or zero, never returns if the process must end. `mask` is
 * what to give to signal_return() once the handler is done. */
unsigned signal_next(sigact_t *action, uint32_t *mask)
{
    task_t *task = __current;
    sigtable_t *set = task->signals;
    if (set == NULL)
        return 0;

    splock_lock(&set->lock);
    while (set->fatal == 0) {
        uint32_t ready = (task->raised | set->raised) & ~task->blocked;
        if (ready == 0) {
            splock_unlock(&set->lock);
            return 0;
        }
        if (ready & SIG_FAULTS)
            ready &= SIG_FAULTS;
        unsigned signum = 1;
        while ((ready & SIGBIT(signum)) == 0)
            signum++;
        if (task->raised & SIGBIT(signum))
            task->raised &= ~SIGBIT(signum);
        else
            set->raised &= ~SIGBIT(signum);

        if (signal_ignored(set, signum))
            continue;
        *action = set->actions[signum];
        if (action->handler == SIG_DFL) {
            // Now, or another thread might still go back to the program and end it
            set->fatal = signum;
            splock_unlock(&set->lock);
            signal_terminate(set, signum);
        }

        *mask = task->blocked;
        task->blocked |= action->mask & ~SIG_FORCED;
        if ((action->flags & SA_NODEFER) == 0)
            task->blocked |= SIGBIT(signum);
        if (action->flags & SA_RESETHAND)
            set->actions[signum].handler = SIG_DFL;
        splock_unlock(&set->lock);
        return signum;
    }
    unsigned fatal = set->fatal;
    splock_unlock(&set->lock);
    signal_terminate(set, fatal);
}

/* The handler is done, or the program changes what it blocks */
void signal_return(uint32_t mask)
{
    sigtable_t *set = __current->signals;
    splock_lock(&set->lock);
    __current->blocked = mask & ~SIG_FORCED;
    splock_unlock(&set->lock);
}

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

/* Change what a signal does for the current process */
int signal_action(unsigned signum, const sigact_t *action, sigact_t *previous)
{
    sigtable_t *set = __current->signals;
    if (signum == 0 || signum >= SIG_COUNT || (action != NULL && SIGBIT(signum) & SIG_FORCED)) {
        errno = EINVAL;
        return -1;
    }
    splock_lock(&set->lock);
    if (previous != NULL)
        *previous = set->actions[signum];
    if (action != NULL) {
        set->actions[signum] = *action;
        if (signal_ignored(set, signum))
            set->raised &= ~SIGBIT(signum);
    }
    splock_unlock(&set->lock);
    return 0;
}

/* Block the current task until someone wakes it up. If `intr` is set, that can be
 * a signal: returns true if there is one, even without any wait. The caller must
 * use scheduler_awake() once nobody else can wake it up. */
bool task_pause(bool intr)
{
    task_t *task = __current;
    sigtable_t *set = task->signals;
    if (!intr || set == NULL) {
        scheduler_switch(TS_BLOCKED);
        return false;
    }

    splock_lock(&set->lock);
    bool pending = signal_pending(task);
    task->interruptible = !pending;
    splock_unlock(&set->lock);
    if (pending)
        return true;

    // If the signal comes now, scheduler_add() sees we aren't blocked yet
    scheduler_switch(TS_BLOCKED);
    splock_lock(&set->lock);
    task->interruptible = false;
    pending = signal_pending(task);
    splock_unlock(&set->lock);
    return pending;
}
