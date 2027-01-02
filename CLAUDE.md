# CLAUDE.md — KoraOS Kernel

This file gives a working AI assistant (or a new contributor) a complete
picture of the `kora-kernel` repository: what it is, how it is organised,
how to build and test it, and the current state of each subsystem.

---

## Project overview

**KoraOS** is a hobbyist monolithic kernel written from scratch in C and
x86 assembly, designed and developed by Fabien Bavent.  The primary target
is the **i386** (IA-32) architecture.  Port stubs exist for x86_64 and
aarch64 (arm64) but are not functional.

The kernel aims to be light, fast, and modular, with a clean separation
between portable core code and architecture-dependent layers.  It is
**not** POSIX-compliant but borrows ideas from both UNIX and Windows.

License: **GNU Affero GPL v3**.

Current version tag: `v0.0` (pre-release, hobby project).

---

## Repository layout

```
kora-kernel/
├── arch/
│   ├── i386/          # Fully implemented target architecture
│   │   ├── boot/      # Start-up: start.asm, GDT, IDT, IRQ, MMU, main.c
│   │   ├── include/kernel/arch.h   # Arch ABI (cpu_state_t, port I/O inlines)
│   │   ├── kernel.ld  # Linker script
│   │   ├── make.mk    # Arch-specific build rules
│   │   ├── apic.c  cpuid.c  mboot.c  pci.c  pic.c  rtc.c  serial.c  tss.c
│   │   └── ...
│   ├── x86_64/        # STUB — headers only, no implementation
│   └── aarch64/       # STUB — make.mk + include/bits/atomic.h (macOS/arm64 host builds)
├── drivers/
│   ├── fs/
│   │   ├── ext2/      # ext2 read/write (checked with e2fsck)
│   │   ├── isofs/     # ISO 9660 read-only
│   │   └── vfat/      # FAT12/16/32, long names, format
│   ├── misc/vbox/     # VirtualBox guest additions
│   ├── net/ip4/       # IPv4 stack: ARP, DHCP, ICMP, UDP, TCP, DNS
│   └── pc/
│       ├── ata/       # PATA/PATAPI block driver
│       ├── e1000/     # Intel e1000 NIC driver
│       ├── ps2/       # PS/2 keyboard + mouse
│       ├── vga/       # VGA text/framebuffer
│       ├── ac97/      # AC97 audio (not built by default)
│       └── sb16/      # SoundBlaster 16 (not built by default)
├── include/
│   ├── kernel/        # Public kernel API headers
│   │   ├── arch.h     # Re-exported from arch/$(target)/include/
│   │   ├── core.h     # sys_info_t, cpu_info_t, kstart/kready
│   │   ├── dlib.h     # Dynamic library / ELF loader types
│   │   ├── irq.h      # IRQ registration, syscall dispatch
│   │   ├── memory.h   # vmsp_t, vma_t, page_*, mmu_* API
│   │   ├── mods.h     # kmodule_t, EXPORT_MODULE, EXPORT_SYMBOL
│   │   ├── net.h      # Network stack types and API
│   │   ├── stdc.h     # kalloc/kfree, kmap/kunmap, kprintf
│   │   ├── syscalls.h # sys_* prototypes, syscall numbers
│   │   ├── tasks.h    # task_t, scheduler_t, masterclock_t
│   │   └── vfs.h      # inode_t, fnode_t, device_t, vfs_* API
│   ├── kora/          # Internal utility headers (mcrs, llist, bbtree, hmap, …)
│   ├── bits/          # Low-level / compiler-specific (cdefs, atomic, io)
│   └── cc/            # Freestanding standard header wrappers
├── make/              # Build system fragments
│   ├── global.mk      # Directory vars, toolchain detection, helper macros
│   ├── build.mk       # Generic compile/link rules (comp_source, link_bin)
│   ├── drivers.mk     # Driver .ko build rules
│   ├── targets.mk     # Install targets
│   └── host.sh        # Host triple detection script
├── scripts/           # Utility scripts (toolchain, coverage, CI helpers)
├── src/
│   ├── core/          # Kernel entry, IRQ, syscall dispatch, module loader
│   ├── mem/           # Virtual memory, page allocator, ELF/dlib loader
│   ├── net/           # Network stack core (eth, lo, skb, sock)
│   ├── stdc/          # Kernel-internal C stdlib (heap, format, locks, …)
│   ├── tasks/         # Scheduler, threads, clock, streams
│   └── vfs/           # Virtual file system (inodes, fnodes, block cache, …)
├── tests/
│   ├── stub/          # Stubs/mocks replacing arch and mm for host testing
│   ├── vfs/           # VFS CLI test harness sources
│   ├── net/           # Network CLI test harness sources
│   ├── netkrn/        # Module used by scripts/test-net.sh, on the kernel
│   ├── mem/           # Memory CLI test harness sources
│   ├── tasks/         # Task CLI test harness sources
│   ├── *.sh           # Shell test scripts run by the CLI programs
│   ├── cli.c/h        # CLI test framework
│   ├── threads.c      # pthreads shim for hosted tests (excluded when ADD_C11=y)
│   └── c11/threads.h  # C11 <kernel/threads.h> polyfill for platforms without it (e.g. macOS)
├── docs/              # Sparse documentation (see state below)
├── Makefile           # Root build entry
├── configure          # Out-of-tree build helper
└── config.yml         # Driver selection config (not yet consumed by make)
```

---

## Build system

The build system is **GNU Make** with a modular include structure under
`make/`.  All build artefacts go into `obj/`, `bin/`, and `lib/`
directories inside the build tree (defaults to the source tree).

### Key variables

| Variable | Default | Purpose |
|---|---|---|
| `target` | host triple | Build target (`i386-pc-kora`, `x86_64-pc-linux`, …) |
| `CROSS` | (empty) | Cross-compiler prefix (e.g. `i386-elf-`) |
| `CC` | `$(CROSS)gcc` | C compiler |
| `prefix` | `/usr/local` | Install prefix |
| `VERBOSE=y` | — | Print full compiler commands |
| `QUIET=y` | — | Suppress step banners |
| `NOCOV=y` | — | Disable `--coverage` flags on host tests |
| `NODEPS=y` | — | Skip `.d` dependency files |

### Main targets

```bash
make                   # Build the kernel (freestanding, requires cross-compiler)
make check             # Build and run all hosted unit tests (scripts/check.sh)
make check TESTS="fs_ext2 net_ip0"  # Only some scenarios
scripts/test-libc.sh   # Check signals, files and sockets of kora-libc, the same way
scripts/test-libm.sh   # Check openlibm and the FPU on the kernel, the same way
scripts/test-user.sh   # Run programs on the kernel, under QEMU (needs Docker), `-c 4` for 4 processors
scripts/run-app.sh calc  # Run a graphical program of kora-utils alone, under QEMU (needs Docker and xorriso)
scripts/test-disk.sh   # Check ata, ext2 and vfat on the kernel, under QEMU (needs Docker and e2fsprogs)
scripts/test-net.sh    # Check the network and e1000 on the kernel, under QEMU (needs Docker)
make coverage          # Run tests and generate lcov coverage report

make cli-vfs           # Build the VFS test harness
make cli-mem           # Build the memory test harness
make cli-net           # Build the network test harness
make cli-tsk           # Build the task/scheduler test harness

make install           # Install kernel image + initrd to $(prefix)/boot
make install-headers   # Copy kernel headers to $(prefix)/include
make clean             # Remove obj/, bin/, lib/
```

### Cross-compiling for i386

```bash
# Using a pre-built cross-compiler (see scripts/toolchain.sh):
make target=i386-pc-kora CROSS=i386-kora-

# Or using configure for out-of-tree builds:
/path/to/sources/configure --target=i386
make
```

### Running tests (no toolchain needed)

```bash
make clean && make cli-vfs
cd tests
../bin/cli-vfs fs_ext2.sh
../bin/cli-vfs fs_main.sh
../bin/cli-vfs -i          # interactive shell

make clean && make cli-net
../bin/cli-net net_ping0.sh
../bin/cli-net net_ip0.sh

make clean && make cli-mem
../bin/cli-mem mm_start.sh
```

On **macOS (arm64)** the system does not provide `<kernel/threads.h>`.  Use the
`ADD_C11=y` flag, which activates a header-only polyfill (`tests/c11/threads.h`)
that maps the full C11 threads API to pthreads, and excludes the now-redundant
`tests/threads.c` from the build:

```bash
ADD_C11=y make cli-vfs
ADD_C11=y make cli-net
ADD_C11=y make cli-mem
ADD_C11=y make cli-tsk
```

`-lpthread` is already always linked for `cli-*` targets so no extra flag is
needed.

### CI

GitLab CI (`.gitlab-ci.yml`) runs:
- `make check` (host tests + coverage) for every push
- `make` targeting `i386-pc-kora` using the `axfab/kora-gcc` Docker image

---

## Boot sequence

1. **`arch/i386/boot/start.asm`** — multiboot entry, sets up a minimal
   stack, enters 32-bit protected mode, calls `cpu_setup()`.
2. **`arch/i386/boot/main.c :: cpu_setup()`** — initialises MMU, ACPI,
   CPUID, APIC, PIC/PIT, TSS; registers IRQ 0 (clock handler).
3. **`src/core/launch.c :: kstart()`** — single-CPU kernel entry point:
   - Calls `clock_init()`, `module_init()`, `vfs_init()`,
     `scheduler_init()`, `net_setup()`, `arch_init()` in order.
   - Spawns the `kloader` kernel thread, then calls `irq_zero()` to
     enter the scheduler loop.
4. **`kloader()`** — scans bootstrap ramdisk directories (`/mnt/boot*`)
   for `.ko` kernel modules, loads them (ELF32 + symbol relocation). Without
   `bin/init` there, it mounts the first CD-ROM found (`sda` to `sdh`) as root,
   `devfs` on `/dev` and `tmpfs` on `/tmp`, loads the other drivers from
   `/boot/mods`, then starts the first program found: `/bin/winmgr`,
   `/bin/terminal`, `/terminal`, `/bin/krish`, `/krish`.  Its input is
   `/dev/null`, what it writes is on `/tmp/system.log`.
5. **Secondary CPUs** call `kready()` — minimal CPU init then spin until
   `sysinfo.is_ready` is set, and take tasks like the first one.

---

## Subsystem summaries

### `src/stdc` — Kernel standard library

Provides standard C runtime primitives that cannot use syscalls:

- **Heap / allocator** (`heap.c`, `arena.c`, `allocator.h`): multi-arena
  allocator; each arena is a `kmap()`-ed region, free-list based.
  `kalloc()` / `kfree()` are the public API.
- **Formatting** (`format_*.c`): `vfprintf`/`vfscanf` core with a `FILE`
  abstraction; `snprintf`, `vsnprintf`, `kprintf` (kernel log).
  Floating point not yet supported.
- **String / mbstring** (`string.c`, `mbstr.c`): `memcpy`, `strcmp`,
  `strlen`, UTF-8 multi-byte string helpers.
- **Collections**:
  - `llist.c` — intrusive doubly linked list (`llhead_t`, `llnode_t`)
  - `bbtree.c` — balanced binary tree (AA-tree), used for VMAs,
    tasks, inodes, protocols. Never recursive: the stack is small
  - `hmap.c` — open-addressing hash map
- **Synchronisation** (`lock.c`, `splock.h`, `rwlock.h`, `sem.c`,
  `mtx.c`, `cnd.c`): spinlocks (IRQ-masking), read-write spinlocks,
  POSIX-like semaphores, mutexes, condition variables.
- **Misc**: `random.c` (PRNG), `time.c` (xtime / xtime_name_t helpers),
  `bits.c` (bitmap operations), `blkmap.c` (block-to-page helper),
  `debug.c`, `error.c`.

### `src/mem` — Virtual memory management

The memory subsystem manages both physical pages and virtual address
spaces.

- **`pages.c`** — Physical page allocator.  Memory zones are registered
  via `page_range()`.  A bitmap (`mzone_t`) tracks free pages.
  `page_new()` / `page_get()` / `page_release()` are the public API.
  `__mmu` (`struct kMmu`) is the global descriptor.
- **`vmsp.c`** — Virtual Memory Space (`vmsp_t`).  Each task has one;
  the kernel has `__mmu.kspace`.  Backed by a BB-tree of `vma_t` sorted
  by base address.  `vmsp_map()` / `vmsp_unmap()` / `vmsp_protect()` /
  `vmsp_resolve()` (page fault handler).
  Unmapping or resolving a page might sleep: the lock is released
  meanwhile, so check again with `vma_is_valid()`.
  After a map or a protect, `vmsp_merge()` joins the neighbours which have the
  same kind, flags and file, with offsets that follow. Only for applications, and
  only for the kinds that can be cut: never a heap, stack, pipe or phys.
- **`vma.c`** — VMA creation dispatcher.  Dispatches to type-specific
  operation tables (`vma_ops_t`).
- **`vma_anon.c`** — Anonymous memory (e.g. `malloc` backing).
  Copy-on-write (`VMA_COW`) is supported.
  `VMA_SHDANON` (`MAP_SHARED | MAP_ANONYMOUS`) isn't copied: the pages belong to a
  `shmem_t`, used by all the mappings and released with the last one. There is no
  `fork()`, so two programs share memory with `shm_open()` (tmpfs) instead.
  `VM_SHARED` is set on this one and on `VMA_FILE`, futexes look at it.
- **`vma_file.c`** — File-backed mapping.  Pages are fetched from the
  block cache via `vfs_fetch_page()`.
  `VMA_FILE` is `MAP_SHARED`; `VMA_FILECPY` is `MAP_PRIVATE`, a page is
  copied on the first write.  A device with its own `fetch` is always shared.
- **`vma_misc.c`** — Stack, heap, pipe, physical (MMIO) mappings.
- **`vma_dlib.c`** — Library section mappings (text/data/rodata).
- **`dlib.c`**, **`elf32.c`** — ELF32 dynamic library loader.
  Parses ELF, resolves symbols against the kernel symbol table, rebases
  sections into the target address space.  Used for both kernel modules
  (`.ko` files) and userspace ELF executables.
- **`mcheck.c`** — Access to the memory of an application:
  `copy_from_user()`, `copy_to_user()`, `strncpy_from_user()`,
  `strdup_from_user()`, and `check_user()` which only looks at the rights.
  The kernel **never** uses a pointer of an application by another way, even
  after a check: another thread can unmap this memory at any time.
  - A page fault during the copy (`cpu_copy_user()` in `cpu.asm`, resumed by
    `x86_pgflt()`) makes it return -1 with `EFAULT` or `ENOMEM`.
  - Read each value only once, and check the copy: it can change.
  - A copy might wait for a page, so never with a spin-lock.  A mutex is fine.
    `copy_from_user()` is accepted with one, but fails if the page isn't loaded
    (`futex_wait()` loads it without the lock, then tries again).
  - Release what was created if the last `copy_to_user()` fails (`sys_pipe()`).
  - `sys_read()` and `sys_write()` give a copy (one page at most) to the drivers.
    With `fl_ops_t::user` they give the buffer of the application itself and the
    flag `IO_USER`: use `io_copy_in()` / `io_copy_out()` (`block.c`, `pipe.c`).
  - `vmsp_check()` loads the pages of a range, the kernel uses it on its modules.
- **`memory.c`** — `memory_initialize()` / `memory_sweep()` / `memory_info()`.

Key types: `vmsp_t` (address space), `vma_t` (mapped region),
`vma_ops_t` (per-type callbacks), `page_sharing_t` (COW page tracking).
A page is on `page_sharing_t` as long as a memory space counts it on `s_size`. The
last one takes it back without a copy (`vma_own_page()`). The entries removed are
freed by `page_sharing_trim()`, once the lock of the memory space is released.

### `src/vfs` — Virtual File System

All file I/O flows through the VFS.  The design has two layers:

**Tree layer (`fnode_t`)** — path tree nodes, roughly equivalent to
dentries in Linux.  Each `fnode_t` has a name, a parent, and an
associated `inode_t`.  The tree is maintained in a hash map and an LRU
list for scavenging.

**File layer (`inode_t`)** — file objects.  One inode per file, keyed by
`(device_no, inode_no)` and stored in a per-device BB-tree.  Reference
counted (RCU).  Lifecycle: `vfs_inode()` (create/get) → `vfs_open_inode()`
(inc RCU) → `vfs_close_inode()` (dec RCU, destroy when 0).

File types (`ftype_t`): `FL_REG`, `FL_BLK`, `FL_PIPE`, `FL_CHR`,
`FL_NET`, `FL_SOCK`, `FL_LNK`, `FL_FRM` (framebuffer), `FL_DIR`.

Rules when several tasks use the same names:
- `node->parent` changes with a rename: take it with `vfs_parentof()`, or keep the
  mutex of the node locked.
- What was true during `vfs_search()` might not be once the node is locked, a
  directory can even become a file.  `vfs_rename()` starts again in that case.
- A device has one volume at most (`vfs_is_volume()`), `vfs_mount()` and
  `vfs_format()` give `EBUSY`.  After the umount, the volume lives until its last
  file is closed.
- `kalloc()` and `kfree()` keep `errno`, as `mtx_unlock()` may call them.

Driver interface: `ino_ops_t` (filesystem operations) + `fl_ops_t`
(open/close/read/write for special files).  Filesystem drivers register
via `vfs_addfs()`.  Devices are registered via `vfs_mkdev()`.

Removing a device, `vfs_rmdev()`:
- It always succeeds, even if the device is used: the name disappears at once, with those
  of the partitions for a disk. It's the driver, or `driver_unload()`, which refuses before.
- The inodes live until their last user closes them, but `dev->removed` is set: `vfs_read()`,
  `vfs_write()`, `vfs_ioctl()`, `vfs_fetch_page()`, `vfs_mount()` and `vfs_format()` give
  `ENODEV` without calling the driver (`vfs_is_removed()`). A new path to the operations of
  a driver must check it too. Those who wait on a `FL_CHR` device are woken up.
- An operation which was in progress may end after `vfs_rmdev()`, so a driver releases the
  data of a device on `close`, not on its `teardown`.
- A removed inode can't be registered again, the driver creates a new one.
- A volume on a removed disk can be unmounted, what it couldn't write is lost.
- The entries of `/dev` are only read with `info->mutex`, where a reference is taken.
- `fs_rmdev` checks this; its `DEV_RACE` adds and removes a disk while other tasks look for it.

Key source files:
- `inode.c` — inode lifecycle, `vfs_chmod`, `vfs_chown`, `vfs_utimes`
- `fnode.c` — fnode lifecycle, `vfs_open`, `vfs_mkdir`, `vfs_unlink`,
  `vfs_rename`, `vfs_mount`, `vfs_umount`
- `fswalk.c` — path resolution (`vfs_search()`)
- `block.c` — page-cache backed block I/O
- `bio.c` — block I/O queue
- `pipe.c` — kernel pipe (single-page ring buffer, auto-extends to 64 K)
- `sock.c` — socket inode wrapper
- `devfs.c` — `devfs` filesystem (populates `/dev`)
- `tmpfs.c` — files in memory, for `/tmp`. `shm_open()` of the libc uses files
  there (`/tmp/.shm.NAME`). The option `size=` gives the limit, in pages; only the
  pages really used count. A page belongs to the file and to the mappings: it's
  only released when both have left it
- `tarfs.c` — read-only in-memory tarball filesystem
- `framebuffer.c` — framebuffer inode
- `parts.c` — MBR / GPT partitions, each one is a virtual block device (see below)
- `device.c` — device registry
- `directory.c` — generic directory helpers
- `data.c` — data I/O helpers

### `src/net` — Network stack core

The network subsystem is designed around a per-stack-instance model
(`netstack_t`) to allow multiple independent stacks in tests.

- `net.c` — stack creation, interface registration, event dispatch,
  protocol registry, daemon thread (`net_deamon()`).
- `skb.c` — socket kernel buffer (tx: `net_packet()` + `net_skb_write()`
  + `net_skb_send()`; rx: `net_skb_recv()` enqueues to the daemon).
- `sock.c` — socket lifecycle and send/recv. `net_iter_t` reads or writes the buffers
  of a message, which can be on the memory of a program (`netmsg_t.user`).
- `eth.c` — Ethernet (802.3) framing, registered as protocol `NET_AF_ETH`.
- `lo.c` — loopback device (`NET_AF_LO`).

IPv4 and higher protocols live in `drivers/net/ip4/`:
- `ip4.c` / `ip4_mod.c` — IPv4 routing and receive dispatch
- `frag.c` — puts the received fragments together
- `ip4_sock.c` — port allocation and socket lookup
- `arp.c` — ARP (request / reply / cache)
- `icmp.c` — ICMP echo request/reply (ping)
- `dhcp.c` — DHCP client (retries, renewal, end of the lease) and a small server
- `udp.c` — UDP sockets (working)
- `tcp.c` — TCP sockets, for clients and servers (RFC 9293)
- `dns.c` — `dns_resolve()`, the IPv4 address of a domain (no cache)
- `route.c` — selects the interface, our address and the hardware address

Rules of the network:

- A single task, `net_deamon()`, handles all the received packets: it must never
  wait. `ip4_find_route()`, `arp_resolve()` and `dns_resolve()` wait for a packet,
  so none of the `*_receive()` can use them. Delays are handled by `nproto_t.tick`.
- `*_receive()` returns 0 when it has kept or freed the packet, or -1 to let the
  deamon free it. `net_socket_push()` follows the same rule.
- What comes from the network is wrong until checked: `net_skb_reserve()` can
  return NULL, lengths and options must be compared to what is there.
- An interrupt handler can't call `net_skb_recv()` (it allocates and locks): it
  wakes a task, see `e1000_task()`.
- `socket_t.refs` keeps a socket while someone uses it: `ip4_lookfor_socket()`
  gives one to release. The network doesn't depend on the VFS.
- A packet can have many parts (`skb_t.parts`, IPv4 fragments): read it with
  `net_skb_read()`, `net_skb_copy()` and `net_skb_left()`, only the headers are sure to be
  on the first one. Always release it by `net_skb_free()`, never `kfree()`.
- What waits for more packets needs limits: `frag.c` keeps 256 KB at most, for 30 seconds,
  and refuses fragments which overlap. A socket also limits the memory of its queue.
- A protocol over IPv4 sends with `ip4_send()`, it cuts the message when it's too long.
- TCP: the deamon runs the state machine (`tcp_receive()`, `tcp_tick()`), the sockets only
  add or take data and wait on `cnx->cnd`. Locks are taken in this order: `sock->lock`,
  `master->tcp_lock`, `cnx->mtx` (a listening socket is the last). The deamon never uses
  `sock->lock`, and nobody waits or reads the memory of a program with the two others.
- A server calls `net_socket_listen()` first (`nproto_t.listen`), only a protocol without
  connections (UDP) can skip it. `net_socket_shutdown()` ends one direction: TIME_WAIT and
  the delay of FIN_WAIT_2 are only for who has called `close()`.
- A port still used by the clients of a closed server can only be taken again with
  `NET_SOCK_REUSE` (SO_REUSEADDR), see `ip4_socket_bind()`.
- A TCP connection goes on after `close()`: the list `master->tcp_cnxs` keeps a reference of
  the socket, and the port is busy until the end of TIME_WAIT (60 seconds). `socket_t.data`
  belongs to the protocol, which frees it in `nproto_t.release`.
- The sockets of the programs are on `src/core/scall_net.c`: an inode without any name
  owns a reference of the `socket_t`. The port is free as soon as the last descriptor is
  closed (`usage`), the memory once nobody uses the file (`destroy`).
- `kprintf(KL_NET, ...)` tells each packet, it's hidden on `src/core/common.c`.

### `src/tasks` — Scheduler and task management

- **`scheduler.c`** — Round-robin scheduler.  `scheduler_switch()` saves
  the current task via `cpu_save()`, selects the next from the run queue,
  and restores it via `cpu_restore()`.  Zombie tasks are enqueued in
  `sch_zombie`.
- **`threads.c`** — Task creation (`task_create()`), `task_start()`,
  `task_spawn()` (launches an ELF userspace program), `task_thread()`.
  A task holds its `vmsp_t`, `fs_anchor_t`, `streamset_t`, and `net`.
  `task_stop()` releases those from the ending task itself, with its own
  memory space loaded, then it stays as a small zombie until its parent
  calls `task_wait()`.  The children of an ended process go to
  `scheduler_t::reaper` (`kloader`), those of a thread to its creator.
- **`streams.c`** — File descriptor table (`streamset_t`).  `resx_put()`
  / `resx_get()` / `resx_remove()` manage integer handles mapping to
  typed resources (`RESX_FILE`, `RESX_DIR`).
- **`clock.c`** — Master clock (`masterclock_t`).  Tracks wall time,
  boot time, monotonic time.  `clock_ticks()` drives the scheduler
  quantum.  `sleep_timer()` / `itimer_create()` for timed waits.  The
  timers and the futexes share `masterclock_t::lock`.  A futex exists only
  while a task waits on it, and is known by its address: per process
  (`vmsp_t::futexes`), for the kernel, or by the physical address for a
  shared file mapping.  Waiters wake up in order of arrival.
- **`elf.c`** — ELF32 userspace program loader (parses PT_LOAD segments,
  sets up VM mappings).
- **`dlib.c`** — Per-process dynamic library context (symbol table,
  list of loaded libs).

Task states: `TS_ZOMBIE → TS_BLOCKED → TS_INTERRUPTIBLE → TS_READY →
TS_RUNNING → TS_ABORTED`.

### `src/core` — Kernel glue

- **`power.c`** — stops the computer (`power_start()`, `sys_power`)
- **`driver.c`** — loads and removes the drivers (`sys_insmod`, `sys_rmmod`)
- **`launch.c`** — `kstart()` / `kready()` entry points, `kloader()`
  kernel thread, `module_init()` (exports kernel symbols to dlib),
  `ksys()` / `kcpu()` accessors.
- **`irq.c`** — IRQ vector table (32 slots), `irq_register()` /
  `irq_unregister()` / `irq_enter()` (dispatch), `irq_fault()` (CPU
  exception → signal delivery), IRQ semaphore (`irq_enable()` /
  `irq_disable()`).
- **`syscalls.c`** — `irq_syscall()` dispatcher.  Looks up
  `__syscalls_info[]`, logs strace output in DEBUG builds, calls the
  `sys_*` handler.  A new system call needs an entry there, with the type of
  its arguments in the same order as the handler.
- **`scall_fs.c`** — `sys_open`, `sys_close`, `sys_opendir`,
  `sys_readdir`, `sys_pipe`, `sys_mount`, `sys_mkfs`, `sys_fstat`, and the changes of
  names and files. `struct filemeta` is shared with the libc: `mode` and `links` are
  only written with `STAT_FULL`, a new field needs a new flag
- **`scall_io.c`** — `sys_read`, `sys_write`, `sys_seek`
- **`scall_net.c`** — `sys_socket`, `sys_bind`, `sys_connect`, `sys_listen`,
  `sys_accept`, `sys_shutdown`, `sys_sendmsg`, `sys_recvmsg`, `sys_sockname`, `sys_sockopt`
- **`scall_mem.c`** — `sys_mmap`, `sys_munmap`, `sys_mprotect`
- **`scall_sys.c`** — `sys_ginfo`, `sys_sinfo`, `sys_xtime`
- **`scall_task.c`** — `sys_exit`, `sys_spawn`, `sys_thread`,
  `sys_sleep`, `sys_futex_*`, the signals, `sys_wait` (children of the calling task, a
  thread only with its id)
- **`common.c`** — `stackdump()`, misc helpers
- **`modules.c`** — Commented-out stubs (kept as reference during refactors)

---

## Testing approach

The kernel cannot run on the host without hardware stubs.  The test
strategy is to compile each subsystem as a **hosted** Linux binary linked
against minimal stubs (`tests/stub/`) that mock the MMU and IRQ.

| CLI binary | Subsystem tested | Shell scripts |
|---|---|---|
| `cli-vfs` | VFS + drivers/fs | `tests/fs_*.sh` |
| `cli-mem` | Memory (vmsp/vma/pages) | `tests/mm_*.sh` |
| `cli-net` | Network stack + ip4 | `tests/net_*.sh` |
| `cli-tsk` | Tasks / scheduler | `tests/tsk_main.sh` |

Test scripts begin with `#!/usr/bin/env cli_vfs` (or equivalent) and
issue commands to the CLI interpreter.  `make check` runs them all with
`scripts/check.sh`, under valgrind when it is available.  A scenario fails on
a command error, an invalid memory access or a leak.  It works on a copy of
the scenarios in `build/check/`, which also holds the logs; the texts come
from `resx/tests/`, and the tar and ISO images are generated.

`scripts/test-user.sh` checks the kernel itself with the programs of
`tests/user/`.  The `pointers:` tests give wrong pointers to every system
call: add a line there for each new one.  The `leak:` tests repeat an action and compare the free pages,
heap, kernel mappings, inode references and tasks, read with
`sys_ginfo(SNFO_RESOURCES)`; nothing must remain.  The caches are emptied before each
measure with `sys_sinfo(SNFO_CACHES)`: a line `[LEAK]` is always a failure.
The driver `vga.ko` is on the ramdisk for the `screen:` tests.
`ata.ko`, `ext2.ko` and `vfat.ko` are there too: the tests on files format `/sda`
(ext2) and `/sdb` (FAT), two images that the script creates and checks at the end
with `e2fsck` and `fsck.fat`.  The mode `files` of `tests/user/child.c` changes the
same few files from several threads, run it after a change of `src/vfs/fnode.c`.
QEMU puts the ramdisk right after the kernel (`-initrd`): both together must stay
under the video memory (0xA0000), else programs crash without any reason. The drivers
are stripped, and the script refuses a ramdisk larger than what the kernel leaves.
Run it with `-c 1`, `-c 2` and `-c 4` after a change of the scheduler, the memory
or a lock: it also checks that the tasks use all those processors.

`scripts/test-net.sh` does the same for `ip4.ko` and `e1000.ko`: the module of
`tests/netkrn/` uses the network emulated by QEMU (DHCP, pings, TFTP), and a port
of this computer is sent to the kernel. The packets are on `build/net/network.pcap`.
With `cli-net`, `LOSE n` loses packets and `FUZZ` sends damaged ones.

`scripts/run-app.sh` builds the kernel, `kora-libc`, `kora-lgfx` and a program
of `kora-utils/src/ui` (repositories next to this one) into `build/app/`, and
starts the program instead of `krish`.  The files are on a CD-ROM image as they
are too large for a ramdisk given by QEMU.  With `terminal`, it takes the one of
`kora-desktop`, the shell `kora-krish`, some commands of `kora-utils` and the
tests of libm (`test-libm`, `test-double`, `test-float`).

The complete system (desktop, all the drivers and commands) is an ISO image created
by `cdrom.sh` of the repository `koraos`.  GRUB gives a ramdisk with the drivers
needed to read the CD-ROM only: `kstart()` refuses a module which ends above 3 MB.
That kernel is built with `-DNOSTRACE`: without the log of the system calls, the
system is a lot faster.

Rules met while running them:

- Page fault handlers hold the lock of the memory space: `fetch(..., false)`
  must never sleep (no `mtx_lock`), another task of the process would spin
  forever.
- The PIT is programmed at `HZ` by `pit_setup()`, `CLOCK_TICK` must follow it.

### Stopping the computer (`src/core/power.c`, `arch/i386/power.c`)

`sys_power()` or the power button (ACPI) start a kernel task: `SIGTERM` to every
process, `SIGKILL` after a delay, then `vfs_shutdown()` writes and unmounts all the
volumes, and `cpu_power()` turns off or restarts. No program can start meanwhile
(`EAGAIN`). `test-user.sh` ends this way and checks that both volumes are clean.
A new way to stop must use `power_start()`, never `cpu_power()` alone.
Closing the window of QEMU still leaves the volumes "not clean".

### The seat (`src/core/seat.c`, `include/kernel/seat.h`)

`/dev/seat0` is a screen, a keyboard and a mouse. It replaces `/dev/fb0`,
`/dev/kbd` and `/dev/mouse`. Drivers call `seat_set_screen()`, `seat_event()`
and `seat_motion()`.

- Each `open` gives another client (see `ino_ops_t.open`), with its own picture
  (`mmap`) and its own queue of events (`read`). The picture is in memory, not on
  the screen: who has lost the seat can't draw on it, and its picture is shown
  again as soon as it gets the seat back.
- Owners are on a stack. The first client gets the seat, then only the owner can
  give it (`SEAT_GIVE`, a pid) even to a process which has not opened it yet.
- The previous owner gets it back when the last descriptor is closed (exit and
  crash included), or on `SEAT_LEAVE`: this client only pauses, and waits for
  someone to give it the seat again.
- Both receive `GFX_EV_SEAT`: 1 for the new owner, 0 for the other.
- `SEAT_DAMAGE` copies an area of the picture on the screen. It's done when the
  call returns, so the picture can be used again.
- No timer: `SEAT_TIMEOUT` limits the time of a `read` (`ETIMEDOUT`).

### Pseudo-terminals (`src/core/pty.c`, `include/kernel/pty.h`)

Each `open` of `/dev/ptmx` gives a new terminal, on the side of the program which
draws it (master). `TIOCGPTPEER` returns a descriptor for the other side (slave),
to be used as the streams of a program: there is no `/dev/pts`, nor `/dev/tty`.

- The commands, flags and `struct termios` have the values of Linux. They are also
  in `bits/ioctl.h` and `bits/termios.h` of `kora-libc`: change both.
- By default the input is given by lines, with echo, and can be corrected
  (`^H`, `^W`, `^U`, `^D`). `ICANON` and `ECHO` are removed by the programs which
  handle the keys themselves; `VMIN` and `VTIME` are used.
- Writing on the master never waits: when nobody reads it takes less, then gives
  `EAGAIN`. The terminal would block with its own program otherwise.
- The end: the master reads zero once all the slaves are closed (and everything
  has been read), slaves read zero and write with `EIO` once the master is closed.
- `^C`, `^\` and `^Z` forget the line and send `SIGINT`, `SIGQUIT`, `SIGTSTP` to
  the group of `TIOCSPGRP`. A new size sends `SIGWINCH`, the end of the master
  `SIGHUP`, then `SIGCONT`. Without any group (the default) nobody gets them.
- The first group given to a terminal is its shell: nobody could continue it, so
  `^Z` only goes there to the programs with a handler. A shell which wants job
  control starts each command with `SPW_GROUP` and gives it the terminal
  (`TIOCSPGRP`), then takes it back.
- A read from another group sends it `SIGTTIN`, or fails with `EIO` if that has no
  effect; with `TOSTOP` a write sends `SIGTTOU`. The commands (`ioctl`) never do.

### Signals (`src/tasks/signals.c`)

- The actions are shared by the threads of a process (`sigtable_t`), each thread
  has its own mask. The bit of the signal `n` is `n - 1`, as in `sigset_t`.
- They are handled on the way back to user mode (`signal_handle()` on
  `arch/i386/boot/irq.c`): system call, interrupt or fault. What was interrupted is
  on the stack of the program, `SYS_SIGRETURN` restores it. The kernel has no code
  in user space: `sigaction` needs a `restorer`, given by `kora-libc`.
- The default action ends the whole process, a fault in one of its threads too.
- What can block for long must give up with `EINTR`: `cnd_wait_intr()`, or
  `task_pause()`. `read`, `write`, `wait` and `fcntl` start again when no
  handler was called or with `SA_RESTART`, but never `sleep` and `futex_wait`.
- Stop: `sigtable_t::stopped` is set when the signal is sent. Each thread freezes
  before it goes back to the program, or at the end of `task_pause(true)`: a wait
  isn't interrupted, and takes nothing meanwhile. So never hold a mutex during a
  wait which can be interrupted. The parent is told by `signal_halted()`, once no
  thread can run.
- Only `SIGCONT` and `SIGKILL` act on a stopped process, the others wait. `SIGTSTP`,
  `SIGTTIN` and `SIGTTOU` don't stop a process started by the kernel, or whose parent
  has ended. If the parent ends after the stop, it gets `SIGHUP` and `SIGCONT`.
- `sys_wait` reports it with `WAIT_STOPPED` and `WAIT_CONTINUED`: `exitinfo::code` is
  that flag, and `signum` the signal.
- `SA_SIGINFO`: give a `sigcause_t` to `task_raise()`, NULL means `SI_KERNEL`. The
  third parameter of the handler is NULL. The start of `x86sigframe` is known by
  `tests/user/` (`child.c`, `fpu.c`).
- `sys_alarm` uses one timer for each process, on its `sigtable_t`.
- Order of the locks: `sch->lock`, then the one of `sigtable_t`, then `sch_lock`. The
  one of the clock can't be held when the first is taken.
- `SPW_GROUP` puts a new process in its own group. Ignored and blocked signals are
  kept by the children, unless `SPW_SIGDFL`.

### Floating-point registers (`arch/i386/fpu.c`)

- They belong to the applications: no `float` nor SSE in the kernel or a driver.
- `scheduler_switch()` saves and loads all of them at each switch (`task->fpu`,
  FXSAVE). A task must be saved before it's given to the queue.
- A new program starts with clean registers, a thread takes the rounding mode of
  its creator (C11). A signal handler starts with clean ones, the others are on
  the stack of the program (`x86sigframe`) until `SYS_SIGRETURN`.
- `kora-libc` has no libm: `scripts/openlibm.sh` builds the one of the repository
  `openlibm` as `libm.so`. The values of `<math.h>` and `<fenv.h>` in `kora-libc`
  must be the ones of openlibm.
- QEMU (without KVM) never raises the exceptions of SSE, and version 8.2 gives a
  wrong quotient with FPREM1: `remquo()` fails there only.

### Several processors (`arch/i386/smp.c`)

- `__current` is the task of the current processor: `task_current()` reads
  `kcpu()->task`. On the host tests it's still a global variable.
- Call `kcpu()` or `cpu_no()` with the interruptions off, or the task might
  continue on another processor.
- A single queue of tasks for all of them. `sch_lock` is taken by
  `scheduler_switch()` and released by `cpu_restore()` or `cpu_halt()`, once the
  stack of the previous task isn't used anymore.
- The devices and the clock only interrupt the processor 0. It gives the ticks to
  the others (IPI 123), which is also used to call an idle one.
- Removing or restricting a page waits until all the processors using this memory
  have flushed their TLB (IPI 124). So any loop done without interruptions must
  call `irq_wait()`, as `splock_lock()` does, or they wait for each other.
- Never use the heap (`kalloc`, `kfree`) with the lock of a memory space: a page
  of the heap might be missing, and its fault takes the lock of the kernel space.
  `vmsp.c` allocates the VMAs before (`vma_spares_t`).

### Files of the processes

- `sys_spawn` shares the three `file_t` with the child: same position, `O_APPEND`
  kept. `F_DUPFD` and `F_DUP2FD` (`fcntl`) also share a `file_t`.
- `file_t.refs` counts the descriptors: `usage(-1)` is called with the last one,
  even if a thread is still reading, so this read ends. `file_t.uses` keeps the
  memory until then: use `file_use()` / `file_release()` around what can block.
- The environment is on the stack after the arguments (`task_params()`), all of it
  under `TASK_PARAMS_MAX`. `LD_LIBRARY_PATH` is used to look for the libraries.
- Without `bin/init`, the kernel starts `terminal` from the CD-ROM, or else
  `krish`. The CD-ROM is the root: `PATH=/bin:/usr/bin:/`.

`scripts/test-disk.sh` checks the ata, ext2 and vfat drivers and the partitions on the kernel, with the
module of `tests/disk/` and disk images created for the test.

The images written by `fs_ext2` and `fs_ext2img` are checked with `e2fsck`;
`fs_ext2img` is skipped without e2fsprogs (`brew install e2fsprogs` on macOS).
The FAT volumes are checked with `fsck.fat` when it is there, and `fs_fatimg` is
skipped without `mkfs.fat` and `mcopy` (`brew install dosfstools mtools`).
`cli-vfs` drops the unused inodes between the commands, `CACHE ON` keeps them
as the kernel does.

About the partitions (`src/vfs/parts.c`):

- `vfs_mkdev()` reads the table of each new block device, drivers have nothing to do:
  `sda` gives `sda1`, `sda2`... (`hd0` gives `hd0p1`). Logical partitions start at 5,
  an extended one has no device. `vfs_rmdev()` of the disk removes them.
- A partition only adds an offset to the `read` and `write` of its disk: it has its own
  page cache, and doesn't see what is written on `/dev/sda` at the same place.
- `dev->underlying` is the disk for a partition, and the device for a volume: use
  `vfs_disk_of()` to know which one it is.
- A mounted partition makes the disk busy, and the other way round (`vfs_is_volume()`).
- After a change of the table, the ioctl `BLKRRPART` on the disk (`vfs_rescan()`) reads it
  again. It gives `EBUSY` when a partition is used. `vfs_format()` of a disk does it too.
- `mount_lock` protects the table: `vfs_mkdev()` takes it for a block device, so it can't be
  called by the `mount` or `format` of a file system.
- Everything read on the disk is checked: what is out of the disk, or overlaps another
  partition, is ignored with a message. A GPT needs a valid checksum, else its copy at
  the end of the disk is used. Devices with sectors of 2 Kb (CD-ROM) are skipped.
- `fs_parts` writes its own tables (`IMG_TABLE`, `IMG_POKE`), `fs_partsimg` needs `sfdisk` and
  is skipped without it (`brew install util-linux` on macOS).

About `drivers/fs/vfat`:

- `table.c` is the only place which reads or writes the allocation tables, and it
  updates all the copies.
- A volume is marked dirty by the first change and clean when it is unmounted.
- Names are compared with their exact case, but `EEXIST` is given when two names
  only differ by their case: another system couldn't read such a directory.
- There are no holes: a file which grows is filled with zeros. A file is limited
  to 4 Gb - 1 (`EFBIG`). No links (`EPERM`), and `mode` only has a read-only bit.
- The clusters of a removed file are released once nobody has it open.

Coverage: `scripts/coverage.sh` uses `lcov` / `genhtml`.

---

## Architecture-dependent layer (ADL)

The kernel core calls the following functions whose implementations live
in `arch/$(target)/`:

| Function | Description |
|---|---|
| `cpu_setup(sys_info_t *)` | Platform init (MMU, APIC, IRQ, clock) |
| `arch_init()` | Post-scheduler device discovery |
| `cpu_no()` | Return current CPU index |
| `cpu_save(cpu_state_t *)` | Save context (setjmp-like) |
| `cpu_prepare(cpu_state_t *, stack, func, arg)` | Init context for new task |
| `cpu_restore(cpu_state_t *, splock_t *, directory)` | Restore context and memory space, then release the lock (`_Noreturn`) |
| `cpu_halt(splock_t *)` | Release the lock from the idle stack, CPU idle loop |
| `cpu_poll()` | Answer to the other processors, called while waiting without interruptions |
| `cpu_notify()` / `cpu_tick()` | Call an idle processor / give the tick to the others |
| `fpu_init(fpu_state_t *, inherit)` | Floating-point registers of a new task |
| `fpu_save(fpu_state_t *)` / `fpu_load(const fpu_state_t *)` | Save and load them |
| `cpu_usermode(start, stack)` | Jump to userspace |
| `mmu_enable()` / `mmu_leave()` | Switch MMU on/off |
| `mmu_context(vmsp_t *)` | Load page directory (`NULL` for the kernel only) |
| `mmu_switch(vmsp_t *)` | Same, but only returns the directory to load |
| `mmu_resolve(vaddr, phys, flags)` | Map virtual → physical |
| `mmu_read(vaddr)` / `mmu_drop(vaddr)` | PTE read / unmap |
| `mmu_protect(vaddr, flags)` | Change PTE flags |
| `mmu_create_uspace` / `mmu_destroy_uspace` | Allocate/free page directory |

`cpu_state_t` is defined as `size_t[8]` on i386 (enough for a setjmp
context).

---

## Module system

Drivers are built as ELF shared objects (`.ko` files, position-independent
`-fPIC`).  The kernel module loader (`kloader`) finds them on the boot
ramdisk, performs ELF relocation, and calls `module->setup()`.

A module declares itself with:
```c
EXPORT_MODULE(name, setup_fn, teardown_fn);
```

Kernel symbols are exported to be visible to modules with:
```c
EXPORT_SYMBOL(fn_name, flags);
```

The `.ksymbols` ELF section holds pointers to all `kapi_t` records;
`module_init()` walks it at boot and registers them in the kernel's
`dlib` symbol table.

### Removing a driver (`src/core/driver.c`)

`driver_unload()` gives `EBUSY` while something can still call the driver: another
driver linked to its symbols, or an inode, a volume, an open file, a mapping, an
interrupt handler or a task whose functions are in its memory. It compares
addresses with the range of the driver, names aren't used. The reason is written in
the log. `RMMOD_TEST` only checks. Rules for a driver:

- `teardown` undoes everything `setup` did (`vfs_rmfs()`, `vfs_rmdev()`,
  `irq_unregister()`, `pci_release()`, its tasks and its memory).
- If it can't, `teardown` is `NULL` with a comment which says why, and the driver
  stays (`ENOTSUP`): vga, vbox, ip4 and e1000 now.
- A new kind of callback kept by the kernel (timer, socket...) must be added to the
  checks of `driver_unload()`.

`setup()` and `teardown()` run with `driver_lock` held: they can't load a driver.
Without the debug (`NDEBUG`), a driver has a random address: each new area of 4 MB
keeps its page table (1 MB at most for all of them), so the `leak:` tests on drivers
report one page then.

---

## Memory layout (i386)

```
0x00000000 - 0x003FFFFF   Kernel, same as the physical memory
  0x000000                Never mapped: a null pointer is a fault
  0x001000                TSS (128 bytes per CPU, 16 at most)
  0x002000                Kernel page directory
  0x003000                First kernel page table
  0x004000                Stack of the first CPU (1 page)
  0x005000                GDT (2 KB), then the IDT (2 KB)
  0x009000, 0x010000      Data of the loader (QEMU, GRUB): don't write there
  0x020000                Kernel code + data, must end before 0xA0000
  0x300000                First arena of the heap (1 MB)
0x00400000 - 0xBFFFFFFF   User space (4 MB – 3 GB)
0xC0000000 - 0xFEFFFFFF   Kernel space: heap, stacks, drivers, devices
0xFF800000 - 0xFFFFFFFF   Page tables (kernel, then current memory space)
```

More details on `arch/i386/README.md`. `VMSP_MAX_SIZE` is currently 128 MB (soft limit per vmsp, not physical).

---

## Known limitations and incomplete areas

- **TCP**: No window scaling, SACK, keep-alive nor urgent data. Without `poll()`, a server needs
  a thread for each client.
- **IPv4**: No routing table nor multicast.
- **NTP**: Not implemented.
- **SMP**: Tested under QEMU up to 4 processors, never on a real computer. No
  affinity, and the times by state (`elapsed_counters`) aren't exact.
- **Signals**: no sessions, and `sys_wait` can't wait for a group. No queue (only the
  first cause is kept), no registers with `SA_SIGINFO`, no repeated alarm.
- **Process end**: `exit` only ends the calling task, the other threads of
  the process continue.  A thread nobody waits for stays a zombie until its
  creator ends.  A fault inside the kernel loses the resources of the task.
- **Interrupt handlers**: They must write on a pipe with `IO_NOBLOCK`.  The
  message is lost if the interrupted task was using the same pipe.
- **Multi-user / ACL**: `user_t` exists but is always `NULL` in practice;
  no permission checks. Any program can stop the computer or remove a driver.
- **Power**: ACPI only (tested under QEMU). Without it, the kernel unmounts the
  volumes, then waits.
- **Swap**: Not implemented.
- **Partitions**: only read, no program creates a table yet. No RAID.
- **`vmsp_clone()`**: Only works on the host tests, `mmu_set()` is a stub on
  i386 (there is no fork).
- **Floating point in kprintf**: Not supported.
- **x86_64 / arm64**: Only header stubs.
- **`modules.c`**: Nearly entirely commented out; kept as reference only.
- **`config.yml`**: Driver selection config is not yet consumed by the
  build system.

---

## Code conventions

- C99 / C11 with GCC extensions.
- All kernel-internal types end in `_t`.
- Intrusive data structure nodes (bbtree, llist) are embedded directly
  in structs and accessed via `itemof()` / `ll_each()` / `bbtree_*`.
- `splock_t` (spinlock, IRQ-masking) is the primary lock.  `mtx_t` /
  `sem_t` / `cnd_t` are used in sleeping contexts.
- Error codes use `errno` (set by callee) and negative return on failure.
- Logging: `kprintf(level, fmt, ...)` where level is one of `KL_ERR`,
  `KL_MSG`, `KL_DBG`, `KL_FSA`, `KL_BIO`, `KL_VMA`, etc.
- Kernel allocations: `kalloc()` / `kfree()`.  Virtual mappings:
  `kmap(len, ino, off, flags)` / `kunmap(ptr, len)`.
- EXPORT_SYMBOL must be called after the function definition, not before.
- Assembly files use NASM syntax (`.asm` extension for i386).

---

## Useful entry points for navigation

| Goal | Start here |
|---|---|
| Kernel boot | `arch/i386/boot/start.asm` → `arch/i386/boot/main.c` → `src/core/launch.c::kstart()` |
| Page fault handling | `src/mem/vmsp.c::vmsp_resolve()` |
| System call from userspace | `arch/i386/boot/int.asm` → `src/core/irq.c::irq_syscall()` |
| Adding a new syscall | `include/kernel/syscalls.h` (enum + prototype) + `src/core/syscalls.c` (`__syscalls_info[]`) + `src/core/scall_*.c` |
| Adding a filesystem driver | Implement `ino_ops_t`, call `vfs_addfs()` in `EXPORT_MODULE` setup |
| Adding a block device driver | Create `inode_t` via `vfs_inode(no, FL_BLK, dev, ops)`, call `vfs_mkdev()` |
| VMA page fault chain | `vmsp_resolve()` → `vma_resolve()` → `vma_ops_t::fetch()` |
| ELF loader (kernel modules) | `src/core/launch.c::kloader_open_module()` + `src/mem/dlib.c` + `src/mem/elf32.c` |
| ELF loader (userspace) | `src/tasks/elf.c` + `src/tasks/threads.c::task_spawn()` |
