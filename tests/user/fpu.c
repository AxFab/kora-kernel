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

/* Program started by 'init' to look at the floating-point registers. What it does
 * depends of its first argument, it returns 0 when all is well. */

#define FCW_DEFAULT 0x37F
#define MXCSR_DEFAULT 0x1F80
#define ROUND_DOWN 0x400
#define ROUND_UP 0x800
#define ROUND_MASK 0xC00
#define DIVIDE_ZERO 4 /* For x87, shifted by 7 for the mask of SSE */

/* All the registers: x87 (as numbers, from the top) and SSE */
struct registers {
    double x87[8];
    unsigned xmm[8][4];
};

static volatile int signals = 0;
static volatile int errors = 0;
static volatile unsigned short thread_control = 0;
static volatile unsigned thread_mxcsr = 0;

static unsigned short control()
{
    unsigned short value;
    __asm__ volatile("fnstcw %0" : "=m"(value));
    return value;
}

static void set_control(unsigned short value)
{
    __asm__ volatile("fldcw %0" : : "m"(value));
}

static unsigned mxcsr()
{
    unsigned value;
    __asm__ volatile("stmxcsr %0" : "=m"(value));
    return value;
}

static void set_mxcsr(unsigned value)
{
    __asm__ volatile("ldmxcsr %0" : : "m"(value));
}

static void fill(struct registers *regs, int id)
{
    for (int i = 0; i < 8; ++i) {
        regs->x87[i] = id * 100 + i + 0.5;
        for (int j = 0; j < 4; ++j)
            regs->xmm[i][j] = id * 0x01010101 + i * 16 + j;
    }
}

static int same(const struct registers *a, const struct registers *b)
{
    const unsigned *x = (const unsigned *)a;
    const unsigned *y = (const unsigned *)b;
    for (unsigned i = 0; i < sizeof(*a) / sizeof(unsigned); ++i) {
        if (x[i] != y[i])
            return 0;
    }
    return 1;
}

#define LOAD_ALL                                                      \
    "fldl 56(%%esi); fldl 48(%%esi); fldl 40(%%esi); fldl 32(%%esi);" \
    "fldl 24(%%esi); fldl 16(%%esi); fldl 8(%%esi); fldl (%%esi);"    \
    "movups 64(%%esi), %%xmm0; movups 80(%%esi), %%xmm1;"             \
    "movups 96(%%esi), %%xmm2; movups 112(%%esi), %%xmm3;"            \
    "movups 128(%%esi), %%xmm4; movups 144(%%esi), %%xmm5;"           \
    "movups 160(%%esi), %%xmm6; movups 176(%%esi), %%xmm7;"

#define STORE_ALL                                                      \
    "fstpl (%%edi); fstpl 8(%%edi); fstpl 16(%%edi); fstpl 24(%%edi);" \
    "fstpl 32(%%edi); fstpl 40(%%edi); fstpl 48(%%edi); fstpl 56(%%edi);" \
    "movups %%xmm0, 64(%%edi); movups %%xmm1, 80(%%edi);"              \
    "movups %%xmm2, 96(%%edi); movups %%xmm3, 112(%%edi);"             \
    "movups %%xmm4, 128(%%edi); movups %%xmm5, 144(%%edi);"            \
    "movups %%xmm6, 160(%%edi); movups %%xmm7, 176(%%edi);"

/* Keep all the registers during a loop */
static void keep_spin(const struct registers *in, struct registers *out)
{
    int count = 3000000;
    __asm__ volatile(LOAD_ALL "1: decl %0; jnz 1b;" STORE_ALL
                     : "+r"(count) : "S"(in), "D"(out) : "memory", "cc");
}

/* Keep all the registers during a system call with a single argument */
static void keep_call(const struct registers *in, struct registers *out, int no, long arg, long arg2)
{
    __asm__ volatile("push %%edi;" LOAD_ALL "xor %%esi, %%esi; xor %%edi, %%edi; int $0x40; pop %%edi;" STORE_ALL
                     : "+a"(no), "+c"(arg), "+d"(arg2), "+S"(in)
                     : "D"(out), "b"(0) : "memory", "cc");
}

/* The registers of a new program, nothing comes from another one */
static int do_start()
{
    unsigned env[7];
    struct registers regs;
    unsigned *xmm = (unsigned *)regs.xmm;
    __asm__ volatile("movups %%xmm0, 64(%0); movups %%xmm1, 80(%0);"
                     "movups %%xmm2, 96(%0); movups %%xmm3, 112(%0);"
                     "movups %%xmm4, 128(%0); movups %%xmm5, 144(%0);"
                     "movups %%xmm6, 160(%0); movups %%xmm7, 176(%0);" : : "r"(&regs) : "memory");
    __asm__ volatile("fnstenv %0" : "=m"(env) : : "memory");
    for (int i = 0; i < 32; ++i) {
        if (xmm[i] != 0)
            return 1;
    }
    if ((env[0] & 0xFFFF) != FCW_DEFAULT || (env[1] & 0xFFFF) != 0 || (env[2] & 0xFFFF) != 0xFFFF)
        return 2;
    return mxcsr() == MXCSR_DEFAULT ? 0 : 3;
}

/* Several processes and threads do this at once */
static int keep(int id)
{
    static const unsigned short modes[] = { 0, ROUND_DOWN, ROUND_UP, ROUND_MASK };
    struct registers in, out;
    fill(&in, id);
    set_control(FCW_DEFAULT | modes[id & 3]);
    set_mxcsr(MXCSR_DEFAULT | (modes[id & 3] << 3));
    xtime_t delay = MSEC, remain;
    for (int i = 0; i < 20; ++i) {
        keep_spin(&in, &out);
        if (!same(&in, &out))
            return 1;
        keep_call(&in, &out, SYS_SLEEP, (long)&delay, (long)&remain);
        if (!same(&in, &out))
            return 2;
        if (control() != (FCW_DEFAULT | modes[id & 3]) || mxcsr() != (MXCSR_DEFAULT | (modes[id & 3] << 3)))
            return 3;
    }
    return 0;
}

static void keep_thread(long id)
{
    exit(keep(id));
}

static int do_threads()
{
    long pids[3];
    int code = 0;
    struct exitinfo info;
    for (int i = 0; i < 3; ++i)
        pids[i] = thread(keep_thread, 11 + i);
    code = keep(10);
    for (int i = 0; i < 3; ++i) {
        if (wait(pids[i], &info, 0) != pids[i] || info.code != 0 || info.signum != 0)
            code = 10 + info.code;
    }
    return code;
}

static void look_thread(long value)
{
    (void)value;
    thread_control = control();
    thread_mxcsr = mxcsr();
    exit(0);
}

/* A thread starts with the rounding mode of its creator (C11, 7.6) */
static int do_inherit()
{
    set_control(FCW_DEFAULT | ROUND_UP);
    set_mxcsr(MXCSR_DEFAULT | (ROUND_UP << 3));
    long pid = thread(look_thread, 0);
    if (wait(pid, 0, 0) != pid)
        return 1;
    return thread_control == (FCW_DEFAULT | ROUND_UP) && thread_mxcsr == (MXCSR_DEFAULT | (ROUND_UP << 3)) ? 0 : 2;
}

/* A handler has its own registers */
static void on_signal(int signum)
{
    struct registers in, out;
    if (do_start() != 0)
        errors++;
    fill(&in, 40 + signum);
    keep_call(&in, &out, SYS_SIGPROCMASK, SIG_BLOCK, 0);
    if (!same(&in, &out))
        errors++;
    set_control(ROUND_MASK);
    set_mxcsr(0);
    __asm__ volatile("fldpi; fldpi");
    signals++;
}

static int do_signal()
{
    struct registers in, out;
    fill(&in, 7);
    signal(SIGUSR1, on_signal, 0, 0);
    signal(SIGUSR2, on_signal, 0, 0);
    set_control(FCW_DEFAULT | ROUND_DOWN);
    set_mxcsr(MXCSR_DEFAULT | (ROUND_DOWN << 3));
    for (int i = 0; i < 10; ++i) {
        block(SIG_BLOCK, SIGBIT(SIGUSR2));
        kill(getpid(), SIGUSR2);
        keep_call(&in, &out, SYS_KILL, getpid(), SIGUSR1);
        if (!same(&in, &out) || signals != 2 * i + 1 || errors != 0)
            return 1;
        block(SIG_UNBLOCK, SIGBIT(SIGUSR2));
        if (signals != 2 * i + 2 || errors != 0)
            return 2;
        if (control() != (FCW_DEFAULT | ROUND_DOWN) || mxcsr() != (MXCSR_DEFAULT | (ROUND_DOWN << 3)))
            return 3;
    }
    return 0;
}

static void on_error(int signum)
{
    exit(40 + signum);
}

/* Stop on a division by zero, only when it was asked */
static int do_divide(int simd, int catch)
{
    volatile double one = 1.0, zero = 0.0;
    volatile double value = one / zero;
    unsigned scalar = 0x3F800000, null = 0;
    __asm__ volatile("movss %0, %%xmm0; divss %1, %%xmm0" : : "m"(scalar), "m"(null));
    if (value < 1e300 || (mxcsr() & DIVIDE_ZERO) == 0)
        return 1;
    __asm__ volatile("fnclex");
    if (catch)
        signal(SIGFPE, on_error, 0, 0);
    if (simd) {
        set_mxcsr(MXCSR_DEFAULT & ~(DIVIDE_ZERO << 7));
        __asm__ volatile("movss %0, %%xmm0; divss %1, %%xmm0" : : "m"(scalar), "m"(null));
    } else {
        set_control(FCW_DEFAULT & ~DIVIDE_ZERO);
        value = one / zero;
        __asm__ volatile("fwait");
    }
    return 2;
}

/* Give wrong registers to the kernel at the end of a handler */
static void on_corrupt(int signum)
{
    // 14 values on the frame before the registers, see x86sigframe
    unsigned *area = (unsigned *)__builtin_frame_address(0) + 2 + 14;
    (void)signum;
    for (int i = 0; i < 128; ++i)
        area[i] = ~0u;
    signals++;
}

static int do_corrupt()
{
    signal(SIGUSR1, on_corrupt, 0, 0);
    kill(getpid(), SIGUSR1);
    unsigned value = mxcsr();
    __asm__ volatile("fninit");
    set_mxcsr(MXCSR_DEFAULT);
    return signals == 1 && (value >> 16 == 0 || value >> 16 == 2) && (value & 0xFFBF) == 0xFFBF ? 0 : 1;
}

int main(int argc, char **argv)
{
    int start = do_start();
    const char *mode = argc > 1 ? argv[1] : "";
    if (equals(mode, "start"))
        return start;
    if (equals(mode, "keep"))
        return keep(argv[2][0]);
    if (equals(mode, "threads"))
        return do_threads();
    if (equals(mode, "inherit"))
        return do_inherit();
    if (equals(mode, "signal"))
        return do_signal();
    if (equals(mode, "divide"))
        return do_divide(0, 0);
    if (equals(mode, "divide-exit"))
        return do_divide(0, 1);
    if (equals(mode, "divide-simd"))
        return do_divide(1, 1);
    if (equals(mode, "corrupt"))
        return do_corrupt();
    return 100;
}
