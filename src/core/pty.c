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
#include <kernel/stdc.h>
#include <kernel/pty.h>
#include <kernel/tasks.h>
#include <kernel/memory.h>
#include <kernel/vfs.h>
#include <kernel/errno.h>
#include <kernel/signum.h>

#define PTY_INPUT 4096
#define PTY_OUTPUT 8192

/* The input has the bytes given by the keyboard, and marks */
#define PTY_EOL 0x100 /* Last byte of a line */
#define PTY_EOF 0x200 /* End of file, without any byte */

enum { PTY_MASTER = 0, PTY_SLAVE = 1 };

/* The master is the program which draws the terminal, the slaves are those used
 * inside of the terminal. Nothing here is called by an interruption. */
typedef struct pty pty_t;
struct pty {
    mtx_t mutex;
    cnd_t in_filled;
    cnd_t out_filled;
    cnd_t out_freed;
    atomic_int refs; // One for each inode
    unsigned no;
    int files[2]; // Descriptors of each side
    bool used; // A slave has been opened
    int group; // Processes which receive the signals, or zero
    int shell; // The first group, nobody could continue it: see pty_type()

    struct termios tio;
    struct winsize size;

    uint16_t input[PTY_INPUT];
    int in_first;
    int in_count;
    int in_ready; // Can be read, the rest is the line which is being written

    char output[PTY_OUTPUT];
    int out_first;
    int out_count;
};

#define PTY_LENGTH ALIGN_UP(sizeof(pty_t), PAGE_SIZE)

static struct {
    mtx_t mutex;
    inode_t *ino;
    unsigned last_no;
} ptmx;

static ino_ops_t pty_ops;
static fl_ops_t pty_fops;

static const struct termios pty_default = {
    .c_iflag = ICRNL,
    .c_oflag = OPOST | ONLCR,
    .c_cflag = CS8 | CREAD,
    .c_lflag = ISIG | ICANON | ECHO | ECHOE | ECHOK | ECHOCTL | IEXTEN,
    .c_cc = {
        [VINTR] = 0x03,
        [VQUIT] = 0x1c,
        [VERASE] = 0x7f,
        [VKILL] = 0x15,
        [VEOF] = 0x04,
        [VMIN] = 1,
        [VSTART] = 0x11,
        [VSTOP] = 0x13,
        [VSUSP] = 0x1a,
        [VWERASE] = 0x17,
    },
};

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */
/* From the programs to the terminal, everything is called with the mutex */

/* Add those bytes all together, or none of them */
static bool pty_output(pty_t *pty, const char *buf, int len)
{
    if (PTY_OUTPUT - pty->out_count < len)
        return false;
    for (int i = 0; i < len; ++i)
        pty->output[(pty->out_first + pty->out_count++) % PTY_OUTPUT] = buf[i];
    return true;
}

static bool pty_put(pty_t *pty, char c)
{
    if (c == '\n' && pty->tio.c_oflag & OPOST && pty->tio.c_oflag & ONLCR)
        return pty_output(pty, "\r\n", 2);
    return pty_output(pty, &c, 1);
}

/* Show what is typed. If there is no more space it's lost: we can't wait for the
 * terminal, that's the one which is writing. */
static void pty_echo(pty_t *pty, unsigned char c)
{
    if (c == '\n' ? pty->tio.c_lflag & (ECHO | ECHONL) : pty->tio.c_lflag & ECHO) {
        if ((c < ' ' && c != '\n' && c != '\t') || c == 0x7f) {
            if (pty->tio.c_lflag & ECHOCTL) {
                char text[] = { '^', c ^ 0x40 };
                pty_output(pty, text, 2);
                return;
            }
        }
        pty_put(pty, c);
    }
}

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */
/* From the keyboard to the programs, everything is called with the mutex */

static uint16_t *pty_input_at(pty_t *pty, int idx)
{
    return &pty->input[(pty->in_first + idx) % PTY_INPUT];
}

/* Remove the last character of the line, all its bytes with UTF-8. Return the
 * character (or its first byte), or zero if there is none. */
static int pty_erase(pty_t *pty)
{
    int c = 0;
    while (pty->in_count > pty->in_ready) {
        c = *pty_input_at(pty, --pty->in_count);
        if ((c & 0xC0) != 0x80)
            break;
    }
    if (c == 0 || (pty->tio.c_lflag & (ECHO | ECHOE)) != (ECHO | ECHOE))
        return c;

    // How many columns were used? Asian characters and pictures have two
    bool two = (c < ' ' && c != '\t' && pty->tio.c_lflag & ECHOCTL) || (c >= 0xE3 && c <= 0xED) || c >= 0xF0;
    pty_output(pty, "\b \b\b \b", two ? 6 : 3);
    return c;
}

static void pty_erase_word(pty_t *pty)
{
    bool found = false;
    while (pty->in_count > pty->in_ready) {
        int c = *pty_input_at(pty, pty->in_count - 1);
        if (c == ' ' || c == '\t') {
            if (found)
                break;
        } else
            found = true;
        pty_erase(pty);
    }
}

static void pty_commit(pty_t *pty)
{
    pty->in_ready = pty->in_count;
    cnd_broadcast(&pty->in_filled);
}

/* Add a byte or a mark, the last place is kept for the end of the line */
static bool pty_store(pty_t *pty, int value)
{
    int limit = value & (PTY_EOL | PTY_EOF) ? PTY_INPUT : PTY_INPUT - 1;
    if (pty->in_count >= limit)
        return false;
    *pty_input_at(pty, pty->in_count++) = value;
    return true;
}

/* Handle a byte of the keyboard. Return false if there is no space for it. */
static bool pty_type(pty_t *pty, unsigned char c)
{
    const struct termios *tio = &pty->tio;
    const uint8_t *cc = tio->c_cc;
    if (c == '\r') {
        if (tio->c_iflag & IGNCR)
            return true;
        if (tio->c_iflag & ICRNL)
            c = '\n';
    } else if (c == '\n' && tio->c_iflag & INLCR)
        c = '\r';

    if (tio->c_lflag & ISIG && c != 0 && (c == cc[VINTR] || c == cc[VQUIT] || c == cc[VSUSP])) {
        pty_echo(pty, c);
        pty->in_count = pty->in_ready;
        if (c == cc[VINTR] || c == cc[VQUIT])
            task_raise_group(pty->group, c == cc[VINTR] ? SIGINT : SIGQUIT, NULL);
        else // A shell must put a command in another group before it can be stopped
            task_suspend_group(pty->group, pty->group == pty->shell);
        return true;
    }

    if ((tio->c_lflag & ICANON) == 0) {
        if (!pty_store(pty, c))
            return false;
        pty_echo(pty, c);
        pty_commit(pty);
        return true;
    }

    if (c != 0 && c == cc[VERASE])
        pty_erase(pty);
    else if (c != 0 && c == cc[VWERASE] && tio->c_lflag & IEXTEN)
        pty_erase_word(pty);
    else if (c != 0 && c == cc[VKILL])
        while (pty_erase(pty) != 0);
    else if (c != 0 && c == cc[VEOF]) {
        if (!pty_store(pty, PTY_EOF))
            return false;
        pty_commit(pty);
    } else if (c == '\n' || (c != 0 && c == cc[VEOL])) {
        if (!pty_store(pty, c | PTY_EOL))
            return false;
        pty_echo(pty, c);
        pty_commit(pty);
    } else if (pty_store(pty, c))
        pty_echo(pty, c);
    else if (pty->in_ready > 0)
        return false; // Some space comes back when a program reads
    else
        pty_output(pty, "\a", 1); // This line is too long
    return true;
}

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */
/* Side of the terminal */

/* Read what the programs have written, zero once they have all closed it */
static int pty_master_read(pty_t *pty, char *buf, size_t len, int flags)
{
    while (pty->out_count == 0) {
        if (pty->used && pty->files[PTY_SLAVE] == 0)
            return 0;
        if (pty->files[PTY_MASTER] == 0) { // Closed by another thread
            errno = EBADF;
            return -1;
        }
        if (flags & IO_NOBLOCK) {
            errno = EWOULDBLOCK;
            return -1;
        }
        if (cnd_wait_intr(&pty->out_filled, &pty->mutex, NULL) == EINTR) {
            errno = EINTR;
            return -1;
        }
    }
    int bytes = MIN((int)MIN(len, PTY_OUTPUT), pty->out_count);
    for (int i = 0; i < bytes; ++i)
        buf[i] = pty->output[(pty->out_first + i) % PTY_OUTPUT];
    pty->out_first = (pty->out_first + bytes) % PTY_OUTPUT;
    pty->out_count -= bytes;
    cnd_broadcast(&pty->out_freed);
    return bytes;
}

/* Never waits: a terminal must stay alive when a program doesn't read */
static int pty_master_write(pty_t *pty, const char *buf, size_t len)
{
    size_t bytes = 0;
    while (bytes < len && pty_type(pty, buf[bytes]))
        bytes++;
    if (pty->out_count > 0)
        cnd_broadcast(&pty->out_filled);
    if (bytes == 0 && len > 0) {
        errno = EWOULDBLOCK;
        return -1;
    }
    return bytes;
}

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */
/* Side of the programs */

/* The terminal is used by another group than ours */
static bool pty_background(pty_t *pty)
{
    return pty->group != 0 && signal_group(__current) != (size_t)pty->group;
}

static int pty_slave_read(pty_t *pty, char *buf, size_t len, int flags)
{
    if (len == 0)
        return 0;
    for (;;) {
        // What is typed isn't for us. Once continued, the read starts again.
        if (pty_background(pty) && pty->files[PTY_MASTER] > 0) {
            bool stop = signal_group(__current) != (size_t)pty->shell && signal_background(SIGTTIN);
            errno = stop ? EINTR : EIO;
            return -1;
        }
        if (pty->in_ready > 0)
            break;
        if (pty->files[PTY_MASTER] == 0)
            return 0;
        if (flags & IO_NOBLOCK) {
            errno = EWOULDBLOCK;
            return -1;
        }
        const struct termios *tio = &pty->tio;
        if (tio->c_lflag & ICANON || tio->c_cc[VMIN] > 0) {
            if (cnd_wait_intr(&pty->in_filled, &pty->mutex, NULL) == EINTR) {
                errno = EINTR;
                return -1;
            }
            continue;
        }
        // Only wait for some tenths of a second
        long delay = tio->c_cc[VTIME] * 100L;
        struct timespec limit = { .tv_sec = delay / 1000, .tv_nsec = delay % 1000 * 1000000 };
        int ret = delay == 0 ? thrd_timedout : cnd_wait_intr(&pty->in_filled, &pty->mutex, &limit);
        if (ret == EINTR && pty->in_ready == 0) {
            errno = EINTR;
            return -1;
        }
        if (ret != 0)
            break;
    }

    // A read gives one line at most, or all we have without lines
    bool lines = pty->tio.c_lflag & ICANON;
    size_t bytes = 0;
    while (pty->in_ready > 0 && bytes < len) {
        int value = *pty_input_at(pty, 0);
        if (value & PTY_EOF && lines && bytes > 0) {
            // Ends this read. A `^D` which is alone gives the end of file.
            pty->in_first = (pty->in_first + 1) % PTY_INPUT;
            pty->in_count--;
            pty->in_ready--;
            break;
        }
        pty->in_first = (pty->in_first + 1) % PTY_INPUT;
        pty->in_count--;
        pty->in_ready--;
        if ((value & PTY_EOF) == 0)
            buf[bytes++] = value;
        if (value & (PTY_EOL | PTY_EOF) && lines)
            break;
    }
    return bytes;
}

static int pty_slave_write(pty_t *pty, const char *buf, size_t len, int flags)
{
    size_t bytes = 0;
    if (pty->tio.c_lflag & TOSTOP && pty_background(pty) && pty->files[PTY_MASTER] > 0
        && signal_group(__current) != (size_t)pty->shell && signal_background(SIGTTOU)) {
        errno = EINTR;
        return -1;
    }
    while (bytes < len) {
        if (pty->files[PTY_MASTER] == 0) {
            errno = EIO;
            return bytes > 0 ? (int)bytes : -1;
        }
        if (pty_put(pty, buf[bytes])) {
            bytes++;
            continue;
        }
        cnd_broadcast(&pty->out_filled);
        if (flags & IO_NOBLOCK)
            break;
        if (cnd_wait_intr(&pty->out_freed, &pty->mutex, NULL) == EINTR) {
            errno = EINTR;
            return bytes > 0 ? (int)bytes : -1;
        }
    }
    cnd_broadcast(&pty->out_filled);
    if (bytes == 0 && len > 0) {
        errno = EWOULDBLOCK;
        return -1;
    }
    return bytes;
}

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */
/* Commands */

static void pty_set_termios(pty_t *pty, const struct termios *tio)
{
    bool lines = pty->tio.c_lflag & ICANON;
    pty->tio = *tio;
    // Without lines, there is no reason to wait for the end of this one
    if (lines && (tio->c_lflag & ICANON) == 0)
        pty_commit(pty);
    // How long the readers must wait could have changed
    cnd_broadcast(&pty->in_filled);
}

/* Open the side of the programs */
static int pty_open_slave(pty_t *pty)
{
    inode_t *ino = vfs_inode(pty->no * 2 + PTY_SLAVE, FL_FRM, ptmx.ino->dev, &pty_ops);
    if (ino->drv_data == NULL) {
        atomic_inc(&pty->refs);
        ino->mode = 0620;
        ino->fops = &pty_fops;
        ino->drv_data = pty;
    }
    mtx_unlock(&pty->mutex); // Locked again by pty_usage()
    file_t *file = file_from_inode(ino, VM_RW);
    vfs_close_inode(ino);
    int fd = resx_put(__current->fset, RESX_FILE, file, (void *)file_close);
    mtx_lock(&pty->mutex);
    return fd;
}

/* The parameters are read before the mutex, and written after */
static int pty_ioctl(inode_t *ino, int cmd, void **params)
{
    pty_t *pty = ino->drv_data;
    void *param = params[0];
    union {
        struct termios tio;
        struct winsize size;
        int group;
    } data;
    size_t input = 0, output = 0;
    switch (cmd) {
    case TCGETS:
        output = sizeof(data.tio);
        break;
    case TCSETS:
    case TCSETSW:
    case TCSETSF:
        input = sizeof(data.tio);
        break;
    case TIOCGWINSZ:
        output = sizeof(data.size);
        break;
    case TIOCSWINSZ:
        input = sizeof(data.size);
        break;
    case TIOCGPGRP:
        output = sizeof(data.group);
        break;
    case TIOCSPGRP:
        input = sizeof(data.group);
        break;
    }
    if (input > 0 && copy_from_user(&data, param, input) != 0)
        return -1;
    if (output > 0 && check_user(param, output, VM_WR) != 0)
        return -1;

    int ret = 0;
    mtx_lock(&pty->mutex);
    switch (cmd) {
    case TCGETS:
        data.tio = pty->tio;
        break;
    case TCSETSW:
    case TCSETSF:
        // The terminal itself can't wait for its own reads
        while (ino->no % 2 == PTY_SLAVE && pty->out_count > 0 && pty->files[PTY_MASTER] > 0) {
            if (cnd_wait_intr(&pty->out_freed, &pty->mutex, NULL) == EINTR) {
                errno = EINTR;
                ret = -1;
                break;
            }
        }
        if (ret != 0)
            break;
        if (cmd == TCSETSF)
            pty->in_count = pty->in_ready = 0;
        pty_set_termios(pty, &data.tio);
        break;
    case TCSETS:
        pty_set_termios(pty, &data.tio);
        break;
    case TCFLSH:
        if ((size_t)param > 2) {
            errno = EINVAL;
            ret = -1;
            break;
        }
        if ((size_t)param != 1)
            pty->in_count = pty->in_ready = 0;
        if ((size_t)param != 0) {
            pty->out_count = 0;
            cnd_broadcast(&pty->out_freed);
        }
        break;
    case TIOCGWINSZ:
        data.size = pty->size;
        break;
    case TIOCSWINSZ:
        if (memcmp(&pty->size, &data.size, sizeof(data.size)) != 0)
            task_raise_group(pty->group, SIGWINCH, NULL);
        pty->size = data.size;
        break;
    case TIOCGPGRP:
        data.group = pty->group;
        break;
    case TIOCSPGRP:
        // Zero is for nobody
        if (data.group < 0 || (data.group > 0 && !task_raise_group(data.group, 0, NULL))) {
            errno = data.group < 0 ? EINVAL : EPERM;
            ret = -1;
            break;
        }
        pty->group = data.group;
        if (pty->shell == 0)
            pty->shell = data.group;
        // Some readers might be in background now
        cnd_broadcast(&pty->in_filled);
        break;
    case TIOCGPTPEER:
        if (ino->no % 2 == PTY_MASTER) {
            ret = pty_open_slave(pty);
            break;
        }
        // fall through
    default:
        errno = EINVAL;
        ret = -1;
        break;
    }
    mtx_unlock(&pty->mutex);
    if (ret == 0 && output > 0)
        return copy_to_user(param, &data, output);
    return ret;
}

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */
/* Files */

static int pty_read(inode_t *ino, char *buf, size_t len, xoff_t off, int flags)
{
    (void)off;
    pty_t *pty = ino->drv_data;
    mtx_lock(&pty->mutex);
    int ret = ino->no % 2 == PTY_MASTER ? pty_master_read(pty, buf, len, flags)
              : pty_slave_read(pty, buf, len, flags);
    mtx_unlock(&pty->mutex);
    if (ret >= 0)
        errno = 0;
    return ret;
}

static int pty_write(inode_t *ino, const char *buf, size_t len, xoff_t off, int flags)
{
    (void)off;
    pty_t *pty = ino->drv_data;
    mtx_lock(&pty->mutex);
    int ret = ino->no % 2 == PTY_MASTER ? pty_master_write(pty, buf, len)
              : pty_slave_write(pty, buf, len, flags);
    mtx_unlock(&pty->mutex);
    if (ret >= 0)
        errno = 0;
    return ret;
}

static void pty_usage(inode_t *ino, int flags, int use)
{
    (void)flags;
    pty_t *pty = ino->drv_data;
    int side = ino->no % 2;
    mtx_lock(&pty->mutex);
    pty->files[side] += use;
    if (side == PTY_SLAVE)
        pty->used = true;
    if (pty->files[side] == 0) {
        // Nobody on this side: wake up those who wait for it
        cnd_broadcast(&pty->in_filled);
        cnd_broadcast(&pty->out_filled);
        cnd_broadcast(&pty->out_freed);
        if (side == PTY_MASTER) {
            task_raise_group(pty->group, SIGHUP, NULL);
            task_raise_group(pty->group, SIGCONT, NULL); // To see it, even if it's stopped
        }
    }
    mtx_unlock(&pty->mutex);
}

static void pty_destroy(inode_t *ino)
{
    pty_t *pty = ino->drv_data;
    if (atomic_xadd(&pty->refs, -1) != 1)
        return;
    mtx_destroy(&pty->mutex);
    cnd_destroy(&pty->in_filled);
    cnd_destroy(&pty->out_filled);
    cnd_destroy(&pty->out_freed);
    kunmap(pty, PTY_LENGTH);
}

static fl_ops_t pty_fops = {
    .read = pty_read,
    .write = pty_write,
    .usage = pty_usage,
    .destroy = pty_destroy,
};

static ino_ops_t pty_ops = {
    .ioctl = pty_ioctl,
};

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */
/* Device */

/* Each open of the device gives a new terminal */
static inode_t *ptmx_open(inode_t *ino)
{
    pty_t *pty = kmap(PTY_LENGTH, NULL, 0, VM_RW);
    memset(pty, 0, PTY_LENGTH);
    mtx_init(&pty->mutex, mtx_plain);
    cnd_init(&pty->in_filled);
    cnd_init(&pty->out_filled);
    cnd_init(&pty->out_freed);
    pty->refs = 1;
    pty->tio = pty_default;
    pty->size.ws_col = 80;
    pty->size.ws_row = 24;

    mtx_lock(&ptmx.mutex);
    pty->no = ++ptmx.last_no;
    mtx_unlock(&ptmx.mutex);
    inode_t *file = vfs_inode(pty->no * 2 + PTY_MASTER, FL_FRM, ino->dev, &pty_ops);
    file->mode = ino->mode;
    file->fops = &pty_fops;
    file->drv_data = pty;
    return file;
}

static ino_ops_t ptmx_ops = {
    .open = ptmx_open,
};

void pty_setup()
{
    mtx_init(&ptmx.mutex, mtx_plain);
    ptmx.last_no = 0; // The first terminal has the inodes 2 and 3
    ptmx.ino = vfs_inode(1, FL_FRM, NULL, &ptmx_ops);
    ptmx.ino->dev->devclass = kstrdup("Terminal");
    vfs_mkdev(ptmx.ino, "ptmx");
}
