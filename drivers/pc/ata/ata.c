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
#include "ata.h"
#include <kernel/irq.h>
#include <kernel/mods.h>
#include <kernel/tasks.h>
#include <kernel/bus/pci.h>
#include <string.h>
#include <kernel/errno.h>


ata_drive_t drives[] = {
    { .id = 0, .base = 0x1f0, .ctrl = 0x3f6, .name = "sda", .slave = false },
    { .id = 1, .base = 0x1f0, .ctrl = 0x3f6, .name = "sdb", .slave = true },
    { .id = 2, .base = 0x170, .ctrl = 0x376, .name = "sdc", .slave = false },
    { .id = 3, .base = 0x170, .ctrl = 0x376, .name = "sdd", .slave = true },
};



/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

const char *ata_errors[] = {
    "No address mark",
    "Track 0 not found",
    "Command aborted",
    "Media change request",
    "ID mark not found",
    "Media changed",
    "Uncorrectable data",
    "Bad block"
};

static const char *ata_error_string(uint8_t err)
{
    if (!POW2(err) || err == 0)
        return "Unknown";
    int bits = 0;
    while ((err & 1) == 0) {
        bits++;
        err >>= 1;
    }
    return ata_errors[bits];
}

/* Number of times we read the status before giving up, each takes at least 1us */
#define ATA_TIMEOUT 10000000

static mtx_t ata_channels[2];

void ata_lock(ata_drive_t *drive)
{
    mtx_lock(&ata_channels[drive->id / 2]);
}

void ata_unlock(ata_drive_t *drive)
{
    mtx_unlock(&ata_channels[drive->id / 2]);
}

/* Give 400ns to the drive, reading there has no effect on the interrupts */
void ata_wait(ata_drive_t *drive)
{
    for (int i = 0; i < 4; ++i)
        inb(drive->ctrl);
}

int ata_busy(ata_drive_t *drive)
{
    ata_wait(drive);
    for (int i = 0; i < ATA_TIMEOUT; ++i) {
        if ((inb(drive->base + ATA_REG_STATUS) & ATA_STATUS_BSY) == 0)
            return 0;
    }
    kprintf(-1, "ata: drive %s doesn't answer\n", drive->name);
    return -1;
}

int ata_complete(ata_drive_t *drive)
{
    if (ata_busy(drive) != 0)
        return -1;

    uint8_t state = inb(drive->base + ATA_REG_STATUS);
    if ((state & (ATA_STATUS_ERR | ATA_STATUS_DF)) == 0)
        return 0;

    uint8_t err = inb(drive->base + ATA_REG_ERROR);
    kprintf(-1, "ata: drive %s: %d:%s\n", state & ATA_STATUS_ERR ? "error" : "fault", err, ata_error_string(err));
    return -1;
}

int ata_poll(ata_drive_t *drive, bool check)
{
    if (!check)
        return ata_busy(drive);

    if (ata_complete(drive) != 0)
        return -1;

    if ((inb(drive->base + ATA_REG_STATUS) & ATA_STATUS_DRQ) == 0) {
        kprintf(-1, "ata: drive error: DRQ not set\n");
        return -1;
    }
    return 0;
}

/* Reset both drives of the channel */
void ata_soft_reset(ata_drive_t *drive)
{
    outb(drive->ctrl, ATA_CMD_RESET);
    for (int i = 0; i < 10; ++i)
        ata_wait(drive);
    outb(drive->ctrl, 0);
    // The status means nothing during the 2ms after a reset
    sleep_timer(MSEC_TO_USEC(2));
    ata_busy(drive);
}

// static void ata_select_drive(ata_drive_t *drive)
// {
//     static struct ata_drive *last_drive = NULL;
//     static int last_mode = -1;

//     int mode = drive->slave ? 0xb0 : 0xa0;
//     if (drive == last_drive && mode == last_mode)
//         return;

//     outb(drive->base + ATA_REG_HDDEVSEL, mode);
//     ata_wait(drive);
//     last_drive = drive;
//     last_mode = mode;
// }

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

extern ino_ops_t ata_ops_pata;
extern ino_ops_t ata_ops_patapi;

static void ata_detect_drive(ata_drive_t *drive)
{
    // Without any drive on this channel, the ports aren't driven
    if (inb(drive->base + ATA_REG_STATUS) == 0xff)
        return;

    if (!drive->slave)
        ata_soft_reset(drive);

    outb(drive->base + ATA_REG_HDDEVSEL, drive->slave ? 0xb0 : 0xa0);
    // ata_select_drive(drive);
    ata_poll(drive, false);

    // Send ATA Identify Command:
    outb(drive->base + ATA_REG_COMMAND, ATA_CMD_IDENTIFY);
    ata_wait(drive);

    int k, status = inb(drive->base + ATA_REG_STATUS);
    if (status == 0) {
        drive->mode = 0;
        return;
    }
    if (ata_busy(drive) != 0) // The type is known once the command has ended
        return;

    uint8_t mode_lo = inb(drive->base + ATA_REG_LBA1);
    uint8_t mode_hi = inb(drive->base + ATA_REG_LBA2);
    uint16_t mode = (mode_hi << 8) | mode_lo;

    switch (mode) {
    case ATADEV_PATA: // Parallel ATA device
        drive->id_command = ATA_CMD_IDENTIFY;
        drive->block = 512;
        drive->class = "IDE PATA";
        drive->ops = &ata_ops_pata;
        break;
    case ATADEV_SATA: // Emulated SATA
        drive->id_command = ATA_CMD_IDENTIFY;
        drive->block = 512;
        drive->class = "IDE SATA";
        drive->ops = &ata_ops_pata; // TODO
        break;
    case ATADEV_PATAPI:
        drive->id_command = ATA_CMD_IDENTIFY_PACKET;
        drive->block = 2048;
        drive->class = "IDE PATAPI";
        drive->ops = &ata_ops_patapi;
        break;
    case ATADEV_SATAPI:
        drive->id_command = ATA_CMD_IDENTIFY_PACKET;
        drive->block = 2048;
        drive->class = "IDE SATAPI";
        drive->ops = &ata_ops_patapi; // TODO
        break;
    default:
        kprintf(-1, "ata: Unknown IDE drive type %4x\n", mode);
        return;
    }

    // The answer of this first command is ready for the disks only
    if (drive->id_command != ATA_CMD_IDENTIFY)
        outb(drive->base + ATA_REG_COMMAND, drive->id_command);
    if (ata_poll(drive, true) != 0) {
        drive->mode = 0;
        return;
    }

    // Read Identification Space of the Device:
    uint8_t ptr[512];
    insl(drive->base + ATA_REG_DATA, (uint32_t *)ptr, 128);

    // Read Device Parameters:
    drive->signature = *((uint16_t *)(ptr + ATA_IDENT_DEVICETYPE));
    drive->capabilities = *((uint16_t *)(ptr + ATA_IDENT_CAPABILITIES));
    drive->command_sets = *((uint32_t *)(ptr + ATA_IDENT_COMMANDSETS));

    if (drive->id_command == ATA_CMD_IDENTIFY) {

        if (drive->command_sets & ATA_CAP_LBA48) {
            /* 48-bit LBA */
            uint32_t high = *(uint32_t *) (ptr + ATA_IDENT_MAX_LBA_EXT + 4) & 0xffff;
            uint32_t low = *(uint32_t *) (ptr + ATA_IDENT_MAX_LBA_EXT);
            drive->max_lba = ((uint64_t) high << 32) | low;
            drive->mode = ATA_MODE_LBA48;
        } else if (drive->capabilities & ATA_CAP_LBA) {
            /* 28-bit LBA */
            drive->max_lba = *(uint32_t *) (ptr + ATA_IDENT_MAX_LBA);
            drive->mode = ATA_MODE_LBA28;
        } else {
            // TODO -- find number of head !?
            // uint8_t hddlvl =  inb(drive->base + ATA_REG_HDDEVSEL);
            drive->max_lba = 1 * 16 * 63;
            drive->mode = ATA_MODE_CHS;
        }
    } else {
        drive->mode = ATA_MODE_ATAPI;
        patapi_read_capacity(drive);
    }

    // String indicates model of device (like Western Digital HDD and SONY DVD-RW...):
    for (k = 0; k < 40; k += 2) {
        drive->model[k] = ptr[ATA_IDENT_MODEL + k + 1];
        drive->model[k + 1] = ptr[ATA_IDENT_MODEL + k];
    }
    k = 39;
    while (k >= 0 && (drive->model[k] == ' ' || drive->model[k] == -1))
        drive->model[k--] = '\0';
    drive->model[40] = '\0';

    ata_soft_reset(drive);
    // kdump2(ptr, 128 * 4);
    // kprintf(-1, "ata%d: signature: 0x%x\n", drive->id, drive->signature);
    // kprintf(-1, "ata%d: capabilities: 0x%x\n", drive->id, drive->capabilities);
    // kprintf(-1, "ata%d: command Sets: 0x%x\n", drive->id, drive->command_sets);
    // kprintf(-1, "ata%d: max LBA: 0x%x\n", drive->id, drive->max_lba);
    // kprintf(-1, "ata%d: model: %s\n", drive->id, drive->model);

    // Create and register block inode
    inode_t *blk = vfs_inode(drive->id, FL_BLK, NULL, drive->ops);
    blk->length = (xoff_t)drive->max_lba * drive->block;
    blk->lba = drive->id;
    blk->mode = drive->mode == ATA_MODE_ATAPI ? 0400 : 0600;
    blk->dev->block = drive->block;
    blk->dev->flags = drive->mode == ATA_MODE_ATAPI ? FD_RDONLY : 0;
    blk->dev->model = strdup(drive->model);
    blk->dev->devclass = strdup(drive->class);
    blk->drv_data = drive;
    vfs_mkdev(blk, drive->name);
    vfs_close_inode(blk);
}

int ata_match_pci_device(uint16_t vendor, uint32_t class, uint16_t device) {
    return (class >> 8) == 0x0101 ? 0 : -1;
}

static struct PCI_device *ata_controller;

void ata_probe()
{
    int i = 0;
    // pci_scan_device(0x01, 0x01, &ide, 1);
    // class_id >> 8 = 0x0101;
    struct PCI_device *ide = NULL;
    // pci_device_t *ide = NULL;
    ide = pci_search(ata_match_pci_device, &i);

    ata_controller = ide;
    if (ide != NULL) {
        // A controller on compatibility mode uses the default ports
        for (int i = 0; i < 2; ++i) {
            uint32_t base = ide->bar[i * 2].base & ~3U;
            uint32_t ctrl = ide->bar[i * 2 + 1].base & ~3U;
            if (base == 0 || ctrl == 0)
                continue;
            drives[i * 2].base = base;
            drives[i * 2 + 1].base = base;
            drives[i * 2].ctrl = ctrl + 2;
            drives[i * 2 + 1].ctrl = ctrl + 2;
        }
    }

    for (int i = 0; i < 4; ++i)
        ata_detect_drive(&drives[i]);
}

void ata_irq_handler(void *data)
{
    // TODO -- use parameter to know wich bus
    // TODO -- Handle query
}

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

void ata_setup()
{
    mtx_init(&ata_channels[0], mtx_plain);
    mtx_init(&ata_channels[1], mtx_plain);
    irq_register(14, ata_irq_handler, (void*)0);
    irq_register(15, ata_irq_handler, (void*)1);
    ata_probe();
}


void ata_teardown()
{
    for (int i = 0; i < 4; ++i) {
        if (drives[i].mode)
            vfs_rmdev(drives[i].name);
    }
    irq_unregister(14, ata_irq_handler, (void *)0);
    irq_unregister(15, ata_irq_handler, (void *)1);
    if (ata_controller != NULL)
        pci_release(ata_controller);
}


EXPORT_MODULE(ide_ata, ata_setup, ata_teardown);
