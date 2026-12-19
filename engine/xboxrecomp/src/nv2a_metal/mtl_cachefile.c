/*
 * mtl_cachefile.c -- the renderer's record file (see mtl_cachefile.h).
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 sanyokkua and contributors
 */
#include "mtl_cachefile.h"

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

static const uint8_t kHeaderMagic[8] = { 'R', 'E', 'C', 'O', 'M', 'P', 'M', 'L' };
#define HEADER_BYTES 16u
#define MAX_FILE (64u << 20)

static uint32_t checksum(const uint8_t *p, size_t n)
{
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; i++)
        h = (h ^ p[i]) * 16777619u;
    return h;
}

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static void wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static int write_all(int fd, const uint8_t *p, size_t n)
{
    while (n) {
        ssize_t w = write(fd, p, n);
        if (w < 0) {
            if (errno == EINTR)
                continue;
            return 0;
        }
        p += w;
        n -= (size_t)w;
    }
    return 1;
}

/* Bytes of intact records at the start of p[0..n). */
static size_t intact_prefix(const uint8_t *p, size_t n)
{
    size_t at = 0;
    while (at + 12 <= n) {
        uint32_t tag = rd32(p + at), len = rd32(p + at + 4);
        if ((tag != CF_TAG_PROGRAM && tag != CF_TAG_PIPELINE) || len > n - at - 12)
            break;
        if (rd32(p + at + 8 + len) != checksum(p + at + 8, len))
            break;
        at += 12 + len;
    }
    return at;
}

/* Start the file again: header only. */
static int restart(CacheFile *cf)
{
    uint8_t h[HEADER_BYTES] = { 0 };
    memcpy(h, kHeaderMagic, 8);
    wr32(h + 8, CF_VERSION);
    if (ftruncate(cf->fd, 0) != 0)
        return 0;
    cf->reset = 1;
    return write_all(cf->fd, h, sizeof h);
}

int cf_open(CacheFile *cf, const char *path)
{
    struct stat st;
    uint8_t *all = NULL;
    size_t n = 0;
    memset(cf, 0, sizeof *cf);
    cf->fd = open(path, O_RDWR | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
    if (cf->fd < 0) {
        cf->fd = open(path, O_RDONLY | O_CLOEXEC);
        if (cf->fd < 0)
            return 0;
    } else {
        cf->writable = flock(cf->fd, LOCK_EX | LOCK_NB) == 0;
    }
    if (fstat(cf->fd, &st) == 0 && st.st_size > 0 && (uint64_t)st.st_size <= MAX_FILE) {
        n = (size_t)st.st_size;
        all = malloc(n);
        if (all && pread(cf->fd, all, n, 0) != (ssize_t)n) {
            free(all);
            all = NULL;
            n = 0;
        }
    }
    if (!all || n < HEADER_BYTES || memcmp(all, kHeaderMagic, 8) || rd32(all + 8) != CF_VERSION) {
        /* new, foreign, too big or another version: no records; start it again */
        cf->damaged = n > 0;
        free(all);
        if (cf->writable && !restart(cf))
            cf->writable = 0;
        return 1;
    }
    {
        size_t good = intact_prefix(all + HEADER_BYTES, n - HEADER_BYTES);
        if (good != n - HEADER_BYTES) {
            cf->damaged = 1;
            if (cf->writable && ftruncate(cf->fd, (off_t)(HEADER_BYTES + good)) != 0)
                cf->writable = 0;
        }
        cf->data = malloc(good ? good : 1);
        if (cf->data) {
            memcpy(cf->data, all + HEADER_BYTES, good);
            cf->size = good;
        }
    }
    free(all);
    return 1;
}

void cf_each(const CacheFile *cf, void (*fn)(uint32_t, const uint8_t *, uint32_t, void *), void *ctx)
{
    size_t at = 0;
    while (cf->data && at + 12 <= cf->size) {
        uint32_t len = rd32(cf->data + at + 4);
        fn(rd32(cf->data + at), cf->data + at + 8, len, ctx);
        at += 12 + len;
    }
}

int cf_pack(uint8_t **buf, size_t *len, size_t *cap, uint32_t tag, const void *payload, uint32_t plen)
{
    size_t need = *len + 12 + plen;
    uint8_t *p;
    if (need > *cap) {
        size_t c = *cap ? *cap : 4096;
        while (c < need)
            c *= 2;
        p = realloc(*buf, c);
        if (!p)
            return 0;
        *buf = p;
        *cap = c;
    }
    p = *buf + *len;
    wr32(p, tag);
    wr32(p + 4, plen);
    if (plen)
        memcpy(p + 8, payload, plen);
    wr32(p + 8 + plen, checksum(p + 8, plen));
    *len = need;
    return 1;
}

int cf_write(CacheFile *cf, const uint8_t *buf, size_t len)
{
    if (cf->fd < 0 || !cf->writable)
        return 0;
    return write_all(cf->fd, buf, len);
}

void cf_forget(CacheFile *cf)
{
    free(cf->data);
    cf->data = NULL;
    cf->size = 0;
}

void cf_close(CacheFile *cf)
{
    cf_forget(cf);
    if (cf->fd >= 0)
        close(cf->fd);      /* closing drops the lock */
    cf->fd = -1;
    cf->writable = 0;
}
