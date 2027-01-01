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
 * A process is stopped as soon as `stopped` is set. Its threads freeze before they go
 * back to the program, or at the end of a wait that a signal can interrupt: those
 * waits go on, as if the program was slow. Once no thread can run, `halted` is set
 * and the parent is told.
 *
 * The lock also protects `raised`, `blocked`, `interruptible` and `frozen` of those
 * tasks. It's taken after the lock of the scheduler, and never held while waiting. The
 * fields about the stop only change with both locks. */
struct sigtable {
    splock_t lock;
    atomic_int refs;
    size_t group; /* Processes which receive the signals of a terminal */
    unsigned fatal; /* The process must end because of this one */
    unsigned stopped; /* The signal which stopped the process, or zero */
    bool halted;
    unsigned status; /* For wait(): the signal which stopped it, SIGCONT or zero */
    uint32_t raised;
    sigcause_t causes[SIG_COUNT]; /* For each one of `raised` */
    sigact_t actions[SIG_COUNT];
    advent_t alarm; /* Protected by the lock of the clock */
};

/* A program can neither catch, ignore nor block those */
#define SIG_FORCED (SIGBIT(SIGKILL) | SIGBIT(SIGSTOP))
/* Caused by the code itself, the handler should see them before any other */
#define SIG_FAULTS (SIGBIT(SIGILL) | SIGBIT(SIGTRAP) | SIGBIT(SIGBUS) | SIGBIT(SIGFPE) | SIGBIT(SIGSEGV))
/* Those do nothing by default, but SIGCONT always continues the process */
#define SIG_QUIET (SIGBIT(SIGCHLD) | SIGBIT(SIGCONT) | SIGBIT(SIGURG) | SIGBIT(SIGWINCH))
/* Those stop the process by default */
#define SIG_STOPS (SIGBIT(SIGSTOP) | SIGBIT(SIGTSTP) | SIGBIT(SIGTTIN) | SIGBIT(SIGTTOU))

static void signal_alarm_wake(masterclock_t *clock, advent_t *advent);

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
    set->alarm.object = set;
    set->alarm.wake = signal_alarm_wake;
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

static void signal_close(sigtable_t *set)
{
    if (atomic_xadd(&set->refs, -1) != 1)
        return;
    // Once it's done signal_alarm_wake() can't be running with this one
    advent_alarm(&set->alarm, 0);
    kfree(set);
}

void signal_release(task_t *task)
{
    sigtable_t *set = task->signals;
    task->signals = NULL;
    if (set != NULL)
        signal_close(set);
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

/* Would this task handle one of those signals? */
static bool signal_handled(task_t *task, uint32_t mask)
{
    sigtable_t *set = task->signals;
    uint32_t ready = mask & ~task->blocked;
    for (unsigned i = 1; ready >> (i - 1) != 0; ++i) {
        if (ready & SIGBIT(i) && !signal_ignored(set, i))
            return true;
        if (i == SIG_COUNT - 1)
            break;
    }
    return false;
}

/* Is there something to do before going on? */
static bool signal_pending(task_t *task)
{
    sigtable_t *set = task->signals;
    if (set->fatal != 0)
        return true;
    if (set->stopped != 0) // Later, see signal_continue()
        return false;
    return signal_handled(task, task->raised | set->raised);
}

static void signal_wake(task_t *task)
{
    if (!task->interruptible && !task->frozen)
        return;
    task->interruptible = false;
    task->frozen = false;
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

/* The task which the parent knows, unless it has already ended */
static task_t *signal_leader(sigtable_t *set)
{
    task_t *task = signal_next_task(set, NULL);
    while (task != NULL && task->is_thread)
        task = signal_next_task(set, task);
    return task;
}

/* Nobody would continue this process: it has been started by the kernel, or the one
 * which did it has ended */
static bool signal_orphan(sigtable_t *set)
{
    task_t *leader = signal_leader(set);
    return leader == NULL || leader->parent == NULL || leader->parent->signals == NULL;
}

/* Tell the parent that this process has been stopped or continued */
static void signal_report(sigtable_t *set, int code, unsigned signum)
{
    task_t *leader = signal_leader(set);
    task_t *parent = leader != NULL ? leader->parent : NULL;
    if (parent == NULL || parent->signals == NULL)
        return;
    splock_lock(&parent->signals->lock);
    bool silent = parent->signals->actions[SIGCHLD].flags & SA_NOCLDSTOP;
    splock_unlock(&parent->signals->lock);
    sigcause_t cause = { .code = code, .pid = leader->pid, .value = signum };
    if (!silent)
        task_raise(parent, SIGCHLD, &cause);
    task_notify(&__scheduler, parent);
}

/* A thread might have been the last one to stop. The scheduler must be locked, but
 * not the signals. */
void signal_halted(sigtable_t *set)
{
    splock_lock(&set->lock);
    bool halted = set->stopped != 0 && !set->halted && set->fatal == 0;
    task_t *task = signal_next_task(set, NULL);
    for (; halted && task != NULL; task = signal_next_task(set, task))
        halted = task->interruptible || task->frozen;
    unsigned signum = set->stopped;
    if (halted) {
        set->halted = true;
        set->status = signum;
    }
    splock_unlock(&set->lock);
    if (halted)
        signal_report(set, CLD_STOPPED, signum);
}

/* Forget some signals which aren't handled yet. Called with both locks. */
static void signal_forget(sigtable_t *set, uint32_t mask)
{
    set->raised &= ~mask;
    task_t *task = signal_next_task(set, NULL);
    for (; task != NULL; task = signal_next_task(set, task))
        task->raised &= ~mask;
}

/* Stop the process, signal_halted() must be called after that. Called with both
 * locks. Those used by the terminals do nothing when nobody could continue it. */
static void signal_stop(sigtable_t *set, unsigned signum)
{
    if (set->fatal != 0 || set->stopped != 0 || (signum != SIGSTOP && signal_orphan(set)))
        return;
    set->stopped = signum;
    set->halted = false;
}

/* The process can run again. Called with both locks. */
static void signal_continue(sigtable_t *set)
{
    set->stopped = 0;
    set->halted = false;
    // Those which still wait for something else must not see anything, unless there is
    // a signal for them. Only one thread is needed for those of the process.
    uint32_t raised = set->raised;
    task_t *task = signal_next_task(set, NULL);
    for (; task != NULL; task = signal_next_task(set, task)) {
        if (!task->frozen && !signal_handled(task, task->raised | raised))
            continue;
        if (task->interruptible || task->frozen)
            raised &= task->blocked;
        signal_wake(task);
    }
}

/* Is there a thread which can handle this signal? */
static bool signal_accepted(sigtable_t *set, task_t *thread, unsigned signum)
{
    if (thread != NULL)
        return (thread->blocked & SIGBIT(signum)) == 0;
    task_t *task = signal_next_task(set, NULL);
    while (task != NULL && task->blocked & SIGBIT(signum))
        task = signal_next_task(set, task);
    return task != NULL;
}

/* Send a signal to a process, or to only one of its threads. The scheduler must be
 * locked. */
static void signal_send(sigtable_t *set, task_t *thread, unsigned signum, const sigcause_t *cause)
{
    static const sigcause_t unknown = { .code = SI_KERNEL };
    assert(signum > 0 && signum < SIG_COUNT);
    bool continued = false;
    splock_lock(&set->lock);
    if (SIGBIT(signum) & SIG_STOPS)
        signal_forget(set, SIGBIT(SIGCONT));
    else if (signum == SIGCONT)
        signal_forget(set, SIG_STOPS);

    uint32_t *raised = thread != NULL ? &thread->raised : &set->raised;
    bool stops = SIGBIT(signum) & SIG_STOPS && set->actions[signum].handler == SIG_DFL;
    if (stops && signal_accepted(set, thread, signum))
        signal_stop(set, signum);
    else if ((*raised & SIGBIT(signum)) == 0 && !signal_ignored(set, signum)) {
        *raised |= SIGBIT(signum);
        (thread != NULL ? thread->causes : set->causes)[signum] = cause != NULL ? *cause : unknown;
        if (thread != NULL) {
            if (thread->interruptible && signal_pending(thread))
                signal_wake(thread);
        } else if (set->stopped == 0) {
            // One of them is enough, unless a thread which is running takes it first
            task_t *task = signal_next_task(set, NULL);
            while (task != NULL && (!task->interruptible || task->blocked & SIGBIT(signum)))
                task = signal_next_task(set, task);
            if (task != NULL)
                signal_wake(task);
        }
    }

    if (set->stopped != 0 && (signum == SIGCONT || signum == SIGKILL)) {
        // If the parent doesn't know the process was stopped, there is nothing to say
        continued = signum == SIGCONT && set->halted;
        set->status = continued ? SIGCONT : 0;
        signal_continue(set);
    }
    splock_unlock(&set->lock);

    if (continued)
        signal_report(set, CLD_CONTINUED, SIGCONT);
    else if (stops)
        signal_halted(set);
}

/* Send a signal to a process. The scheduler must be locked. */
void task_raise(task_t *task, unsigned signum, const sigcause_t *cause)
{
    if (task != NULL && task->signals != NULL) // The tasks of the kernel have no signals
        signal_send(task->signals, NULL, signum, cause);
}

/* Send a signal to only one thread. The scheduler must be locked. */
void task_raise_thread(task_t *task, unsigned signum, const sigcause_t *cause)
{
    if (task->signals != NULL)
        signal_send(task->signals, task, signum, cause);
}

/* Send a signal to all the processes of a group, returns false if it's empty */
bool task_raise_group(size_t group, unsigned signum, const sigcause_t *cause)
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
        // Only once for each process, its first task might have ended
        if (signum != 0 && task == signal_next_task(task->signals, NULL))
            task_raise(task, signum, cause);
    }
    splock_unlock(&sch->lock);
    return found;
}

/* Someone typed Ctrl+Z. The shell itself can't be stopped, nor the commands which are
 * still in its group: they only receive the signal if they have a handler for it. */
void task_suspend_group(size_t group, bool shell)
{
    scheduler_t *sch = &__scheduler;
    splock_lock(&sch->lock);
    task_t *task = group != 0 ? bbtree_first(&sch->task_tree, task_t, node) : NULL;
    for (; task != NULL; task = bbtree_next(&task->node, task_t, node)) {
        sigtable_t *set = task->signals;
        if (set == NULL || task->ended || set->group != group || task != signal_next_task(set, NULL))
            continue;
        splock_lock(&set->lock);
        bool stops = set->actions[SIGTSTP].handler == SIG_DFL;
        splock_unlock(&set->lock);
        if (!shell || !stops)
            task_raise(task, SIGTSTP, NULL);
    }
    splock_unlock(&sch->lock);
}

/* The current task uses a terminal in background: send SIGTTIN or SIGTTOU to its
 * group. Returns false if the signal would have no effect. */
bool signal_background(unsigned signum)
{
    scheduler_t *sch = &__scheduler;
    sigtable_t *set = __current->signals;
    if (set == NULL)
        return false;
    splock_lock(&sch->lock);
    splock_lock(&set->lock);
    sighandler_t handler = set->actions[signum].handler;
    bool effect = handler != SIG_IGN && (__current->blocked & SIGBIT(signum)) == 0;
    if (effect && handler == SIG_DFL)
        effect = !signal_orphan(set);
    splock_unlock(&set->lock);
    splock_unlock(&sch->lock);
    return effect && task_raise_group(set->group, signum, NULL);
}

/* Is this process stopped? The scheduler must be locked. */
bool signal_stopped(task_t *task)
{
    return task->signals != NULL && !task->is_thread && task->signals->stopped != 0;
}

/* What wait() must tell about this process, only once: the signal which stopped it,
 * SIGCONT, or zero. The scheduler must be locked. */
int signal_status(task_t *task, int flags)
{
    sigtable_t *set = task->signals;
    if (set == NULL || task->is_thread || task->ended)
        return 0;
    splock_lock(&set->lock);
    unsigned signum = set->status;
    if (signum != 0 && flags & (signum == SIGCONT ? WAIT_CONTINUED : WAIT_STOPPED))
        set->status = 0;
    else
        signum = 0;
    splock_unlock(&set->lock);
    return signum;
}

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

/* End of the alarm of a process, called by the clock which is locked */
static void signal_alarm_wake(masterclock_t *clock, advent_t *advent)
{
    sigtable_t *set = advent->object;
    // If nobody uses it anymore, signal_close() is waiting for the clock
    int refs = set->refs;
    while (refs != 0) {
        int seen = atomic_cmpxchg(&set->refs, refs, refs + 1);
        if (seen == refs)
            break;
        refs = seen;
    }
    if (refs == 0)
        return;

    // The lock of the scheduler can't be taken after this one
    splock_unlock(&clock->lock);
    splock_lock(&__scheduler.lock);
    signal_send(set, NULL, SIGALRM, NULL);
    splock_unlock(&__scheduler.lock);
    signal_close(set);
    splock_lock(&clock->lock);
}

/* Change the alarm of the current process, returns what was left of the previous one */
xtime_t signal_alarm(xtime_t delay)
{
    return advent_alarm(&__current->signals->alarm, delay);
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
            task_raise(task, signum, NULL);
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
void signal_fault(unsigned signum, int code, size_t addr)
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
    if (caught) {
        task->raised |= SIGBIT(signum);
        task->causes[signum] = (sigcause_t){ .code = code, .value = addr };
    }
    splock_unlock(&set->lock);
    if (!caught)
        signal_terminate(set, signum);
}

/* The process is stopped: the current task waits until it continues, or must end. The
 * signals are locked, but not during the wait. */
static void signal_freeze(task_t *task, sigtable_t *set)
{
    scheduler_t *sch = &__scheduler;
    while (set->stopped != 0 && set->fatal == 0) {
        task->frozen = true;
        splock_unlock(&set->lock);
        splock_lock(&sch->lock);
        signal_halted(set);
        splock_unlock(&sch->lock);
        // If it continues now, scheduler_add() sees we aren't blocked yet
        scheduler_switch(TS_BLOCKED);
        splock_lock(&set->lock);
    }
    task->frozen = false;
    scheduler_awake();
}

/* The current task has received a signal which stops the process, because it was
 * blocked before. Unless someone has just sent SIGCONT. */
static void signal_suspend(task_t *task, sigtable_t *set, unsigned signum)
{
    scheduler_t *sch = &__scheduler;
    splock_lock(&sch->lock);
    splock_lock(&set->lock);
    if ((task->raised | set->raised) & SIGBIT(signum)) {
        task->raised &= ~SIGBIT(signum);
        set->raised &= ~SIGBIT(signum);
        if (set->actions[signum].handler == SIG_DFL)
            signal_stop(set, signum);
    }
    splock_unlock(&set->lock);
    splock_unlock(&sch->lock);
}

/* The current task goes back to its program: which handler must it run before?
 * Returns the signal or zero, never returns if the process must end. `mask` is
 * what to give to signal_return() once the handler is done. */
unsigned signal_next(sigact_t *action, sigcause_t *cause, uint32_t *mask)
{
    task_t *task = __current;
    sigtable_t *set = task->signals;
    if (set == NULL)
        return 0;

    splock_lock(&set->lock);
    while (set->fatal == 0) {
        if (set->stopped != 0) {
            signal_freeze(task, set);
            continue;
        }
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
        if (SIGBIT(signum) & SIG_STOPS && set->actions[signum].handler == SIG_DFL) {
            splock_unlock(&set->lock);
            signal_suspend(task, set, signum);
            splock_lock(&set->lock);
            continue;
        }
        if (task->raised & SIGBIT(signum)) {
            task->raised &= ~SIGBIT(signum);
            *cause = task->causes[signum];
        } else {
            set->raised &= ~SIGBIT(signum);
            *cause = set->causes[signum];
        }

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
    bool stopped = set->stopped != 0;
    splock_unlock(&set->lock);
    if (pending)
        return true;
    if (stopped) { // We might be the last thread which was running
        splock_lock(&__scheduler.lock);
        signal_halted(set);
        splock_unlock(&__scheduler.lock);
    }

    // If the signal comes now, scheduler_add() sees we aren't blocked yet
    scheduler_switch(TS_BLOCKED);
    splock_lock(&set->lock);
    task->interruptible = false;
    if (set->stopped != 0)
        signal_freeze(task, set);
    pending = signal_pending(task);
    splock_unlock(&set->lock);
    return pending;
}
