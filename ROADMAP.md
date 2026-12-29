# KoraOS Kernel — ROADMAP

This document catalogues the known issues, incomplete features, and
architectural gaps in the kernel, grouped by subsystem.  Items are
ordered roughly by priority / blocking dependency.

The goal stated in `README.md` is: **run basic userspace programs
(logon, desktop, krish, folder, lua) with at least one full-featured
writable filesystem**.

---

## Critical / Blocking

These items must be resolved before the kernel can run any real userspace
program reliably.

### TASKS-1 — Stop and continue a process

The signals are delivered (`src/tasks/signals.c`), but a process can't be stopped:
`SIGSTOP` is refused, `SIGTSTP`, `SIGTTIN`, `SIGTTOU` and `SIGCONT` do nothing by
default. The shell needs them for `^Z`, `fg` and `bg`, with a `wait` which reports
the stopped children. `SA_SIGINFO` and `alarm` are missing too.

---

### MEM-2 — Page bitmap zones are allocated with `kalloc` before the heap exists

`page_range()` in `src/mem/pages.c` calls `kalloc()` to allocate
`mzone_t` structures.  At the time `mmu_setup()` runs, the heap is not
yet initialised on a fresh i386 boot — the initial heap area is
identity-mapped manually and `kalloc` relies on `kmap()` which requires
the MMU to be configured.  This chicken-and-egg issue needs an explicit
static zone for early allocations.

File: `src/mem/pages.c`, `arch/i386/boot/mmu.c`.

---

### VFS-2 — Device release is incomplete

`vfs_rmdev()` in `src/vfs/device.c` has `// TODO -- Remove all devices`.
Teardown of a device with active inodes will corrupt internal state.

File: `src/vfs/device.c`.

---

## Network

### NET-1 — TCP has no state machine

`drivers/net/ip4/tcp.c` contains header parsing and port allocation but
no connection state machine (SYN/SYN-ACK/ACK, data transfer, FIN/RST).
TCP sockets cannot be used.

File: `drivers/net/ip4/tcp.c`.

---

### NET-2 — No socket for the programs

The kernel has working UDP sockets and a DNS resolver (`dns_resolve()`), but no
system call gives them to the programs: `socket()` and the others always fail
in `kora-libc`. A socket should be a file descriptor (`FL_SOCK`), so `read`, `write`,
`close` and `poll` work on it.

Files: `src/net/sock.c`, `src/vfs/sock.c`, `kora-libc/src/net/socket.c`.

---

### NET-3 — NTP is not implemented

Time synchronisation over the network is mentioned in docs but no code
exists.

---

### NET-4 — IPv4 fragments

Received fragments are dropped, and a datagram bigger than the MTU is refused.

File: `drivers/net/ip4/ip4.c`.

---

### NET-5 — ARP lacks protection

`drivers/net/ip4/arp.c` has open TODOs:
- No ARP poisoning protection: a request or an unsolicited reply can still
  change an address already on the cache
- No subnet membership check before responding

File: `drivers/net/ip4/arp.c`.

---

## Memory

### MEM-3 — VMA merging is not implemented

After `vmsp_unmap()` or `vmsp_protect()`, adjacent VMAs with compatible
flags are never merged.  Over time, heavily forking or remapping programs
will fragment the VMA tree with many small nodes.

File: `src/mem/vmsp.c` (TODOs at lines ~455, ~494).

---

### MEM-4 — Copy-on-write for `VMA_SHDANON` is commented out

The shared anonymous VMA type (`VMA_SHDANON`) was planned for IPC shared
memory but its implementation is commented out.  `VM_SHARED` flag is
not usable.

File: `src/mem/vma.c`.

---

### MEM-5 — Heap `free_list` is a single list

The arena allocator uses a single linked free-list per arena, which has
`O(n)` search.  Multiple free-lists by size class (`// TODO multi free
list` in `src/stdc/arena.c`) would improve allocation speed.

File: `src/stdc/arena.c`.

---

### MEM-6 — Page sharing / COW tracking uses a hash map without eviction

`page_sharing_t` uses a `hmap_t` to track shared pages for COW.
There is no eviction or cleanup path when pages are freed after a fork
and the mapping is split.

File: `src/mem/vmsp.c`, `src/mem/vma_anon.c`.

---

## VFS / Filesystem

### VFS-7 — ext2 rollback on error is missing

`drivers/fs/ext2/ext2.c` has multiple `// TODO -- Rollback` comments
around `link`, `unlink`, and `create` operations.  A crash or error
mid-operation can leave the filesystem in an inconsistent state.

File: `drivers/fs/ext2/ext2.c`.

---

### VFS-11 — No system call to change a directory

There is no `mkdir`, `rmdir`, `unlink`, `link`, `symlink`, `rename`, `chmod`,
`truncate` or `umount` for the programs, though the VFS has most of them.

Files: `src/core/scall_fs.c`, `src/core/syscalls.c`.

---

### VFS-9 — Partition scheme integration is hard-coded

From `docs/VirtualFileSystem.md`: *"MBR and GPT are supported but only
hard-plugged into the VFS after block device creation."*  `src/vfs/parts.c`
is called directly rather than going through a pluggable partition layer.
This prevents stacking (software RAID, encryption modules).

File: `src/vfs/parts.c`, `src/vfs/device.c`.

---

## Scheduler / Tasks

### TASKS-3 — Elapsed time accounting is not implemented

`src/tasks/scheduler.c`:
```c
// TODO -- Register elapsed time !
```
The per-task CPU time counters (`elapsed_counters[CKS_*]`) are declared
but never updated during a context switch.

File: `src/tasks/scheduler.c`.

---

### TASKS-4 — SMP on a real computer

The tasks run on all the processors, `scripts/test-user.sh -c 4` checks it under
QEMU. Left: a test on a real computer or VirtualBox, a queue by processor with
some affinity, and the interruptions of devices on other processors than the
first one.

Files: `arch/i386/smp.c`, `src/tasks/scheduler.c`.

---

### TASKS-5 — `task_spawn` entry-point remapping is incomplete

In `src/tasks/threads.c::task_usermode()`:
```c
if (info->start) {
    // TODO -- Find info->func (need remap?)
}
```
The userspace program's entry point is read directly from the ELF
struct rather than through the task's own address space mapping.

File: `src/tasks/threads.c`.

---

## Security / Multi-user

### SEC-1 — No permission checks anywhere

`user_t` is passed through VFS operations but every call in the kernel
passes `NULL` for `user`.  `vfs_access()` exists but is never called
from system calls.  The kernel effectively runs as root with no
sandboxing.

Files: `src/core/scall_*.c`, `src/vfs/fnode.c`.

---

### SEC-2 — Memory of an application changed during a system call

`vmsp_check()` runs at the start of a system call, then the kernel uses the
pointer directly. Another thread of the process can unmap this memory in the
meantime: the kernel faults, the task is stopped where it was, and its resources
are lost with the locks it had. Every access should go through a pair of
functions (as `copy_from_user`) which give `EFAULT` when the page is missing.

Files: `src/core/scall_*.c`, `src/tasks/clock.c`, `src/vfs/pipe.c`, `arch/i386/boot/irq.c`.

---

## Architecture / Portability

### ARCH-1 — x86_64 and arm64 ports are stubs

`arch/x86_64/` contains only two header files.  `arch/aarch64/` contains
only `make.mk`.  Neither can be built.

---

### ARCH-2 — `config.yml` is not consumed by the build system

`config.yml` lists driver enable/disable flags, but the Makefile does not
read it.  Driver selection is done by editing the `DRV` list in the
Makefile directly.

File: `Makefile`, `config.yml`.

---

### ARCH-3 — `modules.c` is nearly entirely dead code

`src/core/modules.c` is almost entirely commented out.  It holds
reference comments for the ADL contract but adds noise to the build.
Should either be cleaned up into a proper reference document or removed.

File: `src/core/modules.c`.

---

## Documentation

### DOC-1 — `docs/MemoryManagment.md` references old API

The document uses `mspace_t` (old name) instead of `vmsp_t` (current),
and `memory_map()` instead of `vmsp_map()`.  Several code snippets are
out of date.

File: `docs/MemoryManagment.md`.

---

### DOC-2 — `docs/Structures.md` is a title-only skeleton

Every entry is just a heading with no content.

File: `docs/Structures.md`.

---

### DOC-3 — `CONTRIBUTING.md` and `DESIGN.md` are essentially empty

`CONTRIBUTING.md` has section headings and no content.  `DESIGN.md` is
a rough bullet list.

Files: `CONTRIBUTING.md`, `DESIGN.md`.

---

### DOC-4 — `docs/Home.md` is a placeholder

Single line of text.

File: `docs/Home.md`.

---

## Minor / Polish

| ID | File | Note |
|---|---|---|
| MIN-1 | `src/stdc/hmap.c:60` | Hash function works only on little-endian; comment says so |
| MIN-2 | `src/stdc/time.c:242` | `FIXME use local` — timezone handling is wrong |
| MIN-3 | `src/stdc/format_vfprintf.c:233` | `FIXME change arg position` — positional format args broken |
| MIN-4 | `src/vfs/pipe.c:299` | Pipe size is hardcoded to `PAGE_SIZE`; auto-extend to 64 KB is noted but not done |
| MIN-5 | `drivers/pc/ata/ata.c:289` | `// TODO -- use parameter to know which bus` — ATA bus selection is hard-coded |
| MIN-7 | `drivers/pc/ps2/ps2.c:61` | `// TODO - Remove this hack!` — PS/2 initialisation contains a workaround |
| MIN-8 | `src/vfs/block.c:326` | Entire page is marked dirty even for sub-page writes |
| MIN-9 | `src/core/launch.c:122` | Module `setup()` runs in the loader context; isolation noted as TODO |

---

## Milestone targets

### v0.1 — "Can run krish"

- [x] Signal delivery
- [ ] Stop and continue a process (TASKS-1)
- [x] Zombie reaping
- [x] `waitpid`
- [x] Fix `valloc` bug
- [x] `sys_opendir` wired
- [x] ext2 large file
- [x] VFAT long names, directory extension and format

### v0.2 — "Stable userspace"

- [ ] TCP state machine (NET-1)
- [ ] Full permission checks (SEC-1)
- [ ] VMA merging (MEM-3)
- [x] Fnode scavenging
- [ ] Elapsed time accounting (TASKS-3)

### v0.3 — "Multi-user + networking"

- [ ] Sockets for the programs (NET-2)
- [ ] NTP (NET-3)
- [ ] ACL enforcement (SEC-1 full)
- [ ] SMP on a real computer (TASKS-4)
- [ ] x86_64 port (ARCH-1)
