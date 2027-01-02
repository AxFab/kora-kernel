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
#ifndef _KERNEL_SYSCALLS_H
#define _KERNEL_SYSCALLS_H 1


#include <kernel/stdc.h>

struct dirent {
    int d_ino;
    int d_off;
    unsigned short int d_reclen;
    unsigned char d_type;
    char d_name[256];
};

struct filemeta {
    int ino;
    int dev;
    int block;
    int ftype;

    int64_t size;
    int64_t rsize;

    uint64_t ctime;
    uint64_t mtime;
    uint64_t atime;
    uint64_t btime;

    // Only given with STAT_FULL, the first programs have a smaller structure
    int mode;  // Rights
    int links; // Number of names
};

/* Options of sys_fstat() and sys_fdstat() */
#define STAT_FOLLOW 1 // Without it a symbolic link is not followed
#define STAT_FULL 2   // The structure of the application has all the fields

/* What the kernel is using, to look for leaks */
struct resources {
    unsigned pages_total; // Physical memory, in pages
    unsigned pages_free;
    unsigned heap_used;   // Bytes allocated on the kernel heap
    unsigned kernel_maps; // Virtual memory mapped by the kernel, in pages
    unsigned inode_refs;  // References held on inodes
    unsigned tasks;       // Including the ended ones
    unsigned zombies;     // Ended, but not released
};

/* How a task ended. With a signal, the code is negative. If the child is still there
 * the code is WAIT_STOPPED or WAIT_CONTINUED, with the signal which did it. */
struct exitinfo {
    int code;   // Given to exit()
    int signum; // The signal which ended it, or zero
};

/* Options of sys_wait() */
#define WAIT_NOHANG 1 // Return zero if there is nothing to collect yet
#define WAIT_STOPPED 2 // Also report the processes stopped by a signal, once
#define WAIT_CONTINUED 8 // Also report those which go on after that, once

/* Options of sys_spawn() */
#define SPW_GROUP 1  // Start a new group of processes, its id is the one of the process
#define SPW_SIGDFL 2 // Don't keep the signals ignored or blocked by the parent

/* Options of sys_kill() */
#define KILL_THREAD 1 // Send it only to this thread, zero is the current one

/* What to do with a signal, that's `struct sigaction` on the C library */
struct sigact {
    void (*handler)(int); // Or SIG_DFL or SIG_IGN, see also SA_SIGINFO
    uint32_t mask; // Signals to block during the handler
    uint32_t flags;
    void (*restorer)(void); // Calls SYS_SIGRETURN at the end of the handler
};

/* What a handler receives with SA_SIGINFO: its parameters are the signal, the address
 * of this, and NULL (the registers aren't given). */
struct siginfo {
    int signo;
    int err; // Always zero
    int code; // SI_USER, or the reason known by the kernel
    int pid; // The sender, or the child for SIGCHLD
    int uid; // Always zero, there are no users yet
    int status; // SIGCHLD only: exit code, or signal
    void *addr; // Address of the fault, for the signals caused by one
};

enum sys_vars {
    SNFO_NONE = 0,
    SNFO_ARCH,
    SNFO_SNAME,
    SNFO_OSNAME,
    SNFO_PWD,
    SNFO_RESOURCES, // Binary data, see `struct resources`
    SNFO_PID, // An `int`, the same for all the threads
    SNFO_CACHES, // Only written, with any text: forget the names and the pages nobody uses
    // SNFO_ARCH
    // SNFO_GITH
    // SNFO_SNAME
    // SNFO_VERSION
    // SNFO_RELEASE
    // SNFO_OSNAME
    // SNFO_HOSTNAME
    // SNFO_DOMAIN
    // SNFO_USER
    // SNFO_USERNAME
    // SNFO_USERMAIL
    // SNFO_PWD
};

enum syscall_no {
    SYS_EXIT = 0,
    SYS_SLEEP,

    SYS_FUTEX_WAIT,
    SYS_FUTEX_REQUEUE,
    SYS_FUTEX_WAKE,

    SYS_SPAWN,
    SYS_THREAD,

    SYS_MMAP,
    SYS_MUNMAP,
    SYS_MPROTECT,

    SYS_GINFO, // 10
    SYS_SINFO,

    SYS_OPEN,
    SYS_CREATE,
    SYS_CLOSE,
    SYS_OPENDIR,
    SYS_READDIR,
    SYS_SEEK, // 17
    SYS_READ, // 18
    SYS_WRITE, // 19
    SYS_ACCESS,
    SYS_FCNTL, // 21

    SYS_PIPE, // 22
    SYS_WINDOW, // 23
    SYS_FSTAT,

    SYS_XTIME,

    SYS_MKFS,
    SYS_MOUNT,

    SYS_WAIT, // 28

    SYS_KILL,
    SYS_SIGACTION, // 30
    SYS_SIGPROCMASK,
    SYS_SIGRETURN, // 32, see x86_syscall()

    SYS_MKDIR,
    SYS_RMDIR,
    SYS_UNLINK,
    SYS_RENAME,
    SYS_LINK,
    SYS_SYMLINK,
    SYS_CHMOD,
    SYS_TRUNCATE, // 40
    SYS_UMOUNT,
    SYS_FDSTAT, // 42
    SYS_READLINK,
    SYS_FTRUNCATE,
    SYS_UTIMES, // 45

    SYS_POWER,
    SYS_INSMOD,
    SYS_RMMOD, // 48

    SYS_SOCKET,
    SYS_BIND, // 50
    SYS_CONNECT,
    SYS_SENDMSG,
    SYS_RECVMSG,
    SYS_SOCKNAME,
    SYS_SOCKOPT, // 55

    SYS_ALARM,

    SYS_LISTEN, // 57
    SYS_ACCEPT,
    SYS_SHUTDOWN, // 59
};

/* What to do with sys_power() */
#define SPW_SHUTDOWN 0xcafe
#define SPW_REBOOT 0xbeca
// #define SPW_SLEEP 0xbabe
// #define SPW_HIBERNATE 0xbeaf
// #define SPW_SESSION 0xdead

/* Option of sys_rmmod(), only tell if the driver could be removed now */
#define RMMOD_TEST 1


/* A message of sys_sendmsg() or sys_recvmsg(), the same as on the C library */
struct iovec;
struct msghdr {
    void *name; // Address of the other side, or NULL
    unsigned namelen;
    struct iovec *iov;
    size_t iovlen;
    void *control; // Not used
    size_t controllen;
    int flags; // Of a received message
};

/* Those are the values of the C library */
#define AF_INET 2
#define SOCK_STREAM     1               /* stream socket */
#define SOCK_DGRAM      2               /* datagram socket */
#define SOCK_RAW        3               /* raw-protocol interface */
#define SOCK_RDM        4               /* reliably-delivered message */
#define SOCK_SEQPACKET  5               /* sequenced packet stream */
#define SOCK_TYPE_MASK 0xF
#define SOCK_NONBLOCK 04000
#define SOCK_CLOEXEC 02000000
#define IPPROTO_TCP 6
#define IPPROTO_UDP 17

#define MSG_TRUNC 0x20 // Tell the whole length of a message, even if a part of it is lost
#define MSG_DONTWAIT 0x40
#define MSG_NOSIGNAL 0x4000

#define SHUT_RD 0
#define SHUT_WR 1
#define SHUT_RDWR 2

#define SO_ACCEPTCONN 0x0002
#define SO_REUSEADDR 0x0004
#define SO_BROADCAST 0x0020
#define SO_RCVTIMEO 0x1006
#define SO_ERROR 0x1007
#define SO_TYPE 0x1008

/* The longest path or name an application can give, with its last zero */
#define SYS_PATH_MAX 4096

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */
// Tasks, Process

void sys_exit(int code);
long sys_wait(int pid, struct exitinfo *info, int flags);
long sys_sleep(xtime_t *timeout, xtime_t *remain);
long sys_futex_wait(int *addr, int val, xtime_t *timeout, int flags);
long sys_futex_requeue(int *addr, int val, int val2, int *addr2, int flags);
long sys_futex_wake(int *addr, int val);

long sys_spawn(const char *program, const char **args, const char **envs, int *streams, int flags);
long sys_thread(const char *name, void *entry, void *params, size_t len, int flags);

long sys_kill(int pid, int signum, int flags);
long sys_sigaction(int signum, const struct sigact *action, struct sigact *previous);
long sys_sigprocmask(int how, const uint32_t *set, uint32_t *previous);
long sys_alarm(const xtime_t *delay, xtime_t *remain);

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */
// Memory
void *sys_mmap(void *addr, size_t length, unsigned flags, int fd, size_t off);
long sys_munmap(void *addr, size_t length);
long sys_mprotect(void *addr, size_t length, unsigned flags);
/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

long sys_ginfo(unsigned info, char *buf, size_t len);
long sys_sinfo(unsigned info, const char *buf, size_t len);
/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */
// File system
long sys_open(const char *path, int flags, int mode);
long sys_close(int fd);
long sys_opendir(const char *path);
long sys_readdir(int fd, char *buf, size_t len);
long sys_seek(int fd, xoff_t *poffset, int whence);
long sys_read(int fd, char *buf, int len);
long sys_write(int fd, const char *buf, int len);
long sys_access(const char *path, int flags);
// long sys_fcntl(int fd, int cmd, void **args);
long sys_ioctl(int fd, int cmd, void **args);
long sys_fstat(const char *path, struct filemeta *meta, int flags);
long sys_fdstat(int fd, struct filemeta *meta, int flags);
long sys_mkdir(const char *path, int mode);
long sys_rmdir(const char *path);
long sys_unlink(const char *path);
long sys_rename(const char *path, const char *dest);
long sys_link(const char *path, const char *name);
long sys_symlink(const char *target, const char *name);
long sys_chmod(const char *path, int mode);
long sys_truncate(const char *path, const xoff_t *plength);
long sys_ftruncate(int fd, const xoff_t *plength);
long sys_readlink(const char *path, char *buf, size_t len);
long sys_utimes(const char *path, const xtime_t *ptime, int flags);

// #define SYS_WINDOW  18
// #define SYS_PIPE  19
long sys_pipe(int *fds, int flags);


int sys_xtime(int name, xtime_t *ptime);

int sys_mount(const char *device, const char *dir, const char *fstype, const char *options, int flags);
long sys_umount(const char *path, int flags);
int sys_mkfs(const char *device, const char *fstype, const char *options, int flags);

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */
// Network
long sys_socket(int domain, int type, int protocol);
long sys_bind(int fd, const void *addr, size_t len);
long sys_connect(int fd, const void *addr, size_t len);
long sys_listen(int fd, int backlog);
long sys_accept(int fd, void *addr, uint32_t *len, int options);
long sys_shutdown(int fd, int how);
long sys_sendmsg(int fd, const struct msghdr *ptr, int flags);
long sys_recvmsg(int fd, struct msghdr *ptr, int flags);
long sys_sockname(int fd, void *addr, size_t len, int peer);
long sys_sockopt(int fd, int option, int64_t *ptr, int set);

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */
// Computer
long sys_power(unsigned type, long delay);
long sys_insmod(const char *path);
long sys_rmmod(const char *name, int flags);


/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */











































// /* --------
//   Tasks, Process & Sessions
// --------- */


// /* Prepare system shutdown, sleep or partial shutdown (kill session) */
// long sys_power(unsigned type, long delay);

// long sys_sfork(unsigned uid, const char *path, const char **args, const char **envs, int *fds);
// long sys_pfork(int keep, const char *path, const char **args, const char **envs, int *fds);
// long sys_tfork(int keep, void *func, void *args, int sz, const char **envs);


// /* Kill all the thread of the current process */
// long sys_exit(int status, int tid);
// /* Fork the current task and copy some attribute */
// long sys_fork(int clone);
// long sys_sleep(long timeout);
// long sys_wait(int what, unsigned id, long timeout);

// // exec ve

// int sys_futex_wait(int *addr, int val, long timeout, int flags);
// int sys_futex_requeue(int *addr, int val, int val2, int *addr2, int flags);

// /* --------
//   Input & Output
// --------- */

// long sys_read(int fd, char *buf, int len);
// long sys_write(int fd, const char *buf, int len);
// long sys_access(int fd, const char *path, int flags);
// long sys_open(int fd, const char *path, int flags);
// long sys_seek(int fd, off_t offset, int whence);
// // long sys_open(int fd, const char * path, int flags, ftype_t type, int mode);
// long sys_close(int fd);
// long sys_readdir(int fd, char *buf, int len);
// // lseek
// // sync
// // umask

// // access
// // ioctl
// // fcntl

// /* --------
//   File system
// --------- */

// int sys_fstat(int fd, const char *path, filemeta_t *meta, int flags);
// // stat (at)
// // chmod
// // chown
// // utimes

// // link
// // unlink!
// // rename
// // mkdir
// // rmdir

// // dup
// int sys_pipe(int *fds, int flags);
// int sys_window(int ctx, int width, int height, unsigned flags);
// int sys_fcntl(int fd, int cmd, void *args);

// /* --------
//   Network
// --------- */

// #define NP_IP4_TCP 1
// #define NP_IP4_UDP 2

// int sys_socket(int protocol, const char *address, int port);

// /* --------
//   Memory
// --------- */

// void *sys_mmap(void *addr, size_t length, unsigned flags, int fd, off_t off);
// long sys_munmap(void *address, size_t length);
// long sys_mprotect(void *address, size_t length, unsigned flags);

// /* --------
//   Signals
// --------- */

// // kill
// // sigaction
// // sigmask


// /* --------
//   System
// --------- */
// #define _MP_ "SP" // single-proc
// // #define _MP_ "SMP" // serial-multi-proc
// // #define _MP_ "NUMA" // non-uniform-memory-access

// // time, pid, uid, euid, pwd, chroot,

// long sys_ginfo(unsigned info, void *buf, int len);
// long sys_sinfo(unsigned info, const void *buf, int len);
// long sys_log(const char *msg);
// long sys_sysctl(int cmd, void *args);
// long sys_copy(int out, int in, size_t size, int count);


// long txt_pfork(const char *);
// long txt_tfork(const char *);
// long txt_sleep(const char *);
// long txt_access(const char *);
// long txt_open(const char *);
// long txt_seek(const char *);
// long txt_close(const char *);
// long txt_read(const char *);
// long txt_write(const char *);
// long txt_readdir(const char *);
// long txt_mmap(const char *);
// long txt_munmap(const char *);
// long txt_pipe(const char *);
// long txt_exit(const char *);
// long txt_fcntl(const char *);
// long txt_window(const char *);
// // long txt_open(const char *);
// long txt_futex_wait(const char *);
// long txt_futex_requeue(const char *);
// long txt_ginfo(const char *);
// long txt_sinfo(const char *);


#endif /* _KERNEL_SYSCALLS_H */
