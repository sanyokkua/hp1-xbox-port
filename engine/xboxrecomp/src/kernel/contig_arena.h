// SPDX-License-Identifier: MIT
/*
 * contig_arena.h - the block allocator behind MmAllocateContiguousMemory.
 *
 * Pure bookkeeping over a range of guest addresses: no locks, no memory
 * access, no logging. xbox_memory_layout.c owns the instance and its lock.
 *
 * Blocks are page-sized multiples. The table is address-ordered and covers
 * [floor, next) exactly. Allocation is first fit among freed blocks, else at
 * `next`; a freed block merges with free neighbours, and a free block at the
 * top moves `next` back down. `high` is the most `next` has ever been.
 */
#ifndef CONTIG_ARENA_H
#define CONTIG_ARENA_H

#include <stdint.h>

typedef struct { uint32_t start, size, free; } ContigBlock;

typedef struct {
    ContigBlock *b;
    int          n, cap;
    uint32_t     floor, next, high, limit;
} ContigArena;

typedef struct {
    uint64_t live, free_below, largest_free;
    int      blocks;
} ContigStats;

void     contig_arena_init(ContigArena *a, ContigBlock *store, int cap,
                           uint32_t floor, uint32_t limit);
/* 0 when nothing fits (or the table is full). */
uint32_t contig_arena_alloc(ContigArena *a, uint32_t size, uint32_t alignment);
/* The size given back, or 0 when va is not the start of a live block. */
uint32_t contig_arena_free(ContigArena *a, uint32_t va);
/* Size of the live block holding va, or 0. */
uint32_t contig_arena_block_size(const ContigArena *a, uint32_t va);
void     contig_arena_stats(const ContigArena *a, ContigStats *s);

#endif
