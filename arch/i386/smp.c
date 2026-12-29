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
#include <kernel/core.h>
#include <kernel/stdc.h>
#include <kernel/tasks.h>
#include <kernel/memory.h>
#include <bits/atomic.h>

/* What the processors ask to each other. Only the first one receives the
 * interruptions of the devices and of the clock, it gives the ticks to others. */

#define SMP_MAX 16

#define APIC_EOI (0xB0 / 4)
#define APIC_SVR (0xF0 / 4)
#define APIC_ICR_LOW (0x300 / 4)
#define APIC_ICR_HIGH (0x310 / 4)
#define ICR_PENDING (1 << 12)
#define ICR_ASSERT (1 << 14)
#define ICR_ALL_OTHERS (3 << 18)

/* See int.asm */
#define IPI_SCHED 123
#define IPI_FLUSH 124
#define IPI_SPURIOUS 128

struct smp_cpu {
    bool online;
    atomic_int idle; // No task, so its memory can be flushed later
    atomic_int kicked; // Idle, but it will soon look for a task
    atomic_int request, done; // Counters of flushes
    atomic_ptr uspace;
};

extern volatile uint32_t *apic_ptr;
void x86_set_cr3(size_t cr3);

static struct smp_cpu smp[SMP_MAX];
static atomic_int smp_count = 0;

/* The destination is only used without any shorthand */
static void ipi_send(int no, uint32_t command)
{
    uint32_t dest = ksys()->cpu_table[no].id;
    while (apic_ptr[APIC_ICR_LOW] & ICR_PENDING)
        atomic_break();
    apic_ptr[APIC_ICR_HIGH] = dest << 24;
    apic_ptr[APIC_ICR_LOW] = command | ICR_ASSERT;
}

static void x86_flush(void)
{
    size_t cr3;
    asm volatile("mov %%cr3, %0; mov %0, %%cr3" : "=r"(cr3) : : "memory");
}

/* The current processor is ready to run some tasks */
void smp_online(void)
{
    struct smp_cpu *cpu = &smp[cpu_no()];
    if (apic_ptr != NULL)
        apic_ptr[APIC_SVR] = (apic_ptr[APIC_SVR] & ~0xFFU) | 0x100 | 0xFF;
    cpu->online = true;
    atomic_inc(&smp_count);
    x86_flush();
}

/* Do what the others are waiting for. Must be called in any loop done without
 * interruptions, else the processors would wait for each other. */
void cpu_poll(void)
{
    if (smp_count <= 1)
        return;
    struct smp_cpu *cpu = &smp[cpu_no()];
    int request = cpu->request;
    if (request != cpu->done) {
        x86_flush();
        atomic_store(&cpu->done, request);
    }
}

/* There is nothing to do. The memory space of the kernel must be loaded. */
void smp_sleep(void)
{
    atomic_store(&smp[cpu_no()].idle, 1);
}

/* An interruption might stop the sleep, to call before anything else */
void smp_wakeup(void)
{
    struct smp_cpu *cpu = &smp[cpu_no()];
    if (cpu->idle == 0)
        return;
    atomic_xchg(&cpu->idle, 0);
    atomic_store(&cpu->kicked, 0);
    cpu_poll();
}

/* There is a task to run: call a processor which has nothing to do */
void cpu_notify(void)
{
    int me = cpu_no();
    if (smp_count <= 1)
        return;
    for (int i = 0; i < SMP_MAX; ++i) {
        if (i != me && smp[i].idle && atomic_xchg(&smp[i].kicked, 1) == 0) {
            ipi_send(i, IPI_SCHED);
            return;
        }
    }
}

/* The clock of the first processor is for everybody */
void cpu_tick(void)
{
    if (smp_count > 1)
        ipi_send(0, ICR_ALL_OTHERS | IPI_SCHED);
}

/* The memory of the kernel, or of the current application, has been changed: wait
 * until nobody uses the previous one. The interruptions must be off. */
void smp_shootdown(bool kernel)
{
    if (smp_count <= 1)
        return;
    int me = cpu_no();
    int requests[SMP_MAX];
    unsigned waiting = 0;
    void *uspace = (void *)smp[me].uspace;
    atomic_ptr_xchg(&smp[me].uspace, uspace); // The change is visible, before we read
    for (int i = 0; i < SMP_MAX; ++i) {
        if (i == me || !smp[i].online || (!kernel && smp[i].uspace != uspace))
            continue;
        requests[i] = atomic_xadd(&smp[i].request, 1) + 1;
        if (smp[i].idle)
            continue;
        ipi_send(i, IPI_FLUSH);
        waiting |= 1 << i;
    }
    for (int i = 0; i < SMP_MAX; ++i) {
        while ((waiting & (1 << i)) && smp[i].done - requests[i] < 0) {
            atomic_break();
            cpu_poll();
        }
    }
}

/* Tell which memory space will be loaded, before to do it */
void smp_uspace(vmsp_t *vmsp)
{
    atomic_ptr_xchg(&smp[cpu_no()].uspace, vmsp);
}

/* Message from another processor, returns true to look for another task */
bool smp_message(int no)
{
    if (no == IPI_SPURIOUS)
        return false;
    apic_ptr[APIC_EOI] = 0;
    cpu_poll();
    return no == IPI_SCHED;
}
