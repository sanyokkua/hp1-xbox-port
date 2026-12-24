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

/* D3D's present word (bit 0: 1, bit 1: 2, bit 2: 4 vblanks; 0 = 1) as Swap builds the flip interval from it. A title
 * with no such word (has_word 0) presents every vblank. */
static inline uint32_t sl_present_vblanks(int has_word, uint32_t flags)
{
    uint32_t field = 0;
    if (!has_word || !flags)
        flags = 1;
    if (flags & 1)
        field |= 1;
    if (flags & 2)
        field |= 2;
    if (flags & 4)
        field |= 3;
    return sl_field_vblanks(field);
}

/* ---- the lock's time line in lock units ----
 * A lock unit is 1/60000 s: an NTSC vblank (1001/60000 s) is 1001 of them and a millisecond 60, so the vblank grid and
 * whole ms are both exact integers and nothing drifts. The lock's time is now = max(vblanks x 1001, floor): the
 * vblanks its presents moved, and a floor that an advance (a title's scheduler with nothing due) raises to the time
 * it waits for. Every reader (ms, N Hz counts, the 733 MHz counter) derives from that one value, rounded down. */
#define SL_UNITS_HZ 60000u
#define SL_VBLANK_UNITS 1001u

static inline uint64_t sl_units_now(uint64_t vblanks, uint64_t floor_u)
{
    uint64_t g = vblanks * SL_VBLANK_UNITS;
    return g > floor_u ? g : floor_u;
}

/* a + b, UINT64_MAX when it does not fit ("never") */
static inline uint64_t sl_sat_add(uint64_t a, uint64_t b)
{
    uint64_t r;
    return __builtin_add_overflow(a, b, &r) ? UINT64_MAX : r;
}

/* floor(a * b / c) in 128 bits; UINT64_MAX when it does not fit in 64 */
static inline uint64_t sl_muldiv(uint64_t a, uint64_t b, uint64_t c)
{
    __uint128_t r = (__uint128_t)a * b / c;
    return r > UINT64_MAX ? UINT64_MAX : (uint64_t)r;
}

/* floor(u * hz / 60000); UINT64_MAX when it does not fit in 64 bits */
static inline uint64_t sl_units_ticks(uint64_t u, uint64_t hz)
{
    return sl_muldiv(u, hz, SL_UNITS_HZ);
}

/* GetTickCount's meaning: whole ms elapsed, rounded down */
static inline uint64_t sl_units_ms(uint64_t u)
{
    return u / 60u;
}

/* ms in units; UINT64_MAX ("never") when out of range */
static inline uint64_t sl_ms_units(uint64_t ms)
{
    return ms > UINT64_MAX / 60u ? UINT64_MAX : ms * 60u;
}

static inline uint64_t sl_units_us(uint64_t u)
{
    return sl_units_ticks(u, 1000000u);
}

/* host ns, rounded down: u x 50000 / 3 */
static inline uint64_t sl_units_ns(uint64_t u)
{
    return sl_muldiv(u, 50000u, 3u);
}

/* the console's 733,333,333 Hz counter; sl_units_tsc(v * 1001) == sl_vblank_tsc(v) */
static inline uint64_t sl_units_tsc(uint64_t u)
{
    return sl_units_ticks(u, SL_TSC_HZ);
}

/* The first unit at which an hz count reaches n: ceil(n * 60000 / hz); UINT64_MAX ("never") for hz 0 or out of range. */
static inline uint64_t sl_tick_units(uint64_t hz, uint64_t n)
{
    __uint128_t r;
    if (!hz)
        return UINT64_MAX;
    r = ((__uint128_t)n * SL_UNITS_HZ + hz - 1) / hz;
    return r > UINT64_MAX ? UINT64_MAX : (uint64_t)r;
}

/* An advance to `to_u`: 1 and the floor raised when it is ahead of now; 0 (nothing changed) when it is now or behind.
 * The floor may lead the vblank grid by less than two vblanks (the vblank on screen and the next, which the next
 * present ends, as in sl_pace_ntsc); only a longer jump moves the vblank count, to one vblank short of the floor. So
 * a jump inside that window leaves the count, and the next present's time is max(grid, floor): presents keep the
 * 1001-unit grid (a present the floor already passed takes no time), the vblank count stays the lock's time within
 * two vblanks, and a title's scheduler that waits on its own deadline (the pump model in test_steplock_logic.c)
 * presents once a vblank: presents = vblanks. Moving the count to every whole vblank the floor passes instead shifts
 * such a pump into another, equally fast regime with vblanks that have no present. */
static inline int sl_advance(uint64_t *vblanks, uint64_t *floor_u, uint64_t to_u)
{
    if (to_u == UINT64_MAX || to_u <= sl_units_now(*vblanks, *floor_u))   /* never, now or behind */
        return 0;
    *floor_u = to_u;
    if (to_u / SL_VBLANK_UNITS > *vblanks + 1)
        *vblanks = to_u / SL_VBLANK_UNITS - 1;
    return 1;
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

/* The lock's escape from a wait that never presents: a timer read more than 2 s after the last present follows real
 * time. `allowed` 0 (a proof run, sl_lock_follow_real) keeps the counter on the presents: a long load or a host stall
 * then moves no game time, as on the console, whose loads take as long in every run. */
static inline int sl_follows_real(uint64_t now_us, uint64_t last_present_us, int allowed)
{
    return allowed && now_us > last_present_us && now_us - last_present_us > 2000000u;
}

/* The 2 s rule: 2 s of host time past the last lock event (`event_us`) and the lock's time follows real time, in whole
 * vblanks counted from the later of the event and the last follow (*follow_us), as the step lock always did. Returns
 * the vblanks to add. An event ahead of the host (an advance asleep) never fires it. */
static inline uint64_t sl_follow(uint64_t event_us, uint64_t *follow_us, uint64_t t)
{
    uint64_t from, n, rest;
    if (!sl_follows_real(t, event_us, 1))
        return 0;
    from = *follow_us > event_us ? *follow_us : event_us;
    n = from < t ? sl_us_vblanks(t - from, &rest) : 0;
    if (n)
        *follow_us = t - rest;
    return n;
}

/* The floor once the 2 s rule adds `n` vblanks to `vblanks`: a floor ahead of the grid (an advance's target) moves on
 * as far, so the lock's time grows by the whole n vblanks; one the grid has reached stays. */
static inline uint64_t sl_follow_floor(uint64_t vblanks, uint64_t floor_u, uint64_t n)
{
    return floor_u > vblanks * SL_VBLANK_UNITS ? sl_sat_add(floor_u, n * SL_VBLANK_UNITS) : floor_u;
}

/* The lock's host clock (one per lock, under its lock):
 *   base     the anchor: a host instant (ns) and the lock's time then (units); the units are always the lock's time at
 *            that host instant, so host time to lock time is exact (base + units x 50000/3 ns, no rounding carried);
 *   event_ns the last lock event (a present, a wait, the first counter read, an advance's deadline): the 2 s rule's
 *            mark, ahead of the host while an advance sleeps;
 *   follow_us the 2 s rule's last follow.
 * With no advance it is main's single timestamp: every event stamps its own host sample. */
typedef struct {
    uint64_t host_ns, units;
} SlAnchor;

typedef struct {
    SlAnchor base;
    uint64_t event_ns, follow_us;
} SlHostClock;

/* the lock's start: lock time 0 at host t_ns (a first advance sleeps from here) */
static inline void sl_clock_init(SlHostClock *c, uint64_t t_ns)
{
    c->base.host_ns = c->event_ns = t_ns;
    c->base.units = 0;
}

/* A lock event at host t_ns, the lock's time then `units`. Before a pending advance's deadline (an event ahead of
 * t_ns) the anchor stays: that deadline already covers this time, and a present's vblank counts in the lock's time
 * all the same. Under main's atomics a late store could move the mark back; here it never moves back (the one
 * difference, only between threads racing by microseconds). */
static inline void sl_clock_event(SlHostClock *c, uint64_t t_ns, uint64_t units)
{
    if (t_ns < c->event_ns)
        return;
    c->base.host_ns = c->event_ns = t_ns;
    c->base.units = units;
}

/* the 2 s rule at host t_ns (main's microseconds: t_ns / 1000) */
static inline uint64_t sl_clock_follow(SlHostClock *c, uint64_t t_ns)
{
    return sl_follow(c->event_ns / 1000u, &c->follow_us, t_ns / 1000u);
}

/* An advance from `from_u` to `to_u` at host t_ns: its host deadline is the anchor's host instant plus the lock time
 * from the anchor to `to_u` (exact; a run of jumps and late wake-ups stays on the anchor's grid). More than 2 s behind
 * the host (a stall), it re-anchors at {t_ns, from_u}: the deadline is t_ns plus the jump. The deadline becomes the
 * event (the caller sleeps until it, none when past). Saturating. */
static inline uint64_t sl_clock_advance(SlHostClock *c, uint64_t t_ns, uint64_t from_u, uint64_t to_u)
{
    uint64_t due = to_u > c->base.units ? sl_sat_add(c->base.host_ns, sl_units_ns(to_u - c->base.units))
                                        : c->base.host_ns;
    if (t_ns > due && t_ns - due > 2000000000u) {
        c->base.host_ns = t_ns;
        c->base.units = from_u;
        due = sl_sat_add(t_ns, sl_units_ns(to_u > from_u ? to_u - from_u : 0));
    }
    if (due > c->event_ns)
        c->event_ns = due;
    return due;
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

/* Pad record/replay keys outside a race (StepLockAddrs menu_by_read / menu_by_ms; neither: the GUI frame). In a race
 * a row is keyed by race batch either way. */
enum { SL_MENU_BY_FRAME, SL_MENU_BY_READ, SL_MENU_BY_MS };

/* The race batch a pad row is keyed by; -1 outside a race. Keyed by reads or ms, a race is over (its results, the
 * menus after it, a pause) once 16 pad reads went by without a race batch: those reads are menu reads. */
static inline long sl_pad_race_at(int menu, long race_frame, uint64_t reads, uint64_t batch_read)
{
    if (menu != SL_MENU_BY_FRAME && race_frame >= 0 && reads - batch_read > 16)
        return -1;
    return race_frame;
}

/* A menu row's key now: the GUI frame, the pad reads since boot, or the whole ms since the previous change. */
static inline uint64_t sl_pad_menu_key(int menu, uint64_t frame, uint64_t reads, uint64_t since_us)
{
    return menu == SL_MENU_BY_MS ? since_us / 1000u : menu == SL_MENU_BY_READ ? reads : frame;
}

/* Whether the next row of a replay (its first and race fields) is due at this read: in a race (at, sl_pad_race_at)
 * a race row by race batch; else by the menu key (sl_pad_menu_key). Keyed by reads or ms, a race row waits for the
 * race; a menu row goes by its own key, also when a race has begun meanwhile (held back until the race's end, it would
 * block every race row after it); keyed by ms, one menu row per read (`advanced`: a row was already taken in
 * this read), so each recorded press is seen. Keyed by GUI frame, as before. */
static inline int sl_pad_row_due(int menu, unsigned long long row_first, long row_race, long at, uint64_t key,
                                 int advanced)
{
    if (row_race >= 0 && at >= 0)
        return row_race <= at;
    if (menu == SL_MENU_BY_FRAME)
        return row_first <= key;
    if (row_race >= 0)
        return 0;
    if (menu == SL_MENU_BY_MS && advanced)
        return 0;
    return row_first <= key;
}

/* A busy wait's read (steplock.c sl_lock_wait_read) moves the lock by the present interval, `vblanks` NTSC vblanks;
 * the host sleeps as long, in ns (rounded down), so the wait lasts as on the console. */
static inline uint64_t sl_wait_read_ns(uint32_t vblanks)
{
    return sl_units_ns((uint64_t)vblanks * SL_VBLANK_UNITS);
}

/* One pad replay row as sl_pad_row reads it. */
typedef struct {
    unsigned long long frame;
    long race, race_no;
    uint8_t pad[18];
} SlPadRow;

/* By the title's pad reads (StepLockAddrs pad_by_poll): a row is due once its race start (race_no) is behind, or in
 * it once the reads since its first batch (`at`) reach the row's. */
static inline int sl_pad_poll_row_due(long row_race_no, long row_race, long race_no, long at)
{
    return row_race_no < race_no || (row_race_no == race_no && row_race <= at);
}

/* The rows a replay has applied after this read: `next` before it (0 = none yet: the title's own pad is left as it
 * read it), every row due now taken by one rule, the first row too (a first row keyed 0 is due at the first read).
 * The pad is then rows[result - 1]'s. Not due: by poll, sl_pad_poll_row_due at (race_no, at); else sl_pad_row_due
 * with the menu key `key` (one menu row per read by ms). */
static inline size_t sl_pad_replay_take(const SlPadRow *rows, size_t n, size_t next, int by_poll, int menu,
                                        long race_no, long at, uint64_t key)
{
    int advanced = 0;
    while (next < n && (by_poll ? sl_pad_poll_row_due(rows[next].race_no, rows[next].race, race_no, at)
                                : sl_pad_row_due(menu, rows[next].frame, rows[next].race, at, key, advanced))) {
        next++;
        advanced = 1;
    }
    return next;
}

/* What a replay read gives the title, in `x` (its 18 pad bytes): 2 once a row applied (rows[next - 1]'s pad); before
 * the first row is due (the recorder logged none of those reads), 1 and a neutral pad (no buttons, sticks centred)
 * once the level started (race_no >= 1) for a title keyed by poll, or always for the other keys; else 0, the pad
 * left as read (a by-poll title's menus before its first level, which record_play drives live). */
static inline int sl_pad_replay_pad(const SlPadRow *rows, size_t next, int by_poll, long race_no, uint8_t x[18])
{
    size_t i;
    if (next) {
        for (i = 0; i < 18; i++)
            x[i] = rows[next - 1].pad[i];
        return 2;
    }
    if (by_poll && race_no < 1)
        return 0;
    for (i = 0; i < 18; i++)
        x[i] = 0;
    return 1;
}

#endif
