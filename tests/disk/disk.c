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
/* Driver used by scripts/test-disk.sh, to check the real disk drivers.
 *
 * It writes on the disks `sda` (an ext2 volume), `sdb` (raw data) and `sdc`, which
 * is formatted as FAT, and on the partitions of `sdd`. Only load it on a virtual
 * machine, with images created for this test. */
#include <kernel/vfs.h>
#include <kernel/mods.h>
#include <kernel/tasks.h>
#include <kernel/memory.h>
#include <kernel/errno.h>
#include <kernel/fcntl.h>
#include <string.h>

#define CHUNK 4096
#define WORKERS 3
#define FILES 12

static fs_anchor_t *__fsa;
static atomic_int __ended;
static atomic_int __failed;
static atomic_int __worker_failed;

static void check(bool ok, const char *name)
{
    if (!ok)
        atomic_inc(&__failed);
    kprintf(-1, "%s %s\n", ok ? "[ OK ]" : "[FAIL]", name);
}

/* Each word has a different value, linked to its position */
static void fill(uint32_t *buf, uint32_t seed)
{
    for (unsigned i = 0; i < CHUNK / 4; ++i)
        buf[i] = seed * 0x10001 + i;
}

static bool verify(uint32_t *buf, uint32_t seed)
{
    for (unsigned i = 0; i < CHUNK / 4; ++i) {
        if (buf[i] != seed * 0x10001 + i)
            return false;
    }
    return true;
}

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

/* Write on a disk of 160 Gb, some of the sectors can't be reached without LBA48 */
static void test_raw()
{
    static const uint32_t megas[] = { 0, 1, 7, 130000, 163839 };
    uint32_t *buf = kalloc(CHUNK);
    inode_t *ino = vfs_open(__fsa, "/sdb", NULL, 0, O_RDWR);
    check(ino != NULL && ino->length == 160 * _Gib_, "Size of the raw disk");
    if (ino == NULL)
        return;

    bool ok = true;
    for (unsigned i = 0; i < 5; ++i) {
        fill(buf, i + 1);
        ok = ok && vfs_write(ino, (char *)buf, CHUNK, (xoff_t)megas[i] * _Mib_, 0) == CHUNK;
    }
    check(ok, "Write on the raw disk");

    // Read from the disk, not from the cache
    ok = true;
    for (unsigned i = 0; i < 5; ++i) {
        memset(buf, 0, CHUNK);
        ok = ok && ino->ops->read(ino, (char *)buf, CHUNK, (xoff_t)megas[i] * _Mib_, 0) == 0;
        ok = ok && verify(buf, i + 1);
    }
    check(ok, "Read the raw disk");

    // A single sector, the others must stay
    fill(buf, 9);
    ok = ino->ops->write(ino, (char *)buf, 512, 7 * _Mib_ + 1024, 0) == 0;
    ok = ok && ino->ops->read(ino, (char *)buf, CHUNK, 7 * _Mib_, 0) == 0;
    ok = ok && buf[0] == 0x30003 && buf[256] == 0x90009 && buf[384] == 0x30003 + 384;
    check(ok, "Write a single sector");

    check(ino->ops->read(ino, (char *)buf, CHUNK, ino->length, 0) != 0, "Read after the end of the disk");
    check(ino->ops->write(ino, (char *)buf, CHUNK, ino->length - 512, 0) != 0, "Write after the end of the disk");
    vfs_close_inode(ino);
    kfree(buf);
}

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

/* Many files written by several tasks at the same time */
static void worker(void *arg)
{
    char *path = kalloc(64);
    uint32_t *buf = kalloc(CHUNK);
    unsigned no = (unsigned)(size_t)arg;
    bool ok = true;

    snprintf(path, 64, "/mnt/disk/dir%d", no);
    ok = ok && vfs_mkdir(__fsa, path, NULL, 0755) == 0;
    for (unsigned i = 0; ok && i < FILES; ++i) {
        snprintf(path, 64, "/mnt/disk/dir%d/file%d", no, i);
        inode_t *ino = vfs_open(__fsa, path, NULL, 0644, O_CREAT | O_RDWR);
        ok = ino != NULL;
        for (unsigned j = 0; ok && j <= i; ++j) {
            fill(buf, no * 1000 + i * 20 + j);
            ok = vfs_write(ino, (char *)buf, CHUNK, j * CHUNK, 0) == CHUNK;
        }
        vfs_close_inode(ino);
        if (ok && i % 3 == 2)
            ok = vfs_unlink(__fsa, path, NULL) == 0;
    }
    if (!ok)
        atomic_inc(&__worker_failed);
    kfree(buf);
    kfree(path);
    atomic_inc(&__ended);
    task_stop(0);
}

/* Write files on a volume, mounted on /mnt/disk */
static void test_workers()
{
    __ended = 0;
    __worker_failed = 0;
    for (size_t i = 0; i < WORKERS; ++i)
        task_start("Disk worker", worker, (void *)i);
    while (__ended != WORKERS)
        sleep_timer(50000);
    check(__worker_failed == 0, "Write files from several tasks");
}

static void test_ext2()
{
    char *buf = kalloc(CHUNK);
    int ret = vfs_mount(__fsa, "sda", "ext2", "/mnt/disk", NULL, "");
    check(ret == 0, "Mount the ext2 volume");
    if (ret != 0)
        return;

    inode_t *ino = vfs_open(__fsa, "/mnt/disk/hello.txt", NULL, 0, O_RDONLY);
    check(ino != NULL && vfs_read(ino, buf, 64, 0, 0) == 16 && memcmp(buf, "Hello from host", 15) == 0, "Read a file");
    vfs_close_inode(ino);

    test_workers();

    ino = vfs_open(__fsa, "/mnt/disk/large", NULL, 0644, O_CREAT | O_RDWR);
    bool ok = ino != NULL && vfs_truncate(ino, 3 * _Mib_) == 0;
    fill((uint32_t *)buf, 77);
    ok = ok && vfs_write(ino, buf, CHUNK, 2 * _Mib_ + 100, 0) == CHUNK;
    check(ok, "Write a large file");
    vfs_close_inode(ino);

    ok = vfs_rename(__fsa, "/mnt/disk/dir1", "/mnt/disk/old", NULL) == 0;
    ok = ok && vfs_symlink(__fsa, "/mnt/disk/link", NULL, "old/file0") == 0;
    ok = ok && vfs_unlink(__fsa, "/mnt/disk/hello.txt", NULL) == 0;
    check(ok, "Rename, symlink and unlink");
    check(vfs_umount(__fsa, "/mnt/disk", NULL, 0) == 0, "Unmount");
    kfree(buf);
}

static void test_fat()
{
    static const char *name = "/mnt/disk/A long name.text";
    inode_t *dev = vfs_open(__fsa, "/sdc", NULL, 0, O_RDWR);
    check(dev != NULL && vfs_format("vfat", dev, "") == 0, "Format the FAT volume");
    vfs_close_inode(dev);
    int ret = vfs_mount(__fsa, "sdc", "vfat", "/mnt/disk", NULL, "");
    check(ret == 0, "Mount the FAT volume");
    if (ret != 0)
        return;
    test_workers();

    uint32_t *buf = kalloc(CHUNK);
    inode_t *ino = vfs_open(__fsa, name, NULL, 0644, O_CREAT | O_RDWR);
    bool ok = ino != NULL;
    for (unsigned i = 0; ok && i < 256; ++i) {
        fill(buf, i + 5);
        ok = vfs_write(ino, (char *)buf, CHUNK, i * CHUNK, 0) == CHUNK;
    }
    check(ok, "Write a large file");
    vfs_close_inode(ino);

    ok = vfs_rename(__fsa, "/mnt/disk/dir1", "/mnt/disk/dir0/moved", NULL) == 0;
    ok = ok && vfs_umount(__fsa, "/mnt/disk", NULL, 0) == 0;
    ok = ok && vfs_mount(__fsa, "sdc", "vfat", "/mnt/disk", NULL, "") == 0;
    check(ok, "Rename, unmount and mount again");

    ino = ok ? vfs_open(__fsa, name, NULL, 0, O_RDONLY) : NULL;
    ok = ino != NULL && ino->length == 256 * CHUNK;
    for (unsigned i = 0; ok && i < 256; ++i)
        ok = vfs_read(ino, (char *)buf, CHUNK, i * CHUNK, 0) == CHUNK && verify(buf, i + 5);
    vfs_close_inode(ino);
    ino = vfs_open(__fsa, "/mnt/disk/dir0/moved/file4", NULL, 0, O_RDONLY);
    ok = ok && ino != NULL && vfs_read(ino, (char *)buf, CHUNK, 3 * CHUNK, 0) == CHUNK && verify(buf, 1083);
    vfs_close_inode(ino);
    check(ok, "Read the files again");
    check(vfs_umount(__fsa, "/mnt/disk", NULL, 0) == 0, "Unmount");
    kfree(buf);
}

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

static bool has_part(const char *name, size_t lba, xoff_t sectors)
{
    inode_t *ino = vfs_open(__fsa, name, NULL, 0, O_RDONLY);
    bool ok = ino != NULL && ino->type == FL_BLK && ino->lba == lba && ino->length == sectors * 512;
    vfs_close_inode(ino);
    return ok;
}

static bool format(const char *name, const char *fs)
{
    inode_t *dev = vfs_open(__fsa, name, NULL, 0, O_RDWR);
    int ret = dev != NULL ? vfs_format(fs, dev, "") : -1;
    vfs_close_inode(dev);
    return ret == 0;
}

static int rescan(const char *name)
{
    inode_t *dev = vfs_open(__fsa, name, NULL, 0, O_RDWR);
    void *args[2] = { NULL, NULL };
    int ret = dev != NULL ? vfs_ioctl(dev, BLKRRPART, args) : -1;
    int err = errno;
    vfs_close_inode(dev);
    return ret == 0 ? 0 : err;
}

/* The table of `sdd` was there when the driver started: a partition which isn't on
 * the boundary of a page, and a logical one */
static void test_mbr()
{
    check(has_part("/sdd1", 63, 60001) && has_part("/sdd5", 61063, 60000), "Partitions of a MBR");
    check(format("/sdd1", "ext2") && format("/sdd5", "vfat"), "Format two partitions");

    int ret = vfs_mount(__fsa, "sdd1", "ext2", "/mnt/disk", NULL, "");
    check(ret == 0, "Mount the partition of ext2");
    if (ret != 0)
        return;
    test_workers();
    check(rescan("/sdd") == EBUSY && !format("/sdd", "vfat"), "The disk is busy");
    check(vfs_umount(__fsa, "/mnt/disk", NULL, 0) == 0, "Unmount");

    ret = vfs_mount(__fsa, "sdd5", "vfat", "/mnt/disk", NULL, "");
    check(ret == 0, "Mount the partition of FAT");
    if (ret != 0)
        return;
    test_workers();
    check(vfs_umount(__fsa, "/mnt/disk", NULL, 0) == 0, "Unmount");
    check(rescan("/sdd") == 0 && has_part("/sdd5", 61063, 60000), "Read the table again");
}

/* A GPT on the disk of 160 Gb, its second partition is after 128 Gb */
static void test_gpt()
{
    static const uint64_t parts[] = { 2048, 264241152, 264241153, 335544286 };
    char *buf = kalloc(CHUNK); // Sectors 0 to 7, the entries are on the sector 2
    uint64_t *head = (uint64_t *)&buf[512];
    buf[450] = 0xEE;
    buf[454] = 1;
    buf[458] = 1;
    *(uint16_t *)&buf[510] = 0xAA55;
    for (int i = 0; i < 2; ++i) {
        buf[1024 + i * 128] = 1;
        ((uint64_t *)&buf[1024 + i * 128])[4] = parts[i * 2];
        ((uint64_t *)&buf[1024 + i * 128])[5] = parts[i * 2 + 1];
    }
    memcpy(head, "EFI PART", 8);
    head[1] = 0x5C00010000ULL;
    head[3] = 1;
    head[4] = 335544319;
    head[5] = 34;
    head[6] = 335544286;
    head[9] = 2;
    head[10] = 0x8000000004ULL; // 4 entries of 128 bytes
    *(uint32_t *)&head[11] = crc32_r(0xFFFFFFFF, &buf[1024], 512);
    *(uint32_t *)&head[2] = crc32_r(0xFFFFFFFF, head, 92);

    inode_t *ino = vfs_open(__fsa, "/sdb", NULL, 0, O_RDWR);
    bool ok = ino != NULL && vfs_write(ino, buf, CHUNK, 0, 0) == CHUNK;
    ok = ok && vfs_ioctl(ino, BLKRRPART, (void **)buf) == 0;
    check(ok && has_part("/sdb1", 2048, 264239105) && has_part("/sdb2", 264241153, 71303134), "Partitions of a GPT");

    inode_t *part = vfs_open(__fsa, "/sdb2", NULL, 0, O_RDWR);
    fill((uint32_t *)buf, 21);
    ok = part != NULL && vfs_write(part, buf, CHUNK, 10 * CHUNK, 0) == CHUNK;
    memset(buf, 0, CHUNK);
    ok = ok && ino->ops->read(ino, buf, CHUNK, 264241153LL * 512 + 10 * CHUNK, 0) == 0;
    check(ok && verify((uint32_t *)buf, 21), "Write on a partition after 128 Gb");
    ok = ok && part->ops->read(part, buf, 512, part->length - 512, 0) == 0;
    ok = ok && part->ops->read(part, buf, 512, part->length, 0) != 0;
    ok = ok && part->ops->write(part, buf, CHUNK, part->length - 512, 0) != 0;
    check(ok, "Nothing after the end of the partition");
    vfs_close_inode(part);
    vfs_close_inode(ino);
    kfree(buf);
}

/* Remove a disk while one of its partitions is open, it's the last test */
static void test_remove()
{
    char *buf = kalloc(CHUNK);
    inode_t *part = vfs_open(__fsa, "/sdd1", NULL, 0, O_RDWR);
    bool ok = part != NULL && vfs_read(part, buf, CHUNK, 0, 0) == CHUNK;
    ok = ok && vfs_rmdev("sdd") == 0 && vfs_rmdev("sdd") != 0;
    check(ok && !has_part("/sdd1", 63, 60001) && !has_part("/sdd5", 61063, 60000), "Remove a disk which is used");

    ok = part != NULL && vfs_read(part, buf, CHUNK, 0, 0) == -1 && errno == ENODEV;
    ok = ok && vfs_write(part, buf, CHUNK, 64 * CHUNK, 0) == -1 && errno == ENODEV;
    ok = ok && vfs_format("ext2", part, "") == -1 && errno == ENODEV;
    check(ok, "Its partition only gives errors");
    vfs_close_inode(part);
    kfree(buf);
    check(vfs_mount(__fsa, "sdd1", "ext2", "/mnt/disk", NULL, "") != 0, "Nothing to mount");
}

void disk_setup()
{
    __fsa = task_fsa();
    test_raw();
    test_ext2();
    test_fat();
    test_mbr();
    test_gpt();
    test_remove();
    kprintf(-1, "[DONE] %s\n", __failed == 0 ? "success" : "failure");
}

void disk_teardown()
{
}

EXPORT_MODULE(disk, disk_setup, disk_teardown);
