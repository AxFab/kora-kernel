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
#include <kernel/syscalls.h>

#include <kernel/mman.h>
#include <bits/io.h>

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

/* Replace several strings of the application by copies. Some might be NULL. */
static int strings_from_user(const char **strings, int count)
{
    for (int i = 0; i < count; ++i) {
        if (strings[i] == NULL)
            continue;
        strings[i] = strdup_from_user(strings[i], SYS_PATH_MAX);
        if (strings[i] == NULL) {
            int err = errno;
            while (i-- > 0) {
                if (strings[i] != NULL)
                    kfree((void *)strings[i]);
            }
            errno = err;
            return -1;
        }
    }
    return 0;
}

static int strings_free(const char **strings, int count, int ret)
{
    int err = errno;
    for (int i = 0; i < count; ++i) {
        if (strings[i] != NULL)
            kfree((void *)strings[i]);
    }
    errno = err;
    return ret;
}

/* Give the properties of a file, its reference is released */
static long stat_inode(inode_t *ino, struct filemeta *meta, int flags)
{
    struct filemeta copy;
    memset(&copy, 0, sizeof(copy));
    copy.ino = ino->no;
    copy.dev = ino->dev->no;
    copy.ftype = ino->type;
    copy.size = ino->length;
    copy.ctime = ino->ctime;
    copy.mtime = ino->mtime;
    copy.atime = ino->atime;
    copy.btime = ino->btime;
    copy.mode = ino->mode & 07777;
    copy.links = MAX(1, ino->links);
    vfs_close_inode(ino);
    errno = 0;
    return copy_to_user(meta, &copy, flags & STAT_FULL ? sizeof(copy) : offsetof(struct filemeta, mode));
}

long sys_fstat(const char *path, struct filemeta *meta, int flags)
{
    const char *name = strdup_from_user(path, SYS_PATH_MAX);
    if (name == NULL)
        return -1;

    inode_t *ino = vfs_search_ino(__current->fsa, name, __current->user, flags & STAT_FOLLOW);
    if (strings_free(&name, 1, ino != NULL ? 0 : -1) != 0)
        return -1;
    return stat_inode(ino, meta, flags);
}

/* Same thing for a file, or a directory, which is already open */
long sys_fdstat(int fd, struct filemeta *meta, int flags)
{
    file_t *file = file_use(__current->fset, fd);
    if (file != NULL) {
        inode_t *ino = vfs_open_inode(file->ino);
        file_release(file);
        return stat_inode(ino, meta, flags);
    }

    diterator_t *dir = resx_open(__current->fset, RESX_DIR, fd, (void *)vfs_sharedir);
    if (dir == NULL)
        return -1;
    inode_t *ino = vfs_inodeofdir(dir);
    vfs_closedir(dir);
    return stat_inode(ino, meta, flags);
}

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

/* Copy two paths of the application, both are needed */
static int paths_from_user(const char **paths)
{
    if (paths[0] == NULL || paths[1] == NULL) {
        errno = EFAULT;
        return -1;
    }
    return strings_from_user(paths, 2);
}

long sys_mkdir(const char *path, int mode)
{
    const char *name = strdup_from_user(path, SYS_PATH_MAX);
    if (name == NULL)
        return -1;
    int ret = vfs_mkdir(__current->fsa, name, __current->user, mode);
    return strings_free(&name, 1, ret);
}

long sys_rmdir(const char *path)
{
    const char *name = strdup_from_user(path, SYS_PATH_MAX);
    if (name == NULL)
        return -1;
    int ret = vfs_rmdir(__current->fsa, name, __current->user);
    return strings_free(&name, 1, ret);
}

long sys_unlink(const char *path)
{
    const char *name = strdup_from_user(path, SYS_PATH_MAX);
    if (name == NULL)
        return -1;
    int ret = vfs_unlink(__current->fsa, name, __current->user);
    return strings_free(&name, 1, ret);
}

long sys_rename(const char *path, const char *dest)
{
    const char *args[] = { path, dest };
    if (paths_from_user(args) != 0)
        return -1;
    int ret = vfs_rename(__current->fsa, args[0], args[1], __current->user);
    return strings_free(args, 2, ret);
}

/* Give another name to a file */
long sys_link(const char *path, const char *name)
{
    const char *args[] = { path, name };
    if (paths_from_user(args) != 0)
        return -1;
    int ret = vfs_link(__current->fsa, args[1], __current->user, args[0]);
    return strings_free(args, 2, ret);
}

/* The target is only a text, nothing has to be there */
long sys_symlink(const char *target, const char *name)
{
    const char *args[] = { target, name };
    if (paths_from_user(args) != 0)
        return -1;
    int ret = -1;
    if (args[0][0] == '\0')
        errno = ENOENT;
    else
        ret = vfs_symlink(__current->fsa, args[1], __current->user, args[0]);
    return strings_free(args, 2, ret);
}

/* Copy the target of a symbolic link, without any zero at the end. It's cut when
 * the buffer is too small. */
long sys_readlink(const char *path, char *buf, size_t len)
{
    if (len == 0) {
        errno = EINVAL;
        return -1;
    }
    const char *name = strdup_from_user(path, SYS_PATH_MAX);
    if (name == NULL)
        return -1;
    char *target = kalloc(PAGE_SIZE);
    int ret = vfs_readlink(__current->fsa, name, __current->user, target, PAGE_SIZE);
    if (ret > 0) {
        ret = MIN((size_t)ret, len);
        if (copy_to_user(buf, target, ret) != 0)
            ret = -1;
    }
    strings_free((const char **)&target, 1, 0);
    return strings_free(&name, 1, ret);
}

/* Change some of the times of a file (FT_ACCESSED, FT_MODIFIED), now without `ptime` */
long sys_utimes(const char *path, const xtime_t *ptime, int flags)
{
    xtime_t time = xtime_read(XTIME_CLOCK);
    if (ptime != NULL && copy_from_user(&time, ptime, sizeof(time)) != 0)
        return -1;
    if (flags == 0 || (flags & ~(FT_ACCESSED | FT_MODIFIED)) != 0 || time < 0) {
        errno = EINVAL;
        return -1;
    }
    const char *name = strdup_from_user(path, SYS_PATH_MAX);
    if (name == NULL)
        return -1;
    int ret = vfs_utimes(__current->fsa, name, __current->user, time, flags);
    return strings_free(&name, 1, ret);
}

long sys_chmod(const char *path, int mode)
{
    const char *name = strdup_from_user(path, SYS_PATH_MAX);
    if (name == NULL)
        return -1;
    int ret = vfs_chmod(__current->fsa, name, __current->user, mode & 07777);
    return strings_free(&name, 1, ret);
}

static int truncate_inode(inode_t *ino, xoff_t length)
{
    if (ino->type == FL_DIR)
        errno = EISDIR;
    else if (ino->type != FL_REG)
        errno = EINVAL;
    else if (vfs_access(ino, __current->user, VM_WR) != 0)
        errno = EACCES;
    else if (ino->dev->flags & FD_RDONLY)
        errno = EROFS;
    else
        return vfs_truncate(ino, length);
    return -1;
}

/* The length has 64 bits, that's why it's given by address as for sys_seek() */
static int truncate_length(xoff_t *length, const xoff_t *plength)
{
    if (copy_from_user(length, plength, sizeof(xoff_t)) != 0)
        return -1;
    if (*length < 0) {
        errno = EINVAL;
        return -1;
    }
    return 0;
}

/* The file must be open for writing, its current rights don't matter */
long sys_ftruncate(int fd, const xoff_t *plength)
{
    xoff_t length;
    if (truncate_length(&length, plength) != 0)
        return -1;
    file_t *file = file_use(__current->fset, fd);
    if (file == NULL)
        return -1;
    int ret = -1;
    if (file->ino->type != FL_REG || (file->oflags & VM_WR) == 0)
        errno = EINVAL;
    else
        ret = vfs_truncate(file->ino, length);
    int err = errno;
    file_release(file);
    errno = err;
    return ret;
}

long sys_truncate(const char *path, const xoff_t *plength)
{
    xoff_t length;
    if (truncate_length(&length, plength) != 0)
        return -1;
    const char *name = strdup_from_user(path, SYS_PATH_MAX);
    if (name == NULL)
        return -1;

    int ret = -1;
    inode_t *ino = vfs_search_ino(__current->fsa, name, __current->user, true);
    if (ino != NULL) {
        ret = truncate_inode(ino, length);
        int err = errno;
        vfs_close_inode(ino);
        errno = err;
    }
    return strings_free(&name, 1, ret);
}

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

// #define SYS_WINDOW  18

long sys_pipe(int *fds, int flags)
{
    if (check_user(fds, 2 * sizeof(int), VM_WR) != 0)
        return -1;

    if (page_require(1) != 0)
        return -1;
    inode_t *ino = vfs_pipe();
    if (ino == NULL)
        return -1;

    int oflags = flags & (O_DIRECT);

    // Parse oflags (flags)
    file_t *reader = file_from_inode(ino, VM_RD | oflags);
    file_t *writer = file_from_inode(ino, VM_WR | oflags);
    vfs_close_inode(ino);

    int rd = resx_put(__current->fset, RESX_FILE, reader, (void *)file_close);
    int wr = resx_put(__current->fset, RESX_FILE, writer, (void *)file_close);
    if (rd < 0 || wr < 0) {
        if (rd >= 0)
            resx_remove(__current->fset, rd);
        errno = EMFILE;
        return -1;
    }
    int pair[] = { rd, wr };
    if (copy_to_user(fds, pair, sizeof(pair)) != 0) {
        int err = errno;
        resx_remove(__current->fset, rd);
        resx_remove(__current->fset, wr);
        errno = err;
        return -1;
    }
    return 0;
}

int sys_mount(const char *device, const char *dir, const char *fstype, const char *options, int flags)
{
    const char *args[] = { device, dir, fstype, options };
    if (dir == NULL || fstype == NULL) {
        errno = EFAULT;
        return -1;
    }
    if (strings_from_user(args, 4) != 0)
        return -1;

    int ret = vfs_mount(__current->fsa, args[0], args[2], args[1], NULL, args[3] ? args[3] : "");
    return strings_free(args, 4, ret);
}

/* There is no option yet */
long sys_umount(const char *path, int flags)
{
    if (flags != 0) {
        errno = EINVAL;
        return -1;
    }
    const char *name = strdup_from_user(path, SYS_PATH_MAX);
    if (name == NULL)
        return -1;
    int ret = vfs_umount(__current->fsa, name, __current->user, 0);
    return strings_free(&name, 1, ret);
}

static int format_device(const char *device, const char *fstype, const char *options)
{
    inode_t* blk = vfs_search_ino(__current->fsa, device, NULL, true);
    if (blk == NULL)
        return -1; // "Unable to find the device\n"

    if (blk->type != FL_BLK && blk->type != FL_REG) {
        // "We can only format block devices\n";
        vfs_close_inode(blk);
        errno = ENOTBLK;
        return -1;
    }

    int ret = vfs_format(fstype, blk, options ? options : "");
    int err = errno;
    vfs_close_inode(blk);
    errno = err;
    return ret;
}

int sys_mkfs(const char *device, const char *fstype, const char *options, int flags)
{
    const char *args[] = { device, fstype, options };
    if (device == NULL || fstype == NULL) {
        errno = EFAULT;
        return -1;
    }
    if (strings_from_user(args, 3) != 0)
        return -1;
    int ret = format_device(args[0], args[1], args[2]);
    return strings_free(args, 3, ret);
}
