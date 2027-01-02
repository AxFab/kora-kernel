# i386

What is specific to this architecture: the start of the kernel, the page tables, the
interruptions and the other processors. The rest of the kernel only uses
`include/kernel/arch.h`, `include/bits/atomic.h` and the functions `cpu_*` and `mmu_*`.

## Platform

| | |
| --- | --- |
| Processor | 32 bits, with `cpuid`. No PAE, so 4 GB of physical memory at most, and no NX bit: a readable page can always be executed. |
| Processors | 16 at most, found on the ACPI tables (MADT). Without ACPI or APIC there is only one. |
| FPU | x87 and SSE, only for the programs (`fpu.c`). The kernel never uses them. |
| Loader | Multiboot 1: GRUB, or `-kernel` of QEMU. |
| Firmware | BIOS only: we use the text mode at `0xB8000`, and look for the ACPI under 1 MB. |
| Interruptions | Local APIC and I/O APIC, or the old PIC (8259) without them. Devices only interrupt the first processor. |
| Clock | PIT at 100 Hz, and the RTC for the date. |
| Log | Text screen and COM1, 38400 bauds. |

It's tested with QEMU, from 1 to 4 processors. It has never been tested on a real computer.

## Files

| | |
| --- | --- |
| `kernel.ld` | The kernel is linked at 128 KB |
| `boot/start.asm` | Entry point, `start` for the first processor and `ap_start` for the others |
| `boot/main.c` | `cpu_setup()`, `arch_init()`, and the log of the kernel |
| `boot/gdt.c`, `boot/idt.c`, `tss.c` | Tables of the processor |
| `boot/mmu.c` | Page tables |
| `boot/int.asm`, `boot/irq.c` | Interruptions, faults, system calls and signals |
| `boot/cpu.asm` | Task switch, user mode, copy with the memory of a program |
| `mboot.c` | Memory and modules given by the loader |
| `apic.c`, `smp.c` | ACPI tables, start of the processors and messages between them |
| `pic.c`, `rtc.c`, `serial.c`, `pci.c`, `power.c`, `cpuid.c`, `fpu.c` | Devices |

## Start

1. `start`: clear the tables of the processor and the bss, load the GDT and the IDT, turn on the
   paging, then call `kstart()`.
2. `mmu_setup()`: give 3 MB - 4 MB to the heap, then `mboot_memory()` registers the
   physical memory. Each zone of 64 MB takes about 2 KB on the heap, so 100 KB for
   3 GB. The heap can grow once the first zone is registered.
3. ACPI, APIC (which starts the other processors), PIC, clock and TSS.
4. The other processors start at `ap_start` in real mode, so this code must be under
   1 MB, then wait on `kready()` for the end of `kstart()`.

## Virtual memory

| Addresses | |
| --- | --- |
| `0x00000000 - 0x003FFFFF` | First 4 MB, the same as the physical memory. Only for the kernel. |
| `0x00400000 - 0xBFFFFFFF` | Current program |
| `0xC0000000 - 0xFEFFFFFF` | Kernel: heap, stacks, drivers, devices |
| `0xFF800000 - 0xFFBFFFFF` | Page tables of the kernel (`MMU_KRN`) |
| `0xFFC00000 - 0xFFFFFFFF` | Page tables of the current memory space (`MMU_DIR`, `MMU_TBL`) |

- Each program has its own directory. Its entry 0 is the first table of the kernel, its
  last two are the page tables above.
- The directories take their copy of the kernel tables when it's needed: a page fault
  over `0xC0000000` might only have an entry to copy.
- Only the current memory space can be changed, as the tables are seen through it.
- CR0.WP is set: the kernel can't write on read-only pages either.
- Page 0 is never mapped, so a null pointer is a fault for the kernel too. The log gives
  the address and EIP, then the task is stopped, or everything if it holds a lock.

## First 4 MB

They are never given to the page allocator, which starts at 4 MB.

| Addresses | Size | |
| --- | --- | --- |
| `0x000000` | 4 KB | Never mapped |
| `0x001000` | 4 KB | TSS, 128 bytes for each processor |
| `0x002000` | 4 KB | Page directory of the kernel |
| `0x003000` | 4 KB | Page table of the first 4 MB |
| `0x004000` | 4 KB | Stack of the first processor, also used when it has no task |
| `0x005000` | 2 KB | GDT: 7 entries, then a TSS for each processor. `0x57E0 - 0x57FF` is used to start the processors. |
| `0x005800` | 2 KB | IDT |
| `0x006000` | 104 KB | Not used by the kernel, but the loader leaves its data there: at `0x9000` with QEMU, `0x10000` with GRUB |
| `0x020000` | about 290 KB | Kernel: code, data, bss. It must end before `0xA0000`. |
| after the kernel | | Modules, with QEMU |
| `0x0A0000` | 384 KB | Video memory (text at `0xB8000`) and BIOS |
| `0x100000` | 2 MB | Modules, with GRUB |
| `0x300000` | 1 MB | First arena of the heap |

With `-kernel` QEMU puts the modules just after the kernel, without looking at the video
memory: the kernel and its modules must fit under `0xA0000`. A module which ends over 3 MB
is refused, as the heap is there.

## Interruptions

| Vector | |
| --- | --- |
| `0x00 - 0x15` | Faults |
| `0x20 - 0x3F` | Devices, 32 lines |
| `0x40` | System calls: number in EAX, parameters in ECX, EDX, EBX, ESI, EDI. Returns EAX, and errno in EDX. |
| `0x7B`, `0x7C` | Between processors: look for a task, forget the previous page tables |
| `0xFF` | Spurious interruption of the APIC |
