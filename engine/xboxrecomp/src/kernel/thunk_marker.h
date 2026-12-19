/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 sanyokkua and contributors. MIT License (see LICENSES/MIT.txt).
 *
 * thunk_marker.h -- is a word an XBE kernel import ("0x80000000 | ordinal")?
 *
 * The kernel exports fewer than 512 ordinals (the last is in the 370s). The scan for import runs placed before the
 * header's thunk table reads plain words there, and a word of code or data with the top bit set is not an import:
 * one title has 7 such words of its USB driver code just below the table, and patching them broke nothing only
 * because the code is recompiled. Pure. */
#ifndef THUNK_MARKER_H
#define THUNK_MARKER_H

#include <stdint.h>

#define XBOX_KERNEL_ORDINAL_LIMIT 512u

static inline int thunk_marker_is_import(uint32_t word)
{
    return (word & 0x80000000u) && (word & 0x7FFFFFFFu) != 0 && (word & 0x7FFFFFFFu) < XBOX_KERNEL_ORDINAL_LIMIT;
}

#endif
