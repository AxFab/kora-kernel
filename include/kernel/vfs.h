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
#ifndef _KERNEL_VFS_H
#define _KERNEL_VFS_H 1

#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <kernel/stdc.h>
#include <kora/splock.h>
#include <kora/bbtree.h>
#include <kora/llist.h>
#include <kora/hmap.h>
#include <kora/mcrs.h>
#include <bits/atomic.h>
#include <kernel/threads.h>

// On macOS, int64_t is always a long long
#if defined __LP64 && !defined __APPLE__
#define XOFF_F "%ld"
#define XOFF_FX "lx"
#else
#define XOFF_F "%lld"
#define XOFF_FX "llx"
#endif

typedef struct fs_anchor fs_anchor_t;
typedef struct vfs_share vfs_share_t;
typedef struct inode inode_t;
typedef struct device device_t;
typedef struct fl_ops fl_ops_t;
typedef struct ino_ops ino_ops_t;
typedef struct fnode fnode_t;
typedef struct path path_t;
typedef enum ftype ftype_t;
typedef struct diterator diterator_t;
typedef enum fnode_status fnode_status_t;
typedef struct fsreg fsreg_t;
typedef struct user user_t;

typedef struct bio bio_t;
typedef struct bio_queue bio_queue_t;

typedef void (*bio_submit_fn)(inode_t *dev, bio_t *bio);
typedef int (*pio_rw_fn)(inode_t *dev, char *buf, size_t len, xoff_t off);


typedef inode_t *(*fsmount_t)(inode_t *dev, const char *options);
typedef int (*fsformat_t)(inode_t *dev, const char *options);

enum ftype {
    FL_INVAL = 0,
    FL_REG,  /* Regular file (FS) */
    FL_BLK,  /* Block device */
    FL_PIPE,  /* Pipe */
    FL_CHR,  /* Char device */
    FL_NET,  /* Network interface */
    FL_SOCK,  /* Network socket */
    FL_LNK,  /* Symbolic link (FS) */
    FL_FRM,  /* Video stream */
    FL_DIR,  /* Directory (FS) */
    // FL_INFO,  /* Information file
    // FL_SFC,  /* Application surface */
    // FL_VOL,  /* File system volume */
    // FL_TTY,  /* Terminal (Virtual) */
    // FL_WIN,  /* Window (Virtual) */
};

enum {
    IO_OPEN = (1 << 0), // on open allow to open existing file
    IO_CREAT = (1 << 1), // on open allow to create the file

    IO_NOBLOCK = (1 << 2), // read or write should not block
    IO_ATOMIC = (1 << 3), // complete operation or nothing
    IO_USER = (1 << 4), // the buffer is on the application, use io_copy_in() and io_copy_out()

    FD_RDONLY = (1 << 5),
};

/* Command of ioctl for a disk: its partition table has changed (same value as Linux) */
#define BLKRRPART 0x125F

enum {
    FT_CREATED = 1,
    FT_MODIFIED = 2,
    FT_ACCESSED = 4,
    FT_BIRTH = 8,
};

struct inode {
    unsigned no;
    int mode;
    ftype_t type;

    size_t lba;
    xoff_t length;
    // User / Group or ACL
    xtime_t ctime;
    xtime_t atime;
    xtime_t mtime;
    xtime_t btime;

    const ino_ops_t *ops;
    const fl_ops_t *fops;
    device_t *dev;
    void *drv_data;
    void *fl_data;
    int links;

    splock_t lock;
    atomic_int rcu;
    bbnode_t bnode;
};

struct device {
    int no;
    int flags;
    char *devname;
    char *devclass;
    char *model;
    char *vendor;
    uint8_t uuid[16];

    splock_t lock;
    bbtree_t btree;

    atomic_int rcu;
    size_t block;
    atomic_int removed; /* See vfs_rmdev() */
    const ino_ops_t *ops; /* Of its first inode, they tell which driver it belongs to */
    inode_t *underlying; /* The device of a volume, or the disk of a partition */
    llnode_t node;
    mtx_t dual_lock;
};

struct vfs_share
{
    splock_t lock;
    atomic_int rcu;
    llhead_t dev_list;
    llhead_t mnt_list;
    mtx_t mount_lock; // Held to mount or format a device
    atomic_int dev_no;
    hmap_t fs_hmap;
    fs_anchor_t *fsanchor;

    splock_t fnode_lock;
    llhead_t fnode_llru;
    atomic_int inode_refs; // Total of the inodes `rcu`
    fnode_t *root;
};

struct fs_anchor {
    fnode_t *root;
    fnode_t *pwd;
    splock_t lock; // Protects both nodes
    int umask;
    atomic_int rcu;
};


struct fsreg
{
    char name[16];
    fsmount_t mount;
    fsformat_t format;
};

enum fnode_status
{
    FN_EMPTY = 0,
    FN_NOENTRY,
    FN_OK,
};




struct ino_ops {
    inode_t *(*open)(inode_t *ino); /* Gives another inode for each open of a device */
    inode_t *(*lookup)(inode_t *dir, const char *name, void *acl);
    inode_t *(*create)(inode_t *dir, const char *name, void *acl, int mode);
    void (*close)(inode_t *ino);
    int (*unlink)(inode_t *dir, const char *name);
    int (*link)(inode_t *dir, const char *name, inode_t *ino);

    int (*read)(inode_t *ino, char *buf, size_t len, xoff_t off, int flags);
    int (*write)(inode_t *dir, const char *buf, size_t len, xoff_t off, int flags);

    void *(*opendir)(inode_t *dir);
    inode_t *(*readdir)(inode_t *dir, char *name, void *iterator);
    void (*closedir)(inode_t *dir, void *);

    inode_t *(*mkdir)(inode_t *ino, const char *name, int mode, void *acl);
    int (*rmdir)(inode_t *ino, const char *name);

    inode_t *(*symlink)(inode_t *dir, const char *name, void *acl, const char *link);
    int (*readlink)(inode_t *ino, char *buf, int len);

    int(*truncate)(inode_t *ino, xoff_t length);

    page_t (*fetch)(inode_t *ino, xoff_t off, bool blocking);
    int (*release)(inode_t *ino, xoff_t off, page_t pg, bool dirty);
    void (*submit)(inode_t *dev, bio_t *bio);

    int (*ioctl)(inode_t *ino, int cmd, void **params);

    int (*chmod)(inode_t *ino, int mode);
    int (*chown)(inode_t *ino, void *acl);
    int (*utimes)(inode_t *ino, xtime_t time, int flags);

    int (*rename)(inode_t* dir_src, const char* name_src, inode_t* dir_dst, const char* name_dst);
};

struct fl_ops {
    int (*read)(inode_t *ino, char *buf, size_t len, xoff_t, int flags);
    int (*write)(inode_t *dir, const char *buf, size_t len, xoff_t, int flags);

    void(*usage)(inode_t *ino, int flgas, int use);
    // int (*fcntl)(inode_t *ino, int cmd, void **args);
    void(*destroy)(inode_t *ino);

    /* The operations handle IO_USER. The others only receive buffers of the kernel,
     * sys_read() and sys_write() do a copy: at most a page for each call. */
    bool user;
};



extern vfs_share_t *__vfs_share;


// -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-
// INODE SYSCALLS
/* Access rights (VM_RD, VM_WR) required by the options of open (O_RDONLY...) */
int vfs_open_access(int options);
inode_t *vfs_open(fs_anchor_t *fsanchor, const char *name, user_t *user, int mode, int flags);
inode_t *vfs_pipe();
int vfs_read(inode_t *ino, char *buf, size_t size, xoff_t off, int flags);
int vfs_write(inode_t *ino, const char *buf, size_t size, xoff_t off, int flags);
int vfs_truncate(inode_t *ino, xoff_t off);
int vfs_ioctl(inode_t *ino, int cmd, void **args);
int io_copy_in(void *dst, const char *buf, size_t len, int flags);
int io_copy_out(char *buf, const void *src, size_t len, int flags);
int vfs_access(inode_t *ino, user_t *user, int flags);
inode_t *vfs_open_inode(inode_t *ino);
void vfs_close_inode(inode_t *ino);
// void vfs_stat(inode_t *ino, um_stat_t *stat);


// -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-
// FS SYSCALLS
int vfs_mkdir(fs_anchor_t *fsanchor, const char *name, user_t *user, int mode);
int vfs_rmdir(fs_anchor_t *fsanchor, const char *name, user_t *user);
int vfs_link(fs_anchor_t *fsanchor, const char *name, user_t *user, const char *path);
int vfs_unlink(fs_anchor_t *fsanchor, const char *name, user_t *user);
int vfs_symlink(fs_anchor_t *fsanchor, const char *name, user_t *user, const char *path);
int vfs_rename(fs_anchor_t *fsanchor, const char *src, const char *dest, user_t* user);
int vfs_chmod(fs_anchor_t *fsanchor, const char *name, user_t *user, int mode);
int vfs_chown(fs_anchor_t *fsanchor, const char *name, user_t *user, user_t *nacl);
int vfs_utimes(fs_anchor_t *fsanchor, const char *name, user_t *user, xtime_t time, int flags);
int vfs_readlink(fs_anchor_t *fsanchor, const char *name, user_t *user, char *buf, int len);
int vfs_readpath(fs_anchor_t *fsanchor, const char *name, user_t *user, char *buf, int len, bool relative);
int vfs_chdir(fs_anchor_t *fsanchor, const char *path, user_t *user, bool root);


// -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-
// VOLUME SYSCALLS
int vfs_format(const char *name, inode_t *dev, const char *options);
bool vfs_is_volume(inode_t *dev);
int vfs_rescan(inode_t *disk);
int vfs_rescan_locked(inode_t *disk);
int vfs_shutdown(void);
int vfs_mount(fs_anchor_t *fsanchor, const char *dev, const char *fstype, const char *path, user_t *user, const char *options);
int vfs_umount(fs_anchor_t *fsanchor, const char *path, user_t *user, int flags);


// -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-
// DIRECTORY SYSCALLS
diterator_t *vfs_opendir(fs_anchor_t *fsanchor, const char *name, user_t *user);
inode_t *vfs_readdir(diterator_t *it, char *buf, int len);
diterator_t *vfs_sharedir(diterator_t *it);
inode_t *vfs_inodeofdir(diterator_t *it);
int vfs_closedir(diterator_t *it);



// -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-
// DRIVERS ROUTINES
int vfs_mkdev(inode_t *ino, const char *name);
int vfs_rmdev(const char *name);
void vfs_addfs(const char *name, fsmount_t mount, fsformat_t format);
void vfs_rmfs(const char *name);
int vfs_code_users(size_t start, size_t length);
inode_t *vfs_disk_of(device_t *dev);
bool vfs_is_removed(inode_t *ino);
char *vfs_inokey(inode_t *ino, char *buf);
inode_t *vfs_inode(unsigned no, ftype_t type, device_t *dev, const ino_ops_t *ops);








// -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-
// -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-



// Complexe structure that handle file tree
// Is private as data must be protected
// The state of this node is tricky
//
// Parent node is staded once, can only be set back to NULL while holing parent mutex
// Name is fixed
// Inode and mode change by paire while holding mutex
// RCU and LRU is sinple to understand
// MOUNTED is set as creation, or edited with parent mutex, same as child nodes
struct fnode
{
    fnode_t *parent;
    char name[256];
    inode_t *ino;
    atomic_int rcu;
    llnode_t nlru;
    fnode_status_t mode;
    mtx_t mtx;
    bool is_mount;

    splock_t lock;
    llhead_t mnt;
    llnode_t nmt;

    llhead_t clist;
    llnode_t cnode;

    hmap_t map;
};


// For map/unmap
size_t vfs_fetch_page(inode_t *ino, xoff_t off, bool blocking);
int vfs_release_page(inode_t *ino, xoff_t off, size_t pg, bool dirty);



void vfs_usage(inode_t *ino, int access, int count);

#define VFS_FORCE (1 << 30) /* Unmount even if some nodes are used, at the shutdown */
int vfs_umount_at(fnode_t *node, user_t *user, int flags);

// // int vfs_stat(inode_t *ino, xstat_t *stat);
int vfs_readsymlink(inode_t *ino, char *buf, int len);

// size_t vfs_fetch_page(inode_t *ino, xoff_t off);
// int vfs_release_page(inode_t *ino, xoff_t off, size_t page, bool dirty);

void vfs_resolve(fnode_t *node, inode_t *ino);
inode_t *vfs_inodeof(fnode_t *node);
fnode_t *vfs_parentof(fnode_t *node);

fnode_t *vfs_search(fs_anchor_t *fsanchor, const char *pathname, user_t *user, bool resolve, bool follow);
inode_t *vfs_search_ino(fs_anchor_t *fsanchor, const char *pathname, user_t *user, bool follow);

void vfs_scavenge(int max);
int vfs_fnode_bellow(fnode_t *root, fnode_t *dir);


// Generic
fs_anchor_t *vfs_init();
fs_anchor_t *vfs_open_vfs(fs_anchor_t *fsanchor);
fs_anchor_t *vfs_clone_vfs(fs_anchor_t *fsanchor);
void vfs_close_vfs(fs_anchor_t *fsanchor);
int vfs_sweep(fs_anchor_t *fsanchor);

// fnode_t *vfs_mknod(fnode_t *parent, const char *name, int devno);
// fnode_t *vfs_mkfifo(fnode_t *parent, const char *name);
// void vfs_usage(inode_t *ino, int access, int count);


// For kernel
int vfs_lookup(fnode_t *node);
fnode_t *vfs_open_fnode(fnode_t *node);
void vfs_close_fnode(fnode_t *node);


// Internal
fnode_t *vfs_fsnode_from(fnode_t *parent, const char *name);

// int block_read(inode_t *ino, char *buf, size_t len, xoff_t off, int flags);
// int block_write(inode_t *ino, const char *buf, size_t len, xoff_t off, int flags);

/* Devices on `/dev` */
int devfs_register(inode_t *ino, const char *name);
int devfs_unregister(const char *name);
void devfs_remove_parts(inode_t *disk);
bool devfs_parts_used(inode_t *disk);
int devfs_name_of(inode_t *ino, char *buf);

int vfs_early_mount(inode_t *ino, const char *name);

inode_t *tar_mount(void *base, size_t length, const char *name);

/* Forget some pages of the cache, returns how many */
int block_scavenge(int max);
page_t block_fetch(inode_t *ino, xoff_t off, bool blocking);
int block_release(inode_t *ino, xoff_t off, page_t pg, bool dirty);



/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

#define BIO_READ 1
#define BIO_WRITE 2

struct bio {
    inode_t *dev;
    mtx_t lock;
    cnd_t done;
    int err;
    int op;
    page_t phys;
    xoff_t lba;
    size_t nsectors; // ALWAYS EQUALS TO PAGE_SIZE FOR NOW
    // xtime_t exp;
    bbnode_t bnode;
    llnode_t lnode;
};

void bio_deamon(inode_t *dev);
bio_t *bio_alloc(inode_t *dev, int op, page_t phys, xoff_t lba, size_t size);
void bio_free(bio_t *bio);
void bio_submit(bio_t *bio);
int bio_wait(bio_t *bio);
void bio_complete(bio_t *bio, int err);


/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */


struct bkmap {
    size_t off;
    size_t len;
    void *map;
};

static inline void *bkmap(struct bkmap *bm, size_t blkno, size_t blksize, size_t size, void *dev, int flg)
{
    assert(POW2(blksize));
    if (size == 0)
        size = blksize;
    xoff_t by = (xoff_t)blkno * blksize;
    xoff_t bo = by & ~(xoff_t)(PAGE_SIZE - 1);
    bm->off = (size_t)(by - bo);
    bm->len = ALIGN_UP(bm->off + size, PAGE_SIZE);
    bm->map = kmap(bm->len, dev, bo, flg); // TODO -- VM_BLK
    if (bm->map == NULL)
        return NULL;
    return ((char *)bm->map) + bm->off;
}

static inline void bkunmap(struct bkmap *bm)
{
    if (bm->map)
        kunmap(bm->map, bm->len);
    bm->map = 0;
}




#endif /* _KERNEL_VFS_H */
