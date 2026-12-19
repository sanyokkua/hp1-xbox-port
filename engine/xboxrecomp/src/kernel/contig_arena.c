// SPDX-License-Identifier: MIT
/*
 * contig_arena.c - see contig_arena.h.
 */
#include "contig_arena.h"
#include <string.h>

#define PAGE 4096u

void contig_arena_init(ContigArena *a, ContigBlock *store, int cap,
                       uint32_t floor, uint32_t limit)
{
    a->b = store;
    a->n = 0;
    a->cap = cap;
    a->floor = a->next = a->high = floor;
    a->limit = limit;
}

/* Index of the last block starting at or below va, or -1. */
static int index_at(const ContigArena *a, uint32_t va)
{
    int lo = 0, hi = a->n - 1, found = -1;
    while (lo <= hi) {
        int mid = lo + (hi - lo) / 2;
        if (a->b[mid].start <= va) {
            found = mid;
            lo = mid + 1;
        } else {
            hi = mid - 1;
        }
    }
    return found;
}

static void put_at(ContigArena *a, int at, uint32_t start, uint32_t size, uint32_t is_free)
{
    memmove(&a->b[at + 1], &a->b[at], (size_t)(a->n - at) * sizeof a->b[0]);
    a->b[at].start = start;
    a->b[at].size = size;
    a->b[at].free = is_free;
    a->n++;
}

static void drop_at(ContigArena *a, int at)
{
    memmove(&a->b[at], &a->b[at + 1], (size_t)(a->n - at - 1) * sizeof a->b[0]);
    a->n--;
}

uint32_t contig_arena_alloc(ContigArena *a, uint32_t size, uint32_t alignment)
{
    uint32_t at;
    int i;

    if (alignment < PAGE)
        alignment = PAGE;
    if (alignment & (alignment - 1))
        return 0;                                   /* not a power of two */
    if (size == 0)
        size = 1;
    if (size > a->limit - a->floor)
        return 0;
    size = (size + PAGE - 1) & ~(PAGE - 1);
    if (a->n > a->cap - 3)                          /* a split adds up to two entries */
        return 0;

    /* First fit among the freed blocks. */
    for (i = 0; i < a->n; i++) {
        uint32_t b = a->b[i].start, end = b + a->b[i].size;
        if (!a->b[i].free || a->b[i].size < size)
            continue;
        at = (b + alignment - 1) & ~(alignment - 1);
        if (at < b || (uint64_t)at + size > end)
            continue;
        if (at + size < end)                        /* the tail stays free */
            put_at(a, i + 1, at + size, end - (at + size), 1);
        if (at > b) {                               /* so does the gap below */
            a->b[i].size = at - b;
            put_at(a, i + 1, at, size, 0);
        } else {
            a->b[i].size = size;
            a->b[i].free = 0;
        }
        return at;
    }

    /* Otherwise at the top. */
    at = (a->next + alignment - 1) & ~(alignment - 1);
    if (at < a->next || (uint64_t)at + size > a->limit)
        return 0;
    if (at > a->next) {                             /* the alignment gap is free */
        if (a->n && a->b[a->n - 1].free)
            a->b[a->n - 1].size += at - a->next;
        else
            put_at(a, a->n, a->next, at - a->next, 1);
    }
    put_at(a, a->n, at, size, 0);
    a->next = at + size;
    if (a->next > a->high)
        a->high = a->next;
    return at;
}

uint32_t contig_arena_free(ContigArena *a, uint32_t va)
{
    uint32_t size;
    int i = index_at(a, va);

    if (i < 0 || a->b[i].start != va || a->b[i].free)
        return 0;
    size = a->b[i].size;
    a->b[i].free = 1;
    if (i + 1 < a->n && a->b[i + 1].free) {         /* merge up */
        a->b[i].size += a->b[i + 1].size;
        drop_at(a, i + 1);
    }
    if (i > 0 && a->b[i - 1].free) {                /* merge down */
        a->b[i - 1].size += a->b[i].size;
        drop_at(a, i);
    }
    if (a->n && a->b[a->n - 1].free) {              /* give the top back */
        a->next = a->b[a->n - 1].start;
        a->n--;
    }
    return size;
}

uint32_t contig_arena_block_size(const ContigArena *a, uint32_t va)
{
    int i = index_at(a, va);

    if (i < 0 || a->b[i].free || va - a->b[i].start >= a->b[i].size)
        return 0;
    return a->b[i].size;
}

void contig_arena_stats(const ContigArena *a, ContigStats *s)
{
    int i;

    memset(s, 0, sizeof *s);
    s->blocks = a->n;
    for (i = 0; i < a->n; i++) {
        if (a->b[i].free) {
            s->free_below += a->b[i].size;
            if (a->b[i].size > s->largest_free)
                s->largest_free = a->b[i].size;
        } else {
            s->live += a->b[i].size;
        }
    }
}
