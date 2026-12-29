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
#include "user.h"

/* Program started by 'init', what it does depends of its first argument.
 * It answers on its output: 'y' when all is well, 'n' otherwise. */

static volatile int data[1500] = { 100 };
static volatile int zeros[3000];

static void answer(int success)
{
    write(1, success ? "y" : "n", 1);
}

static void work(int count)
{
    for (volatile int i = 0; i < count; ++i);
}

/* Use the same variables as another process, but with other values */
static void do_memory(int id)
{
    volatile int local = id;
    int success = data[0] == 100;
    for (int i = 0; i < 3000; ++i)
        success = success && zeros[i] == 0;

    for (int i = 0; i < 20 && success; ++i) {
        data[0] = id * 1000 + i;
        data[1499] = id * 2000 + i;
        zeros[2999] = id * 3000 + i;
        work(1000000);
        if (i % 4 == 0)
            sleep_us(MSEC);
        success = data[0] == id * 1000 + i && data[1499] == id * 2000 + i;
        success = success && zeros[2999] == id * 3000 + i && local == id;
    }
    answer(success);

    /* Where is the stack? Two processes should give the same answer */
    char text[8];
    for (int i = 0; i < 8; ++i)
        text[i] = 'a' + (((unsigned long)&local >> (i * 4)) & 0xF);
    write(1, text, 8);
}

/* Keep the processor, without any wait */
static void do_spin()
{
    xtime_t start = now();
    while (now() - start < 400 * MSEC)
        work(100000);
    answer(1);
}

static void do_args(int argc, char **argv)
{
    answer(argc == 5 && equals(argv[2], "one") && equals(argv[3], "two words")
           && equals(argv[4], "") && argv[5] == 0);
}

/* Read a lot of data on the input */
static void do_read(int total)
{
    unsigned char buf[1000];
    int success = 1;
    int count = 0;
    while (count < total && success) {
        int len = read(0, buf, sizeof(buf));
        success = len > 0;
        for (int i = 0; i < len; ++i, ++count)
            success = success && buf[i] == (unsigned char)(count * 7 + (count >> 8));
    }
    answer(success && count == total);
}

/* Only the owner of the seat can give it */
static int failed_give(int fd)
{
    return fcntl(fd, SEAT_GIVE, 1) == -1 && sys_errno == EPERM;
}

/* Use memory which has been unmapped or protected */
static void do_memory_fault(const char *name, const char *program)
{
    volatile char *pages = mmap(3 * 4096);
    pages[0] = pages[4096] = pages[2 * 4096] = 'a';
    if (equals(name, "munmap")) {
        munmap((void *)&pages[4096], 4096);
        pages[4096] = 'b';
    } else if (equals(name, "read-only")) {
        mprotect((void *)&pages[4096], 4096, PROT_READ);
        pages[4096] = 'b';
    } else if (equals(name, "no-access")) {
        mprotect((void *)&pages[4096], 4096, PROT_NONE);
        (void)pages[4096];
    } else if (equals(name, "new-no-access")) {
        pages = mmap_at(0, 4096, MAP_ANONYMOUS | PROT_NONE, -1, 0);
        (void)pages[0];
    } else if (equals(name, "end-of-file")) {
        pages = mmap_at(0, 64 * 4096, PROT_READ, open(program, O_RDONLY), 0);
        (void)pages[63 * 4096];
    } else if (equals(name, "screen-end")) {
        int fd = open("/seat0", O_RDWR);
        long size = fcntl(fd, SEAT_SIZE, 0);
        long length = (((size & 0xffff) * (size >> 16) * 4) + 4095) & ~4095;
        pages = mmap_at(0, length + 4096, PROT_READ | PROT_WRITE | MAP_SHARED, fd, 0);
        pages[length - 4096] = 1;
        pages[length] = 1;
    }
}

/* Do something forbidden, the next lines should never be executed */
static void do_fault(const char *name, const char *program)
{
    write(1, "r", 1);
    if (equals(name, "null"))
        *(volatile int *)0x10 = 1;
    else if (equals(name, "unmapped"))
        *(volatile int *)0xB0000000 = 1;
    else if (equals(name, "kernel-read"))
        (void)*(volatile int *)0xC0001000;
    else if (equals(name, "kernel-write"))
        *(volatile int *)0xC0001000 = 1;
    else if (equals(name, "code"))
        *(volatile char *)main = 0x90;
    else if (equals(name, "divide")) {
        volatile int zero = 0;
        zero = 1 / zero;
    } else if (equals(name, "privilege"))
        __asm__ volatile("cli");
    else
        do_memory_fault(name, program);
    write(1, "s", 1);
}

/* Give the result of a system call to the one who waits for us */
static int do_read_all()
{
    char buf[100];
    int len, total = 0;
    while ((len = read(0, buf, sizeof(buf))) > 0)
        total += len;
    return len == 0 ? total : -1;
}

/* Write until someone tells us to stop */
static int do_write_all()
{
    static char buf[4096];
    while (write(1, buf, sizeof(buf)) > 0);
    return sys_errno;
}

/* Start some processes, but don't wait for them */
static int do_orphans(const char *program)
{
    const char *quick[] = { "exit", "1", 0 };
    const char *slow[] = { "sleep", 0 };
    int streams[] = { 0, 1, 1 };
    for (int i = 0; i < 3; ++i) {
        if (spawn(program, quick, streams) <= 0 || spawn(program, slow, streams) <= 0)
            return 1;
    }
    return 0;
}

static void run_thread(long value)
{
    sleep_us(20 * MSEC);
    data[0] = value;
    exit(value);
}

/* The process ends with its last thread */
static int do_threads()
{
    for (int i = 0; i < 3; ++i) {
        if (thread(run_thread, i) <= 0)
            return 1;
    }
    return 0;
}

/* Wait on a futex at the address chosen by our parent, on private memory or on
 * the file of this program. Returns 1 if someone wakes us up. */
static int do_futex(const char *program, int shared)
{
    int *futex;
    if (shared)
        futex = mmap_at(0, 4096, MAP_SHARED | PROT_READ, open(program, O_RDONLY), 0);
    else
        futex = mmap_at(FUTEX_PAGE, 4096, MAP_ANONYMOUS | MAP_FIXED | PROT_READ | PROT_WRITE, -1, 0);
    if ((long)futex == -1)
        return 2;
    write(1, "r", 1);
    if (futex_wait(futex, *futex, 300 * MSEC) == 0)
        return 1;
    return sys_errno == ETIMEDOUT ? 0 : 3;
}

/* Use the seat given by our parent, which gets it back in different ways */
static void do_seat(const char *mode)
{
    // With "early" the seat is given before it's opened
    char ch;
    if (equals(mode, "early"))
        read(0, &ch, 1);
    int fd = open("/seat0", O_RDWR);
    if (!equals(mode, "early"))
        answer(fd >= 0 && failed_give(fd));
    long size = fcntl(fd, SEAT_SIZE, 0);
    volatile int *pixels = mmap_at(0, (size & 0xffff) * (size >> 16) * 4, PROT_READ | PROT_WRITE | MAP_SHARED, fd, 0);
    pixels[0] = 0x00ff00;
    answer(seat_wait(fd, 1) && seat_damage(fd, 0, 0) == 0);
    if (equals(mode, "pause")) {
        read(0, &ch, 1);
        answer(fcntl(fd, SEAT_LEAVE, 0) == 0 && seat_wait(fd, 0) && failed_give(fd));
        // Still a client, its picture is kept
        answer(seat_damage(fd, 0, 0) == 0 && seat_wait(fd, 1) && pixels[0] == 0x00ff00);
        read(0, &ch, 1);
        close(fd);
        read(0, &ch, 1);
    } else if (equals(mode, "crash"))
        *(volatile int *)0x10 = 1;
}

static int number(const char *text)
{
    int value = 0;
    int sign = *text == '-' ? -1 : 1;
    for (text += *text == '-'; *text; ++text)
        value = value * 10 + *text - '0';
    return value * sign;
}

/* Our environment has those two variables, and nothing else */
static void do_env()
{
    char **envp = environment;
    answer(envp[0] && equals(envp[0], "ONE=1") && envp[1] && equals(envp[1], "TWO=a b") && !envp[2]);
}

/* Give back each line of a terminal, until its end */
static int do_tty()
{
    char buf[100];
    int len, count = 0;
    while ((len = read(0, buf, sizeof(buf))) > 0) {
        write(1, "<", 1);
        write(1, buf, len);
        count++;
    }
    return len == 0 ? count : -1;
}

int main(int argc, char **argv)
{
    const char *mode = argc > 1 ? argv[1] : "";
    if (equals(mode, "memory"))
        do_memory(argv[2][0]);
    else if (equals(mode, "spin"))
        do_spin();
    else if (equals(mode, "args"))
        do_args(argc, argv);
    else if (equals(mode, "length")) {
        int length = 0;
        for (int i = 2; i < argc; ++i)
            for (const char *ptr = argv[i]; *ptr == 'x'; ++ptr)
                length++;
        answer(length == 9 * 2999);
    } else if (equals(mode, "env"))
        do_env();
    else if (equals(mode, "tty"))
        return do_tty();
    else if (equals(mode, "read"))
        do_read(400000);
    else if (equals(mode, "fault"))
        do_fault(argv[2], argv[0]);
    else if (equals(mode, "seat"))
        do_seat(argv[2]);
    else if (equals(mode, "exit"))
        return number(argv[2]);
    else if (equals(mode, "sleep"))
        sleep_us(50 * MSEC);
    else if (equals(mode, "read-all"))
        return do_read_all();
    else if (equals(mode, "write-all"))
        return do_write_all();
    else if (equals(mode, "orphans"))
        return do_orphans(argv[0]);
    else if (equals(mode, "threads"))
        return do_threads();
    else if (equals(mode, "futex"))
        return do_futex(argv[0], equals(argv[2], "shared"));
    else
        answer(equals(mode, "hello"));
    return 0;
}
