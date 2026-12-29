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
#ifndef _SRC_ISOFS_H
#define _SRC_ISOFS_H 1

#include <kernel/vfs.h>
#include <string.h>
#include <kernel/errno.h>

#define FILENAME_MAX 255
#define ISOFS_SECTOR_SIZE  2048
#define ISOFS_MAX_DESCRIPTORS  64
#define ISOFS_ROOT_INO  1 /* The others are the places of their records */

/* Identificators for volume descriptors */
#define ISOFS_STD_ID1    0x30444300
#define ISOFS_STD_ID2    0x00003130
#define ISOFS_VOLDESC_BOOT 0
#define ISOFS_VOLDESC_PRIM 1
#define ISOFS_VOLDESC_SUP  2
#define ISOFS_VOLDESC_VOL  3
#define ISOFS_VOLDESC_TERM 255

typedef struct ISOFS_entry ISOFS_entry_t;
typedef struct ISOFS_descriptor ISOFS_descriptor_t;
typedef struct ISOFS_susp ISOFS_susp_t;
typedef struct ISOFS_file ISOFS_file_t;
typedef struct ISO_info ISO_info_t;


/* Structure of a Directory entry in isofs FS */
PACK(struct ISOFS_entry {
    uint8_t lengthRecord;
    uint8_t extLengthRecord;
    uint32_t locExtendLE;
    int locExtendBE;
    uint32_t dataLengthLE;
    int dataLengthBE;
    uint8_t recordYear;
    uint8_t recordMonth;
    uint8_t recordDay;
    uint8_t recordHour;
    uint8_t recordMinute;
    uint8_t recordSecond;
    char recordTimelag;
    uint8_t fileFlag;
    uint8_t fileUnitSize;
    uint8_t gapSize;
    short volSeqNumLE;
    short volSeqNumBE;
    uint8_t lengthFileId;
    char fileId[1];
});

/* Entries of the "System Use Sharing Protocol", they follow the name of the file.
 * The extension Rock Ridge uses them for the names and the modes of UNIX. */
PACK(struct ISOFS_susp {
    char sign[2];
    uint8_t length;
    uint8_t version;
    uint8_t data[1];
});

#define ISOFS_NM_CONTINUE 1 /* The name goes on with the next entry */
#define ISOFS_SL_CONTINUE 1
#define ISOFS_SL_CURRENT 2
#define ISOFS_SL_PARENT 4
#define ISOFS_SL_ROOT 8

/* Content of a directory record */
struct ISOFS_file {
    unsigned no;
    unsigned lba;
    unsigned length;
    int mode; // Type and mode of UNIX, zero without Rock Ridge
    bool directory;
    time_t time;
    char name[256];
    char link[256];
};

/* Structure of the Primary volume descriptor in isofs FS */
PACK(struct ISOFS_descriptor {
    union {
        struct {
            unsigned char type;
            char magic[7];
        };
        int magicInt[2];
    };
    char sysname[32];
    char volname[32];
    char unused1[8];
    int volSpaceSizeLE;
    int volSpaceSizeBE;
    char unused2[32];
    short volSetSizeLE;
    short volSetSizeBE;
    short volSeqNumberLE;
    short volSeqNumberBE;
    short logicBlockSizeLE;
    short logicBlockSizeBE;
    int pathTableSizeLE;
    int pathTableSizeBE;
    int locOccLpathTable;
    int locOccOptLpathTable;
    int locOccMpathTable;
    int locOccOptMpathTable;
    ISOFS_entry_t rootDir;
    char volsetname[128];
    char publishId[128];
    char dataPrepId[128];
    char applicationId[128];
    char otherId[128];
    char dateYears[4];
    char dateMonths[2];
    char dateDays[2];
    char dateHours[2];
    char dateMinutes[2];
    char dateSeconds[2];
    char dateHundredthsSec[2];
    char timelag;
});

struct ISO_info {
    time_t created;
    bool bootable;
    uint32_t lbaroot;
    uint32_t lgthroot;
    int sectorCount;
    int sectorSize;
    char name[128];
    atomic_int rcu;
};

#endif  /* _SRC_ISOFS_H */
