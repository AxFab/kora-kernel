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
#include <kernel/arch.h>

#define PIC1_CMD 0x20
#define PIC1_DATA 0x21
#define PIC2_CMD 0xA0
#define PIC2_DATA 0xA1

#define PIC_EOI 0x20

#define PIT_CH0 0x40
#define PIT_CMD 0x43
#define PIT_FREQUENCY 1193182
#define PIT_RATE_CH0 0x34 /* Channel 0, low then high byte, rate generator */


void pic_setup()
{
    /* PIC - ICW1 Initialization */
    outb(PIC1_CMD, 0x11);
    outb(PIC2_CMD, 0x11);

    /* PIC - ICW2 Initialization */
    outb(PIC1_DATA, 0x20); /* vector IRQ master */
    outb(PIC2_DATA, 0x28); /* vector IRQ slave */

    /* PIC - ICW3 Initialization */
    outb(PIC1_DATA, 0x04);
    outb(PIC2_DATA, 0x02);

    /* PIC - ICW4 Initialization */
    outb(PIC1_DATA, 0x01);
    outb(PIC2_DATA, 0x01);

    /* PIC - Set interrupts mask */
    outb(PIC1_DATA, 0x0);
    outb(PIC2_DATA, 0x0);
}


void pic_mask_off()
{
    inb(PIC1_DATA);
    outb(PIC1_DATA, 0xFF);
    inb(PIC2_DATA);
    outb(PIC2_DATA, 0xFF);
}

void pic_ack(int no)
{
    if (no >= 8)
        outb(PIC2_CMD, PIC_EOI);
    outb(PIC1_CMD, PIC_EOI);
}

/* Without it the interval of the clock is 55 ms, instead of the CLOCK_TICK */
void pit_setup()
{
    unsigned divisor = (PIT_FREQUENCY + HZ / 2) / HZ;
    outb(PIT_CMD, PIT_RATE_CH0);
    outb(PIT_CH0, divisor & 0xff);
    outb(PIT_CH0, (divisor >> 8) & 0xff);
}
