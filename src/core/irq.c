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
#include <kernel/irq.h>
#include <kernel/syscalls.h>
#include <kernel/core.h>
#include <kernel/errno.h>
#include <kora/llist.h>
#include <kernel/signum.h>

extern sys_info_t sysinfo;
int irq_gsi(int isa_irq);

void irq_zero()
{
    cpu_info_t * pc = kcpu();
    pc->irq_semaphore = 0;
}

/* A task can move to another processor at each interruption, so all of those
 * block them first, and only then look for the current processor. */
void irq_reset(bool enable)
{
    __asm_irq_off_;
    cpu_info_t * pc = kcpu();
    assert(pc == NULL || pc->irq_semaphore <= 1);
    if (enable) {
        if (pc)
            pc->irq_semaphore = 0;
        __asm_irq_on_;
    } else {
        if (pc)
            pc->irq_semaphore = 1;
    }
}


bool irq_enable()
{
    cpu_info_t * pc = kcpu();
    if (pc != NULL && sysinfo.is_ready) {
        assert(pc->irq_semaphore > 0);
        if (--pc->irq_semaphore == 0) {
            __asm_irq_on_;
            return true;
        }
    }
    return false;
}

void irq_disable()
{
    if (!sysinfo.is_ready)
        return;
    __asm_irq_off_;
    cpu_info_t * pc = kcpu();
    if (pc != NULL)
        ++pc->irq_semaphore;
}

/* Pause of a loop done without interruptions, until another processor changes
 * something. It might wait for us too. */
void irq_wait()
{
    atomic_break();
#ifdef KORA_KRN
    cpu_poll();
#endif
}


/* Can the current task wait? Not with a spin-lock, nor from an interruption */
bool can_sleep(void)
{
    // Stop the interruptions, else we could read the counter of a processor we just
    // left. Those must not be back if they were already off, see irq_enter().
#ifdef KORA_KRN
    size_t flags;
    asm volatile("pushf; pop %0; cli" : "=r"(flags) : : "memory");
#endif
    cpu_info_t *pc = kcpu();
    bool ret = pc == NULL || !sysinfo.is_ready || pc->irq_semaphore == 0;
#ifdef KORA_KRN
    asm volatile("push %0; popf" : : "r"(flags) : "memory", "cc");
#endif
    return ret;
}

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */
#define IRQ_COUNT 32

typedef void (*irq_handler_t)(void *);

typedef struct irq_record irq_record_t;

struct irq_vector {
    llhead_t list;
    splock_t lock; // Held while the handlers run, but not for the clock
} irqv[IRQ_COUNT];

struct irq_record {
    llnode_t node;
    irq_handler_t func;
    void *data;
};



void irq_register(int no, irq_handler_t func, void *data)
{
    if (no < 0 || no >= IRQ_COUNT)
        return;
    kprintf(KL_IRQ, "Register IRQ%d <%08x(%08x)>\n", no, func, data);
    irq_record_t *record = (irq_record_t *)kalloc(sizeof(irq_record_t));
    record->func = func;
    record->data = data;
    splock_lock(&irqv[no].lock);
    ll_append(&irqv[no].list, &record->node);
    splock_unlock(&irqv[no].lock);
}

/* Once this returns, the handler isn't running and will never be called again. It's
 * not for the clock, whose handler can switch to another task. */
void irq_unregister(int no, irq_handler_t func, void *data)
{
    if (no < 0 || no >= IRQ_COUNT)
        return;
    irq_record_t *record;
    splock_lock(&irqv[no].lock);
    for ll_each(&irqv[no].list, record, irq_record_t, node) {
        if (record->func == func && record->data == data) {
            ll_remove(&irqv[no].list, &record->node);
            break;
        }
    }
    splock_unlock(&irqv[no].lock);
    if (record != NULL)
        kfree(record);
}

/* Is there a handler between those addresses? */
bool irq_code_used(size_t start, size_t length)
{
    bool found = false;
    irq_record_t *record;
    for (int no = 0; no < IRQ_COUNT; ++no) {
        splock_lock(&irqv[no].lock);
        for ll_each(&irqv[no].list, record, irq_record_t, node)
            found = found || (size_t)record->func - start < length;
        splock_unlock(&irqv[no].lock);
    }
    return found;
}


void irq_enter(int no)
{
    assert(no >= 0 && no < IRQ_COUNT);
    assert(can_sleep());
    irq_disable();
    task_t *task = __current;
    int pstatus = no != 0 ? clock_state(CKS_IRQ) : 0;
    // The task might be in the middle of a system call
    int err = errno;

    irq_record_t *record;
    if (irqv[no].list.count_ == 0)
        kprintf(KL_IRQ, "Received IRQ%d, on CPU%d: no handlers.\n", no, cpu_no());
    // else if (no != 0)
    //     kprintf(KL_IRQ, "Received IRQ%d, on CPU%d: %d handler(s).\n", no, cpu_no(), irqv[no].list.count_);

    bool is_clock = no == irq_gsi(0);
    if (!is_clock)
        splock_lock(&irqv[no].lock);
    for ll_each(&irqv[no].list, record, irq_record_t, node)
        record->func(record->data);
    if (!is_clock)
        splock_unlock(&irqv[no].lock);

    if (no != 0)
        clock_state(pstatus);
    assert(__current == task);
    errno = err;
    // If there was a task switch, the interruptions are back and we might be on
    // another processor
    irq_reset(false);
    irq_zero();
}

/* Asked by another processor: give its turn to the next task */
void irq_sched(void)
{
    irq_disable();
    int err = errno;
    scheduler_switch(TS_READY);
    errno = err;
    irq_reset(false);
    irq_zero();
}

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

/* `code` and `addr` are for `struct siginfo` */
void irq_fault(const char *name, unsigned signum, bool usermode, int code, size_t addr)
{
    if (__current == NULL) {
        kprintf(KL_ERR, "Fault on CPU%d: %s\n", cpu_no(), name);
        for (;;);
    }

    kprintf(KL_ERR, "Task.%d] Failure on CPU%d: %s\n", __current->pid, cpu_no(), name);
    if (signum != 0 && usermode)
        signal_fault(signum, code, addr); // Returns if there is a handler to run
    else if (signum != 0)
        task_abort(signum, false);
    else
        scheduler_switch(TS_READY);
}



/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

EXPORT_SYMBOL(irq_enable, 0);
EXPORT_SYMBOL(irq_disable, 0);
EXPORT_SYMBOL(irq_wait, 0);
EXPORT_SYMBOL(irq_register, 0);
EXPORT_SYMBOL(irq_unregister, 0);
