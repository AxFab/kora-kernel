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
#include <kernel/tasks.h>
#include <kernel/memory.h>
#include <kernel/vfs.h>
#include <kernel/errno.h>
#include <kernel/signum.h>
#include <kernel/syscalls.h>

#include <kernel/mman.h>
#include <bits/io.h>

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

long sys_open(const char *path, int flags, int mode)
{
    if (vmsp_check_str(__current->vmsp, path, 4096) != 0)
        return -1;

    inode_t *ino = vfs_open(__current->fsa, path, __current->user, mode, flags);
    if (ino == NULL)
        return -1;

    // The options of open (O_RDONLY, O_RDWR...) are not access rights (VM_RD...)
    file_t *file = file_from_inode(ino, vfs_open_access(flags));
    vfs_close_inode(ino); // The file has its own reference
    file->append = flags & O_APPEND;
    int fd = resx_put(__current->fset, RESX_FILE, file, (void *)file_close);
    return fd;
}

long sys_close(int fd)
{
    if (resx_remove(__current->fset, fd) != 0) {
        errno = EBADF;
        return -1;
    }
    return 0;
}

long sys_opendir(const char *path)
{
    if (vmsp_check_str(__current->vmsp, path, 4096) != 0)
        return -1;

    diterator_t *ctx = vfs_opendir(__current->fsa, path, __current->user);
    if (ctx == NULL)
        return -1;
    int fd = resx_put(__current->fset, RESX_DIR, ctx, (void *)vfs_closedir);
    return fd;
}

long sys_readdir(int fd, char *buf, size_t len)
{
    if (vmsp_check(__current->vmsp, buf, len, VM_WR) != 0)
        return -1;

    diterator_t *ctx = resx_open(__current->fset, RESX_DIR, fd, (void *)vfs_sharedir);
    if (ctx == NULL)
        return -1;

    int count = 0;
    char name[256];
    while (len >= sizeof(struct dirent)) {
        inode_t *ino = vfs_readdir(ctx, name, 256);
        if (ino == NULL)
            break;

        struct dirent *entry = (void *)buf;
        strncpy(entry->d_name, name, sizeof(entry->d_name) - 1);
        entry->d_name[sizeof(entry->d_name) - 1] = '\0';
        entry->d_ino = ino->no;
        entry->d_off = 0;
        entry->d_reclen = sizeof(struct dirent);

        buf += sizeof(struct dirent);
        len -= sizeof(struct dirent);
        vfs_close_inode(ino);
        ++count;
    }
    vfs_closedir(ctx);
    errno = 0;
    return count;
}

long sys_seek(int fd, xoff_t *poffset, int whence)
{
    if (vmsp_check(__current->vmsp, poffset, sizeof(xoff_t), VM_RW) != 0)
        return -1;

    xoff_t offset = *poffset; // It might be a page fault, or changed by a thread
    file_t *file = file_use(__current->fset, fd);
    if (file == NULL)
        return -1;

    int ret = 0;
    xoff_t length = file->ino->length;
    if (whence == 1) // SEEK_CUR
        offset = offset > length ? length : offset < -length ? -length : file->off + offset;
    else if (whence == 2) // SEEK_END, it counts backward
        offset = offset < 0 ? length : length - offset;
    else if (whence != 0) // SEEK_SET
        ret = -1;

    if (ret == 0) {
        offset = MIN(length, MAX(0, offset));
        file->off = offset;
    }
    file_release(file);
    if (ret == 0)
        *poffset = offset;
    errno = ret == 0 ? 0 : EINVAL;
    return ret;
}

/* A transfer can be shorter than asked. All the pages of the buffer are loaded
 * before to start, so there is a limit. */
#define IO_LENGTH_MAX (16 * _Mib_)

long sys_read(int fd, char *buf, int len)
{
    if (len < 0) {
        errno = EINVAL;
        return -1;
    }
    len = MIN(len, IO_LENGTH_MAX);
    if (vmsp_check(__current->vmsp, buf, len, VM_WR) != 0)
        return -1;

    file_t *file = file_use(__current->fset, fd);
    if (file == NULL)
        return -1;

    int ret = -1;
    if (file->oflags & VM_RD)
        ret = vfs_read(file->ino, buf, len, file->off, 0);
    else
        errno = EPERM;
    if (ret >= 0)
        file->off += ret;

    int err = errno;
    file_release(file);
    errno = err;
    return ret;
}


long sys_write(int fd, const char *buf, int len)
{
    if (len < 0) {
        errno = EINVAL;
        return -1;
    }
    len = MIN(len, IO_LENGTH_MAX);
    if (vmsp_check(__current->vmsp, buf, len, VM_RD) != 0)
        return -1;

    if (fd == 1 || fd == 2) {
        /* The text of an application might not be terminated */
        kprintf(-1, "Task%d] %.*s\n", __current->pid, len, buf);
    }

    file_t *file = file_use(__current->fset, fd);
    if (file == NULL)
        return -1;

    int ret = -1;
    if (file->append)
        file->off = file->ino->length;
    if (file->oflags & VM_WR)
        ret = vfs_write(file->ino, buf, len, file->off, 0);
    else
        errno = EPERM;
    if (ret > 0)
        file->off += ret;

    int err = errno;
    file_release(file);
    if (ret < 0 && err == EPIPE) {
        // Most of the programs don't look at the result, and would never end
        splock_lock(&__scheduler.lock);
        task_raise_thread(__current, SIGPIPE);
        splock_unlock(&__scheduler.lock);
    }
    errno = err;
    return ret;
}

long sys_access(const char *path, int flags)
{
    if (vmsp_check_str(__current->vmsp, path, 4096) != 0)
        return -1;

    inode_t *ino = vfs_search_ino(__current->fsa, path, __current->user, true);
    if (ino == NULL)
        return -1;

    int ret = vfs_access(ino, __current->user, flags & VM_RWX);
    vfs_close_inode(ino);
    return ret;
}

/* Give another descriptor to a file, `F_DUP2FD` replaces the one which exists */
static long sys_dup(int fd, int cmd, long param)
{
    if (param < 0 || param >= RESX_MAX) {
        errno = cmd == F_DUP2FD ? EBADF : EINVAL;
        return -1;
    }
    if (cmd == F_DUP2FD && fd == param)
        return fd;
    file_t *file = resx_open(__current->fset, RESX_FILE, fd, (void *)file_open);
    if (file == NULL)
        return -1;
    if (cmd == F_DUP2FD)
        return resx_put_at(__current->fset, param, RESX_FILE, file, (void *)file_close);
    return resx_put_from(__current->fset, param, RESX_FILE, file, (void *)file_close);
}

long sys_ioctl(int fd, int cmd, void **args)
{
    file_t *file = file_use(__current->fset, fd);
    if (file == NULL)
        return -1;

    // Drivers read only the first parameter, given by value
    int ret = -1;
    if (vmsp_check(__current->vmsp, args, sizeof(void *), VM_RD) == 0) {
        if (cmd == F_DUPFD || cmd == F_DUP2FD)
            ret = sys_dup(fd, cmd, (long)args[0]);
        else
            ret = vfs_ioctl(file->ino, cmd, args);
    }

    int err = errno;
    file_release(file);
    errno = err;
    return ret;
}
