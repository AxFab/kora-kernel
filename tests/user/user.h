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
#ifndef __TESTS_USER_H
#define __TESTS_USER_H 1

/* What a test program needs to run on the kernel without any library */

enum {
    SYS_EXIT = 0,
    SYS_SLEEP = 1,
    SYS_FUTEX_WAIT = 2,
    SYS_FUTEX_REQUEUE = 3,
    SYS_FUTEX_WAKE = 4,
    SYS_SPAWN = 5,
    SYS_THREAD = 6,
    SYS_MMAP = 7,
    SYS_MUNMAP = 8,
    SYS_GINFO = 10,
    SYS_SINFO = 11,
    SYS_OPEN = 12,
    SYS_CLOSE = 14,
    SYS_OPENDIR = 15,
    SYS_READDIR = 16,
    SYS_SEEK = 17,
    SYS_READ = 18,
    SYS_WRITE = 19,
    SYS_PIPE = 22,
    SYS_FSTAT = 24,
    SYS_XTIME = 25,
    SYS_MKFS = 26,
    SYS_MOUNT = 27,
};

typedef long long xtime_t;

#define MSEC 1000

/* Same as on include/kernel/syscalls.h */
#define SNFO_RESOURCES 5
struct resources {
    unsigned pages_total;
    unsigned pages_free;
    unsigned heap_used;
    unsigned kernel_maps;
    unsigned inode_refs;
    unsigned tasks;
    unsigned zombies;
};

/* Same as on the C library */
#define O_RDONLY 0
#define O_WRONLY 1
#define O_RDWR 2

#define E2BIG 7
#define EBADF 9
#define EFAULT 14
#define EINVAL 22

/* Error of the last system call */
static long sys_errno;

static inline long syscall(int no, long a1, long a2, long a3, long a4, long a5)
{
    long ret, err;
    __asm__ volatile("int $0x40"
                     : "=a"(ret), "=d"(err)
                     : "a"(no), "c"(a1), "d"(a2), "b"(a3), "S"(a4), "D"(a5)
                     : "memory", "cc");
    sys_errno = err;
    return ret;
}

static inline void exit(int code)
{
    for (;;)
        syscall(SYS_EXIT, code, 0, 0, 0, 0);
}

static inline void sleep_us(xtime_t delay)
{
    xtime_t remain = 0;
    syscall(SYS_SLEEP, (long)&delay, (long)&remain, 0, 0, 0);
}

static inline long spawn(const char *program, const char **args, int *streams)
{
    const char *envs[] = { 0 };
    return syscall(SYS_SPAWN, (long)program, (long)args, (long)envs, (long)streams, 0);
}

static inline long read(int fd, void *buf, int len)
{
    return syscall(SYS_READ, fd, (long)buf, len, 0, 0);
}

static inline long write(int fd, const void *buf, int len)
{
    return syscall(SYS_WRITE, fd, (long)buf, len, 0, 0);
}

static inline int pipe(int *fds)
{
    return syscall(SYS_PIPE, (long)fds, 0, 0, 0, 0);
}

static inline int close(int fd)
{
    return syscall(SYS_CLOSE, fd, 0, 0, 0, 0);
}

static inline int open(const char *path, int flags)
{
    return syscall(SYS_OPEN, (long)path, flags, 0, 0, 0);
}

static inline int opendir(const char *path)
{
    return syscall(SYS_OPENDIR, (long)path, 0, 0, 0, 0);
}

/* Private memory, which can be read and written */
static inline void *mmap(int len)
{
    return (void *)syscall(SYS_MMAP, 0, len, 0x10 | 4 | 2, -1, 0);
}

static inline int munmap(void *ptr, int len)
{
    return syscall(SYS_MUNMAP, (long)ptr, len, 0, 0, 0);
}

static inline int resources(struct resources *res)
{
    return syscall(SYS_GINFO, SNFO_RESOURCES, (long)res, sizeof(*res), 0, 0);
}

static inline xtime_t now()
{
    xtime_t time = 0;
    syscall(SYS_XTIME, 0, (long)&time, 0, 0, 0);
    return time;
}

static inline int length(const char *str)
{
    int len = 0;
    while (str[len])
        len++;
    return len;
}

static inline int equals(const char *a, const char *b)
{
    while (*a && *a == *b)
        a++, b++;
    return *a == *b;
}

/* The kernel copies what is written on the output 1 to its log */
static inline void print(const char *str)
{
    write(1, str, length(str));
}

int main(int argc, char **argv);

/* The kernel gives: a null return address, argc, argv, environ */
__asm__(".globl _start\n"
        ".hidden _start\n"
        "_start:\n"
        "    mov %esp, %eax\n"
        "    and $-16, %esp\n"
        "    sub $8, %esp\n"
        "    pushl 8(%eax)\n"
        "    pushl 4(%eax)\n"
        "    call user_start\n");

__attribute__((used)) static void user_start(int argc, char **argv)
{
    exit(main(argc, argv));
}

#endif  /* __TESTS_USER_H */
