#include "ata.h"
#include <kernel/arch.h>
#include <kernel/errno.h>

#define ATA_SECTOR 512
#define ATA_MAX_SECTORS 256 // Limit of a command on LBA28 and CHS
#define ATA_RETRY 3

/* Select the drive and send a command for `count` sectors, up to 256.
 * The channel must be locked. */
static int ata_pio_command(ata_drive_t *drive, uint64_t lba, int count, bool write)
{
    uint8_t select = drive->slave ? 0xb0 : 0xa0;
    uint8_t lba_io[6] = { 0 };
    bool ext = false;

    if (drive->mode == ATA_MODE_CHS) {
        // Head number is written to HDDEVSEL lower 4-bits.
        uint32_t sect = (uint32_t)lba % 63 + 1;
        uint32_t cyl = (uint32_t)lba / (16 * 63);
        select |= ((uint32_t)lba / 63) % 16;
        lba_io[0] = sect;
        lba_io[1] = cyl & 0xff;
        lba_io[2] = (cyl >> 8) & 0xff;
    } else {
        for (int i = 0; i < 6; ++i)
            lba_io[i] = (lba >> (i * 8)) & 0xff;
        select |= 0x40; // Use LBA
        ext = drive->mode == ATA_MODE_LBA48;
        if (!ext)
            select |= lba_io[3] & 0x0f;
    }

    if (ata_busy(drive) != 0)
        return -1;
    outb(drive->base + ATA_REG_HDDEVSEL, select);
    if (ata_busy(drive) != 0)
        return -1;

    // The registers keep two values with LBA48, the higher part is sent first
    if (ext) {
        outb(drive->base + ATA_REG_SECCOUNT0, (count >> 8) & 0xff);
        outb(drive->base + ATA_REG_LBA0, lba_io[3]);
        outb(drive->base + ATA_REG_LBA1, lba_io[4]);
        outb(drive->base + ATA_REG_LBA2, lba_io[5]);
    }
    outb(drive->base + ATA_REG_SECCOUNT0, count & 0xff);
    outb(drive->base + ATA_REG_LBA0, lba_io[0]);
    outb(drive->base + ATA_REG_LBA1, lba_io[1]);
    outb(drive->base + ATA_REG_LBA2, lba_io[2]);

    if (write)
        outb(drive->base + ATA_REG_COMMAND, ext ? ATA_CMD_WRITE_PIO_EXT : ATA_CMD_WRITE_PIO);
    else
        outb(drive->base + ATA_REG_COMMAND, ext ? ATA_CMD_READ_PIO_EXT : ATA_CMD_READ_PIO);
    return 0;
}

static int ata_read_sectors(ata_drive_t *drive, char *buf, uint64_t lba, int count)
{
    if (ata_pio_command(drive, lba, count, false) != 0)
        return -1;
    for (int i = 0; i < count; ++i) {
        if (ata_poll(drive, true) != 0)
            return -1;
        insw(drive->base + ATA_REG_DATA, (uint16_t *)&buf[i * ATA_SECTOR], ATA_SECTOR / 2);
    }
    return 0;
}

static int ata_write_sectors(ata_drive_t *drive, const char *buf, uint64_t lba, int count)
{
    if (ata_pio_command(drive, lba, count, true) != 0)
        return -1;
    for (int i = 0; i < count; ++i) {
        if (ata_poll(drive, true) != 0)
            return -1;
        outsw(drive->base + ATA_REG_DATA, (uint16_t *)&buf[i * ATA_SECTOR], ATA_SECTOR / 2);
    }

    // The last sector might also fail, then wait for the data to be on the disk
    if (ata_complete(drive) != 0)
        return -1;
    bool ext = drive->mode == ATA_MODE_LBA48;
    outb(drive->base + ATA_REG_COMMAND, ext ? ATA_CMD_CACHE_FLUSH_EXT : ATA_CMD_CACHE_FLUSH);
    return ata_complete(drive);
}

static int ata_transfer(ata_drive_t *drive, char *buf, size_t length, xoff_t offset, bool write)
{
    if (offset < 0 || (offset % ATA_SECTOR) != 0 || (length % ATA_SECTOR) != 0) {
        errno = EINVAL;
        return -1;
    }

    uint64_t lba = offset / ATA_SECTOR;
    size_t sectors = length / ATA_SECTOR;
    if (lba + sectors > (uint64_t)drive->max_lba) {
        errno = EIO;
        return -1;
    }

    ata_lock(drive);
    while (sectors > 0) {
        int count = MIN(sectors, ATA_MAX_SECTORS);
        int ret = -1;
        for (int i = 0; ret != 0 && i < ATA_RETRY; ++i) {
            if (i > 0)
                ata_soft_reset(drive);
            ret = write ? ata_write_sectors(drive, buf, lba, count) : ata_read_sectors(drive, buf, lba, count);
        }
        if (ret != 0) {
            kprintf(KL_ERR, "ata: unable to %s %s at sector %lld\n", write ? "write" : "read", drive->name, (long long)lba);
            ata_unlock(drive);
            errno = EIO;
            return -1;
        }
        lba += count;
        buf += count * ATA_SECTOR;
        sectors -= count;
    }
    ata_unlock(drive);
    return 0;
}

int ata_read_pata_pio(inode_t *ino, char *buf, size_t length, xoff_t offset, int flags)
{
    return ata_transfer(ino->drv_data, buf, length, offset, false);
}

int ata_write_pata_pio(inode_t *ino, const char *buf, size_t length, xoff_t offset, int flags)
{
    return ata_transfer(ino->drv_data, (char *)buf, length, offset, true);
}

ino_ops_t ata_ops_pata = {
    .read = ata_read_pata_pio,
    .write = ata_write_pata_pio,
    //    .ioctl = ata_ioctl,
};
