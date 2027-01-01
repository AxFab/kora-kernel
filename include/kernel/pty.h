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
#ifndef _KERNEL_PTY_H
#define _KERNEL_PTY_H 1

#include <stdint.h>

/*
 * A pseudo-terminal joins a program which draws a terminal, on one side, to the
 * programs used in this terminal, on the other.
 *
 * Each open() of `/dev/ptmx` gives a new one, on the side of the drawing. Then
 * TIOCGPTPEER opens the other side: that's the one which behaves as a keyboard
 * and a screen, with echo and lines. The values are those of Linux, and must be
 * the same as `termios.h` and `sys/ioctl.h` of the C library.
 */

/* Commands, using ioctl (or fcntl) */
#define TCGETS 0x5401
#define TCSETS 0x5402
#define TCSETSW 0x5403 /* Once all the output has been read */
#define TCSETSF 0x5404 /* And forget what hasn't been read of the input */
#define TCFLSH 0x540B /* 0: forget the input, 1: the output, 2: both */
#define TIOCGPGRP 0x540F
#define TIOCSPGRP 0x5410 /* The group which receives the signals: Ctrl+C, size, end */
#define TIOCGWINSZ 0x5413
#define TIOCSWINSZ 0x5414
#define TIOCGPTPEER 0x5441 /* Returns a new descriptor for the programs */

#define NCCS 32
#define VINTR 0
#define VQUIT 1
#define VERASE 2
#define VKILL 3
#define VEOF 4
#define VTIME 5
#define VMIN 6
#define VSTART 8
#define VSTOP 9
#define VSUSP 10
#define VEOL 11
#define VWERASE 14

/* c_iflag */
#define INLCR 0000100
#define IGNCR 0000200
#define ICRNL 0000400

/* c_oflag */
#define OPOST 0000001
#define ONLCR 0000004

/* c_cflag */
#define CS8 0000060
#define CREAD 0000200

/* c_lflag */
#define ISIG 0000001
#define ICANON 0000002
#define ECHO 0000010
#define ECHOE 0000020
#define ECHOK 0000040
#define ECHONL 0000100
#define TOSTOP 0000400 /* SIGTTOU when a process in background writes */
#define ECHOCTL 0001000
#define IEXTEN 0100000

struct termios {
    uint32_t c_iflag;
    uint32_t c_oflag;
    uint32_t c_cflag;
    uint32_t c_lflag;
    uint8_t c_line;
    uint8_t c_cc[NCCS];
    uint32_t c_ispeed;
    uint32_t c_ospeed;
};

struct winsize {
    uint16_t ws_row;
    uint16_t ws_col;
    uint16_t ws_xpixel;
    uint16_t ws_ypixel;
};

void pty_setup();

#endif  /* _KERNEL_PTY_H */
