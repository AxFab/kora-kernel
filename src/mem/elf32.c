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
#include "elf32.h"

#define ELF_LENGTH_MAX (512 * _Mib_) /* Memory used by one library */
#define ELF_NAME_MAX 1024

/* A file comes from anywhere: nothing it contains can be trusted. Each access goes
 * through elf_read(), which refuses what is out of the file. */
typedef struct elf_file elf_file_t;
struct elf_file {
    dlib_t *lib;
    char *page; // Copy of the last page
    xoff_t offset; // Where it comes from, or -1
    int length;
    char *name;
    dlsym_t **symbols; // By index
    unsigned sym_count;
};

uint8_t elf_sign[16] = { 0x7F, 'E', 'L', 'F', 1, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0 };

/* Copy a part of the file, or fails if it isn't there */
static int elf_read(elf_file_t *file, void *buf, size_t len, xoff_t off)
{
    char *ptr = buf;
    if (off < 0)
        return -1;
    while (len > 0) {
        xoff_t page = off & ~(xoff_t)(PAGE_SIZE - 1);
        if (file->offset != page) {
            file->offset = -1;
            file->length = vfs_read(file->lib->ino, file->page, PAGE_SIZE, page, 0);
            if (file->length < 0)
                return -1;
            file->offset = page;
        }
        int start = (int)(off - page);
        if (start >= file->length)
            return -1;
        int cap = MIN((int)MIN(len, PAGE_SIZE), file->length - start);
        memcpy(ptr, &file->page[start], cap);
        ptr += cap;
        off += cap;
        len -= cap;
    }
    return 0;
}

/* Copy a string of the file, the caller has to release it */
static char *elf_string(elf_file_t *file, xoff_t off)
{
    int len = 0;
    do {
        if (len >= ELF_NAME_MAX || elf_read(file, &file->name[len], 1, off + len) != 0)
            return NULL;
    } while (file->name[len++] != '\0');
    return kstrdup(file->name);
}

/* Find where an address, relative to the base, is on the file. Gives -1 if those
 * bytes are not all there. */
static xoff_t elf_offset(elf_file_t *file, size_t addr, size_t len)
{
    dlsection_t *sec;
    for ll_each(&file->lib->sections, sec, dlsection_t, node) {
        if (addr >= sec->moff && addr - sec->moff <= sec->fsize && len <= sec->fsize - (addr - sec->moff))
            return (xoff_t)sec->foff + (addr - sec->moff);
    }
    return -1;
}

static int elf_check_header(elf_header_t *head)
{
    if (memcmp(head->sign, elf_sign, 7) != 0)
        return -1;
    if (head->type != ELF_TYPE_EXEC && head->type != ELF_TYPE_SHARED)
        return -1;
    if (head->version == 0 || head->machine != ELF_MACH_I386)
        return -1;
    return head->ph_size == sizeof(elf_phead_t) ? 0 : -1;
}

/* Add a part of the file to load on memory */
static int elf_section(dlib_t *lib, elf_phead_t *ph)
{
    if (ph->virt_size == 0)
        return 0;
    size_t shift = ph->virt_addr % PAGE_SIZE;
    if (ph->file_size > ph->virt_size || ph->virt_size > ELF_LENGTH_MAX)
        return -1;
    if (ph->virt_addr > (size_t)-PAGE_SIZE - ph->virt_size || ph->file_addr > (size_t)-PAGE_SIZE - ph->file_size)
        return -1;
    if (ph->file_size > 0 && ph->file_addr % PAGE_SIZE != shift)
        return -1;

    dlsection_t *section = kalloc(sizeof(dlsection_t));
    section->foff = ph->file_addr;
    section->moff = ph->virt_addr;
    section->fsize = ph->file_size;
    section->msize = ph->virt_size;
    section->offset = ph->virt_addr - shift;
    section->length = ALIGN_UP(ph->virt_size + shift, PAGE_SIZE);
    section->rights = ph->flags & 7;

    // Two of them can't be on the same page
    dlsection_t *sec;
    bool overlap = false;
    for ll_each(&lib->sections, sec, dlsection_t, node) {
        if (section->offset < sec->offset + sec->length && sec->offset < section->offset + section->length)
            overlap = true;
    }
    ll_append(&lib->sections, &section->node);
    return overlap ? -1 : 0;
}

/* Find the parts to load, and move the library to the address zero */
static int elf_sections(elf_file_t *file, elf_header_t *head, elf_phead_t *dynamic)
{
    dlib_t *lib = file->lib;
    elf_phead_t ph;
    dynamic->type = 0;
    for (unsigned i = 0; i < head->ph_count; ++i) {
        if (elf_read(file, &ph, sizeof(ph), (xoff_t)head->ph_off + i * sizeof(ph)) != 0)
            return -1;
        if (ph.type == ELF_PH_LOAD && elf_section(lib, &ph) != 0)
            return -1;
        if (ph.type == ELF_PH_DYNAMIC)
            *dynamic = ph;
    }

    dlsection_t *sec;
    size_t low = (size_t)-1, high = 0;
    for ll_each(&lib->sections, sec, dlsection_t, node) {
        low = MIN(low, sec->offset);
        high = MAX(high, sec->offset + sec->length);
    }
    if (high <= low || high - low > ELF_LENGTH_MAX)
        return -1;
    lib->base = low;
    lib->length = high - low;
    lib->entry = head->entry >= low && head->entry < high ? head->entry - low : 0;
    for ll_each(&lib->sections, sec, dlsection_t, node) {
        sec->offset -= low;
        sec->moff -= low;
    }
    return 0;
}

static int elf_dynamic(elf_file_t *file, elf_phead_t *ph, elf_dynamic_t *dynamic)
{
    dlib_t *lib = file->lib;
    uint32_t entry[2];
    unsigned count = ph->file_size / sizeof(entry);
    memset(dynamic, 0, sizeof(*dynamic));
    for (unsigned i = 0; i < count; ++i) {
        if (elf_read(file, entry, sizeof(entry), (xoff_t)ph->file_addr + i * sizeof(entry)) != 0)
            return -1;
        size_t addr = entry[1] - lib->base;
        switch (entry[0]) {
        case ELF_DYN_NULL:
            return 0;
        case ELF_DYN_PLTRELSZ: dynamic->plt_rel_sz = entry[1]; break;
        case ELF_DYN_HASH: dynamic->hash = addr; break;
        case ELF_DYN_STRTAB: dynamic->str_tab = addr; break;
        case ELF_DYN_SYMTAB: dynamic->sym_tab = addr; break;
        case ELF_DYN_RELA: dynamic->rela = true; break;
        case ELF_DYN_STRSZ: dynamic->str_sz = entry[1]; break;
        case ELF_DYN_SYMENT: dynamic->sym_ent = entry[1]; break;
        case ELF_DYN_INIT: dynamic->init = addr; break;
        case ELF_DYN_FINI: dynamic->fini = addr; break;
        case ELF_DYN_REL: dynamic->rel = addr; break;
        case ELF_DYN_RELSZ: dynamic->rel_sz = entry[1]; break;
        case ELF_DYN_RELENT: dynamic->rel_ent = entry[1]; break;
        case ELF_DYN_JMPREL: dynamic->jmp_rel = addr; break;
        }
    }
    return 0;
}

/* List the names of the libraries this one needs */
static int elf_requires(elf_file_t *file, elf_phead_t *ph, elf_dynamic_t *dynamic, xoff_t strings)
{
    uint32_t entry[2];
    unsigned count = ph->file_size / sizeof(entry);
    for (unsigned i = 0; i < count; ++i) {
        if (elf_read(file, entry, sizeof(entry), (xoff_t)ph->file_addr + i * sizeof(entry)) != 0)
            return -1;
        if (entry[0] == ELF_DYN_NULL)
            break;
        if (entry[0] != ELF_DYN_NEEDED)
            continue;
        char *name = entry[1] < dynamic->str_sz ? elf_string(file, strings + entry[1]) : NULL;
        if (name == NULL)
            return -1;
        dlname_t *dep = kalloc(sizeof(dlname_t));
        dep->name = name;
        ll_append(&file->lib->depends, &dep->node);
    }
    return 0;
}

/* How many symbols are there? The hash table knows it, otherwise the sections do.
 * Those are also used to find the start of the code, only to help a debugger. */
static int elf_count_symbols(elf_file_t *file, elf_header_t *head, elf_dynamic_t *dynamic)
{
    elf_shead_t sec, names;
    dlib_t *lib = file->lib;
    if (dynamic->hash != 0) {
        uint32_t hash[2];
        xoff_t off = elf_offset(file, dynamic->hash, sizeof(hash));
        if (off < 0 || elf_read(file, hash, sizeof(hash), off) != 0)
            return -1;
        file->sym_count = hash[1];
    }

    if (head->sh_off == 0 || head->sh_size != sizeof(sec))
        return 0;
    if (elf_read(file, &names, sizeof(names), (xoff_t)head->sh_off + head->sh_str_ndx * sizeof(names)) != 0)
        return 0;
    for (unsigned i = 1; i < head->sh_count; ++i) {
        if (elf_read(file, &sec, sizeof(sec), (xoff_t)head->sh_off + i * sizeof(sec)) != 0)
            return 0;
        if (sec.type == SHT_DYNSYM && dynamic->hash == 0)
            file->sym_count = sec.size / sizeof(elf_sym32_t);
        if (sec.type != SHT_PROGBITS || lib->text_off != 0)
            continue;
        char *name = elf_string(file, (xoff_t)names.offset + sec.name_idx);
        if (name == NULL)
            continue;
        if (strcmp(name, ".text") == 0)
            lib->text_off = sec.addr - lib->base;
        kfree(name);
    }
    return 0;
}

static dlsym_t *elf_symbol(elf_file_t *file, elf_sym32_t *sym, elf_dynamic_t *dynamic, xoff_t strings)
{
    char *name = sym->name < dynamic->str_sz ? elf_string(file, strings + sym->name) : NULL;
    if (name == NULL)
        return NULL;

    dlsym_t *symbol = kalloc(sizeof(dlsym_t));
    symbol->name = name;
    symbol->size = sym->size;
    if (sym->shndx == ELF_SHN_ABS) {
        symbol->address = sym->value;
        symbol->flags |= DLSYM_ABSOLUTE;
    } else if (sym->shndx != ELF_SHN_UNDEF)
        symbol->address = sym->value - file->lib->base;

    int bind = sym->info >> 4; // Local, global, or weak
    symbol->type = bind == 0 ? 2 : bind == 1 ? (sym->shndx == ELF_SHN_UNDEF ? 0 : 1) : 3;
    if (bind != 1 || sym->shndx > 0x7fff)
        symbol->flags |= DLSYM_OPTIONAL;
    ll_append(sym->shndx == ELF_SHN_UNDEF ? &file->lib->extern_symbols : &file->lib->intern_symbols, &symbol->node);
    return symbol;
}

static int elf_relocations(elf_file_t *file, size_t addr, size_t size)
{
    dlib_t *lib = file->lib;
    if (size == 0)
        return 0;
    xoff_t off = elf_offset(file, addr, size);
    if (off < 0)
        return -1;
    for (size_t i = 0; i < size / sizeof(elf_reloc32_t); ++i) {
        elf_reloc32_t rel;
        if (elf_read(file, &rel, sizeof(rel), off + i * sizeof(rel)) != 0)
            return -1;
        size_t place = rel.offset - lib->base;
        if (rel.type == 0)
            continue;
        if (rel.symbol >= MAX(1, file->sym_count) || place > lib->length - sizeof(uint32_t)) {
            kprintf(-1, "Wrong relocation on %s\n", lib->name);
            return -1;
        }
        switch (rel.type) {
        case R_386_32:
        case R_386_PC32:
        case R_386_GLOB_DAT:
        case R_386_JUMP_SLOT:
        case R_386_RELATIVE:
            break;
        default:
            kprintf(-1, "Relocation %d isn't supported, for %s\n", rel.type, lib->name);
            return -1;
        }

        dlreloc_t *reloc = kalloc(sizeof(dlreloc_t));
        reloc->offset = place;
        reloc->type = rel.type;
        reloc->symbol = rel.symbol != 0 ? file->symbols[rel.symbol] : NULL;
        ll_append(&lib->relocations, &reloc->node);
    }
    return 0;
}

static int elf_load_dynamic(elf_file_t *file, elf_header_t *head, elf_phead_t *ph)
{
    elf_dynamic_t dynamic;
    dlib_t *lib = file->lib;
    if (elf_dynamic(file, ph, &dynamic) != 0 || dynamic.rela)
        return -1;
    lib->init = dynamic.init;
    lib->fini = dynamic.fini;
    if (dynamic.str_tab == 0 || dynamic.sym_tab == 0)
        return dynamic.rel_sz == 0 && dynamic.plt_rel_sz == 0 ? 0 : -1;

    xoff_t strings = elf_offset(file, dynamic.str_tab, dynamic.str_sz);
    if (strings < 0 || dynamic.sym_ent != sizeof(elf_sym32_t))
        return -1;
    if (dynamic.rel_sz != 0 && dynamic.rel_ent != sizeof(elf_reloc32_t))
        return -1;
    if (elf_requires(file, ph, &dynamic, strings) != 0 || elf_count_symbols(file, head, &dynamic) != 0)
        return -1;

    if (file->sym_count > 1) {
        if (file->sym_count > ELF_LENGTH_MAX / sizeof(elf_sym32_t))
            return -1;
        xoff_t symbols = elf_offset(file, dynamic.sym_tab, file->sym_count * sizeof(elf_sym32_t));
        if (symbols < 0)
            return -1;
        file->symbols = kmap(ALIGN_UP(file->sym_count * sizeof(dlsym_t *), PAGE_SIZE), NULL, 0, VM_RW);
        if (file->symbols == NULL)
            return -1;
        for (unsigned i = 1; i < file->sym_count; ++i) {
            elf_sym32_t sym;
            if (elf_read(file, &sym, sizeof(sym), symbols + i * sizeof(sym)) != 0)
                return -1;
            file->symbols[i] = elf_symbol(file, &sym, &dynamic, strings);
            if (file->symbols[i] == NULL)
                return -1;
        }
    }
    if (elf_relocations(file, dynamic.rel, dynamic.rel_sz) != 0)
        return -1;
    // Some linkers count those among the first ones
    if (dynamic.jmp_rel >= dynamic.rel && dynamic.jmp_rel < dynamic.rel + dynamic.rel_sz)
        return 0;
    return elf_relocations(file, dynamic.jmp_rel, dynamic.plt_rel_sz);
}

/* Read what a library contains. In case of failure, dlib_clean() has to release
 * what was already found. */
int elf_parse(dlib_t *lib)
{
    assert(can_sleep());
    elf_header_t head;
    elf_phead_t dynamic;
    elf_file_t file;
    memset(&file, 0, sizeof(file));
    file.lib = lib;
    file.offset = -1;
    file.page = kalloc(PAGE_SIZE);
    file.name = kalloc(ELF_NAME_MAX);

    int ret = -1;
    if (elf_read(&file, &head, sizeof(head), 0) == 0 && elf_check_header(&head) == 0)
        ret = elf_sections(&file, &head, &dynamic);
    if (ret == 0 && dynamic.type == ELF_PH_DYNAMIC)
        ret = elf_load_dynamic(&file, &head, &dynamic);
    // Without any relocation, it works only at its own address
    lib->fixed = ret == 0 && head.type == ELF_TYPE_EXEC && lib->relocations.count_ == 0;

    if (file.symbols != NULL)
        kunmap(file.symbols, ALIGN_UP(file.sym_count * sizeof(dlsym_t *), PAGE_SIZE));
    kfree(file.name);
    kfree(file.page);
    assert(can_sleep());
    return ret;
}
