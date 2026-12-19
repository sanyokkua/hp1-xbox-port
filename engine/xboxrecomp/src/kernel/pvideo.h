// SPDX-License-Identifier: MIT
/*
 * pvideo.h - the NV2A video overlay (PVIDEO) registers.
 *
 * XDK D3D shows XMV movies through the overlay, not through 3D draws:
 * UpdateOverlay writes STOP 0, the surface registers and then BUFFER 1;
 * EnableOverlay writes STOP 1 and spins until BUFFER reads 0, which the
 * hardware does once the overlay has stopped. Here the register block is
 * plain memory, so the register thread does that part (pvideo_ack).
 *
 * Offsets are from the NV2A register base (0xFD000000), buffer 0 only; the
 * XDK's D3D uses buffer 0 (FlatOut's UpdateOverlay at 0x1C67BD writes these).
 */
#ifndef PVIDEO_H
#define PVIDEO_H

#include <stdint.h>

#define PVIDEO_BUFFER      0x8700u   /* bit 0: buffer 0 handed to the overlay */
#define PVIDEO_STOP        0x8704u   /* bit 0: stop showing */
#define PVIDEO_BASE        0x8900u
#define PVIDEO_LIMIT       0x8908u
#define PVIDEO_OFFSET      0x8920u   /* surface, from BASE */
#define PVIDEO_SIZE_IN     0x8928u   /* height << 16 | width */
#define PVIDEO_POINT_IN    0x8930u
#define PVIDEO_DS_DX       0x8938u
#define PVIDEO_DT_DY       0x8940u
#define PVIDEO_POINT_OUT   0x8948u   /* y << 16 | x on the screen */
#define PVIDEO_SIZE_OUT    0x8950u   /* height << 16 | width on the screen */
#define PVIDEO_FORMAT      0x8958u   /* pitch, colour order, colour-key display */
#define PVIDEO_COLOR_KEY   0x8B00u

#define PVIDEO_REG(regs, off) ((regs)[(off) / 4])

/* Set by the renderer; the register thread calls it on every pass (xbox_memory_layout.c). */
extern void (*nv2a_idle_hook)(volatile uint32_t *regs);

/* The register thread, each pass: a stop clears BUFFER, as the hardware does.
 * Open: STOP is polled, so a stop followed at once by a new UpdateOverlay
 * (STOP 0, BUFFER 1) between the two reads here loses that one frame's
 * BUFFER bit; D3D updates the overlay every movie frame, so the next one
 * shows it. */
static inline void pvideo_ack(volatile uint32_t *regs)
{
    if (PVIDEO_REG(regs, PVIDEO_STOP) & 1u)
        PVIDEO_REG(regs, PVIDEO_BUFFER) = 0;
}

/* Is the overlay on screen? */
static inline int pvideo_showing(const volatile uint32_t *regs)
{
    return (PVIDEO_REG(regs, PVIDEO_BUFFER) & 1u) && !(PVIDEO_REG(regs, PVIDEO_STOP) & 1u);
}

/* The two packed 4:2:2 byte orders (PVIDEO_FORMAT's colour field picks one). */
enum { PVIDEO_YUY2, PVIDEO_UYVY };   /* Y0 Cb Y1 Cr  /  Cb Y0 Cr Y1 */

static inline uint8_t pvideo_clamp(int v)
{
    return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
}

/* One row of `width` pixels (even) to BGRA, BT.601 video range (Y 16-235). */
static inline void pvideo_row_to_bgra(const uint8_t *src, uint8_t *dst, uint32_t width, int order)
{
    uint32_t x;
    for (x = 0; x + 1 < width; x += 2, src += 4) {
        int y0 = order == PVIDEO_YUY2 ? src[0] : src[1];
        int y1 = order == PVIDEO_YUY2 ? src[2] : src[3];
        int d = (order == PVIDEO_YUY2 ? src[1] : src[0]) - 128;   /* Cb */
        int e = (order == PVIDEO_YUY2 ? src[3] : src[2]) - 128;   /* Cr */
        int i, ys[2] = { y0, y1 };
        for (i = 0; i < 2; i++, dst += 4) {
            int c = 298 * (ys[i] - 16) + 128;
            dst[0] = pvideo_clamp((c + 516 * d) >> 8);
            dst[1] = pvideo_clamp((c - 100 * d - 208 * e) >> 8);
            dst[2] = pvideo_clamp((c + 409 * e) >> 8);
            dst[3] = 255;
        }
    }
}

#endif
