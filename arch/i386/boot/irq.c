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
#include <stddef.h>
#include <stdint.h>
#include <bits/cdefs.h>
#include <kernel/tasks.h>
#include <kernel/irq.h>
#include <kernel/signum.h>
#include <kernel/errno.h>
#include <kernel/syscalls.h>

typedef struct regs regs_t;
struct regs {
    uint16_t gs, unused_g;
    uint16_t fs, unused_f;
    uint16_t es, unused_e;
    uint16_t ds, unused_d;
    uint32_t edi;
    uint32_t esi;
    uint32_t ebp;
    uint32_t tmp;
    uint32_t ebx;
    uint32_t edx;
    uint32_t ecx;
    uint32_t eax;
    uint32_t frame; /* EBP, as pushed by SAVE_REGS */
    uint32_t eip;
    uint16_t cs, unused_c;
    uint32_t eflags;
    /* ESP and SS are only pop on priviledge change  */
    uint32_t esp;
    uint32_t ss;
};

typedef struct x86fault x86fault_t;

#define x86_PFEC_PRST  (1 << 0)
#define x86_PFEC_WR  (1 << 1)
#define x86_PFEC_USR  (1 << 2)
#define x86_PFEC_RSVD  (1 << 3)
#define x86_PFEC_INSTR  (1 << 4)
#define x86_PFEC_PK  (1 << 5)

struct x86fault {
    int raise;
    const char *name;
    const char *mnemonic;
    int code; // See x86_signal_code()
};

// -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=

static void dump_x86_regs(regs_t *regs)
{
    kprintf(-1, "EAX=%08x   EBX=%08x   ECX=%08x   EDX=%08x   EIP=%08x\n"
                "ESI=%08x   EDI=%08x   ESP=%08x   EBP=%08x   - - - - - - - -\n"
                "CS=%04x   DS=%04x   SS=%04x   ES=%04x   FS=%04x   GS=%04x\n",
                regs->eax, regs->ebx, regs->ecx, regs->edx, regs->eip,
                regs->esi, regs->edi, regs->esp, regs->ebp,
                regs->cs, regs->ds, regs->ss, regs->es, regs->fs, regs->gs);
    // Flags: o d l s z A P C
}

x86fault_t x86_exceptions[] = {
    { .name = "Divide by zero", .mnemonic = "#DE", .raise = SIGFPE, .code = FPE_INTDIV }, // 0 - FAULT
    { .name = "Debug", .mnemonic = "#DB", .raise = SIGTRAP, .code = TRAP_TRACE }, // 1 - FAULT / TRAP
    { .name = "Non-maskable Interrupt", .mnemonic = NULL, .raise = SIGFPE }, // 2 - Interrupt
    { .name = "Breakpoint", .mnemonic = "#BP", .raise = SIGTRAP, .code = TRAP_BRKPT }, // 3 - TRAP
    { .name = "Overflow", .mnemonic = "#OF", .raise = SIGTRAP }, // 4 - TRAP
    { .name = "Bound Range Exceeded", .mnemonic = "#BR", .raise = SIGABRT }, // 5 - FAULT
    { .name = "Invalid Opcode", .mnemonic = "#UD", .raise = SIGILL, .code = ILL_ILLOPN }, // 6 - FAULT
    { .name = "Device Not Available", .mnemonic = "#NM", .raise = SIGFPE }, // 7 - FAULT
    { .name = "Double Fault", .mnemonic = "#DF", .raise = SIGKILL }, // 8 - ABORT, ERR_CODE
    { .name = "Coprocessor Segment Overrun", .mnemonic = NULL, .raise = SIGABRT }, // 9 - FAULT
    { .name = "Invalid TSS", .mnemonic = "#TS", .raise = SIGSEGV }, // 10 - FAULT, ERR_CODE
    { .name = "Segment Not Present", .mnemonic = "#NP", .raise = SIGSEGV }, // 11 - FAULT, ERR_CODE
    { .name = "Stack-Segment Fault", .mnemonic = "#SS", .raise = SIGSEGV }, // 12 - FAULT, ERR_CODE
    { .name = "General Protection Fault", .mnemonic = "#GP", .raise = SIGSEGV }, // 13 - FAULT, ERR_CODE
    { .name = "Page Fault", .mnemonic = "#PF", .raise = SIGSEGV }, // 14 - FAULT, ERR_CODE
    { .name = "Reserved", .raise = SIGKILL }, // 15 -
    { .name = "x87 Floating-Point Exception", .mnemonic = "#MF", .raise = SIGFPE }, // 16 - FAULT
    { .name = "Alignment Check", .mnemonic = "#AC", .raise = SIGABRT }, // 17 - FAULT, ERR_CODE
    { .name = "Machine Check", .mnemonic = "#MC", .raise = SIGABRT }, // 18 - ABORT
    { .name = "SIMD Floating-Point Exception", .mnemonic = "#XF", .raise = SIGFPE }, // 19 - FAULT
    { .name = "Virtualization Exception", .mnemonic = "#VE", .raise = SIGABRT }, // 20 - FAULT

    { .name = "Security Exception", .mnemonic = "#SX", .raise = SIGFPE }, // 30 - FAULT, ERR_CODE
    { .name = "Reserved", .raise = SIGKILL }, // 31 -
    { .name = "Unknown", .raise = SIGKILL }, // 32 -

    /* When the exception is a fault, the saved instruction pointer points to
     * the instruction which caused the exception. When the exception is a trap,
     * the saved instruction pointer points to the instruction after the
     * instruction which caused the exception. */
};

#define x86_FAULT_MF 16
#define x86_FAULT_XF 19

/* Why there was a fault, for `struct siginfo` */
static int x86_signal_code(int no, const x86fault_t *fault)
{
    if (no == x86_FAULT_MF || no == x86_FAULT_XF)
        return fpu_error(no == x86_FAULT_XF);
    return fault->code != 0 ? fault->code : SI_KERNEL;
}

/* Did the fault come from the code of an application? */
static bool is_usermode(uint32_t cs)
{
    return (cs & 3) == 3;
}

// -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=

/* The processor saves those when it leaves an application */
struct x86iret {
    uint32_t eip;
    uint32_t cs;
    uint32_t eflags;
    uint32_t esp;
    uint32_t ss;
};

/* What we write on the stack of an application to run a handler. At the end it
 * returns to the restorer, which calls SYS_SIGRETURN to put all this back. */
struct x86sigregs {
    uint32_t restorer; // Return address of the handler
    uint32_t signum; // Its parameters, the last two are zero without SA_SIGINFO
    uint32_t info;
    uint32_t context;
    uint32_t mask;
    uint32_t edi, esi, ebp, ebx, edx, ecx, eax;
    uint32_t eip, eflags, esp;
};

struct x86sigframe {
    struct x86sigregs regs;
    uint8_t fpu[FPU_AREA_SIZE];
    struct siginfo info;
};

/* The flags an application can change: CF PF AF ZF SF TF DF OF AC ID */
#define x86_EFLAGS_USER 0x00240DD5
#define x86_EFLAGS_DF 0x00000400
#define x86_EFLAGS_TF 0x00000100

/* We are going back to an application, but there might be some signals to handle
 * before. `iret` is what will be used to go back. For a system call interrupted by
 * a signal, `restart` has the registers EAX and EDX before the call. */
static void signal_handle(regs_t *regs, uint32_t *back, const uint32_t *restart)
{
    struct x86iret *iret = (struct x86iret *)back;
    if (!is_usermode(iret->cs))
        return;

    // The interruptions were off, but the stack of the application is not always
    // loaded, and the process might have to end.
    irq_reset(true);
    for (;;) {
        sigact_t action;
        sigcause_t cause;
        uint32_t mask;
        unsigned signum = signal_next(&action, &cause, &mask);
        if (restart != NULL && (signum == 0 || action.flags & SA_RESTART)) {
            regs->eax = restart[0];
            regs->edx = restart[1];
            iret->eip -= 2; // Size of `int 0x40`
        }
        restart = NULL;
        if (signum == 0)
            return;

        // As for any function call, the stack is aligned before the return address
        size_t top = (iret->esp - sizeof(struct x86sigframe)) & ~15;
        struct x86sigframe *frame = (struct x86sigframe *)(top - sizeof(uint32_t));
        struct siginfo info = {
            .signo = signum,
            .code = cause.code,
            .pid = cause.pid,
            .status = signum == SIGCHLD ? cause.value : 0,
            .addr = signum != SIGCHLD ? (void *)cause.value : NULL,
        };
        struct x86sigregs copy = {
            .restorer = (uint32_t)action.restorer,
            .signum = signum,
            .info = action.flags & SA_SIGINFO ? (uint32_t)&frame->info : 0,
            .mask = mask,
            .edi = regs->edi,
            .esi = regs->esi,
            .ebp = regs->frame,
            .ebx = regs->ebx,
            .edx = regs->edx,
            .ecx = regs->ecx,
            .eax = regs->eax,
            .eip = iret->eip,
            .eflags = iret->eflags,
            .esp = iret->esp,
        };
        if (copy_to_user(&frame->regs, &copy, sizeof(copy)) != 0 || fpu_push(frame->fpu) != 0
            || copy_to_user(&frame->info, &info, sizeof(info)) != 0) {
            // The stack is full, or lost
            signal_return(~0u);
            signal_fault(SIGSEGV, SI_KERNEL, 0);
        }
        iret->eip = (uint32_t)action.handler;
        iret->esp = (uint32_t)frame;
        iret->eflags &= ~(x86_EFLAGS_DF | x86_EFLAGS_TF);
    }
}

/* End of a handler, everything comes back as it was before */
static void signal_restore(regs_t *regs)
{
    // The return address has already been used
    struct x86sigframe *frame = (struct x86sigframe *)(regs->esp - sizeof(uint32_t));
    struct x86sigregs copy;
    irq_reset(true);
    if (copy_from_user(&copy, &frame->regs, sizeof(copy)) != 0 || fpu_pull(frame->fpu) != 0) {
        signal_return(~0u);
        signal_fault(SIGSEGV, SI_KERNEL, 0);
    }
    regs->edi = copy.edi;
    regs->esi = copy.esi;
    regs->frame = copy.ebp;
    regs->ebx = copy.ebx;
    regs->edx = copy.edx;
    regs->ecx = copy.ecx;
    regs->eax = copy.eax;
    regs->eip = copy.eip;
    regs->eflags = (regs->eflags & ~x86_EFLAGS_USER) | (copy.eflags & x86_EFLAGS_USER);
    regs->esp = copy.esp;
    signal_return(copy.mask);
}

void x86_fault(int no, regs_t *regs)
{
    x86fault_t *fault = &x86_exceptions[MIN(0x17, (unsigned)no)];
    dump_x86_regs(regs);
    irq_fault(fault->name, fault->raise, is_usermode(regs->cs), x86_signal_code(no, fault), regs->eip);
    signal_handle(regs, &regs->eip, NULL);
}

/* Some faults push an error code, just before the instruction pointer */
static void dump_x86_error_regs(regs_t *regs)
{
    uint32_t *stack = &regs->eip;
    regs_t copy = *regs;
    copy.eip = stack[1];
    copy.cs = stack[2];
    copy.eflags = stack[3];
    copy.esp = stack[4];
    copy.ss = stack[5];
    dump_x86_regs(&copy);
}

void x86_error(int no, int code, regs_t *regs)
{
    x86fault_t *fault = &x86_exceptions[MIN(0x17, (unsigned)no)];
    kprintf(-1, "\033[31m#GP: %d\033[0m\n", code);
    dump_x86_error_regs(regs);
    // The processor doesn't tell which address is wrong
    irq_fault(fault->name, fault->raise, is_usermode((&regs->eip)[2]), x86_signal_code(no, fault), 0);
    signal_handle(regs, &regs->eip + 1, NULL);
}

/* The code of cpu_copy_user() */
extern char cpu_copy_user_start[], cpu_copy_user_end[], cpu_copy_user_fault[];

void x86_pgflt(size_t vaddr, int code, regs_t *regs)
{
    // Nothing can be done yet, and looking for the memory space would be another fault
    if (__mmu.kspace == NULL) {
        kprintf(KL_ERR, "Page fault at %p before the memory is ready, EIP=%p\n", vaddr, (&regs->eip)[1]);
        for (;;);
    }
    vmsp_t *vmsp = memory_space_at(vaddr);
    int err = errno; // The task might be in the middle of a system call
    bool missing = (code & x86_PFEC_PRST) == 0;
    bool write = code & x86_PFEC_WR;

    // The memory of the kernel can't be used by applications
    bool forbidden = (code & x86_PFEC_USR) && vmsp == __mmu.kspace;

    // Check we don't have just a table copy to do
    if (!forbidden && missing && vaddr >= __mmu.kspace->lower_bound && vaddr < __mmu.kspace->upper_bound) {
        size_t page = mmu_read(vaddr);
        if (page != 0)
            return;
    }

    // A copy with the memory of an application can fail, see copy_from_user()
    uint32_t *eip = &regs->eip + 1; // After the error code
    bool copying = (code & x86_PFEC_USR) == 0 && vmsp != __mmu.kspace
                   && *eip >= (size_t)cpu_copy_user_start && *eip < (size_t)cpu_copy_user_end;
    if (copying && !can_sleep()) {
        *eip = (size_t)cpu_copy_user_fault;
        errno = EFAULT;
        return;
    }

    // The page 0 is never mapped. Tell it first, as the task might hold a lock
    if (vaddr < PAGE_SIZE && (code & x86_PFEC_USR) == 0 && !copying)
        kprintf(KL_ERR, "Null pointer used by the kernel: address %p, EIP=%p\n", vaddr, *eip);

    // Only the memory of the kernel can be missing while we hold a lock
    assert(vmsp == __mmu.kspace || can_sleep());
    int ret = forbidden ? -1 : vmsp_resolve(vmsp, vaddr, missing, write);
    if (ret != 0 && copying) {
        if (errno != ENOMEM)
            errno = EFAULT;
        *eip = (size_t)cpu_copy_user_fault;
    } else if (ret != 0 && errno == ENOMEM && (code & x86_PFEC_USR)) {
        // It's not the fault of this program, but it can't continue
        irq_fault("Out of memory", SIGKILL, true, SI_KERNEL, 0);
        signal_handle(regs, &regs->eip + 1, NULL);
    } else if (ret != 0) {
        x86fault_t *fault = &x86_exceptions[14];
        stackdump(15);
        size_t sp = (size_t)&vaddr - 2 * sizeof(size_t);
        kdump((void *)sp, (int)(PAGE_SIZE - sp % PAGE_SIZE));
        if ((code & x86_PFEC_USR) == 0)
            vmsp_display(__mmu.kspace);
        if (memory_uspace())
            vmsp_display(memory_uspace());
        dump_x86_error_regs(regs);
        int reason = !forbidden && vmsp != NULL && vmsp_mapped(vmsp, vaddr) ? SEGV_ACCERR : SEGV_MAPERR;
        irq_fault(fault->name, fault->raise, code & x86_PFEC_USR, reason, vaddr);
        signal_handle(regs, &regs->eip + 1, NULL);
    } else
        errno = err;
}


#define PIC1_CMD 0x20
#define PIC1_DATA 0x21
#define PIC2_CMD 0xA0
#define PIC2_DATA 0xA1

#define PIC_EOI 0x20

/* Local APIC EOI register (write-only, write 0 to acknowledge) */
#define APIC_EOI (0xB0 / 4)

void pic_ack(int);

/* Defined in apic.c — non-NULL when the local APIC is active */
extern volatile uint32_t *apic_ptr;

void smp_wakeup(void);
bool smp_message(int no);

void x86_irq(int no, regs_t *regs)
{
    smp_wakeup();
    /* When the I/O APIC + local APIC are in use EOI must go to the local APIC,
     * not to the legacy 8259 PIC (which has been masked off). */
    if (apic_ptr)
        apic_ptr[APIC_EOI] = 0;
    else
        pic_ack(no);
    irq_enter(no);
    // kprintf(-1, "cpu%d - x86-IRQ %d\n", cpu_no(), no);
    signal_handle(regs, &regs->eip, NULL);
}

void x86_ipi(int no, regs_t *regs)
{
    smp_wakeup();
    if (!smp_message(no))
        return;
    irq_sched();
    // This task might have received a signal from another processor
    signal_handle(regs, &regs->eip, NULL);
}

void x86_syscall(regs_t *regs)
{
    if (regs->eax == SYS_SIGRETURN) {
        signal_restore(regs);
        signal_handle(regs, &regs->eip, NULL);
        return;
    }

    const uint32_t before[] = { regs->eax, regs->edx };
    int ret = irq_syscall(regs->eax, regs->ecx, regs->edx,
                          regs->ebx, regs->esi, regs->edi);
    regs->eax = ret;
    regs->edx = errno;

    // Those can be done again without any side effect
    bool restart = ret == -1 && errno == EINTR && (before[0] == SYS_READ || before[0] == SYS_WRITE
                                                   || before[0] == SYS_WAIT || before[0] == SYS_FCNTL);
    signal_handle(regs, &regs->eip, restart ? before : NULL);
}
