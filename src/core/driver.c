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
#include <kernel/memory.h>
#include <kernel/dlib.h>
#include <kernel/mods.h>
#include <kernel/tasks.h>
#include <kernel/vfs.h>
#include <kernel/errno.h>
#include <kernel/syscalls.h>

/* A driver is a library of the kernel. It gives pointers on its functions to the
 * rest of the kernel, so before we release it we look for all the pointers between
 * its first and its last address. */

bool irq_code_used(size_t start, size_t length);

static mtx_t driver_lock; // One change at once, also protects the list of the drivers

void driver_init(void)
{
    mtx_init(&driver_lock, mtx_plain);
}

/* Load all the pages of a module now: its code is used by interruptions, and by
 * tasks which hold a lock. They can't wait for a file. */
static int driver_load_pages(dlib_t *mlib)
{
    dlsection_t *sec;
    for ll_each(&mlib->sections, sec, dlsection_t, node) {
        int flags = VM_RD | (sec->rights & VM_WR);
        if (vmsp_check(__mmu.kspace, (void *)(mlib->base + sec->offset), sec->length, flags) != 0)
            return -1;
    }
    return 0;
}

static kmodule_t *driver_module(dlib_t *lib)
{
    dlsym_t *symbol;
    for ll_each(&lib->intern_symbols, symbol, dlsym_t, node) {
        // TODO -- Check version
        if (strncmp(symbol->name, "kmodule_", 8) == 0)
            return (kmodule_t *)symbol->address;
    }
    return NULL;
}

/* Prepare the driver, its setup hasn't been called yet */
static dlib_t *driver_open(dlproc_t *proc, const char *name, inode_t *ino)
{
    dlib_t *lib = dlib_create(name, ino);
    if (dlib_parse(proc, lib) != 0 || dlib_resolve(&proc->symbols_map, lib) != 0
        || dlib_rebase(__mmu.kspace, &proc->symbols_map, lib) != 0) {
        dlib_clean(proc, lib); // Not a library, some symbols are missing, or no place
        return NULL;
    }

    lib->module = driver_module(lib);
    if (lib->module == NULL || driver_load_pages(lib) != 0) {
        vmsp_unmap(__mmu.kspace, lib->base, lib->length);
        dlib_clean(proc, lib);
        return NULL;
    }
    return lib;
}

int driver_load(const char *name, inode_t *ino)
{
    dlproc_t *proc = __mmu.kspace->proc;
    mtx_lock(&driver_lock);
    if (hmp_get(&proc->libs_map, name, strlen(name)) != NULL) {
        mtx_unlock(&driver_lock);
        errno = EEXIST;
        return -1;
    }
    dlib_t *lib = driver_open(proc, name, ino);
    if (lib != NULL) {
        ll_append(&proc->libs, &lib->node);
        kprintf(KL_MSG, "Loading driver \033[96m%s\033[0m\n", lib->module->name);
        lib->module->setup(); // TODO -- Start a new task to isolate issue !?
    }
    mtx_unlock(&driver_lock);
    errno = lib != NULL ? 0 : ENOEXEC;
    return lib != NULL ? 0 : -1;
}

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

/* Look for another driver which uses the symbols of this one */
static dlib_t *driver_client(dlproc_t *proc, dlib_t *lib)
{
    dlib_t *other;
    dlsym_t *symbol;
    for ll_each(&proc->libs, other, dlib_t, node) {
        if (other == lib)
            continue;
        for ll_each(&other->extern_symbols, symbol, dlsym_t, node) {
            if (symbol->address - lib->base < lib->length)
                return other;
        }
    }
    return NULL;
}

/* Can we remove it? After the teardown, nothing must remain. */
static int driver_check(dlproc_t *proc, dlib_t *lib)
{
    const char *name = lib->module->name;
    dlib_t *client = driver_client(proc, lib);
    if (client != NULL) {
        kprintf(KL_MSG, "The driver %s is used by %s\n", name, client->module->name);
        errno = EBUSY;
        return -1;
    }
    int files = vfs_code_users(lib->base, lib->length);
    if (files > 0) {
        kprintf(KL_MSG, "The driver %s is used by %d file(s)\n", name, files);
        errno = EBUSY;
        return -1;
    }
    if (lib->stopped && irq_code_used(lib->base, lib->length)) {
        kprintf(KL_ERR, "The driver %s still handles interruptions\n", name);
        errno = EBUSY;
        return -1;
    }
    if (lib->stopped && task_code_used(lib->base, lib->length)) {
        kprintf(KL_MSG, "The driver %s still has a task\n", name);
        errno = EBUSY;
        return -1;
    }
    return 0;
}

/* Between the first check and the teardown, a program might have opened one of its
 * devices. Then the driver is stopped but it remains in memory, until we are called
 * again once this file is closed. This one only gives errors, see vfs_rmdev(). */
static int driver_stop(dlproc_t *proc, dlib_t *lib, bool test)
{
    if (lib->module->teardown == NULL) {
        kprintf(KL_MSG, "The driver %s can't be removed\n", lib->module->name);
        errno = ENOTSUP;
        return -1;
    }
    if (driver_check(proc, lib) != 0)
        return -1;
    if (test)
        return 0;
    if (!lib->stopped)
        lib->module->teardown();
    lib->stopped = true;
    return driver_check(proc, lib);
}

/* Remove a driver, given by its own name or the one of its file. With `test`, only
 * tell if that's possible now. It fails with EBUSY when something uses it, and with
 * ENOTSUP if that will never be possible. */
int driver_unload(const char *name, bool test)
{
    dlproc_t *proc = __mmu.kspace->proc;
    dlib_t *lib;
    mtx_lock(&driver_lock);
    for ll_each(&proc->libs, lib, dlib_t, node) {
        if (lib->module != NULL && (strcmp(lib->name, name) == 0 || strcmp(lib->module->name, name) == 0))
            break;
    }
    if (lib == NULL) {
        mtx_unlock(&driver_lock);
        errno = ENOENT;
        return -1;
    }

    // Nobody can mount a file system while we look at it
    mtx_lock(&__vfs_share->mount_lock);
    int ret = driver_stop(proc, lib, test);
    int err = errno;
    mtx_unlock(&__vfs_share->mount_lock);

    if (ret == 0 && !test) {
        kprintf(KL_MSG, "Remove driver \033[96m%s\033[0m\n", lib->module->name);
        ll_remove(&proc->libs, &lib->node);
        vmsp_unmap(__mmu.kspace, lib->base, lib->length);
        dlib_clean(proc, lib);
    }
    mtx_unlock(&driver_lock);
    errno = ret == 0 ? 0 : err;
    return ret;
}

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

long sys_insmod(const char *path)
{
    char *name = strdup_from_user(path, SYS_PATH_MAX);
    if (name == NULL)
        return -1;
    int ret = -1;
    inode_t *ino = vfs_search_ino(__current->fsa, name, __current->user, true);
    if (ino != NULL) {
        const char *base = strrchr(name, '/');
        ret = driver_load(base != NULL ? base + 1 : name, ino);
        int err = errno;
        vfs_close_inode(ino);
        errno = err;
    }
    kfree(name);
    return ret;
}

long sys_rmmod(const char *name, int flags)
{
    if (flags & ~RMMOD_TEST) {
        errno = EINVAL;
        return -1;
    }
    char *copy = strdup_from_user(name, SYS_PATH_MAX);
    if (copy == NULL)
        return -1;
    int ret = driver_unload(copy, flags & RMMOD_TEST);
    kfree(copy);
    return ret;
}
