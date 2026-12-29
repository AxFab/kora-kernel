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
#include <kernel/memory.h>
#include <string.h>
#include <kernel/errno.h>
#include <stdbool.h>
#include <stdint.h>
#include "allocator.h"

// void *kmap(size_t, inode_t *, int, int);
// void kunmap(void *, size_t);
#define mmap(s) kmap(s, NULL, 0, VMA_HEAP | VM_RW);
#define unmap(a,s) kunmap(a, s);



static atomic_int __room_arena = 0;
static int __arena_option = HEAP_CHECK;
static size_t __arena_size = (2 * _Mib_);
static size_t __arena_chunk_size_limit = (16 * _Kib_);
static llhead_t __arenas;
static heap_arena_t __firstArena;
/* Protects the arenas and their count. It's never held while mapping memory, but
 * a page of an arena might be resolved: so the lock of a memory space must not be
 * held while using the heap. */
static splock_t __heap_lock = INIT_SPLOCK;

static void add_arena(heap_arena_t *arena)
{
    splock_lock(&__heap_lock);
    ll_append(&__arenas, &arena->node_);
    splock_unlock(&__heap_lock);
}

static heap_arena_t *new_arena(size_t length)
{
    /* Counted first, as those allocations come from the other arenas */
    atomic_inc(&__room_arena);
    heap_arena_t *arena = (heap_arena_t *)_PRT(malloc)(sizeof(heap_arena_t));
    if (arena == NULL) {
        atomic_dec(&__room_arena);
        return NULL;
    }
    void *map = mmap(length);
    if (map == NULL || map == (void *) - 1) {
        atomic_dec(&__room_arena);
        _PRT(free)(arena);
        return NULL;
    }
    setup_arena(arena, (size_t)map, length, __arena_chunk_size_limit,
                __arena_option);
    add_arena(arena);
    return arena;
}

/* An arena with enough room to hold what is required to create another one */
static bool has_room(heap_arena_t *arena)
{
    return arena->length_ - arena->used_ >= 4096;
}

static heap_arena_t *find_arena(size_t ptr)
{
    heap_arena_t *arena;
    splock_lock(&__heap_lock);
    // printf(" FREE - Look for 0x%zx\n", ptr);
    for ll_each(&__arenas, arena, heap_arena_t, node_) {
        // printf("   |-> Arean 0x%zx - 0x%zx\n", arena->address_, arena->address_ + arena->length_);
        if (arena->address_ > ptr || arena->address_ + arena->length_ <= ptr)
            continue;
        break;
    }
    splock_unlock(&__heap_lock);
    return arena;
}

/* The arena leaves the list first, its addresses might be reused at once */
static void kill_arena(heap_arena_t *arena)
{
    splock_lock(&__heap_lock);
    ll_remove(&__arenas, &arena->node_);
    splock_unlock(&__heap_lock);
    unmap((void *)arena->address_, arena->length_);
    _PRT(free)(arena);
}

/* Dynamicaly allocate a page align memory block */
void *_PRT(valloc)(size_t size)
{
    size_t length = ALIGN_UP(size, PAGE_SIZE);
    if (length < size) {
        errno = ENOMEM;
        return NULL;
    }
    heap_arena_t *arena = (heap_arena_t *)_PRT(malloc)(sizeof(heap_arena_t));
    if (arena == NULL)
        return NULL;
    void *map = mmap(length);
    if (map == NULL || map == (void *) - 1) {
        _PRT(free)(arena);
        errno = ENOMEM;
        return NULL;
    }
    memset(arena, 0, sizeof(heap_arena_t));
    arena->address_ = (size_t)map;
    arena->length_ = length;
    arena->flags_ = HEAP_MAPPED;
    add_arena(arena);
    return map;
}

/* Dynamicaly allocate a page align memory block */
void *_PRT(pvalloc)(size_t size)
{
    return _PRT(valloc)(ALIGN_UP(size, PAGE_SIZE));
}

/* Dynamicaly allocate a block of memory on the address space */
void *_PRT(malloc)(size_t size)
{
    void *ptr = NULL;
    heap_arena_t *arena = NULL;

    if (size > __arena_chunk_size_limit - HEAP_HEADER)
        return _PRT(valloc)(size);

    splock_lock(&__heap_lock);
    for ll_each(&__arenas, arena, heap_arena_t, node_) {
        if (arena->flags_ & HEAP_MAPPED || arena->length_ - arena->used_ < size)
            continue;

        bool room = has_room(arena);
        ptr = malloc_r(arena, size);
        if (ptr != NULL) {
            if (room && !has_room(arena))
                atomic_dec(&__room_arena);
            break;
        }
    }
    splock_unlock(&__heap_lock);

    if (ptr == NULL) {
        arena = new_arena(__arena_size);
        if (arena == NULL)
            return NULL;
        ptr = malloc_r(arena, size);
    }

    /* Always keep an arena with some room, to be able to create the next one. If
     * it fails, the following allocation will try again. */
    if (__room_arena <= 0)
        new_arena(__arena_size);

    return ptr;
}

/* Dynamicaly allocate a page align memory block */
void *_PRT(calloc)(size_t nmemb, size_t size)
{
    void *ptr;
    if (nmemb != 0 && size > SIZE_MAX / nmemb) {
        errno = ENOMEM;
        return NULL;
    }

    /* The mapped pages are already filled with zeros */
    size *= nmemb;
    if (size > __arena_chunk_size_limit - HEAP_HEADER)
        return _PRT(valloc)(size);

    ptr = _PRT(malloc)(size);
    if (ptr == NULL)
        return NULL;
    memset(ptr, 0, size);
    return ptr;
}

/* Re-allocate a block memory */
void *_PRT(realloc)(void *ptr, size_t size)
{
    size_t lg;
    void *buf;
    heap_arena_t *arena;
    if (ptr == NULL)
        return _PRT(malloc)(size);

    if (size == 0) {
        _PRT(free)(ptr);
        return NULL;
    }

    /* Get the usable size, a mapped block has no chunk header */
    arena = find_arena((size_t)ptr);
    assert(arena != NULL);
    if (arena->flags_ & HEAP_MAPPED)
        lg = arena->length_;
    else
        lg = ((unsigned int *)ptr)[-2] - HEAP_HEADER;

    if (lg >= size)
        return ptr;
    /* TODO try to grab next item! */
    buf = _PRT(malloc)(size);
    if (buf == NULL)
        return NULL;
    memcpy(buf, ptr, lg);
    _PRT(free)(ptr);
    return buf;
}

/* Release a block of memory previously allocated dynamicaly */
void _PRT(free)(void *ptr)
{
    if (ptr == NULL)
        return;

    heap_arena_t *arena = find_arena((size_t)ptr); /* TODO bbtree GET */
    assert(arena != NULL);
    if (arena->flags_ & HEAP_MAPPED) {
        assert((size_t)ptr == arena->address_);
        kill_arena(arena);
        // } else if ((size_t)ptr >= arena->address_ && (size_t)ptr < arena->address_ + arena->length_) {
    } else {
        splock_lock(&__heap_lock);
        bool room = has_room(arena);
        free_r(arena, ptr);
        if (!room && has_room(arena))
            atomic_inc(&__room_arena);
        splock_unlock(&__heap_lock);
        // __FAIL(-1, ""); /* TODO */
    }
}

/*  */
void setup_allocator(void *base, size_t len)
{
    __room_arena = 0;
    memset(&__arenas, 0, sizeof(__arenas));
    memset(&__firstArena, 0, sizeof(__firstArena));
    setup_arena(&__firstArena, (size_t)base, len, __arena_chunk_size_limit,
                __arena_option);
    ll_append(&__arenas, &__firstArena.node_);
    __room_arena = 1;
}

/* Bytes currently allocated, on all arenas */
size_t heap_used()
{
    size_t used = 0;
    heap_arena_t *arena;
    splock_lock(&__heap_lock);
    for ll_each(&__arenas, arena, heap_arena_t, node_)
        used += arena->flags_ & HEAP_MAPPED ? arena->length_ : arena->used_;
    splock_unlock(&__heap_lock);
    return used;
}

void sweep_allocator()
{
    heap_arena_t *arena = ll_first(&__arenas, heap_arena_t, node_);
    while (arena) {
        heap_arena_t *next = ll_next(&arena->node_, heap_arena_t, node_);
        if (arena->used_ == 0 && arena != &__firstArena && !(arena->flags_ & HEAP_MAPPED)) {
            atomic_dec(&__room_arena);
            kill_arena(arena);
        }
        arena = next;
    }
}
