/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 sanyokkua and contributors. MIT License (see LICENSES/MIT.txt).
 *
 * xbe_title.h -- the running title's id, from its XBE certificate, for the launch data page.
 *
 * The loader maps the XBE headers at the base address (0x10000): magic "XBEH", the size of the headers at +0x108, the
 * certificate's address at +0x118; the certificate holds the title id at +0x08. Pure, so the unit test can drive it. */
#ifndef XBE_TITLE_H
#define XBE_TITLE_H
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define XBE_HDR_SIZE_OF_HEADERS 0x108u
#define XBE_HDR_CERTIFICATE     0x118u
#define XBE_CERT_TITLE_ID       0x08u

/* The header bytes the loader copies to the base address from an XBE file of xbe_size bytes: SizeOfHeaders, 4 KB
 * when the field is missing, 0 or above 64 KB, never more than the file. */
static inline uint32_t xbe_header_bytes(const uint8_t *xbe, size_t xbe_size)
{
    uint32_t n = 0;
    if (!xbe)
        return 0;
    if (xbe_size >= XBE_HDR_SIZE_OF_HEADERS + 4)
        memcpy(&n, xbe + XBE_HDR_SIZE_OF_HEADERS, 4);
    if (n == 0 || n > 0x10000u)
        n = 0x1000u;
    if (n > xbe_size)
        n = (uint32_t)xbe_size;
    return n;
}

/* hdr: the bytes at guest address base, `avail` of them readable. The certificate's title id when the magic is there
 * and the certificate lies inside the headers (and the readable bytes), else fallback. */
static inline uint32_t xbe_title_id(const uint8_t *hdr, size_t avail, uint32_t base, uint32_t fallback)
{
    uint32_t headers, cert, id;
    size_t limit, at;
    if (!hdr || avail < XBE_HDR_CERTIFICATE + 4 || memcmp(hdr, "XBEH", 4) != 0)
        return fallback;
    memcpy(&headers, hdr + XBE_HDR_SIZE_OF_HEADERS, 4);
    memcpy(&cert, hdr + XBE_HDR_CERTIFICATE, 4);
    limit = headers < avail ? headers : avail;
    if (cert < base)
        return fallback;
    at = (size_t)(cert - base) + XBE_CERT_TITLE_ID;
    if (at + 4 > limit)
        return fallback;
    memcpy(&id, hdr + at, 4);
    return id;
}
#endif
