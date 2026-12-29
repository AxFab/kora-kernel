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
#include <kora/llist.h>
#include <kora/splock.h>
#include <kernel/signum.h>
#include <kernel/core.h>

scheduler_t __scheduler;

#ifdef KORA_KRN
/* An interruption can move us to another processor, but we remain the same task */
task_t *task_current(void)
{
    size_t flags;
    asm volatile("pushf; pop %0; cli" : "=r"(flags) : : "memory");
    cpu_info_t *cpu = kcpu();
    task_t *task = cpu != NULL ? cpu->task : NULL;
    asm volatile("push %0; popf" : : "r"(flags) : "memory", "cc");
    return task;
}
#else
task_t *__current = NULL;
#endif


void scheduler_init(void)
{
    splock_init(&__scheduler.lock);
    splock_init(&__scheduler.sch_lock);
    bbtree_init(&__scheduler.task_tree);
    llist_init(&__scheduler.sch_queue);
    llist_init(&__scheduler.sch_zombie);
    //__scheduler.net = net;
    //__scheduler.vfs = vfs;
}

void scheduler_add(scheduler_t *sch, task_t *task)
{
    splock_lock(&sch->sch_lock);
    if (task->ended) {
        splock_unlock(&sch->sch_lock);
        return;
    }
    if (task->status == TS_RUNNING || task->status == TS_READY) {
        // The task was interrupted just before to stop, so it must not stop
        task->wakeup = true;
        splock_unlock(&sch->sch_lock);
        return;
    }
    ll_enqueue(&sch->sch_queue, &task->sch_node);
    task->status = TS_READY;
    if (task->start_time == 0)
        task->start_time = xtime_read(XTIME_CLOCK);
#ifdef KORA_KRN
    cpu_notify();
#endif
    splock_unlock(&sch->sch_lock);
}

void scheduler_rm(scheduler_t *sch, task_t *task, int status)
{
    assert(status != TS_READY);
    splock_lock(&sch->sch_lock);
    ll_remove(&sch->sch_queue, &task->sch_node);
    task->status = status;
    splock_unlock(&sch->sch_lock);
}

/* The current task was blocked, and nobody can wake it up anymore. It might have
 * been done twice (a signal and a timer): forget the second one, or the next wait
 * would end at once. */
void scheduler_awake(void)
{
    scheduler_t *sch = &__scheduler;
    splock_lock(&sch->sch_lock);
    __current->wakeup = false;
    splock_unlock(&sch->sch_lock);
}

/* */
void scheduler_switch(int status)
{
    scheduler_t *sch = &__scheduler;
    assert(status >= TS_ZOMBIE && status <= TS_READY);
    irq_reset(false);

    // Save the current task
    task_t *task = __current;
    if (task) {
        if (cpu_save(&task->jmpbuf) != 0)
            return;
#ifdef KORA_KRN
        fpu_save(&task->fpu);
#endif

        // TODO -- Register elapsed time !
        if (status == TS_ZOMBIE)
            task_ended(task);

        splock_lock(&sch->sch_lock);
        if (status != TS_READY && task->wakeup) {
            // Already awake, see scheduler_add()
            task->wakeup = false;
            status = TS_READY;
        }
        if (task->ended) {
            task->status = TS_ZOMBIE;
        } else if (status == TS_READY) {
            ll_enqueue(&sch->sch_queue, &task->sch_node);
            task->status = TS_READY;
            // .. SYSCALL LOGS IS INTERRUPTED...
            if (task->sc_log[0] != '\0') {
                strncat(task->sc_log, " .....", SCLOG_SIZE - 1 - strlen(task->sc_log));
                kprintf(-1, "Task.%d] \033[96m%s\033[0m\n", task->pid, task->sc_log);
                task->sc_log[0] = '\0';
            }
        } else {
            task->status = status;
        }
    } else {
        splock_lock(&sch->sch_lock);
    }

    // Restore next task
    task = ll_dequeue(&sch->sch_queue, task_t, sch_node);
    if (task)
        task->status = TS_RUNNING;
#ifdef KORA_KRN
    // The lock is kept until we have left this stack: another processor could take
    // the previous task, or release it if it has ended.
    clock_state(task == NULL ? CKS_IDLE : CKS_SYS);
    kcpu()->task = task;
    irq_zero();
    if (task == NULL) {
        mmu_context(NULL);
        smp_sleep();
        cpu_halt(&sch->sch_lock);
    } else {
        fpu_load(&task->fpu);
        cpu_restore(&task->jmpbuf, &sch->sch_lock, mmu_switch(task->vmsp));
    }
#else
    splock_unlock(&sch->sch_lock);
    irq_zero();
    clock_state(task == NULL ? CKS_IDLE : CKS_SYS);
    __current = task;
#endif
}
EXPORT_SYMBOL(scheduler_switch, 0);
