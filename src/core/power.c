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
#include <kernel/vfs.h>
#include <kernel/errno.h>
#include <kernel/signum.h>
#include <kernel/syscalls.h>
#include <bits/atomic.h>

#define POWER_STEP MSEC_TO_USEC(10) // Between two looks at the processes
#define POWER_KILL_DELAY 5000 // For the processes which are inside the kernel (ms)
#define POWER_DELAY_MAX 60000

void cpu_power(bool reboot);

static atomic_int power_state; // Zero until the computer stops
static long power_delay;
static atomic_int power_button;

/* The computer is stopping, no process can start */
bool power_stopping(void)
{
    return power_state != 0;
}

/* Send a signal to all the processes, and wait for them. Returns true when they
 * have all ended, so they have closed their files. */
static bool power_end(unsigned signum, long delay)
{
    int count = task_raise_all(signum);
    task_raise_all(SIGCONT); // Those which are stopped must see it
    if (count != 0)
        kprintf(KL_MSG, "Send the signal %d to %d task(s)\n", signum, count);
    xtime_t limit = xtime_read(XTIME_CLOCK) + MSEC_TO_USEC(delay);
    while (count != 0 && xtime_read(XTIME_CLOCK) < limit) {
        sleep_timer(POWER_STEP);
        count = task_raise_all(signum == SIGKILL ? SIGKILL : 0); // Some were starting
    }
    return count == 0;
}

static _Noreturn void power_task(size_t type)
{
    // We were started by a process, forget its working directory
    fs_anchor_t *fsa = __current->fsa;
    __current->fsa = NULL;
    if (fsa != NULL)
        vfs_close_vfs(fsa);

    if (!power_end(SIGTERM, power_delay) && !power_end(SIGKILL, POWER_KILL_DELAY))
        kprintf(KL_ERR, "Some tasks don't stop\n");
    if (vfs_shutdown() == 0)
        kprintf(KL_MSG, "All the volumes are unmounted\n");

    kprintf(KL_MSG, type == SPW_REBOOT ? "Reboot\n" : "Power off\n");
    cpu_power(type == SPW_REBOOT);
    kprintf(KL_MSG, "You can turn off the computer\n");
    for (;;)
        sleep_timer(MSEC_TO_USEC(1000));
}

/* Stop the computer. The processes have `delay` milliseconds to end by themselves. */
int power_start(unsigned type, long delay)
{
    if ((type != SPW_SHUTDOWN && type != SPW_REBOOT) || delay < 0 || delay > POWER_DELAY_MAX) {
        errno = EINVAL;
        return -1;
    }
    if (atomic_xchg(&power_state, 1) != 0) {
        errno = EALREADY;
        return -1;
    }
    power_delay = delay;
    task_start("power", power_task, (void *)(size_t)type);
    return 0;
}

/* Called by an interruption, which can't start a task */
void power_button_pressed(void)
{
    atomic_store(&power_button, 1);
}

/* Called from time to time by a task of the kernel */
void power_poll(void)
{
    if (atomic_xchg(&power_button, 0) != 0)
        power_start(SPW_SHUTDOWN, 3000);
}

long sys_power(unsigned type, long delay)
{
    return power_start(type, delay);
}
