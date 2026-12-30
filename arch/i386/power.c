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
#include <kernel/irq.h>
#include <kernel/tasks.h>
#include "power.h"

/* The registers of the ACPI, see the chapter 4.8 of its specification */
#define PM1_STATUS_POWER_BUTTON 0x100
#define PM1_CONTROL_ACPI 1 // Without it the BIOS handles the events
#define PM1_CONTROL_SLEEP 0x2000

#define KBD_STATUS 0x64
#define KBD_BUSY 2
#define KBD_RESET 0xFE

void power_button_pressed(void);

static power_info_t power;
static int power_sleep[2] = { -1, -1 }; // Values for both controllers

/* Read a small number written on the language of the ACPI (AML) */
static const uint8_t *power_aml_value(const uint8_t *ptr, int *value)
{
    if (*ptr == 0x0A)
        ptr++;
    else if (*ptr > 1)
        return NULL;
    *value = *ptr & 7;
    return ptr + 1;
}

/* The power off is a package named `_S5_` on the DSDT table, with the values to
 * write. We don't run the code of this table, so we look for those bytes. */
static void power_search_s5(const uint8_t *table, size_t length)
{
    for (size_t i = 38; i + 16 < length; ++i) {
        const uint8_t *ptr = &table[i];
        if (memcmp(ptr, "_S5_", 4) != 0 || ptr[4] != 0x12)
            continue;
        if (ptr[-1] != 0x08 && (ptr[-2] != 0x08 || ptr[-1] != '\\'))
            continue;
        ptr += 5;
        ptr += (*ptr >> 6) + 2; // The length of the package, and its number of elements
        int first, second;
        ptr = power_aml_value(ptr, &first);
        if (ptr != NULL && power_aml_value(ptr, &second) != NULL) {
            power_sleep[0] = first;
            power_sleep[1] = second;
            return;
        }
    }
}

void power_setup(const power_info_t *info, const void *dsdt, size_t length)
{
    power = *info;
    if (dsdt != NULL)
        power_search_s5(dsdt, length);
    kprintf(-1, "Power control at port %x, off %d\n", power.control[0], power_sleep[0]);
}

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

/* Ask the BIOS to give us the control */
static bool power_enable(void)
{
    if (power.control[0] == 0)
        return false;
    if (inw(power.control[0]) & PM1_CONTROL_ACPI)
        return true;
    if (power.smi_command == 0 || power.acpi_enable == 0)
        return false;
    outb(power.smi_command, power.acpi_enable);
    for (int i = 0; i < 1000000; ++i) { // Each read takes about 1us
        if (inw(power.control[0]) & PM1_CONTROL_ACPI)
            return true;
    }
    return false;
}

static void power_irq_handler(void *data)
{
    for (int i = 0; i < 2; ++i) {
        if (power.event[i] == 0)
            continue;
        uint16_t status = inw(power.event[i]);
        if (status & PM1_STATUS_POWER_BUTTON) {
            outw(power.event[i], PM1_STATUS_POWER_BUTTON); // Writing it clears it
            power_button_pressed();
        }
    }
}

/* Listen to the power button, that's the only event we want */
void cpu_power_button(void)
{
    if (power.event[0] == 0 || power.event_length < 4 || !power_enable())
        return;
    irq_register(power.irq, power_irq_handler, NULL);
    for (int i = 0; i < 2; ++i) {
        // The second half of a block tells which events are enabled
        for (int j = power.gpe_length[i] / 2; j < power.gpe_length[i] && power.gpe[i] != 0; ++j)
            outb(power.gpe[i] + j, 0);
    }
    for (int i = 0; i < 2; ++i) {
        if (power.event[i] == 0)
            continue;
        outw(power.event[i], PM1_STATUS_POWER_BUTTON);
        outw(power.event[i] + power.event_length / 2, PM1_STATUS_POWER_BUTTON);
    }
}

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

static void power_off(void)
{
    if (power_sleep[0] < 0 || !power_enable()) {
        kprintf(KL_ERR, "The ACPI doesn't tell how to turn off\n");
        return;
    }
    for (int i = 0; i < 2; ++i) {
        if (power.control[i] == 0)
            continue;
        uint16_t value = (inw(power.control[i]) & ~0x3C00) | (power_sleep[i] << 10);
        outw(power.control[i], value | PM1_CONTROL_SLEEP);
    }
}

static _Noreturn void power_reset(void)
{
    if (power.reset_port != 0) {
        outb(power.reset_port, power.reset_value);
        sleep_timer(MSEC_TO_USEC(100));
    }

    // The keyboard controller can do it too
    for (int i = 0; i < 100000 && inb(KBD_STATUS) & KBD_BUSY; ++i)
        ;
    outb(KBD_STATUS, KBD_RESET);
    sleep_timer(MSEC_TO_USEC(100));

    // A fault without any handler resets the processor
    struct { uint16_t size; uint32_t base; } __attribute__((packed)) idt = { 0, 0 };
    asm volatile("cli; lidt %0; int $3" : : "m"(idt));
    for (;;);
}

/* Returns only if we can't turn off the computer */
void cpu_power(bool reboot)
{
    if (reboot)
        power_reset();
    power_off();
    sleep_timer(MSEC_TO_USEC(1000));
}
