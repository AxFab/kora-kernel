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
#include <kernel/memory.h>
#include <kernel/errno.h>
#include <kernel/irq.h>
#include <kernel/syscalls.h>
#include <kernel/core.h>
#include <kora/llist.h>
#include <kernel/signum.h>

extern sys_info_t sysinfo;



syscall_info_t __syscalls_info[] = {
    [SYS_EXIT] = SCALL_ENTRY(exit, ARG_INT, 0, 0, 0, 0, 0, 1),
    [SYS_SPAWN] = SCALL_ENTRY(spawn, ARG_STR, ARG_PTR, ARG_PTR, ARG_PTR, ARG_FLG, ARG_INT, 5),
    [SYS_WAIT] = SCALL_ENTRY(wait, ARG_INT, ARG_PTR, ARG_FLG, 0, 0, ARG_INT, 3),
    [SYS_THREAD] = SCALL_ENTRY(thread, ARG_STR, ARG_PTR, ARG_PTR, ARG_LEN, ARG_FLG, ARG_INT, 5),
    [SYS_SLEEP] = SCALL_ENTRY(sleep, ARG_PTR, ARG_PTR, 0, 0, 0, ARG_INT, 1),

    [SYS_FUTEX_WAIT] = SCALL_ENTRY(futex_wait, ARG_PTR, ARG_INT, ARG_PTR, ARG_FLG, 0, ARG_INT, 4),
    [SYS_FUTEX_REQUEUE] = SCALL_ENTRY(futex_requeue, ARG_PTR, ARG_INT, ARG_INT, ARG_PTR, ARG_FLG, ARG_INT, 5),
    [SYS_FUTEX_WAKE] = SCALL_ENTRY(futex_wake, ARG_PTR, ARG_INT, 0, 0, 0, ARG_INT, 2),

    [SYS_MMAP] = SCALL_ENTRY(mmap, ARG_PTR, ARG_LEN, ARG_FLG, ARG_FD, ARG_LEN, ARG_PTR, 5),
    [SYS_MUNMAP] = SCALL_ENTRY(munmap, ARG_PTR, ARG_LEN, 0, 0, 0, ARG_INT, 2),
    [SYS_MPROTECT] = SCALL_ENTRY(mprotect, ARG_PTR, ARG_LEN, ARG_FLG, 0, 0, ARG_INT, 3),

    [SYS_GINFO] = SCALL_ENTRY(ginfo, ARG_INT, ARG_PTR, ARG_LEN, 0, 0, ARG_INT, 1),
    [SYS_SINFO] = SCALL_ENTRY(sinfo, ARG_INT, ARG_PTR, ARG_LEN, 0, 0, ARG_INT, 1),

    [SYS_OPEN] = SCALL_ENTRY(open, ARG_STR, ARG_FLG, ARG_FLG, 0, 0, ARG_FD, 3),
    [SYS_CLOSE] = SCALL_ENTRY(close, ARG_FD, 0, 0, 0, 0, ARG_INT, 1),
    [SYS_OPENDIR] = SCALL_ENTRY(opendir, ARG_STR, 0, 0, 0, 0, ARG_FD, 1),
    [SYS_READDIR] = SCALL_ENTRY(readdir, ARG_FD, ARG_PTR, ARG_LEN, 0, 0, ARG_INT, 1),
    [SYS_SEEK] = SCALL_ENTRY(seek, ARG_FD, ARG_PTR, ARG_INT, 0, 0, ARG_INT, 3),
    [SYS_READ] = SCALL_ENTRY(read, ARG_FD, ARG_PTR, ARG_LEN, 0, 0, ARG_INT, 1),
    [SYS_WRITE] = SCALL_ENTRY(write, ARG_FD, ARG_PTR, ARG_LEN, 0, 0, ARG_INT, 1),
    [SYS_ACCESS] = SCALL_ENTRY(access, ARG_STR, ARG_FLG, 0, 0, 0, ARG_INT, 2),
    [SYS_FCNTL] = SCALL_ENTRY(ioctl, ARG_FD, ARG_LEN, ARG_PTR, 0, 0, ARG_INT, 3),

    [SYS_PIPE] = SCALL_ENTRY(pipe, ARG_PTR, ARG_FLG, 0, 0, 0, ARG_INT, 2),
    [SYS_FSTAT] = SCALL_ENTRY(fstat, ARG_STR, ARG_PTR, ARG_FLG, 0, 0, ARG_INT, 1),
    [SYS_FDSTAT] = SCALL_ENTRY(fdstat, ARG_FD, ARG_PTR, ARG_FLG, 0, 0, ARG_INT, 1),
    [SYS_MKDIR] = SCALL_ENTRY(mkdir, ARG_STR, ARG_FLG, 0, 0, 0, ARG_INT, 2),
    [SYS_RMDIR] = SCALL_ENTRY(rmdir, ARG_STR, 0, 0, 0, 0, ARG_INT, 1),
    [SYS_UNLINK] = SCALL_ENTRY(unlink, ARG_STR, 0, 0, 0, 0, ARG_INT, 1),
    [SYS_RENAME] = SCALL_ENTRY(rename, ARG_STR, ARG_STR, 0, 0, 0, ARG_INT, 2),
    [SYS_LINK] = SCALL_ENTRY(link, ARG_STR, ARG_STR, 0, 0, 0, ARG_INT, 2),
    [SYS_SYMLINK] = SCALL_ENTRY(symlink, ARG_STR, ARG_STR, 0, 0, 0, ARG_INT, 2),
    [SYS_CHMOD] = SCALL_ENTRY(chmod, ARG_STR, ARG_FLG, 0, 0, 0, ARG_INT, 2),
    [SYS_TRUNCATE] = SCALL_ENTRY(truncate, ARG_STR, ARG_PTR, 0, 0, 0, ARG_INT, 2),
    [SYS_FTRUNCATE] = SCALL_ENTRY(ftruncate, ARG_FD, ARG_PTR, 0, 0, 0, ARG_INT, 2),
    [SYS_READLINK] = SCALL_ENTRY(readlink, ARG_STR, ARG_PTR, ARG_LEN, 0, 0, ARG_INT, 1),
    [SYS_UTIMES] = SCALL_ENTRY(utimes, ARG_STR, ARG_PTR, ARG_FLG, 0, 0, ARG_INT, 3),

    // SYS_SIGRETURN changes the registers, see x86_syscall()
    [SYS_KILL] = SCALL_ENTRY(kill, ARG_INT, ARG_INT, ARG_FLG, 0, 0, ARG_INT, 3),
    [SYS_SIGACTION] = SCALL_ENTRY(sigaction, ARG_INT, ARG_PTR, ARG_PTR, 0, 0, ARG_INT, 3),
    [SYS_SIGPROCMASK] = SCALL_ENTRY(sigprocmask, ARG_INT, ARG_PTR, ARG_PTR, 0, 0, ARG_INT, 3),
    [SYS_ALARM] = SCALL_ENTRY(alarm, ARG_PTR, ARG_PTR, 0, 0, 0, ARG_INT, 1),

    [SYS_XTIME] = SCALL_ENTRY(xtime, ARG_INT, ARG_PTR, 0, 0, 0, ARG_INT, 1),

    [SYS_MOUNT] = SCALL_ENTRY(mount, ARG_STR, ARG_STR, ARG_STR, ARG_STR, ARG_INT, ARG_INT, 5),
    [SYS_UMOUNT] = SCALL_ENTRY(umount, ARG_STR, ARG_FLG, 0, 0, 0, ARG_INT, 2),
    [SYS_MKFS] = SCALL_ENTRY(mkfs, ARG_STR, ARG_STR, ARG_STR, ARG_INT, 0, ARG_INT, 4),

    [SYS_SOCKET] = SCALL_ENTRY(socket, ARG_INT, ARG_FLG, ARG_INT, 0, 0, ARG_FD, 3),
    [SYS_BIND] = SCALL_ENTRY(bind, ARG_FD, ARG_PTR, ARG_LEN, 0, 0, ARG_INT, 3),
    [SYS_CONNECT] = SCALL_ENTRY(connect, ARG_FD, ARG_PTR, ARG_LEN, 0, 0, ARG_INT, 3),
    [SYS_LISTEN] = SCALL_ENTRY(listen, ARG_FD, ARG_INT, 0, 0, 0, ARG_INT, 2),
    [SYS_ACCEPT] = SCALL_ENTRY(accept, ARG_FD, ARG_PTR, ARG_PTR, ARG_FLG, 0, ARG_FD, 1),
    [SYS_SHUTDOWN] = SCALL_ENTRY(shutdown, ARG_FD, ARG_INT, 0, 0, 0, ARG_INT, 2),
    [SYS_SENDMSG] = SCALL_ENTRY(sendmsg, ARG_FD, ARG_PTR, ARG_FLG, 0, 0, ARG_INT, 3),
    [SYS_RECVMSG] = SCALL_ENTRY(recvmsg, ARG_FD, ARG_PTR, ARG_FLG, 0, 0, ARG_INT, 1),
    [SYS_SOCKNAME] = SCALL_ENTRY(sockname, ARG_FD, ARG_PTR, ARG_LEN, ARG_INT, 0, ARG_INT, 1),
    [SYS_SOCKOPT] = SCALL_ENTRY(sockopt, ARG_FD, ARG_LEN, ARG_PTR, ARG_INT, 0, ARG_INT, 4),

    [SYS_POWER] = SCALL_ENTRY(power, ARG_FLG, ARG_INT, 0, 0, 0, ARG_INT, 2),
    [SYS_INSMOD] = SCALL_ENTRY(insmod, ARG_STR, 0, 0, 0, 0, ARG_INT, 1),
    [SYS_RMMOD] = SCALL_ENTRY(rmmod, ARG_STR, ARG_FLG, 0, 0, 0, ARG_INT, 2),
};

// Log the system calls on the serial port, build with -DNOSTRACE to avoid it
#if !defined NDEBUG && !defined NOSTRACE
#define KORA_STRACE
#endif

#ifdef KORA_STRACE

#define SC_STR_MAX 32

/* Add some text to the log of the current system call */
static void scall_log(task_t *task, const char *text)
{
    // The scheduler prints and clears this log when the task is interrupted
    irq_disable();
    size_t len = strnlen(task->sc_log, SCLOG_SIZE - 1);
    strncat(task->sc_log, text, SCLOG_SIZE - 1 - len);
    irq_enable();
}

static void scall_print(task_t *task)
{
    irq_disable();
    kprintf(-1, "Task.%d] \033[96m%s\033[0m\n", task->pid, task->sc_log);
    task->sc_log[0] = '\0';
    irq_enable();
}

/* Show the first characters of a string given by an application, or returns -1 if
 * it can't be read */
static int scall_log_str(task_t *task, const char *str)
{
    char text[SC_STR_MAX + 1];
    long count = strncpy_from_user(text, str, SC_STR_MAX + 1);
    if (count < 0)
        return -1;

    char buf[SC_STR_MAX + 6];
    int i, len = 0;
    buf[len++] = '"';
    for (i = 0; i < SC_STR_MAX && i < count; ++i)
        buf[len++] = text[i] >= ' ' && text[i] < 0x7f ? text[i] : '.';
    buf[len++] = '"';
    if (count > SC_STR_MAX) {
        memcpy(&buf[len], "...", 3);
        len += 3;
    }
    buf[len] = '\0';
    scall_log(task, buf);
    return 0;
}

static void scall_log_arg(task_t *task, char type, long arg)
{
    char tmp[16];
    switch (type) {
    case ARG_INT:
        snprintf(tmp, 16, "%ld", arg);
        break;
    case ARG_FLG:
        snprintf(tmp, 16, "0%lo", arg);
        break;
    case ARG_LEN:
        snprintf(tmp, 16, "0x%lx", arg);
        break;
    case ARG_FD:
        snprintf(tmp, 16, "%ld", arg);
        break;
    case ARG_STR:
        if (arg != 0 && scall_log_str(task, (char *)arg) == 0)
            return;
        // Not a valid string, show the address
        /* fall through */
    case ARG_PTR:
    default:
        if (arg == 0)
            strcpy(tmp, "NULL");
        else
            snprintf(tmp, 16, "@%08lx", arg);
        break;
    }
    scall_log(task, tmp);
}

/* Log the arguments [from, to[ */
static void scall_log_args(task_t *task, syscall_info_t *info, long *args, int from, int to)
{
    for (int i = from; i < to && info->args[i] != ARG_NONE; ++i) {
        if (i != 0)
            scall_log(task, ", ");
        scall_log_arg(task, info->args[i], args[i]);
    }
}

/* Log what we know before the call. The ones which don't return are printed. */
static void scall_enter(task_t *task, syscall_info_t *info, long *args)
{
    task->sc_log[0] = '\0';
    scall_log(task, info->name);
    scall_log(task, "(");
    scall_log_args(task, info, args, 0, info->split);
    if (info->args[5] == ARG_NONE) {
        scall_log(task, ")");
        scall_print(task);
    }
}

/* Complete the log with the result */
static void scall_leave(task_t *task, syscall_info_t *info, long *args, long ret, int err)
{
    if (task->sc_log[0] == '\0')
        scall_log(task, " ..... ");
    scall_log_args(task, info, args, info->split, 5);
    scall_log(task, ") = ");
    if (ret == -1) {
        char msg[48];
        strerror_r(err, msg, 48);
        scall_log(task, "-1 (");
        scall_log(task, msg);
        scall_log(task, ")");
    } else
        scall_log_arg(task, info->args[5], ret);
    scall_print(task);
}

#endif

long irq_syscall(unsigned no, long a1, long a2, long a3, long a4, long a5)
{
    assert(can_sleep());

    task_t *task = __current;
    syscall_info_t *info = NULL;
    // kprintf(-1, "Task.%d] syscall %d\n", task->pid, no);
    if (no < (sizeof(__syscalls_info) / sizeof(syscall_info_t)))
        info = &__syscalls_info[no];

    if (info == NULL || info->scall == NULL) {
        kprintf(-1, "Task.%d] Unknown syscall %d\n", task->pid, no);
        errno = ENOSYS;
        return -1;
    }

#ifdef KORA_STRACE
    // Prepare strace log for debug
    bool strace = no != SYS_READ && no != SYS_WRITE && no != SYS_XTIME;
    long args[] = { a1, a2, a3, a4, a5};
    if (strace)
        scall_enter(task, info, args);
#endif

    assert(can_sleep());
    errno = 0;
    long ret = info->scall(a1, a2, a3, a4, a5);
    assert(can_sleep());

#ifdef KORA_STRACE
    if (strace) {
        int err = errno;
        scall_leave(task, info, args, ret, err);
        errno = err; // Checking the arguments might have changed it
    }
#endif

    return ret;
}
