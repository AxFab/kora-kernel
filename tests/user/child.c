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
    if (equals(name, "slow")) // Nothing wrong
        sleep_us(100 * MSEC);
    else if (equals(name, "null"))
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

/* -- Signals --------------------------------------------------------------- */
static volatile int signals = 0;
static void wait_futex(long value);
static volatile char *broken;

static void on_signal(int signum)
{
    (void)signum;
    signals++;
}

static void on_fault_exit(int signum)
{
    exit(40 + signum);
}

/* Make the memory valid, so the program goes on */
static void on_fault_fix(int signum)
{
    (void)signum;
    signals++;
    mprotect((void *)broken, 4096, PROT_READ | PROT_WRITE);
}

static void on_fault_again(int signum)
{
    (void)signum;
    signals++;
    *(volatile int *)0x10 = 1;
}

/* Give what is known of a fault: one byte for each thing which is right */
static void *info_addr;
static int info_code;

static void on_info(int signum, struct siginfo *info, void *context)
{
    exit(info->signo == signum && info->code == info_code && info->addr == info_addr && context == 0 ? 0 : 2);
}

static int do_info(const char *kind)
{
    for (int i = SIGILL; i <= SIGSEGV; ++i)
        signal_info(i, on_info, 0);
    if (equals(kind, "missing")) {
        info_code = SEGV_MAPERR;
        info_addr = (void *)0x10;
        *(volatile int *)0x10 = 1;
    } else if (equals(kind, "readonly")) {
        char *page = mmap(4096);
        mprotect(page, 4096, PROT_READ);
        info_code = SEGV_ACCERR;
        info_addr = &page[7];
        *(volatile char *)&page[7] = 1;
    } else if (equals(kind, "kernel")) {
        info_code = SEGV_MAPERR;
        info_addr = (void *)0xC0100000;
        *(volatile int *)0xC0100000 = 1;
    } else if (equals(kind, "illegal")) {
        info_code = ILL_ILLOPN;
        __asm__ volatile("call 1f; 1: pop %0; add $(2f - 1b), %0; mov %0, %1; 2: ud2" : "=&r"(info_addr), "=m"(info_addr));
    } else if (equals(kind, "divide")) {
        info_code = FPE_INTDIV;
        __asm__ volatile("call 1f; 1: pop %%ecx; add $(2f - 1b), %%ecx; mov %%ecx, %0; xor %%ecx, %%ecx; xor %%edx, %%edx; 2: div %%ecx"
                         : "=m"(info_addr) : : "eax", "ecx", "edx");
    } else if (equals(kind, "float")) {
        // The exception comes with the next instruction of the FPU
        unsigned short fcw = 0x037B;
        info_code = FPE_FLTDIV;
        __asm__ volatile("fldcw %1; call 1f; 1: pop %%ecx; add $(2f - 1b), %%ecx; mov %%ecx, %0; fld1; fldz; fdivrp; 2: fwait"
                         : "=m"(info_addr) : "m"(fcw) : "ecx");
    }
    return 1;
}

/* Programs to be stopped and continued */
static int do_stopped(const char *mode, const char *program)
{
    char ch = 'r';
    if (equals(mode, "ticks")) { // Writes all the time, with a thread which does nothing
        thread(wait_futex, 0);
        for (;;) {
            write(1, "t", 1);
            sleep_us(5 * MSEC);
        }
    } else if (equals(mode, "sleep")) { // It must not see that it was stopped
        xtime_t delay = 100 * MSEC, remain = 0;
        write(1, &ch, 1);
        return syscall(SYS_SLEEP, (long)&delay, (long)&remain, 0, 0, 0) == 0 ? 3 : 1;
    } else if (equals(mode, "futex")) {
        write(1, &ch, 1);
        return futex_wait(&data[1], data[1], 100 * MSEC) == -1 && sys_errno == ETIMEDOUT ? 3 : 1;
    } else if (equals(mode, "read")) {
        write(1, &ch, 1);
        return read(0, &ch, 1) == 1 ? ch : 1;
    } else if (equals(mode, "shell")) { // Does nothing
        write(1, &ch, 1);
        for (;;)
            sleep_us(1000 * MSEC);
    } else if (equals(mode, "blocked")) { // Stopped only once it's possible
        block(SIG_BLOCK, SIGBIT(SIGTSTP));
        kill(getpid(), SIGTSTP);
        write(1, &ch, 1);
        block(SIG_SETMASK, 0);
        return 3;
    } else if (equals(mode, "cancel")) { // SIGCONT forgets it
        block(SIG_BLOCK, SIGBIT(SIGTSTP));
        kill(getpid(), SIGTSTP);
        kill(getpid(), SIGCONT);
        block(SIG_SETMASK, 0);
        return 3;
    } else if (equals(mode, "caught")) {
        signal(SIGTSTP, on_signal, 0, 0);
        signal(SIGCONT, on_signal, 0, 0);
        write(1, &ch, 1);
        for (int i = 0; i < 2; ++i) { // SIGTSTP, then SIGCONT after SIGSTOP
            if (read(0, &ch, 1) != -1 || sys_errno != EINTR)
                return 1;
            write(1, "h", 1);
        }
        return signals == 2 ? 3 : 1;
    } else if (equals(mode, "parent")) { // Ends before its child, which is stopped
        const char *args[] = { "stopped", "read", 0 };
        int streams[] = { 0, 1, 1 };
        struct exitinfo info;
        long pid = spawn(program, args, streams);
        sleep_us(20 * MSEC);
        kill(pid, SIGSTOP);
        return wait(pid, &info, WAIT_STOPPED) == pid ? 3 : 1;
    } else if (equals(mode, "orphan")) { // Nobody could continue it
        sleep_us(50 * MSEC); // Our parent has ended
        kill(getpid(), SIGTSTP);
        write(1, "o", 1);
    } else if (equals(mode, "orphans")) {
        const char *args[] = { "stopped", "orphan", 0 };
        int streams[] = { 0, 1, 1 };
        return spawn(program, args, streams) > 0 ? 3 : 1;
    } else if (equals(mode, "tty")) { // The signals of the terminal are ignored
        signal(SIGTTIN, SIG_IGN, 0, 0);
        return read(0, &ch, 1) == -1 && sys_errno == EIO ? 3 : 1;
    } else if (equals(mode, "tostop")) {
        return write(1, "w", 1) == 1 ? 3 : 1;
    } else if (equals(mode, "alarm")) {
        alarm_us(30 * MSEC);
        sleep_us(1000 * MSEC);
    } else if (equals(mode, "alarm-end")) { // The alarm isn't there anymore
        alarm_us(1000 * MSEC);
        return 3;
    }
    return 1;
}

static int overflow(int value)
{
    volatile char buf[1000];
    buf[value % 1000] = value;
    return overflow(value + 1) + buf[0];
}

/* The result depends on all the registers */
static unsigned compute()
{
    unsigned a = 1, b = 2, c = 3, d = 5, e = 7;
    for (int i = 0; i < 3000000; ++i) {
        a = a * 31 + b;
        b = (b ^ c) + (a >> 7);
        c += d * 17;
        d = (d << 3) ^ (e >> 2);
        e = e + a + (b > c);
    }
    return a ^ b ^ c ^ d ^ e;
}

static void wait_futex(long value)
{
    (void)value;
    data[1] = 0;
    futex_wait(&data[1], 0, -1);
    exit(0);
}

static void spin_thread(long value)
{
    (void)value;
    for (;;)
        work(100000);
}

static void fault_thread(long value)
{
    *(volatile int *)0x10 = value;
}

/* Give our own registers to the kernel, as if a handler was at its end */
static void fake_return(unsigned eip, unsigned eflags)
{
    static unsigned frame[32 + 128];
    static unsigned stack[1024];
    // signum, info, context, mask, edi, esi, ebp, ebx, edx, ecx, eax, eip, eflags, esp,
    // then the FPU
    frame[13] = eip;
    frame[14] = eflags;
    frame[15] = (unsigned)&stack[1000];
    __asm__ volatile("mov %0, %%esp; int $0x40" : : "r"(&frame[2]), "a"(SYS_SIGRETURN));
}

static void privileged()
{
    write(1, "r", 1);
    __asm__ volatile("cli");
    write(1, "s", 1);
    exit(0);
}

/* Receive some signals. We write one byte once we are ready. */
static int do_signal(const char *mode, const char *program)
{
    char ch;
    if (equals(mode, "count")) { // During a long computation
        unsigned expected = compute();
        signal(SIGUSR1, on_signal, 0, 0);
        write(1, "r", 1);
        while (signals < 20) {
            if (compute() != expected)
                return 1;
        }
        return 0;
    }
    if (equals(mode, "spin")) {
        write(1, "r", 1);
        spin_thread(0);
    } else if (equals(mode, "read")) {
        write(1, "r", 1);
        read(0, &ch, 1);
        return 1;
    } else if (equals(mode, "wait")) {
        const char *args[] = { "sleep", 0 };
        int streams[] = { 0, 1, 1 };
        spawn(program, args, streams);
        write(1, "r", 1);
        wait(-1, 0, 0);
        return 1;
    } else if (equals(mode, "threads")) { // Blocked, or not
        thread(wait_futex, 0);
        thread(spin_thread, 0);
        write(1, "r", 1);
        wait_futex(0);
    } else if (equals(mode, "thread-fault")) {
        thread(fault_thread, 0);
        write(1, "r", 1);
        for (;;)
            sleep_us(1000 * MSEC);
    } else if (equals(mode, "main-ended")) { // Only a thread remains
        thread(wait_futex, 0);
        write(1, "r", 1);
        return 5;
    } else if (equals(mode, "fault-exit")) {
        signal(SIGSEGV, on_fault_exit, 0, 0);
        *(volatile int *)0x10 = 1;
        return 1;
    } else if (equals(mode, "divide-exit")) {
        volatile int zero = 0;
        signal(SIGFPE, on_fault_exit, 0, 0);
        return 1 / zero;
    } else if (equals(mode, "privilege-exit")) {
        signal(SIGSEGV, on_fault_exit, 0, 0);
        __asm__ volatile("cli");
        return 1;
    } else if (equals(mode, "illegal-exit")) {
        signal(SIGILL, on_fault_exit, 0, 0);
        __asm__ volatile("ud2");
        return 1;
    } else if (equals(mode, "fault-fix")) {
        broken = mmap(4096);
        mprotect((void *)broken, 4096, PROT_READ);
        signal(SIGSEGV, on_fault_fix, 0, 0);
        broken[5] = 'z';
        return broken[5] == 'z' && signals == 1 ? 0 : 1;
    } else if (equals(mode, "fault-again")) {
        signal(SIGSEGV, on_fault_again, 0, 0);
        *(volatile int *)0x10 = 1;
    } else if (equals(mode, "fault-blocked")) {
        signal(SIGSEGV, on_fault_exit, 0, 0);
        block(SIG_BLOCK, ~0u);
        *(volatile int *)0x10 = 1;
    } else if (equals(mode, "fault-ignored")) {
        signal(SIGSEGV, SIG_IGN, 0, 0);
        *(volatile int *)0x10 = 1;
    } else if (equals(mode, "overflow")) {
        signal(SIGSEGV, on_fault_exit, 0, 0);
        return overflow(0);
    } else if (equals(mode, "lost-stack")) {
        signal(SIGUSR1, on_signal, 0, 0);
        __asm__ volatile("mov $0xC0100000, %%esp; int $0x40" : : "a"(SYS_KILL), "c"(0), "d"(SIGUSR1), "b"(KILL_THREAD));
    } else if (equals(mode, "return-lost")) {
        __asm__ volatile("mov $0xC0100000, %%esp; int $0x40" : : "a"(SYS_SIGRETURN));
    } else if (equals(mode, "return-kernel")) {
        fake_return(0x00102000, 0x202);
    } else if (equals(mode, "return-privilege")) {
        fake_return((unsigned)privileged, 0x3002); // I/O allowed, without interruptions
    } else if (equals(mode, "inherit")) {
        // What our parent has ignored or blocked
        struct sigact action = { 0, 0, 0, 0 };
        syscall(SYS_SIGACTION, SIGUSR1, 0, (long)&action, 0, 0);
        int code = action.handler == SIG_IGN ? 1 : action.handler == SIG_DFL ? 0 : 100;
        syscall(SYS_SIGACTION, SIGUSR2, 0, (long)&action, 0, 0);
        code += action.handler == SIG_DFL ? 0 : 100;
        return code + (block(SIG_BLOCK, 0) == SIGBIT(SIGTERM) ? 2 : 0);
    } else if (equals(mode, "window")) {
        signal(SIGWINCH, on_signal, 0, 0);
        write(1, "r", 1);
        return read(0, &ch, 1) == -1 && sys_errno == EINTR && signals == 1 ? 7 : 1;
    }
    return 1;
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

/* Take all the memory. A system call gives an error when there is none left, but
 * then the program can only be killed. */
static int do_full(const char *program)
{
    const int size = 1 << 20;
    char *blocks[100];
    int count = 0, ret;
    for (; count < 100; ++count) {
        blocks[count] = mmap_at(0, size, MAP_ANONYMOUS | PROT_READ | PROT_WRITE, -1, 0);
        if ((long)blocks[count] == -1)
            return 1;
    }

    /* The last pages (more than those kept for the kernel) are taken by the reads */
    struct resources res;
    int i = 0;
    while (resources(&res) == 0 && res.pages_free > res.pages_total / 32 + 600 && i < count) {
        for (int j = 0; j < size; j += 4096)
            blocks[i][j] = 1;
        i++;
    }
    int fd = open(program, O_RDONLY);
    int off = 0;
    do {
        xtime_t start = 0;
        syscall(SYS_SEEK, fd, (long)&start, 0, 0, 0);
        ret = read(fd, blocks[i] + off, 5 * 4096);
        off += 5 * 4096;
        if (off + 5 * 4096 > size) {
            off = 0;
            i++;
        }
    } while (ret > 0 && i < count);
    if (ret != -1 || sys_errno != ENOMEM)
        return 2;
    for (; i < count; ++i) {
        for (int j = 0; j < size; j += 4096)
            blocks[i][j] = 1;
    }
    return 3;
}

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

#define RACE_SIZE 0x8000
#define RACE_COUNT 12

/* A thread gives this memory to the kernel, while another one unmaps it */
static char *race_area;
static char race_mode;
static const char *race_program;
static volatile int race_ready;
static volatile int race_stop;
static volatile int race_error;

/* The kernel must do what we asked or answer with an error, nothing else */
static int race_result(long ret, int other)
{
    if (ret == -1 && sys_errno != EFAULT && sys_errno != other)
        race_error = sys_errno;
    return ret != -1;
}

/* Take back all what was written on a pipe */
static void race_pipe(int *fds, char *area)
{
    static char buf[6000];
    long left = write(fds[1], area, sizeof(buf));
    race_result(left, EFAULT);
    while (left > 0) {
        long len = read(fds[0], area + 0x4000, left);
        if (!race_result(len, EFAULT))
            len = read(fds[0], buf, left);
        if (len <= 0)
            race_error = -1;
        left = len <= 0 ? 0 : left - len;
    }
}

static void race_exit(long value)
{
    exit(value & 0);
}

static void race_calls(long value)
{
    int fds[2], pair[2];
    int zero = open("/zero", O_RDONLY);
    int file = open(race_program, O_RDONLY);
    int tty = open("/ptmx", O_RDWR);
    pipe(fds);
    race_ready = 1;
    int count = race_mode == 'a' ? RACE_COUNT / 3 : RACE_COUNT;
    for (int i = 0; i < count; ++i) {
        char *area = race_area + i % 8 * 4096;
        long ret;
        switch (race_mode) {
        case 'r': /* Through a buffer of the kernel, or through the block cache */
            race_result(read(zero, race_area, RACE_SIZE), EFAULT);
            syscall(SYS_SEEK, file, (long)area, 0, 0, 0);
            race_result(read(file, race_area, RACE_SIZE), EFAULT);
            break;
        case 'p':
            race_pipe(fds, race_area);
            break;
        case 'f':
            race_result(futex_wait((int *)area, 0, 1), ETIMEDOUT);
            race_result(futex_wake((int *)area, 1), EFAULT);
            break;
        case 'i':
            race_result(fcntl(tty, TCGETS, (long)area), EFAULT);
            race_result(fcntl(tty, TIOCSWINSZ, (long)area), EFAULT);
            race_result(syscall(SYS_GINFO, SNFO_RESOURCES, (long)area, 4096, 0, 0), EFAULT);
            race_result(syscall(SYS_XTIME, 0, (long)area, 0, 0, 0), EFAULT);
            race_result(syscall(SYS_SIGACTION, SIGUSR1, 0, (long)area, 0, 0), EFAULT);
            race_result(syscall(SYS_SIGPROCMASK, SIG_BLOCK, (long)area, (long)area + 8, 0, 0), EFAULT);
            break;
        case 'o':
            ret = open(area, O_RDONLY);
            if (race_result(ret, ENOENT))
                close(ret);
            race_result(syscall(SYS_FSTAT, (long)race_program, (long)area, 0, 0, 0), EFAULT);
            ret = opendir("/");
            race_result(syscall(SYS_READDIR, ret, (long)area, 4096, 0, 0), EFAULT);
            close(ret);
            break;
        case 'd': /* A failure must not keep the descriptors */
            if (race_result(pipe((int *)area), EFAULT)) {
                close(fds[1] + 1);
                close(fds[1] + 2);
            }
            break;
        case 't':
            ret = syscall(SYS_THREAD, 0, (long)race_exit, (long)area, 4096, 0);
            if (race_result(ret, EFAULT))
                wait(ret, 0, 0);
            break;
        case 'a': {
            const char *args[] = { "exit", area, 0 };
            int streams[] = { 0, 1, 1 };
            ret = spawn_env(race_program, args, (const char **)area, streams);
            if (race_result(ret, EFAULT))
                wait(ret, 0, 0);
            break;
        }
        }
    }
    if (race_mode == 'd' && (pipe(pair) != 0 || pair[0] != fds[1] + 1))
        race_error = -2;
    race_stop = 1;
    exit(0);
}

static int do_race(const char *mode, const char *program)
{
    race_mode = mode[0];
    race_program = program;
    race_area = mmap(RACE_SIZE);
    if (thread(race_calls, 0) <= 0)
        return -3;
    /* Else its stack could take the place of what we unmap */
    while (!race_ready)
        sleep_us(MSEC);
    while (!race_stop) {
        munmap(race_area, RACE_SIZE);
        if (mmap_at(race_area, RACE_SIZE, MAP_FIXED | MAP_ANONYMOUS | PROT_READ | PROT_WRITE, -1, 0) != race_area)
            return -4;
    }
    return race_error;
}

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

#define STRESS_DIR "/mnt/disk/stress"
#define STRESS_THREADS 4

static int stress_count;
static volatile int stress_error;

static int add_name(char *path, int len, const char *name)
{
    path[len++] = '/';
    while (*name)
        path[len++] = *name++;
    path[len] = '\0';
    return len;
}

/* There are few names, so that the threads often use the same ones */
static void stress_path(char *path, unsigned *seed)
{
    char name[] = "a";
    int len = add_name(path, 0, "mnt/disk/stress");
    *seed = *seed * 1103515245 + 12345;
    unsigned value = *seed >> 16;
    for (int i = value % 3; i >= 0; --i) {
        value /= 3;
        name[0] = 'a' + value % 3;
        len = add_name(path, len, name);
    }
}

/* The tasks may remove what the others are using, but nothing else can fail */
static void stress_thread(long id)
{
    char path[64], other[64];
    struct filemeta meta;
    unsigned seed = (getpid() * 100 + id) * 7919;
    for (int i = 0; i < stress_count; ++i) {
        stress_path(path, &seed);
        stress_path(other, &seed);
        seed = seed * 1103515245 + 12345;
        long ret = 0;
        switch ((seed >> 16) % 10) {
        case 0:
        case 1:
            ret = mkdir(path, 0755);
            break;
        case 2:
            ret = rmdir(path);
            break;
        case 3:
            ret = unlink(path);
            break;
        case 4:
        case 5:
            ret = rename(path, other);
            break;
        case 6:
            ret = link(path, other);
            break;
        case 7:
            ret = symlink("../a/b", path);
            break;
        case 8:
            ret = truncate(path, (seed >> 20) % 3000);
            break;
        case 9:
            ret = create(path, O_RDWR, 0644);
            if (ret >= 0) {
                int fd = ret;
                ret = write(fd, path, 64) == 64 ? fdstat(fd, &meta) : -1;
                close(fd);
            }
            break;
        }
        /* This error might come from another thread, but none of them must have those */
        int error = sys_errno;
        if (ret == -1 && (error == EIO || error == EBADF || error == EFAULT || error == ENOSYS || error == EACCES))
            stress_error = error + 1000;
    }
    exit(0);
}

/* Remove a directory and all of its content, returns the number of files or -1 */
static int remove_all(char *path, int len)
{
    static struct dirent entries[8];
    int total = 0;
    for (;;) {
        /* Always start again, as the names we have read are removed */
        int fd = opendir(path);
        long count = syscall(SYS_READDIR, fd, (long)entries, sizeof(entries), 0, 0);
        close(fd);
        const char *name = 0;
        for (int i = 0; i < count && name == 0; ++i) {
            if (!equals(entries[i].d_name, ".") && !equals(entries[i].d_name, ".."))
                name = entries[i].d_name;
        }
        if (count < 0)
            return -1;
        if (name == 0)
            return rmdir(path) == 0 ? total : -1;

        struct filemeta meta;
        int end = add_name(path, len, name);
        if (lstat(path, &meta) != 0)
            return -1;
        int ret = meta.ftype == FL_DIR ? remove_all(path, end) : unlink(path);
        if (ret < 0)
            return -1;
        total += 1 + ret;
        path[len] = '\0';
    }
}

static int do_files(int count)
{
    stress_count = count;
    static char path[4096]; // Without a value, else it takes 4 KB on the ramdisk
    for (unsigned i = 0; i < sizeof(STRESS_DIR); ++i)
        path[i] = STRESS_DIR[i];
    long pids[STRESS_THREADS];
    if (mkdir(path, 0755) != 0)
        return 1;
    for (int i = 0; i < STRESS_THREADS; ++i)
        pids[i] = thread(stress_thread, i + 1);
    for (int i = 0; i < STRESS_THREADS; ++i)
        wait(pids[i], 0, 0);
    if (stress_error != 0)
        return stress_error;
    return remove_all(path, sizeof(STRESS_DIR) - 1) < 0 ? 2 : 0;
}

/* For the shutdown: a program which ends by itself, and another one which doesn't
 * want to. Both use the volume. */
static void stop_handler(int signum)
{
    (void)signum;
    int fd = create("/mnt/disk/stop/ended", O_WRONLY, 0644);
    exit(write(fd, "ended", 5) == 5 ? 0 : 1);
}

static void do_stop(int polite)
{
    if (polite)
        signal(SIGTERM, stop_handler, 0, 0);
    else
        signal(SIGTERM, SIG_IGN, 0, 0);
    chdir("/mnt/disk/stop");
    int fd = create(polite ? "polite" : "stubborn", O_RDWR, 0644);
    write(fd, "0123456789", 10);
    char *map = mmap_at(0, 4096, MAP_SHARED | PROT_READ | PROT_WRITE, fd, 0);
    map[0] = 'X';
    int fat = create("/mnt/fat/open.txt", O_RDWR, 0644);
    write(fat, "text", 4);
    write(1, "[STOP] ready", 12);
    close(create(polite ? "ready1" : "ready2", O_RDWR, 0644));
    for (;;)
        sleep_us(1000 * MSEC);
}

int main(int argc, char **argv)
{
    const char *mode = argc > 1 ? argv[1] : "";
    if (equals(mode, "info"))
        return do_info(argv[2]);
    if (equals(mode, "stopped"))
        return do_stopped(argv[2], argv[0]);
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
    else if (equals(mode, "signal"))
        return do_signal(argv[2], argv[0]);
    else if (equals(mode, "race"))
        return do_race(argv[2], argv[0]);
    else if (equals(mode, "stop"))
        do_stop(argv[2][0] == 'p');
    else if (equals(mode, "files"))
        return do_files(number(argv[2]));
    else if (equals(mode, "full"))
        return do_full(argv[0]);
    else if (equals(mode, "futex"))
        return do_futex(argv[0], equals(argv[2], "shared"));
    else
        answer(equals(mode, "hello"));
    return 0;
}
