/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 sanyokkua and contributors. MIT License (see LICENSES/MIT.txt).
 *
 * nv2a_texel.h -- one texel of a linear NV2A texture as A8R8G8B8, and the linear format of a swizzled one.
 * Moved out of nv2a_pb_exec.c's sample_texture so the decoders have a unit test (test_kernel_parts). Pure. */
#ifndef NV2A_TEXEL_H
#define NV2A_TEXEL_H

#include <stddef.h>
#include <stdint.h>
#include "../d3d/d3d8_swizzle.h"

/* The linear format that decodes the same texels as a swizzled one.
 *
 * Swizzling changes where a texel lives, not what it says: A8R8G8B8 (0x06) and
 * LIN_A8R8G8B8 (0x12) are the same four bytes in the same order. So the whole
 * difference is the address calculation, and one of those lets every format
 * below serve both. Pairs read off the table in d3d8_xbox.h rather than
 * recalled -- the comment above this one is about getting exactly that wrong. */
static inline uint32_t nv2a_linear_twin(uint32_t fmt)
{
    switch (fmt) {
    case 0x00: return 0x13;                /* L8        -> LIN_L8        */
    case 0x02: return 0x10;                /* A1R5G5B5  -> LIN_A1R5G5B5  */
    case 0x03: return 0x1C;                /* X1R5G5B5  -> LIN_X1R5G5B5  */
    case 0x04: return 0x1D;                /* A4R4G4B4  -> LIN_A4R4G4B4  */
    case 0x05: return 0x11;                /* R5G6B5    -> LIN_R5G6B5    */
    case 0x06: return 0x12;                /* A8R8G8B8  -> LIN_A8R8G8B8  */
    case 0x07: return 0x1E;                /* X8R8G8B8  -> LIN_X8R8G8B8  */
    case 0x19: return 0x1F;                /* A8        -> LIN_A8        */
    /* Added 2026-12-21 from the NV097 colour format table (xemu's kelvin format map, facts only): the swizzled
     * channel-swapped 32-bit formats and the two 16-bit pairs. Xbox D3D puts its bump formats on them: Q8W8V8U8 is
     * SZ_A8B8G8R8 (0x3A: HP1's lake ripple map, magenta before), V8U8 SZ_G8B8 (0x28), L6V5U5 SZ_R6G5B5 (0x27),
     * X8L8V8U8 SZ_X8R8G8B8 (0x07). */
    case 0x3A: return 0x3F;                /* A8B8G8R8  -> LIN_A8B8G8R8  */
    case 0x3B: return 0x40;                /* B8G8R8A8  -> LIN_B8G8R8A8  */
    case 0x3C: return 0x41;                /* R8G8B8A8  -> LIN_R8G8B8A8  */
    case 0x28: return 0x17;                /* G8B8      -> LIN_G8B8      */
    case 0x27: return 0x37;                /* R6G5B5    -> LIN_R6G5B5    */
    default:   return fmt;                 /* already linear, or unhandled */
    }
}

/* Texel u of a linear row (or, for a swizzled image, texel index u from its base) in format fmt (a linear one: see
 * nv2a_linear_twin). 1 and *argb set, or 0 for a format with no decoder. */
static inline int nv2a_texel_linear(uint32_t fmt, const uint8_t *p, uint32_t u, uint32_t *argb)
{
    switch (fmt) {

    /* 32-bit, alpha-red-green-blue in the dword. */
    case 0x12:                                      /* LIN_A8R8G8B8 */
        *argb = ((const uint32_t *)p)[u];
        return 1;
    case 0x1E:                                      /* LIN_X8R8G8B8 */
        *argb = ((const uint32_t *)p)[u] | 0xFF000000u;
        return 1;

    /* 32-bit, other channel orders. The name gives the byte order from the
     * top of the dword down, so each is a permutation of the same four. */
    case 0x3F: {                                    /* LIN_A8B8G8R8 */
        uint32_t t = ((const uint32_t *)p)[u];
        *argb = (t & 0xFF00FF00u) | ((t & 0xFF) << 16) | ((t >> 16) & 0xFF);
        return 1;
    }
    case 0x40: {                                    /* LIN_B8G8R8A8 */
        uint32_t t = ((const uint32_t *)p)[u];
        *argb = ((t & 0xFFu) << 24)                 /* A, from the bottom */
              | (((t >>  8) & 0xFFu) << 16)         /* R */
              | (((t >> 16) & 0xFFu) <<  8)         /* G */
              |  ((t >> 24) & 0xFFu);               /* B, from the top */
        return 1;
    }
    case 0x41: {                                    /* LIN_R8G8B8A8 */
        uint32_t t = ((const uint32_t *)p)[u];
        *argb = ((t & 0xFFu) << 24) | (t >> 8);
        return 1;
    }

    /* 16-bit. */
    case 0x10: {                                    /* LIN_A1R5G5B5 */
        uint32_t t = ((const uint16_t *)p)[u];
        *argb = ((t & 0x8000u) ? 0xFF000000u : 0u)
              | (d3d8_expand_channel((t >> 10) & 0x1F, 5) << 16)
              | (d3d8_expand_channel((t >>  5) & 0x1F, 5) <<  8)
              |  d3d8_expand_channel( t        & 0x1F, 5);
        return 1;
    }
    case 0x1C: {                                    /* LIN_X1R5G5B5 */
        uint32_t t = ((const uint16_t *)p)[u];
        *argb = 0xFF000000u
              | (d3d8_expand_channel((t >> 10) & 0x1F, 5) << 16)
              | (d3d8_expand_channel((t >>  5) & 0x1F, 5) <<  8)
              |  d3d8_expand_channel( t        & 0x1F, 5);
        return 1;
    }
    case 0x11: {                                    /* LIN_R5G6B5 */
        uint32_t t = ((const uint16_t *)p)[u];
        *argb = 0xFF000000u
              | (d3d8_expand_channel((t >> 11) & 0x1F, 5) << 16)
              | (d3d8_expand_channel((t >>  5) & 0x3F, 6) <<  8)
              |  d3d8_expand_channel( t        & 0x1F, 5);
        return 1;
    }
    case 0x1D: {                                    /* LIN_A4R4G4B4 */
        uint32_t t = ((const uint16_t *)p)[u];
        *argb = (d3d8_expand_channel((t >> 12) & 0x0F, 4) << 24)
              | (d3d8_expand_channel((t >>  8) & 0x0F, 4) << 16)
              | (d3d8_expand_channel((t >>  4) & 0x0F, 4) <<  8)
              |  d3d8_expand_channel( t        & 0x0F, 4);
        return 1;
    }

    /* Two bytes, the second and first channel of the table's GL_RG8 with swizzle (R, G, R, G): blue and red are
     * byte 0, green and alpha byte 1. As V8U8 the bump unit's du (blue) is U, dv (green) is V. */
    case 0x17: {                                    /* LIN_G8B8 */
        uint32_t b0 = p[(size_t)u * 2], b1 = p[(size_t)u * 2 + 1];
        *argb = (b1 << 24) | (b0 << 16) | (b1 << 8) | b0;
        return 1;
    }
    /* R6 in bits 10..15, G5 in 5..9, B5 in 0..4. As L6V5U5: L (red), V (green), U (blue); a 5-bit signed V or U
     * keeps its sign in the expanded byte's top bit, which the bump unit reads as two's complement. Expanded by
     * repeating the top bits (5-bit 0x10 is 0x84), as the Xbox's own capture of this format in nxdk_pgraph_tests
     * shows, not by the rounding-down scale of the older formats here. */
    case 0x37: {                                    /* LIN_R6G5B5 */
        uint32_t t = ((const uint16_t *)p)[u], r = (t >> 10) & 0x3F, g = (t >> 5) & 0x1F, b = t & 0x1F;
        *argb = 0xFF000000u | ((r << 2 | r >> 4) << 16) | ((g << 3 | g >> 2) << 8) | (b << 3 | b >> 2);
        return 1;
    }

    /* 8-bit. */
    case 0x13: {                                    /* LIN_L8 */
        uint32_t t = p[u];
        *argb = 0xFF000000u | (t << 16) | (t << 8) | t;
        return 1;
    }
    case 0x1F:                                      /* LIN_A8 */
        *argb = ((uint32_t)p[u] << 24) | 0x00FFFFFFu;
        return 1;

    /* 4:2:2 packed YUV, two texels per four bytes.
     *
     * This is how a title hands over a decoded video frame, and without it
     * the frame falls through to `default` -- which returns 0, so the caller
     * paints the quad's vertex colour and the movie is a flat rectangle.
     *
     * The chroma pair is shared between an even texel and the one after it,
     * so the group is found by masking the bottom bit of the index. BT.601,
     * the same coefficients the D3D8 upload path converts with, so the two
     * paths agree rather than each having its own idea of the colour. */
    case 0x24:                                      /* LC_CR8YB8CB8YA8, YUY2 */
    case 0x25: {                                    /* LC_YB8CR8YA8CB8, UYVY */
        uint32_t yoff = (fmt == 0x24) ? 0u : 1u;
        const uint8_t *g = p + (size_t)(u & ~1u) * 2;
        int c  = (int)g[(u & 1u) ? 2 + yoff : yoff] - 16;
        int cu = (int)g[1 - yoff] - 128;
        int cv = (int)g[3 - yoff] - 128;
        int r = (298 * c + 409 * cv + 128) >> 8;
        int gg = (298 * c - 100 * cu - 208 * cv + 128) >> 8;
        int b = (298 * c + 516 * cu + 128) >> 8;
        if (r < 0) r = 0;
        if (r > 255) r = 255;
        if (gg < 0) gg = 0;
        if (gg > 255) gg = 255;
        if (b < 0) b = 0;
        if (b > 255) b = 255;
        *argb = 0xFF000000u | ((uint32_t)r << 16) | ((uint32_t)gg << 8)
              | (uint32_t)b;
        return 1;
    }

    default:
        return 0;
    }
}

#endif
