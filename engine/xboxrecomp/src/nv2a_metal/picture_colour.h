/*
 * picture_colour.h -- colour and sharpness of the finished picture: the Metal functions, as source text.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 sanyokkua and contributors
 *
 * The formulas of the Xbox 360 layer's host/picture.mm (warmth, saturation, sharpening), so that a setting looks the
 * same in every port, and the highlights for HDR. Plain C text: put it before a shader that calls the functions. A
 * second layer takes this file by a link (porting-kit docs/shared-code.md).
 */
#ifndef PICTURE_COLOUR_H
#define PICTURE_COLOUR_H

static const char *const kPictureColourMsl =
    /* warmth: -1 cold .. 1 warm; before the gamma */
    "static float3 picture_warmed(float3 c, float warmth) {\n"
    "    return saturate(c * (1.0 + warmth * float3(0.15, 0.02, -0.25)));\n"
    "}\n"
    /* saturation: 0 grey .. 1 as it is .. 2; after the gamma */
    "static float3 picture_saturated(float3 c, float saturation) {\n"
    "    return mix(float3(dot(c, float3(0.2126, 0.7152, 0.0722))), c, saturation);\n"
    "}\n"
    /* Away from the mean of the four beside it, at most half the way to the lightest or darkest of them: no rims, and
     * two dots side by side never change places. amount: 0..1 */
    "static float3 picture_sharpened(float3 c, float3 l, float3 r, float3 u, float3 d, float amount) {\n"
    "    float3 lo = min(c, min(min(l, r), min(u, d))), hi = max(c, max(max(l, r), max(u, d)));\n"
    "    return clamp(c + amount * (4.0 * c - l - r - u - d), (c + lo) / 2.0, (c + hi) / 2.0);\n"
    "}\n"
    /* HDR: the brightest parts of an ordinary picture up to `headroom` times as bright as white (in light, not in the
     * stored value); below three quarters of white nothing changes, and at headroom 1 nothing at all. */
    "static float3 picture_highlights(float3 c, float headroom) {\n"
    "    c = saturate(c);\n"
    "    float k = smoothstep(0.75, 1.0, max(c.r, max(c.g, c.b)));\n"
    "    return c * pow(mix(1.0, headroom, k), 1.0 / 2.2);\n"
    "}\n";

#endif
