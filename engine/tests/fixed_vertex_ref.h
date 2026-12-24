/*
 * fixed_vertex_ref.h -- the fixed-function vertex shader as it was generated before one shader read its state as
 * uniforms: a text of its own per XlFixedState. Kept only as the reference test_mtl_translate.m compares bits with.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 sanyokkua and contributors
 */
#ifndef FIXED_VERTEX_REF_H
#define FIXED_VERTEX_REF_H

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nv2a_metal/mtl_translate.h"

static void ref_add(XlText *t, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void ref_add(XlText *t, const char *fmt, ...)
{
    char *s = NULL;
    va_list ap;
    int n;
    va_start(ap, fmt);
    n = vasprintf(&s, fmt, ap);
    va_end(ap);
    if (n < 0 || !(t->buf = realloc(t->buf, t->len + (size_t)n + 1))) {
        t->oom = 1;
        return;
    }
    memcpy(t->buf + t->len, s, (size_t)n + 1);
    t->len += (size_t)n;
    t->cap = t->len + 1;
    free(s);
}

/* A lighting source: 0 the material (1, folded into the light), 1 vertex diffuse, 2 vertex specular. */
static const char *ref_light_source(unsigned code, const char *material)
{
    return code == 1 ? "dif.rgb" : code == 2 ? "spe.rgb" : material;
}

static void ref_fixed_features(XlText *t, const XlFixedState *fs)
{
    unsigned colmat = (fs->light >> 8) & 0xFF, mask = fs->light >> 16;
    int lit = (fs->light & XL_FX_LIGHT) != 0, need_normal = lit, need_eye = lit, need_reflect = 0, need_unit = 0;
    for (int s = 0; s < 4; s++)
        for (int c = 0; c < 4; c++) {
            unsigned g = xl_fixed_texgen(fs, s, c);
            need_eye |= g == XL_GEN_EYE || g == XL_GEN_SPHERE || g == XL_GEN_REFLECT;
            need_normal |= g == XL_GEN_SPHERE || g == XL_GEN_NORMAL || g == XL_GEN_REFLECT;
            need_reflect |= g == XL_GEN_SPHERE || g == XL_GEN_REFLECT;
            need_unit |= g == XL_GEN_SPHERE || g == XL_GEN_NORMAL || g == XL_GEN_REFLECT;
        }
    ref_add(t, "static void xl_fixed_vertex(float4 p, float4 nrm, float4 dif, float4 spe, thread float4 &col, thread float4 *tc,\n"
           "                        constant XlFixedParams &F) {\n");
    if (need_eye)
        ref_add(t, "    float4 e = float4(dot(F.mv[0], p), dot(F.mv[1], p), dot(F.mv[2], p), "
               "dot(F.mv[3], p));\n");
    if (need_normal) {
        ref_add(t, "    float3 n = float3(dot(F.nm[0].xyz, nrm.xyz), dot(F.nm[1].xyz, nrm.xyz), "
               "dot(F.nm[2].xyz, nrm.xyz));\n");
        if (fs->light & XL_FX_NORMALIZE)
            ref_add(t, "    n = xl_unit(n);\n");
    }
    if (need_unit)
        ref_add(t, "    float3 nu = xl_unit(n);\n");
    if (need_reflect)
        ref_add(t, "    float3 u = xl_unit(e.xyz);\n"
               "    float3 rf = u - 2.0 * dot(nu, u) * nu;\n"
               "    float sm = 2.0 * sqrt(rf.x * rf.x + rf.y * rf.y + (rf.z + 1.0) * (rf.z + 1.0));\n"
               "    float2 sph = sm > 0.0 ? rf.xy / sm + 0.5 : float2(0.5);\n");
    if (lit) {
        unsigned em = colmat & 3, am = (colmat >> 2) & 3;
        if (em && am)
            ref_add(t, "    float3 lc = %s + %s * F.emission.rgb;\n", ref_light_source(em, ""), ref_light_source(am, ""));
        else if (em || am)
            ref_add(t, "    float3 lc = F.scene.rgb + %s * F.emission.rgb;\n", ref_light_source(em | am, ""));
        else
            ref_add(t, "    float3 lc = F.scene.rgb;\n");
        ref_add(t, "    float3 ep = e.w != 0.0 ? e.xyz / e.w : e.xyz;\n");
        for (int l = 0; l < 8; l++) {
            unsigned kind = (mask >> (2 * l)) & 3;
            if (!kind)
                continue;
            ref_add(t, "    {   // light %d (%s)\n", l, kind == 1 ? "infinite" : kind == 2 ? "local" : "spot, as local");
            if (kind == 1) {
                ref_add(t, "        float3 L = F.light[%d].dir.xyz;\n        float att = 1.0;\n", l);
            } else {
                ref_add(t, "        float3 v = F.light[%d].pos.xyz - ep;\n"
                       "        float d = length(v);\n"
                       "        float3 L = d > 1e-8 ? v / d : v;\n"
                       "        float k = F.light[%d].att.x + F.light[%d].att.y * d + F.light[%d].att.z * d * d;\n"
                       "        float att = k > 1e-8 ? 1.0 / k : 1.0;\n"
                       "        if (F.light[%d].pos.w > 0.0 && d > F.light[%d].pos.w) att = 0.0;\n",
                    l, l, l, l, l, l);
            }
            ref_add(t, "        lc += att * (F.light[%d].amb.rgb * %s + F.light[%d].dif.rgb * %s * max(dot(n, L), 0.0));\n",
                l, ref_light_source((colmat >> 2) & 3, "1.0"), l, ref_light_source((colmat >> 4) & 3, "1.0"));
            ref_add(t, "    }\n");
        }
        ref_add(t, "    col = saturate(float4(lc, %s));\n",
            ((colmat >> 4) & 3) == 1 ? "dif.a" : ((colmat >> 4) & 3) == 2 ? "spe.a" : "F.scene.a");
    }
    for (int s = 0; s < 4; s++) {
        static const char comp[4] = { 'x', 'y', 'z', 'w' };
        int any = (fs->matrix >> s) & 1;
        for (int c = 0; c < 4; c++)
            any |= xl_fixed_texgen(fs, s, c) != XL_GEN_PASS;
        if (!any)
            continue;
        ref_add(t, "    {   float4 q = tc[%d];\n", s);
        for (int c = 0; c < 4; c++) {
            switch (xl_fixed_texgen(fs, s, c)) {
            case XL_GEN_EYE: ref_add(t, "        q.%c = dot(F.plane[%d], e);\n", comp[c], 4 * s + c); break;
            case XL_GEN_OBJECT: ref_add(t, "        q.%c = dot(F.plane[%d], p);\n", comp[c], 4 * s + c); break;
            case XL_GEN_SPHERE:
                if (c < 2)
                    ref_add(t, "        q.%c = sph.%c;\n", comp[c], comp[c]);
                break;
            case XL_GEN_NORMAL: ref_add(t, "        q.%c = %s;\n", comp[c], c < 3 ? (c == 0 ? "nu.x" : c == 1 ? "nu.y" : "nu.z") : "1.0"); break;
            case XL_GEN_REFLECT: ref_add(t, "        q.%c = %s;\n", comp[c], c < 3 ? (c == 0 ? "rf.x" : c == 1 ? "rf.y" : "rf.z") : "1.0"); break;
            default: break;
            }
        }
        if ((fs->matrix >> s) & 1)
            ref_add(t, "        q = float4(dot(F.tm[%d], q), dot(F.tm[%d], q), dot(F.tm[%d], q), dot(F.tm[%d], q));\n",
                4 * s, 4 * s + 1, 4 * s + 2, 4 * s + 3);
        ref_add(t, "        tc[%d] = q;\n        }\n", s);
    }
    ref_add(t, "    (void)nrm; (void)dif; (void)spe; (void)col;\n}\n");
}

/* The fixed-function / pre-transformed fog line (o.fogv), and the extra vertex argument. */
static const char *ref_fog_line(unsigned var)
{
    return (var & XL_VAR_FOG) ? "    o.fogv = xl_fog(xl_fog_coord(in.a0, in.a4, in.a5, P.target.w == 1.0, G), G);\n"
                              : "    o.fogv = 0.0;\n";
}

static const char *ref_fog_arg(unsigned var)
{
    return (var & XL_VAR_FOG) ? ",\n                             constant XlFogParams &G [[buffer(19)]]" : "";
}

/* The old shader's text for a state; the helpers both share (`common`, the text before the fixed-function part) come
 * from the shader under test: the golden digest of the vertex programs covers them. */
static int ref_emit_fixed_vertex(XlText *out, const char *common, size_t common_len, const XlFixedState *fs, unsigned var)
{
    ref_add(out, "%.*s", (int)common_len, common);
    if (!(fs->light | fs->texgen[0] | fs->texgen[1] | fs->matrix)) {
        ref_add(out,
            "vertex XlVertexOut xl_vertex(XlAttrs in [[stage_in]], constant XlVertexParams &P [[buffer(16)]]%s) {\n"
            "    XlVertexOut o;\n"
            "    float3 s; float w;\n"
            "    if (P.target.w == 1.0) xl_screen_fixed(in.a0, P, s, w);\n"
            "    else xl_screen_pre(in.a0, s, w);\n"
            "    o.col0 = saturate(in.a3); o.col1 = saturate(in.a4);\n"
            "    o.tc0 = in.a9; o.tc1 = in.a10; o.tc2 = in.a11; o.tc3 = in.a12;\n"
            "%s"
            "    xl_finish(o, s, w, P);\n"
            "    return o;\n"
            "}\n", ref_fog_arg(var), ref_fog_line(var));
        return !out->oom;
    }
    ref_add(out,
        "struct XlLightParams { float4 amb, dif, spec, pos, dir, att, spot, spot_dir; };\n"
        "struct XlFixedParams {\n"
        "    float4 mv[4]; float4 nm[4]; float4 scene; float4 emission; XlLightParams light[8]; float4 plane[16];\n"
        "    float4 tm[16];\n"
        "};\n"
        "static float3 xl_unit(float3 v) { float l = length(v); return l > 1e-20 ? v / l : v; }\n");
    ref_fixed_features(out, fs);
    ref_add(out,
        "vertex XlVertexOut xl_vertex(XlAttrs in [[stage_in]], constant XlVertexParams &P [[buffer(16)]],\n"
        "                             constant XlFixedParams &F [[buffer(18)]]%s) {\n"
        "    XlVertexOut o;\n"
        "    float3 s; float w;\n"
        "    if (P.target.w == 1.0) xl_screen_fixed(in.a0, P, s, w);\n"
        "    else xl_screen_pre(in.a0, s, w);\n"
        "    o.col0 = saturate(in.a3); o.col1 = saturate(in.a4);\n"
        "    o.tc0 = in.a9; o.tc1 = in.a10; o.tc2 = in.a11; o.tc3 = in.a12;\n"
        "    if (P.target.w == 1.0) {\n"
        "        float4 tc[4] = { in.a9, in.a10, in.a11, in.a12 };\n"
        "        xl_fixed_vertex(in.a0, in.a2, in.a3, in.a4, o.col0, tc, F);\n"
        "        o.tc0 = tc[0]; o.tc1 = tc[1]; o.tc2 = tc[2]; o.tc3 = tc[3];\n"
        "    }\n"
        "%s"
        "    xl_finish(o, s, w, P);\n"
        "    return o;\n"
        "}\n", ref_fog_arg(var), ref_fog_line(var));
    return !out->oom;
}

#endif
