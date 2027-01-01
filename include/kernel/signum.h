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
#ifndef _KERNEL_SIGNUM_H
#define _KERNEL_SIGNUM_H 1

/* The host tests might include the signals of the system, which don't have the
 * same numbers. */
#ifndef KORA_KRN
# undef SIG_ERR
# undef SIG_DFL
# undef SIG_IGN
# undef SIG_HOLD
# undef SIGHUP
# undef SIGINT
# undef SIGQUIT
# undef SIGILL
# undef SIGTRAP
# undef SIGABRT
# undef SIGIOT
# undef SIGBUS
# undef SIGFPE
# undef SIGKILL
# undef SIGUSR1
# undef SIGSEGV
# undef SIGUSR2
# undef SIGPIPE
# undef SIGALRM
# undef SIGTERM
# undef SIGSTKFLT
# undef SIGCLD
# undef SIGCHLD
# undef SIGCONT
# undef SIGSTOP
# undef SIGTSTP
# undef SIGTTIN
# undef SIGTTOU
# undef SIGURG
# undef SIGXCPU
# undef SIGXFSZ
# undef SIGVTALRM
# undef SIGPROF
# undef SIGWINCH
# undef SIGPOLL
# undef SIGIO
# undef SIGPWR
# undef SIGSYS
# undef SIGUNUSED
# undef _NSIG
# undef SIGRTMIN
# undef SIGRTMAX
# undef SA_NOCLDSTOP
# undef SA_SIGINFO
# undef SA_RESTART
# undef SA_NODEFER
# undef SA_RESETHAND
# undef SIG_BLOCK
# undef SIG_UNBLOCK
# undef SIG_SETMASK
# undef SI_USER
# undef SI_KERNEL
# undef ILL_ILLOPN
# undef FPE_INTDIV
# undef FPE_FLTDIV
# undef FPE_FLTOVF
# undef FPE_FLTUND
# undef FPE_FLTRES
# undef FPE_FLTINV
# undef SEGV_MAPERR
# undef SEGV_ACCERR
# undef TRAP_BRKPT
# undef TRAP_TRACE
# undef CLD_EXITED
# undef CLD_KILLED
# undef CLD_STOPPED
# undef CLD_CONTINUED
#endif

/* Type of a signal handler.  */
typedef void (*sighandler_t)(int);

/* Fake signal functions.  */
#define SIG_ERR ((sighandler_t) -1)     /* Error return.  */
#define SIG_DFL ((sighandler_t) 0)      /* Default action.  */
#define SIG_IGN ((sighandler_t) 1)      /* Ignore signal.  */

#ifdef __USE_UNIX98
# define SIG_HOLD   ((sighandler_t) 2)  /* Add signal to hold mask.  */
#endif


/* Signals.  */
#define SIGHUP      1   /* Hangup (POSIX).  */
#define SIGINT      2   /* Interrupt (ANSI).  */
#define SIGQUIT     3   /* Quit (POSIX).  */
#define SIGILL      4   /* Illegal instruction (ANSI).  */
#define SIGTRAP     5   /* Trace trap (POSIX).  */
#define SIGABRT     6   /* Abort (ANSI).  */
#define SIGIOT      6   /* IOT trap (4.2 BSD).  */
#define SIGBUS      7   /* BUS error (4.2 BSD).  */
#define SIGFPE      8   /* Floating-point exception (ANSI).  */
#define SIGKILL     9   /* Kill, unblockable (POSIX).  */
#define SIGUSR1     10  /* User-defined signal 1 (POSIX).  */
#define SIGSEGV     11  /* Segmentation violation (ANSI).  */
#define SIGUSR2     12  /* User-defined signal 2 (POSIX).  */
#define SIGPIPE     13  /* Broken pipe (POSIX).  */
#define SIGALRM     14  /* Alarm clock (POSIX).  */
#define SIGTERM     15  /* Termination (ANSI).  */
#define SIGSTKFLT   16  /* Stack fault.  */
#define SIGCLD      SIGCHLD /* Same as SIGCHLD (System V).  */
#define SIGCHLD     17  /* Child status has changed (POSIX).  */
#define SIGCONT     18  /* Continue (POSIX).  */
#define SIGSTOP     19  /* Stop, unblockable (POSIX).  */
#define SIGTSTP     20  /* Keyboard stop (POSIX).  */
#define SIGTTIN     21  /* Background read from tty (POSIX).  */
#define SIGTTOU     22  /* Background write to tty (POSIX).  */
#define SIGURG      23  /* Urgent condition on socket (4.2 BSD).  */
#define SIGXCPU     24  /* CPU limit exceeded (4.2 BSD).  */
#define SIGXFSZ     25  /* File size limit exceeded (4.2 BSD).  */
#define SIGVTALRM   26  /* Virtual alarm clock (4.2 BSD).  */
#define SIGPROF     27  /* Profiling alarm clock (4.2 BSD).  */
#define SIGWINCH    28  /* Window size change (4.3 BSD, Sun).  */
#define SIGPOLL     SIGIO   /* Pollable event occurred (System V).  */
#define SIGIO       29  /* I/O now possible (4.2 BSD).  */
#define SIGPWR      30  /* Power failure restart (System V).  */
#define SIGSYS      31  /* Bad system call.  */
#define SIGUNUSED   31

#define _NSIG       65  /* Biggest signal number + 1
                   (including real-time signals).  */

#define SIGRTMIN        (__libc_current_sigrtmin ())
#define SIGRTMAX        (__libc_current_sigrtmax ())

/* These are the hard limits of the kernel.  These values should not be
   used directly at user level.  */
#define __SIGRTMIN  32
#define __SIGRTMAX  (_NSIG - 1)

/* The kernel only knows the signals 1 to 31. A set of signals has one bit for
 * each, as with `sigset_t` on the C library. */
#define SIG_COUNT   32
#define SIGBIT(n)   (1u << ((n) - 1))

/* Flags of `struct sigact` */
#define SA_NOCLDSTOP    0x00000001  /* No SIGCHLD when a child stops or continues.  */
#define SA_SIGINFO      0x00000004  /* The handler also receives a `struct siginfo`.  */
#define SA_RESTART      0x10000000  /* Start again the interrupted system call.  */
#define SA_NODEFER      0x40000000  /* Not blocked during its own handler.  */
#define SA_RESETHAND    0x80000000  /* Use the handler only once.  */

/* What sys_sigprocmask() does with its set */
#define SIG_BLOCK       0
#define SIG_UNBLOCK     1
#define SIG_SETMASK     2

/* Why a signal was sent, field `code` of `struct siginfo` */
#define SI_USER         0       /* By a process, with sys_kill() */
#define SI_KERNEL       0x80    /* By the kernel, without any detail */
#define ILL_ILLOPN      2
#define FPE_INTDIV      1       /* Integer divided by zero */
#define FPE_FLTDIV      3       /* Floating-point number divided by zero */
#define FPE_FLTOVF      4
#define FPE_FLTUND      5
#define FPE_FLTRES      6
#define FPE_FLTINV      7
#define SEGV_MAPERR     1       /* Nothing at this address */
#define SEGV_ACCERR     2       /* Not allowed at this address */
#define TRAP_BRKPT      1
#define TRAP_TRACE      2
#define CLD_EXITED      1
#define CLD_KILLED      2
#define CLD_STOPPED     5
#define CLD_CONTINUED   6


#endif /* _KERNEL_SIGNUM_H */
