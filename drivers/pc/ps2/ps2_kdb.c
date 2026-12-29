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

#define KEY_CAPS_LOCK  0x3A
#define KEY_NUM_LOCK  0x45
#define KEY_SCROLL_LOCK  0x46
#define KEY_SHIFT_L  0x2A
#define KEY_SHIFT_R  0x36
#define KEY_CTRL_L  0x1D
#define KEY_CTRL_R  0x61
#define KEY_ALT  0x38
#define KEY_ALTGR  0x64
#define KEY_HOST  0x5b

uint16_t kdb_status = 0;


static void PS2_kbd_led(uint16_t status)
{
    uint8_t leds = status & KMOD_SCROLL ? 1 : 0;
    leds |= status & KMOD_NUM ? 2 : 0;
    leds |= status & KMOD_CAPS ? 4 : 0;
    while (inb(0x64) & 0x2);
    outb(0x60, 0xed);
    while (inb(0x64) & 0x2);
    outb(0x60, leds);
}

void PS2_kbd_setup()
{
    while ((inb(0x64) & 0x01))
        inb(0x60);

    outb(0x64, 0xAE);
}


/* The keys sent with the prefix 0xE0 have their own codes, same as Linux */
static uint8_t PS2_kbd_extended(uint8_t code)
{
    switch (code) {
    case 0x1C: return 0x60; // Enter of the num pad
    case 0x1D: return KEY_CTRL_R;
    case 0x35: return 0x62; // Slash of the num pad
    case 0x38: return KEY_ALTGR;
    case 0x47: return 0x66; // Home
    case 0x48: return 0x67; // Up
    case 0x49: return 0x68; // Page up
    case 0x4B: return 0x69; // Left
    case 0x4D: return 0x6A; // Right
    case 0x4F: return 0x6B; // End
    case 0x50: return 0x6C; // Down
    case 0x51: return 0x6D; // Page down
    case 0x52: return 0x6E; // Insert
    case 0x53: return 0x6F; // Delete
    case 0x5B: return KEY_HOST;
    default: return 0; // Among others, the shifts added by the keyboard itself
    }
}

void PS2_kbd_handler()
{
    static bool extended = false;
    static int skip = 0;
    uint8_t c = 0;

    // The mouse uses the same port, its bytes are for the other handler
    if ((inb(0x64) & 0x21) != 0x01)
        return;

    c = inb(0x60);
    if (skip > 0) {
        skip--;
        return;
    }
    if (c == 0xE1) { // Pause, the next two bytes look like Ctrl and Num lock
        skip = 2;
        return;
    }
    if (c == 0xE0) {
        extended = true;
        return;
    }
    if (extended) {
        extended = false;
        uint8_t code = PS2_kbd_extended(c & 0x7F);
        if (code == 0)
            return;
        c = code | (c & 0x80);
    }
    if (c == 0 || c >= 0xFA)
        return; // Errors, and answers of the keyboard

    if ((c & 0x80) == 0) {
        if (c == KEY_CAPS_LOCK) {
            kdb_status ^= KMOD_CAPS;
            PS2_kbd_led(kdb_status);
        } else if (c == KEY_NUM_LOCK) {
            kdb_status ^= KDB_NUM_LOCK;
            PS2_kbd_led(kdb_status);
        } else if (c == KEY_SCROLL_LOCK) {
            kdb_status ^= KMOD_SCROLL;
            PS2_kbd_led(kdb_status);
        } else if (c == KEY_SHIFT_L)
            kdb_status |= KMOD_LSHIFT;
        else if (c == KEY_SHIFT_R)
            kdb_status |= KMOD_RSHIFT;
        else if (c == KEY_CTRL_L)
            kdb_status |= KMOD_LCTRL;
        else if (c == KEY_CTRL_R)
            kdb_status |= KMOD_RCTRL;
        else if (c == KEY_ALT)
            kdb_status |= KMOD_LALT;
        else if (c == KEY_ALTGR)
            kdb_status |= KMOD_ALTGR;
        else if (c == KEY_HOST)
            kdb_status |= KMOD_HOST;

        seat_event(GFX_EV_KEYDOWN, (kdb_status << 16) | c, (kdb_status << 16) | c);

    } else {
        c &= 0x7F;
        if (c == KEY_SHIFT_L)
            kdb_status &= ~KMOD_LSHIFT;

        else if (c == KEY_SHIFT_R)
            kdb_status &= ~KMOD_RSHIFT;

        else if (c == KEY_CTRL_L)
            kdb_status &= ~KMOD_LCTRL;

        else if (c == KEY_CTRL_R)
            kdb_status &= ~KMOD_RCTRL;

        else if (c == KEY_ALT)
            kdb_status &= ~KMOD_LALT;

        else if (c == KEY_ALTGR)
            kdb_status &= ~KMOD_ALTGR;

        else if (c == KEY_HOST)
            kdb_status &= ~KMOD_HOST;

        seat_event(GFX_EV_KEYUP, (kdb_status << 16) | c, (kdb_status << 16) | c);
    }
}
