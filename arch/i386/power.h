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
#ifndef _ARCH_POWER_H
#define _ARCH_POWER_H 1

#include <stddef.h>
#include <stdint.h>

/* What the ACPI tells about the power, on the FADT table. All those are ports, or
 * zero if they don't exist. */
typedef struct power_info power_info_t;
struct power_info {
    uint16_t event[2];
    uint16_t control[2];
    uint16_t gpe[2];
    uint8_t event_length;
    uint8_t gpe_length[2];
    uint8_t irq;
    uint16_t smi_command;
    uint8_t acpi_enable;
    uint8_t reset_value;
    uint16_t reset_port;
};

void power_setup(const power_info_t *info, const void *dsdt, size_t length);

#endif  /* _ARCH_POWER_H */
