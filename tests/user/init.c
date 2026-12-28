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

/* First program, started by the kernel. It runs other processes and prints one
 * line for each test, which are read by 'scripts/test-user.sh' */

static char child_path[64];
static int tests = 0;
static int failures = 0;

static void report(const char *name, int success)
{
    char line[80];
    int len = 0;
    const char *head = success ? "[ OK ] " : "[FAIL] ";
    while (*head)
        line[len++] = *head++;
    while (*name && len < 79)
        line[len++] = *name++;
    write(1, line, len);
    tests++;
    if (!success)
        failures++;
}

/* Start a process with a pipe to read its answers */
static long start_child(int input, int *fds, const char *mode, const char *arg)
{
    const char *args[] = { mode, arg, 0 };
    if (pipe(fds) != 0)
        return 0;
    int streams[] = { input, fds[1], fds[1] };
    return spawn(child_path, args, streams);
}

static void close_pipe(int *fds)
{
    close(fds[0]);
    close(fds[1]);
}

static int read_all(int fd, char *buf, int len)
{
    while (len > 0) {
        int ret = read(fd, buf, len);
        if (ret <= 0)
            return -1;
        buf += ret;
        len -= ret;
    }
    return 0;
}

static int answer(int *fds)
{
    char ch = 'n';
    return read_all(fds[0], &ch, 1) == 0 && ch == 'y';
}

// -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=

static void test_spawn()
{
    int fds[2];
    const char *args[] = { "args", "one", "two words", "", 0 };
    int success = pipe(fds) == 0;
    int streams[] = { 0, fds[1], fds[1] };
    success = success && spawn(child_path, args, streams) > 0;
    report("spawn: arguments", success && answer(fds));

    success = spawn("/mnt/not/here", args, streams) <= 0;
    report("spawn: missing program", success);
    streams[0] = 42;
    success = spawn(child_path, args, streams) <= 0;
    report("spawn: bad stream", success);
    close_pipe(fds);

    success = 1;
    for (int i = 0; i < 20 && success; ++i) {
        success = start_child(0, fds, "hello", 0) > 0 && answer(fds);
        close_pipe(fds);
    }
    report("spawn: 20 processes in a row", success);
}

static void test_memory()
{
    int a[2], b[2];
    char addr_a[8], addr_b[8];
    int success = start_child(0, a, "memory", "A") > 0;
    success = success && start_child(0, b, "memory", "B") > 0;
    success = success && answer(a) && answer(b);
    report("memory: two processes don't share their variables", success);

    success = success && read_all(a[0], addr_a, 8) == 0 && read_all(b[0], addr_b, 8) == 0;
    for (int i = 0; i < 8 && success; ++i)
        success = addr_a[i] == addr_b[i];
    report("memory: and use the same addresses", success);
    close_pipe(a);
    close_pipe(b);
}

static void test_scheduler()
{
    int fds[2];
    xtime_t start = now();
    sleep_us(100 * MSEC);
    xtime_t elapsed = now() - start;
    report("scheduler: sleep 100 ms", elapsed >= 90 * MSEC && elapsed < 200 * MSEC);

    /* The other process doesn't stop for 400 ms */
    start = now();
    int success = start_child(0, fds, "spin", 0) > 0;
    sleep_us(100 * MSEC);
    elapsed = now() - start;
    report("scheduler: interrupt a busy process", success && elapsed < 300 * MSEC);
    report("scheduler: which ends normally", success && answer(fds));
    close_pipe(fds);
}

static void test_pipe()
{
    int in[2], fds[2];
    static unsigned char buf[1500];
    int count = 0, len = 0;

    /* More than what a pipe can hold, so both processes have to wait */
    int success = pipe(in) == 0 && start_child(in[0], fds, "read", 0) > 0;
    while (count < 400000 && success) {
        for (len = 0; len < 1500 && count < 400000; ++len, ++count)
            buf[len] = count * 7 + (count >> 8);
        success = write(in[1], buf, len) == len;
    }
    report("pipe: send 400000 bytes to a process", success && answer(fds));
    close_pipe(in);
    close_pipe(fds);
}

static void test_fault(const char *name, const char *title)
{
    int fds[2];
    char ch = 0;
    int success = start_child(0, fds, "fault", name) > 0;
    success = success && read_all(fds[0], &ch, 1) == 0 && ch == 'r';
    sleep_us(50 * MSEC);

    /* Without new answer from the process, we read what we write */
    success = success && write(fds[1], "m", 1) == 1;
    success = success && read_all(fds[0], &ch, 1) == 0 && ch == 'm';
    report(title, success);
    close_pipe(fds);
}

// -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=
/* Look for leaks: do the same thing many times, and compare what the kernel is
 * using before and after. */

#define LOOPS 20

static int put_text(char *line, int len, const char *text)
{
    while (*text)
        line[len++] = *text++;
    return len;
}

static int put_number(char *line, int len, int value)
{
    char digits[12];
    int count = 0;
    unsigned left = value < 0 ? -value : value;
    line[len++] = value < 0 ? '-' : '+';
    do {
        digits[count++] = '0' + left % 10;
        left /= 10;
    } while (left != 0);
    while (count > 0)
        line[len++] = digits[--count];
    return len;
}

/* Print what is still used for each loop, returns zero without any leak.
 * The numbers are rounded up, to see a leak which is not on every loop. */
static int print_leak(const char *name, struct resources *a, struct resources *b, int max_pages)
{
    const struct {
        const char *name;
        int value;
    } diffs[] = {
        { " pages", (int)(a->pages_free - b->pages_free) },
        { " heap bytes", (int)(b->heap_used - a->heap_used) },
        { " kernel mapped pages", (int)(b->kernel_maps - a->kernel_maps) },
        { " inode refs", (int)(b->inode_refs - a->inode_refs) },
        { " tasks", (int)(b->tasks - a->tasks) },
        { " zombies", (int)(b->zombies - a->zombies) },
    };

    char line[200];
    int leaks = 0;
    int len = put_text(line, 0, "[LEAK] ");
    len = put_text(line, len, name);
    len = put_text(line, len, ":");
    for (int i = 0; i < 6; ++i) {
        /* Something released is not a leak */
        if (diffs[i].value <= 0)
            continue;
        len = put_text(line, len, leaks++ ? ", " : " ");
        len = put_number(line, len, (diffs[i].value + LOOPS - 1) / LOOPS);
        len = put_text(line, len, diffs[i].name);
    }
    if (leaks == 0)
        return 0;
    len = put_text(line, len, " each time");
    if (max_pages > 0)
        len = put_text(line, len, " (known)");
    write(1, line, len);
    return diffs[0].value > max_pages * LOOPS ? 2 : 1;
}

/* A known leak is not a failure, unless it takes more than `max_pages` */
static void test_leak(const char *name, int (*action)(), int max_pages)
{
    struct resources before, after;
    /* What is kept once for all (caches, page tables, heap) is not a leak */
    int success = 1;
    for (int i = 0; i < 3; ++i)
        success = success && action() == 0;
    sleep_us(50 * MSEC);
    success = success && resources(&before) == 0;
    for (int i = 0; i < LOOPS && success; ++i)
        success = action() == 0;
    sleep_us(50 * MSEC);
    success = success && resources(&after) == 0;
    if (success) {
        int leak = print_leak(name, &before, &after, max_pages);
        success = leak == 0 || (leak == 1 && max_pages > 0);
    }

    char title[80];
    int len = put_text(title, 0, "leak: ");
    len = put_text(title, len, name);
    title[len] = '\0';
    report(title, success);
}

static int leak_pipe()
{
    int fds[2];
    char ch = 'a';
    int success = pipe(fds) == 0;
    success = success && write(fds[1], &ch, 1) == 1 && read(fds[0], &ch, 1) == 1;
    close_pipe(fds);
    return success ? 0 : -1;
}

static int leak_memory()
{
    volatile char *ptr = mmap(8 * 4096);
    if ((long)ptr == -1)
        return -1;
    for (int i = 0; i < 8; ++i)
        ptr[i * 4096] = i;
    return munmap((void *)ptr, 8 * 4096);
}

static int leak_open()
{
    int fd = open(child_path, 0);
    return fd < 0 ? -1 : close(fd);
}

static int leak_open_missing()
{
    return open("/mnt/not/here", 0) < 0 ? 0 : -1;
}

static int leak_sleep()
{
    sleep_us(MSEC);
    return 0;
}

static int leak_spawn()
{
    int fds[2];
    int success = start_child(0, fds, "hello", 0) > 0 && answer(fds);
    close_pipe(fds);
    return success ? 0 : -1;
}

static int leak_spawn_missing()
{
    int streams[] = { 0, 1, 1 };
    const char *args[] = { 0 };
    return spawn("/mnt/not/here", args, streams) <= 0 ? 0 : -1;
}

static int leak_spawn_fault()
{
    int fds[2];
    char ch = 0;
    int success = start_child(0, fds, "fault", "null") > 0;
    success = success && read_all(fds[0], &ch, 1) == 0 && ch == 'r';
    close_pipe(fds);
    return success ? 0 : -1;
}

static void test_leaks()
{
    test_leak("sleep", leak_sleep, 0);
    test_leak("open a pipe", leak_pipe, 0);
    test_leak("map memory", leak_memory, 0);
    test_leak("open a file", leak_open, 0);
    test_leak("open a missing file", leak_open_missing, 0);
    /* TODO -- Ended processes are not released yet. Once done, use zero here */
    test_leak("run a process", leak_spawn, 10);
    test_leak("run a missing program", leak_spawn_missing, 5);
    test_leak("run a process which crashes", leak_spawn_fault, 10);
}

// -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=

int main(int argc, char **argv)
{
    /* The other program is in the same directory */
    int len = 0, dir = 0;
    for (; argv[0][len] && len < 56; ++len) {
        child_path[len] = argv[0][len];
        if (argv[0][len] == '/')
            dir = len + 1;
    }
    const char *name = "child";
    while (*name)
        child_path[dir++] = *name++;
    child_path[dir] = '\0';

    test_spawn();
    test_memory();
    test_scheduler();
    test_pipe();
    test_fault("null", "fault: write at address zero");
    test_fault("unmapped", "fault: write on unmapped memory");
    test_fault("code", "fault: write on the code");
    test_fault("kernel-read", "fault: read the memory of the kernel");
    test_fault("kernel-write", "fault: write on the memory of the kernel");
    test_fault("divide", "fault: divide by zero");
    test_fault("privilege", "fault: use a privileged instruction");
    test_leaks();

    print(failures == 0 ? "[DONE] success" : "[DONE] failure");
    return failures;
}
