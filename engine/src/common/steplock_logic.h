/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 sanyokkua and contributors. MIT License (see LICENSES/MIT.txt).
 *
 * steplock_logic.h -- the step lock's pure arithmetic (engine/tests/test_steplock_logic.c).
 *
 * A title whose physics runs fixed steps against timer objects over QueryPerformanceCounter (the console's
 * 733,333,333 Hz, whole milliseconds kept, the remainder carried). On the Xbox every frame flips after the title's
 * present interval in NTSC vblanks (1001/60000 s each), so each frame's timers advance by that much. */
#ifndef STEPLOCK_LOGIC_H
#define STEPLOCK_LOGIC_H

#include <errno.h>
#include <stdint.h>
#include <stdlib.h>

#define SL_TSC_HZ 733333333ull

/* D3D's present field: 1, 2, 3 = 1, 2, 4 vblanks (NV2A flip interval); anything else, one. */
static inline uint32_t sl_field_vblanks(unsigned field)
{
    return field == 2 ? 2u : field == 3 ? 4u : 1u;
}

/* Counter ticks after `vblanks` NTSC vblanks, rounded down; exact for any count (no 64-bit overflow). */
static inline uint64_t sl_vblank_tsc(uint64_t vblanks)
{
    uint64_t q = vblanks * 1001u, s = q / 60000u, r = q % 60000u;
    return s * SL_TSC_HZ + r * SL_TSC_HZ / 60000u;
}

/* Whole vblanks in `us` microseconds of host time, the rest left in *rest_us. */
static inline uint64_t sl_us_vblanks(uint64_t us, uint64_t *rest_us)
{
    uint64_t n = us * 60000u / 1001000000u;
    *rest_us = us - (n * 1001000000u + 59999u) / 60000u;
    if ((int64_t)*rest_us < 0)
        *rest_us = 0;
    return n;
}

/* Flip pacing to the console's 59.94 Hz on a host vblank that may run at 60.00 Hz (a title that flips every vblank:
 * one present per loop pass, the step lock's clock one vblank per pass). `flips_vb` counts the NTSC vblanks the
 * flips stand for in the game's time (what each asked for), from `t0_us`; the flip being decided is shown at the
 * next vblank, so up to two vblanks ahead of NTSC time (this flip's included) is the normal state. A flip asking for
 * one vblank (field 1) while more ahead than that is held one more (field 2), its game time still one vblank:
 * about one flip in a thousand on a 60.00 Hz host, none at 59.94 Hz. Far behind (a load, a hitch: more than 8
 * vblanks) the count starts again from now, so the time lost is not made up with a burst of short frames (it
 * cannot be: a flip waits at least one vblank) nor held against later frames. Other fields pass through. */
typedef struct {
    uint64_t t0_us, flips_vb;
} SlPace;

static inline unsigned sl_pace_ntsc(SlPace *p, unsigned field, uint64_t now_us)
{
    uint64_t rest, due;
    if (!p->t0_us || now_us < p->t0_us) {
        p->t0_us = now_us ? now_us : 1;
        p->flips_vb = 0;
    }
    due = sl_us_vblanks(now_us - p->t0_us, &rest);
    if (p->flips_vb + 8 < due) {
        p->t0_us = now_us ? now_us : 1;
        p->flips_vb = 0;
        due = 0;
    }
    p->flips_vb += sl_field_vblanks(field);   /* what the frame stands for in the game's time: what it asked for */
    if (field == 1 && p->flips_vb >= due + 3)
        field = 2;                             /* shown a vblank longer; its game time stays one vblank */
    return field;
}

/* n bytes from 2n hex digits (a pad replay line). 0 when any of them is not a hex digit, out then partly written:
 * sscanf("%2x") on a bad digit left its output unset and the replay read an uninitialised byte. */
static inline int sl_hex_bytes(const char *hex, uint8_t *out, int n)
{
    int i;
    for (i = 0; i < 2 * n; i++) {
        char c = hex[i];
        int v = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10
              : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (v < 0)
            return 0;
        if (i & 1)
            out[i / 2] = (uint8_t)(out[i / 2] << 4 | v);
        else
            out[i / 2] = (uint8_t)v;
    }
    return 1;
}

/* One pad replay row, "frame race hex36 [race_no]" as the recorder writes it. 0 for anything else: a field missing,
 * junk after a number, a negative frame, a number out of range (strtoull/strtol saturate and say ERANGE; sscanf's
 * %llu/%ld would be undefined), or a pad that is not 36 hex digits. *race_no is 0 when the row has none. */
static inline int sl_pad_row(const char *line, unsigned long long *frame, long *race, long *race_no, uint8_t pad[18])
{
    const char *p = line, *h;
    char *end;
    unsigned long long fr;
    long r, rn = 0;
    size_t n;

    while (*p == ' ' || *p == '\t')
        p++;
    if (*p < '0' || *p > '9')
        return 0;
    errno = 0;
    fr = strtoull(p, &end, 10);
    if (errno || end == p || (*end != ' ' && *end != '\t'))
        return 0;
    p = end;
    errno = 0;
    r = strtol(p, &end, 10);
    if (errno || end == p || (*end != ' ' && *end != '\t'))
        return 0;
    p = end;
    while (*p == ' ' || *p == '\t')
        p++;
    h = p;
    for (n = 0; h[n] && h[n] != ' ' && h[n] != '\t' && h[n] != '\r' && h[n] != '\n'; n++)
        ;
    if (n != 36 || !sl_hex_bytes(h, pad, 18))
        return 0;
    p = h + n;
    while (*p == ' ' || *p == '\t')
        p++;
    if (*p && *p != '\r' && *p != '\n') {
        errno = 0;
        rn = strtol(p, &end, 10);
        if (errno || end == p)
            return 0;
        p = end;
    }
    for (; *p == ' ' || *p == '\t' || *p == '\r' || *p == '\n'; p++)
        ;
    if (*p)
        return 0;                                 /* anything after the row's fields (e.g. "\rjunk") */
    *frame = fr;
    *race = r;
    *race_no = rn;
    return 1;
}

#endif
