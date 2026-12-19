/*
 * test_mtl_cachefile.c -- the renderer's record file (mtl_cachefile.c): round trip, a file cut
 * short, a bad checksum, another version, and a second process (lock held).
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 sanyokkua and contributors
 */
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "nv2a_metal/mtl_cachefile.h"

static int failures, checks;
#define EXPECT(c) do { checks++; if (!(c)) { failures++; fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

typedef struct {
    int n;
    uint32_t tags[16], first[16], lens[16];
} Seen;

static void collect(uint32_t tag, const uint8_t *p, uint32_t len, void *ctx)
{
    Seen *s = ctx;
    if (s->n < 16) {
        s->tags[s->n] = tag;
        s->lens[s->n] = len;
        s->first[s->n] = len >= 4 ? (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24 : 0;
    }
    s->n++;
}

static Seen reopen(const char *path, CacheFile *cf)
{
    Seen s;
    memset(&s, 0, sizeof s);
    EXPECT(cf_open(cf, path));
    cf_each(cf, collect, &s);
    return s;
}

/* Three records: PROG(1), PIPE(2), PROG(3), each 8 bytes of payload. */
static void write_three(const char *path)
{
    CacheFile cf;
    uint8_t *buf = NULL;
    size_t len = 0, cap = 0;
    uint32_t p[2];
    unlink(path);
    EXPECT(cf_open(&cf, path) && cf.writable);
    for (uint32_t i = 1; i <= 3; i++) {
        p[0] = i;
        p[1] = 0xABCD0000u | i;
        EXPECT(cf_pack(&buf, &len, &cap, i == 2 ? CF_TAG_PIPELINE : CF_TAG_PROGRAM, p, sizeof p));
    }
    EXPECT(cf_write(&cf, buf, len));
    free(buf);
    cf_close(&cf);
}

static off_t file_size(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 ? st.st_size : -1;
}

static void poke(const char *path, off_t at, uint8_t v)
{
    int fd = open(path, O_WRONLY);
    EXPECT(fd >= 0 && pwrite(fd, &v, 1, at) == 1);
    close(fd);
}

int main(void)
{
    char dir[] = "/tmp/mtl_cachefile_XXXXXX", path[256];
    CacheFile cf, other;
    Seen s;
    const off_t header = 16, rec = 12 + 8;
    if (!mkdtemp(dir)) {
        perror("mkdtemp");
        return 1;
    }
    snprintf(path, sizeof path, "%s/cache.bin", dir);

    /* new file: header only, nothing read */
    s = reopen(path, &cf);
    EXPECT(s.n == 0 && cf.writable && cf.reset && !cf.damaged);
    cf_close(&cf);
    EXPECT(file_size(path) == header);

    /* round trip */
    write_three(path);
    EXPECT(file_size(path) == header + 3 * rec);
    s = reopen(path, &cf);
    EXPECT(s.n == 3 && !cf.damaged && !cf.reset);
    EXPECT(s.tags[0] == CF_TAG_PROGRAM && s.tags[1] == CF_TAG_PIPELINE && s.first[2] == 3 && s.lens[1] == 8);

    /* a second process (another open file description) cannot take the lock: reads, never writes */
    {
        Seen s2 = reopen(path, &other);
        uint8_t *buf = NULL;
        size_t len = 0, cap = 0;
        uint32_t p = 9;
        EXPECT(s2.n == 3 && !other.writable);
        cf_pack(&buf, &len, &cap, CF_TAG_PROGRAM, &p, 4);
        EXPECT(!cf_write(&other, buf, len));
        free(buf);
        cf_close(&other);
        EXPECT(file_size(path) == header + 3 * rec);
    }
    /* appends go to the end (O_APPEND) */
    {
        uint8_t *buf = NULL;
        size_t len = 0, cap = 0;
        uint32_t p = 4;
        cf_pack(&buf, &len, &cap, CF_TAG_PROGRAM, &p, 4);
        EXPECT(cf_write(&cf, buf, len));
        free(buf);
        cf_close(&cf);
        s = reopen(path, &cf);
        EXPECT(s.n == 4 && s.first[3] == 4);
        cf_close(&cf);
    }

    /* cut short in the middle of the third record: two records, the tail is cut off */
    write_three(path);
    EXPECT(truncate(path, header + 2 * rec + 5) == 0);
    s = reopen(path, &cf);
    EXPECT(s.n == 2 && cf.damaged && cf.writable);
    EXPECT(file_size(path) == header + 2 * rec);
    cf_close(&cf);
    s = reopen(path, &cf);
    EXPECT(s.n == 2 && !cf.damaged);
    cf_close(&cf);

    /* a bad checksum in the second record: only the first survives */
    write_three(path);
    poke(path, header + rec + 8, 0x77);       /* first payload byte of record 2 */
    s = reopen(path, &cf);
    EXPECT(s.n == 1 && cf.damaged);
    EXPECT(file_size(path) == header + rec);
    cf_close(&cf);

    /* an unknown tag counts as damage too */
    write_three(path);
    poke(path, header, 0x01);
    s = reopen(path, &cf);
    EXPECT(s.n == 0 && cf.damaged);
    cf_close(&cf);

    /* another version: no records, the file starts again with our header */
    write_three(path);
    poke(path, 8, 0x01);                      /* version 1 */
    s = reopen(path, &cf);
    EXPECT(s.n == 0 && cf.reset && cf.damaged);
    cf_close(&cf);
    EXPECT(file_size(path) == header);
    s = reopen(path, &cf);
    EXPECT(s.n == 0 && !cf.damaged && !cf.reset);
    cf_close(&cf);

    /* a foreign file (wrong magic) is started again too */
    {
        int fd = open(path, O_WRONLY | O_TRUNC);
        EXPECT(fd >= 0 && write(fd, "hello, world, not ours", 22) == 22);
        close(fd);
        s = reopen(path, &cf);
        EXPECT(s.n == 0 && cf.reset);
        cf_close(&cf);
        EXPECT(file_size(path) == header);
    }

    unlink(path);
    rmdir(dir);
    printf("mtl_cachefile: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
