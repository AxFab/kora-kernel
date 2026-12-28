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
#include <ctype.h>
#include <string.h>
#include <stdarg.h>
#include <bits/libio.h>
#include <kora/mcrs.h>

#undef isdigit

#undef INT_MAX
#define INT_MAX  __INT_MAX__
#undef INT_MIN
#define INT_MIN  (-INT_MAX - 1)

#define __long long long
char *_utoa(unsigned __long, char *, int, const char *);

typedef union format_arg {
    void *p;
    unsigned __long i;
    signed __long s;
    long double f;
} format_arg_t;


typedef struct format_spec {
    int field_;
    int flag_;
    int type_;
    int precis_;
} format_spec_t;
extern const char *_utoa_digits;
extern const char *_utoa_digitsX;

#define ALT_FORM   (1<<('#'-' '))
#define ZERO_PAD   (1<<('0'-' '))
#define LEFT_ADJ   (1<<('-'-' '))
#define PAD_POS    (1<<(' '-' '))
#define MARK_POS   (1<<('+'-' '))
#define GROUPED    (1<<('\''-' '))

#define FLAGMASK (ALT_FORM|ZERO_PAD|LEFT_ADJ|PAD_POS|MARK_POS|GROUPED)


#if UINT_MAX == ULONG_MAX
#define LONG_IS_INT
#endif

#if SIZE_MAX != ULONG_MAX || UINTMAX_MAX != ULLONG_MAX
#define ODD_TYPES
#endif

enum {
    BARE, LPRE, LLPRE, HPRE, HHPRE, BIGLPRE,
    ZTPRE, JPRE,
    STOP,
    PTR, INT, UINT, ULLONG,
#ifndef LONG_IS_INT
    LONG, ULONG,
#else
#define LONG INT
#define ULONG UINT
#endif
    SHORT, USHORT, CHAR, UCHAR,
#ifdef ODD_TYPES
    LLONG, SIZET, IMAX, UMAX, PDIFF, UIPTR,
#else
#define LLONG ULLONG
#define SIZET ULONG
#define IMAX LLONG
#define UMAX ULLONG
#define PDIFF LONG
#define UIPTR ULONG
#endif
    DBL, LDBL,
    NOARG,
    MAXSTATE
};

#define _I(x) [(x)-'A']
/* Define parsing state table */
static const char state[]_I('z' + 1) = {
    {
        /* BARE */
        _I('d') = INT,   _I('i') = INT,
        _I('o') = UINT,  _I('u') = UINT,  _I('x') = UINT,  _I('X') = UINT,
        _I('e') = DBL,   _I('E') = DBL,   _I('f') = DBL,   _I('F') = DBL,
        _I('g') = DBL,   _I('G') = DBL,   _I('a') = DBL,   _I('A') = DBL,
        _I('c') = CHAR,  _I('C') = INT,
        _I('s') = PTR,   _I('S') = PTR,   _I('p') = UIPTR, _I('n') = PTR,
        _I('m') = NOARG, _I('l') = LPRE,  _I('h') = HPRE,  _I('L') = BIGLPRE,
        _I('z') = ZTPRE, _I('j') = JPRE,  _I('t') = ZTPRE,
    },
    {
        /* LPRE */
        _I('d') = LONG,  _I('i') = LONG,
        _I('o') = ULONG, _I('u') = ULONG, _I('x') = ULONG, _I('X') = ULONG,
        _I('e') = DBL,   _I('E') = DBL,   _I('f') = DBL,   _I('F') = DBL,
        _I('g') = DBL,   _I('G') = DBL,   _I('a') = DBL,   _I('A') = DBL,
        _I('c') = CHAR,  _I('s') = PTR,   _I('n') = PTR,   _I('l') = LLPRE,
    },
    {
        /* LLPRE */
        _I('d') = LLONG, _I('i') = LLONG,
        _I('o') = ULLONG, _I('u') = ULLONG, _I('x') = ULLONG, _I('X') = ULLONG,
        _I('n') = PTR,
    },
    {
        /* HPRE */
        _I('d') = SHORT, _I('i') = SHORT,
        _I('o') = USHORT, _I('u') = USHORT, _I('x') = USHORT, _I('X') = USHORT,
        _I('n') = PTR,   _I('h') = HHPRE,
    },
    {
        /* HHPRE */
        _I('d') = CHAR,  _I('i') = CHAR,
        _I('o') = UCHAR, _I('u') = UCHAR, _I('x') = UCHAR, _I('X') = UCHAR,
        _I('n') = PTR,
    },
    {
        /* BIGLPRE */
        _I('e') = LDBL,  _I('E') = LDBL,  _I('f') = LDBL,  _I('F') = LDBL,
        _I('g') = LDBL,  _I('G') = LDBL,  _I('a') = LDBL,  _I('A') = LDBL,
        _I('n') = PTR,
    },
    {
        /* ZTPRE */
        _I('d') = PDIFF, _I('i') = PDIFF,
        _I('o') = SIZET, _I('u') = SIZET, _I('x') = SIZET, _I('X') = SIZET,
        _I('n') = PTR,
    },
    {
        /* JPRE */
        _I('d') = IMAX,  _I('i') = IMAX,
        _I('o') = UMAX,  _I('u') = UMAX,  _I('x') = UMAX,  _I('X') = UMAX,
        _I('n') = PTR,
    },
};

static inline void pop_arg(format_arg_t *arg, int type, va_list *ap)
{
    /* Give the compiler a hint for optimizing the switch. */
    if ((unsigned)type > MAXSTATE)
        return;

    switch (type) {
    case PTR:
        arg->p = va_arg(*ap, void *);
        break;
    case INT:
        arg->s = va_arg(*ap, int);
        break;
    case UINT:
        arg->i = va_arg(*ap, unsigned int);
        break;
    case SHORT:
        arg->s = (short)va_arg(*ap, int);
        break;
    case USHORT:
        arg->i = (unsigned short)va_arg(*ap, int);
        break;
    case CHAR:
        arg->s = (signed char)va_arg(*ap, int);
        break;
    case UCHAR:
        arg->i = (unsigned char)va_arg(*ap, int);
        break;
    case DBL:
        arg->f = va_arg(*ap, double);
        break;
    case LDBL:
        arg->f = va_arg(*ap, long double);
        break;
#ifndef LONG_IS_INT
    case LONG:
        arg->s = va_arg(*ap, long);
        break;
    case ULONG:
        arg->i = va_arg(*ap, unsigned long);
        break;
#endif
    case ULLONG:
        arg->i = va_arg(*ap, unsigned long long);
        break;
#ifdef ODD_TYPES
    case LLONG:
        arg->s = va_arg(*ap, long long);
        break;
    case SIZET:
        arg->i = va_arg(*ap, size_t);
        break;
    case IMAX:
        arg->s = va_arg(*ap, intmax_t);
        break;
    case UMAX:
        arg->i = va_arg(*ap, uintmax_t);
        break;
    case PDIFF:
        arg->i = va_arg(*ap, ptrdiff_t);
        break;
    case UIPTR:
        arg->i = (uintptr_t)va_arg(*ap, void *);
        break;
#endif
    }
}

/* Read an unsigned decimal number */
static inline int read_number(const char **ptr)
{
    int value = 0;
    const char *str = *ptr;
    for (; *str >= '0' && *str <= '9'; str++)
        value = value > (INT_MAX - 9) / 10 ? INT_MAX : value * 10 + (*str - '0');
    *ptr = str;
    return value;
}

static inline int read_format_specifier(format_spec_t *sb, const char **ptr,
                                        va_list *ap)
{
    int ty;
    const char *str = *ptr;

    memset(sb, 0, sizeof(format_spec_t));
    if (isdigit(str[0]) && str[1] == '$') {
        /* FIXME change arg position */
    }

    /* Read modifier flags */
    for (sb->flag_ = 0; *str >= ' ' && *str <= '0' &&
         ((1 << (*str - ' ')) & FLAGMASK); str++)
        sb->flag_ |= ((1 << (*str - ' ')) & FLAGMASK);


    /* Read field width */
    if (*str == '*') {
        str++;
        sb->field_ = va_arg(*ap, int);
        if (sb->field_ < 0) {
            /* A flag followed by the width */
            sb->flag_ |= LEFT_ADJ;
            sb->field_ = sb->field_ == INT_MIN ? INT_MAX : -sb->field_;
        }
    } else
        sb->field_ = read_number(&str);

    /* Read precision */
    if (str[0] == '.' && str[1] == '*') {
        str += 2;
        sb->precis_ = va_arg(*ap, int);
    } else if (str[0] == '.') {
        str++;
        sb->precis_ = read_number(&str);
    } else
        sb->precis_ = -1;

    /* Format specifier state machine */
    ty = BARE;
    do {
        if (*str < 'A' || *str > 'z')
            return -1;

        ty = state[ty]_I(*(str++));
    } while (ty - 1 < STOP);

    sb->type_ = ty;

    if (!ty)
        return -1;

    /* Check validity of argument type */

    *ptr = str;
    return 0;
}

/* Write the same character several times */
static int format_pad(FILE *fp, char ch, int count)
{
    for (; count > 0; --count) {
        if (fp->write(fp, &ch, 1) < 0)
            return -1;
    }
    return 0;
}

/* Write some characters, padded with spaces up to the field width */
static int format_text(FILE *fp, const format_spec_t *sb, const char *str, int len)
{
    int pad = sb->field_ - len;
    if (!(sb->flag_ & LEFT_ADJ) && format_pad(fp, ' ', pad) < 0)
        return -1;
    if (len > 0 && fp->write(fp, str, len) < 0)
        return -1;
    if ((sb->flag_ & LEFT_ADJ) && format_pad(fp, ' ', pad) < 0)
        return -1;
    return 0;
}

/* Write an integer: spaces, sign or base, zeros, digits then spaces */
static int format_integer(FILE *fp, const format_spec_t *sb, int conv, unsigned __long value, int minus)
{
    char tmp[sizeof(value) * 8 + 1];
    char prefix[2];
    int base = 10, plen = 0, len = 0, zeros, pad;

    if (conv == 'x' || conv == 'X' || conv == 'p')
        base = 16;
    else if (conv == 'o')
        base = 8;

    /* Zero has no digits at all if the precision is zero */
    if (value != 0 || sb->precis_ != 0) {
        _utoa(value, tmp, base, conv == 'X' ? _utoa_digitsX : _utoa_digits);
        len = strlen(tmp);
    }
    zeros = MAX(0, sb->precis_ - len);

    if (conv == 'd' || conv == 'i') {
        if (minus)
            prefix[plen++] = '-';
        else if (sb->flag_ & MARK_POS)
            prefix[plen++] = '+';
        else if (sb->flag_ & PAD_POS)
            prefix[plen++] = ' ';
    } else if (base == 16 && (conv == 'p' || ((sb->flag_ & ALT_FORM) && value != 0))) {
        prefix[plen++] = '0';
        prefix[plen++] = conv == 'X' ? 'X' : 'x';
    } else if (base == 8 && (sb->flag_ & ALT_FORM) && zeros == 0 && (len == 0 || tmp[0] != '0'))
        zeros = 1;

    /* The zeros can also fill the field, unless there is a precision */
    pad = sb->field_ - plen - zeros - len;
    if ((sb->flag_ & ZERO_PAD) && sb->precis_ < 0 && pad > 0) {
        zeros += pad;
        pad = 0;
    }

    if (!(sb->flag_ & LEFT_ADJ) && format_pad(fp, ' ', pad) < 0)
        return -1;
    if (plen > 0 && fp->write(fp, prefix, plen) < 0)
        return -1;
    if (format_pad(fp, '0', zeros) < 0)
        return -1;
    if (len > 0 && fp->write(fp, tmp, len) < 0)
        return -1;
    if ((sb->flag_ & LEFT_ADJ) && format_pad(fp, ' ', pad) < 0)
        return -1;
    return 0;
}

/** Format and print a string into a FILE interface.
 *
 * @fp  A pointer to a FILE structure that will serve as writing interface.
 * @str  The string to format and print.
 * @ap  A var arg interface to fetch paramater to format the string.
 *
 * This method is the more generic of all print methods, for this reason all
 * other print formating methods are build using this implementation.
 */
int _PRT(vfprintf)(FILE *fp, const char *str, va_list ap)
{
    int lg, minus;
    char ch;
    format_arg_t arg;
    char *mxs;
    format_spec_t sb;

    FLOCK(fp);
    fp->count_ = 0;

    while (*str) {

        /* Write litteral characters */
        if (*str != '%') {
            mxs = strchr(str, '%');
            lg = (mxs == NULL) ? (int)strlen(str) : (int)(mxs - str);
            if (fp->write(fp, str, lg) < 0)
                return -1;

            str += lg;
            continue;

            /* Handle %% escape code */
        } else if (str[1] == '%') {
            if (fp->write(fp, str, 1) < 0)
                return -1;

            str += 2;
            continue;
        }

        /* Read format specifier */
        str++;

        if (read_format_specifier(&sb, &str, &ap) < 0)
            return -1;


        if (sb.flag_ & LEFT_ADJ)
            sb.flag_ &= ~ZERO_PAD;

        pop_arg(&arg, sb.type_, &ap);

        switch (str[-1]) {
        case 'n':
            /* Read but ignored: the kernel never writes through a format */
            break;

        case 'p':
            if (!(sb.flag_ & LEFT_ADJ))
                sb.flag_ |= ZERO_PAD;
            sb.precis_ = -1;
            /* fallthrough */
        case 'x':
        case 'X':
        case 'o':
        case 'u':
            if (format_integer(fp, &sb, str[-1], arg.i, 0) < 0)
                return -1;
            break;

        case 'd':
        case 'i':
            minus = arg.s < 0;
            if (format_integer(fp, &sb, str[-1], minus ? 0 - arg.i : arg.i, minus) < 0)
                return -1;
            break;

        case 'c':
            ch = (char)arg.s;
            if (format_text(fp, &sb, &ch, 1) < 0)
                return -1;
            break;

        case 's':
            if (arg.p == NULL)
                arg.p = "(null)";

            /* The string can be without final zero if there is a precision */
            lg = sb.precis_ < 0 ? strlen(arg.p) : strnlen(arg.p, sb.precis_);
            if (format_text(fp, &sb, arg.p, lg) < 0)
                return -1;
            break;
        }
    }

    FUNLOCK(fp);
    return fp->count_;
}
