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
#include "isofs.h"
#include <kernel/mods.h>
#include <time.h>

inode_t *isofs_mount(inode_t *dev, const char *options);
// int isofs_umount(inode_t* ino);

inode_t *isofs_lookup(inode_t *dir, const char *name, void *acl);
int isofs_read(inode_t *ino, void *buffer, size_t length, xoff_t offset);
int isofs_readlink(inode_t *ino, char *buf, int len);

xoff_t *isofs_opendir(inode_t *dir);
inode_t *isofs_readdir(inode_t *dir, char *name, xoff_t *ctx);
int isofs_closedir(inode_t *dir, xoff_t *ctx);

void isofs_close(inode_t *ino);

ino_ops_t iso_reg_ops = {
    .read = (void *)isofs_read,
    .close = isofs_close,
};

ino_ops_t iso_lnk_ops = {
    .readlink = isofs_readlink,
    .close = isofs_close,
};

ino_ops_t iso_dir_ops = {
    .lookup = isofs_lookup,
    .opendir = (void *)isofs_opendir,
    .readdir = (void *)isofs_readdir,
    .closedir = (void *)isofs_closedir,
    .close = isofs_close,
};


/* Read the entries of Rock Ridge: NM for the name, PX for the mode, SL for the
 * target of a link. CE gives another place where there are more of them. */
static void isofs_rockridge(inode_t *dev, ISOFS_file_t *file, const uint8_t *data, int len, int depth)
{
    unsigned next[3] = { 0, 0, 0 };
    while (len >= 4) {
        const ISOFS_susp_t *en = (const void *)data;
        if (en->length < 4 || en->length > len)
            break;
        int bytes = en->length - 4;
        if (memcmp(en->sign, "NM", 2) == 0 && bytes > 1) {
            size_t lg = strlen(file->name);
            size_t cp = MIN((size_t)bytes - 1, sizeof(file->name) - 1 - lg);
            if ((en->data[0] & 0x6) == 0) // Not for `.` and `..`
                memcpy(&file->name[lg], &en->data[1], cp);
        } else if (memcmp(en->sign, "PX", 2) == 0 && bytes >= 8) {
            file->mode = en->data[0] | (en->data[1] << 8);
        } else if (memcmp(en->sign, "SL", 2) == 0 && bytes >= 1) {
            int pos = 1;
            while (pos + 2 <= bytes) {
                const uint8_t *part = &en->data[pos];
                int lg = part[1];
                if (pos + 2 + lg > bytes)
                    break;
                const char *text = part[0] & ISOFS_SL_CURRENT ? "." : part[0] & ISOFS_SL_PARENT ? ".." : NULL;
                if (text != NULL)
                    lg = strlen(text);
                else
                    text = (const char *)&part[2];
                size_t used = strlen(file->link);
                bool slash = (part[0] & ISOFS_SL_CONTINUE) == 0;
                if (used + lg + 1 < sizeof(file->link)) {
                    memcpy(&file->link[used], text, lg);
                    if (slash)
                        file->link[used + lg] = '/';
                }
                pos += 2 + part[1];
            }
        } else if (memcmp(en->sign, "CE", 2) == 0 && bytes >= 24) {
            for (int i = 0; i < 3; ++i) {
                const uint8_t *val = &en->data[i * 8];
                next[i] = val[0] | (val[1] << 8) | (val[2] << 16) | ((unsigned)val[3] << 24);
            }
        }
        data += en->length;
        len -= en->length;
    }

    if (next[2] == 0 || depth >= 8 || next[1] >= ISOFS_SECTOR_SIZE || next[2] > ISOFS_SECTOR_SIZE - next[1])
        return;
    struct bkmap bk;
    uint8_t *ptr = bkmap(&bk, next[0], ISOFS_SECTOR_SIZE, 0, dev, VM_RD);
    if (ptr != NULL)
        isofs_rockridge(dev, file, &ptr[next[1]], next[2], depth + 1);
    bkunmap(&bk);
}

/* Read the record at this offset of the directory, and give the next one.
 * Return false at the end, or if the volume is broken. */
static bool isofs_record(inode_t *dir, ISOFS_file_t *file, xoff_t *poffset)
{
    inode_t *dev = dir->dev->underlying;
    while (*poffset < dir->length) {
        unsigned lba = dir->lba + (unsigned)(*poffset / ISOFS_SECTOR_SIZE);
        int off = (int)(*poffset % ISOFS_SECTOR_SIZE);
        struct bkmap bk;
        char *ptr = bkmap(&bk, lba, ISOFS_SECTOR_SIZE, 0, dev, VM_RD);
        if (ptr == NULL) {
            errno = EIO;
            return false;
        }

        ISOFS_entry_t *entry = ADDR_OFF(ptr, off);
        int size = entry->lengthRecord;
        if (size == 0) { // A record is never on two sectors
            bkunmap(&bk);
            *poffset += ISOFS_SECTOR_SIZE - off;
            continue;
        }

        int head = offsetof(ISOFS_entry_t, fileId);
        int len = off + size > ISOFS_SECTOR_SIZE || size <= head ? -1 : entry->lengthFileId;
        if (len < 0 || head + len > size) {
            bkunmap(&bk);
            errno = EIO;
            return false;
        }

        *poffset += size;
        if (len == 1 && (entry->fileId[0] == 0 || entry->fileId[0] == 1)) {
            bkunmap(&bk); // This directory, and its parent
            continue;
        }

        memset(file, 0, sizeof(*file));
        // Empty files share the same block, only the place of the record is unique
        file->no = (unsigned)(((xoff_t)lba * ISOFS_SECTOR_SIZE + off) / 2);
        file->lba = entry->locExtendLE;
        file->length = entry->dataLengthLE;
        file->directory = (entry->fileFlag & 2) != 0;
        struct tm tm;
        memset(&tm, 0, sizeof(struct tm));
        tm.tm_year = entry->recordYear;
        tm.tm_mon = entry->recordMonth - 1;
        tm.tm_mday = entry->recordDay;
        tm.tm_hour = entry->recordHour;
        tm.tm_min = entry->recordMinute;
        tm.tm_sec = entry->recordSecond;
        file->time = mktime(&tm) - (int8_t)entry->recordTimelag * 15 * 60;

        int extra = ALIGN_UP(head + len, 2);
        isofs_rockridge(dev, file, (uint8_t *)entry + extra, size - extra, 0);
        if (file->name[0] == '\0') {
            // Without the extension the names are such as `FILE.TXT;1`
            memcpy(file->name, entry->fileId, len);
            char *version = strrchr(file->name, ';');
            if (version != NULL)
                *version = '\0';
            len = strlen(file->name);
            if (len > 1 && file->name[len - 1] == '.')
                file->name[len - 1] = '\0';
        }
        // The slash is only between the names
        len = strlen(file->link);
        if (len > 1 && file->link[len - 1] == '/')
            file->link[len - 1] = '\0';
        bkunmap(&bk);
        return true;
    }
    errno = ENOENT;
    return false;
}

typedef struct ISO_info iso_volume_t;

static inode_t *isofs_inode(inode_t *dir, ISOFS_file_t *file)
{
    iso_volume_t *vol = dir->drv_data;
    bool link = file->link[0] != '\0' && !file->directory;
    ftype_t type = file->directory ? FL_DIR : link ? FL_LNK : FL_REG;
    ino_ops_t *ops = file->directory ? &iso_dir_ops : link ? &iso_lnk_ops : &iso_reg_ops;
    inode_t *ino = vfs_inode(file->no, type, dir->dev, ops);
    ino->length = link ? (xoff_t)strlen(file->link) : (xoff_t)file->length;
    ino->lba = file->lba;
    ino->mode = file->mode != 0 ? file->mode & 07777 : file->directory ? 0755 : 0644;
    ino->ctime = SEC_TO_USEC(file->time);
    ino->btime = ino->ctime;
    ino->atime = ino->ctime;
    ino->mtime = ino->ctime;
    splock_lock(&ino->lock);
    if (ino->drv_data == NULL)
        atomic_inc(&vol->rcu); // This one is new
    ino->drv_data = vol;
    splock_unlock(&ino->lock);
    return ino;
}

void isofs_close(inode_t *ino)
{
    iso_volume_t *vol = ino->drv_data;
    if (atomic_xadd(&vol->rcu, -1) == 1) {
        vfs_close_inode(ino->dev->underlying);
        kfree(vol);
    }
}

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */


xoff_t *isofs_opendir(inode_t *dir)
{
    xoff_t *poffset = kalloc(sizeof(xoff_t));
    errno = 0;
    return poffset;
}

int isofs_closedir(inode_t *dir, xoff_t *poffset)
{
    kfree(poffset);
    errno = 0;
    return 0;
}

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */


inode_t *isofs_lookup(inode_t *dir, const char *name, void *acl)
{
    ISOFS_file_t *file = kalloc(sizeof(ISOFS_file_t));
    xoff_t offset = 0;
    inode_t *ino = NULL;
    while (ino == NULL && isofs_record(dir, file, &offset)) {
        if (strcmp(name, file->name) == 0)
            ino = isofs_inode(dir, file);
    }
    int err = ino != NULL ? 0 : errno;
    kfree(file);
    errno = err;
    return ino;
}

inode_t *isofs_readdir(inode_t *dir, char *name, xoff_t *poffset)
{
    ISOFS_file_t *file = kalloc(sizeof(ISOFS_file_t));
    inode_t *ino = NULL;
    if (isofs_record(dir, file, poffset)) {
        strcpy(name, file->name);
        ino = isofs_inode(dir, file);
    }
    int err = ino != NULL ? 0 : errno;
    kfree(file);
    errno = err;
    return ino;
}

/* Copy the target of a link, return its length. The number of the inode gives the
 * place of its record. */
int isofs_readlink(inode_t *ino, char *buf, int len)
{
    ISOFS_file_t *file = kalloc(sizeof(ISOFS_file_t));
    xoff_t place = (xoff_t)ino->no * 2;
    // Seen as a directory which has only the sector of this record
    inode_t dir = { .dev = ino->dev, .lba = (size_t)(place / ISOFS_SECTOR_SIZE), .length = ISOFS_SECTOR_SIZE };
    xoff_t offset = place % ISOFS_SECTOR_SIZE;
    int ret = -1;
    int err = EIO;
    if (isofs_record(&dir, file, &offset)) {
        int lg = strlen(file->link);
        err = lg < len ? 0 : ERANGE;
        if (lg < len) {
            strcpy(buf, file->link);
            ret = lg;
        }
    }
    kfree(file);
    errno = err;
    return ret;
}

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

/* Fill a page, what is after the end of the file is cleared */
int isofs_read(inode_t *ino, void *buffer, size_t length, xoff_t offset)
{
    size_t bytes = offset < ino->length ? (size_t)MIN((xoff_t)length, ino->length - offset) : 0;
    memset((char *)buffer + bytes, 0, length - bytes);
    if (bytes == 0)
        return 0;
    int ret = vfs_read(ino->dev->underlying, buffer, bytes, (xoff_t)ino->lba * ISOFS_SECTOR_SIZE + offset, 0);
    return ret == (int)bytes ? 0 : -1;
}


/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

inode_t *isofs_mount(inode_t *dev, const char *options)
{
    struct ISO_info *info = NULL;
    if (dev == NULL || (dev->type != FL_BLK && dev->type != FL_REG)) {
        errno = ENODEV;
        return NULL;
    }

    // Read volume descriptors
    for (int lba = 16; ; lba++) {
        struct bkmap bk;
        ISOFS_descriptor_t *descriptor = bkmap(&bk, lba, ISOFS_SECTOR_SIZE, 0, dev, VM_RD);
        if (descriptor == NULL || lba >= 16 + ISOFS_MAX_DESCRIPTORS) {
            bkunmap(&bk);
            if (info)
                kfree(info);
            errno = EIO;
            return NULL;
        }
        if ((descriptor->magicInt[0] & 0xFFFFFF00) != ISOFS_STD_ID1 ||
            (descriptor->magicInt[1] & 0x0000FFFF) != ISOFS_STD_ID2 ||
            (descriptor->type != ISOFS_VOLDESC_PRIM && !info)) {
            if (info)
                kfree(info);

            kprintf(-1, "isofs] Not a volume descriptor at lba %d\n", lba);
            bkunmap(&bk);
            errno = EBADF;
            return NULL;
        }

        // Primary descriptor
        if (descriptor->type == ISOFS_VOLDESC_PRIM) {
            if (info != NULL) {
                kfree(info);
                bkunmap(&bk);
                errno = EBADF;
                return NULL;
            }
            info = (struct ISO_info *)kalloc(sizeof(struct ISO_info));
            info->bootable = false;
            info->created = 0;
            info->sectorSize = descriptor->logicBlockSizeLE;
            info->sectorCount = descriptor->volSpaceSizeLE;
            info->lbaroot = descriptor->rootDir.locExtendLE;
            info->lgthroot = descriptor->rootDir.dataLengthLE;
            memcpy(info->name, descriptor->volname, 32);
            info->name[32] = '\0';
            int i = 31;
            while (i >= 0 && info->name[i] == ' ')
                info->name[i--] = '\0';

        // Boot descriptor
        } else if (descriptor->type == ISOFS_VOLDESC_BOOT) {
            if (info)
                info->bootable = true;

        // Terminal descriptor
        } else if (descriptor->type == ISOFS_VOLDESC_TERM) {
            bkunmap(&bk);
            break;

        // Unknown descriptor
        } else {
            kprintf(-1, "isofs] Unknown volume descriptor id %d\n", descriptor->type);
        }

        bkunmap(&bk);
    }

    inode_t *ino = vfs_inode(ISOFS_ROOT_INO, FL_DIR, NULL, &iso_dir_ops);
    ino->length = info->lgthroot;
    ino->lba = info->lbaroot;
    ino->mode = 0755;
    ino->dev->flags = FD_RDONLY;
    ino->dev->devclass = kstrdup("isofs");
    ino->dev->devname = kstrdup(info->name);
    ino->dev->underlying = vfs_open_inode(dev);
    ino->drv_data = info;
    info->rcu = 1;
    return ino;
}

//int isofs_umount(inode_t *ino)
//{
//    return 0;
//}

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */


void isofs_setup()
{
    vfs_addfs("isofs", isofs_mount, NULL);
    vfs_addfs("iso", isofs_mount, NULL);
}

void isofs_teardown()
{
    vfs_rmfs("isofs");
    vfs_rmfs("iso");
}

EXPORT_MODULE(isofs, isofs_setup, isofs_teardown);
