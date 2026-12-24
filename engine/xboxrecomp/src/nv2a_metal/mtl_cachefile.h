/*
 * mtl_cachefile.h -- the renderer's record file: which shader programs and pipelines a
 * player has needed, so the next run builds them at start.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 sanyokkua and contributors
 *
 * Format (little endian): a 16-byte header "RECOMPML", u32 version, u32 0; then records
 * of u32 tag, u32 payload bytes, the payload, u32 FNV-1a of the payload.
 *
 * Opening reads every intact record. A file of another version or with a broken header is
 * started again; a damaged tail (cut short, bad checksum, unknown tag) is cut off at the
 * last intact record. Appends use O_APPEND, one write() per batch. The file is locked
 * (flock, exclusive, non-blocking) for the whole run: a second process that cannot take
 * the lock reads the records but never writes. Plain C, no Metal.
 */
#ifndef MTL_CACHEFILE_H
#define MTL_CACHEFILE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define CF_VERSION 4u   /* 4: one fixed-function vertex shader, its state no part of a program */

typedef struct {
    int fd;                 /* -1: no file */
    int writable;           /* we hold the lock */
    uint8_t *data;          /* intact records as read at open (after the header) */
    size_t size;
    int damaged;            /* a damaged tail or an old/broken header was dropped */
    int reset;              /* the header was rewritten (new file, other version) */
} CacheFile;

/* known tags: anything else ends the walk as damage */
#define CF_TAG_PROGRAM 0x474F5250u   /* "PROG" */
#define CF_TAG_PIPELINE 0x45504950u  /* "PIPE" */

/* 1 when the file could be opened (writable or not). */
int cf_open(CacheFile *cf, const char *path);
/* Call fn for each intact record read at open. */
void cf_each(const CacheFile *cf, void (*fn)(uint32_t tag, const uint8_t *payload, uint32_t len, void *ctx), void *ctx);
/* Append one record to buf (grown with realloc); 0 on out of memory. */
int cf_pack(uint8_t **buf, size_t *len, size_t *cap, uint32_t tag, const void *payload, uint32_t plen);
/* Write packed records; 0 if not writable or the write failed. */
int cf_write(CacheFile *cf, const uint8_t *buf, size_t len);
/* Drop the data read at open (the records stay in the file). */
void cf_forget(CacheFile *cf);
void cf_close(CacheFile *cf);

#ifdef __cplusplus
}
#endif
#endif
