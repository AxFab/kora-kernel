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

long sys_fstat(const char *path, struct filemeta *meta, int flags)
{
    if (vmsp_check_str(__current->vmsp, path, 4096) != 0)
        return -1;
    if (vmsp_check(__current->vmsp, meta, sizeof(struct filemeta), VM_WR) != 0)
        return -1;

    inode_t *ino = vfs_search_ino(__current->fsa, path, __current->user, true);
    if (ino == NULL)
        return -1;

    meta->ino = ino->no;
    meta->ftype = ino->type;
    meta->size = ino->length;
    meta->ctime = ino->ctime;
    meta->mtime = ino->mtime;
    meta->atime = ino->atime;
    meta->btime = ino->btime;
    vfs_close_inode(ino);
    errno = 0;
    return 0;
}


// #define SYS_WINDOW  18

long sys_pipe(int *fds, int flags)
{
    if (vmsp_check(__current->vmsp, fds, 2 * sizeof(int), VM_WR) != 0)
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
    fds[0] = rd;
    fds[1] = wr;
    return 0;
}

int sys_mount(const char *device, const char *dir, const char *fstype, const char *options, int flags)
{
    if (device && vmsp_check_str(__current->vmsp, device, 4096) != 0)
        return -1;
    if (vmsp_check_str(__current->vmsp, dir, 4096) != 0)
        return -1;
    if (vmsp_check_str(__current->vmsp, fstype, 4096) != 0)
        return -1;
    if (options && vmsp_check_str(__current->vmsp, options, 4096) != 0)
        return -1;

    int ret = vfs_mount(__current->fsa, device, fstype, dir, NULL, options ? options : "");
    return ret;
}

int sys_mkfs(const char *device, const char *fstype, const char *options, int flags)
{
    if (vmsp_check_str(__current->vmsp, device, 4096) != 0)
        return -1;
    if (vmsp_check_str(__current->vmsp, fstype, 4096) != 0)
        return -1;
    if (options && vmsp_check_str(__current->vmsp, options, 4096) != 0)
        return -1;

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
