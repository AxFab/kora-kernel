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
#include "ps2.h"
#include <kernel/tasks.h>
#include <kernel/mods.h>
#include <kernel/vfs.h>


// PS/2 Reset
void PS2_reset()
{
    uint8_t tmp = inb(0x61);
    outb(0x61, tmp | 0x80);
    outb(0x61, tmp & 0x7F);
    inb(0x60);
}


void PS2_setup()
{
    PS2_mouse_setup();
    PS2_kbd_setup();

    irq_register(1, (irq_handler_t)PS2_kbd_handler, NULL);
    irq_register(12, (irq_handler_t)PS2_mouse_handler, NULL);
}

void PS2_teardown()
{
    irq_unregister(1, (irq_handler_t)PS2_kbd_handler, NULL);
    irq_unregister(12, (irq_handler_t)PS2_mouse_handler, NULL);
}


EXPORT_MODULE(ps2, PS2_setup, PS2_teardown);
