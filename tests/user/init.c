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
static char fpu_path[64];
static char missing_path[64];
static char big_path[64];
static char invalid_path[64];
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

    int pid = 0;
    success = syscall(SYS_GINFO, SNFO_PID, (long)&pid, sizeof(pid), 0, 0) == 0 && pid > 1;
    report("spawn: know our own id", success);
    streams[0] = 0;
    success = spawn("/mnt/not/here", args, streams) == -1 && sys_errno == ENOENT;
    success = success && spawn(invalid_path, args, streams) == -1 && sys_errno == ENOEXEC;
    success = success && spawn(missing_path, args, streams) == -1 && sys_errno == ENOEXEC;
    report("spawn: give the reason of the failure", success);

    struct exitinfo info;
    pid = spawn(big_path, args, streams);
    success = pid > 0 && wait(pid, &info, 0) == pid && info.signum == 0 && info.code == 42;
    report("spawn: a program of more than 4 Mb", success);
    close_pipe(fds);

    success = 1;
    for (int i = 0; i < 20 && success; ++i) {
        success = start_child(0, fds, "hello", 0) > 0 && answer(fds);
        close_pipe(fds);
    }
    report("spawn: 20 processes in a row", success);
    char ch;
    report("spawn: the null device is empty", read(0, &ch, 1) == 0);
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

    /* The pipe has to grow while the first byte isn't at its start */
    static unsigned char data[20000], copy[20000];
    for (int i = 0; i < 20000; ++i)
        data[i] = i * 13 + (i >> 8);
    success = pipe(in) == 0 && write(in[1], data, 4096) == 4096;
    success = success && read_all(in[0], (char *)copy, 1000) == 0;
    success = success && write(in[1], &data[4096], 15904) == 15904;
    success = success && read_all(in[0], (char *)&copy[1000], 19000) == 0;
    for (int i = 0; i < 20000 && success; ++i)
        success = copy[i] == data[i];
    report("pipe: grows without mixing its content", success);
    close_pipe(in);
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

/* Wait for all the processes left by the previous tests */
static void collect()
{
    while (wait(-1, 0, 0) > 0);
}

/* Run a process until its end, returns its exit code */
static int run_child(const char *mode, const char *arg)
{
    const char *args[] = { mode, arg, 0 };
    int streams[] = { 0, 1, 1 };
    struct exitinfo info = { -100, -100 };
    long pid = spawn(child_path, args, streams);
    if (pid <= 0 || wait(pid, &info, 0) != pid || info.signum != 0)
        return -100;
    return info.code;
}

static long start_quiet(const char *mode, const char *arg)
{
    const char *args[] = { mode, arg, 0 };
    int streams[] = { 0, 1, 1 };
    return spawn(child_path, args, streams);
}

static int wait_failed(long pid, int flags, int error)
{
    return wait(pid, 0, flags) == -1 && sys_errno == error;
}

static void test_wait()
{
    struct exitinfo info = { -1, -1 };
    collect();
    report("wait: without any process", wait_failed(-1, 0, ECHILD));

    int success = run_child("exit", "42") == 42 && run_child("exit", "0") == 0;
    report("wait: get the exit code", success && run_child("exit", "-3") == -3);

    long pid = start_quiet("exit", "7");
    sleep_us(50 * MSEC);
    success = pid > 0 && wait(pid, &info, 0) == pid && info.code == 7 && info.signum == 0;
    report("wait: a process already ended", success);
    success = wait_failed(pid, 0, ECHILD) && wait_failed(-1, 0, ECHILD);
    report("wait: only once for each process", success);

    pid = start_quiet("sleep", 0);
    success = pid > 0 && wait(pid, &info, WAIT_NOHANG) == 0 && wait(-1, &info, WAIT_NOHANG) == 0;
    success = success && wait(pid, &info, 0) == pid && wait_failed(-1, WAIT_NOHANG, ECHILD);
    report("wait: WAIT_NOHANG", success);

    /* Any of them, the first to end is the last one started. On a busy computer it
     * might start after the end of another one, so try again. */
    long pids[3];
    success = 0;
    for (int n = 0; n < 4 && !success; ++n) {
        pids[0] = start_quiet("spin", 0);
        pids[1] = start_quiet("sleep", 0);
        pids[2] = start_quiet("exit", "1");
        success = 1;
        for (int i = 0; i < 3; ++i)
            success = wait(-1, 0, 0) == pids[2 - i] && success;
    }
    report("wait: any process, by order of end", success && wait_failed(-1, 0, ECHILD));

    pids[0] = start_quiet("sleep", 0);
    pids[1] = start_quiet("exit", "5");
    success = wait(pids[0], &info, 0) == pids[0] && info.code == 0;
    success = success && wait(pids[1], &info, 0) == pids[1] && info.code == 5;
    report("wait: one process and not another", success && pids[1] > pids[0]);

    pid = start_quiet("fault", "null");
    success = pid > 0 && wait(pid, &info, 0) == pid && info.signum == SIGSEGV;
    pid = start_quiet("fault", "divide");
    success = success && wait(pid, &info, 0) == pid && info.signum == SIGFPE;
    report("wait: get the signal which stopped a process", success);

    success = wait_failed(1, 0, ECHILD) && wait_failed(9999, 0, ECHILD);
    success = success && wait_failed(0, 0, EINVAL) && wait_failed(-2, 0, EINVAL);
    report("wait: wrong arguments", success && wait_failed(-1, 0x100, EINVAL));
}

static void test_orphans()
{
    struct resources before, after;
    collect();
    resources(&before);
    int success = run_child("orphans", 0) == 0 && wait_failed(-1, 0, ECHILD);
    sleep_us(100 * MSEC);
    // The computer might be busy
    for (int i = 0; i < 20; ++i) {
        sleep_us(50 * MSEC);
        resources(&after);
        if (after.tasks == before.tasks)
            break;
    }
    success = success && after.tasks == before.tasks && after.zombies == before.zombies;
    report("wait: the orphans are released", success);
}

static void test_pipe_end()
{
    int in[2], out[2];
    char buf[100];
    struct exitinfo info = { -1, -1 };
    collect();

    /* The process ends, and we see it on the pipe */
    long pid = start_child(0, out, "hello", 0);
    close(out[1]);
    int success = pid > 0 && read(out[0], buf, 100) == 1 && buf[0] == 'y';
    report("pipe: ends with the process", success && read(out[0], buf, 100) == 0);
    close(out[0]);
    wait(pid, 0, 0);

    /* We close the pipe, and the process sees it */
    const char *args[] = { "read-all", 0 };
    success = pipe(in) == 0;
    int streams[] = { in[0], 1, 1 };
    pid = spawn(child_path, args, streams);
    close(in[0]);
    success = success && pid > 0 && write(in[1], buf, 60) == 60;
    sleep_us(20 * MSEC);
    success = success && write(in[1], buf, 40) == 40;
    close(in[1]);
    success = success && wait(pid, &info, 0) == pid && info.code == 100;
    report("pipe: a process reads until the end", success);

    pid = start_child(0, out, "write-all", 0);
    close(out[1]);
    success = pid > 0 && read(out[0], buf, 100) == 100;
    sleep_us(50 * MSEC); /* The process is blocked on a full pipe */
    success = success && wait(pid, 0, WAIT_NOHANG) == 0;
    close(out[0]);
    success = success && wait(pid, &info, 0) == pid && info.code == EPIPE;
    report("pipe: a process can't write without any reader", success);
}

static volatile int shared = 0;

static void end_thread(long value)
{
    shared += value;
    exit(value);
}

static void test_threads()
{
    struct exitinfo info = { -1, -1 };
    collect();
    long pid = thread(end_thread, 5);
    int success = pid > 0 && wait(pid, &info, 0) == pid && info.code == 5 && shared == 5;
    report("thread: wait for its end", success);

    /* What we use is still there */
    int fd = open(child_path, O_RDONLY);
    char *page = mmap(4096);
    page[0] = 'a';
    pid = thread(end_thread, 2);
    success = pid > 0 && wait(pid, &info, 0) == pid && shared == 7;
    char ch = 0;
    success = success && page[0] == 'a' && read(fd, &ch, 1) == 1 && ch == 0x7f;
    report("thread: the memory and the files stay", success);
    munmap(page, 4096);
    close(fd);

    pid = thread(end_thread, 1);
    success = pid > 0 && wait_failed(-1, 0, ECHILD) && wait(pid, 0, 0) == pid;
    report("thread: is not a process", success);
}

static volatile int futexes[2] = { 0, 0 };

static int failed(long ret, int error)
{
    return ret == -1 && sys_errno == error;
}

/* Descriptors which are closed by a thread while another one uses them */

static volatile int closer_fds[2];
static volatile int closer_stop;

static void closer_thread(long value)
{
    (void)value;
    while (!closer_stop) {
        for (int i = 0; i < 2; ++i) {
            int fd = closer_fds[i];
            if (fd > 0) {
                closer_fds[i] = 0;
                close(fd);
            }
        }
        syscall(SYS_SLEEP, (long)&(xtime_t){ 0 }, 0, 0, 0, 0);
    }
    end_thread(0);
}

static void test_closed()
{
    static char entries[2048];
    int fds[2], success = 1;
    closer_stop = 0;
    long pid = thread(closer_thread, 0);
    xtime_t end = now() + 300 * MSEC;
    int count = 0;
    for (; now() < end && success; ++count) {
        int dir = syscall(SYS_OPENDIR, (long)"/", 0, 0, 0, 0);
        int fd = open(child_path, O_RDONLY);
        success = dir > 0 && fd > 0;
        closer_fds[0] = dir;
        closer_fds[1] = fd;
        while (closer_fds[0] != 0 || closer_fds[1] != 0) {
            xtime_t offset = 10;
            syscall(SYS_READDIR, dir, (long)entries, sizeof(entries), 0, 0);
            syscall(SYS_SEEK, fd, (long)&offset, 0, 0, 0);
            char *ptr = (char *)mmap_at(0, 4096, MAP_PRIVATE | PROT_READ, fd, 0);
            if ((long)ptr != -1)
                munmap(ptr, 4096);
        }
    }
    closer_stop = 1;
    success = pid > 0 && wait(pid, 0, 0) == pid && success;
    report("descriptor: closed while it's used", success && count > 0);

    /* All those after the first one are ours */
    int first = open(child_path, O_RDONLY);
    for (count = 0; count < 2000 && pipe(fds) == 0; ++count);
    success = count > 400 && count < 520 && sys_errno == EMFILE;
    success = success && failed(open(child_path, O_RDONLY), EMFILE);
    for (int fd = first; fd < 1024; ++fd)
        close(fd);
    report("descriptor: EMFILE when there are too many", success);
}

static void test_calls()
{
    xtime_t time = -1;
    report("syscall: ENOSYS for an unknown one", failed(syscall(200, 0, 0, 0, 0, 0), ENOSYS)
        && failed(syscall(SYS_WINDOW, 0, 0, 0, 0, 0), ENOSYS));
    int success = syscall(SYS_XTIME, XTIME_MONOTONIC, (long)&time, 0, 0, 0) == 0 && time > 0;
    xtime_t before = time;
    sleep_us(30 * MSEC);
    success = success && syscall(SYS_XTIME, XTIME_MONOTONIC, (long)&time, 0, 0, 0) == 0;
    report("clock: the monotonic one goes on", success && time - before >= 30 * MSEC && time - before < 300 * MSEC);
    report("clock: EINVAL for an unknown one", failed(syscall(SYS_XTIME, 12, (long)&time, 0, 0, 0), EINVAL));
    report("format: only what a driver knows", failed(syscall(SYS_MKFS, (long)child_path, (long)"nothing", 0, 0, 0), ENOSYS)
        && failed(syscall(SYS_MKFS, (long)"/null", (long)"ext2", 0, 0, 0), ENOTBLK));
}

/* -- Signals --------------------------------------------------------------- */
static volatile int signals = 0;
static volatile int last_signal = 0;
static volatile int nested = 0;

static void on_signal(int signum)
{
    signals++;
    last_signal = signum;
}

/* Send another one, then look if its handler was started before our end */
static void on_nested(int signum)
{
    int before = signals;
    kill(getpid(), signum == SIGUSR1 ? SIGUSR2 : SIGUSR1);
    nested = signals != before;
}

static int depth = 0;
static void on_recursive(int signum)
{
    signals++;
    if (++depth < 3)
        kill_thread(0, signum);
    depth--;
}

/* Thread, sends a signal to the first one while it's waiting */
static void send_signal(long signum)
{
    sleep_us(40 * MSEC);
    kill_thread(getpid(), signum);
    exit(0);
}

static void read_signal(long value)
{
    (void)value;
    signals = 0;
    sleep_us(200 * MSEC);
    exit(signals);
}

/* How a process ends, after the signal once it's ready */
static int run_signal(const char *mode, int signum, struct exitinfo *info)
{
    int in[2], out[2];
    char ch;
    pipe(in);
    pipe(out);
    const char *args[] = { "signal", mode, 0 };
    int streams[] = { in[0], out[1], out[1] };
    info->code = info->signum = -1;
    long pid = spawn_flags(child_path, args, streams, SPW_SIGDFL);
    close(out[1]);
    int success = pid > 0;
    if (signum != 0) {
        success = success && read(out[0], &ch, 1) == 1 && ch == 'r';
        sleep_us(20 * MSEC);
        success = success && kill(pid, signum) == 0;
    }
    success = success && wait(pid, info, 0) == pid;
    close(out[0]);
    close_pipe(in);
    return success;
}

static int killed(const char *mode, int signum, int expected)
{
    struct exitinfo info;
    return run_signal(mode, signum, &info) && info.signum == expected;
}

static int ended(const char *mode, int code)
{
    struct exitinfo info;
    return run_signal(mode, 0, &info) && info.signum == 0 && info.code == code;
}

static void test_signals()
{
    collect();
    int me = getpid();
    signal(SIGUSR1, on_signal, 0, 0);
    int success = kill(me, SIGUSR1) == 0 && signals == 1 && last_signal == SIGUSR1;
    report("signal: run a handler", success);
    signal(SIGUSR1, SIG_IGN, 0, 0);
    success = kill(me, SIGUSR1) == 0 && kill(me, SIGCHLD) == 0 && signals == 1;
    report("signal: ignored", success);

    struct sigact action = { on_signal, 0, 0, 0 };
    success = failed(signal(SIGKILL, SIG_IGN, 0, 0), EINVAL) && failed(signal(0, SIG_IGN, 0, 0), EINVAL);
    success = success && failed(signal(32, SIG_IGN, 0, 0), EINVAL) && failed(signal(-1, SIG_IGN, 0, 0), EINVAL);
    success = success && failed(syscall(SYS_SIGACTION, SIGUSR1, (long)&action, 0, 0, 0), EINVAL);
    success = success && failed(signal(SIGUSR1, SIG_IGN, 0, 0x100), EINVAL);
    success = success && failed(syscall(SYS_SIGPROCMASK, 5, (long)&action, 0, 0, 0), EINVAL);
    report("signal: wrong actions", success);
    success = failed(kill(99999, 0), ESRCH) && failed(kill(1, SIGKILL), EPERM) && failed(kill(-1, SIGTERM), EPERM);
    success = success && failed(kill(me, 32), EINVAL) && failed(kill(me, -1), EINVAL);
    success = success && failed(kill(-99999, SIGTERM), ESRCH);
    success = success && failed(kill_thread(1, SIGTERM), ESRCH) && kill(me, 0) == 0 && kill(0, 0) == 0;
    report("signal: wrong targets", success);

    signals = 0;
    signal(SIGUSR1, on_signal, 0, 0);
    success = block(SIG_BLOCK, SIGBIT(SIGUSR1) | SIGBIT(SIGKILL)) == 0;
    kill(me, SIGUSR1);
    kill(me, SIGUSR1);
    success = success && signals == 0 && block(SIG_SETMASK, 0) == SIGBIT(SIGUSR1) && signals == 1;
    report("signal: blocked, then received once", success);

    signals = 0;
    signal(SIGUSR1, on_nested, SIGBIT(SIGUSR2), 0);
    signal(SIGUSR2, on_signal, 0, 0);
    kill(me, SIGUSR1);
    success = signals == 1 && nested == 0 && block(SIG_BLOCK, 0) == 0;
    report("signal: one waits for the end of another", success);
    signals = 0;
    signal(SIGUSR1, on_nested, 0, 0);
    kill(me, SIGUSR1);
    report("signal: or interrupts it", success && signals == 1 && nested == 1);
    signals = 0;
    signal(SIGUSR1, on_recursive, 0, SA_NODEFER);
    kill(me, SIGUSR1);
    report("signal: SA_NODEFER", signals == 3 && depth == 0);
    signals = 0;
    signal(SIGUSR1, on_signal, 0, SA_RESETHAND);
    kill(me, SIGUSR1);
    syscall(SYS_SIGACTION, SIGUSR1, 0, (long)&action, 0, 0);
    report("signal: SA_RESETHAND", signals == 1 && action.handler == SIG_DFL);

    /* During a system call */
    int fds[2];
    char ch = 0;
    pipe(fds);
    signals = 0;
    signal(SIGUSR1, on_signal, 0, 0);
    long pid = thread(send_signal, SIGUSR1);
    success = failed(read(fds[0], &ch, 1), EINTR) && signals == 1 && wait(pid, 0, 0) == pid;
    report("signal: stop a read", success);
    pid = thread(send_signal, SIGUSR1);
    xtime_t delay = 500 * MSEC, remain = 0;
    success = failed(syscall(SYS_SLEEP, (long)&delay, (long)&remain, 0, 0, 0), EINTR);
    success = success && remain > 300 * MSEC && remain < 480 * MSEC && wait(pid, 0, 0) == pid;
    report("signal: stop a sleep", success);
    pid = thread(send_signal, SIGUSR1);
    success = failed(futex_wait(&futexes[0], 0, 1000 * MSEC), EINTR) && wait(pid, 0, 0) == pid;
    report("signal: stop a futex", success);
    long child = start_quiet("signal", "spin");
    pid = thread(send_signal, SIGUSR1);
    success = failed(wait(child, 0, 0), EINTR) && wait(pid, 0, 0) == pid;
    success = kill(child, SIGKILL) == 0 && wait(child, 0, 0) == child && success;
    report("signal: stop a wait", success);
    static char large[70 * 4096];
    pid = thread(send_signal, SIGUSR1);
    success = write(fds[1], large, sizeof(large)) == 64 * 4096 && wait(pid, 0, 0) == pid;
    report("signal: stop a write, with what is done", success);
    close_pipe(fds);

    pipe(fds);
    signals = 0;
    signal(SIGUSR1, on_signal, 0, SA_RESTART);
    pid = thread(send_signal, SIGUSR1);
    const char *args[] = { "fault", "slow", 0 };
    int streams[] = { 0, fds[1], fds[1] };
    child = spawn(child_path, args, streams);
    success = read(fds[0], &ch, 1) == 1 && ch == 'r' && read(fds[0], &ch, 1) == 1 && ch == 's';
    success = success && signals == 1 && wait(pid, 0, 0) == pid && wait(child, 0, 0) == child;
    report("signal: SA_RESTART", success);
    signal(SIGUSR1, SIG_IGN, 0, 0);
    pid = thread(send_signal, SIGUSR1);
    child = spawn(child_path, args, streams);
    success = read(fds[0], &ch, 1) == 1 && ch == 'r' && read(fds[0], &ch, 1) == 1 && ch == 's';
    report("signal: ignored during a read", success && wait(pid, 0, 0) == pid && wait(child, 0, 0) == child);
    close_pipe(fds);

    /* The timer wakes us at the right time after a signal */
    xtime_t start = now();
    sleep_us(100 * MSEC);
    report("signal: the next sleep is complete", now() - start >= 100 * MSEC);
}

static void test_signal_process()
{
    int fds[2];
    char ch;
    struct exitinfo info = { -1, -1 };
    report("signal: end a process which reads", killed("read", SIGTERM, SIGTERM));
    report("signal: end a process which never calls the kernel", killed("spin", SIGINT, SIGINT));
    report("signal: end a process which waits for another", killed("wait", SIGKILL, SIGKILL));
    report("signal: end a process and its threads", killed("threads", SIGTERM, SIGTERM));
    report("signal: a thread which crashes ends its process", killed("thread-fault", 0, SIGSEGV));

    /* The handler runs at any time, and changes nothing */
    long pid = start_child(0, fds, "signal", "count");
    int success = pid > 0 && read(fds[0], &ch, 1) == 1;
    while (success && wait(pid, &info, WAIT_NOHANG) == 0) {
        kill(pid, SIGUSR1);
        sleep_us(10 * MSEC);
    }
    close_pipe(fds);
    report("signal: the registers are restored", success && info.signum == 0 && info.code == 0);

    report("signal: catch a page fault", ended("fault-exit", 40 + SIGSEGV));
    report("signal: catch a division by zero", ended("divide-exit", 40 + SIGFPE));
    report("signal: catch a privileged instruction", ended("privilege-exit", 40 + SIGSEGV));
    report("signal: catch an unknown instruction", ended("illegal-exit", 40 + SIGILL));
    report("signal: go on after a page fault", ended("fault-fix", 0));
    report("signal: a handler which crashes", killed("fault-again", 0, SIGSEGV));
    success = killed("fault-blocked", 0, SIGSEGV) && killed("fault-ignored", 0, SIGSEGV);
    report("signal: a fault can't be blocked or ignored", success);
    success = killed("overflow", 0, SIGSEGV) && killed("lost-stack", 0, SIGSEGV);
    report("signal: no space on the stack", success);
    success = killed("return-lost", 0, SIGSEGV) && killed("return-kernel", 0, SIGSEGV);
    report("signal: a wrong end of handler", success && killed("return-privilege", 0, SIGSEGV));

    /* What a new program keeps */
    const char *args[] = { "signal", "inherit", 0 };
    int streams[] = { 0, 1, 1 };
    signal(SIGUSR1, SIG_IGN, 0, 0);
    signal(SIGUSR2, on_signal, 0, 0);
    block(SIG_SETMASK, SIGBIT(SIGTERM));
    pid = spawn(child_path, args, streams);
    success = wait(pid, &info, 0) == pid && info.code == 3;
    pid = spawn_flags(child_path, args, streams, SPW_SIGDFL);
    success = success && wait(pid, &info, 0) == pid && info.code == 0;
    block(SIG_SETMASK, 0);
    success = success && failed(spawn_flags(child_path, args, streams, 0x100), EINVAL);
    report("signal: kept by a new program", success);

    signals = 0;
    signal(SIGCHLD, on_signal, 0, SA_RESTART);
    success = run_child("exit", "3") == 3 && signals == 1 && last_signal == SIGCHLD;
    pid = thread(end_thread, 1);
    success = success && wait(pid, 0, 0) == pid && signals == 1;
    signal(SIGCHLD, SIG_DFL, 0, 0);
    report("signal: a child has ended", success);

    pipe(fds);
    streams[1] = fds[1];
    args[0] = "write-all";
    pid = spawn_flags(child_path, args, streams, SPW_SIGDFL);
    close_pipe(fds);
    report("signal: write without any reader", wait(pid, &info, 0) == pid && info.signum == SIGPIPE);

    /* A thread takes the signal if the first one can't */
    signal(SIGUSR1, on_signal, 0, 0);
    pid = thread(read_signal, 0);
    block(SIG_BLOCK, SIGBIT(SIGUSR1));
    sleep_us(30 * MSEC);
    kill(getpid(), SIGUSR1);
    success = wait(pid, &info, 0) == pid && info.code == 1;
    block(SIG_SETMASK, 0);
    report("signal: another thread receives it", success && signals == 1);

    /* The first thread has ended, then the others are stopped too */
    struct resources before, after;
    resources(&before);
    pid = start_child(0, fds, "signal", "main-ended");
    success = pid > 0 && read(fds[0], &ch, 1) == 1;
    sleep_us(20 * MSEC);
    success = success && kill(pid, SIGTERM) == 0;
    sleep_us(20 * MSEC);
    success = success && wait(pid, &info, 0) == pid && info.code == 5;
    close_pipe(fds);
    sleep_us(50 * MSEC);
    resources(&after);
    report("signal: end the last threads", success && before.tasks == after.tasks);

    /* Groups: the second one isn't with us */
    const char *sleeping[] = { "signal", "read", 0 };
    pipe(fds);
    int reading[] = { fds[0], 1, 1 };
    long first = spawn_flags(child_path, sleeping, reading, SPW_GROUP | SPW_SIGDFL);
    long other = spawn_flags(child_path, sleeping, reading, SPW_SIGDFL);
    sleep_us(20 * MSEC);
    success = kill(-first, SIGTERM) == 0 && wait(-1, &info, 0) == first && info.signum == SIGTERM;
    sleep_us(20 * MSEC);
    success = success && wait(other, 0, WAIT_NOHANG) == 0 && failed(kill(-first, 0), ESRCH);
    success = success && failed(kill(-other, 0), ESRCH) && kill(other, SIGKILL) == 0;
    success = success && kill(other, 0) == 0 && wait(other, &info, 0) == other && info.signum == SIGKILL;
    close_pipe(fds);
    report("signal: a group of processes", success);
    signal(SIGUSR1, SIG_DFL, 0, 0);
    signal(SIGUSR2, SIG_DFL, 0, 0);
}

/* -- Floating-point -------------------------------------------------------- */
static long start_fpu(const char *mode, const char *arg)
{
    const char *args[] = { mode, arg, 0 };
    int streams[] = { 0, 1, 1 };
    return spawn_flags(fpu_path, args, streams, SPW_SIGDFL);
}

static int fpu(const char *mode, int code, int signum)
{
    struct exitinfo info = { -1, -1 };
    long pid = start_fpu(mode, 0);
    return pid > 0 && wait(pid, &info, 0) == pid && info.signum == signum && (signum != 0 || info.code == code);
}

static void test_fpu()
{
    struct exitinfo info;
    collect();
    report("fpu: a new program has clean registers", fpu("start", 0, 0));

    /* Each one with its own values and rounding mode */
    const char *names[] = { "1", "2", "3", "4" };
    long pids[4];
    int success = 1;
    for (int i = 0; i < 4; ++i)
        pids[i] = start_fpu("keep", names[i]);
    success = fpu("start", 0, 0);
    for (int i = 0; i < 4; ++i)
        success = pids[i] > 0 && wait(pids[i], &info, 0) == pids[i] && info.code == 0 && info.signum == 0 && success;
    report("fpu: four processes keep their registers", success);
    report("fpu: and four threads too", fpu("threads", 0, 0));
    report("fpu: a thread takes the rounding mode", fpu("inherit", 0, 0));
    report("fpu: a signal handler has its own registers", fpu("signal", 0, 0));
    report("fpu: wrong registers after a handler", fpu("corrupt", 0, 0));
    report("fpu: stop on a division by zero", fpu("divide", 0, SIGFPE));
    report("fpu: catch a division by zero", fpu("divide-exit", 40 + SIGFPE, 0));
    // QEMU never raises the exceptions of SSE when it emulates the processor
    report("fpu: catch it with SSE", fpu("divide-simd", 40 + SIGFPE, 0) || fpu("divide-simd", 2, 0));
}

/* -- Futex and timers ------------------------------------------------------ */
static volatile int awake[8];
static volatile int awake_count = 0;

/* Remember the order of the tasks which are woken up */
static void futex_thread(long value)
{
    long ret = futex_wait(&futexes[0], 0, 2000 * MSEC);
    if (ret == 0)
        awake[atomic_add(&awake_count, 1)] = value;
    exit(ret == 0 ? 0 : 1);
}

/* Start threads which are waiting on the first futex, one after the other */
static int start_waiters(long *pids, int count)
{
    int success = 1;
    awake_count = 0;
    for (int i = 0; i < count; ++i) {
        pids[i] = thread(futex_thread, i + 1);
        success = success && pids[i] > 0;
        sleep_us(20 * MSEC);
    }
    return success && awake_count == 0;
}

static int wait_all(long *pids, int count)
{
    int success = 1;
    for (int i = 0; i < count; ++i) {
        struct exitinfo info = { -1, -1 };
        success = wait(pids[i], &info, 0) == pids[i] && info.code == 0 && success;
    }
    return success;
}

/* Is the child woken up by our own futex ? */
static int wake_child(const char *mode, volatile int *futex, long *ret)
{
    int fds[2];
    struct exitinfo info = { -1, -1 };
    long pid = start_child(0, fds, "futex", mode);
    char ch = 0;
    int success = pid > 0 && read(fds[0], &ch, 1) == 1 && ch == 'r';
    sleep_us(50 * MSEC);
    *ret = futex_wake(futex, 1);
    success = success && wait(pid, &info, 0) == pid && info.signum == 0;
    close_pipe(fds);
    return success ? info.code : -1;
}

static void test_futex()
{
    long pids[4], ret;
    xtime_t start = now();
    int success = futex_wait(&futexes[0], 1, 1000 * MSEC) == -1 && sys_errno == EAGAIN;
    report("futex: don't wait if the value has changed", success && now() - start < 100 * MSEC);

    start = now();
    success = futex_wait(&futexes[0], 0, 50 * MSEC) == -1 && sys_errno == ETIMEDOUT;
    xtime_t elapsed = now() - start;
    report("futex: timeout", success && elapsed >= 50 * MSEC && elapsed < 200 * MSEC);

    success = futex_wake(&futexes[0], 1) == 0;
    success = start_waiters(pids, 3) && success;
    success = futex_wake(&futexes[0], 2) == 2 && success;
    sleep_us(50 * MSEC);
    success = success && awake_count == 2;
    // Several processors might run those two at the same time
    int first = awake[0] + awake[1] == 3;
    success = futex_wake(&futexes[0], 5) == 1 && success;
    success = wait_all(pids, 3) && success && awake_count == 3;
    report("futex: wake up the number of tasks asked", success);
    success = success && first && awake[2] == 3;
    report("futex: the first to wait is the first to wake up", success);

    success = start_waiters(pids, 4);
    success = futex_requeue(&futexes[0], 1, 2, &futexes[1]) == 1 && success;
    success = futex_wake(&futexes[0], 9) == 1 && success;
    sleep_us(50 * MSEC);
    success = success && awake_count == 2;
    success = futex_wake(&futexes[1], 9) == 2 && success;
    success = wait_all(pids, 4) && success;
    report("futex: move tasks to another futex", success && awake_count == 4);

    int *page = mmap_at(FUTEX_PAGE, 4096, MAP_ANONYMOUS | MAP_FIXED | PROT_READ | PROT_WRITE, -1, 0);
    page[0] = 0;
    success = wake_child("private", page, &ret) == 0 && ret == 0;
    report("futex: another process with the same address", success);
    munmap(page, 4096);

    int fd = open(child_path, O_RDONLY);
    page = mmap_at(0, 4096, MAP_SHARED | PROT_READ, fd, 0);
    success = wake_child("shared", page, &ret) == 1 && ret == 1;
    report("futex: on a file shared by two processes", success);
    munmap(page, 4096);
    close(fd);

    success = syscall(SYS_FUTEX_WAIT, (long)&futexes[0] + 1, 0, (long)&elapsed, 0, 0) == -1;
    report("futex: wrong alignment", success && sys_errno == EINVAL);
}

/* The next ones block an older kernel */
static void test_futex_limits()
{
    long pids[1];
    int success = futex_wait(&futexes[0], 0, 0) == -1 && sys_errno == ETIMEDOUT;
    report("futex: no time to wait", success);

    success = start_waiters(pids, 1);
    success = futex_requeue(&futexes[0], 0, 1, &futexes[0]) == 0 && success;
    success = futex_wake(&futexes[0], 1) == 1 && success;
    report("futex: move tasks to the same futex", wait_all(pids, 1) && success);
}

static volatile int mutex = 0;
static volatile int counter = 0;
#define LOCKERS 4
#define LOCKS 400

/* Same algorithm as the C library */
static void lock()
{
    int value = atomic_replace(&mutex, 0, 1);
    if (value == 1)
        value = atomic_swap(&mutex, 2);
    while (value != 0) {
        futex_wait(&mutex, 2, -1);
        value = atomic_swap(&mutex, 2);
    }
}

static void unlock()
{
    if (atomic_swap(&mutex, 0) == 2)
        futex_wake(&mutex, 1);
}

static void lock_thread(long value)
{
    for (int i = 0; i < LOCKS; ++i) {
        lock();
        int read = counter;
        if (i % 16 == value)
            sleep_us(0); /* Let the others try to get the lock */
        counter = read + 1;
        unlock();
    }
    exit(0);
}

static void test_locks()
{
    long pids[LOCKERS];
    int success = 1;
    for (int i = 0; i < LOCKERS; ++i) {
        pids[i] = thread(lock_thread, i);
        success = success && pids[i] > 0;
    }
    success = wait_all(pids, LOCKERS) && success;
    report("futex: a lock used by many threads", success && counter == LOCKERS * LOCKS);
}

static void long_thread(long value)
{
    /* On 32 bits, that would be 20 ms */
    futex_wait(&futexes[0], 0, (1LL << 32) + 20 * MSEC);
    awake_count++;
    exit(value);
}

static void test_timers()
{
    /* The clock changes every 10 ms, so look for the worst case */
    int success = 1;
    for (int i = 1; i <= 25 && success; ++i) {
        for (volatile int j = 0; j < i * 20000; ++j);
        xtime_t start = now();
        sleep_us(i * 1700);
        success = now() - start >= i * 1700;
    }
    report("timer: never sleep less than asked", success);

    awake_count = 0;
    long pid = thread(long_thread, 0);
    sleep_us(150 * MSEC);
    success = pid > 0 && awake_count == 0;
    futex_wake(&futexes[0], 1);
    report("timer: more than 32 bits", wait_all(&pid, 1) && success);
}

static int put_text(char *line, int len, const char *text)
{
    while (*text)
        line[len++] = *text++;
    return len;
}

static void test_open()
{
    char buf[4] = { 0 };
    int fd = open(child_path, O_RDONLY);
    int success = fd >= 0 && read(fd, buf, 4) == 4;
    success = success && buf[0] == 0x7f && buf[1] == 'E' && buf[2] == 'L' && buf[3] == 'F';
    report("open: read a file", success);
    report("open: O_RDONLY can't write", write(fd, buf, 4) == -1);

    buf[0] = 0;
    success = syscall(SYS_SEEK, fd, (long)&(xtime_t) { 1 }, 0, 0, 0) == 0;
    success = success && read(fd, buf, 1) == 1 && buf[0] == 'E';
    report("open: seek", success);
    close(fd);

    success = read(fd, buf, 4) == -1 && sys_errno == EBADF;
    report("open: use a closed file", success);

    fd = open("/null", O_WRONLY | O_TRUNC);
    success = fd >= 0 && write(fd, buf, 4) == 4 && close(fd) == 0;
    report("open: truncate a device", success);
}

// -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=
/* The files, on volumes that we format ourselves: /sda and /sdb are empty */

#define DISK "/mnt/disk/"
#define FAT "/mnt/fat/"

static int same_text(const char *a, const char *b)
{
    while (*a && *a == *b) {
        ++a;
        ++b;
    }
    return *a == *b;
}

/* Write a new file */
static int put_file(const char *path, const char *text)
{
    int len = 0;
    while (text[len])
        len++;
    int fd = create(path, O_WRONLY | O_EXCL, 0644);
    int success = fd >= 0 && write(fd, text, len) == len;
    return close(fd) == 0 && success;
}

/* Does this file have this text, and nothing more? */
static int file_is(const char *path, const char *text)
{
    char buf[64];
    int len = 0;
    while (text[len])
        len++;
    int fd = open(path, O_RDONLY);
    int success = fd >= 0 && read(fd, buf, sizeof(buf)) == len;
    for (int i = 0; i < len && success; ++i)
        success = buf[i] == text[i];
    close(fd);
    return success;
}

static int missing(const char *path)
{
    struct filemeta meta;
    return failed(lstat(path, &meta), ENOENT);
}

static int type_of(const char *path)
{
    struct filemeta meta;
    return lstat(path, &meta) == 0 ? meta.ftype : -1;
}

static int same_file(const char *a, const char *b)
{
    struct filemeta one, two;
    return lstat(a, &one) == 0 && lstat(b, &two) == 0 && one.ino == two.ino && one.dev == two.dev;
}

/* Count the entries of a directory, and those with this name */
static int list_dir(const char *path, const char *name, int *found)
{
    static struct dirent entries[4];
    int fd = opendir(path);
    int total = 0;
    long count;
    *found = 0;
    while (fd >= 0 && (count = syscall(SYS_READDIR, fd, (long)entries, sizeof(entries), 0, 0)) > 0) {
        for (int i = 0; i < count; ++i) {
            if (same_text(entries[i].d_name, ".") || same_text(entries[i].d_name, ".."))
                continue;
            total++;
            *found += same_text(entries[i].d_name, name);
        }
    }
    close(fd);
    return fd < 0 ? -1 : total;
}

static void test_files_dir()
{
    int found;
    int success = mkdir(DISK "Kah", 0755) == 0 && type_of(DISK "Kah") == FL_DIR;
    success = success && mkdir(DISK "Kah/Sto", 0755) == 0;
    success = success && list_dir(DISK "Kah", "Sto", &found) == 1 && found == 1;
    report("mkdir: new directories", success);

    success = put_file(DISK "Kah/file", "text") && failed(mkdir(DISK "Kah", 0755), EEXIST);
    success = success && failed(mkdir(DISK "Kah/file", 0755), EEXIST);
    success = success && failed(mkdir(DISK "none/Zig", 0755), ENOENT);
    success = success && failed(mkdir(DISK "Kah/file/Zig", 0755), ENOTDIR);
    success = success && failed(mkdir("", 0755), ENOENT) && failed(mkdir("/", 0755), EEXIST);
    report("mkdir: errors", success);

    static char name[300];
    int len = put_text(name, 0, DISK "Kah/");
    for (int i = 0; i < 270; ++i)
        name[len + i] = 'n';
    success = failed(mkdir(name, 0755), ENAMETOOLONG);
    name[len + 255] = '\0';
    success = success && mkdir(name, 0755) == 0 && rmdir(name) == 0;
    report("mkdir: long names", success);

    success = failed(rmdir(DISK "Kah"), ENOTEMPTY) && failed(rmdir(DISK "Kah/file"), ENOTDIR);
    success = success && failed(rmdir(DISK "none"), ENOENT) && failed(rmdir("/"), EBUSY);
    success = success && failed(rmdir("/mnt/disk"), EBUSY);
    report("rmdir: errors", success);
    success = rmdir(DISK "Kah/Sto") == 0 && missing(DISK "Kah/Sto");
    success = success && list_dir(DISK "Kah", "Sto", &found) == 1 && found == 0;
    report("rmdir: an empty directory", success && failed(rmdir(DISK "Kah/Sto"), ENOENT));

    /* More than a block of names */
    success = mkdir(DISK "many", 0755) == 0;
    for (int n = 0; n < 2; ++n) {
        len = put_text(name, 0, DISK "many/a-name-which-takes-some-place-00");
        name[len] = '\0';
        for (int i = 0; i < 80 && success; ++i) {
            name[len - 2] = '0' + i / 10;
            name[len - 1] = '0' + i % 10;
            success = (n == 0 ? mkdir(name, 0755) : rmdir(name)) == 0;
        }
        success = success && list_dir(DISK "many", "", &found) == (n == 0 ? 80 : 0);
    }
    report("rmdir: a lot of directories", success && rmdir(DISK "many") == 0);
}

static void test_files_unlink()
{
    int found;
    char buf[8];
    struct filemeta meta;
    int success = put_file(DISK "gone", "text") && unlink(DISK "gone") == 0;
    success = success && missing(DISK "gone") && failed(open(DISK "gone", O_RDONLY), ENOENT);
    list_dir(DISK, "gone", &found);
    report("unlink: a file", success && found == 0 && failed(unlink(DISK "gone"), ENOENT));

    success = failed(unlink(DISK "Kah"), EPERM) && failed(unlink("/mnt/disk"), EBUSY);
    success = success && failed(unlink(DISK "Kah/file/Zig"), ENOTDIR);
    report("unlink: errors", success && file_is(DISK "Kah/file", "text"));

    /* Its data stay there for those who use it, the name is free */
    success = put_file(DISK "used", "before");
    int fd = open(DISK "used", O_RDWR);
    success = success && fd >= 0 && unlink(DISK "used") == 0 && put_file(DISK "used", "new");
    success = success && read(fd, buf, 8) == 6 && buf[0] == 'b';
    success = success && write(fd, "more", 4) == 4 && fdstat(fd, &meta) == 0 && meta.size == 10;
    success = success && close(fd) == 0 && file_is(DISK "used", "new") && unlink(DISK "used") == 0;
    report("unlink: a file which is open", success);
}

static void test_files_rename()
{
    struct filemeta before, after;
    int success = put_file(DISK "one", "one") && stat(DISK "one", &before) == 0;
    success = success && rename(DISK "one", DISK "Kah/two") == 0 && missing(DISK "one");
    success = success && stat(DISK "Kah/two", &after) == 0 && before.ino == after.ino;
    report("rename: to another directory", success && file_is(DISK "Kah/two", "one"));

    success = put_file(DISK "old", "old") && rename(DISK "Kah/two", DISK "old") == 0;
    success = success && missing(DISK "Kah/two") && file_is(DISK "old", "one");
    success = success && rename(DISK "old", DISK "old") == 0 && file_is(DISK "old", "one");
    report("rename: replace a file", success);

    success = mkdir(DISK "dir", 0755) == 0 && mkdir(DISK "dir/in", 0755) == 0;
    success = success && put_file(DISK "dir/in/file", "deep");
    success = success && failed(rename(DISK "dir", DISK "dir/in/dir"), EINVAL);
    success = success && failed(rename(DISK "dir", DISK "dir/in"), EINVAL);
    success = success && failed(rename(DISK "dir", DISK "old"), ENOTDIR);
    success = success && failed(rename(DISK "old", DISK "dir"), EISDIR);
    success = success && failed(rename(DISK "dir", DISK "Kah"), ENOTEMPTY);
    success = success && failed(rename(DISK "none", DISK "other"), ENOENT);
    success = success && failed(rename(DISK "old", DISK "none/old"), ENOENT);
    success = success && failed(rename("/mnt/disk", "/mnt/other"), EBUSY);
    report("rename: errors", success && file_is(DISK "old", "one"));

    success = mkdir(DISK "empty", 0755) == 0 && rename(DISK "dir", DISK "empty") == 0;
    success = success && file_is(DISK "empty/in/file", "deep") && missing(DISK "dir");
    success = success && rename(DISK "empty/in", DISK "Kah/in") == 0;
    success = success && file_is(DISK "Kah/in/../in/file", "deep") && rmdir(DISK "empty") == 0;
    report("rename: directories", success);
    success = unlink(DISK "Kah/in/file") == 0 && rmdir(DISK "Kah/in") == 0 && unlink(DISK "old") == 0;
    report("rename: remove what was moved", success);
}

static void test_files_link()
{
    struct filemeta meta;
    int success = put_file(DISK "one", "shared") && link(DISK "one", DISK "Kah/two") == 0;
    success = success && same_file(DISK "one", DISK "Kah/two") && truncate(DISK "Kah/two", 5) == 0;
    success = success && file_is(DISK "one", "share") && unlink(DISK "one") == 0;
    report("link: two names for a file", success && file_is(DISK "Kah/two", "share"));

    success = failed(link(DISK "Kah", DISK "other"), EPERM);
    success = success && failed(link(DISK "Kah/two", DISK "Kah/file"), EEXIST);
    success = success && failed(link(DISK "none", DISK "other"), ENOENT);
    success = success && failed(link(child_path, DISK "other"), EXDEV);
    success = success && failed(link(DISK "Kah/two", "/other"), EPERM);
    report("link: errors", success && missing(DISK "other"));

    success = symlink("Kah/two", DISK "sym") == 0 && type_of(DISK "sym") == FL_LNK;
    success = success && stat(DISK "sym", &meta) == 0 && meta.ftype == FL_REG && meta.size == 5;
    success = success && file_is(DISK "sym", "share") && symlink(DISK "Kah", DISK "to-dir") == 0;
    success = success && file_is(DISK "to-dir/two", "share");
    report("symlink: follow it, or not", success);

    success = failed(symlink("Kah", DISK "sym"), EEXIST) && failed(symlink("", DISK "sym2"), ENOENT);
    success = success && failed(symlink("Kah", DISK "none/sym"), ENOENT);
    success = success && symlink("none", DISK "broken") == 0 && failed(stat(DISK "broken", &meta), ENOENT);
    success = success && symlink("loop", DISK "loop") == 0 && failed(stat(DISK "loop", &meta), ELOOP);
    success = success && lstat(DISK "loop", &meta) == 0 && failed(rmdir(DISK "to-dir"), ENOTDIR);
    report("symlink: errors", success);

    /* The link is removed or moved, never its target */
    success = unlink(DISK "sym") == 0 && unlink(DISK "to-dir") == 0 && unlink(DISK "loop") == 0;
    success = success && rename(DISK "broken", DISK "moved") == 0 && type_of(DISK "moved") == FL_LNK;
    success = success && unlink(DISK "moved") == 0 && file_is(DISK "Kah/two", "share");
    report("symlink: remove it", success && unlink(DISK "Kah/two") == 0);
}

static void test_files_chmod()
{
    char ch;
    const char *file = DISK "Kah/file";
    int success = access(file, R_OK | W_OK) == 0 && failed(access(file, X_OK), EACCES);
    success = success && chmod(file, 0444) == 0 && failed(access(file, W_OK), EACCES);
    success = success && failed(open(file, O_WRONLY), EACCES) && failed(truncate(file, 1), EACCES);
    success = success && file_is(file, "text") && chmod(file, 0200) == 0;
    success = success && failed(open(file, O_RDONLY), EACCES);
    success = success && chmod(file, 0755) == 0 && access(file, R_OK | W_OK | X_OK) == 0;
    report("chmod: a file", success && chmod(file, 0644) == 0);

    /* The access is checked when the file is open */
    int fd = open(file, O_RDONLY);
    success = chmod(file, 0) == 0 && read(fd, &ch, 1) == 1 && ch == 't' && close(fd) == 0;
    success = success && failed(open(file, O_RDONLY), EACCES) && chmod(file, 0644) == 0;
    report("chmod: a file which is open", success);

    /* The names belong to the directory */
    success = chmod(DISK "Kah", 0555) == 0 && file_is(file, "text");
    success = success && failed(create(DISK "Kah/new", O_WRONLY, 0644), EACCES);
    success = success && failed(mkdir(DISK "Kah/new", 0755), EACCES);
    success = success && failed(symlink("file", DISK "Kah/new"), EACCES);
    success = success && failed(link(file, DISK "Kah/new"), EACCES);
    success = success && failed(unlink(file), EACCES) && failed(rename(file, DISK "file"), EACCES);
    report("chmod: a directory which can't be changed", success);
    success = chmod(DISK "Kah", 0644) == 0 && failed(open(file, O_RDONLY), EACCES);
    success = success && failed(chdir(DISK "Kah"), EACCES);
    report("chmod: a directory which can't be crossed", success && chmod(DISK "Kah", 0755) == 0);
    report("chmod: a missing file", failed(chmod(DISK "none", 0644), ENOENT));
}

static void test_files_truncate()
{
    char buf[16];
    const char *file = DISK "size";
    struct filemeta meta;
    int success = put_file(file, "0123456789") && truncate(file, 4) == 0 && file_is(file, "0123");
    success = success && truncate(file, 4) == 0 && truncate(file, 9) == 0;
    int fd = open(file, O_RDWR);
    success = success && read(fd, buf, 16) == 9 && buf[3] == '3';
    for (int i = 4; i < 9 && success; ++i)
        success = buf[i] == '\0'; // Not the previous text
    report("truncate: shorter, then longer", success);

    /* Several pages, with a hole */
    success = truncate(file, 1000000) == 0 && fdstat(fd, &meta) == 0 && meta.size == 1000000;
    success = success && seek(fd, 999998, 0) == 0 && write(fd, "end", 3) == 3;
    success = success && fdstat(fd, &meta) == 0 && meta.size == 1000001;
    success = success && seek(fd, 500000, 0) == 0 && read(fd, buf, 16) == 16;
    for (int i = 0; i < 16 && success; ++i)
        success = buf[i] == '\0';
    success = success && truncate(file, 0) == 0 && stat(file, &meta) == 0 && meta.size == 0;
    success = success && seek(fd, 0, 0) == 0 && read(fd, buf, 16) == 0;
    report("truncate: a large file", success);
    close(fd);

    success = failed(truncate(file, -1), EINVAL) && failed(truncate(DISK "Kah", 0), EISDIR);
    success = success && failed(truncate("/null", 0), EINVAL) && failed(truncate(DISK "none", 0), ENOENT);
    success = success && failed(truncate(file, 1ll << 60), EFBIG);
    report("truncate: errors", success && file_is(file, "") && unlink(file) == 0);
}

static void test_files_stat()
{
    int fds[2];
    char ch;
    struct filemeta meta, other;
    int fd = open(DISK "Kah/file", O_RDONLY);
    int success = fdstat(fd, &meta) == 0 && meta.ftype == FL_REG && meta.size == 4;
    success = success && stat(DISK "Kah/file", &other) == 0;
    success = success && meta.ino == other.ino && meta.dev == other.dev && meta.mtime == other.mtime;
    success = success && read(fd, &ch, 1) == 1 && ch == 't' && close(fd) == 0;
    report("fdstat: a file", success && failed(fdstat(fd, &meta), EBADF));

    fd = opendir(DISK "Kah");
    success = fdstat(fd, &meta) == 0 && meta.ftype == FL_DIR && close(fd) == 0;
    success = success && stat(DISK "Kah", &other) == 0 && meta.ino == other.ino;
    success = success && failed(fdstat(fd, &meta), EBADF);
    report("fdstat: a directory", success);

    fd = open("/null", O_RDONLY);
    success = fdstat(fd, &meta) == 0 && meta.ftype == FL_CHR && close(fd) == 0;
    success = success && pipe(fds) == 0 && fdstat(fds[0], &meta) == 0 && meta.ftype == FL_PIPE;
    close(fds[0]);
    close(fds[1]);
    success = success && failed(fdstat(-1, &meta), EBADF) && failed(fdstat(5000, &meta), EBADF);
    report("fdstat: devices, pipes and wrong descriptors", success);
}

static void test_files_umount()
{
    struct filemeta meta;
    int success = failed(umount(DISK "Kah"), EINVAL) && failed(umount(DISK "none"), ENOENT);
    success = success && failed(umount("/"), EINVAL) && failed(umount("/mnt"), EINVAL);
    success = success && failed(syscall(SYS_UMOUNT, (long)"/mnt/disk", 1, 0, 0, 0), EINVAL);
    report("umount: errors", success);

    success = chdir(DISK "Kah") == 0 && failed(umount("/mnt/disk"), EBUSY);
    success = success && file_is("file", "text") && chdir("/") == 0;
    report("umount: not with the working directory", success);

    success = failed(mount("/sda", "/mnt/other", "ext2"), EBUSY) && failed(mkfs("/sda", "ext2"), EBUSY);
    report("umount: the disk is in use", success && missing("/mnt/other"));

    /* The volume lives until its last file is closed */
    int fd = create(DISK "last", O_RDWR, 0644);
    success = fd >= 0 && umount("/mnt/disk") == 0 && missing("/mnt/disk") && missing(DISK "last");
    success = success && write(fd, "still", 5) == 5 && fdstat(fd, &meta) == 0 && meta.size == 5;
    success = success && failed(mount("/sda", "/mnt/disk", "ext2"), EBUSY);
    success = success && failed(mkfs("/sda", "ext2"), EBUSY) && close(fd) == 0;
    success = success && mount("/sda", "/mnt/disk", "ext2") == 0;
    report("umount: with an open file", success);
    success = file_is(DISK "Kah/file", "text") && file_is(DISK "last", "still");
    report("umount: the files are on the disk", success && unlink(DISK "last") == 0);
}

/* This one has no link, and its own rules for the names */
static void test_files_fat()
{
    struct filemeta meta;
    int success = mkfs("/sdb", "vfat") == 0 && mount("/sdb", "/mnt/fat", "vfat") == 0;
    report("fat: format and mount", success);
    success = mkdir(FAT "Kah", 0755) == 0 && put_file(FAT "Kah/a long name.txt", "0123456789");
    success = success && rename(FAT "Kah/a long name.txt", FAT "other.txt") == 0;
    success = success && truncate(FAT "other.txt", 3) == 0 && file_is(FAT "other.txt", "012");
    success = success && failed(rename(FAT "other.txt", DISK "other.txt"), EXDEV);
    success = success && failed(rmdir(FAT "other.txt"), ENOTDIR) && failed(unlink(FAT "Kah"), EPERM);
    report("fat: change the files", success);
    success = failed(link(FAT "other.txt", FAT "link"), EPERM);
    success = success && failed(symlink("other.txt", FAT "link"), EPERM);
    report("fat: no link", success && missing(FAT "link"));
    success = chmod(FAT "other.txt", 0555) == 0 && failed(open(FAT "other.txt", O_WRONLY), EACCES);
    report("fat: chmod", success && chmod(FAT "other.txt", 0755) == 0);
    success = umount("/mnt/fat") == 0 && mount("/sdb", "/mnt/fat", "vfat") == 0;
    success = success && file_is(FAT "other.txt", "012") && stat(FAT "other.txt", &meta) == 0 && meta.size == 3;
    success = success && unlink(FAT "other.txt") == 0 && rmdir(FAT "Kah") == 0;
    report("fat: umount", success && umount("/mnt/fat") == 0);
}

/* What the C library needs too */
static void test_files_more()
{
    char buf[16];
    struct filemeta meta;
    int success = symlink("Kah/file", DISK "way") == 0 && readlink(DISK "way", buf, 16) == 8;
    success = success && buf[0] == 'K' && buf[7] == 'e' && readlink(DISK "way", buf, 3) == 3;
    report("readlink", success && lstat(DISK "way", &meta) == 0 && meta.ftype == FL_LNK);
    success = failed(readlink(DISK "Kah", buf, 16), EINVAL) && failed(readlink(DISK "none", buf, 16), ENOENT);
    success = success && failed(readlink(DISK "way", (char *)8, 16), EFAULT);
    success = success && failed(readlink(DISK "way", buf, 0), EINVAL);
    report("readlink: errors", success && unlink(DISK "way") == 0);

    int fd = create(DISK "cut", O_RDWR, 0644);
    success = write(fd, "0123456789", 10) == 10 && ftruncate(fd, 4) == 0 && file_is(DISK "cut", "0123");
    success = success && ftruncate(fd, 6) == 0 && fdstat(fd, &meta) == 0 && meta.size == 6;
    success = success && failed(ftruncate(fd, -1), EINVAL);
    /* The rights were checked by open() */
    success = success && chmod(DISK "cut", 0444) == 0 && ftruncate(fd, 2) == 0 && file_is(DISK "cut", "01");
    close(fd);
    report("ftruncate", success);
    fd = open(DISK "cut", O_RDONLY);
    success = fd >= 0 && failed(ftruncate(fd, 0), EINVAL) && close(fd) == 0;
    report("ftruncate: errors", success && failed(ftruncate(fd, 0), EBADF) && failed(ftruncate(1, 0), EINVAL));

    success = stat(DISK "cut", &meta) == 0 && meta.mode == 0444 && meta.links == 1;
    success = success && link(DISK "cut", DISK "cut2") == 0 && stat(DISK "cut", &meta) == 0 && meta.links == 2;
    /* The first programs don't have those two fields */
    meta.mode = meta.links = -7;
    success = success && syscall(SYS_FSTAT, (long)DISK "cut", (long)&meta, STAT_FOLLOW, 0, 0) == 0;
    success = success && meta.mode == -7 && meta.links == -7 && meta.size == 2;
    report("stat: rights and links", success && unlink(DISK "cut2") == 0);

    xtime_t time = 1000000000ll * 1000000;
    success = failed(utimes(DISK "cut", &time, FT_MODIFIED), EACCES) == 0;
    success = success && stat(DISK "cut", &meta) == 0 && meta.mtime == (unsigned long long)time;
    success = success && meta.atime != meta.mtime && utimes(DISK "cut", &time, FT_ACCESSED) == 0;
    success = success && stat(DISK "cut", &meta) == 0 && meta.atime == (unsigned long long)time;
    success = success && utimes(DISK "cut", 0, FT_MODIFIED) == 0 && stat(DISK "cut", &meta) == 0;
    success = success && meta.mtime > (unsigned long long)time;
    report("utimes", success);
    success = failed(utimes(DISK "cut", &time, 0), EINVAL) && failed(utimes(DISK "cut", &time, 1), EINVAL);
    success = success && failed(utimes(DISK "none", &time, FT_MODIFIED), ENOENT);
    success = success && failed(utimes(DISK "cut", (void *)8, FT_MODIFIED), EFAULT);
    report("utimes: errors", success && unlink(DISK "cut") == 0);
}

/* Remove some drivers and load them again. /sda is a volume, nothing is mounted. */
static char driver_path[64];

static const char *driver(const char *name)
{
    int len = 0, slash = 0, slashes = 0;
    for (; child_path[len] && len < 48; ++len) { /* `bin/child` is on the ramdisk */
        driver_path[len] = child_path[len];
        if (child_path[len] == '/')
            slashes = slash, slash = len + 1;
    }
    len = slashes;
    while (*name)
        driver_path[len++] = *name++;
    driver_path[len] = '\0';
    return driver_path;
}

/* Write a partition table on /sdb, which is lost by the next format */
static void test_partitions()
{
    static char table[512];
    struct filemeta meta;
    static const unsigned char entry[16] = { 0, 0, 0, 0, 0x83, 0, 0, 0, 63, 0, 0, 0, 0, 8, 0, 0 };
    for (int i = 0; i < 16; ++i)
        table[446 + i] = entry[i];
    table[510] = 0x55;
    table[511] = (char)0xAA;

    int fd = open("/sdb", O_RDWR);
    int success = fd >= 0 && write(fd, table, 512) == 512 && missing("/sdb1") && fcntl(fd, BLKRRPART, 0) == 0;
    success = success && lstat("/sdb1", &meta) == 0 && meta.ftype == FL_BLK && meta.size == 2048 * 512;
    report("partitions: read a new table", success);
    int part = open("/sdb1", O_RDWR);
    success = part >= 0 && failed(fcntl(fd, BLKRRPART, 0), EBUSY) && write(part, "sector 63", 9) == 9;
    close(fd);
    success = success && failed(rmmod("ide_ata", 0), EBUSY) && close(part) == 0;
    report("partitions: used by a program", success);

    success = rmmod("ide_ata", 0) == 0 && missing("/sdb") && missing("/sdb1") && insmod(driver("ata.ko")) == 0;
    part = open("/sdb1", O_RDONLY);
    success = success && part >= 0 && read(part, table, 512) == 512 && table[0] == 's' && table[8] == '3';
    report("partitions: remove the disks and find them again", success && close(part) == 0);
    success = mkfs("/sdb", "vfat") == 0 && missing("/sdb1");
    report("partitions: format the whole disk", success);
}

static void test_drivers()
{
    struct filemeta meta;
    int success = failed(rmmod("none", 0), ENOENT) && failed(rmmod("ext2", 8), EINVAL);
    success = success && failed(rmmod((char *)8, 0), EFAULT) && failed(insmod(driver("none.ko")), ENOENT);
    success = success && failed(insmod(child_path), ENOEXEC) && failed(insmod(invalid_path), ENOEXEC);
    report("driver: errors", success && failed(insmod(driver("ext2.ko")), EEXIST));
    success = failed(rmmod("vga", RMMOD_TEST), ENOTSUP) && failed(rmmod("vga.ko", 0), ENOTSUP);
    report("driver: this one can't be removed", success);

    success = mount("/sda", "/mnt/disk", "ext2") == 0 && failed(rmmod("ext2", 0), EBUSY);
    success = success && failed(rmmod("ext2", RMMOD_TEST), EBUSY) && failed(rmmod("ata.ko", 0), EBUSY);
    int fd = open(DISK "Kah/file", O_RDONLY);
    char *map = mmap_at(0, 4096, MAP_PRIVATE | PROT_READ, fd, 0);
    success = success && fd >= 0 && umount("/mnt/disk") == 0 && failed(rmmod("ext2.ko", 0), EBUSY);
    success = success && close(fd) == 0 && failed(rmmod("ext2.ko", 0), EBUSY) && map[0] == 't';
    munmap(map, 4096);
    report("driver: used by a volume, a file, a mapping", success);

    success = rmmod("ext2.ko", RMMOD_TEST) == 0 && rmmod("ext2", RMMOD_TEST) == 0 && rmmod("ext2", 0) == 0;
    success = success && failed(rmmod("ext2", 0), ENOENT) && failed(mount("/sda", "/mnt/disk", "ext2"), ENOSYS);
    success = success && failed(mkfs("/sda", "ext2"), ENOSYS);
    report("driver: remove a file system", success);
    success = insmod(driver("ext2.ko")) == 0 && mount("/sda", "/mnt/disk", "ext2") == 0;
    success = success && file_is(DISK "Kah/file", "text") && umount("/mnt/disk") == 0;
    report("driver: load it again", success);

    /* The disks are on the root, someone could have opened them */
    fd = open("/sda", O_RDONLY);
    success = (fd < 0 || failed(rmmod("ata", 0), EBUSY) || failed(rmmod("ide_ata", 0), EBUSY));
    if (fd >= 0)
        close(fd);
    success = success && rmmod("ide_ata", 0) == 0 && missing("/sda") && missing("/sdb");
    report("driver: remove the disks", success);
    success = insmod(driver("ata.ko")) == 0 && lstat("/sda", &meta) == 0 && meta.ftype == FL_BLK;
    success = success && mount("/sda", "/mnt/disk", "ext2") == 0 && file_is(DISK "Kah/file", "text");
    report("driver: find the disks again", success && umount("/mnt/disk") == 0);
}

/* The files of the kernel, and those which can only be read */
static void test_files_fixed()
{
    char dir[64];
    int len = 0;
    for (int i = 0; child_path[i]; ++i) {
        dir[i] = child_path[i];
        if (dir[i] == '/')
            len = i + 1;
    }
    dir[put_text(dir, len, "new")] = '\0';
    int success = failed(mkdir(dir, 0755), EROFS) && failed(symlink("child", dir), EROFS);
    success = success && failed(link(child_path, dir), EROFS) && failed(rename(child_path, dir), EROFS);
    success = success && failed(unlink(child_path), EROFS) && failed(chmod(child_path, 0), EROFS);
    success = success && failed(create(dir, O_WRONLY, 0644), EROFS);
    long ret = truncate(child_path, 0);
    success = success && ret == -1 && (sys_errno == EROFS || sys_errno == EACCES);
    dir[len - 1] = '\0';
    success = success && failed(rmdir(dir), EROFS);
    report("files: a read-only volume", success && access(child_path, R_OK) == 0);

    success = failed(mkdir("/new", 0755), EPERM) && failed(symlink("null", "/new"), EPERM);
    success = success && failed(unlink("/null"), EPERM) && failed(rmdir("/disk"), EPERM);
    success = success && failed(rename("/null", "/new"), EPERM) && failed(chmod("/null", 0), EPERM);
    report("files: the devices", success && access("/null", R_OK | W_OK) == 0);
}

static void test_files()
{
    int success = mkfs("/sda", "ext2") == 0 && mount("/sda", "/mnt/disk", "ext2") == 0;
    report("files: format and mount", success);
    test_files_fixed();
    if (!success)
        return;
    test_files_dir();
    test_files_unlink();
    test_files_rename();
    test_files_link();
    test_files_chmod();
    test_files_truncate();
    test_files_stat();
    test_files_more();
    test_files_umount();
    test_files_fat();
    /* It keeps `Kah/file`, for the tests below */
    report("files: umount", umount("/mnt/disk") == 0);
    test_drivers();
    test_partitions();
}

/* All the ways to give a wrong pointer to the kernel */
static void test_pointers()
{
    static const struct {
        const char *name;
        int no;
        int nargs;
        char args[6]; /* W: write there, R: read there, S: string, 0: zero,
                       * F: a file, D: a directory, N: a name, P: a valid pointer,
                       * L: a length */
    } calls[] = {
        { "sleep", SYS_SLEEP, 1, "R0" },
        { "sleep (remain)", SYS_SLEEP, 2, "PW" },
        { "alarm", SYS_ALARM, 2, "R0" },
        { "alarm (remain)", SYS_ALARM, 2, "PW" },
        { "futex_wait", SYS_FUTEX_WAIT, 4, "R0P0" },
        { "futex_wait (timeout)", SYS_FUTEX_WAIT, 4, "P0R0" },
        { "futex_requeue", SYS_FUTEX_REQUEUE, 5, "R0000" },
        { "futex_requeue (target)", SYS_FUTEX_REQUEUE, 5, "P00R0" },
        { "futex_wake", SYS_FUTEX_WAKE, 2, "R0" },
        { "spawn", SYS_SPAWN, 5, "SPPP0" },
        { "spawn (args)", SYS_SPAWN, 5, "PRPP0" },
        { "spawn (envs)", SYS_SPAWN, 5, "PPRP0" },
        { "spawn (streams)", SYS_SPAWN, 5, "PPPR0" },
        { "thread (name)", SYS_THREAD, 5, "SPPL0" },
        { "thread (params)", SYS_THREAD, 5, "0PRL0" },
        { "ginfo", SYS_GINFO, 3, "4WL" },
        { "sinfo", SYS_SINFO, 3, "4SL" },
        { "open", SYS_OPEN, 3, "S00" },
        { "access", SYS_ACCESS, 2, "S0" },
        { "opendir", SYS_OPENDIR, 1, "S" },
        { "readdir", SYS_READDIR, 3, "DWL" },
        { "seek", SYS_SEEK, 3, "FW0" },
        { "read", SYS_READ, 3, "FWL" },
        { "write", SYS_WRITE, 3, "FRL" },
        { "pipe", SYS_PIPE, 2, "W0" },
        { "fstat", SYS_FSTAT, 3, "SP0" },
        { "fstat (result)", SYS_FSTAT, 3, "NW0" },
        { "fdstat", SYS_FDSTAT, 2, "FW" },
        { "fdstat (directory)", SYS_FDSTAT, 2, "DW" },
        { "mkdir", SYS_MKDIR, 2, "S0" },
        { "rmdir", SYS_RMDIR, 1, "S" },
        { "unlink", SYS_UNLINK, 1, "S" },
        { "rename", SYS_RENAME, 2, "SP" },
        { "rename (destination)", SYS_RENAME, 2, "PS" },
        { "link", SYS_LINK, 2, "SP" },
        { "link (name)", SYS_LINK, 2, "PS" },
        { "symlink", SYS_SYMLINK, 2, "SP" },
        { "symlink (name)", SYS_SYMLINK, 2, "PS" },
        { "chmod", SYS_CHMOD, 2, "S0" },
        { "truncate", SYS_TRUNCATE, 2, "SP" },
        { "truncate (length)", SYS_TRUNCATE, 2, "PR" },
        { "umount", SYS_UMOUNT, 2, "S0" },
        { "xtime", SYS_XTIME, 2, "0W" },
        { "wait", SYS_WAIT, 3, "0W0" },
        { "sigaction", SYS_SIGACTION, 3, ":R0" },
        { "sigaction (previous)", SYS_SIGACTION, 3, ":0W" },
        { "sigprocmask", SYS_SIGPROCMASK, 3, "0R0" },
        { "sigprocmask (previous)", SYS_SIGPROCMASK, 3, "00W" },
        { "mkfs", SYS_MKFS, 4, "SPP0" },
        { "mkfs (type)", SYS_MKFS, 4, "PSP0" },
        { "mkfs (options)", SYS_MKFS, 4, "PPS0" },
        { "mount", SYS_MOUNT, 5, "SPPP0" },
        { "mount (directory)", SYS_MOUNT, 5, "PSPP0" },
        { "mount (type)", SYS_MOUNT, 5, "PPSP0" },
        { "mount (options)", SYS_MOUNT, 5, "PPPS0" },
    };

    /* A page, without anything after it */
    char *pages = mmap(4096);
    char *next = mmap(4096);
    report("pointers: map two pages in a row", next == pages + 4096);
    munmap(next, 4096);
    for (int i = 0; i < 4096; ++i)
        pages[i] = 'a';

    /* Zeros, which are good enough for any other pointer */
    static long zeros[256];
    int fd = open(child_path, O_RDONLY);
    int dir = opendir("/mnt");
    char ch;
    report("pointers: a directory is not a file", read(dir, &ch, 1) == -1 && sys_errno == EBADF);
    report("pointers: open a directory", dir >= 0);

    const int count = sizeof(calls) / sizeof(calls[0]);
    for (int i = 0; i < count; ++i) {
        const long bad[] = {
            8,                          /* Almost null */
            0x7ffffff0,                 /* Not mapped */
            (long)0xffffffff,           /* The end of the memory */
            (long)0x00102000,           /* The code of the kernel */
            (long)(pages + 4096 - 1),   /* Starts well, but goes too far */
            (long)&test_pointers,       /* Can't be written */
        };
        int success = 1;
        for (int j = 0; j < 6 && success; ++j) {
            long args[5] = { 0 };
            int skip = 0;
            for (int k = 0; k < calls[i].nargs && calls[i].args[k]; ++k) {
                switch (calls[i].args[k]) {
                case 'R':
                case 'S':
                    skip = j == 5; /* The code can be read */
                case 'W':
                    args[k] = bad[j];
                    break;
                case 'P': args[k] = (long)zeros; break;
                case 'F': args[k] = fd; break;
                case 'N': args[k] = (long)child_path; break;
                case 'D': args[k] = dir; break;
                case 'L': args[k] = 600; break;
                default: args[k] = calls[i].args[k] - '0'; break;
                }
            }
            if (skip)
                continue;
            long ret = syscall(calls[i].no, args[0], args[1], args[2], args[3], args[4]);
            success = ret == -1 && sys_errno == EFAULT;
        }

        char title[80];
        int len = put_text(title, 0, "pointers: ");
        len = put_text(title, len, calls[i].name);
        title[len] = '\0';
        report(title, success);
    }

    int success = read(fd, zeros, -1) == -1 && sys_errno == EINVAL;
    success = success && write(1, zeros, -1) == -1 && sys_errno == EINVAL;
    report("pointers: negative length", success);

    /* But several mappings in a row are fine */
    next = mmap(4096);
    success = next == pages + 4096 && read(fd, pages + 2048, 4096) == 4096;
    report("pointers: read over two mappings", success);
    munmap(next, 4096);
    munmap(pages, 4096);
    close(fd);
    close(dir);

    /* Too many arguments, or too large */
    static char large[3000];
    const char *args[13];
    for (int i = 0; i < 12; ++i)
        args[i] = large;
    args[12] = 0;
    int streams[] = { 0, 1, 1 };
    for (int i = 0; i < 2999; ++i)
        large[i] = 'x';
    success = spawn(child_path, args, streams) <= 0 && sys_errno == E2BIG;
    report("pointers: spawn with too many arguments", success);

    /* A lot of them, more than a page */
    int fds[2];
    pipe(fds);
    streams[1] = fds[1];
    args[0] = "length";
    args[10] = 0;
    success = spawn(child_path, args, streams) > 0 && answer(fds);
    report("spawn: large arguments", success);
    close_pipe(fds);

    static char params[8000];
    long ret = syscall(SYS_THREAD, 0, (long)&test_pointers, (long)params, 8000, 0);
    report("pointers: thread with too many parameters", ret == -1 && sys_errno == E2BIG);
}

// -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=
/* The kernel tells if a page can be used, and doesn't stop us otherwise */

static int probe[2];

static int can_read(const volatile char *ptr)
{
    char ch;
    return write(probe[1], (void *)ptr, 1) == 1 && read(probe[0], &ch, 1) == 1;
}

static int can_write(volatile char *ptr)
{
    char ch = 'p';
    write(probe[1], &ch, 1);
    if (read(probe[0], (void *)ptr, 1) == 1)
        return 1;
    read(probe[0], &ch, 1);
    return 0;
}

/* Look which ones of the pages are still mapped: "+-+" */
static int mapped(const char *pages, const char *expected)
{
    for (int i = 0; expected[i]; ++i) {
        if (can_read(&pages[i * 4096]) != (expected[i] == '+'))
            return 0;
    }
    return 1;
}

static char *map_pages(int count)
{
    char *pages = mmap(count * 4096);
    for (int i = 0; i < count; ++i)
        pages[i * 4096] = 'a' + i;
    return pages;
}

static void test_munmap()
{
    char *pages = map_pages(3);
    int success = munmap(pages, 1) == 0 && mapped(pages, "-++");
    report("munmap: the length is rounded up", success);
    munmap(pages, 3 * 4096);

    pages = map_pages(3);
    success = munmap(pages + 4096, 4096) == 0 && mapped(pages, "+-+");
    success = success && pages[0] == 'a' && pages[2 * 4096] == 'c';
    report("munmap: the second page", success);
    success = munmap(pages, 3 * 4096) == 0 && mapped(pages, "---");
    report("munmap: over a hole", success);
    report("munmap: what is not mapped", munmap(pages, 3 * 4096) == 0);

    pages = map_pages(4);
    success = munmap(pages + 4096, 2 * 4096) == 0;
    char *stack = mmap_at(0, 4096, MAP_STACK | PROT_READ | PROT_WRITE, -1, 0);
    char *heap = mmap_at(0, 4096, MAP_HEAP | PROT_READ | PROT_WRITE, -1, 0);
    success = success && stack == pages + 4096 && heap == stack + 4096;
    success = success && mapped(pages, "++++");
    success = success && munmap(pages, 4 * 4096) == 0 && mapped(pages, "----");
    report("munmap: several kinds of memory", success);

    heap = mmap_at(0, 4 * 4096, MAP_HEAP | PROT_READ | PROT_WRITE, -1, 0);
    success = failed(munmap(heap + 4096, 4096), EINVAL) && mapped(heap, "++++");
    report("munmap: the heap can't be cut", success);
    munmap(heap, 4 * 4096);

    pages = map_pages(2);
    success = failed(munmap(pages + 1, 4096), EINVAL);
    success = success && failed(munmap(pages, 0), EINVAL);
    success = success && failed(munmap(pages, -4096), EINVAL);
    success = success && failed(munmap((void *)0xC0001000, 4096), EINVAL);
    success = success && mapped(pages, "++");
    report("munmap: wrong arguments", success);
    munmap(pages, 2 * 4096);
}

static void test_mmap()
{
    const int rw = MAP_ANONYMOUS | PROT_READ | PROT_WRITE;
    char *pages = mmap_at(0, 5000, rw, -1, 0);
    int success = (long)pages != -1 && mapped(pages, "++");
    report("mmap: the length is rounded up", success);
    munmap(pages, 5000);

    success = failed((long)mmap_at(0, 0, rw, -1, 0), EINVAL);
    success = success && failed((long)mmap_at(0, 4096, rw, 42, 0), EBADF) == 0;
    success = success && failed((long)mmap_at(0, 4096, PROT_READ, 42, 0), EBADF);
    success = success && failed((long)mmap_at(0, 4096, PROT_READ, -1, 0), EBADF);
    success = success && failed((long)mmap_at(0, 4096, PROT_READ, probe[0], 0), ENODEV);
    report("mmap: wrong arguments", success);
    success = failed((long)mmap_at(0, 4096, rw | PROT_EXEC, -1, 0), ENOTSUP);
    report("mmap: no memory both writable and executable", success);

    pages = map_pages(3);
    char *next = mmap_at(pages + 4096, 4096, rw, -1, 0);
    success = (long)next != -1 && next != pages + 4096 && pages[4096] == 'b';
    munmap(next, 4096);
    munmap(pages + 4096, 4096);
    next = mmap_at(pages + 4096 + 10, 4096, rw, -1, 0);
    success = success && next == pages + 4096;
    report("mmap: the address is an advice", success);

    next[0] = 'z';
    next = mmap_at(pages + 4096, 4096, rw | MAP_FIXED, -1, 0);
    success = next == pages + 4096 && next[0] == 0;
    success = success && pages[0] == 'a' && pages[2 * 4096] == 'c';
    report("mmap: MAP_FIXED replaces what was there", success);

    success = failed((long)mmap_at(pages + 10, 4096, rw | MAP_FIXED, -1, 0), EINVAL);
    success = success && failed((long)mmap_at(0, 4096, rw | MAP_FIXED, -1, 0), ENOMEM);
    success = success && failed((long)mmap_at((void *)0xC0000000, 4096, rw | MAP_FIXED, -1, 0), ENOMEM);
    success = success && failed((long)mmap_at((void *)0xBFFFF000, 8192, rw | MAP_FIXED, -1, 0), ENOMEM);
    success = success && failed((long)mmap_at((void *)0xFFFFF000, 8192, rw | MAP_FIXED, -1, 0), ENOMEM);
    report("mmap: MAP_FIXED at a wrong address", success && mapped(pages, "+++"));
    munmap(pages, 3 * 4096);
}

static void test_mmap_shared()
{
    const int rw = MAP_ANONYMOUS | MAP_SHARED | PROT_READ | PROT_WRITE;
    char *pages = mmap_at(0, 3 * 4096, rw, -1, 0);
    int success = (long)pages != -1 && pages[0] == 0 && pages[2 * 4096] == 0;
    pages[0] = 'a';
    pages[2 * 4096] = 'c';
    success = success && mprotect(pages + 4096, 2 * 4096, PROT_READ) == 0;
    success = success && !can_write(pages + 2 * 4096);
    success = success && mprotect(pages, 3 * 4096, PROT_READ | PROT_WRITE) == 0;
    success = success && pages[0] == 'a' && pages[1 * 4096] == 0 && pages[2 * 4096] == 'c';
    success = success && munmap(pages + 4096, 4096) == 0 && mapped(pages, "+-+");
    munmap(pages, 3 * 4096);
    report("mmap: shared anonymous memory", success);
}

#define CUTS 60
static char *cut_area;
static volatile int cut_start;

/* Map, remove or protect a part of the same area, the kernel cuts and merges */
static void cut_thread(long seed)
{
    while (!cut_start)
        sleep_us(0);
    for (int i = 0; i < CUTS; ++i) {
        seed = seed * 1103515245 + 12345;
        unsigned value = (unsigned)seed >> 12;
        char *ptr = cut_area + (value % 8) * 4096;
        long length = (1 + value / 8 % 8) * 4096;
        int kind = value / 64 % 8;
        if (kind == 0)
            munmap(ptr, length);
        else if (kind < 4)
            mmap_at(ptr, length, MAP_FIXED | MAP_ANONYMOUS | (kind == 1 ? MAP_SHARED : 0) | PROT_READ | PROT_WRITE, -1, 0);
        else
            mprotect(ptr, length, kind == 4 ? PROT_READ : PROT_READ | PROT_WRITE);
        syscall(SYS_XTIME, XTIME_MONOTONIC, (long)ptr, 0, 0, 0); // Use the page if there is one
    }
    exit(0);
}

static int leak_cuts()
{
    static long seed;
    long pids[3];
    cut_start = 0;
    cut_area = mmap(16 * 4096);
    for (int i = 0; i < 3; ++i)
        pids[i] = thread(cut_thread, ++seed * 77);
    cut_start = 1; // Else a stack could take a place on this area
    int success = wait_all(pids, 3);
    // Is everything still right ?
    success = success && mmap_at(cut_area, 16 * 4096, MAP_FIXED | MAP_ANONYMOUS | PROT_READ | PROT_WRITE, -1, 0) == cut_area;
    for (int i = 0; i < 16 && success; ++i) {
        success = cut_area[i * 4096] == 0;
        cut_area[i * 4096] = i;
    }
    return munmap(cut_area, 16 * 4096) == 0 && success ? 0 : -1;
}

/* The screen is given by a driver */
static int screen_width = 0;
static int screen_height = 0;
static int screen_length = 0; // Bytes of the picture

static int open_seat()
{
    int fd = open("/seat0", O_RDWR);
    long size = fd < 0 ? -1 : fcntl(fd, SEAT_SIZE, 0);
    if (size == -1)
        return -1;
    screen_width = size & 0xffff;
    screen_height = size >> 16;
    screen_length = screen_width * screen_height * 4;
    return fd;
}

static unsigned *map_seat(int fd)
{
    return mmap_at(0, screen_length, PROT_READ | PROT_WRITE | MAP_SHARED, fd, 0);
}

static void test_screen()
{
    int fds[2];
    pipe(fds);
    report("fcntl: EBADF on a wrong file", failed(fcntl(99, SEAT_SIZE, 0), EBADF));
    report("fcntl: ENOSYS on a pipe", failed(fcntl(fds[0], SEAT_SIZE, 0), ENOSYS));
    report("fcntl: EFAULT on wrong parameters",
           failed(syscall(SYS_FCNTL, fds[0], SEAT_SIZE, 0, 0, 0), EFAULT)
           && failed(syscall(SYS_FCNTL, fds[0], SEAT_SIZE, 0xc0000000, 0, 0), EFAULT));
    close_pipe(fds);

    int fd = open_seat();
    report("screen: open and read its size", fd >= 0 && screen_width >= 320 && screen_height >= 200);
    if (fd < 0)
        return;
    report("screen: EINVAL on an unknown command", failed(fcntl(fd, 0x1234, 0), EINVAL));
    report("screen: nothing to show before the picture is mapped", failed(seat_damage(fd, 0, 0), ENODEV));

    unsigned *pixels = map_seat(fd);
    report("screen: map the picture", (long)pixels != -1);
    if ((long)pixels == -1)
        return;
    int last = screen_width * screen_height - 1;
    int success = pixels[0] == 0 && pixels[last] == 0;
    pixels[0] = 0x123456;
    pixels[last] = 0x654321;
    success = success && seat_damage(fd, 0, 0) == 0;
    success = success && seat_damage(fd, 10 | (20 << 16), 30 | (40 << 16)) == 0;
    success = success && seat_damage(fd, (screen_width - 1) | ((screen_height - 1) << 16), 0xffffffff) == 0;
    report("screen: show a part of the picture", success);
    report("screen: EINVAL out of the picture", failed(seat_damage(fd, screen_width, 0), EINVAL)
           && failed(seat_damage(fd, screen_height << 16, 0), EINVAL));
    report("screen: EFAULT on a wrong second parameter",
           failed(syscall(SYS_FCNTL, fd, SEAT_DAMAGE, 0xbffffffc, 0, 0), EFAULT));

    // The same file has the same picture, but not another client
    int other = open("/seat0", O_RDWR);
    unsigned *again = map_seat(fd);
    unsigned *alone = map_seat(other);
    success = again[0] == 0x123456 && alone[0] == 0;
    alone[0] = 0xabcdef;
    report("screen: each client has its own picture", success && pixels[0] == 0x123456);
    close(other);
    close(fd);
    report("screen: use the picture after the file is closed", alone[0] == 0xabcdef && pixels[last] == 0x654321);
    munmap(pixels, screen_length);
    munmap(again, screen_length);
    munmap(alone, screen_length);
}

static int no_event(int fd)
{
    struct event ev;
    fcntl(fd, SEAT_TIMEOUT, 20);
    return failed(read(fd, &ev, sizeof(ev)), ETIMEDOUT);
}

/* Read what the inputs might have sent */
static void flush_events(int fd)
{
    while (!no_event(fd));
}

/* Environment and files given to the programs */
static void test_env()
{
    int fds[2];
    const char *args[] = { "env", 0 };
    const char *envs[] = { "ONE=1", "TWO=a b", 0 };
    int success = pipe(fds) == 0;
    int streams[] = { 0, fds[1], fds[1] };
    success = success && spawn_env(child_path, args, envs, streams) > 0;
    report("spawn: environment", success && answer(fds));
    close_pipe(fds);
}

static void test_dup()
{
    char first[8], second[8];
    int fd = open(child_path, O_RDONLY);
    int copy = fcntl(fd, F_DUPFD, 40);
    int success = copy == 40 && fcntl(fd, F_DUPFD, 40) == 41 && close(41) == 0;
    report("dup: first free descriptor", success);
    success = read(fd, first, 4) == 4 && read(copy, second, 4) == 4 && first[0] == 0x7f && second[0] != 0x7f;
    report("dup: share the position", success);
    success = close(fd) == 0 && read(copy, second, 4) == 4;
    report("dup: use one after the other is closed", success);

    int fds[2];
    pipe(fds);
    success = fcntl(fds[1], F_DUP2FD, copy) == copy && write(copy, "abc", 3) == 3;
    success = success && read_all(fds[0], first, 3) == 0 && first[2] == 'c';
    report("dup: replace a descriptor", success);
    close(fds[1]);
    success = write(copy, "d", 1) == 1 && read(fds[0], first, 1) == 1 && close(copy) == 0;
    report("dup: the pipe ends with the last one", success && read(fds[0], first, 1) == 0);
    success = failed(fcntl(fds[0], F_DUP2FD, -1), EBADF) && failed(fcntl(fds[0], F_DUPFD, 100000), EINVAL);
    report("dup: wrong descriptor", success && failed(fcntl(99, F_DUPFD, 0), EBADF));
    close(fds[0]);
}

// -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=

static int open_pty(int *slave)
{
    int fd = open("/ptmx", O_RDWR);
    *slave = fcntl(fd, TIOCGPTPEER, O_RDWR);
    return fd;
}

/* Is this text the next one we can read? */
static int reads(int fd, const char *text)
{
    char buf[200];
    int size = 0;
    while (text[size])
        size++;
    if (read_all(fd, buf, size) != 0)
        return 0;
    for (int i = 0; i < size; ++i) {
        if (buf[i] != text[i])
            return 0;
    }
    return 1;
}

static void type(int fd, const char *text)
{
    int size = 0;
    while (text[size])
        size++;
    write(fd, text, size);
}

static void test_pty()
{
    static char zeros[1000];
    int slave;
    char buf[200];
    struct winsize size = { 0, 0, 0, 0 };
    struct termios tio, raw;
    int fd = open_pty(&slave);
    int success = fd >= 0 && slave >= 0 && fcntl(slave, TIOCGWINSZ, (long)&size) == 0;
    report("pty: open both sides", success && size.ws_col == 80 && size.ws_row == 24);
    size.ws_col = 33;
    success = fcntl(fd, TIOCSWINSZ, (long)&size) == 0;
    size.ws_col = 0;
    success = success && fcntl(slave, TIOCGWINSZ, (long)&size) == 0;
    report("pty: change the size", success && size.ws_col == 33);

    int fds[2];
    pipe(fds);
    success = fcntl(slave, TCGETS, (long)&tio) == 0 && fcntl(fds[0], TCGETS, (long)&raw) == -1;
    report("pty: a pipe isn't a terminal", success);
    close_pipe(fds);
    success = failed(fcntl(slave, TCGETS, 0xc0000000), EFAULT) && failed(fcntl(slave, TCSETS, 0), EFAULT);
    success = success && failed(fcntl(fd, TIOCGWINSZ, 0x10), EFAULT) && failed(fcntl(slave, TIOCGPTPEER, 0), EINVAL);
    report("pty: wrong commands", success);

    type(fd, "ab\x7f" "c\r");
    success = read(slave, buf, sizeof(buf)) == 3 && buf[0] == 'a' && buf[1] == 'c' && buf[2] == '\n';
    report("pty: read a line", success);
    report("pty: echo", reads(fd, "ab\b \bc\r\n"));
    type(fd, "one\ntwo\n");
    success = read(slave, buf, 2) == 2 && read(slave, buf, sizeof(buf)) == 2 && buf[0] == 'e';
    success = success && read(slave, buf, sizeof(buf)) == 4 && buf[0] == 't';
    report("pty: one line for each read", success && reads(fd, "one\r\ntwo\r\n"));
    type(fd, "aa bb\x17" "c\xC3\xA9\x7f\n");
    report("pty: erase a word, or an UTF-8 character", reads(slave, "aa c\n")
           && reads(fd, "aa bb\b \b\b \bc\xC3\xA9\b \b\r\n"));
    type(fd, "abc\x15" "d\003e\n");
    report("pty: erase a line", reads(slave, "e\n") && reads(fd, "abc\b \b\b \b\b \bd^Ce\r\n"));
    type(fd, "x\004\004y\n");
    success = read(slave, buf, sizeof(buf)) == 1 && read(slave, buf, sizeof(buf)) == 0;
    report("pty: end of file", success && read(slave, buf, sizeof(buf)) == 2 && reads(fd, "xy\r\n"));

    write(slave, "1\n2", 3);
    report("pty: write a line", reads(fd, "1\r\n2"));
    raw = tio;
    raw.c_iflag &= ~ICRNL;
    raw.c_oflag &= ~OPOST;
    raw.c_lflag &= ~(ICANON | ECHO | ISIG);
    success = fcntl(slave, TCSETS, (long)&raw) == 0;
    type(fd, "a\r\003\x7f");
    success = success && read(slave, buf, sizeof(buf)) == 4 && buf[1] == '\r' && buf[2] == 3 && buf[3] == 0x7f;
    write(slave, "1\n2", 3);
    report("pty: raw", success && reads(fd, "1\n2"));
    raw.c_cc[VMIN] = 0;
    raw.c_cc[VTIME] = 1;
    fcntl(slave, TCSETS, (long)&raw);
    xtime_t start = now();
    success = read(slave, buf, sizeof(buf)) == 0;
    report("pty: raw with a delay", success && now() - start >= 100 * MSEC && now() - start < 300 * MSEC);

    // Nobody reads: the terminal doesn't block
    int len = 0, total = 0;
    while (total < 100000 && (len = write(fd, zeros, 1000)) > 0)
        total += len;
    success = len == -1 && sys_errno == EAGAIN && total >= 4000 && total < 100000;
    success = success && fcntl(slave, TCSETSF, (long)&tio) == 0;
    type(fd, "z\n");
    report("pty: too many keys, then forget them", success && reads(slave, "z\n") && reads(fd, "z\r\n"));

    type(fd, "last");
    int other = fcntl(fd, TIOCGPTPEER, 0);
    success = other >= 0 && close(slave) == 0 && write(other, "+", 1) == 1 && reads(fd, "last+");
    success = success && write(other, "end", 3) == 3 && close(other) == 0;
    report("pty: end of the programs", success && reads(fd, "end") && read(fd, buf, sizeof(buf)) == 0);
    close(fd);

    fd = open_pty(&slave);
    close(fd);
    success = read(slave, buf, sizeof(buf)) == 0 && failed(write(slave, "a", 1), EIO);
    report("pty: end of the terminal", success);
    close(slave);
}

/* Start a program on a terminal, only the program keeps this side */
static long start_pty_group(int *fd, const char *mode, const char *arg, int flags)
{
    int slave;
    *fd = open_pty(&slave);
    const char *args[] = { mode, arg, 0 };
    int streams[] = { slave, slave, slave };
    long pid = spawn_flags(child_path, args, streams, flags);
    close(slave);
    if (flags & SPW_GROUP)
        fcntl(*fd, TIOCSPGRP, (long)&pid);
    return pid;
}

static long start_pty(int *fd, const char *mode)
{
    return start_pty_group(fd, mode, 0, 0);
}

/* Thread, gives the error of its read */
static void read_pty(long fd)
{
    char ch;
    exit(read(fd, &ch, 1) == -1 ? sys_errno : 0);
}

static void test_pty_program()
{
    int fd;
    char buf[1000];
    struct exitinfo info = { -1, -1 };
    long pid = start_pty(&fd, "tty");
    sleep_us(30 * MSEC);
    type(fd, "hello\r");
    int success = reads(fd, "hello\r\n<hello\r\n");
    type(fd, "you\r\004");
    success = success && reads(fd, "you\r\n<you\r\n") && read(fd, buf, sizeof(buf)) == 0;
    report("pty: talk to a program", success && wait(pid, &info, 0) == pid && info.code == 2);
    close(fd);

    pid = start_pty(&fd, "write-all");
    int total = 0, len;
    while (total < 60000 && (len = read(fd, buf, sizeof(buf))) > 0)
        total += len;
    close(fd);
    success = total >= 60000 && wait(pid, &info, 0) == pid && info.code == EIO;
    report("pty: a program which writes a lot", success);

    pid = start_pty(&fd, "tty");
    sleep_us(30 * MSEC);
    close(fd);
    success = wait(pid, &info, 0) == pid && info.code == 0;
    report("pty: close it while a program reads", success);

    // From another thread
    int slave;
    fd = open_pty(&slave);
    pid = thread(read_pty, fd);
    sleep_us(30 * MSEC);
    success = close(fd) == 0 && wait(pid, &info, 0) == pid && info.code == EBADF;
    report("pty: close it while a thread reads", success);
    close(slave);
}

/* Another process uses the seat, then we get it back */
static int borrow_seat(int fd, const char *mode)
{
    int in[2], out[2];
    pipe(in);
    long pid = start_child(in[0], out, "seat", mode);
    int success = pid > 0;
    int early = equals(mode, "early");
    success = success && (early || answer(out));
    success = success && fcntl(fd, SEAT_GIVE, pid) == 0;
    if (early)
        write(in[1], "g", 1);
    success = success && answer(out) && seat_wait(fd, 0);
    if (equals(mode, "pause")) {
        write(in[1], "g", 1);
        success = success && answer(out) && seat_wait(fd, 1);
        success = success && fcntl(fd, SEAT_GIVE, pid) == 0 && seat_wait(fd, 0) && answer(out);
        write(in[1], "g", 1);
    }
    success = success && seat_wait(fd, 1);
    write(in[1], "g", 1);
    success = wait(pid, 0, 0) == pid && success;
    close_pipe(in);
    close_pipe(out);
    return success;
}

static void test_seat()
{
    struct event ev;
    int fd = open("/seat0", O_RDWR);
    report("seat: the first client owns the seat", seat_wait(fd, 1));
    flush_events(fd);

    xtime_t start = now();
    fcntl(fd, SEAT_TIMEOUT, 50);
    int success = failed(read(fd, &ev, sizeof(ev)), ETIMEDOUT) && now() - start >= 50 * MSEC;
    report("seat: limit the time of a read", success && now() - start < 300 * MSEC);
    report("seat: EINVAL on a small buffer", failed(read(fd, &ev, sizeof(ev) - 1), EINVAL)
           && failed(read(fd, &ev, 0), EINVAL));
    report("seat: EINVAL on a wrong time", failed(fcntl(fd, SEAT_TIMEOUT, -1), EINVAL));

    int other = open("/seat0", O_RDWR);
    success = no_event(other) && failed(fcntl(other, SEAT_LEAVE, 0), EPERM);
    report("seat: the second client doesn't get the seat", success && failed(fcntl(other, SEAT_GIVE, 1), EPERM));
    success = fcntl(fd, SEAT_LEAVE, 0) == 0 && seat_wait(fd, 0) && no_event(other);
    report("seat: nobody gets a seat which wasn't given", success);
    close(other);
    close(fd);

    fd = open("/seat0", O_RDWR);
    seat_wait(fd, 1);
    report("seat: ESRCH for a missing process", failed(fcntl(fd, SEAT_GIVE, 99999), ESRCH));
    report("seat: EINVAL without any process", failed(fcntl(fd, SEAT_GIVE, 0), EINVAL));
    report("seat: get it back at the end of a process", borrow_seat(fd, "end"));
    report("seat: get it back after a crash", borrow_seat(fd, "crash"));
    report("seat: give it before it's opened", borrow_seat(fd, "early"));
    report("seat: a process pauses, then gets it again", borrow_seat(fd, "pause"));
    close(fd);
}

/* Check the beginning of a file is still the one of a program */
static int check_elf(int fd)
{
    char buf[4] = { 0 };
    syscall(SYS_SEEK, fd, (long)&(xtime_t) { 0 }, 0, 0, 0);
    return read(fd, buf, 4) == 4 && buf[0] == 0x7f && buf[1] == 'E' && buf[2] == 'L' && buf[3] == 'F';
}

static void test_mmap_file()
{
    static char buf[8192];
    int fd = open(child_path, O_RDONLY);
    int success = read(fd, buf, 8192) == 8192;
    char *file = mmap_at(0, 8192, PROT_READ, fd, 0);
    char *second = mmap_at(0, 4096, PROT_READ | MAP_SHARED, fd, 4096);
    for (int i = 0; i < 8192 && success; ++i)
        success = file[i] == buf[i] && (i < 4096 || second[i - 4096] == buf[i]);
    report("mmap file: same content as read", success);
    munmap(second, 4096);

    char *copy = mmap_at(0, 8192, PROT_READ | PROT_WRITE, fd, 0);
    success = copy[0] == 0x7f;
    copy[0] = 'X';
    copy[4096] = 'Y';
    success = success && copy[0] == 'X' && copy[1] == 'E' && copy[4096] == 'Y' && copy[4097] == buf[4097];
    report("mmap file: write on a private copy", success);
    report("mmap file: the file is not changed", file[0] == 0x7f && file[4096] == buf[4096] && check_elf(fd));
    munmap(copy, 8192);

    /* This time, it's the kernel which writes there */
    copy = mmap_at(0, 8192, PROT_READ | PROT_WRITE, fd, 0);
    success = copy[0] == 0x7f && can_write(copy) && can_write(copy + 4096);
    success = success && copy[0] == 'p' && copy[1] == 'E' && copy[4096] == 'p' && copy[4097] == buf[4097];
    report("mmap file: the kernel writes on a private copy", success);
    success = file[0] == 0x7f && file[4096] == buf[4096] && check_elf(fd);
    report("mmap file: and the file is not changed", success);

    success = mprotect(copy, 8192, PROT_READ) == 0 && !can_write(copy) && copy[0] == 'p';
    success = success && mprotect(copy, 8192, PROT_READ | PROT_WRITE) == 0;
    copy[2] = 'Z';
    success = success && copy[0] == 'p' && copy[2] == 'Z' && check_elf(fd);
    report("mmap file: mprotect keeps the private copy", success);
    success = munmap(copy, 4096) == 0 && copy[4096] == 'p' && copy[4097] == buf[4097];
    report("mmap file: unmap the first page only", success);
    munmap(copy, 8192);

    success = failed((long)mmap_at(0, 4096, PROT_READ | PROT_WRITE | MAP_SHARED, fd, 0), EACCES);
    second = mmap_at(0, 4096, PROT_READ | MAP_SHARED, fd, 0);
    success = success && (long)second != -1 && second[0] == 0x7f;
    success = success && failed(mprotect(second, 4096, PROT_READ | PROT_WRITE), EACCES);
    report("mmap file: can't change a file opened O_RDONLY", success && !can_write(second));
    munmap(second, 4096);

    second = mmap_at(0, 64 * 4096, PROT_READ, fd, 0);
    success = can_read(second) && !can_read(second + 63 * 4096) && sys_errno == EFAULT;
    report("mmap file: the kernel can't read after the end", success);
    munmap(second, 64 * 4096);

    success = failed((long)mmap_at(0, 4096, PROT_READ, fd, 10), EINVAL);
    second = mmap_at(0, 4096, PROT_READ, fd, 0);
    close(fd);
    success = success && second[0] == 0x7f && file[0] == 0x7f;
    report("mmap file: still there once closed", success);
    munmap(second, 4096);
    munmap(file, 8192);
}

static void test_mprotect()
{
    static char data[2 * 4096] = { 'd' }; // Always holds a complete page
    char *pages = map_pages(3);
    int success = mprotect(pages + 4096, 1, PROT_READ) == 0;
    success = success && can_write(pages) && !can_write(pages + 4096) && can_write(pages + 2 * 4096);
    success = success && mapped(pages, "+++") && pages[4096] == 'b';
    report("mprotect: read-only page", success);

    success = mprotect(pages + 4096, 4096, PROT_NONE) == 0 && mapped(pages, "+-+");
    report("mprotect: page without any access", success);
    success = mprotect(pages, 3 * 4096, PROT_READ | PROT_WRITE) == 0;
    pages[4097] = 'y';
    success = success && pages[4096] == 'b' && pages[4097] == 'y' && can_write(pages + 4096);
    report("mprotect: writable again, with its content", success);

    success = failed(mprotect(pages + 1, 4096, PROT_READ), EINVAL);
    success = success && failed(mprotect(pages, 4096, PROT_WRITE | PROT_EXEC), ENOTSUP);
    success = success && failed(mprotect((void *)0xC0001000, 4096, PROT_READ), ENOMEM);
    success = success && mprotect(pages, 0, PROT_READ) == 0 && can_write(pages);
    report("mprotect: wrong arguments", success);
    munmap(pages + 4096, 4096);
    success = failed(mprotect(pages, 3 * 4096, PROT_READ), ENOMEM);
    report("mprotect: nothing changes when a page is missing", success && can_write(pages));
    munmap(pages, 3 * 4096);

    /* A page never used yet */
    pages = mmap(4096);
    success = mprotect(pages, 4096, PROT_READ) == 0 && pages[0] == 0 && !can_write(pages);
    success = success && mprotect(pages, 4096, PROT_READ | PROT_WRITE) == 0;
    pages[0] = 'a';
    report("mprotect: before the first use", success && pages[0] == 'a');
    munmap(pages, 4096);

    /* The variables of a program */
    char *page = (char *)(((long)data + 4095) & ~4095);
    page[0] = 'v';
    success = mprotect(page, 4096, PROT_READ) == 0 && !can_write(page) && page[0] == 'v';
    success = success && mprotect(page, 4096, PROT_READ | PROT_WRITE) == 0;
    page[1] = 'w';
    report("mprotect: variables of the program", success && page[0] == 'v' && page[1] == 'w');
}

// -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=
/* Look for leaks: do the same thing many times, and compare what the kernel is
 * using before and after. */

static int loops = 20;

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
static void test_pty_signals()
{
    int fd, group = -1;
    char ch;
    const int flags = SPW_GROUP | SPW_SIGDFL;
    struct exitinfo info = { -1, -1 };
    long pid = start_pty_group(&fd, "signal", "spin", flags);
    int success = fcntl(fd, TIOCGPGRP, (long)&group) == 0 && group == pid;
    group = 99999;
    success = success && failed(fcntl(fd, TIOCSPGRP, (long)&group), EPERM);
    group = -5;
    success = success && failed(fcntl(fd, TIOCSPGRP, (long)&group), EINVAL);
    success = success && failed(fcntl(fd, TIOCGPGRP, 0x10), EFAULT) && reads(fd, "r");
    report("pty: group of the programs", success);
    type(fd, "\003");
    success = reads(fd, "^C") && wait(pid, &info, 0) == pid && info.signum == SIGINT;
    report("pty: ^C ends a program", success);
    close(fd);

    pid = start_pty_group(&fd, "signal", "read", flags);
    success = reads(fd, "r");
    type(fd, "\x1c");
    report("pty: ^\\ ends a program", success && wait(pid, &info, 0) == pid && info.signum == SIGQUIT);
    close(fd);

    /* It's blocked, as nobody reads what it writes */
    pid = start_pty_group(&fd, "write-all", 0, flags);
    sleep_us(50 * MSEC);
    type(fd, "\003");
    success = wait(pid, &info, 0) == pid && info.signum == SIGINT;
    report("pty: ^C ends a program which writes", success);
    close(fd);

    pid = start_pty_group(&fd, "signal", "window", flags);
    success = reads(fd, "r");
    sleep_us(20 * MSEC);
    struct winsize size = { 24, 80, 0, 0 };
    fcntl(fd, TIOCSWINSZ, (long)&size); // The same as before
    sleep_us(20 * MSEC);
    success = success && wait(pid, &info, WAIT_NOHANG) == 0;
    size.ws_col = 100;
    fcntl(fd, TIOCSWINSZ, (long)&size);
    report("pty: a new size", success && wait(pid, &info, 0) == pid && info.code == 7);
    close(fd);

    pid = start_pty_group(&fd, "signal", "spin", flags);
    success = reads(fd, "r") && close(fd) == 0;
    success = success && wait(pid, &info, 0) == pid && info.signum == SIGHUP;
    report("pty: close it, the programs end", success);

    pid = start_pty_group(&fd, "signal", "read", SPW_SIGDFL);
    success = reads(fd, "r");
    type(fd, "\003\n");
    success = success && read(fd, &ch, 1) == 1 && wait(pid, &info, 0) == pid && info.code == 1;
    report("pty: without any group", success);
    close(fd);
}

/* -- Stop and continue ----------------------------------------------------- */

/* The next change of a child */
static int changed(long pid, int code, int signum)
{
    struct exitinfo info = { -1, -1 };
    return wait(pid, &info, WAIT_STOPPED | WAIT_CONTINUED) == pid && info.code == code && info.signum == signum;
}

static int stopped(long pid, int signum)
{
    return changed(pid, WAIT_STOPPED, signum);
}

static int continued(long pid)
{
    return kill(pid, SIGCONT) == 0 && changed(pid, WAIT_CONTINUED, SIGCONT);
}

/* Continue it until its end: it might come before we look at it, so there isn't
 * always WAIT_CONTINUED */
static int finished(long pid, int code)
{
    struct exitinfo info = { -1, -1 };
    return kill(pid, SIGCONT) == 0 && wait(pid, &info, 0) == pid && info.signum == 0 && info.code == code;
}

/* `in` and `out` are our sides of its pipes */
static long start_stopped(const char *mode, int *in, int *out)
{
    int a[2], b[2];
    pipe(a);
    pipe(b);
    const char *args[] = { "stopped", mode, 0 };
    int streams[] = { a[0], b[1], b[1] };
    long pid = spawn_flags(child_path, args, streams, SPW_SIGDFL);
    close(b[1]);
    close(a[0]);
    *in = a[1];
    *out = b[0];
    return pid;
}

/* The child waits for something, and doesn't see that it has been stopped */
static int stopped_twice(const char *mode, int signum)
{
    int in, out;
    char ch;
    long pid = start_stopped(mode, &in, &out);
    int success = pid > 0 && read(out, &ch, 1) == 1;
    sleep_us(20 * MSEC);
    success = success && kill(pid, signum) == 0 && stopped(pid, signum) && continued(pid);
    success = success && kill(pid, signum) == 0 && stopped(pid, signum);
    sleep_us(120 * MSEC);
    write(in, "\003", 1);
    success = success && wait(pid, 0, WAIT_NOHANG) == 0 && finished(pid, 3);
    close(in);
    close(out);
    return success;
}

/* Is there nothing more to read? What was already there doesn't count. */
static int silent(int fd)
{
    char buf[100];
    xtime_t start = now(), last = start;
    signal(SIGALRM, on_signal, 0, 0);
    alarm_us(100 * MSEC);
    while (read(fd, buf, sizeof(buf)) > 0 && last - start < 100 * MSEC)
        last = now();
    alarm_us(0);
    signal(SIGALRM, SIG_DFL, 0, 0);
    return last - start < 50 * MSEC;
}

static void test_stop()
{
    int in, out;
    char ch;
    struct exitinfo info = { -1, -1 };
    collect();
    long pid = start_stopped("ticks", &in, &out);
    int success = pid > 0 && read(out, &ch, 1) == 1;
    success = success && kill(pid, SIGSTOP) == 0 && stopped(pid, SIGSTOP);
    success = success && silent(out);
    report("stop: a process and its thread", success);
    success = wait(pid, 0, WAIT_NOHANG | WAIT_STOPPED | WAIT_CONTINUED) == 0;
    kill(pid, SIGSTOP);
    kill(pid, SIGTSTP);
    sleep_us(20 * MSEC);
    report("stop: told only once", success && wait(pid, 0, WAIT_NOHANG | WAIT_STOPPED) == 0);
    success = continued(pid);
    report("stop: continue", success && !silent(out));

    /* The other signals wait, but not SIGKILL */
    success = kill(pid, SIGSTOP) == 0 && stopped(pid, SIGSTOP) && kill(pid, SIGTERM) == 0;
    sleep_us(30 * MSEC);
    success = success && wait(pid, 0, WAIT_NOHANG) == 0 && kill(pid, SIGCONT) == 0;
    report("stop: another signal waits", success && wait(pid, &info, 0) == pid && info.signum == SIGTERM);
    close(in);
    close(out);
    pid = start_stopped("ticks", &in, &out);
    success = read(out, &ch, 1) == 1 && kill(pid, SIGSTOP) == 0 && stopped(pid, SIGSTOP);
    report("stop: kill a stopped process", success && kill(pid, SIGKILL) == 0
           && wait(pid, &info, WAIT_STOPPED | WAIT_CONTINUED) == pid && info.signum == SIGKILL && info.code == -SIGKILL);
    close(in);
    close(out);

    /* A program which never calls the kernel, many times */
    pid = start_quiet("signal", "spin");
    success = 1;
    for (int i = 0; i < 50 && success; ++i)
        success = kill(pid, SIGSTOP) == 0 && stopped(pid, SIGSTOP) && continued(pid);
    report("stop: 50 times", success);
    for (int i = 0; i < 500; ++i) { // Without any wait
        kill(pid, SIGSTOP);
        kill(pid, SIGCONT);
    }
    wait(pid, 0, WAIT_NOHANG | WAIT_STOPPED | WAIT_CONTINUED);
    success = kill(pid, SIGSTOP) == 0 && stopped(pid, SIGSTOP);
    report("stop: 500 times at once", success && kill(pid, SIGKILL) == 0 && wait(pid, 0, 0) == pid);

    report("stop: during a read", stopped_twice("read", SIGSTOP) && stopped_twice("read", SIGTSTP));
    report("stop: during a sleep", stopped_twice("sleep", SIGTTIN));
    report("stop: during a futex", stopped_twice("futex", SIGTTOU));

    /* What comes during the stop isn't taken */
    int fds[2];
    pipe(fds);
    const char *args[] = { "stopped", "read", 0 };
    int streams[] = { fds[0], 1, 1 };
    pid = spawn_flags(child_path, args, streams, SPW_SIGDFL);
    sleep_us(30 * MSEC);
    success = kill(pid, SIGSTOP) == 0 && stopped(pid, SIGSTOP) && write(fds[1], "a", 1) == 1;
    sleep_us(30 * MSEC);
    success = success && read(fds[0], &ch, 1) == 1 && ch == 'a' && continued(pid);
    sleep_us(20 * MSEC);
    success = success && write(fds[1], "b", 1) == 1 && wait(pid, &info, 0) == pid && info.code == 'b';
    report("stop: a stopped process takes nothing", success);
    close_pipe(fds);

    /* Blocked, caught or ignored */
    pid = start_stopped("blocked", &in, &out);
    success = read(out, &ch, 1) == 1 && stopped(pid, SIGTSTP);
    report("stop: blocked before", success && finished(pid, 3));
    close(in);
    close(out);
    report("stop: forgotten after SIGCONT", run_child("stopped", "cancel") == 3);
    pid = start_stopped("caught", &in, &out);
    success = read(out, &ch, 1) == 1 && kill(pid, SIGTSTP) == 0 && read(out, &ch, 1) == 1 && ch == 'h';
    sleep_us(20 * MSEC);
    success = success && kill(pid, SIGSTOP) == 0 && stopped(pid, SIGSTOP) && kill(pid, SIGCONT) == 0;
    report("stop: with handlers", success && wait(pid, &info, 0) == pid && info.code == 3);
    close(in);
    close(out);
    success = failed(signal(SIGSTOP, SIG_IGN, 0, 0), EINVAL) && failed(wait(-1, 0, 4), EINVAL);
    report("stop: wrong parameters", success);

    /* The parent */
    signals = 0;
    signal(SIGCHLD, on_signal, 0, SA_RESTART);
    pid = start_quiet("signal", "spin");
    success = kill(pid, SIGSTOP) == 0 && stopped(pid, SIGSTOP) && continued(pid) && signals == 2;
    signal(SIGCHLD, on_signal, 0, SA_RESTART | SA_NOCLDSTOP);
    success = success && kill(pid, SIGSTOP) == 0 && stopped(pid, SIGSTOP) && signals == 2;
    success = success && kill(pid, SIGKILL) == 0 && wait(pid, 0, 0) == pid && signals == 3;
    signal(SIGCHLD, SIG_DFL, 0, 0);
    report("stop: SIGCHLD and SA_NOCLDSTOP", success);
    pid = start_stopped("parent", &in, &out);
    success = wait(pid, &info, 0) == pid && info.code == 3 && read(out, &ch, 1) == 1 && read(out, &ch, 1) == 0;
    report("stop: the parent ends, so its stopped child too", success);
    close(in);
    close(out);
    pid = start_stopped("orphans", &in, &out);
    success = wait(pid, &info, 0) == pid && info.code == 3 && read(out, &ch, 1) == 1 && ch == 'o';
    report("stop: Ctrl+Z does nothing without a parent", success);
    close(in);
    close(out);
}

static long spawn_tty(int slave, const char *mode, int flags)
{
    const char *args[] = { "stopped", mode, 0 };
    int streams[] = { slave, slave, slave };
    return spawn_flags(child_path, args, streams, flags | SPW_SIGDFL);
}

/* As a shell does: it's the first group of the terminal, then it gives the terminal
 * to its commands */
static void test_pty_stop()
{
    int slave;
    struct exitinfo info = { -1, -1 };
    int fd = open_pty(&slave);
    long shell = spawn_tty(slave, "shell", SPW_GROUP);
    fcntl(fd, TIOCSPGRP, (long)&shell);
    int success = reads(fd, "r");
    type(fd, "\x1a");
    success = success && reads(fd, "^Z");
    sleep_us(30 * MSEC);
    report("pty: ^Z doesn't stop the shell", success && wait(shell, 0, WAIT_NOHANG | WAIT_STOPPED) == 0);

    long pid = spawn_tty(slave, "read", SPW_GROUP);
    success = stopped(pid, SIGTTIN) && reads(fd, "r");
    report("pty: a read in background stops", success);
    fcntl(fd, TIOCSPGRP, (long)&pid); // fg
    success = success && continued(pid);
    sleep_us(20 * MSEC);
    type(fd, "\x1a");
    success = success && stopped(pid, SIGTSTP) && reads(fd, "^Z");
    report("pty: ^Z stops a program", success);
    fcntl(fd, TIOCSPGRP, (long)&shell);
    // bg: it can be stopped again before we look at it
    success = success && kill(pid, SIGCONT) == 0 && wait(pid, &info, WAIT_STOPPED) == pid && info.signum == SIGTTIN;
    fcntl(fd, TIOCSPGRP, (long)&pid);
    success = success && continued(pid);
    type(fd, "k\n");
    report("pty: fg and bg", success && wait(pid, &info, 0) == pid && info.code == 'k' && reads(fd, "k\r\n"));
    fcntl(slave, TCFLSH, 0); // The end of the line

    long first = spawn_tty(slave, "sleep", SPW_GROUP);
    fcntl(fd, TIOCSPGRP, (long)&first);
    pid = spawn_tty(slave, "tty", SPW_GROUP);
    success = wait(pid, &info, 0) == pid && info.code == 3;
    report("pty: EIO in background if SIGTTIN is ignored", success);
    struct termios tio;
    fcntl(slave, TCGETS, (long)&tio);
    wait(first, 0, 0);
    success = reads(fd, "r"); // Of the first one
    pid = spawn_tty(slave, "tostop", SPW_GROUP);
    success = success && wait(pid, &info, 0) == pid && info.code == 3;
    first = spawn_tty(slave, "read", SPW_GROUP);
    fcntl(fd, TIOCSPGRP, (long)&first);
    success = success && reads(fd, "wr");
    tio.c_lflag |= TOSTOP;
    fcntl(slave, TCSETS, (long)&tio);
    pid = spawn_tty(slave, "tostop", SPW_GROUP);
    success = success && stopped(pid, SIGTTOU);
    fcntl(fd, TIOCSPGRP, (long)&pid);
    report("pty: TOSTOP", success && finished(pid, 3));

    /* The window is closed while a program is stopped. It was reading when the other
     * one took the terminal. */
    success = stopped(first, SIGTTIN);
    fcntl(fd, TIOCSPGRP, (long)&first);
    close(slave);
    close(fd);
    report("pty: close it, the stopped programs end", success && wait(first, &info, 0) == first && info.signum == SIGHUP);
    kill(shell, SIGKILL);
    wait(shell, 0, 0);

    /* A shell which reads while the terminal is for someone else */
    fd = open_pty(&slave);
    shell = spawn_tty(slave, "read", SPW_GROUP);
    fcntl(fd, TIOCSPGRP, (long)&shell);
    first = spawn_tty(slave, "shell", SPW_GROUP);
    sleep_us(20 * MSEC);
    fcntl(fd, TIOCSPGRP, (long)&first);
    report("pty: the shell isn't stopped by its read", wait(shell, &info, 0) == shell && info.code == 1);
    close(slave);
    close(fd);
    wait(first, 0, 0);
}

static struct siginfo last_info;

static void on_info(int signum, struct siginfo *info, void *context)
{
    signals += info->signo == signum && context == 0;
    last_info = *info;
}

static int info_is(int code, long pid, int status)
{
    return last_info.code == code && last_info.pid == pid && last_info.status == status;
}

static void test_signal_info()
{
    int me = getpid();
    signals = 0;
    signal_info(SIGUSR1, on_info, 0);
    int success = kill(me, SIGUSR1) == 0 && signals == 1 && info_is(SI_USER, me, 0);
    success = success && kill_thread(0, SIGUSR1) == 0 && signals == 2 && info_is(SI_USER, me, 0);
    signal(SIGUSR1, SIG_DFL, 0, 0);
    report("siginfo: who sent it", success);

    signals = 0;
    signal_info(SIGCHLD, on_info, SA_RESTART);
    success = run_child("exit", "3") == 3 && signals == 1 && info_is(CLD_EXITED, last_info.pid, 3);
    long pid = start_quiet("signal", "spin");
    success = success && kill(pid, SIGSTOP) == 0 && stopped(pid, SIGSTOP) && info_is(CLD_STOPPED, pid, SIGSTOP);
    success = success && continued(pid) && info_is(CLD_CONTINUED, pid, SIGCONT);
    success = success && kill(pid, SIGKILL) == 0 && wait(pid, 0, 0) == pid && info_is(CLD_KILLED, pid, SIGKILL);
    signal(SIGCHLD, SIG_DFL, 0, 0);
    report("siginfo: what a child did", success && signals == 4);

    static const char *kinds[] = { "missing", "readonly", "kernel", "illegal", "divide", "float" };
    success = 1;
    for (int i = 0; i < 6; ++i) {
        if (run_child("info", kinds[i]) != 0) {
            success = 0;
            write(1, kinds[i], 4);
        }
    }
    report("siginfo: address and reason of a fault", success);
}

static void test_alarm()
{
    signals = 0;
    signal(SIGALRM, on_signal, 0, 0);
    xtime_t start = now();
    int success = alarm_us(50 * MSEC) == 0;
    sleep_us(1000 * MSEC);
    xtime_t elapsed = now() - start;
    success = success && signals == 1 && last_signal == SIGALRM && elapsed >= 50 * MSEC && elapsed < 300 * MSEC;
    report("alarm: interrupts a sleep", success && alarm_us(0) == 0);

    alarm_us(5000 * MSEC);
    xtime_t left = alarm_us(40 * MSEC);
    success = left > 4500 * MSEC && left <= 5000 * MSEC;
    left = alarm_us(0);
    success = success && left > 0 && left <= 40 * MSEC;
    sleep_us(80 * MSEC);
    report("alarm: replace it, then remove it", success && signals == 1);

    xtime_t wrong = -1;
    success = failed(syscall(SYS_ALARM, (long)&wrong, 0, 0, 0, 0), EINVAL);
    signal(SIGALRM, SIG_DFL, 0, 0);
    struct exitinfo info = { -1, -1 };
    long pid = start_quiet("stopped", "alarm");
    success = success && wait(pid, &info, 0) == pid && info.signum == SIGALRM;
    report("alarm: ends a process", success);
}

static int print_leak(const char *name, struct resources *a, struct resources *b)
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
        /* Something released is not a leak. The heap may give a few bytes more than
         * asked: a real one would be there each time. */
        if (diffs[i].value <= (i == 1 ? loops - 1 : 0))
            continue;
        len = put_text(line, len, leaks++ ? ", " : " ");
        len = put_number(line, len, (diffs[i].value + loops - 1) / loops);
        len = put_text(line, len, diffs[i].name);
    }
    if (leaks == 0)
        return 0;
    len = put_text(line, len, " each time");
    write(1, line, len);
    return -1;
}

/* Read the resources, once the processes which are ending have disappeared. The names
 * and the pages kept by the caches depend on the time, and on the order of the tasks. */
static int settle(struct resources *res)
{
    unsigned tasks;
    sleep_us(50 * MSEC);
    if (resources(res) != 0)
        return -1;
    do {
        tasks = res->tasks;
        sleep_us(100 * MSEC);
        resources(res);
    } while (res->tasks < tasks);
    return empty_caches() == 0 && resources(res) == 0 ? 0 : -1;
}

static void test_leak(const char *name, int (*action)())
{
    struct resources before, after;
    /* What is kept once for all (page tables, heap) is not a leak */
    int success = 1;
    for (int i = 0; i < 3; ++i)
        success = success && action() == 0;
    success = success && settle(&before) == 0;
    for (int i = 0; i < loops && success; ++i)
        success = action() == 0;
    success = success && settle(&after) == 0 && print_leak(name, &before, &after) == 0;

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

static int leak_mprotect()
{
    char *ptr = mmap(8 * 4096);
    for (int i = 0; i < 8; ++i)
        ptr[i * 4096] = i;
    int success = mprotect(ptr + 4096, 4096, PROT_READ) == 0;
    success = success && mprotect(ptr + 3 * 4096, 2 * 4096, PROT_NONE) == 0;
    success = success && munmap(ptr + 2 * 4096, 2 * 4096) == 0;
    success = success && mmap_at(ptr, 4096, MAP_FIXED | MAP_ANONYMOUS | PROT_READ, -1, 0) == ptr;
    return munmap(ptr, 8 * 4096) == 0 && success ? 0 : -1;
}

static int leak_file(int flags)
{
    int fd = open(child_path, O_RDONLY);
    char *ptr = mmap_at(0, 2 * 4096, flags, fd, 0);
    close(fd);
    if ((long)ptr == -1)
        return -1;
    int success = ptr[0] == 0x7f;
    if (flags & PROT_WRITE)
        ptr[0] = 'a';
    return munmap(ptr + 4096, 4096) == 0 && munmap(ptr, 4096) == 0 && success ? 0 : -1;
}

static int leak_file_shared()
{
    return leak_file(MAP_SHARED | PROT_READ);
}

static int leak_file_private()
{
    return leak_file(PROT_READ | PROT_WRITE);
}

static int leak_screen()
{
    int fd = open_seat();
    if (fd < 0)
        return -1;
    volatile char *ptr = (char *)map_seat(fd);
    if ((long)ptr == -1)
        return -1;
    for (int i = 0; i < screen_length; i += 4096)
        ptr[i] = i;
    int success = seat_damage(fd, 0, 0) == 0;
    close(fd);
    munmap((void *)ptr, screen_length);
    return success ? 0 : -1;
}

static int leak_seat()
{
    int fd = open("/seat0", O_RDWR);
    int success = seat_wait(fd, 1) && borrow_seat(fd, "pause") && borrow_seat(fd, "crash");
    close(fd);
    return success ? 0 : -1;
}

static int leak_pty()
{
    int slave;
    int fd = open_pty(&slave);
    const char *args[] = { "tty", 0 };
    int streams[] = { slave, slave, slave };
    long pid = spawn(child_path, args, streams);
    close(slave);
    write(fd, "not read", 8);
    close(fd);
    return pid > 0 && wait(pid, 0, 0) == pid ? 0 : -1;
}

static int leak_dup()
{
    int fd = open(child_path, O_RDONLY);
    int other = fcntl(fd, F_DUPFD, 100);
    int success = fcntl(fd, F_DUP2FD, other) == other;
    close(fd);
    return success && close(other) == 0 ? 0 : -1;
}

static int leak_open()
{
    int fd = open(child_path, O_RDONLY);
    return fd < 0 ? -1 : close(fd);
}

static int leak_open_missing()
{
    return open("/mnt/not/here", O_RDONLY) < 0 ? 0 : -1;
}

/* Everything is removed at the end */
static int leak_files()
{
    struct filemeta meta;
    int success = mkdir(DISK "leak", 0755) == 0 && put_file(DISK "leak/one", "text");
    success = success && link(DISK "leak/one", DISK "leak/two") == 0;
    success = success && symlink("one", DISK "leak/three") == 0;
    success = success && rename(DISK "leak/two", DISK "leak/four") == 0;
    success = success && chmod(DISK "leak/four", 0600) == 0;
    success = success && truncate(DISK "leak/three", 2) == 0;
    int fd = open(DISK "leak/three", O_RDONLY);
    success = success && fdstat(fd, &meta) == 0 && meta.size == 2;
    int dir = opendir(DISK "leak");
    success = success && fdstat(dir, &meta) == 0 && meta.ftype == FL_DIR;
    success = success && unlink(DISK "leak/one") == 0;
    success = success && unlink(DISK "leak/three") == 0;
    success = success && unlink(DISK "leak/four") == 0;
    success = success && rmdir(DISK "leak") == 0;
    close(dir);
    close(fd);
    return success ? 0 : -1;
}

static int leak_files_errors()
{
    struct filemeta meta;
    int success = failed(mkdir(DISK "Kah", 0755), EEXIST);
    success = success && failed(rmdir(DISK "Kah"), ENOTEMPTY);
    success = success && failed(unlink(DISK "Kah"), EPERM);
    success = success && failed(rename(DISK "Kah", DISK "Kah/in"), EINVAL);
    success = success && failed(link(DISK "Kah", DISK "other"), EPERM);
    success = success && failed(symlink("Kah", DISK "Kah"), EEXIST);
    success = success && failed(chmod(DISK "none", 0755), ENOENT);
    success = success && failed(truncate(DISK "Kah", 0), EISDIR);
    success = success && failed(umount(DISK "Kah"), EINVAL);
    success = success && failed(mount("/sda", "/mnt/other", "ext2"), EBUSY);
    success = success && failed(mkfs("/sda", "ext2"), EBUSY);
    success = success && failed(fdstat(77, &meta), EBADF);
    success = success && failed(fdstat(1, (void *)8), EFAULT);
    success = success && failed(stat(DISK "Kah", (void *)8), EFAULT);
    return success ? 0 : -1;
}

/* The umount forgets the names, there are never the same ones */
static int leak_files_threads()
{
    int success = mount("/sda", "/mnt/disk", "ext2") == 0 && run_child("files", "25") == 0;
    return umount("/mnt/disk") == 0 && success ? 0 : -1;
}

static int leak_driver()
{
    int success = rmmod("vfat", 0) == 0 && insmod(driver("vfat.ko")) == 0 && failed(insmod(driver("vfat.ko")), EEXIST);
    success = success && failed(rmmod("vga", 0), ENOTSUP) && failed(insmod(invalid_path), ENOEXEC);
    return success && failed(insmod(child_path), ENOEXEC) ? 0 : -1;
}

static int leak_driver_disks()
{
    return rmmod("ata.ko", 0) == 0 && insmod(driver("ata.ko")) == 0 ? 0 : -1;
}

static int leak_mount()
{
    int success = mount("/sda", "/mnt/disk", "ext2") == 0;
    success = success && put_file(DISK "file", "text") && unlink(DISK "file") == 0;
    return umount("/mnt/disk") == 0 && success ? 0 : -1;
}

static int leak_sleep()
{
    sleep_us(MSEC);
    return 0;
}

static int leak_futex()
{
    long pids[2];
    int success = start_waiters(pids, 2);
    success = futex_requeue(&futexes[0], 1, 1, &futexes[1]) == 1 && success;
    success = futex_wake(&futexes[1], 1) == 1 && success;
    return wait_all(pids, 2) && success && futex_wait(&futexes[0], 0, 1) == -1 ? 0 : -1;
}

static int leak_spawn()
{
    int fds[2];
    long pid = start_child(0, fds, "hello", 0);
    int success = pid > 0 && answer(fds) && wait(pid, 0, 0) == pid;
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
    long pid = start_child(0, fds, "fault", "null");
    int success = pid > 0 && read_all(fds[0], &ch, 1) == 0 && ch == 'r';
    success = success && wait(pid, 0, 0) == pid;
    close_pipe(fds);
    return success ? 0 : -1;
}

/* The process is killed while the screen is still open and mapped */
static int leak_screen_fault()
{
    int fds[2];
    char ch = 0;
    long pid = start_child(0, fds, "fault", "screen-end");
    int success = pid > 0 && read_all(fds[0], &ch, 1) == 0 && ch == 'r';
    success = success && wait(pid, 0, 0) == pid;
    close_pipe(fds);
    return success ? 0 : -1;
}

static int leak_spawn_invalid()
{
    int streams[] = { 0, 1, 1 };
    const char *args[] = { 0 };
    return spawn(invalid_path, args, streams) <= 0 && spawn(missing_path, args, streams) <= 0 ? 0 : -1;
}

static int leak_orphans()
{
    return run_child("orphans", 0) == 0 ? 0 : -1;
}

static int leak_process_threads()
{
    return run_child("threads", 0) == 0 ? 0 : -1;
}

/* Some resources must be released by the process itself, whatever it does */
static int leak_signal(const char *mode)
{
    return killed(mode, SIGTERM, SIGTERM) ? 0 : -1;
}

static int leak_signal_read()
{
    return leak_signal("read");
}

static int leak_signal_threads()
{
    return leak_signal("threads");
}

static int leak_signal_handler()
{
    signals = 0;
    signal(SIGUSR2, on_signal, 0, 0);
    kill(getpid(), SIGUSR2);
    signal(SIGUSR2, SIG_DFL, 0, 0);
    return signals == 1 ? 0 : -1;
}

static int leak_stop()
{
    return stopped_twice("read", SIGSTOP) ? 0 : -1;
}

static int leak_alarm()
{
    return run_child("stopped", "alarm-end") == 3 ? 0 : -1;
}

static int leak_thread()
{
    long pid = thread(end_thread, 5);
    return pid > 0 && wait(pid, 0, 0) == pid ? 0 : -1;
}

static int leak_full()
{
    const char *args[] = { "full", 0 };
    int streams[] = { 0, 1, 1 };
    struct exitinfo info = { 0, 0 };
    long pid = spawn(child_path, args, streams);
    int success = pid > 0 && wait(pid, &info, 0) == pid && info.signum == SIGKILL;
    return success ? 0 : -1;
}

/* The memory given to a system call disappears while the kernel uses it */
static int leak_race_read() { return run_child("race", "r"); }
static int leak_race_pipe() { return run_child("race", "p"); }
static int leak_race_futex() { return run_child("race", "f"); }
static int leak_race_info() { return run_child("race", "i"); }
static int leak_race_path() { return run_child("race", "o"); }
static int leak_race_descriptor() { return run_child("race", "d"); }
static int leak_race_thread() { return run_child("race", "t"); }
static int leak_race_spawn() { return run_child("race", "a"); }

/* Same thing without any race: the kernel ignores the protection of the pages */
static void test_protected_memory()
{
    int fds[2];
    char *page = mmap(4096);
    page[0] = 'a';
    pipe(fds);
    int success = mprotect(page, 4096, PROT_NONE) == 0;
    success = success && write(fds[1], page, 1) == -1 && sys_errno == EFAULT;
    write(fds[1], "z", 1);
    success = success && read(fds[0], page, 1) == -1 && sys_errno == EFAULT;
    report("unmapped: memory without any right", success);

    success = mprotect(page, 4096, PROT_READ) == 0 && page[0] == 'a';
    success = success && read(fds[0], page, 1) == -1 && sys_errno == EFAULT;
    success = success && write(fds[1], page, 1) == 1 && page[0] == 'a';
    report("unmapped: memory which can't be written", success);

    char text[2] = { 0, 0 };
    success = read(fds[0], text, 2) == 2 && text[0] == 'z' && text[1] == 'a';
    report("unmapped: a failure loses nothing on a pipe", success);
    munmap(page, 4096);
    close(fds[0]);
    close(fds[1]);
}

static void test_unmapped()
{
    test_protected_memory();
    /* Each of those programs already does many system calls */
    loops = 4;
    test_leak("unmap memory while it is read", leak_race_read);
    test_leak("unmap memory used by a pipe", leak_race_pipe);
    test_leak("unmap memory used by a futex", leak_race_futex);
    test_leak("unmap memory used by a request", leak_race_info);
    test_leak("unmap a path", leak_race_path);
    test_leak("unmap memory which gets descriptors", leak_race_descriptor);
    test_leak("unmap the parameters of a thread", leak_race_thread);
    test_leak("unmap the arguments of a process", leak_race_spawn);
    loops = 20;
}

static void test_leaks()
{
    loops = 4; /* This one is slow */
    test_leak("take all the memory", leak_full);
    loops = 20;
    test_leak("sleep", leak_sleep);
    test_leak("wait on a futex", leak_futex);
    test_leak("open a pipe", leak_pipe);
    test_leak("map memory", leak_memory);
    test_leak("change the access of memory", leak_mprotect);
    test_leak("cut memory with several threads", leak_cuts);
    test_leak("map a file", leak_file_shared);
    test_leak("map a private file", leak_file_private);
    test_leak("open a file", leak_open);
    if (screen_length != 0) {
        test_leak("draw on the screen", leak_screen);
        test_leak("give the seat", leak_seat);
        test_leak("run a process which crashes with the screen", leak_screen_fault);
    }
    test_leak("open a missing file", leak_open_missing);
    if (mount("/sda", "/mnt/disk", "ext2") == 0) {
        test_leak("create and remove files", leak_files);
        test_leak("fail on files", leak_files_errors);
        report("files: several threads change the same ones", run_child("files", "150") == 0);
        report("umount: after all of them", umount("/mnt/disk") == 0);
        test_leak("mount and umount", leak_mount);
        test_leak("remove and load a driver", leak_driver);
        test_leak("remove and load the disks", leak_driver_disks);
        loops = 4;
        test_leak("several threads change the same files", leak_files_threads);
        loops = 20;
    }
    test_leak("run a process", leak_spawn);
    test_leak("run a missing program", leak_spawn_missing);
    test_leak("use a terminal", leak_pty);
    test_leak("duplicate a file", leak_dup);
    test_leak("run an invalid program", leak_spawn_invalid);
    test_leak("run a process which crashes", leak_spawn_fault);
    test_leak("run a thread", leak_thread);
    test_leak("run a process with threads", leak_process_threads);
    test_leak("run a process with orphans", leak_orphans);
    test_leak("run a handler", leak_signal_handler);
    test_leak("kill a process which reads", leak_signal_read);
    test_leak("kill a process with threads", leak_signal_threads);
    test_leak("stop and continue a process", leak_stop);
    test_leak("end with an alarm", leak_alarm);
}

// -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=

static void set_path(char *path, const char *program, int dir, const char *name)
{
    int len = 0;
    for (; len < dir; ++len)
        path[len] = program[len];
    len = put_text(path, len, name);
    path[len] = '\0';
}
/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

#define CPUS_MAX 4
#define MEET_COUNT 100
#define REMAP_COUNT 50

static volatile int meet_arrived;
static volatile int meet_round;
static volatile int meet_stop;
static char *volatile remap_page;
static volatile int remap_round;
static volatile int remap_ready;
static volatile int remap_errors;

/* Wait for all the others, again and again, without any system call */
static void meet(int count, xtime_t end)
{
    while (!meet_stop) {
        int round = meet_round;
        if (atomic_add(&meet_arrived, 1) == count - 1) {
            meet_arrived = 0;
            meet_round = round + 1;
        }
        while (meet_round == round && !meet_stop) {
            __asm__ volatile("pause");
            if (end != 0 && now() > end)
                meet_stop = 1;
        }
        if (meet_round >= MEET_COUNT)
            meet_stop = 1;
    }
}

static void meet_thread(long count)
{
    meet(count, 0);
    exit(0);
}

/* On the same processor, they would need a tick of the clock for each round */
static int run_at_once(int count)
{
    long pids[CPUS_MAX];
    meet_arrived = 0;
    meet_round = 0;
    meet_stop = 0;
    for (int i = 1; i < count; ++i)
        pids[i] = thread(meet_thread, count);
    meet(count, now() + 300 * MSEC);
    for (int i = 1; i < count; ++i)
        wait(pids[i], 0, 0);
    return meet_round >= MEET_COUNT;
}

static void remap_thread(long param)
{
    (void)param;
    remap_ready = 1;
    for (int i = 1; i <= REMAP_COUNT; ++i) {
        while (remap_round < i)
            __asm__ volatile("pause");
        if (*(volatile int *)remap_page != i)
            remap_errors++;
        atomic_add(&meet_arrived, 1);
    }
    exit(0);
}

static void test_processors()
{
    collect();
    int cpus = 1;
    while (cpus < CPUS_MAX && (run_at_once(cpus + 1) || run_at_once(cpus + 1)))
        cpus++;
    char line[] = "[CPUS] 0";
    line[7] += cpus;
    write(1, line, 8);

    /* Another processor must forget the page we have replaced */
    char *page = mmap(4096);
    remap_page = page;
    remap_ready = 0;
    remap_round = 0;
    remap_errors = 0;
    meet_arrived = 0;
    long pid = thread(remap_thread, 0);
    int success = pid > 0;
    /* Its stack is mapped when it starts, that must not take the place of our page */
    while (success && !remap_ready)
        sleep_us(MSEC);
    for (int i = 1; i <= REMAP_COUNT && success; ++i) {
        /* The previous page is used for something else */
        munmap(page, 4096);
        char *other = mmap(4096);
        *(volatile int *)other = -i;
        success = mmap_at(page, 4096, MAP_ANONYMOUS | PROT_READ | PROT_WRITE | MAP_FIXED, -1, 0) == page;
        if (!success)
            break;
        *(volatile int *)page = i;
        remap_round = i;
        while (meet_arrived < i)
            __asm__ volatile("pause");
        munmap(other, 4096);
    }
    remap_round = REMAP_COUNT;
    success = pid > 0 && wait(pid, 0, 0) == pid && success && remap_errors == 0;
    munmap(page, 4096);
    report("cpu: all of them see a new mapping", success);
}

/* Stop the computer while programs use both volumes. The script looks if it's really
 * off and at what remains on the disks. */
static void test_shutdown()
{
    struct filemeta meta;
    int success = mkfs("/sdb", "vfat") == 0 && mount("/sdb", "/mnt/fat", "vfat") == 0;
    success = success && mount("/sda", "/mnt/disk", "ext2") == 0 && mkdir(DISK "stop", 0755) == 0;
    success = success && start_quiet("stop", "polite") > 0 && start_quiet("stop", "stubborn") > 0;
    xtime_t limit = now() + 3000 * MSEC;
    while (success && (stat(DISK "stop/ready1", &meta) != 0 || stat(DISK "stop/ready2", &meta) != 0) && now() < limit)
        sleep_us(10 * MSEC);
    success = success && now() < limit && chdir(FAT) == 0;
    success = success && failed(power(1, 0), EINVAL) && failed(power(SPW_SHUTDOWN, -1), EINVAL);
    signal(SIGTERM, SIG_IGN, 0, 0);
    success = success && power(SPW_SHUTDOWN, 1500) == 0 && failed(power(SPW_REBOOT, 0), EALREADY);
    const char *args[] = { "exit", "0", 0 };
    int streams[] = { 0, 1, 1 };
    report("shutdown: starts, and no process can start", success && failed(spawn(child_path, args, streams), EAGAIN));
}

int main(int argc, char **argv)
{
    /* The other programs are in the same directory */
    int len = 0, dir = 0;
    for (; argv[0][len] && len < 56; ++len) {
        if (argv[0][len] == '/')
            dir = len + 1;
    }
    set_path(child_path, argv[0], dir, "child");
    set_path(fpu_path, argv[0], dir, "fpu");
    set_path(missing_path, argv[0], dir, "missing");
    set_path(big_path, argv[0], dir, "big");
    set_path(invalid_path, argv[0], dir, "invalid");

    /* Most of the tests look at the error, the children have the same */
    signal(SIGPIPE, SIG_IGN, 0, 0);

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
    test_open();
    test_files();
    test_pointers();
    report("map: open a pipe to look at the memory", pipe(probe) == 0);
    test_munmap();
    test_mmap();
    test_mmap_shared();
    test_mmap_file();
    test_mprotect();
    test_screen();
    if (screen_length != 0)
        test_seat();
    if (screen_length != 0)
        test_fault("screen-end", "fault: write after the end of the screen");
    test_fault("munmap", "fault: use unmapped memory");
    test_fault("read-only", "fault: write on a read-only page");
    test_fault("no-access", "fault: read a page without any access");
    test_fault("new-no-access", "fault: read a new page without any access");
    test_fault("end-of-file", "fault: read after the end of a mapped file");
    test_env();
    test_dup();
    test_pty();
    test_pty_program();
    test_wait();
    test_orphans();
    test_pipe_end();
    test_threads();
    test_signals();
    test_signal_process();
    test_pty_signals();
    test_stop();
    test_pty_stop();
    test_signal_info();
    test_alarm();
    test_closed();
    test_calls();
    test_processors();
    test_fpu();
    test_futex();
    test_locks();
    test_timers();
    test_futex_limits();
    test_leaks();
    test_unmapped();

    test_shutdown();

    print(failures == 0 ? "[DONE] success" : "[DONE] failure");
    for (;;)
        sleep_us(1000 * MSEC); /* Until the end of the computer */
}
