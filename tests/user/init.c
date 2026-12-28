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

    print(failures == 0 ? "[DONE] success" : "[DONE] failure");
    return failures;
}
