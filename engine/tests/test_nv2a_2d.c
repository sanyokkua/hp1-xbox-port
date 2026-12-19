// SPDX-License-Identifier: MIT
/*
 * Unit tests of the executor's 2D objects (nv2a_2d.c): learning which subchannel is the NV062 surfaces object and
 * which the NV09F blit, the copy a SIZE write starts, and the guest-memory copy.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "kernel/nv2a_2d.h"

static int g_fail, g_checks;

#define CHECK(cond)                                                             \
    do {                                                                        \
        g_checks++;                                                             \
        if (!(cond)) {                                                          \
            g_fail++;                                                           \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);     \
        }                                                                       \
    } while (0)

/* The set-up D3D sends (seen in a title's stream): objects on subchannels 1, 2, 3, 5; the blit on 2 names the
 * surfaces object on 3. */
static void bind(Nv2a2d *s)
{
    Nv2aCopyRect c;
    nv2a_2d_reset(s);
    CHECK(nv2a_2d_method(s, 1, 0x0000, 0x0E, &c) == 1);
    CHECK(nv2a_2d_method(s, 2, 0x0000, 0x10, &c) == 1);
    CHECK(nv2a_2d_method(s, 3, 0x0000, 0x11, &c) == 1);
    CHECK(nv2a_2d_method(s, 5, 0x0000, 0x12, &c) == 1);
    CHECK(nv2a_2d_method(s, 2, 0x019C, 0x11, &c) == 1);
}

static void test_learn(void)
{
    Nv2a2d s;
    Nv2aCopyRect c;
    bind(&s);
    CHECK(s.surf_subch == 3 && s.blit_subch == 2);
    /* subchannel 0 is the 3D class: never taken here */
    CHECK(nv2a_2d_method(&s, 0, 0x0308, 1, &c) == 0);
    /* the same object bound again keeps the link; another object on the surfaces' subchannel drops it */
    CHECK(nv2a_2d_method(&s, 3, 0x0000, 0x11, &c) == 1 && s.surf_subch == 3 && s.blit_subch == 2);
    CHECK(nv2a_2d_method(&s, 3, 0x0000, 0x15, &c) == 1 && s.surf_subch == -1 && s.blit_subch == -1);
    /* before the link, the surface methods are not known */
    nv2a_2d_reset(&s);
    CHECK(nv2a_2d_method(&s, 3, 0x0308, 0x1000, &c) == 0);
    /* a context naming no bound object teaches nothing */
    CHECK(nv2a_2d_method(&s, 2, 0x019C, 0x99, &c) == 0 && s.blit_subch == -1);
}

static void test_copy_request(void)
{
    Nv2a2d s;
    Nv2aCopyRect c;
    bind(&s);
    CHECK(nv2a_2d_method(&s, 3, 0x0300, 0x0A, &c) == 1);                          /* A8R8G8B8 */
    CHECK(nv2a_2d_method(&s, 3, 0x0304, (544u << 16) | 2624u, &c) == 1);          /* padded pitches */
    CHECK(nv2a_2d_method(&s, 3, 0x0308, 0x00100000, &c) == 1);
    CHECK(nv2a_2d_method(&s, 3, 0x030C, 0x00200000, &c) == 1);
    CHECK(nv2a_2d_method(&s, 2, 0x0300, (20u << 16) | 10u, &c) == 1);
    CHECK(nv2a_2d_method(&s, 2, 0x0304, (3u << 16) | 4u, &c) == 1);
    CHECK(nv2a_2d_method(&s, 2, 0x0308, (50u << 16) | 100u, &c) == 2);
    CHECK(c.src_va == 0x00100000 && c.dst_va == 0x00200000 && c.src_pitch == 2624 && c.dst_pitch == 544);
    CHECK(c.bpp == 4 && c.format == 0x0A && c.sx == 10 && c.sy == 20 && c.dx == 4 && c.dy == 3 && c.w == 100 &&
          c.h == 50);
    /* an unknown colour format or an empty size: taken, no copy */
    CHECK(nv2a_2d_method(&s, 3, 0x0300, 0x77, &c) == 1);
    CHECK(nv2a_2d_method(&s, 2, 0x0308, (50u << 16) | 100u, &c) == 1);
    CHECK(nv2a_2d_method(&s, 3, 0x0300, 0x04, &c) == 1);
    CHECK(nv2a_2d_method(&s, 2, 0x0308, 0, &c) == 1);
    CHECK(nv2a_2d_bpp(0x01) == 1 && nv2a_2d_bpp(0x04) == 2 && nv2a_2d_bpp(0x07) == 4 && nv2a_2d_bpp(0x0B) == 4);
}

static void test_copy_bytes(void)
{
    /* 100x50 from (10, 20) of a 640-wide source with padded rows to (0, 0) of a 128-wide destination, then with
     * non-zero origins on both sides */
    const uint32_t sp = 640 * 4 + 64, dp = 128 * 4 + 32;
    uint8_t *src = malloc((size_t)sp * 100), *dst = calloc((size_t)dp, 80);
    Nv2aCopyRect c = { 0, 0, sp, dp, 0x0A, 4, 10, 20, 0, 0, 100, 50 };
    int ok = 1;
    for (uint32_t i = 0; i < sp * 100; i++)
        src[i] = (uint8_t)(i * 7 + (i >> 9));
    nv2a_2d_copy_bytes(dst, src, &c);
    for (uint32_t y = 0; y < 50 && ok; y++)
        ok = !memcmp(dst + (size_t)y * dp, src + (size_t)(20 + y) * sp + 40, 400);
    CHECK(ok);
    CHECK(dst[400] == 0 && dst[(size_t)50 * dp] == 0);       /* nothing past the rectangle */
    memset(dst, 0, (size_t)dp * 80);
    c.dx = 5;
    c.dy = 7;
    nv2a_2d_copy_bytes(dst, src, &c);
    ok = 1;
    for (uint32_t y = 0; y < 50 && ok; y++)
        ok = !memcmp(dst + (size_t)(7 + y) * dp + 20, src + (size_t)(20 + y) * sp + 40, 400);
    CHECK(ok);
    CHECK(dst[(size_t)7 * dp + 19] == 0 && dst[(size_t)6 * dp + 20] == 0);
    /* overlapping, in one surface: a copy down by one row reads every row before it is overwritten */
    {
        uint8_t img[8 * 4], want[8 * 4];
        Nv2aCopyRect o = { 0, 0, 4, 4, 0x01, 1, 0, 0, 0, 1, 4, 6 };
        for (int i = 0; i < 32; i++)
            img[i] = (uint8_t)i;
        memcpy(want, img, sizeof img);
        memmove(want + 4, img, 24);
        nv2a_2d_copy_bytes(img, img, &o);
        CHECK(!memcmp(img, want, sizeof img));
    }
    free(src);
    free(dst);
}

int main(void)
{
    test_learn();
    test_copy_request();
    test_copy_bytes();
    printf("nv2a_2d: %d checks, %d failed\n", g_checks, g_fail);
    return g_fail != 0;
}
