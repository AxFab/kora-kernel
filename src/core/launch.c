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
#include <kernel/memory.h>
#include <kernel/vfs.h>
#include <kernel/net.h>
#include <kernel/seat.h>
#include <kernel/pty.h>
#include <kernel/core.h>
#include <kernel/syscalls.h>
#include <kernel/mods.h>
#include <kernel/errno.h>
#include <bits/atomic.h>
#include <bits/io.h>


void module_init();
void cpu_setup(sys_info_t *);
void arch_init();
void driver_init(void);
void cpu_power_button(void);
_Noreturn void kloader();
_Noreturn void memory_deamon();

sys_info_t sysinfo;
#ifndef _VTAG_
#define _VTAG_  "v0.0"
#endif

/* Kernel entry point, must be reach by a single CPU */
void kstart()
{
    irq_reset(false);
    memset(&sysinfo, 0, sizeof(sys_info_t));
    kprintf(-1, "\033[97mKoraOS\033[0m - " __ARCH " - " _VTAG_ "\n");
    kprintf(-1, "Build the " __DATE__ ".\n");
    cpu_setup(&sysinfo);

    kprintf(-1, "\n\033[94m  Greetings on KoraOS...\033[0m\n");

    // Kernel initialization
    clock_init(sysinfo.uptime);
    module_init();
    vfs_init();
    scheduler_init();
    seat_setup();
    pty_setup();
    net_setup();
    arch_init();
    driver_init();
    cpu_power_button();

    task_start("kloader", kloader, NULL);
    task_start("memory", memory_deamon, NULL);

    sysinfo.is_ready = 1;
    irq_zero();
}

/* Kernel secondary entry point, must be reach by additional CPUs */
void kready()
{
    irq_reset(false);
    cpu_setup(&sysinfo);
    kprintf(-1, "\033[32mCpu %d ready and waiting...\033[0m\n", cpu_no());

    while (sysinfo.is_ready == 0)
        irq_wait();
    scheduler_switch(TS_READY); // Never returns
}

// -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=

/* Start a program, what it writes goes at the end of `out` */
static size_t kloader_spawn(const char *program, inode_t *in, inode_t *out)
{
    static const char *envs[] = {
        "PATH=/bin:/usr/bin:/",
        "LD_LIBRARY_PATH=/lib:/usr/lib:/",
        "HOME=/",
        NULL,
    };
    file_t *files[3];
    files[0] = file_from_inode(in, VM_RD);
    files[1] = file_from_inode(out, VM_WR);
    files[1]->append = out->type == FL_REG;
    files[2] = file_open(files[1]);
    size_t pid = task_spawn(program, NULL, envs, files, SPW_GROUP);
    for (int i = 0; i < 3; ++i)
        file_close(files[i]);
    return pid;
}

/* Look for a program 'bin/init' on the ramdisks, to run it instead of the system */
static int kloader_start_init(int volumes)
{
    char path[32];
    for (int i = 0; i < volumes; ++i) {
        snprintf(path, 32, "/mnt/boot%d/bin/init", i);
        inode_t *ino = vfs_search_ino(__current->fsa, path, __current->user, true);
        if (ino == NULL)
            continue;
        vfs_close_inode(ino);

        inode_t *null = vfs_search_ino(__current->fsa, "/null", __current->user, true);
        if (null == NULL)
            return -1;
        kprintf(KL_MSG, "Start program %s\n", path);
        size_t pid = kloader_spawn(path, null, null);
        vfs_close_inode(null);
        return pid != 0 ? 0 : -1;
    }
    return -1;
}

/* Load all the drivers of a directory, those already loaded are skipped */
static void kloader_drivers(const char *path)
{
    char *name = kalloc(256);
    void *ctx = vfs_opendir(__current->fsa, path, __current->user);
    inode_t *ino;
    while (ctx != NULL && (ino = vfs_readdir(ctx, name, 256)) != NULL) {
        int len = strlen(name);
        if (len > 3 && memcmp(&name[len - 3], ".ko", 3) == 0 && driver_load(name, ino) != 0 && errno != EEXIST)
            kprintf(KL_ERR, "Unable to load the driver %s\n", name);
        vfs_close_inode(ino);
    }
    if (ctx != NULL)
        vfs_closedir(ctx);
    kfree(name);
}

/* Look for the CD-ROM of the system, its position depends on the computer */
static int kloader_mount_cdrom(const char *path)
{
    char dev[4] = "sda";
    for (; dev[2] <= 'h'; ++dev[2]) {
        if (vfs_mount(__current->fsa, dev, "iso", path, __current->user, "no-atime") == 0)
            return 0;
    }
    return -1;
}

/* Start the first program of the system: the desktop, or else a single terminal, or
 * else a shell. What they write is on /tmp/system.log */
static void kloader_start_system()
{
    static const char *programs[] = {
        "/bin/winmgr", "/bin/terminal", "/terminal", "/bin/krish", "/krish", NULL
    };
    inode_t *null = vfs_search_ino(__current->fsa, "/dev/null", __current->user, true);
    inode_t *log = vfs_open(__current->fsa, "/tmp/system.log", __current->user, 0644, O_CREAT | O_WRONLY);
    if (null == NULL) {
        kprintf(KL_ERR, "The system has no /dev/null: Halt\n");
        vfs_close_inode(log);
        return;
    }

    size_t pid = 0;
    for (int i = 0; pid == 0 && programs[i] != NULL; ++i) {
        inode_t *ino = vfs_search_ino(__current->fsa, programs[i], __current->user, true);
        if (ino == NULL)
            continue;
        vfs_close_inode(ino);
        pid = kloader_spawn(programs[i], null, log != NULL ? log : null);
        if (pid != 0)
            kprintf(KL_MSG, "Start the system with \033[96m%s\033[0m\n", programs[i]);
    }
    if (pid == 0)
        kprintf(KL_ERR, "No program to start on the cdrom: Halt\n");
    vfs_close_inode(null);
    vfs_close_inode(log);
}

/* Release the tasks which have lost their parent, see `__scheduler.reaper` */
static _Noreturn void kloader_collect()
{
    for (;;)
        task_wait(-1, NULL, TWAIT_ALL);
}

_Noreturn void kloader()
{
    char *buffer = kalloc(256);
    char *name = kalloc(256);

    __scheduler.reaper = __current;

    // First task is incomplete!
    __current->fsa = __vfs_share->fsanchor;
    __current->net = NULL;
    __current->user = NULL;

    // Look for bootstrap drives (ramdisk-tar)
    int volumes = 0;
    for (int i = 0; ; ++i) {
        snprintf(buffer, 256, "/mnt/boot%d", i);
        inode_t *ino = vfs_search_ino(__current->fsa, buffer, __current->user, true);
        if (ino == NULL) {
            kprintf(KL_MSG, "No volume at %s\n", buffer);
            break;
        }

        volumes = i + 1;
        kprintf(KL_MSG, "Read dir %s\n", buffer);
        // Read directory
        void *ctx = vfs_opendir(__current->fsa, buffer, __current->user);
        for (;;) {
            inode_t *ino = vfs_readdir(ctx, name, 256);
            if (ino == NULL)
                break;
            int len = strlen(name);
            kprintf(KL_MSG, "- %s\n", name);

            if (len > 3 && memcmp(&name[len - 3], ".ko", 3) == 0)
                driver_load(name, ino);

            vfs_close_inode(ino);
        }

        vfs_closedir(ctx);
    }

    // Without system, a ramdisk can provide the program to run
    if (kloader_start_init(volumes) == 0)
        kloader_collect();

    // Look for main drive
    if (kloader_mount_cdrom("/mnt/cdrom") != 0) {
        kprintf(-1, "Could not mount cdrom drive: Halt\n");
        kloader_collect();
    }
    vfs_chdir(__current->fsa, "/mnt/cdrom", __current->user, true);
    vfs_mount(__current->fsa, NULL, "devfs", "/dev", __current->user, "");
    // The only place to write, with the shared memory. It can use half of the memory.
    snprintf(buffer, 256, "size=%d", __mmu.free_pages / 2);
    vfs_mount(__current->fsa, NULL, "tmpfs", "/tmp", __current->user, buffer);

    // The ramdisk only has the drivers required to read the CD-ROM
    kloader_drivers("/boot/mods");
    kloader_start_system();
    kloader_collect();
}


// -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=

const char *ksymbol(void *ip, char *buf, int lg)
{
    return dlib_rev_ksymbol(__mmu.kspace->proc, (size_t)ip, buf, lg);
}

extern char ksymbols_start[];
extern char ksymbols_end[];

void module_init()
{
#ifdef KORA_KRN
    if (__mmu.kspace->proc == NULL)
        __mmu.kspace->proc = dlib_proc();
    kprintf(-1, "KSymbol [%p-%p]\n", &ksymbols_start, &ksymbols_end);
    kapi_t **sym = ((kapi_t**)ksymbols_start);
    sym = (void*)ALIGN_UP((size_t)sym, 4);
    for (;sym < (kapi_t**)ksymbols_end; ++sym) {
        kapi_t *s = *sym;
        dlib_add_symbol(__mmu.kspace->proc, NULL, s->name, (size_t)s->sym);
    }
    kprintf(-1, "KSymbols END\n");
#endif
}

// -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=

sys_info_t *ksys()
{
    return &sysinfo;
}

cpu_info_t *kcpu()
{
    if (sysinfo.is_ready == 0)
        return NULL;
    int no = cpu_no();
    return &sysinfo.cpu_table[no];
}

size_t mmu_read(size_t);
EXPORT_SYMBOL(mmu_read, 0);
