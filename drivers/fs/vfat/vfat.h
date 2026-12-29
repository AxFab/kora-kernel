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
#ifndef _SRC_VFAT_H
#define _SRC_VFAT_H 1

#include <kernel/vfs.h>
#include <kernel/stdc.h>
#include <kernel/errno.h>
#include <kernel/memory.h>
#include <kora/mcrs.h>
#include <kora/llist.h>
#include <string.h>

// https://wiki.osdev.org/FAT
// Microsoft Extensible Firmware Initiative FAT32 File System Specification, 1.03

#define FAT12 12
#define FAT16 16
#define FAT32 32

/* Limits of the number of clusters, the format is chosen from it */
#define FAT12_MAX_CLUSTERS 4084
#define FAT16_MAX_CLUSTERS 65524
#define FAT32_MAX_CLUSTERS 0x0FFFFFF4

#define ATTR_READ_ONLY 0x01
#define ATTR_HIDDEN 0x02
#define ATTR_SYSTEM 0x04
#define ATTR_VOLUME_ID 0x08
#define ATTR_DIRECTORY 0x10
#define ATTR_ARCHIVE 0x20
#define ATTR_LONG_NAME 0x0F
#define ATTR_LONG_NAME_MASK 0x3F

/* First character of the name of an entry */
#define FAT_ENTRY_END 0x00 // Free, as every entry after it
#define FAT_ENTRY_FREE 0xE5
#define FAT_ENTRY_E5 0x05 // The name really starts by 0xE5

/* DIR_NTRes: a short name written with lower case letters, as Windows NT does */
#define FAT_LOWER_BASE 0x08
#define FAT_LOWER_EXT 0x10

#define FAT_LONG_LAST 0x40 // LDIR_Ord: end of the name, which is the first entry
#define FAT_LONG_CHARS 13
#define FAT_LONG_MAX 255
#define FAT_SLOTS 21 // Entries used by a file: 20 for its long name, and the short one
#define FAT_DIR_ENTRIES 65536 // Maximum of entries on a directory

#define FAT_STATE_DIRTY 0x01 // BS_Reserved1: not unmounted cleanly

#define FAT_INFO_MAGIC1 0x41615252
#define FAT_INFO_MAGIC2 0x61417272
#define FAT_UNKNOWN 0xFFFFFFFF


PACK(struct fat_bpb16 {
    uint8_t BS_DrvNum;
    uint8_t BS_Reserved1;
    uint8_t BS_BootSig;
    uint32_t BS_VolID;
    char BS_VolLab[11];
    char BS_FilSysType[8];
});

PACK(struct fat_bpb32 {
    uint32_t BPB_FATSz32;
    uint16_t BPB_ExtFlags;
    uint16_t BPB_FSVer;
    uint32_t BPB_RootClus;
    uint16_t BPB_FSInfo;
    uint16_t BPB_BkBootSec;
    char BPB_Reserved[12];
    uint8_t BS_DrvNum;
    uint8_t BS_Reserved1;
    uint8_t BS_BootSig;
    uint32_t BS_VolID;
    char BS_VolLab[11];
    char BS_FilSysType[8];
});

PACK(struct fat_bpb {
    uint8_t BS_jmpBoot[3];
    char BS_OEMName[8];
    uint16_t BPB_BytsPerSec;
    uint8_t BPB_SecPerClus;
    uint16_t BPB_ResvdSecCnt;
    uint8_t BPB_NumFATs;
    uint16_t BPB_RootEntCnt;
    uint16_t BPB_TotSec16;
    uint8_t BPB_Media;
    uint16_t BPB_FATSz16;
    uint16_t BPB_SecPerTrk;
    uint16_t BPB_NumHeads;
    uint32_t BPB_HiddSec;
    uint32_t BPB_TotSec32;
    union {
        struct fat_bpb16 f16;
        struct fat_bpb32 f32;
    };
});

PACK(struct fat_info {
    uint32_t FSI_LeadSig;
    uint8_t FSI_Reserved1[480];
    uint32_t FSI_StrucSig;
    uint32_t FSI_Free_Count;
    uint32_t FSI_Nxt_Free;
    uint8_t FSI_Reserved2[12];
    uint32_t FSI_TrailSig;
});

PACK(struct fat_entry {
    uint8_t DIR_Name[11];
    uint8_t DIR_Attr;
    uint8_t DIR_NTRes;
    uint8_t DIR_CrtTimeTenth;
    uint16_t DIR_CrtTime;
    uint16_t DIR_CrtDate;
    uint16_t DIR_LstAccDate;
    uint16_t DIR_FstClusHI;
    uint16_t DIR_WrtTime;
    uint16_t DIR_WrtDate;
    uint16_t DIR_FstClusLO;
    uint32_t DIR_FileSize;
});

PACK(struct fat_long {
    uint8_t LDIR_Ord;
    uint8_t LDIR_Name1[10];
    uint8_t LDIR_Attr;
    uint8_t LDIR_Type;
    uint8_t LDIR_Chksum;
    uint8_t LDIR_Name2[12];
    uint16_t LDIR_FstClusLO;
    uint8_t LDIR_Name3[4];
});

typedef struct fat_bpb fat_bpb_t;
typedef struct fat_info fat_info_t;
typedef struct fat_entry fat_entry_t;
typedef struct fat_long fat_long_t;

typedef struct fat_page fat_page_t;
typedef struct fat_volume fat_volume_t;
typedef struct fat_file fat_file_t;
typedef struct fat_slots fat_slots_t;
typedef struct fat_cursor fat_cursor_t;
typedef struct fat_iterator fat_iterator_t;

/* An operation keeps few pages at the time: a directory, a table and some data */
#define FAT_MAPS 8

/* Page of the device used by the current operation */
struct fat_page {
    xoff_t off;
    size_t phys;
    char *ptr;
    int usage;
    unsigned age;
    bool dirty;
};

/* A file which is used. FAT has no inodes, so a file is known by the position of
 * its entry; `no` is the number that we give to its inode. */
struct fat_file {
    llnode_t node;
    fat_volume_t *vol;
    unsigned no;
    int refs;                   /* Inodes which use this structure */
    bool root;
    bool deleted;               /* Without any entry, the clusters are released later */
    xoff_t pos;                 /* Position of the entry on the device */
    fat_entry_t en;             /* Copy of the entry */
    uint32_t cur_index;         /* The last cluster used, to not follow the chain again */
    uint32_t cur_cluster;
};

/* Position of all the entries used by one file, the short one is the last */
struct fat_slots {
    int count;
    xoff_t pos[FAT_SLOTS];
    uint8_t saved[FAT_SLOTS];
};

/* Place on a directory. Entries never move, so it can be kept between two calls */
struct fat_cursor {
    uint32_t cluster;           /* Zero for the root of FAT12 and FAT16 */
    uint32_t left;              /* Entries left on this cluster */
    uint32_t index;
    xoff_t off;                 /* Position of the next entry on the device */
};

/* Look over the files of a directory */
struct fat_iterator {
    fat_cursor_t cur;
    fat_entry_t en;
    fat_slots_t slots;
    char name[256];
    char alias[16];             /* Short name, when there is a long one too */
    uint16_t buf[20 * FAT_LONG_CHARS + 1];
};

struct fat_volume {
    inode_t *blkdev;
    device_t *dev;
    int type;                   /* FAT12, FAT16 or FAT32 */
    uint32_t cluster_size;      /* In bytes */
    uint32_t clusters;          /* The last cluster is `clusters + 1` */
    uint32_t root_cluster;      /* Only for FAT32 */
    uint32_t root_entries;      /* Not for FAT32 */
    xoff_t root_off;
    xoff_t data_off;
    xoff_t table_off;
    xoff_t table_size;
    unsigned tables;            /* Copies of the table to write */
    xoff_t info_off;            /* Zero if there is no FSInfo */
    unsigned state_off;         /* Position of the state, on the first sector */

    uint32_t free;              /* Free clusters, or FAT_UNKNOWN */
    uint32_t next;              /* Where to look for a free cluster */
    bool rdonly;
    bool started;               /* Something was written, the state is `dirty` */
    bool dirty;                 /* The counters have changed */
    uint8_t state;              /* State to restore once unmounted */
    atomic_int rcu;             /* Inodes in use */
    unsigned last_no;

    mtx_t lock;                 /* Only one operation at the time */
    unsigned age;
    bool failed;                /* Some data were not written */
    fat_page_t maps[FAT_MAPS];
    llhead_t files;
    fat_iterator_t iter;        /* Too large for the stack, only one at the time */
};


// Volume, see module.c
/* Start an operation on the volume, fails with EROFS if it can't be written */
int fat_lock(fat_volume_t *vol, bool write);
/* Complete an operation, and write everything that has been changed */
int fat_unlock(fat_volume_t *vol);
/* Get some bytes of the device, up to the end of the page. It stays mapped until
 * `fat_unmap`. */
void *fat_map(fat_volume_t *vol, xoff_t off, bool write);
void fat_unmap(fat_volume_t *vol, void *ptr);
int fat_clear(fat_volume_t *vol, xoff_t off, size_t len);
/* Release the volume, once the last inode is closed */
void fat_umount(fat_volume_t *vol);


// -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=
// The volume must be locked for all of those

// Clusters, see table.c
bool fat_is_cluster(fat_volume_t *vol, uint32_t cluster);
xoff_t fat_cluster_off(fat_volume_t *vol, uint32_t cluster);
/* Find the cluster which follows, it's zero at the end of the chain */
int fat_next(fat_volume_t *vol, uint32_t cluster, uint32_t *next);
int fat_set(fat_volume_t *vol, uint32_t cluster, uint32_t value);
/* Mark the end of a chain */
int fat_set_end(fat_volume_t *vol, uint32_t cluster);
/* Take a free cluster, full of zeros, and put it after `previous` if it's not zero */
uint32_t fat_alloc(fat_volume_t *vol, uint32_t previous);
/* Release a cluster and all of those after it */
void fat_release(fat_volume_t *vol, uint32_t cluster);

// Names, see dentry.c
bool fat_same_name(const char *a, const char *b);
/* Read the short name of an entry, `name` has 25 bytes at least */
void fat_read_short(const fat_entry_t *en, char *name, bool lower);
uint8_t fat_checksum(const uint8_t *name);
/* Convert a name, returns the number of characters or -1 if it's not valid */
int fat_from_utf8(const char *name, uint16_t *buf);
/* Returns -1 if it's longer than 255 bytes */
int fat_to_utf8(const uint16_t *buf, int len, char *name);
/* Write a short name, returns true if it's all we need for this file */
bool fat_short_name(const char *name, fat_entry_t *en, bool *lossy);
/* Make another short name, for each value of `no` */
void fat_alias(fat_entry_t *en, const char *name, unsigned no);
void fat_write_long(fat_long_t *en, const uint16_t *buf, int len, int ord, uint8_t checksum);

uint32_t fat_first(const fat_entry_t *en);
void fat_set_first(fat_entry_t *en, uint32_t cluster);
xtime_t fat_get_time(uint16_t date, uint16_t time);
void fat_set_time(uint16_t *date, uint16_t *time, xtime_t value);

// Directories, see diterator.c
int fat_open_dir(fat_volume_t *vol, fat_file_t *dir, fat_cursor_t *cur);
/* Look for the next file using `vol->iter`. Returns 1 with it, 0 at the end of the
 * directory or -1 on error */
int fat_iterate(fat_volume_t *vol);
/* Returns 1 with the file on `vol->iter`, 0 if it doesn't exist or -1 on error.
 * With `any`, look also for names which only differ by the case, and for aliases. */
int fat_find(fat_volume_t *vol, fat_file_t *dir, const char *name, bool any);
/* Returns 1 if the directory is empty, 0 if it's not or -1 on error */
int fat_is_empty(fat_volume_t *vol, fat_file_t *dir);
/* Write the entries of a new file, its name must not exist. It completes `en` */
int fat_add(fat_volume_t *vol, fat_file_t *dir, const char *name, fat_entry_t *en, xoff_t *pos);
int fat_remove(fat_volume_t *vol, fat_slots_t *slots);
/* Cancel the previous one */
void fat_restore(fat_volume_t *vol, fat_slots_t *slots);
int fat_make_dir(fat_volume_t *vol, fat_file_t *parent, fat_entry_t *en);
int fat_set_parent(fat_volume_t *vol, fat_file_t *dir, fat_file_t *parent);

// Files, see data.c and vfat.c
int fat_resize(fat_volume_t *vol, fat_file_t *file, uint32_t size);
int fat_write_entry(fat_volume_t *vol, fat_file_t *file);
fat_file_t *fat_file(fat_volume_t *vol, xoff_t pos, const fat_entry_t *en);
/* Release the file if there is no inode for it */
void fat_close_file(fat_volume_t *vol, fat_file_t *file);
inode_t *fat_inode(fat_volume_t *vol, fat_file_t *file);

int fat_read(inode_t *ino, char *buffer, size_t length, xoff_t offset, int flags);
int fat_write(inode_t *ino, const char *buffer, size_t length, xoff_t offset, int flags);
int fat_truncate(inode_t *ino, xoff_t length);

// Tools
int fat_format(inode_t *dev, const char *options);
int fat12_format(inode_t *dev, const char *options);
int fat16_format(inode_t *dev, const char *options);
int fat32_format(inode_t *dev, const char *options);

#endif /* _SRC_VFAT_H */
