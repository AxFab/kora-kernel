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
#include <kernel/vfs.h>
#include <kernel/core.h>
#include <kernel/errno.h>
#include <assert.h>

/*
  A disk can be divided in partitions, described by a table on its first sectors. Each
  one becomes another block device, with the name of the disk and a number (`sda1`),
  which only adds an offset to the operations of the disk.

  There are two kinds of tables:
   - MBR: 4 entries on the first sector. One of them can be an extended partition: it
     holds logical partitions, numbered from 5, on a linked list of sectors.
   - GPT: a header followed by entries of 128 bytes, both with a checksum, and a copy
     at the end of the disk. Its MBR has a single partition of type 0xEE.

  Nothing read there can be trusted: a partition out of the disk, or which overlaps
  another one, is ignored.
 */

#define PARTS_MAX 128
#define MBR_SIGN 0xAA55
#define MBR_GPT 0xEE
#define GPT_ENTRIES_MAX 4096

typedef struct mbr_part mbr_part_t;
typedef struct mbr_sector mbr_sector_t;
typedef struct gpt_header gpt_header_t;
typedef struct gpt_part gpt_part_t;
typedef struct part part_t;
typedef struct parts_scan parts_scan_t;

PACK(struct mbr_part {
    uint8_t boot; /* 0x80 for the one to start, or else zero */
    uint8_t start_chs[3];
    uint8_t type;
    uint8_t end_chs[3];
    uint32_t start;
    uint32_t length;
});

PACK(struct mbr_sector {
    char code[440];
    uint32_t uid;
    uint16_t reserved;
    mbr_part_t parts[4];
    uint16_t sign;
});

PACK(struct gpt_header {
    char sign[8];
    uint32_t revision;
    uint32_t size;
    uint32_t crc; /* Computed with zero on this field */
    uint32_t reserved;
    uint64_t lba;
    uint64_t other_lba;
    uint64_t first; /* Sectors available for the partitions, the last one is included */
    uint64_t last;
    uint8_t uuid[16];
    uint64_t entries_lba;
    uint32_t entries_count;
    uint32_t entries_size;
    uint32_t entries_crc;
});

PACK(struct gpt_part {
    uint8_t type[16];
    uint8_t uuid[16];
    uint64_t first;
    uint64_t last;
    uint64_t flags;
    uint16_t name[36];
});

/* A partition, it holds a reference on the disk (`underlying`) */
struct part {
    inode_t *disk;
    xoff_t start;
};

struct parts_scan {
    inode_t *disk;
    const char *name;
    const char *kind;
    int shift; /* Size of a sector, always a power of 2 */
    uint64_t sectors;
    char *buf; /* One sector */
    int count;
    uint64_t first[PARTS_MAX];
    uint64_t last[PARTS_MAX];
};

_Static_assert(sizeof(mbr_sector_t) == 512, "Wrong size of the MBR");
_Static_assert(sizeof(gpt_header_t) == 92, "Wrong size of the GPT header");
_Static_assert(sizeof(gpt_part_t) == 128, "Wrong size of the GPT entries");

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

static bool part_is_inside(inode_t *ino, size_t len, xoff_t off)
{
    if (off >= 0 && off <= ino->length && (xoff_t)len <= ino->length - off)
        return true;
    errno = EIO;
    return false;
}

static int part_read(inode_t *ino, char *buf, size_t len, xoff_t off, int flags)
{
    part_t *part = ino->drv_data;
    if (!part_is_inside(ino, len, off))
        return -1;
    return part->disk->ops->read(part->disk, buf, len, part->start + off, flags);
}

static int part_write(inode_t *ino, const char *buf, size_t len, xoff_t off, int flags)
{
    part_t *part = ino->drv_data;
    if (!part_is_inside(ino, len, off))
        return -1;
    if (part->disk->ops->write == NULL) {
        errno = EROFS;
        return -1;
    }
    return part->disk->ops->write(part->disk, buf, len, part->start + off, flags);
}

static void part_close(inode_t *ino)
{
    part_t *part = ino->drv_data;
    splock_lock(&__vfs_share->lock);
    ino->dev->underlying = NULL; // See vfs_code_users()
    splock_unlock(&__vfs_share->lock);
    vfs_close_inode(part->disk);
    kfree(part);
}

static const ino_ops_t part_ops = {
    .read = part_read,
    .write = part_write,
    .close = part_close,
};

/* The disk which holds this partition, NULL for any other device */
inode_t *vfs_disk_of(device_t *dev)
{
    return dev->ops == &part_ops ? dev->underlying : NULL;
}

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

static int parts_read(parts_scan_t *scan, uint64_t lba)
{
    if (lba >= scan->sectors)
        return -1;
    return scan->disk->ops->read(scan->disk, scan->buf, 1 << scan->shift, (xoff_t)(lba << scan->shift), 0);
}

/* Add a partition, `last` is its last sector */
static inode_t *parts_add(parts_scan_t *scan, int no, uint64_t first, uint64_t last)
{
    const char *error = NULL;
    if (first == 0 || first > last || last >= scan->sectors)
        error = "is out of the disk";
    else if (scan->count >= PARTS_MAX)
        error = "is one too many";
    for (int i = 0; error == NULL && i < scan->count; ++i) {
        if (first <= scan->last[i] && last >= scan->first[i])
            error = "overlaps another one";
    }
    if (error != NULL) {
        kprintf(KL_ERR, "The partition %d of %s %s, ignored\n", no, scan->name, error);
        return NULL;
    }
    scan->first[scan->count] = first;
    scan->last[scan->count] = last;
    scan->count++;

    device_t *disk = scan->disk->dev;
    part_t *part = kalloc(sizeof(part_t));
    part->disk = vfs_open_inode(scan->disk);
    part->start = (xoff_t)(first << scan->shift);
    inode_t *ino = vfs_inode(no, FL_BLK, NULL, &part_ops);
    ino->drv_data = part;
    ino->lba = (size_t)first;
    ino->length = (xoff_t)((last - first + 1) << scan->shift);
    ino->mode = scan->disk->mode;
    ino->btime = ino->ctime = ino->mtime = ino->atime = xtime_read(XTIME_CLOCK);
    ino->dev->block = disk->block;
    ino->dev->flags = disk->flags & FD_RDONLY;
    ino->dev->devclass = kstrdup(scan->kind);
    ino->dev->underlying = scan->disk;
    return ino;
}

/* Give its name to a partition, the device is complete */
static void parts_register(parts_scan_t *scan, int no, inode_t *ino)
{
    char name[48];
    int lg = strlen(scan->name);
    bool digit = scan->name[lg - 1] >= '0' && scan->name[lg - 1] <= '9';
    snprintf(name, sizeof(name), "%s%s%d", scan->name, digit ? "p" : "", no);
    devfs_register(ino, name);
    vfs_close_inode(ino);
}

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */
/* MBR */

static bool mbr_is_extended(mbr_part_t *entry)
{
    return entry->type == 0x05 || entry->type == 0x0F || entry->type == 0x85;
}

static bool mbr_add(parts_scan_t *scan, int no, mbr_part_t *entry, uint64_t base)
{
    char model[16];
    uint64_t first = base + entry->start;
    inode_t *ino = parts_add(scan, no, first, first + entry->length - 1);
    if (ino == NULL)
        return false;
    snprintf(model, sizeof(model), "type %02x", entry->type);
    ino->dev->model = kstrdup(model);
    parts_register(scan, no, ino);
    return true;
}

/* Each logical partition has its own table: the first entry is the partition, and the
 * second one tells where is the next table. */
static void mbr_scan_extended(parts_scan_t *scan, uint64_t start, uint64_t length)
{
    mbr_part_t entries[2];
    mbr_sector_t *mbr = (mbr_sector_t *)scan->buf;
    uint64_t lba = start;
    int no = 5;
    for (int i = 0; i < PARTS_MAX; ++i) {
        if (parts_read(scan, lba) != 0 || mbr->sign != MBR_SIGN)
            return;
        memcpy(entries, mbr->parts, sizeof(entries));
        if (entries[0].type != 0 && entries[0].length != 0 && !mbr_is_extended(&entries[0])) {
            if (!mbr_add(scan, no++, &entries[0], lba))
                return; // The list is damaged, or it's a loop
        }
        if (!mbr_is_extended(&entries[1]) || entries[1].start == 0 || entries[1].start >= length)
            return;
        lba = start + entries[1].start;
    }
}

static void mbr_scan(parts_scan_t *scan, mbr_part_t *entries)
{
    mbr_part_t *extended = NULL;
    scan->kind = "MBR partition";
    for (int i = 0; i < 4; ++i) {
        if (entries[i].type == 0 || entries[i].length == 0)
            continue;
        if (!mbr_is_extended(&entries[i]))
            mbr_add(scan, i + 1, &entries[i], 0);
        else if (extended == NULL)
            extended = &entries[i];
    }
    if (extended != NULL)
        mbr_scan_extended(scan, extended->start, extended->length);
}

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */
/* GPT */

/* Walk on the entries, `add` is false to only look at their checksum */
static int gpt_entries(parts_scan_t *scan, gpt_header_t *gpt, bool add);

static int gpt_header(parts_scan_t *scan, gpt_header_t *gpt, uint64_t lba)
{
    if (parts_read(scan, lba) != 0)
        return -1;
    memcpy(gpt, scan->buf, sizeof(*gpt));
    if (memcmp(gpt->sign, "EFI PART", 8) != 0 || gpt->lba != lba)
        return -1;
    if (gpt->size < sizeof(*gpt) || gpt->size > (1U << scan->shift))
        return -1;
    ((gpt_header_t *)scan->buf)->crc = 0;
    if (crc32_r(0xFFFFFFFF, scan->buf, gpt->size) != gpt->crc)
        return -1;
    // An entry is never on two sectors
    if (gpt->entries_size < sizeof(gpt_part_t) || gpt->entries_size > (1U << scan->shift) || !POW2(gpt->entries_size))
        return -1;
    if (gpt->entries_count > GPT_ENTRIES_MAX || gpt->entries_lba >= scan->sectors)
        return -1;
    return gpt_entries(scan, gpt, false);
}

/* The identifiers start by three numbers in little-endian, `/dev` writes the bytes in order */
static void gpt_uuid(uint8_t *dst, const uint8_t *src)
{
    static const uint8_t order[16] = { 3, 2, 1, 0, 5, 4, 7, 6, 8, 9, 10, 11, 12, 13, 14, 15 };
    for (int i = 0; i < 16; ++i)
        dst[i] = src[order[i]];
}

/* The name is used as a file name on `/dev/disk/by-label`, of 31 bytes */
static void gpt_label(char *dst, const gpt_part_t *entry)
{
    int lg = 0;
    for (int i = 0; i < 36; ++i) {
        unsigned ch = entry->name[i];
        if (ch == 0)
            break;
        if (ch < 0x20 || ch == 0x7F || ch == '/' || (ch == '.' && lg == 0) || (ch >= 0xD800 && ch < 0xE000))
            ch = '_';
        int bytes = ch < 0x80 ? 1 : ch < 0x800 ? 2 : 3;
        if (lg + bytes > 31)
            break;
        if (bytes == 1)
            dst[lg++] = ch;
        else {
            if (bytes == 2)
                dst[lg++] = 0xC0 | (ch >> 6);
            else {
                dst[lg++] = 0xE0 | (ch >> 12);
                dst[lg++] = 0x80 | ((ch >> 6) & 0x3F);
            }
            dst[lg++] = 0x80 | (ch & 0x3F);
        }
    }
    dst[lg] = '\0';
}

static void gpt_add(parts_scan_t *scan, int no, gpt_header_t *gpt, const gpt_part_t *entry)
{
    char label[32];
    if (entry->first < gpt->first || entry->last > gpt->last) {
        kprintf(KL_ERR, "The partition %d of %s is on the table, ignored\n", no, scan->name);
        return;
    }
    inode_t *ino = parts_add(scan, no, entry->first, entry->last);
    if (ino == NULL)
        return;
    gpt_uuid(ino->dev->uuid, entry->uuid);
    gpt_label(label, entry);
    if (label[0] != '\0')
        ino->dev->devname = kstrdup(label);
    parts_register(scan, no, ino);
}

static int gpt_entries(parts_scan_t *scan, gpt_header_t *gpt, bool add)
{
    static const uint8_t unused[16];
    uint32_t crc = 0xFFFFFFFF;
    uint32_t per_sector = (1U << scan->shift) / gpt->entries_size;
    for (uint32_t i = 0; i < gpt->entries_count; ++i) {
        uint32_t idx = i & (per_sector - 1);
        if (idx == 0 && parts_read(scan, gpt->entries_lba + i / per_sector) != 0)
            return -1;
        const gpt_part_t *entry = (gpt_part_t *)&scan->buf[idx * gpt->entries_size];
        if (!add)
            crc = ~crc32_r(crc, entry, gpt->entries_size);
        else if (memcmp(entry->type, unused, 16) != 0)
            gpt_add(scan, i + 1, gpt, entry);
    }
    return add || ~crc == gpt->entries_crc ? 0 : -1;
}

static void gpt_scan(parts_scan_t *scan)
{
    gpt_header_t gpt;
    scan->kind = "GPT partition";
    if (gpt_header(scan, &gpt, 1) != 0) {
        if (gpt_header(scan, &gpt, scan->sectors - 1) != 0) {
            kprintf(KL_ERR, "The partition table of %s is damaged\n", scan->name);
            return;
        }
        kprintf(KL_ERR, "The first partition table of %s is damaged, use its copy\n", scan->name);
    }
    gpt_entries(scan, &gpt, true);
}

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

/* Look for the partitions of a disk. The caller must hold `mount_lock`. */
static void parts_scan(inode_t *disk, const char *name)
{
    // The CD-ROM created for USB sticks also have a table, which is useless there
    size_t block = disk->dev->block;
    if ((block != 512 && block != 4096) || disk->ops->read == NULL || *name == '\0')
        return;

    mbr_part_t entries[4];
    parts_scan_t *scan = kalloc(sizeof(parts_scan_t));
    scan->disk = disk;
    scan->name = name;
    scan->shift = block == 512 ? 9 : 12;
    scan->sectors = (uint64_t)disk->length >> scan->shift;
    scan->buf = kalloc(block);

    // The first sector of a volume has the same signature, with code instead of entries
    mbr_sector_t *mbr = (mbr_sector_t *)scan->buf;
    bool table = scan->sectors > 2 && parts_read(scan, 0) == 0 && mbr->sign == MBR_SIGN;
    bool gpt = false;
    for (int i = 0; table && i < 4; ++i) {
        table = (mbr->parts[i].boot & 0x7F) == 0;
        gpt = gpt || mbr->parts[i].type == MBR_GPT;
    }
    if (table) {
        memcpy(entries, mbr->parts, sizeof(entries));
        if (gpt)
            gpt_scan(scan);
        else
            mbr_scan(scan, entries);
    }
    kfree(scan->buf);
    kfree(scan);
}

/* Register a device on `/dev`, a disk comes with its partitions */
int vfs_mkdev(/* fnode_t *parent, */inode_t *ino, const char *name)
{
    if (ino->type != FL_BLK)
        return devfs_register(ino, name);
    mtx_lock(&__vfs_share->mount_lock);
    int ret = devfs_register(ino, name);
    if (ret == 0)
        parts_scan(ino, name);
    mtx_unlock(&__vfs_share->mount_lock);
    return ret;
}
EXPORT_SYMBOL(vfs_mkdev, 0);

/* Read again the table of a disk, the caller must hold `mount_lock` */
int vfs_rescan_locked(inode_t *disk)
{
    char name[32];
    if (disk->type != FL_BLK || vfs_disk_of(disk->dev) != NULL) {
        errno = EINVAL;
        return -1;
    }
    if (vfs_is_removed(disk)) {
        errno = ENODEV;
        return -1;
    }
    vfs_scavenge(0); // The names we have kept
    if (vfs_is_volume(disk) || devfs_parts_used(disk)) {
        errno = EBUSY;
        return -1;
    }
    if (devfs_name_of(disk, name) != 0) {
        errno = ENODEV;
        return -1;
    }
    devfs_remove_parts(disk);
    parts_scan(disk, name);
    errno = 0;
    return 0;
}

/* The table of this disk has changed. It fails if one of the partitions is used. */
int vfs_rescan(inode_t *disk)
{
    mtx_lock(&__vfs_share->mount_lock);
    int ret = vfs_rescan_locked(disk);
    mtx_unlock(&__vfs_share->mount_lock);
    return ret;
}
EXPORT_SYMBOL(vfs_rescan, 0);
