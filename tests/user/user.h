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
#ifndef __TESTS_USER_H
#define __TESTS_USER_H 1

/* What a test program needs to run on the kernel without any library */

enum {
    SYS_EXIT = 0,
    SYS_SLEEP = 1,
    SYS_FUTEX_WAIT = 2,
    SYS_FUTEX_REQUEUE = 3,
    SYS_FUTEX_WAKE = 4,
    SYS_SPAWN = 5,
    SYS_THREAD = 6,
    SYS_MMAP = 7,
    SYS_MUNMAP = 8,
    SYS_MPROTECT = 9,
    SYS_GINFO = 10,
    SYS_SINFO = 11,
    SYS_OPEN = 12,
    SYS_CLOSE = 14,
    SYS_OPENDIR = 15,
    SYS_READDIR = 16,
    SYS_SEEK = 17,
    SYS_READ = 18,
    SYS_WRITE = 19,
    SYS_ACCESS = 20,
    SYS_FCNTL = 21,
    SYS_PIPE = 22,
    SYS_WINDOW = 23, /* Not written yet */
    SYS_FSTAT = 24,
    SYS_XTIME = 25,
    SYS_MKFS = 26,
    SYS_MOUNT = 27,
    SYS_WAIT = 28,
    SYS_KILL = 29,
    SYS_SIGACTION = 30,
    SYS_SIGPROCMASK = 31,
    SYS_SIGRETURN = 32,
    SYS_MKDIR = 33,
    SYS_RMDIR = 34,
    SYS_UNLINK = 35,
    SYS_RENAME = 36,
    SYS_LINK = 37,
    SYS_SYMLINK = 38,
    SYS_CHMOD = 39,
    SYS_TRUNCATE = 40,
    SYS_UMOUNT = 41,
    SYS_FDSTAT = 42,
    SYS_READLINK = 43,
    SYS_FTRUNCATE = 44,
    SYS_UTIMES = 45,
    SYS_POWER = 46,
    SYS_INSMOD = 47,
    SYS_RMMOD = 48,
    SYS_ALARM = 56,
};

typedef long long xtime_t;

#define MSEC 1000
#define XTIME_MONOTONIC 3

/* Same as on include/kernel/syscalls.h */
#define SNFO_PWD 4
#define SNFO_RESOURCES 5
#define SNFO_PID 6
#define SNFO_CACHES 7
struct resources {
    unsigned pages_total;
    unsigned pages_free;
    unsigned heap_used;
    unsigned kernel_maps;
    unsigned inode_refs;
    unsigned tasks;
    unsigned zombies;
};

struct exitinfo {
    int code;
    int signum;
};

struct filemeta {
    int ino;
    int dev;
    int block;
    int ftype;
    long long size;
    long long rsize;
    unsigned long long ctime;
    unsigned long long mtime;
    unsigned long long atime;
    unsigned long long btime;
    int mode; /* Only with STAT_FULL */
    int links;
};

struct dirent {
    int d_ino;
    int d_off;
    unsigned short d_reclen;
    unsigned char d_type;
    char d_name[256];
};

#define STAT_FOLLOW 1
#define STAT_FULL 2

#define RMMOD_TEST 1
#define SPW_SHUTDOWN 0xcafe
#define SPW_REBOOT 0xbeca

/* Same as on include/kernel/vfs.h */
#define FL_REG 1
#define FL_BLK 2
#define FL_PIPE 3
#define FL_CHR 4
#define FL_LNK 7
#define FL_DIR 9
#define BLKRRPART 0x125F
#define FT_MODIFIED 2
#define FT_ACCESSED 4

#define WAIT_NOHANG 1
#define WAIT_STOPPED 2
#define WAIT_CONTINUED 8

#define SPW_GROUP 1
#define SPW_SIGDFL 2

/* Same as on include/kernel/signum.h */
#define SIGHUP 1
#define SIGINT 2
#define SIGQUIT 3
#define SIGILL 4
#define SIGTRAP 5
#define SIGABRT 6
#define SIGFPE 8
#define SIGKILL 9
#define SIGUSR1 10
#define SIGSEGV 11
#define SIGUSR2 12
#define SIGPIPE 13
#define SIGALRM 14
#define SIGTERM 15
#define SIGCHLD 17
#define SIGCONT 18
#define SIGSTOP 19
#define SIGTSTP 20
#define SIGTTIN 21
#define SIGTTOU 22
#define SIGWINCH 28
#define SIGBIT(n) (1u << ((n) - 1))
#define SIG_DFL ((void (*)(int))0)
#define SIG_IGN ((void (*)(int))1)
#define SA_NOCLDSTOP 1
#define SA_SIGINFO 4
#define SA_RESTART 0x10000000
#define SA_NODEFER 0x40000000
#define SA_RESETHAND 0x80000000
#define SIG_BLOCK 0
#define SIG_UNBLOCK 1
#define SIG_SETMASK 2
#define KILL_THREAD 1

struct sigact {
    void (*handler)(int);
    unsigned mask;
    unsigned flags;
    void (*restorer)(void);
};

/* Same as on the C library */
#define O_RDONLY 0
#define O_WRONLY 1
#define O_RDWR 2
#define O_CREAT 0100
#define O_EXCL 0200
#define O_TRUNC 01000
#define O_APPEND 02000
#define X_OK 1
#define W_OK 2
#define R_OK 4

#define EPERM 1
#define ENOENT 2
#define EIO 5
#define ESRCH 3
#define EINTR 4
#define E2BIG 7
#define ENOEXEC 8
#define EBADF 9
#define ECHILD 10
#define EAGAIN 11
#define ENOMEM 12
#define EACCES 13
#define EFAULT 14
#define ENOTBLK 15
#define EBUSY 16
#define EEXIST 17
#define EXDEV 18
#define ENODEV 19
#define ENOTDIR 20
#define EISDIR 21
#define EINVAL 22
#define EMFILE 24
#define EFBIG 27
#define EROFS 30
#define EPIPE 32
#define ENAMETOOLONG 36
#define ENOSYS 38
#define ENOTEMPTY 39
#define ELOOP 40
#define ENOTSUP 95
#define ETIMEDOUT 110
#define EALREADY 114

/* Same as on include/kernel/mman.h */
#define PROT_NONE 0
#define PROT_EXEC 1
#define PROT_WRITE 2
#define PROT_READ 4
#define MAP_PRIVATE 0
#define MAP_SHARED 8
#define MAP_ANONYMOUS 0x10
#define MAP_FIXED 0x100
#define MAP_POPULATE 0x4000
#define MAP_STACK 0x8000
#define MAP_HEAP 0x40000

/* Same as on include/kernel/seat.h */
#define SEAT_SIZE 0x8101
#define SEAT_DAMAGE 0x8102
#define SEAT_GIVE 0x8103
#define SEAT_LEAVE 0x8104
#define SEAT_TIMEOUT 0x8105

/* Same as on include/bits/io.h */
#define F_DUPFD 0
#define F_DUP2FD 1031

/* Same as on include/kernel/pty.h */
#define TCGETS 0x5401
#define TCSETS 0x5402
#define TCSETSF 0x5404
#define TCFLSH 0x540B
#define TIOCGPGRP 0x540F
#define TIOCSPGRP 0x5410
#define TIOCGWINSZ 0x5413
#define TIOCSWINSZ 0x5414
#define TIOCGPTPEER 0x5441
#define VTIME 5
#define VMIN 6
#define ICRNL 0000400
#define OPOST 0000001
#define ISIG 0000001
#define ICANON 0000002
#define ECHO 0000010
#define TOSTOP 0000400
struct termios {
    unsigned c_iflag;
    unsigned c_oflag;
    unsigned c_cflag;
    unsigned c_lflag;
    unsigned char c_line;
    unsigned char c_cc[32];
    unsigned c_ispeed;
    unsigned c_ospeed;
};
struct winsize {
    unsigned short ws_row;
    unsigned short ws_col;
    unsigned short ws_xpixel;
    unsigned short ws_ypixel;
};

/* Same as on include/kernel/input.h */
#define GFX_EV_SEAT 11
struct event {
    unsigned short message;
    unsigned short window;
    unsigned param1;
    unsigned param2;
};

/* Where two processes have a futex at the same address */
#define FUTEX_PAGE ((void *)0x60000000)

/* Error of the last system call */
static long sys_errno;

static inline long syscall(int no, long a1, long a2, long a3, long a4, long a5)
{
    long ret, err;
    __asm__ volatile("int $0x40"
                     : "=a"(ret), "=d"(err)
                     : "a"(no), "c"(a1), "d"(a2), "b"(a3), "S"(a4), "D"(a5)
                     : "memory", "cc");
    sys_errno = err;
    return ret;
}

static inline void exit(int code)
{
    for (;;)
        syscall(SYS_EXIT, code, 0, 0, 0, 0);
}

static inline void sleep_us(xtime_t delay)
{
    xtime_t remain = 0;
    syscall(SYS_SLEEP, (long)&delay, (long)&remain, 0, 0, 0);
}

static inline long spawn_env(const char *program, const char **args, const char **envs, int *streams)
{
    return syscall(SYS_SPAWN, (long)program, (long)args, (long)envs, (long)streams, 0);
}

static inline long spawn_flags(const char *program, const char **args, int *streams, int flags)
{
    return syscall(SYS_SPAWN, (long)program, (long)args, 0, (long)streams, flags);
}

static inline long spawn(const char *program, const char **args, int *streams)
{
    return spawn_env(program, args, 0, streams);
}

/* Start another task on this process, `entry` must never return */
static inline long thread(void (*entry)(long), long param)
{
    return syscall(SYS_THREAD, 0, (long)entry, (long)&param, sizeof(param), 0);
}

static inline long wait(long pid, struct exitinfo *info, int flags)
{
    return syscall(SYS_WAIT, pid, (long)info, flags, 0, 0);
}

static inline int getpid()
{
    int pid = -1;
    syscall(SYS_GINFO, SNFO_PID, (long)&pid, sizeof(pid), 0, 0);
    return pid;
}

static inline long kill(long pid, int signum)
{
    return syscall(SYS_KILL, pid, signum, 0, 0, 0);
}

/* Only for one thread of our own process, zero is the current one */
static inline long kill_thread(long pid, int signum)
{
    return syscall(SYS_KILL, pid, signum, KILL_THREAD, 0, 0);
}

/* The end of all the handlers */
void signal_restorer(void);
__asm__(".globl signal_restorer\n"
        ".hidden signal_restorer\n"
        "signal_restorer:\n"
        "    mov $32, %eax\n"
        "    int $0x40\n");

static inline long signal(int signum, void (*handler)(int), unsigned mask, unsigned flags)
{
    struct sigact action = { handler, mask, flags, signal_restorer };
    return syscall(SYS_SIGACTION, signum, (long)&action, 0, 0, 0);
}

struct siginfo {
    int signo;
    int err;
    int code;
    int pid;
    int uid;
    int status;
    void *addr;
};

#define SI_USER 0
#define SI_KERNEL 0x80
#define ILL_ILLOPN 2
#define FPE_INTDIV 1
#define FPE_FLTDIV 3
#define SEGV_MAPERR 1
#define SEGV_ACCERR 2
#define CLD_EXITED 1
#define CLD_KILLED 2
#define CLD_STOPPED 5
#define CLD_CONTINUED 6

static inline long signal_info(int signum, void (*handler)(int, struct siginfo *, void *), unsigned flags)
{
    return signal(signum, (void (*)(int))handler, 0, flags | SA_SIGINFO);
}

/* Send SIGALRM after a delay, returns the time left before the previous one */
static inline xtime_t alarm_us(xtime_t delay)
{
    xtime_t remain = -1;
    syscall(SYS_ALARM, (long)&delay, (long)&remain, 0, 0, 0);
    return remain;
}

/* Change the blocked signals, returns those which were blocked */
static inline unsigned block(int how, unsigned set)
{
    unsigned previous = 0;
    syscall(SYS_SIGPROCMASK, how, (long)&set, (long)&previous, 0, 0);
    return previous;
}

/* Wait if `*addr` is still `val`, forever with a negative timeout */
static inline long futex_wait(volatile int *addr, int val, xtime_t timeout)
{
    return syscall(SYS_FUTEX_WAIT, (long)addr, val, (long)&timeout, 0, 0);
}

static inline long futex_wake(volatile int *addr, int count)
{
    return syscall(SYS_FUTEX_WAKE, (long)addr, count, 0, 0, 0);
}

/* Wake up `count` tasks, the `others` ones will wait on another futex */
static inline long futex_requeue(volatile int *addr, int count, int others, volatile int *target)
{
    return syscall(SYS_FUTEX_REQUEUE, (long)addr, count, others, (long)target, 0);
}

static inline long read(int fd, void *buf, int len)
{
    return syscall(SYS_READ, fd, (long)buf, len, 0, 0);
}

static inline long write(int fd, const void *buf, int len)
{
    return syscall(SYS_WRITE, fd, (long)buf, len, 0, 0);
}

static inline int pipe(int *fds)
{
    return syscall(SYS_PIPE, (long)fds, 0, 0, 0, 0);
}

static inline int close(int fd)
{
    return syscall(SYS_CLOSE, fd, 0, 0, 0, 0);
}

static inline int open(const char *path, int flags)
{
    return syscall(SYS_OPEN, (long)path, flags, 0, 0, 0);
}

/* Same thing, but the file might not exist yet */
static inline int create(const char *path, int flags, int mode)
{
    return syscall(SYS_OPEN, (long)path, flags | O_CREAT, mode, 0, 0);
}

static inline long seek(int fd, long long offset, int whence)
{
    return syscall(SYS_SEEK, fd, (long)&offset, whence, 0, 0);
}

static inline long access(const char *path, int mode)
{
    return syscall(SYS_ACCESS, (long)path, mode, 0, 0, 0);
}

static inline long chdir(const char *path)
{
    int len = 0;
    while (path[len])
        len++;
    return syscall(SYS_SINFO, SNFO_PWD, (long)path, len + 1, 0, 0);
}

static inline long stat(const char *path, struct filemeta *meta)
{
    return syscall(SYS_FSTAT, (long)path, (long)meta, STAT_FOLLOW | STAT_FULL, 0, 0);
}

static inline long lstat(const char *path, struct filemeta *meta)
{
    return syscall(SYS_FSTAT, (long)path, (long)meta, STAT_FULL, 0, 0);
}

static inline long fdstat(int fd, struct filemeta *meta)
{
    return syscall(SYS_FDSTAT, fd, (long)meta, STAT_FULL, 0, 0);
}

static inline long mkdir(const char *path, int mode)
{
    return syscall(SYS_MKDIR, (long)path, mode, 0, 0, 0);
}

static inline long rmdir(const char *path)
{
    return syscall(SYS_RMDIR, (long)path, 0, 0, 0, 0);
}

static inline long unlink(const char *path)
{
    return syscall(SYS_UNLINK, (long)path, 0, 0, 0, 0);
}

static inline long rename(const char *path, const char *dest)
{
    return syscall(SYS_RENAME, (long)path, (long)dest, 0, 0, 0);
}

static inline long link(const char *path, const char *name)
{
    return syscall(SYS_LINK, (long)path, (long)name, 0, 0, 0);
}

static inline long symlink(const char *target, const char *name)
{
    return syscall(SYS_SYMLINK, (long)target, (long)name, 0, 0, 0);
}

static inline long chmod(const char *path, int mode)
{
    return syscall(SYS_CHMOD, (long)path, mode, 0, 0, 0);
}

static inline long truncate(const char *path, long long length)
{
    return syscall(SYS_TRUNCATE, (long)path, (long)&length, 0, 0, 0);
}

static inline long ftruncate(int fd, long long length)
{
    return syscall(SYS_FTRUNCATE, fd, (long)&length, 0, 0, 0);
}

static inline long readlink(const char *path, char *buf, long len)
{
    return syscall(SYS_READLINK, (long)path, (long)buf, len, 0, 0);
}

static inline long utimes(const char *path, const xtime_t *time, int flags)
{
    return syscall(SYS_UTIMES, (long)path, (long)time, flags, 0, 0);
}

/* The programs have `delay` milliseconds to end by themselves */
static inline long power(int type, long delay)
{
    return syscall(SYS_POWER, type, delay, 0, 0, 0);
}

static inline long insmod(const char *path)
{
    return syscall(SYS_INSMOD, (long)path, 0, 0, 0, 0);
}

static inline long rmmod(const char *name, int flags)
{
    return syscall(SYS_RMMOD, (long)name, flags, 0, 0, 0);
}

static inline long mkfs(const char *device, const char *fstype)
{
    return syscall(SYS_MKFS, (long)device, (long)fstype, 0, 0, 0);
}

static inline long mount(const char *device, const char *dir, const char *fstype)
{
    return syscall(SYS_MOUNT, (long)device, (long)dir, (long)fstype, 0, 0);
}

static inline long umount(const char *path)
{
    return syscall(SYS_UMOUNT, (long)path, 0, 0, 0, 0);
}

/* The kernel takes the address of the parameters */
static inline long fcntl(int fd, int cmd, long param)
{
    return syscall(SYS_FCNTL, fd, cmd, (long)&param, 0, 0);
}

/* Show a part of the picture drawn by this client of the seat */
static inline long seat_damage(int fd, long position, long size)
{
    long params[] = { position, size };
    return syscall(SYS_FCNTL, fd, SEAT_DAMAGE, (long)params, 0, 0);
}

/* Wait until the seat is given (1) or taken back (0), at most one second */
static inline int seat_wait(int fd, unsigned given)
{
    struct event ev;
    fcntl(fd, SEAT_TIMEOUT, 1000);
    while (read(fd, &ev, sizeof(ev)) == sizeof(ev)) {
        if (ev.message == GFX_EV_SEAT)
            return ev.param1 == given;
    }
    return 0;
}

static inline int opendir(const char *path)
{
    return syscall(SYS_OPENDIR, (long)path, 0, 0, 0, 0);
}

static inline void *mmap_at(void *addr, long len, int flags, int fd, long off)
{
    return (void *)syscall(SYS_MMAP, (long)addr, len, flags, fd, off);
}

/* Private memory, which can be read and written */
static inline void *mmap(int len)
{
    return mmap_at(0, len, MAP_ANONYMOUS | PROT_READ | PROT_WRITE, -1, 0);
}

static inline int munmap(void *ptr, long len)
{
    return syscall(SYS_MUNMAP, (long)ptr, len, 0, 0, 0);
}

static inline int mprotect(void *ptr, long len, int prot)
{
    return syscall(SYS_MPROTECT, (long)ptr, len, prot, 0, 0);
}

static inline int resources(struct resources *res)
{
    return syscall(SYS_GINFO, SNFO_RESOURCES, (long)res, sizeof(*res), 0, 0);
}

/* Empty the caches of the kernel, what remains is really used */
static inline int empty_caches()
{
    return syscall(SYS_SINFO, SNFO_CACHES, (long)"", 1, 0, 0);
}

static inline xtime_t now()
{
    xtime_t time = 0;
    syscall(SYS_XTIME, 0, (long)&time, 0, 0, 0);
    return time;
}

/* Those give the previous value (the compiler has none of them for i386) */
static inline int atomic_swap(volatile int *ptr, int value)
{
    __asm__ volatile("xchg %0, %1" : "+r"(value), "+m"(*ptr) : : "memory");
    return value;
}

static inline int atomic_add(volatile int *ptr, int value)
{
    __asm__ volatile("lock; xadd %0, %1" : "+r"(value), "+m"(*ptr) : : "memory");
    return value;
}

static inline int atomic_replace(volatile int *ptr, int expected, int value)
{
    __asm__ volatile("lock; cmpxchg %2, %1" : "+a"(expected), "+m"(*ptr) : "r"(value) : "memory");
    return expected;
}

static inline int length(const char *str)
{
    int len = 0;
    while (str[len])
        len++;
    return len;
}

static inline int equals(const char *a, const char *b)
{
    while (*a && *a == *b)
        a++, b++;
    return *a == *b;
}

/* The kernel copies what is written on the output 1 to its log */
static inline void print(const char *str)
{
    write(1, str, length(str));
}

int main(int argc, char **argv);
static char **environment;

/* The kernel gives: a null return address, argc, argv, environ */
__asm__(".globl _start\n"
        ".hidden _start\n"
        "_start:\n"
        "    mov %esp, %eax\n"
        "    and $-16, %esp\n"
        "    sub $4, %esp\n"
        "    pushl 12(%eax)\n"
        "    pushl 8(%eax)\n"
        "    pushl 4(%eax)\n"
        "    call user_start\n");

__attribute__((used)) static void user_start(int argc, char **argv, char **envs)
{
    environment = envs;
    exit(main(argc, argv));
}

#endif  /* __TESTS_USER_H */
