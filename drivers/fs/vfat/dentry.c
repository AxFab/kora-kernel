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
#include "vfat.h"

/* Names are at most 8 upper case letters and 3 for the extension. When it's not
 * enough, some entries before it hold the real name, and the short one becomes an
 * alias (`LONGNA~1.TXT`). */

static char fat_upper(char c)
{
    return c >= 'a' && c <= 'z' ? c - 'a' + 'A' : c;
}

static char fat_lower(char c)
{
    return c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c;
}

/* Characters of the short names, except the letters */
static bool fat_is_short_char(char c)
{
    return (c >= '0' && c <= '9') || (c != '\0' && strchr("!#$%&'()-@^_`{}~", c) != NULL);
}

/* Others systems can't distinguish those names */
bool fat_same_name(const char *a, const char *b)
{
    while (*a != '\0' && fat_upper(*a) == fat_upper(*b)) {
        ++a;
        ++b;
    }
    return *a == *b;
}

/* Without the page code, we can't know the meaning of the characters after 127 */
static char *fat_put_char(char *name, uint8_t c, bool lower)
{
    if (c < 0x80)
        *(name++) = lower ? fat_lower(c) : (char)c;
    else {
        *(name++) = (char)(0xC0 | (c >> 6));
        *(name++) = (char)(0x80 | (c & 0x3F));
    }
    return name;
}

void fat_read_short(const fat_entry_t *en, char *name, bool lower)
{
    int base = 8, ext = 3;
    while (base > 0 && en->DIR_Name[base - 1] == ' ')
        --base;
    while (ext > 0 && en->DIR_Name[8 + ext - 1] == ' ')
        --ext;
    for (int i = 0; i < base; ++i) {
        uint8_t c = en->DIR_Name[i];
        if (i == 0 && c == FAT_ENTRY_E5)
            c = 0xE5;
        name = fat_put_char(name, c, lower && (en->DIR_NTRes & FAT_LOWER_BASE));
    }
    if (ext > 0)
        *(name++) = '.';
    for (int i = 0; i < ext; ++i)
        name = fat_put_char(name, en->DIR_Name[8 + i], lower && (en->DIR_NTRes & FAT_LOWER_EXT));
    *name = '\0';
}

/* Links the long name with its short one */
uint8_t fat_checksum(const uint8_t *name)
{
    uint8_t sum = 0;
    for (int i = 0; i < 11; ++i)
        sum = ((sum & 1) << 7) + (sum >> 1) + name[i];
    return sum;
}

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

int fat_from_utf8(const char *name, uint16_t *buf)
{
    int len = 0;
    const uint8_t *p = (const uint8_t *)name;
    while (*p != '\0') {
        uint32_t c = *(p++);
        int more = c < 0x80 ? 0 : c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : 1;
        if ((c >= 0x80 && c < 0xC2) || c > 0xF4)
            goto invalid;
        c &= more == 0 ? 0x7F : 0x3F >> more;
        for (int i = 0; i < more; ++i, ++p) {
            if ((*p & 0xC0) != 0x80)
                goto invalid;
            c = (c << 6) | (*p & 0x3F);
        }
        if (c < 32 || c == 127 || (c < 128 && strchr("\"*/:<>?\\|", (char)c) != NULL)
            || (more == 2 && c < 0x800) || (more == 3 && c < 0x10000)
            || (c >= 0xD800 && c < 0xE000) || c > 0x10FFFF)
            goto invalid;

        if (len + (c >= 0x10000 ? 2 : 1) > FAT_LONG_MAX) {
            errno = ENAMETOOLONG;
            return -1;
        }
        if (c >= 0x10000) {
            buf[len++] = 0xD800 + ((c - 0x10000) >> 10);
            buf[len++] = 0xDC00 + ((c - 0x10000) & 0x3FF);
        } else
            buf[len++] = c;
    }

    // Others systems remove those, so they would never find this file
    if (len > 0 && buf[len - 1] != '.' && buf[len - 1] != ' ')
        return len;
invalid:
    errno = EINVAL;
    return -1;
}

int fat_to_utf8(const uint16_t *buf, int len, char *name)
{
    static const uint8_t heads[] = { 0, 0xC0, 0xE0, 0xF0 };
    int size = 0;
    for (int i = 0; i < len; ++i) {
        uint32_t c = buf[i];
        if (c >= 0xD800 && c < 0xDC00 && i + 1 < len && buf[i + 1] >= 0xDC00 && buf[i + 1] < 0xE000)
            c = 0x10000 + ((c - 0xD800) << 10) + (buf[++i] - 0xDC00);
        else if (c == 0 || c == '/' || (c >= 0xD800 && c < 0xE000))
            c = '?';

        int more = c < 0x80 ? 0 : c < 0x800 ? 1 : c < 0x10000 ? 2 : 3;
        if (size + 1 + more > 255)
            return -1;
        name[size++] = heads[more] | (c >> (6 * more));
        for (int j = more - 1; j >= 0; --j)
            name[size++] = 0x80 | ((c >> (6 * j)) & 0x3F);
    }
    name[size] = '\0';
    return size;
}

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

/* Fill one part of the name, returns true if nothing is lost except the case */
static bool fat_short_part(uint8_t *dest, int max, const char *name, size_t len, bool *upper, bool *lower)
{
    bool exact = true;
    int pos = 0;
    for (size_t i = 0; i < len; ++i) {
        char c = name[i];
        *lower = *lower || (c >= 'a' && c <= 'z');
        *upper = *upper || (c >= 'A' && c <= 'Z');
        c = fat_upper(c);
        if (c == ' ' || c == '.') {
            exact = false;
            continue;
        }
        if (((uint8_t)c & 0xC0) == 0x80) // Rest of an UTF-8 character
            continue;
        if ((c < 'A' || c > 'Z') && !fat_is_short_char(c)) {
            exact = false;
            c = '_';
        }
        if (pos >= max)
            return false;
        dest[pos++] = c;
    }
    return exact;
}

bool fat_short_name(const char *name, fat_entry_t *en, bool *lossy)
{
    bool upper = false, lower = false, ext_upper = false, ext_lower = false;
    size_t len = strlen(name);
    const char *dot = strrchr(name, '.');
    if (dot == name)
        dot = NULL;
    memset(en->DIR_Name, ' ', 11);
    en->DIR_NTRes = 0;

    bool exact = fat_short_part(en->DIR_Name, 8, name, dot != NULL ? (size_t)(dot - name) : len, &upper, &lower);
    if (dot != NULL && !fat_short_part(&en->DIR_Name[8], 3, dot + 1, len - (dot + 1 - name), &ext_upper, &ext_lower))
        exact = false;
    if (en->DIR_Name[0] == ' ') {
        en->DIR_Name[0] = '_';
        exact = false;
    }

    *lossy = !exact;
    if (!exact || (upper && lower) || (ext_upper && ext_lower))
        return false;
    en->DIR_NTRes = (lower ? FAT_LOWER_BASE : 0) | (ext_lower ? FAT_LOWER_EXT : 0);
    return true;
}

void fat_alias(fat_entry_t *en, const char *name, unsigned no)
{
    static const char hexa[] = "0123456789ABCDEF";
    int base = 8;
    while (base > 0 && (en->DIR_Name[base - 1] == ' '))
        --base;

    // Keep the start of the name, but avoid to try too many numbers
    if (no > 4) {
        uint32_t hash = 5381;
        for (int i = 0; name[i] != '\0'; ++i)
            hash = hash * 33 + (uint8_t)name[i];
        hash += (no - 5) / 9;
        base = MIN(base, 2);
        for (int i = 12; i >= 0; i -= 4)
            en->DIR_Name[base++] = hexa[(hash >> i) & 15];
        no = (no - 5) % 9 + 1;
    }

    base = MIN(base, 6);
    en->DIR_Name[base++] = '~';
    en->DIR_Name[base++] = '0' + no;
    while (base < 8)
        en->DIR_Name[base++] = ' ';
    en->DIR_NTRes = 0;
}

void fat_write_long(fat_long_t *en, const uint16_t *buf, int len, int ord, uint8_t checksum)
{
    uint16_t part[FAT_LONG_CHARS];
    int start = (ord - 1) * FAT_LONG_CHARS;
    for (int i = 0; i < FAT_LONG_CHARS; ++i)
        part[i] = start + i < len ? buf[start + i] : start + i == len ? 0 : 0xFFFF;

    memset(en, 0, sizeof(fat_long_t));
    en->LDIR_Ord = ord | (start + FAT_LONG_CHARS >= len ? FAT_LONG_LAST : 0);
    en->LDIR_Attr = ATTR_LONG_NAME;
    en->LDIR_Chksum = checksum;
    memcpy(en->LDIR_Name1, &part[0], 10);
    memcpy(en->LDIR_Name2, &part[5], 12);
    memcpy(en->LDIR_Name3, &part[11], 4);
}

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

uint32_t fat_first(const fat_entry_t *en)
{
    return en->DIR_FstClusLO | ((uint32_t)en->DIR_FstClusHI << 16);
}

void fat_set_first(fat_entry_t *en, uint32_t cluster)
{
    en->DIR_FstClusLO = cluster & 0xFFFF;
    en->DIR_FstClusHI = cluster >> 16;
}

/* Days since 1970 of the first day of a month, from March to simplify leap years */
static int fat_days(int year, int month)
{
    if (month <= 2) {
        month += 12;
        --year;
    }
    return year * 365 + year / 4 - year / 100 + year / 400 + (month * 153 - 457) / 5 - 719469 + 1;
}

/* Dates start in 1980 and are read as UTC, times have two seconds of precision */
xtime_t fat_get_time(uint16_t date, uint16_t time)
{
    int year = 1980 + (date >> 9);
    int month = (date >> 5) & 15;
    int day = date & 31;
    if (month < 1 || month > 12 || day < 1)
        return 0;
    int64_t secs = (int64_t)(fat_days(year, month) + day - 1) * 86400;
    secs += (time >> 11) * 3600 + ((time >> 5) & 63) * 60 + (time & 31) * 2;
    return (xtime_t)secs * _PwMicro_;
}

void fat_set_time(uint16_t *date, uint16_t *time, xtime_t value)
{
    int64_t secs = value / _PwMicro_;
    int64_t first = (int64_t)fat_days(1980, 1) * 86400;
    int64_t last = (int64_t)fat_days(2108, 1) * 86400 - 1;
    secs = secs < first ? first : secs > last ? last : secs;

    int days = secs / 86400;
    int rest = secs % 86400;
    int year = 1980, month = 1;
    while (year < 2107 && fat_days(year + 1, 1) <= days)
        ++year;
    while (month < 12 && fat_days(year, month + 1) <= days)
        ++month;
    *date = ((year - 1980) << 9) | (month << 5) | (days - fat_days(year, month) + 1);
    if (time != NULL)
        *time = ((rest / 3600) << 11) | ((rest / 60 % 60) << 5) | (rest % 60 / 2);
}
