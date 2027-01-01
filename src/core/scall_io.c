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
#include <kernel/seat.h>
#include <kernel/syscalls.h>

#include <kernel/mman.h>
#include <bits/io.h>

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

long sys_open(const char *path, int flags, int mode)
{
    char *name = strdup_from_user(path, SYS_PATH_MAX);
    if (name == NULL)
        return -1;

    inode_t *ino = vfs_open(__current->fsa, name, __current->user, mode, flags);
    int err = errno;
    kfree(name);
    errno = err;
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
    char *name = strdup_from_user(path, SYS_PATH_MAX);
    if (name == NULL)
        return -1;

    diterator_t *ctx = vfs_opendir(__current->fsa, name, __current->user);
    int err = errno;
    kfree(name);
    errno = err;
    if (ctx == NULL)
        return -1;
    int fd = resx_put(__current->fset, RESX_DIR, ctx, (void *)vfs_closedir);
    return fd;
}

long sys_readdir(int fd, char *buf, size_t len)
{
    if (check_user(buf, len, VM_WR) != 0)
        return -1;

    diterator_t *ctx = resx_open(__current->fset, RESX_DIR, fd, (void *)vfs_sharedir);
    if (ctx == NULL)
        return -1;

    int count = 0;
    int err = 0;
    char name[256];
    struct dirent *entry = kalloc(sizeof(struct dirent));
    while (len >= sizeof(struct dirent)) {
        inode_t *ino = vfs_readdir(ctx, name, 256);
        if (ino == NULL)
            break;

        memset(entry, 0, sizeof(struct dirent));
        strncpy(entry->d_name, name, sizeof(entry->d_name) - 1);
        entry->d_ino = ino->no;
        entry->d_off = 0;
        entry->d_reclen = sizeof(struct dirent);
        vfs_close_inode(ino);
        if (copy_to_user(buf, entry, sizeof(struct dirent)) != 0) {
            err = errno;
            break;
        }

        buf += sizeof(struct dirent);
        len -= sizeof(struct dirent);
        ++count;
    }
    kfree(entry);
    vfs_closedir(ctx);
    errno = err;
    return err == 0 ? count : -1;
}

long sys_seek(int fd, xoff_t *poffset, int whence)
{
    xoff_t offset;
    if (check_user(poffset, sizeof(xoff_t), VM_RW) != 0 || copy_from_user(&offset, poffset, sizeof(xoff_t)) != 0)
        return -1;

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
    if (ret != 0) {
        errno = EINVAL;
        return -1;
    }
    if (copy_to_user(poffset, &offset, sizeof(xoff_t)) != 0)
        return -1;
    errno = 0;
    return 0;
}

/* A transfer can be shorter than asked, and a signal can't stop it on a disk */
#define IO_LENGTH_MAX (16 * _Mib_)

/* Read a file for the application. When its driver can't write there by itself, it
 * uses a buffer of the kernel and gives at most a page. */
static int file_read(inode_t *ino, char *buf, size_t len, xoff_t off)
{
    if (ino->fops == NULL || ino->fops->user)
        return vfs_read(ino, buf, len, off, IO_USER);

    len = MIN(len, PAGE_SIZE);
    char *copy = kalloc(MAX(len, 1));
    int ret = vfs_read(ino, copy, len, off, 0);
    int err = errno;
    if (ret > 0 && copy_to_user(buf, copy, ret) != 0) {
        err = errno;
        ret = -1;
    }
    kfree(copy);
    errno = err;
    return ret;
}

static int file_write(inode_t *ino, const char *buf, size_t len, xoff_t off)
{
    if (ino->fops == NULL || ino->fops->user)
        return vfs_write(ino, buf, len, off, IO_USER);

    char *copy = kalloc(MAX(MIN(len, PAGE_SIZE), 1));
    int bytes = 0;
    int ret, err = 0;
    do {
        size_t cap = MIN(len, PAGE_SIZE);
        ret = copy_from_user(copy, &buf[bytes], cap);
        if (ret == 0)
            ret = vfs_write(ino, copy, cap, off + bytes, 0);
        if (ret < 0) {
            err = errno;
            break;
        }
        bytes += ret;
        len -= ret;
        if ((size_t)ret < cap)
            break;
    } while (len > 0);
    kfree(copy);
    errno = bytes > 0 ? 0 : err;
    return bytes > 0 ? bytes : ret;
}

long sys_read(int fd, char *buf, int len)
{
    if (len < 0) {
        errno = EINVAL;
        return -1;
    }
    len = MIN(len, IO_LENGTH_MAX);
    if (check_user(buf, len, VM_WR) != 0)
        return -1;

    file_t *file = file_use(__current->fset, fd);
    if (file == NULL)
        return -1;

    int ret = -1;
    if (file->oflags & VM_RD)
        ret = file_read(file->ino, buf, len, file->off);
    else
        errno = EPERM;
    if (ret >= 0)
        file->off += ret;

    int err = errno;
    file_release(file);
    errno = err;
    return ret;
}

/* Show on the log of the kernel what a program prints */
static void log_write(const char *buf, size_t len)
{
    len = MIN(len, PAGE_SIZE - 1);
    char *copy = kalloc(len + 1); // The text might not be terminated
    if (copy_from_user(copy, buf, len) == 0)
        kprintf(-1, "Task%d] %s\n", __current->pid, copy);
    kfree(copy);
}

long sys_write(int fd, const char *buf, int len)
{
    if (len < 0) {
        errno = EINVAL;
        return -1;
    }
    len = MIN(len, IO_LENGTH_MAX);
    if (check_user(buf, len, VM_RD) != 0)
        return -1;

    if (fd == 1 || fd == 2)
        log_write(buf, len);

    file_t *file = file_use(__current->fset, fd);
    if (file == NULL)
        return -1;

    int ret = -1;
    if (file->append)
        file->off = file->ino->length;
    if (file->oflags & VM_WR)
        ret = file_write(file->ino, buf, len, file->off);
    else
        errno = EPERM;
    if (ret > 0)
        file->off += ret;

    int err = errno;
    file_release(file);
    if (ret < 0 && err == EPIPE) {
        // Most of the programs don't look at the result, and would never end
        splock_lock(&__scheduler.lock);
        task_raise_thread(__current, SIGPIPE, NULL);
        splock_unlock(&__scheduler.lock);
    }
    errno = err;
    return ret;
}

long sys_access(const char *path, int flags)
{
    char *name = strdup_from_user(path, SYS_PATH_MAX);
    if (name == NULL)
        return -1;

    inode_t *ino = vfs_search_ino(__current->fsa, name, __current->user, true);
    int err = errno;
    kfree(name);
    errno = err;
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

    // The commands have one parameter given by value, only SEAT_DAMAGE has two
    int ret = -1;
    void *params[2] = { NULL, NULL };
    if (copy_from_user(params, args, cmd == SEAT_DAMAGE ? sizeof(params) : sizeof(void *)) == 0) {
        if (cmd == F_DUPFD || cmd == F_DUP2FD)
            ret = sys_dup(fd, cmd, (long)params[0]);
        else
            ret = vfs_ioctl(file->ino, cmd, params);
    }

    int err = errno;
    file_release(file);
    errno = err;
    return ret;
}
