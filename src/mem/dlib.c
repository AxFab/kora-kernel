#include <stddef.h>
#include <kernel/stdc.h>
#include <kora/llist.h>
#include <kora/hmap.h>
#include <kora/splock.h>
#include <kernel/memory.h>
#include <kernel/dlib.h>
#include <kernel/errno.h>

// -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=

static inode_t *dlib_lookfor_at(fs_anchor_t *fsanchor, user_t *user, const char *name, const char *xpath)
{
    char *rl;
    char *path = kstrdup(xpath);
    char *buf = kalloc(4096);

    for (char *dir = strtok_r(path, ":;", &rl); dir; dir = strtok_r(NULL, ":;", &rl)) {
        snprintf(buf, 4096, "%s/%s", dir, name);
        inode_t *ino = vfs_search_ino(fsanchor, buf, user, true);
        if (ino != NULL) {
            kfree(buf);
            kfree(path);
            return ino;
        }
    }
    kfree(buf);
    kfree(path);
    return NULL;
}

static inode_t *dlib_lookfor(fs_anchor_t *fsanchor, user_t *user, const char *name, const char *lpath, const char *rpath, const char *sys, bool req_uid)
{
    inode_t *ino = vfs_search_ino(fsanchor, name, user, true);
    if (ino != NULL || strchr(name, '/'))
        return ino;

    if (rpath != NULL) {
        ino = dlib_lookfor_at(fsanchor, user, name, rpath);
        if (ino != NULL)
            return ino;
    }

    if (!req_uid && lpath != NULL) {
        ino = dlib_lookfor_at(fsanchor, user, name, lpath);
        if (ino != NULL)
            return ino;
    }

    return  dlib_lookfor_at(fsanchor, user, name, sys);
}

/* The libraries are also searched on the directories of `lpath`, if any. On
 * failure, the memory space can only be closed. */
int dlib_open(vmsp_t *vmsp, fs_anchor_t *fsanchor, user_t *user, const char *name, const char *lpath)
{
    if (vmsp == NULL)
        return -1;
    if (vmsp->proc == NULL)
        vmsp->proc = dlib_proc();
    dlproc_t *proc = vmsp->proc;

    // Open executable
    const char *path = NULL; // proc_getenv(proc, "PATH");
    inode_t *ino = dlib_lookfor(fsanchor, user, name, path, NULL, "/usr/bin:/bin", false);
    if (ino == NULL) {
        errno = ENOENT;
        return -1;
    }
    proc->exec = dlib_create(name, ino);
    vfs_close_inode(ino);
    if (dlib_parse(proc, proc->exec) != 0) {
        dlib_clean(proc, proc->exec);
        proc->exec = NULL;
        errno = ENOEXEC;
        return -1;
    }

    // Open shared libraries. They are searched in the order they are found, and all
    // of them are released by dlib_destroy().
    dlib_t *lib;
    ll_append(&proc->libs, &proc->exec->node);
    for ll_each(&proc->libs, lib, dlib_t, node) {
        dlname_t *dep;
        for ll_each(&lib->depends, dep, dlname_t, node) {
            if (hmp_get(&proc->libs_map, dep->name, strlen(dep->name)) != NULL)
                continue;
            ino = dlib_lookfor(fsanchor, user, dep->name, lpath, proc->exec->rpath, "/usr/lib:/lib", false);
            if (ino == NULL) {
                errno = ENOENT;
                return -1;
            }
            dlib_t *sl = dlib_create(dep->name, ino);
            vfs_close_inode(ino);
            if (dlib_parse(proc, sl) != 0) {
                dlib_clean(proc, sl);
                errno = ENOEXEC;
                return -1;
            }
            ll_append(&proc->libs, &sl->node);
        }
    }

    // Give an address to everyone, then look for the symbols they need
    for ll_each(&proc->libs, lib, dlib_t, node) {
        if (dlib_rebase(vmsp, &proc->symbols_map, lib) != 0) {
            errno = ENOMEM; // Missing memory space
            return -1;
        }
    }
    for ll_each(&proc->libs, lib, dlib_t, node) {
        if (dlib_resolve(&proc->symbols_map, lib) != 0) {
            errno = ENOEXEC; // Missing symbols
            return -1;
        }
    }
    return 0;
}

// -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=

dlproc_t *dlib_proc()
{
    dlproc_t *proc = kalloc(sizeof(dlproc_t));
    hmp_init(&proc->libs_map, 8);
    hmp_init(&proc->symbols_map, 8);
    splock_init(&proc->lock);
    return proc;
}

int dlib_destroy(dlproc_t *proc)
{
    assert(can_sleep());
    while (proc->libs.count_ > 0) {
        dlib_t *lib = ll_dequeue(&proc->libs, dlib_t, node);
        dlib_clean(proc, lib);
    }

    int ret = 0; // proc->symbols_map.count == 0 ? 0 : -1;
    hmp_destroy(&proc->libs_map);
    hmp_destroy(&proc->symbols_map);
    // TODO -- proc->exec = NULL;
    kfree(proc);
    return ret;
}

dlib_t *dlib_create(const char *name, inode_t *ino)
{
    assert(can_sleep());
    dlib_t *lib = kalloc(sizeof(dlib_t));
    mtx_init(&lib->mtx, mtx_plain);
    splock_init(&lib->lock);
    lib->name = kstrdup(name);
    if (ino != NULL)
        lib->ino = vfs_open_inode(ino);
    return lib;
}

extern void page_release_kmap_stub(page_t page);

/* Size of the table which has the pages already loaded */
static size_t dlib_table_size(dlib_t *lib)
{
    return ALIGN_UP(lib->length, PAGE_SIZE) / PAGE_SIZE * sizeof(size_t);
}

static void dlib_drop_page(size_t page)
{
#ifdef KORA_KRN
    page_release(page);
#else
    page_release_kmap_stub(page);
#endif
}

/* Release the pages once nobody uses the library */
static void dlib_free_pages(dlib_t *lib)
{
    if (lib->pages == NULL)
        return;
    size_t count = dlib_table_size(lib) / sizeof(size_t);
    for (size_t i = 0; i < count; ++i) {
        if (lib->pages[i] != 0)
            dlib_drop_page(lib->pages[i]);
        lib->pages[i] = 0;
    }
}

void dlib_clean(dlproc_t *proc, dlib_t *lib)
{
    assert(can_sleep());
    if (hmp_get(&proc->libs_map, lib->name, strlen(lib->name)) == lib)
        hmp_remove(&proc->libs_map, lib->name, strlen(lib->name));

    while (lib->relocations.count_ > 0) {
        dlreloc_t *rel = ll_dequeue(&lib->relocations, dlreloc_t, node);
        kfree(rel);
    }

    while (lib->intern_symbols.count_ > 0) {
        dlsym_t *symb = ll_dequeue(&lib->intern_symbols, dlsym_t, node);
        // Another library might have the same name
        if (hmp_get(&proc->symbols_map, symb->name, strlen(symb->name)) == symb)
            hmp_remove(&proc->symbols_map, symb->name, strlen(symb->name));
        kfree(symb->name);
        kfree(symb);
    }

    while (lib->extern_symbols.count_ > 0) {
        dlsym_t *symb = ll_dequeue(&lib->extern_symbols, dlsym_t, node);
        kfree(symb->name);
        kfree(symb);
    }

    while (lib->sections.count_ > 0) {
        dlsection_t *sec = ll_dequeue(&lib->sections, dlsection_t, node);
        kfree(sec);
    }

    while (lib->depends.count_ > 0) {
        dlname_t *dep = ll_dequeue(&lib->depends, dlname_t, node);
        kfree(dep->name);
        kfree(dep);
    }

    if (lib->ino != NULL)
        vfs_close_inode(lib->ino);


    dlib_free_pages(lib);
    if (lib->pages != NULL && dlib_table_size(lib) > PAGE_SIZE)
        kunmap(lib->pages, ALIGN_UP(dlib_table_size(lib), PAGE_SIZE));
    else if (lib->pages != NULL)
        kfree(lib->pages);

    kfree(lib->name);
    kfree(lib);
}

int dlib_parse(dlproc_t *proc, dlib_t *lib)
{
    if (lib->ino->type != FL_REG || elf_parse(lib) != 0)
        return -1;
    size_t size = dlib_table_size(lib);
    lib->pages = size > PAGE_SIZE ? kmap(ALIGN_UP(size, PAGE_SIZE), NULL, 0, VM_RW) : kalloc(size);
    if (lib->pages == NULL)
        return -1;
    memset(lib->pages, 0, size);
    hmp_put(&proc->libs_map, lib->name, strlen(lib->name), lib);
    return 0;
}

// -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=

#if !defined NDEBUG && defined KORA_KRN
static size_t dlib_override_map(const char *name, size_t base)
{
#define _UA(x)  (0x2000000 + (x) * 0x80000)
#define _KA(x)  (0xF0000000 + (x) * 0x80000)
    if (strcmp(name, "vfat.ko") == 0) return _KA(0);
    if (strcmp(name, "isofs.ko") == 0) return _KA(1);
    if (strcmp(name, "ext2.ko") == 0) return _KA(2);
    if (strcmp(name, "ata.ko") == 0) return _KA(3);
    if (strcmp(name, "e1000.ko") == 0) return _KA(4);
    if (strcmp(name, "ps2.ko") == 0) return _KA(5);
    if (strcmp(name, "vga.ko") == 0) return _KA(6);
    if (strcmp(name, "vbox.ko") == 0) return _KA(7);
    if (strcmp(name, "ip4.ko") == 0) return _KA(8);

    if (strcmp(name, "libc.so") == 0) return _UA(0);
    if (strcmp(name, "libopenlibm.so.3") == 0) return _UA(1);
    if (strcmp(name, "libz.so.1") == 0) return _UA(2);
    if (strcmp(name, "libz.so") == 0) return _UA(2);
    if (strcmp(name, "libpng.so") == 0) return _UA(3);
    if (strcmp(name, "libgfx.so") == 0) return _UA(4);
    if (strcmp(name, "libfreetype2.so") == 0) return _UA(5);
    return base;
}
#endif

int dlib_rebase(vmsp_t *vmsp, hmap_t *symbols_map, dlib_t *lib)
{
    size_t base = 0;
    size_t space = vmsp->upper_bound - vmsp->lower_bound;
    if (lib->length == 0 || lib->length >= space)
        return -1;

#if !defined NDEBUG && defined KORA_KRN
    if (!lib->fixed)
        lib->base = dlib_override_map(lib->name, lib->base);
#endif
    if (lib->base)
        base = vmsp_map(vmsp, lib->base, lib->length, (void *)lib, 0, VMA_DLIB | VMA_FIXED | VM_RWX);
    if (base == 0 && lib->fixed)
        return -1;
    // Use an address nobody can guess, or the first one if there is few space
    size_t max = (space - lib->length) / PAGE_SIZE;
    for (int tries = 0; base == 0 && tries < 32; ++tries) {
        size_t addr = vmsp->lower_bound + (rand32() % max) * PAGE_SIZE;
        base = vmsp_map(vmsp, addr, lib->length, (void *)lib, 0, VMA_DLIB | VMA_FIXED | VM_RWX);
    }
    if (base == 0)
        base = vmsp_map(vmsp, 0, lib->length, (void *)lib, 0, VMA_DLIB | VM_RWX);
    if (base == 0)
        return -1;

    kprintf(-1, "\033[94mRebase lib %s at %p (.text: %p)\033[0m\n", lib->name, base, (char *)base + lib->text_off);
    lib->base = base;

    // Splt map protection
    dlsection_t *sc;
    for ll_each(&lib->sections, sc, dlsection_t, node) {
        if (sc->length == 0)
            continue;
        vmsp_protect(vmsp, lib->base + sc->offset, sc->length, sc->rights);
    }

    // List symbols
    dlsym_t *symbol;
    for ll_each(&lib->intern_symbols, symbol, dlsym_t, node) {
        size_t len = strlen(symbol->name);
        if ((symbol->flags & DLSYM_ABSOLUTE) == 0)
            symbol->address += base;
        if (symbol->type == 2 || len == 0)
            continue; // Not for the others
        dlsym_t *symb = hmp_get(symbols_map, symbol->name, len);
        if (symb == NULL)
            hmp_put(symbols_map, symbol->name, len, symbol);
    }

    if (lib->entry != 0)
        lib->entry += base;
    if (lib->init != 0)
        lib->init += base;
    if (lib->fini != 0)
        lib->fini += base;
    return 0;
}

int dlib_resolve(hmap_t *symbols_map, dlib_t *lib)
{
    dlsym_t *symb;
    dlsym_t *symbol;
    int missing = 0;
    for ll_each(&lib->extern_symbols, symbol, dlsym_t, node)
    {
        symb = hmp_get(symbols_map, symbol->name, strlen(symbol->name));
        if (symb == NULL) {
            if (symbol->flags & DLSYM_OPTIONAL)
                continue;
            missing++;
            kprintf(-1, "\033[31mMissing symbol\033[0m '%s' needed for %s\n", symbol->name, lib->name);
            continue;
        }
        symbol->address = symb->address;
        symbol->size = symb->size;
    }
    return missing == 0 ? 0 : -1;
}


static dlsection_t *dlib_section_at(dlib_t *lib, size_t off);

/* Read a part of the library, before the relocations */
static int dlib_read(dlib_t *lib, char *buf, size_t len, size_t off)
{
    memset(buf, 0, len);
    dlsection_t *sec;
    for ll_each(&lib->sections, sec, dlsection_t, node) {
        size_t start = MAX(off, sec->moff);
        size_t end = MIN(off + len, sec->moff + sec->fsize);
        if (start >= end)
            continue;
        int ret = vfs_read(lib->ino, &buf[start - off], end - start, (xoff_t)sec->foff + (start - sec->moff), 0);
        if (ret != (int)(end - start))
            return -1;
    }
    return 0;
}

/* Write the addresses on a page, now that we know where are the libraries */
static int dlib_relloc_page(dlib_t *lib, char *ptr, size_t off)
{
    // Assert lib is locked
    const size_t width = sizeof(uint32_t);
    dlreloc_t *reloc;
    for ll_each(&lib->relocations, reloc, dlreloc_t, node) {
        if (reloc->offset + width <= off || reloc->offset >= off + PAGE_SIZE)
            continue;

        uint32_t value;
        bool cut = reloc->offset < off || reloc->offset + width > off + PAGE_SIZE;
        if (cut && dlib_read(lib, (char *)&value, width, reloc->offset) != 0)
            return -1;
        else if (!cut)
            memcpy(&value, &ptr[reloc->offset - off], width);

        size_t address = reloc->symbol != NULL ? reloc->symbol->address : 0;
        switch (reloc->type) {
        case R_386_32: // S + A
            value += address;
            break;
        case R_386_PC32: // S + A - P
            value += address - (lib->base + reloc->offset);
            break;
        case R_386_GLOB_DAT:
        case R_386_JUMP_SLOT: // S
            value = address;
            break;
        case R_386_RELATIVE: // B + A
            value += lib->base;
            break;
        }

        if (!cut)
            memcpy(&ptr[reloc->offset - off], &value, width);
        for (size_t i = 0; i < width && cut; ++i) {
            size_t place = reloc->offset + i;
            if (place >= off && place < off + PAGE_SIZE)
                ptr[place - off] = ((char *)&value)[i];
        }
    }
    return 0;
}

// -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=

void dlib_add_symbol(dlproc_t *proc, dlib_t *lib, const char *name, size_t value)
{
    dlsym_t *symbol = kalloc(sizeof(dlsym_t));
    symbol->name = kstrdup(name);
    symbol->address = value;
    splock_lock(&proc->lock);
    if (lib != NULL)
        ll_append(&lib->intern_symbols, &symbol->node);
    hmp_put(&proc->symbols_map, name, strlen(name), symbol);
    splock_unlock(&proc->lock);
}


const char *dlib_rev_ksymbol(dlproc_t *proc, size_t ip, char *buf, int lg)
{
    dlib_t *lib;
    dlsym_t *sym;
    dlsym_t *best = NULL;
    for ll_each(&proc->libs, lib, dlib_t, node) {
        if (ip < lib->base || ip >= lib->base + lib->length)
            continue;
        for ll_each(&lib->intern_symbols, sym, dlsym_t, node) {
            if (ip < sym->address)
                continue;
            if (sym->size != 0 && ip < sym->address + sym->size) {
                best = sym;
                break;
            }
            if (best == NULL || best->address < sym->address)
                best = sym;
        }
        if (best != NULL) {
            if (best->address == ip)
                snprintf(buf, lg, "%s", best->name);
            else if (best->size != 0 && ip < best->address + best->size)
                snprintf(buf, lg, "%s (+%ld)", best->name, (long)(ip - best->address));
            else
                snprintf(buf, lg, "> %s (+%ld)", best->name, (long)(ip - best->address));
            return buf;
        }
    }
    snprintf(buf, lg, "%p", (void*)ip);
    return buf;
}


void *dlib_sym(dlproc_t *proc, const char *symbol)
{
    if (proc == NULL)
        return NULL;
    splock_lock(&proc->lock);
    dlsym_t *symb = hmp_get(&proc->symbols_map, symbol, strlen(symbol));
    size_t addr = symb ? symb->address : 0;
    splock_unlock(&proc->lock);
    return (void *)addr;
}

static dlsection_t *dlib_section_at(dlib_t *lib, size_t off)
{
    dlsection_t *sec;
    for ll_each(&lib->sections, sec, dlsection_t, node)
    {
        if (sec->offset <= off && sec->offset + sec->length > off)
            return sec;
    }
    return NULL;
}

/* Get a page already loaded, this can't sleep */
static size_t dlib_loaded_page(dlib_t *lib, int idx)
{
    splock_lock(&lib->lock);
    size_t pg = lib->pages[idx];
    if (pg != 0)
        lib->page_rcu++;
    splock_unlock(&lib->lock);
    return pg;
}

/* The caller might hold the lock of its memory space, without `blocking` we
 * can't wait for another task which is loading a page. */
size_t dlib_fetch_page(dlib_t *lib, size_t off, bool blocking)
{
    int idx = off / PAGE_SIZE;
    size_t pg = dlib_loaded_page(lib, idx);
    if (pg != 0 || !blocking)
        return pg;

    mtx_lock(&lib->mtx);
    pg = dlib_loaded_page(lib, idx); // Another task might have done it
    if (pg != 0) {
        mtx_unlock(&lib->mtx);
        return pg;
    }

    // Nothing there between two sections, that's an access error
    char *ptr = NULL;
    if (dlib_section_at(lib, off) != NULL && page_require(1) == 0)
        ptr = kmap(PAGE_SIZE, NULL, 0, VM_RW | VMA_PHYS);
    if (ptr != NULL) {
        size_t start = idx * PAGE_SIZE;
        pg = mmu_read((size_t)ptr);
        bool ready = dlib_read(lib, ptr, PAGE_SIZE, start) == 0 && dlib_relloc_page(lib, ptr, start) == 0;
        kunmap(ptr, PAGE_SIZE);
        if (ready) {
            splock_lock(&lib->lock);
            lib->pages[idx] = pg;
            lib->page_rcu++;
            splock_unlock(&lib->lock);
        } else {
            kprintf(-1, "Unable to read the library %s\n", lib->name);
            dlib_drop_page(pg);
            pg = 0;
        }
    }
    mtx_unlock(&lib->mtx);
    return pg;
}

void dlib_release_page(dlib_t *lib, size_t off, size_t pg)
{
    (void)off;
    (void)pg;
    splock_lock(&lib->lock);
    if (--lib->page_rcu == 0)
        dlib_free_pages(lib);
    splock_unlock(&lib->lock);
}

char *dlib_name(dlib_t *lib, char *buf, int len)
{
    snprintf(buf, len, "%s", lib->name);
    return buf;
}
