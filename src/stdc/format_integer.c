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
#include <stddef.h>
#include <string.h>
#include <ctype.h>
#include <kernel/errno.h>
#include <kora/mcrs.h>
#include <kernel/mods.h>

typedef unsigned long long __ulong;

#undef LONG_MAX
#define LONG_MAX  __LONG_MAX__
#undef LONG_MIN
#define LONG_MIN  (-LONG_MAX - 1)
#undef ULONG_MAX
#define ULONG_MAX  (2UL * LONG_MAX + 1)
#undef ULLONG_MAX
#define ULLONG_MAX  (2ULL * __LONG_LONG_MAX__ + 1)

/* TODO define somewhere else */
#define UNSIGNED_MINUS(v)  ((~(v))+1)

#define LOWER 0x20

const char *_utoa_digits =
    "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ+=";
const char *_utoa_digitsX =
    "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz+=";


/* Value of a digit, whatever the case. It's out of any base for the other characters. */
static int __digit(char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'z')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'Z')
        return c - 'A' + 10;
    return 36;
}

/* Read a number, without its sign. All the digits are read even if the value
 * is out of range, `overflow` is then set. */
static __ulong __strtox(const char *str, char **endptr, int base, int *minus, int *overflow)
{
    int v;
    __ulong value = 0;

    *minus = 0;
    *overflow = 0;
    if (endptr)
        (*endptr) = (char *)str;

    while (isspace((unsigned char)*str))
        str++;

    if (*str == '-' || *str == '+')
        *minus = *str++ == '-';

    /* Without any digit behind, the prefix is only a zero */
    if ((base == 0 || base == 16) && str[0] == '0' && (str[1] | LOWER) == 'x' && __digit(str[2]) < 16) {
        base = 16;
        str += 2;
    } else if (base == 0)
        base = str[0] == '0' ? 8 : 10;

    if (__digit(*str) >= base) {
        errno = EINVAL;
        return 0;
    }

    for (; (v = __digit(*str)) < base; str++) {
        if (value > (ULLONG_MAX - v) / base)
            *overflow = 1;
        value = value * base + v;
    }

    if (endptr)
        (*endptr) = (char *)str;

    return value;
}

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=- */

/* Convert ASCII string to floating-point number */
double _PRT(strtod)(const char *nptr, char **endptr);

/* Convert ASCII string to long integer */
long _PRT(strtol)(const char *nptr, char **endptr, int base)
{
    int minus, overflow;
    __ulong value;

    errno = 0;
    if (base != 0 && (base < 2 || base > 36)) {
        errno = EINVAL;
        return 0;
    }

    value = __strtox(nptr, endptr, base, &minus, &overflow);
    if (overflow || value > (__ulong)LONG_MAX + minus) {
        errno = ERANGE;
        return minus ? LONG_MIN : LONG_MAX;
    }

    return (long)(minus ? UNSIGNED_MINUS(value) : value);
}

/* Convert ASCII string to unsigned long integer */
unsigned long _PRT(strtoul)(const char *nptr, char **endptr, int base)
{
    int minus, overflow;
    __ulong value;

    errno = 0;
    if (base != 0 && (base < 2 || base > 36)) {
        errno = EINVAL;
        return 0;
    }

    value = __strtox(nptr, endptr, base, &minus, &overflow);
    if (overflow || value > ULONG_MAX) {
        errno = ERANGE;
        return ULONG_MAX;
    }

    /* The minus sign is valid: the result is the one of an unsigned negation */
    return (unsigned long)(minus ? UNSIGNED_MINUS(value) : value);
}

/* Convert a string to a double */
double _PRT(atof)(const char *nptr);

/* Convert a string to an integer */
int _PRT(atoi)(const char *nptr)
{
    int minus, overflow;
    __ulong value = __strtox(nptr, NULL, 10, &minus, &overflow);
    return (int)(minus ? UNSIGNED_MINUS(value) : value);
}

/* Convert a string to an integer */
long _PRT(atol)(const char *nptr)
{
    int minus, overflow;
    __ulong value = __strtox(nptr, NULL, 10, &minus, &overflow);
    return (long)(minus ? UNSIGNED_MINUS(value) : value);
}

#ifdef __USE_C99
/* Convert a string to an integer */
long long _PRT(atoll)(const char *nptr)
{
    int minus, overflow;
    __ulong value = __strtox(nptr, NULL, 10, &minus, &overflow);
    return (long long)(minus ? UNSIGNED_MINUS(value) : value);
}

/* Convert a string to an integer */
long long _PRT(atoq)(const char *nptr)
{
    int minus, overflow;
    __ulong value = __strtox(nptr, NULL, 10, &minus, &overflow);
    return (long long)(minus ? UNSIGNED_MINUS(value) : value);
}

long long _PRT(strtoll)(const char *nptr, char **endptr, int base)
{
    int minus, overflow;
    __ulong value;

    errno = 0;
    if (base != 0 && (base < 2 || base > 36)) {
        errno = EINVAL;
        return 0;
    }

    value = __strtox(nptr, endptr, base, &minus, &overflow);
    if (overflow || value > (__ulong)LLONG_MAX + minus) {
        errno = ERANGE;
        return minus ? LLONG_MIN : LLONG_MAX;
    }

    return (long long)(minus ? UNSIGNED_MINUS(value) : value);
}

unsigned long long _PRT(strtoull)(const char *nptr, char **endptr, int base)
{
    int minus, overflow;
    __ulong value;

    errno = 0;
    if (base != 0 && (base < 2 || base > 36)) {
        errno = EINVAL;
        return 0;
    }

    value = __strtox(nptr, endptr, base, &minus, &overflow);
    if (overflow || value > ULLONG_MAX) {
        errno = ERANGE;
        return ULLONG_MAX;
    }

    /* The minus sign is valid: the result is the one of an unsigned negation */
    return (unsigned long long)(minus ? UNSIGNED_MINUS(value) : value);
}

#endif


/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=- */

char *_utoa(__ulong value, char *str, int base, const char *digits)
{
    __ulong quot, rem;
    int sp = 0, j = 0;
    char stack[sizeof(__ulong) * 8] = { 0 };

    if (value == 0) {
        str[0] = '0';
        str[1] = '\0';
        return str;
    }

    while (value) {
        quot = value / base;
        rem = value % base;
        stack[sp++] = digits[rem];
        value = quot;
    }

    str [sp] = '\0';

    while (sp > 0) {
        --sp;
        str [j++] = stack[sp];
    }

    return str;
}


/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=- */

char *_PRT(itoa)(int value, char *str, int base)
{
    char *ptr = str;
    if (base < 2 || base > 36)
        return NULL;

    if (base == 10 && value < 0) {
        *(str++) = '-';
        _utoa(UNSIGNED_MINUS((__ulong)value), str, base, _utoa_digits);
        return ptr;
    }

    _utoa((unsigned int)value, str, base, _utoa_digits);
    return ptr;
}

EXPORT_SYMBOL(atoi, 0);
EXPORT_SYMBOL(atol, 0);
EXPORT_SYMBOL(strtoul, 0);
EXPORT_SYMBOL(strtol, 0);
