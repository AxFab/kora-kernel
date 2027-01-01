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
#include <kernel/signum.h>
#include <string.h>

/* The registers of the FPU (x87, MMX and SSE) belong to the applications: the
 * kernel never uses them, neither do the drivers. They are saved and loaded at
 * each task switch. */

#define CR0_MP (1 << 1)
#define CR0_EM (1 << 2)
#define CR0_TS (1 << 3)
#define CR0_NE (1 << 5)
#define CR4_OSFXSR (1 << 9)
#define CR4_OSXMMEXCPT (1 << 10)

#define CPUID_FPU (1 << 0)
#define CPUID_FXSR (1 << 24)
#define CPUID_SSE (1 << 25)

/* Fields of a FXSAVE area, as numbers of 16 or 32 bits */
#define FX_FCW 0
#define FX_FSW 1
#define FX_MXCSR 6
#define FX_MXCSR_MASK 7

/* All the exceptions are masked, extended precision, round to nearest */
#define FCW_DEFAULT 0x037F
#define MXCSR_DEFAULT 0x1F80
#define MXCSR_BASIC 0xFFBF /* Bits which always exist */
#define FPU_FLAGS 0x3F /* Exceptions seen, they aren't cleared by themselves */

void x86_cpuid(int, int, int *);

static bool has_fpu = false;
static bool has_fxsr = false;
static uint32_t mxcsr_mask = 0;

/* FXSAVE needs an aligned address, kalloc() doesn't give one */
static uint8_t *fpu_area(fpu_state_t *state)
{
    return (uint8_t *)ALIGN_UP((size_t)state->raw, 16);
}

/* Must be called by each processor */
void fpu_setup(void)
{
    int regs[4];
    x86_cpuid(1, 0, regs);
    uint32_t features = regs[2];
    if ((features & CPUID_FPU) == 0) {
        kprintf(KL_ERR, "CPU(%d): No FPU\n", cpu_no());
        return;
    }

    size_t cr;
    asm volatile("mov %%cr0, %0" : "=r"(cr));
    cr = (cr & ~(CR0_EM | CR0_TS)) | CR0_MP | CR0_NE;
    asm volatile("mov %0, %%cr0" : : "r"(cr));
    asm volatile("fninit");
    has_fpu = true;
    if ((features & CPUID_FXSR) == 0)
        return;

    asm volatile("mov %%cr4, %0" : "=r"(cr));
    cr |= CR4_OSFXSR;
    if (features & CPUID_SSE)
        cr |= CR4_OSXMMEXCPT;
    asm volatile("mov %0, %%cr4" : : "r"(cr));
    if (features & CPUID_SSE) {
        fpu_state_t state;
        memset(&state, 0, sizeof(state));
        asm volatile("fxsave (%0)" : : "r"(fpu_area(&state)) : "memory");
        mxcsr_mask = ((uint32_t *)fpu_area(&state))[FX_MXCSR_MASK];
        if (mxcsr_mask == 0)
            mxcsr_mask = MXCSR_BASIC;
    }
    has_fxsr = true;
}

/* Prepare the registers of a new task. The threads keep the rounding mode and the
 * flags of the current one, as required by C11 (7.6). */
void fpu_init(fpu_state_t *state, bool inherit)
{
    memset(state, 0, sizeof(*state));
    if (!has_fpu)
        return;

    uint16_t fcw = FCW_DEFAULT;
    uint16_t fsw = 0;
    uint32_t mxcsr = MXCSR_DEFAULT;
    if (inherit) {
        asm volatile("fnstcw %0; fnstsw %1" : "=m"(fcw), "=m"(fsw));
        // An exception which isn't masked would stop the new thread at once
        fsw &= FPU_FLAGS & fcw;
        if (mxcsr_mask != 0)
            asm volatile("stmxcsr %0" : "=m"(mxcsr));
    }
    if (has_fxsr) {
        // All the registers of the x87 are empty, FTW is zero
        uint8_t *area = fpu_area(state);
        ((uint16_t *)area)[FX_FCW] = fcw;
        ((uint16_t *)area)[FX_FSW] = fsw;
        ((uint32_t *)area)[FX_MXCSR] = mxcsr;
    } else {
        uint32_t *area = (uint32_t *)fpu_area(state);
        area[0] = fcw;
        area[1] = fsw;
        area[2] = 0xFFFF; // Empty
    }
}

/* Save the registers, they must be loaded again before to be used */
void fpu_save(fpu_state_t *state)
{
    if (has_fxsr)
        asm volatile("fxsave (%0)" : : "r"(fpu_area(state)) : "memory");
    else if (has_fpu)
        asm volatile("fnsave (%0); fwait" : : "r"(fpu_area(state)) : "memory");
}

void fpu_load(const fpu_state_t *state)
{
    const uint8_t *area = fpu_area((fpu_state_t *)state);
    if (has_fxsr)
        asm volatile("fxrstor (%0)" : : "r"(area) : "memory");
    else if (has_fpu)
        asm volatile("fnclex; frstor (%0)" : : "r"(area) : "memory");
}

/* Copy the registers of the current task to the stack of its application, to run a
 * signal handler which starts with clean ones. Returns -1 if it's not possible. */
int fpu_push(void *ptr)
{
    fpu_state_t state;
    memset(&state, 0, sizeof(state));
    fpu_save(&state);
    // The copy might wait for a page, so for another task
    fpu_load(&state);
    if (copy_to_user(ptr, fpu_area(&state), FPU_AREA_SIZE) != 0)
        return -1;
    fpu_init(&state, false);
    fpu_load(&state);
    return 0;
}

/* Which exception stopped the application? Returns the code for `struct siginfo`. */
int fpu_error(bool sse)
{
    uint32_t flags = 0;
    if (sse && mxcsr_mask != 0) {
        uint32_t mxcsr = 0;
        asm volatile("stmxcsr %0" : "=m"(mxcsr));
        flags = mxcsr & ~(mxcsr >> 7) & FPU_FLAGS;
    } else if (!sse && has_fpu) {
        uint16_t fcw = 0, fsw = 0;
        asm volatile("fnstcw %0; fnstsw %1" : "=m"(fcw), "=m"(fsw));
        flags = fsw & ~fcw & FPU_FLAGS;
    }
    // Invalid, denormal, divided by zero, overflow, underflow, precision
    static const int codes[] = { FPE_FLTINV, FPE_FLTUND, FPE_FLTDIV, FPE_FLTOVF, FPE_FLTUND, FPE_FLTRES };
    for (int i = 0; i < 6; ++i) {
        if (flags & (1 << i))
            return codes[i];
    }
    return SI_KERNEL;
}

/* Take back those registers. The application might have changed them. */
int fpu_pull(const void *ptr)
{
    fpu_state_t state;
    uint32_t *area = (uint32_t *)fpu_area(&state);
    if (copy_from_user(area, ptr, FPU_AREA_SIZE) != 0)
        return -1;
    if (has_fxsr)
        area[FX_MXCSR] &= mxcsr_mask;
    fpu_load(&state);
    return 0;
}
