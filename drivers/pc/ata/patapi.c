#include "ata.h"
#include <kernel/arch.h>
#include <kernel/errno.h>

#define __swap16(s) ((uint16_t)((((s) & 0xFF00) >> 8) | (((s) & 0xFF) << 8)))
#define __swap32(l) ((uint32_t)((((l) & 0xFF000000) >> 24) | (((l) & 0xFF0000) >> 8) | (((l) & 0xFF00) << 8) | (((l) & 0xFF) << 24)))

#define ATAPI_RETRY 4

static int ata_scsi_packet(ata_drive_t *drive, int command, char* buf, int size)
{
    outb(drive->ctrl, 0x0);

    // Setup SCSI Packet:
    uint8_t packet[12];
    memset(packet, 0, sizeof(packet));
    packet[0] = command;

    // Select the drive
    outb(drive->base + ATA_REG_HDDEVSEL, (drive->slave ? 0xb0 : 0xa0));
    ata_wait(drive);

    // Inform the Controller
    outb(drive->base + ATA_REG_FEATURES, 0); // Use PIO mode
    // Sector size
    outb(drive->base + ATA_REG_LBA1, size & 0xFF);
    outb(drive->base + ATA_REG_LBA2, (size >> 8) & 0xFF);
    // Send command
    outb(drive->base + ATA_REG_COMMAND, ATA_CMD_PACKET);

    int err = ata_poll(drive, true);
    if (err != 0)
        return -1;

    // Sending the packet data
    outsw(drive->base + ATA_REG_DATA, (uint16_t *)packet, 6);

    err = ata_poll(drive, true); // Or wait for an IRQ.
    if (err != 0) {
        // TODO -- If error, might be no medium present
        return -1;
    }

    insw(drive->base + ATA_REG_DATA, (uint16_t *)buf, size / 2);
    return 0;
}

static int ata_prepare_patapi_pio(ata_drive_t *drive, size_t lba, int count, int words, int cmd)
{
    outb(drive->ctrl, 0x0);

    // Setup SCSI Packet:
    uint8_t packet[12];
    packet[ 0] = cmd;
    packet[ 1] = 0x0;
    packet[ 2] = (lba >> 24) & 0xFF;
    packet[ 3] = (lba >> 16) & 0xFF;
    packet[ 4] = (lba >> 8) & 0xFF;
    packet[ 5] = (lba >> 0) & 0xFF;
    packet[ 6] = 0x0;
    packet[ 7] = 0x0;
    packet[ 8] = 0x0;
    packet[ 9] = count;
    packet[10] = 0x0;
    packet[11] = 0x0;

    // Select the drive
    outb(drive->base + ATA_REG_HDDEVSEL, (drive->slave ? 0xb0 : 0xa0));
    ata_wait(drive);

    // Inform the Controller
    outb(drive->base + ATA_REG_FEATURES, 0); // Use PIO mode
    // Sector size
    outb(drive->base + ATA_REG_LBA1, (words * 2) & 0xFF);
    outb(drive->base + ATA_REG_LBA2, (words * 2) >> 8);
    // Send command
    outb(drive->base + ATA_REG_COMMAND, ATA_CMD_PACKET);

    if (ata_poll(drive, true) != 0)
        return -1;

    // Sending the packet data
    outsw(drive->base + ATA_REG_DATA, (uint16_t *)packet, 6);
    return 0;
}

int patapi_read_capacity(ata_drive_t *drive)
{
    uint32_t response[2];
    // The first commands fail, the drive uses them to tell that the disc is new
    int ret = -1;
    for (int i = 0; ret != 0 && i < ATAPI_RETRY; ++i)
        ret = ata_scsi_packet(drive, ATAPI_CMD_READ_CAPACITY, (void *)response, 8);
    if (ret != 0)
        return -1;

    drive->max_lba = (uint64_t)__swap32(response[0]) + 1; // We receive the last one
    if (response[1] != 0)
        drive->block = __swap32(response[1]);
    return 0;
}

static int ata_read_blocks(ata_drive_t *drive, char *buf, size_t lba, int count, size_t words)
{
    if (ata_prepare_patapi_pio(drive, lba, count, words, ATAPI_CMD_READ) != 0)
        return -1;
    for (int i = 0; i < count; i++) {
        if (ata_poll(drive, true) != 0) // Or wait for an IRQ.
            return -1;
        insw(drive->base + ATA_REG_DATA, (uint16_t *)&buf[words * 2 * i], words);
    }
    return ata_complete(drive);
}

int ata_read_patapi_pio(inode_t *ino, char *buf, size_t length, xoff_t offset, int flags)
{
    ata_drive_t *drive = ino->drv_data;
    size_t block = drive->block;
    if (offset < 0 || offset % block != 0 || length % block != 0 || offset + (xoff_t)length > ino->length) {
        errno = EINVAL;
        return -1;
    }

    int ret = -1;
    ata_lock(drive);
    for (int i = 0; ret != 0 && i < ATAPI_RETRY; ++i)
        ret = ata_read_blocks(drive, buf, offset / block, length / block, block / 2);
    ata_unlock(drive);
    if (ret != 0)
        errno = EIO;
    return ret;
}

int ata_write_patapi_pio(inode_t *ino, const char *buf, size_t length, xoff_t offset, int flags)
{
    errno = EROFS;
    return -1;
}

ino_ops_t ata_ops_patapi = {
    .read = ata_read_patapi_pio,
    .write = ata_write_patapi_pio,
    //    .ioctl = ata_ioctl,
};
