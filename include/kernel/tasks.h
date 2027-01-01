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
#ifndef _KERNEL_TASKS_H
#define _KERNEL_TASKS_H 1

#include <kernel/stdc.h>
#include <kora/llist.h>
#include <kora/bbtree.h>
#include <kora/splock.h>
#include <kernel/vfs.h>
#include <kernel/memory.h>
#include <kernel/arch.h>
#include <kernel/dlib.h>

#define KEEP_FS 1
#define KEEP_FSET 2
#define KEEP_VM 4


#define RESX_FILE 1
#define RESX_DIR 2

#define TWAIT_ALL 0x100 /* Also collect threads, and wait even without any child */

enum task_status {
    TS_ZOMBIE = 0,  /* The task structure is not used. */
    TS_BLOCKED,  /* The task is paused and listen only for its own events. */
    TS_INTERRUPTIBLE,  /* The task is paused and wait for any events. */
    TS_READY,  /* The task is waiting for cpu time. */
    TS_RUNNING,  /* Task is currently running on a cpu. */
    TS_ABORTED,  /* Task should be aborded, but is currently running. */
};


#define CKS_NONE 0
#define CKS_IDLE 1
#define CKS_USER 2
#define CKS_SYS 3
#define CKS_IRQ 4
#define CKS_MAX 5

typedef struct task task_t;
typedef enum task_status task_status_t;
typedef struct scheduler scheduler_t;
typedef struct sigtable sigtable_t; /* See signals.c */
typedef struct sigact sigact_t;
typedef struct sigcause sigcause_t;

typedef struct task_params task_params_t;
typedef struct masterclock masterclock_t;
typedef struct advent advent_t;
typedef struct streamset streamset_t;
typedef struct file file_t;
struct exitinfo;


struct scheduler {
    bbtree_t task_tree;
    splock_t lock;

    splock_t sch_lock;
    llhead_t sch_queue;
    llhead_t sch_zombie; /* Ended tasks, by order of end (protected by `lock`) */
    task_t *reaper; /* Inherits of the orphans, see kloader() */
    size_t last_pid;

    // fs_anchor_t *vfs;
    // void *net;
};


struct masterclock {
    llhead_t list;
    splock_t lock;
    bbtree_t tree; /* Futexes of the kernel */
    bbtree_t shared; /* Futexes on shared memory */
    xtime_t wall;
    xtime_t boot;
    xtime_t monotonic;
    xtime_t next_advent; /* Time of the next timer, or zero */

    xtime_t elapsed_counters[CKS_MAX];
};

#define SCLOG_SIZE 160

/* Who sent a signal and why, see `struct siginfo` */
struct sigcause {
    int code;
    int pid;
    size_t value; /* Address of a fault, or status of a child */
};

struct task {
    size_t pid;
    char *name;
    void *stack;
    cpu_state_t jmpbuf;
    fpu_state_t fpu;
    task_status_t status;
    bbnode_t node;
    splock_t lock;

    task_t *parent; /* Protected by the lock of the scheduler */
    int err_no;
    int ret_code;
    int ret_signum; /* Signal which stopped the task */
    bool is_thread; /* Share its memory with its parent */
    bool ended;
    bool waiting; /* Blocked by task_wait() */
    bool wakeup; /* Someone tried to wake up the task before it stops */
    size_t ustack; /* User stack */
    size_t entry; /* Function of a task of the kernel, zero for a program */

    sigtable_t *signals; /* Shared with the threads, NULL for the kernel */
    uint32_t raised; /* Signals for this thread */
    uint32_t blocked;
    sigcause_t causes[32]; /* For each one of `raised` */
    bool interruptible; /* Blocked, but a signal can wake it up */
    bool frozen; /* Waits until its process continues */

    char sc_log[SCLOG_SIZE]; // System call in progress, see irq_syscall()

    llhead_t advent_list;

    llnode_t sch_node;

    vmsp_t *vmsp;
    fs_anchor_t *fsa;
    streamset_t *fset;
    void *net;
    user_t *user;
    // proc_t *proc;
    xtime_t elapsed_counters[CKS_MAX];
    xtime_t start_time;
    xtime_t kill_time;
};

struct task_params
{
    void *func;
    size_t *params;
    size_t len;
    bool start;
};

struct advent
{
    llnode_t tm_node;
    xtime_t until;
    unsigned repeat;
    bool did_timeout;
    task_t *task;

    void *object;
    llnode_t node;

    void (*wake)(masterclock_t *, advent_t *); /* Called with the clock locked */
};

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */
extern scheduler_t __scheduler;
#ifdef KORA_KRN
/* Each processor has its own */
task_t *task_current(void);
# define __current task_current()
#else
extern task_t *__current;
#endif
extern masterclock_t __clock;

// void cpu_setjmp(cpu_state_t *buf, void *stack, void *func, void *arg);
void cpu_prepare(cpu_state_t *buf, void *stack, void *func, void *arg);
int cpu_save(cpu_state_t *buf);
/* Those release the lock once the stack of the current task isn't used anymore */
_Noreturn void cpu_restore(cpu_state_t *buf, splock_t *lock, size_t directory);
// void cpu_prepare(task_t *task, void *func, void *arg);
// int cpu_save(task_t *task);
// _Noreturn void cpu_restore(task_t *task);
_Noreturn void cpu_halt(splock_t *lock);
_Noreturn void cpu_usermode(void *start, void *stack);
int cpu_no();

/* Other processors */
void cpu_notify(void);
void cpu_tick(void);
void cpu_poll(void);
void smp_sleep(void);

/* Floating-point registers */
void fpu_setup(void);
void fpu_init(fpu_state_t *state, bool inherit);
void fpu_save(fpu_state_t *state);
void fpu_load(const fpu_state_t *state);
/* Around a signal handler, on the memory of the application */
int fpu_push(void *ptr);
int fpu_pull(const void *ptr);
int fpu_error(bool sse);


// int task_fork(const char *name, void *func, void *arg, int flags);
task_t *task_search(size_t pid);
task_t *task_next(size_t pid);
size_t task_start(const char *name, void *func, void *arg);
bool task_code_used(size_t start, size_t length);
/* Signals: the scheduler must be locked for the first two. The cause can be NULL
 * when it comes from the kernel. */
void task_raise(task_t *task, unsigned signum, const sigcause_t *cause);
void task_raise_thread(task_t *task, unsigned signum, const sigcause_t *cause);
bool task_raise_group(size_t group, unsigned signum, const sigcause_t *cause);
void task_suspend_group(size_t group, bool shell);
void signal_setup(task_t *task, task_t *parent, int flags);
void signal_release(task_t *task);
void signal_fault(unsigned signum, int code, size_t addr);
unsigned signal_next(sigact_t *action, sigcause_t *cause, uint32_t *mask);
void signal_return(uint32_t mask);
int signal_action(unsigned signum, const sigact_t *action, sigact_t *previous);
size_t signal_group(task_t *task);
bool signal_background(unsigned signum);
/* Those need the lock of the scheduler */
void signal_halted(sigtable_t *set);
bool signal_stopped(task_t *task);
int signal_status(task_t *task, int flags);
xtime_t signal_alarm(xtime_t delay);
int task_raise_all(unsigned signum);
bool task_pause(bool intr);
void task_stop(int code);
/* Root and working directory of the current task */
fs_anchor_t *task_fsa();
void task_abort(unsigned signum, bool clean);
void task_ended(task_t *task);
void task_notify(scheduler_t *sch, task_t *parent);
size_t task_process(task_t *task);
long task_wait(long pid, struct exitinfo *info, int flags);
// void task_fatal(const char *msg, unsigned signum);

/* All the arguments and the environment of a program */
#define TASK_PARAMS_MAX (8 * PAGE_SIZE)
size_t task_spawn(const char *program, const char **args, const char **envs, file_t **files, int flags);
size_t task_thread(const char *name, void *entry, void *params, size_t len, int flags);

// _Noreturn void task_firstinit();
// _Noreturn void task_init(task_info_t *info);
// _Noreturn void task_thread(task_thread_t *info);

void scheduler_add(scheduler_t *sch, task_t *task);
void scheduler_rm(scheduler_t *sch, task_t *task, int status);
void scheduler_switch(int status);
void scheduler_awake(void);


void scheduler_init(void);
// void scheduler_init(fs_anchor_t *fsanchor, void *net);
streamset_t *stream_create_set();
streamset_t *stream_open_set(streamset_t *strms);
void stream_close_set(streamset_t *strms);



#define RESX_MAX 1024 /* Highest number of descriptors */
int resx_put(streamset_t *strms, int type, void *data, void(*close)(void *));
/* Use the first free handle from this one, or exactly this one: see dup() */
int resx_put_from(streamset_t *strms, int first, int type, void *data, void(*close)(void *));
int resx_put_at(streamset_t *strms, int handle, int type, void *data, void(*close)(void *));
void *resx_open(streamset_t *strms, int type, int handle, void *(*open)(void *));
int resx_remove(streamset_t *strms, int handle);


int futex_wait(int *addr, int val, xtime_t timeout, int flags);
int futex_requeue(int *addr, int val, int val2, int *addr2, int flags);
int futex_wake(int *addr, int val, int flags);

void itimer_create(inode_t *ino, long delay, long interval);
xtime_t advent_alarm(advent_t *advent, xtime_t delay);
xtime_t sleep_timer(xtime_t timeout);
xtime_t sleep_timer_intr(xtime_t timeout);


masterclock_t *clock_init(xtime_t now);
void clock_adjtime(masterclock_t *clock, xtime_t now);
xtime_t clock_read(masterclock_t *clock, xtime_name_t name);
void clock_ticks(masterclock_t *clock, unsigned elapsed);


struct file
{
    inode_t *ino;
    xoff_t off;
    int oflags;
    bool append; // Always write at the end of the file
    atomic_int refs; // Descriptors, they can be on several processes
    atomic_int uses; // Running system calls, and one for all the descriptors
};

file_t *file_from_inode(inode_t *ino, int flags);
file_t *file_open(file_t *file);
void file_close(file_t *);
/* Keep a file during a system call, another thread might close it */
file_t *file_use(streamset_t *strms, int fd);
void file_release(file_t *);


int clock_state(int state);


#endif  /* _KERNEL_TASKS_H */
