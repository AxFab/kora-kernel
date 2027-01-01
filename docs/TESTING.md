# Testing

In the process of kernel develoment, a lot of tests are performed on the kernel, to ensure the stability and functionality of the product.
For this, there is many ways of running some kernel piece of code. 

Because the kernel is build as loosely couple module, building one module with some stubs is achevable. For this reason I create small cli program to be able to simulate any load the kernel might recive.

Here is a list of all ways I used to run and test some part of the kernel.

## Everything at once

```
make check                      # All scenarios of tests/*.sh, on the host
make check TESTS="fs_ext2"      # Only one
scripts/test-user.sh            # Programs of tests/user, on the kernel with QEMU
scripts/test-user.sh -s -c 4    # Same, without the build, with 4 processors
scripts/test-libm.sh            # openlibm and the FPU, on the kernel with QEMU
scripts/test-net.sh             # Network and driver e1000, on the kernel with QEMU
scripts/test-disk.sh            # Drivers ata, ext2 and vfat with disk images, on the kernel with QEMU
```

`make check` uses valgrind when it's available, so any memory leak is an error. The logs are on `build/check/`.

`scripts/test-user.sh` creates two disks on `build/user/`, formatted and changed by the tests. They are also checked by `e2fsck` and `fsck.fat` when those are installed.

The ext2 images are checked by `e2fsck`, which comes with e2fsprogs (`brew install e2fsprogs` on macOS). Without it, `fs_ext2img` is skipped. The FAT images need `fsck.fat`, `mkfs.fat` and `mcopy` (`brew install dosfstools mtools`); without them `fs_fatimg` is skipped. In the same way `fs_partsimg` needs `sfdisk` (`brew install util-linux`).

## Run the kernel image

Running the full kernel is of course the easiest method, but It required often several external programs and to build the entire system image.

However, using qemu, loading the kernel without the full image is possbile, but not really usefull.

The kernel all by himself won't do much, it might load kernel modules (if provided boot-drive) and will stop because unable to find any program to run.


## Bootstrap

> __Not ready__: For the moment the kernel only work on x86 compatible architecture however, everythink have been thought to ease code portability.
> As such, all the architecture-dependant code is isolate on a specific folder and must complie to a (more or less defined) contract.
>
> The code must be hable to start the machine and initialize the system (clock, cpus, virtualization...). The main processor must call the function `kstart()` and others processors must call `kready()`.
> The platform must also provide an implementation for several routines (`cpu_*()` and `mmu_*()` functions).

> _A bootstrap test is under design to be compiled with only the architecture code and testing all features without loading the rest of the kernel._

## Virtual memory space

```
make clean
make cli-mem
cd tests
../bin/cli-mem mm_start.sh
```

This program create smalls addressable spaces to test allocation of memory areas, paging routines and copy-on-write mechanisms (which is often hard to debug live).


## Virtual File System

```
make clean
make cli-vfs
cd tests
../bin/cli-vfs fs_ext2.sh
../bin/cli-vfs fs_isofs.sh
../bin/cli-vfs fs_main.sh
../bin/cli-vfs -i  # Open interactive shell (not much documentation yet)
```

This test all file-system operations but is also testing any file-system drivers.
The tool come also with a usefull module to be able to use files as disk-image (support raw, VHD fixed or VHD dynamic formats).

> _Update on 2023-05-11_: Most common FS routines have been tested, mainly with ext2 driver. I don't have user support so uid/gid is not working as expected, and I have some knowned issue on file larger than 12 blocks (ext2 specific). I used this program to track memory leak wich is not a trivial task on such system.

## Network

```
make clean
make cli-net
cd tests
../bin/cli-net net_ping0.sh
../bin/cli-net net_ip0.sh
```

The interactive netowrk test program is capable to instantiate several network stacks (one per kernel/machine usualy) and create a full network by adding interfaces (network cards) and link them as fit for any tests.

> _Update on 2023-05-11_: Currently I tested DHCP, ARP and ping command of ICMP. I also have a proper implementation for UDP sockets.


The scenarios `net_udp1`, `net_ping1`, `net_dhcp0`, `net_dns0` and `net_fuzz0` cover the sizes of the messages, the lost packets, the leases, the domains and the damaged packets. For TCP, `net_tcp0` has the connections and their errors, `net_tcp1` a network which loses packets or sends them late, `net_tcp2` damaged packets, and `net_tcp3` the servers: the clients who wait, `shutdown()` and a server which starts again.

`scripts/test-net.sh` checks the same stack on the kernel, with the driver e1000. The packets are saved on `build/net/network.pcap`, to be read with Wireshark.

## Tasks (threads and processes)

Still incomplete, this one will allow to make some test on the scheduler.
Right now, it only only allows to check process allocation is working.


