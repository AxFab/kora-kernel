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
#include <kernel/syscalls.h>

#include <kernel/mman.h>
#include <bits/io.h>

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

static int copystr(bool access, const char *value, char *buf, size_t len)
{
    if (!access || len < strlen(value) + 1) {
        errno = access ? EINVAL : EPERM;
        return -1;
    }
    strncpy(buf, value, len);
    return 0;
}

static int copyresources(char *buf, size_t len)
{
    struct resources *res = (void *)buf;
    if (len < sizeof(struct resources)) {
        errno = EINVAL;
        return -1;
    }
    res->pages_total = __mmu.pages_amount;
    res->pages_free = __mmu.free_pages;
    res->heap_used = heap_used();
    res->kernel_maps = __mmu.kspace->v_size;
    res->inode_refs = __vfs_share->inode_refs;
    res->tasks = __scheduler.task_tree.count_;
    res->zombies = __scheduler.sch_zombie.count_;
    return 0;
}

static int copypid(char *buf, size_t len)
{
    if (len < sizeof(int)) {
        errno = EINVAL;
        return -1;
    }
    // Threads are known by their process
    task_t *task = __current;
    while (task->is_thread && task->parent != NULL)
        task = task->parent;
    *(int *)buf = task->pid;
    return 0;
}

long sys_ginfo(unsigned info, char *buf, size_t len)
{
    if (vmsp_check(__current->vmsp, buf, len, VM_WR) != 0)
        return -1;

    switch (info) {
    case SNFO_ARCH:
        return copystr(true, __ARCH, buf, len);
    // case SNFO_GITH:
    //    return copystr(true, _GITH_, buf, len);
    case SNFO_SNAME:
        return copystr(true, "Kora", buf, len);
    // case SNFO_VERSION:
    //     return copystr(true, _MP_ " Kora core " _VTAG_ "-" _GITH_ " ("_DATE_")", buf, len);
    // case SNFO_RELEASE:
    //     return copystr(true, _VTAG_"-"__ARCH, buf, len);
    case SNFO_OSNAME:
        return copystr(true, "KoraOS", buf, len);
    // case SNFO_USER:
    case SNFO_PWD:
        return vfs_readpath(__current->fsa, ".", __current->user, buf, MIN(len, PAGE_SIZE), false);
    case SNFO_RESOURCES:
        return copyresources(buf, len);
    case SNFO_PID:
        return copypid(buf, len);
    // case SNFO_USERNAME:
        // case SNFO_USERMAIL:
        // case SNFO_HOSTNAME:
    // case SNFO_DOMAIN:
    default:
        errno = EINVAL;
        return -1;
    }
}

long sys_sinfo(unsigned info, const char *buf, size_t len)
{
    // All the values are texts
    if (vmsp_check_str(__current->vmsp, buf, MIN(len, 4096)) != 0)
        return -1;

    switch (info) {
    // case SNFO_HOSTNAME:
    // case SNFO_DOMAIN:
    case SNFO_PWD:
        return vfs_chdir(__current->fsa, buf, NULL, false);
    default:
        errno = EINVAL;
        return -1;
    }
}

long sys_syslog(const char *log)
{
    if (vmsp_check_str(__current->vmsp, log, 4096) != 0)
        return -1;

    kprintf(KL_USR, "Task.%d] %s\n", __current->pid, log);
    return 0;
}



int sys_xtime(int name, xtime_t *ptime)
{
    if (vmsp_check(__current->vmsp, ptime, sizeof(xtime_t), VM_WR) != 0)
        return -1;

    if (name < XTIME_CLOCK || name > XTIME_UPTIME) {
        errno = EINVAL; // Nobody measures the time used by a thread yet
        return -1;
    }
    *ptime = xtime_read(name);
    return 0;
}
