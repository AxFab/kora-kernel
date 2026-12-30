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

long sys_fstat(const char *path, struct filemeta *meta, int flags)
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

    struct filemeta copy;
    memset(&copy, 0, sizeof(copy));
    copy.ino = ino->no;
    copy.ftype = ino->type;
    copy.size = ino->length;
    copy.ctime = ino->ctime;
    copy.mtime = ino->mtime;
    copy.atime = ino->atime;
    copy.btime = ino->btime;
    vfs_close_inode(ino);
    errno = 0;
    return copy_to_user(meta, &copy, sizeof(copy));
}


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
