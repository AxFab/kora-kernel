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
#ifndef _KERNEL_SEAT_H
#define _KERNEL_SEAT_H 1

#include <stddef.h>
#include <stdint.h>

/*
 * A seat is a screen, a keyboard and a mouse used by one person: `/dev/seat0`.
 *
 * Each open() gives another client of the seat, with its own picture and its own
 * queue of events. Clients which own the seat are on a stack, only the last one
 * is on the screen and receives the inputs.
 */

/* Commands for the programs, using ioctl (or fcntl). A point is `x | y << 16` */
#define SEAT_SIZE 0x8101 /* Returns the size of the screen */
#define SEAT_DAMAGE 0x8102 /* Position and size of what has been drawn, a null size is up to the border */
#define SEAT_GIVE 0x8103 /* Give the seat to a process, even if it has not opened it yet */
#define SEAT_LEAVE 0x8104 /* Give the seat back to the previous owner, but stay a client */
#define SEAT_TIMEOUT 0x8105 /* Longest wait of a read, in milliseconds. Zero is endless */

typedef struct seat_screen seat_screen_t;
struct seat_screen {
    int width;
    int height;
    /* Copy a part of this picture (without any padding) on the screen, or paint
     * it in black without picture. Never called twice at the same time. */
    void (*paint)(seat_screen_t *screen, const uint32_t *pixels, int x, int y, int w, int h);
};

void seat_setup();

/* For the drivers. The last two can be called by an interruption. */
void seat_set_screen(seat_screen_t *screen);
void seat_event(int type, uint32_t param1, uint32_t param2);
void seat_motion(int dx, int dy);

#endif  /* _KERNEL_SEAT_H */
