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
#include <limits.h>

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

static int copystr(const char *value, char *buf, size_t len)
{
    size_t size = strlen(value) + 1;
    if (len < size) {
        errno = EINVAL;
        return -1;
    }
    return copy_to_user(buf, value, size);
}

static int copyresources(char *buf, size_t len)
{
    struct resources res;
    if (len < sizeof(res)) {
        errno = EINVAL;
        return -1;
    }
    memset(&res, 0, sizeof(res));
    res.pages_total = __mmu.pages_amount;
    res.pages_free = __mmu.free_pages;
    res.heap_used = heap_used();
    res.kernel_maps = __mmu.kspace->v_size;
    res.inode_refs = __vfs_share->inode_refs;
    res.tasks = __scheduler.task_tree.count_;
    res.zombies = __scheduler.sch_zombie.count_;
    return copy_to_user(buf, &res, sizeof(res));
}

static int copypid(char *buf, size_t len)
{
    if (len < sizeof(int)) {
        errno = EINVAL;
        return -1;
    }
    // Threads are known by their process
    int pid = task_process(__current);
    return copy_to_user(buf, &pid, sizeof(int));
}

static int copypwd(char *buf, size_t len)
{
    if (len == 0) {
        errno = EINVAL;
        return -1;
    }
    len = MIN(len, PAGE_SIZE);
    char *path = kalloc(len);
    int ret = vfs_readpath(__current->fsa, ".", __current->user, path, len, false);
    if (ret == 0)
        ret = copy_to_user(buf, path, strnlen(path, len - 1) + 1);
    int err = errno;
    kfree(path);
    errno = err;
    return ret;
}

long sys_ginfo(unsigned info, char *buf, size_t len)
{
    if (check_user(buf, len, VM_WR) != 0)
        return -1;

    switch (info) {
    case SNFO_ARCH:
        return copystr(__ARCH, buf, len);
    // case SNFO_GITH:
    //    return copystr(_GITH_, buf, len);
    case SNFO_SNAME:
        return copystr("Kora", buf, len);
    // case SNFO_VERSION:
    //     return copystr(_MP_ " Kora core " _VTAG_ "-" _GITH_ " ("_DATE_")", buf, len);
    // case SNFO_RELEASE:
    //     return copystr(_VTAG_"-"__ARCH, buf, len);
    case SNFO_OSNAME:
        return copystr("KoraOS", buf, len);
    // case SNFO_USER:
    case SNFO_PWD:
        return copypwd(buf, len);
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
    if (len == 0) {
        errno = EINVAL;
        return -1;
    }
    // All the values are texts
    char *value = strdup_from_user(buf, MIN(len, SYS_PATH_MAX));
    if (value == NULL)
        return -1;

    int ret = -1;
    switch (info) {
    // case SNFO_HOSTNAME:
    // case SNFO_DOMAIN:
    case SNFO_PWD:
        ret = vfs_chdir(__current->fsa, value, NULL, false);
        break;
    case SNFO_CACHES:
        vfs_scavenge(0);
        block_scavenge(INT_MAX);
        ret = 0;
        errno = 0;
        break;
    default:
        errno = EINVAL;
        break;
    }
    int err = errno;
    kfree(value);
    errno = err;
    return ret;
}

long sys_syslog(const char *log)
{
    char *text = strdup_from_user(log, PAGE_SIZE);
    if (text == NULL)
        return -1;

    kprintf(KL_USR, "Task.%d] %s\n", __current->pid, text);
    kfree(text);
    return 0;
}



int sys_xtime(int name, xtime_t *ptime)
{
    if (check_user(ptime, sizeof(xtime_t), VM_WR) != 0)
        return -1;

    if (name < XTIME_CLOCK || name > XTIME_UPTIME) {
        errno = EINVAL; // Nobody measures the time used by a thread yet
        return -1;
    }
    xtime_t time = xtime_read(name);
    return copy_to_user(ptime, &time, sizeof(time));
}
