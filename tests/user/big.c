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
#include "user.h"

/* A program of more than 4 Mb, with an address written across two pages. */
#define BIG_SIZE (6 * 1024 * 1024)

static volatile char big[BIG_SIZE];

struct __attribute__((packed)) cut {
    char before[4096 - 2];
    int (*function)(int);
    char after[4096 - 2];
};

static int add_one(int value)
{
    return value + 1;
}

static struct cut cut __attribute__((aligned(4096))) = { .before = { 1 }, .function = add_one, .after = { 2 } };

int main(int argc, char **argv)
{
    (void)argv;
    struct cut *volatile ptr = &cut;
    if (ptr->function(argc) != argc + 1 || ptr->before[0] != 1 || ptr->after[0] != 2)
        return 1;
    for (int i = 0; i < BIG_SIZE; i += BIG_SIZE / 16) {
        if (big[i] != 0)
            return 2;
        big[i] = 1;
    }
    return big[BIG_SIZE - 1] == 0 ? 42 : 3;
}
