/*
 * nv2a_post.m -- the picture effects of the Metal renderer (see nv2a_post.h).
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 sanyokkua and contributors
 *
 * Gamma, FXAA, saturation, warmth, sharpening, HDR, bloom, ambient occlusion with the scene detection and fade,
 * render scale and square pixels, mip level choice and sampler policy, the
 * present area, the FPS counter and present pacing. Written from a behaviour
 * description (formulas, constants, order of passes; docs/PORTING.md) and the
 * public FXAA 3.11 algorithm.
 *
 * Cost: every effect has its own switch. With gamma Original, FXAA off and
 * Effects Off, the present is the renderer's plain copy and no effect pass,
 * copy or texture exists. All pipelines are built in nv2a_post_init.
 *
 * Failure policy: if the effects' shaders do not compile, the effects switch
 * themselves off (one log line each) and the renderer carries on with the plain
 * copy; nothing here can stop the game from drawing.
 */
#import <AppKit/AppKit.h>
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <QuartzCore/QuartzCore.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "mtl_util.h"
#include "nv2a_post.h"
#include "picture_colour.h"
#include "../kernel/video_gamma.h"

/* Renderer and game owned values (weak definitions live in mtl_render.m). */
extern volatile int nv2a_vk_scale_pct, nv2a_vk_fxaa, nv2a_vk_aniso, nv2a_vk_square;
extern volatile int nv2a_mtl_fps_overlay;
extern int xbox_video_widescreen(void);
extern double xbox_video_shown_aspect(void);
extern long long xbox_vblank_period_us(void);
extern long long xbox_vblank_next_us(void);
extern void xbox_vblank_nudge(long long us);

#define PLOG(...) fprintf(stderr, "  [MTL] " __VA_ARGS__)

/* ======================================================================
 * Shaders
 * ====================================================================== */

#define MSL(...) #__VA_ARGS__

/* Every effect pass draws the renderer's 4-vertex strip over the viewport. Vertex
 * buffer 0 holds the uv rectangle (u0, v0, u1, v1); uv (0,0) is the top left.
 * All passes sample through the host's bilinear clamp sampler at slot 0. */
static const char *const kFxMsl = MSL(
constant bool fx_extra [[function_constant(0)]];   /* false: the picture as it always was, not one pixel changed */

/* The rows beyond gamma (FxLook in C); 1, 0, 0, 0 leaves the picture alone. headroom: 0 without HDR, else 1 or more. */
struct FxLook { float saturation, warmth, sharpening, headroom; };

struct FxV { float4 pos [[position]]; float2 uv; };

/* Per-run constants of the scene passes (FxParams in C). */
struct FxParams {
    float4 view;        /* near, far, scene width, scene height (stored pixels) */
    float4 ambient;     /* strength, radius, fade distance, debug (1: show the occlusion term) */
    float4 mixing;      /* bloom amount, fade-in k, blur step x, blur step y (uv) */
};

/* Strip corner n: bit 0 picks the right column, bit 1 the bottom row. */
vertex FxV fx_quad(uint corner_id [[vertex_id]], constant float4& rect [[buffer(0)]]) {
    bool2 far_side = bool2((corner_id & 1u) != 0u, (corner_id & 2u) != 0u);
    FxV o;
    o.pos = float4(far_side.x ? 1.0 : -1.0, far_side.y ? -1.0 : 1.0, 0.0, 1.0);
    o.uv = select(rect.xy, rect.zw, far_side);
    return o;
}

static float fx_luma(float3 c) { return dot(c, float3(0.299, 0.587, 0.114)); }

/* G = (exponent, tint r, g, b); (1, 1, 1, 1) leaves the colour alone. */
static float3 fx_curve(float3 c, float4 G) {
    bool identity = G.x == 1.0 && all(G.yzw == 1.0);
    return identity ? c : pow(max(c, 0.0), float3(G.x)) * G.yzw;
}

/* The title's scan-out ramp (kernel/video_gamma.h), one entry per 8-bit level, read between entries; then the look. */
static float3 fx_out(float3 c, float4 G, constant uchar4 *R) {
    float3 x = clamp(c, 0.0, 1.0) * 255.0, lo = floor(x);
    uint3 i = uint3(lo), j = min(i + 1u, uint3(255u));
    float3 a = float3(R[i.r].r, R[i.g].g, R[i.b].b), b = float3(R[j.r].r, R[j.g].g, R[j.b].b);
    return fx_curve(mix(a, b, x - lo) / 255.0, G);
}

/* The last step of both present shaders. c: the colour found at uv; dot_size: how far away the dot beside it is. */
static float3 fx_final(float3 c, float2 uv, float2 dot_size, texture2d<float> src, sampler filt,
                       float4 G, constant uchar4 *R, constant FxLook& L) {
    if (!fx_extra)
        return fx_out(c, G, R);
    if (L.sharpening > 0.0)
        c = picture_sharpened(c, src.sample(filt, uv - float2(dot_size.x, 0.0)).rgb,
                              src.sample(filt, uv + float2(dot_size.x, 0.0)).rgb,
                              src.sample(filt, uv - float2(0.0, dot_size.y)).rgb,
                              src.sample(filt, uv + float2(0.0, dot_size.y)).rgb, L.sharpening);
    c = fx_curve(picture_warmed(fx_out(c, float4(1.0), R), L.warmth), G);
    if (L.saturation != 1.0)
        c = picture_saturated(c, L.saturation);
    return L.headroom > 0.0 ? picture_highlights(c, L.headroom) : c;
}

/* The dot beside this one: the picture's own, or the window's where those are larger (uv per window pixel). */
static float2 fx_dot_size(float2 uv, texture2d<float> src) {
    return max(1.0 / float2(src.get_width(), src.get_height()), float2(abs(dfdx(uv.x)), abs(dfdy(uv.y))));
}

/* ---- present: the title's ramp and the look ---- */
fragment float4 fx_grade(FxV in [[stage_in]], texture2d<float> src [[texture(0)]],
                         sampler filt [[sampler(0)]], constant float4& G [[buffer(0)]],
                         constant uchar4 *R [[buffer(1)]], constant FxLook& L [[buffer(2)]]) {
    float2 dot_size = fx_extra ? fx_dot_size(in.uv, src) : float2(0.0);
    float4 texel_rgba = src.sample(filt, in.uv);
    return float4(fx_final(texel_rgba.rgb, in.uv, dot_size, src, filt, G, R, L), texel_rgba.a);
}

/* ---- present: FXAA 3.11 (quality path) in the source's texels, then gamma ---- */
fragment float4 fx_smooth_edges(FxV in [[stage_in]], texture2d<float> src [[texture(0)]],
                                sampler filt [[sampler(0)]], constant float4& G [[buffer(0)]],
                                constant uchar4 *R [[buffer(1)]], constant FxLook& L [[buffer(2)]]) {
    float2 dot_size = fx_extra ? fx_dot_size(in.uv, src) : float2(0.0);
    const float advance[7] = { 1.0, 1.0, 1.5, 2.0, 2.0, 4.0, 8.0 };
    float2 uv = in.uv;
    float2 texel = 1.0 / float2(src.get_width(), src.get_height());
    float3 rgb = src.sample(filt, uv).rgb;
    float mid = fx_luma(rgb);
    /* side: x up, y down, z left, w right */
    float4 side = float4(fx_luma(src.sample(filt, uv, int2(0, -1)).rgb),
                         fx_luma(src.sample(filt, uv, int2(0, 1)).rgb),
                         fx_luma(src.sample(filt, uv, int2(-1, 0)).rgb),
                         fx_luma(src.sample(filt, uv, int2(1, 0)).rgb));
    float hi = max(mid, max(max(side.x, side.y), max(side.z, side.w)));
    float lo = min(mid, min(min(side.x, side.y), min(side.z, side.w)));
    float contrast = hi - lo;
    if (contrast < max(0.0312, 0.125 * hi))
        return float4(fx_final(rgb, uv, dot_size, src, filt, G, R, L), 1.0);          /* flat area: no edge to smooth */

    /* corner: x up-left, y up-right, z down-left, w down-right */
    float4 corner = float4(fx_luma(src.sample(filt, uv, int2(-1, -1)).rgb),
                           fx_luma(src.sample(filt, uv, int2(1, -1)).rgb),
                           fx_luma(src.sample(filt, uv, int2(-1, 1)).rgb),
                           fx_luma(src.sample(filt, uv, int2(1, 1)).rgb));
    float vert_pair = side.x + side.y, horz_pair = side.z + side.w;
    float west = corner.x + corner.z, east = corner.y + corner.w;
    float north = corner.x + corner.y, south = corner.z + corner.w;
    float across_rows = abs(west - 2.0 * side.z) + 2.0 * abs(vert_pair - 2.0 * mid)
                      + abs(east - 2.0 * side.w);
    float across_cols = abs(north - 2.0 * side.x) + 2.0 * abs(horz_pair - 2.0 * mid)
                      + abs(south - 2.0 * side.y);
    bool horizontal = across_rows >= across_cols;
    /* the two neighbours across the edge: before (up / left) and after (down / right) */
    float before = horizontal ? side.x : side.z, after = horizontal ? side.y : side.w;
    float rise_before = before - mid, rise_after = after - mid;
    bool toward_before = abs(rise_before) >= abs(rise_after);
    float limit = 0.25 * max(abs(rise_before), abs(rise_after));
    float step = horizontal ? texel.y : texel.x;
    float edge_luma = 0.5 * ((toward_before ? before : after) + mid);
    if (toward_before)
        step = -step;
    float2 normal = horizontal ? float2(0.0, 1.0) : float2(1.0, 0.0);
    float2 along = horizontal ? float2(texel.x, 0.0) : float2(0.0, texel.y);
    float2 start = uv + normal * (step * 0.5);

    /* walk both ways along the edge until its luma leaves the edge's average */
    float2 back = start - along, fwd = start + along;
    float back_d = 0.0, fwd_d = 0.0;
    bool back_end = false, fwd_end = false;
    for (int i = 0; i < 7 && !(back_end && fwd_end); i++) {
        if (!back_end) {
            back_d = fx_luma(src.sample(filt, back).rgb) - edge_luma;
            back_end = abs(back_d) >= limit;
        }
        if (!fwd_end) {
            fwd_d = fx_luma(src.sample(filt, fwd).rgb) - edge_luma;
            fwd_end = abs(fwd_d) >= limit;
        }
        if (!back_end) back -= along * advance[i];
        if (!fwd_end) fwd += along * advance[i];
    }
    float dist_back = horizontal ? uv.x - back.x : uv.y - back.y;
    float dist_fwd = horizontal ? fwd.x - uv.x : fwd.y - uv.y;
    bool back_nearer = dist_back < dist_fwd;
    float end_delta = back_nearer ? back_d : fwd_d;
    float span_shift = 0.5 - min(dist_back, dist_fwd) / (dist_back + dist_fwd);
    if ((end_delta < 0.0) == (mid < edge_luma))
        span_shift = 0.0;

    float neighbourhood = (2.0 * (vert_pair + horz_pair) + west + east) / 12.0;
    float blend = saturate(abs(neighbourhood - mid) / contrast);
    float smooth_blend = (3.0 - 2.0 * blend) * blend * blend;
    float shift = max(span_shift, smooth_blend * smooth_blend * 0.75);
    float2 moved_uv = uv + normal * (shift * step);
    float3 moved = src.sample(filt, moved_uv).rgb;
    return float4(fx_final(moved, moved_uv, dot_size, src, filt, G, R, L), 1.0);
}

/* ---- bloom: bright parts at quarter size, four taps two full-size pixels away ---- */
fragment float4 fx_glow_pick(FxV in [[stage_in]], texture2d<float> src [[texture(0)]],
                             sampler filt [[sampler(0)]], constant FxParams& P [[buffer(0)]]) {
    float2 reach = 2.0 / P.view.zw;
    float3 sum = float3(0.0);
    for (int tap = 0; tap < 4; tap++) {
        float2 dir = float2((tap & 1) != 0 ? 1.0 : -1.0, (tap & 2) != 0 ? 1.0 : -1.0);
        float3 c = src.sample(filt, in.uv + dir * reach).rgb;
        float top = max(c.r, max(c.g, c.b)), bottom = min(c.r, min(c.g, c.b));
        float chroma = top > 0.0 ? (top - bottom) / top : 0.0;
        float knee = 0.78 + (0.6 - 0.78) * chroma;   /* saturated colours start glowing earlier */
        sum += c * saturate((top - knee) / (1.0 - knee));
    }
    return float4(sum * 0.25, 1.0);
}

/* ---- bloom: one direction (P.mixing.zw) of the 9-tap Gaussian ---- */
fragment float4 fx_glow_spread(FxV in [[stage_in]], texture2d<float> src [[texture(0)]],
                               sampler filt [[sampler(0)]], constant FxParams& P [[buffer(0)]]) {
    const float gauss[5] = { 0.227027, 0.1945946, 0.1216216, 0.054054, 0.016216 };
    float2 stride = P.mixing.zw;
    float3 total = src.sample(filt, in.uv).rgb * gauss[0];
    for (int k = 1; k < 5; k++) {
        float2 off = stride * float(k);
        total += (src.sample(filt, in.uv + off).rgb + src.sample(filt, in.uv - off).rgb) * gauss[k];
    }
    return float4(total, 1.0);
}

/* ---- ambient occlusion ---- */
static float fx_depth_at(depth2d<float, access::read> d, int2 p) {
    int2 last = int2(d.get_width(), d.get_height()) - 1;
    return d.read(uint2(clamp(p, int2(0), last)));
}
/* stored depth (D3D perspective, 0..1) -> distance; nf = near, far. A negative near: W-buffer depth, already
 * linear, and -near is the distance of depth 1 */
static float fx_distance(depth2d<float, access::read> d, int2 p, float2 nf) {
    if (nf.x < 0.0)
        return fx_depth_at(d, p) * -nf.x;
    return nf.x / max(1.0 - fx_depth_at(d, p) * (1.0 - nf.x / nf.y), 1e-6);
}

constant uchar fx_dither[16] = { 0, 8, 2, 10, 12, 4, 14, 6, 3, 11, 1, 9, 15, 7, 13, 5 };

fragment float fx_occlusion(FxV in [[stage_in]], depth2d<float, access::read> dep [[texture(0)]],
                            constant FxParams& P [[buffer(0)]]) {
    float2 full = P.view.zw;
    float2 half_size = max(floor(full * 0.5), 1.0);
    int2 c = int2((in.pos.xy / half_size) * full);      /* the full-size texel under this pixel */
    if (fx_depth_at(dep, c) >= 0.99999)
        return 1.0;                                     /* sky */
    float2 nf = P.view.xy;
    float z = fx_distance(dep, c, nf);
    float2 back = float2(z - fx_distance(dep, c - int2(1, 0), nf), z - fx_distance(dep, c - int2(0, 1), nf));
    float2 fwd = float2(fx_distance(dep, c + int2(1, 0), nf) - z, fx_distance(dep, c + int2(0, 1), nf) - z);
    float2 slope = select(fwd, back, abs(back) < abs(fwd));   /* the flatter side */
    float radius = P.ambient.y, fade_far = P.ambient.z;
    float reach = clamp(radius * full.y / z, 3.0, 0.06 * full.y);
    if (z > fade_far)
        return 1.0;
    uint2 cell = uint2(in.pos.xy) & 3u;
    float spin = (float(fx_dither[cell.y * 4 + cell.x]) + 0.5) / 16.0 * 6.2832;
    float bias = 0.004 * z + 0.02, falloff = 2.0 * radius, hidden = 0.0;
    for (int i = 0; i < 12; i++) {
        float a = spin + float(i) * 2.39996;              /* golden angle spiral */
        float2 o = float2(cos(a), sin(a)) * reach * sqrt((float(i) + 0.5) / 12.0);
        float behind = (z + o.x * slope.x + o.y * slope.y) - fx_distance(dep, c + int2(o), nf);
        hidden += (behind >= bias ? 1.0 : 0.0) * saturate(1.0 - (behind - bias) / falloff);
    }
    float fade = 1.0 - smoothstep(0.5 * fade_far, fade_far, z);
    return saturate(1.0 - P.ambient.x * fade * hidden / 12.0);
}

/* 4x4 average of the raw term, weighted by depth likeness (keeps edges) */
fragment float fx_occlusion_smooth(FxV in [[stage_in]], depth2d<float, access::read> dep [[texture(0)]],
                                   texture2d<float, access::read> raw [[texture(1)]],
                                   constant FxParams& P [[buffer(0)]]) {
    int2 here = int2(in.pos.xy);
    int2 last = int2(raw.get_width(), raw.get_height()) - 1;
    float centre_z = fx_distance(dep, 2 * here + 1, P.view.xy);
    float tolerance = 0.05 * centre_z + 0.1, weighted = 0.0, weight_total = 0.0;
    for (int dy = -2; dy < 2; dy++)
        for (int dx = -2; dx < 2; dx++) {
            int2 at = clamp(here + int2(dx, dy), int2(0), last);
            float likeness = saturate(1.0 - abs(fx_distance(dep, 2 * at + 1, P.view.xy) - centre_z) / tolerance);
            weighted += raw.read(uint2(at)).r * likeness;
            weight_total += likeness;
        }
    return weight_total > 0.0 ? weighted / weight_total : 1.0;
}

/* ---- composite into the scene surface ---- */
fragment float4 fx_merge(FxV in [[stage_in]], texture2d<float> scene [[texture(0)]],
                         texture2d<float> ambient_map [[texture(1)]], texture2d<float> glow [[texture(2)]],
                         sampler filt [[sampler(0)]], constant FxParams& P [[buffer(0)]]) {
    float4 base = scene.sample(filt, in.uv);
    float term = ambient_map.sample(filt, in.uv).r;
    if (P.ambient.w > 0.5)
        return float4(term, term, term, base.a);          /* debug view: the occlusion term */
    float k = P.mixing.y;
    float lit = smoothstep(0.55, 0.9, fx_luma(base.rgb));   /* lit and emissive pixels stay as they are */
    float shade = 1.0 + (term - 1.0) * k * (1.0 - lit);
    return float4(base.rgb * shade + glow.sample(filt, in.uv).rgb * P.mixing.x * k, base.a);
}
);

/* FPS counter pipeline: its own library, so it does not depend on the effects source. */
static const char *const kCounterMsl =
"#include <metal_stdlib>\nusing namespace metal;\n"
MSL(
/* ---- FPS counter: solid rectangles (x, y, w, h) in drawable pixels; buffer 1 = drawable size ---- */
struct SolidOut { float4 pos [[position]]; };
vertex SolidOut solid_vs(uint corner_id [[vertex_id]], constant float4& r [[buffer(0)]],
                         constant float2& vp [[buffer(1)]]) {
    float2 unit = float2((corner_id & 1u) != 0u ? 1.0 : 0.0, (corner_id & 2u) != 0u ? 1.0 : 0.0);
    float2 px = r.xy + unit * r.zw;
    SolidOut o;
    o.pos = float4(px.x / vp.x * 2.0 - 1.0, 1.0 - px.y / vp.y * 2.0, 0.0, 1.0);
    return o;
}
fragment float4 solid_fs(SolidOut in [[stage_in]], constant float4& col [[buffer(0)]]) {
    return col;
}
);

/* ======================================================================
 * State
 * ====================================================================== */

typedef struct { float view[4], ambient[4], mixing[4]; } FxParams;   /* FxParams in kFxMsl */
typedef struct { float saturation, warmth, sharpening, headroom; } FxLook;   /* FxLook in kFxMsl */

static NvPostHost s_host;
static int s_inited;

/* Pipelines, all built by nv2a_post_init. */
static struct {
    id<MTLRenderPipelineState> grade, edges;                    /* present, BGRA8 */
    id<MTLRenderPipelineState> look_grade, look_edges;          /* the same with the rows of FxLook, BGRA8 */
    id<MTLRenderPipelineState> hdr_grade, hdr_edges, hdr_solid; /* the same for the HDR drawable, RGBA16F */
    id<MTLRenderPipelineState> glow_pick, glow_spread;          /* RGBA16F */
    id<MTLRenderPipelineState> occlusion, occlusion_smooth;     /* R8 */
    id<MTLRenderPipelineState> merge;                           /* BGRA8 */
    id<MTLRenderPipelineState> solid;                           /* FPS counter */
    int present_ok, look_ok, hdr_ok, scene_ok;
} s_pipe;

/* Settings: RECOMP_GAMMA, RECOMP_SATURATION, RECOMP_WARMTH, RECOMP_SHARPENING, RECOMP_AO, RECOMP_BLOOM, RECOMP_POST_DEBUG, RECOMP_AO_NEAR/FAR/FADE/WFAR. */
static struct {
    int stale;
    float curve[4];                     /* exponent, tint r g b */
    FxLook look;                        /* headroom is not a setting: s_hdr */
    int occlusion, debug;
    float bloom;
    float near_z, far_z, fade_far;
    float w_far;                        /* W-buffer depth: the distance of stored depth 1 */
} s_cfg = { 1, { 1, 1, 1, 1 }, { 1, 0, 0, 0 }, 0, 0, 0.35f, 0.5f, 10000.0f, 60.0f, 480.0f };

/* The surface that depth-tested draws voted for as this frame's 3D scene. */
typedef struct {
    int valid;
    NvPostSurf surf;
    NvPostDepth depth;
    uint32_t votes;
} SceneVote;

/* Scene detection (one run a frame, on the main 3D surface) and the fade-in. */
static struct {
    SceneVote vote;
    int done;                           /* the effects ran this frame */
    int warm;                           /* they ran recently: fewer votes are enough */
    uint32_t idle_flips;                /* flips without a run while warm */
    float fade;                         /* k: 0 -> 1 in 20 frames */
    uint32_t last_shown_w;              /* stored width of the surface presented at the previous flip */
    uint32_t flip_count, run_count;     /* for the 600-frame log line */
} s_detect;

/* Work textures, made again only when the scene size changes. */
static struct {
    id<MTLTexture> copy;                /* BGRA8, full size */
    id<MTLTexture> occ_raw, occ_soft;   /* R8, half size */
    id<MTLTexture> glow_a, glow_b;      /* RGBA16F, quarter size */
} s_work;

/* ======================================================================
 * Settings
 * ====================================================================== */

void nv2a_post_reload(void) { s_cfg.stale = 1; }

static void env_float(const char *name, float *v)
{
    const char *e = getenv(name);
    if (e && *e)
        *v = (float)strtod(e, NULL);
}

/* A whole number from lo to hi (a settings row's value); unset or no number: dflt */
static float env_step(const char *name, long lo, long hi, long dflt)
{
    const char *e = getenv(name);
    char *end;
    long v = e && *e ? strtol(e, &end, 10) : dflt;
    if (e && *e && *end)
        v = dflt;
    return (float)(v < lo ? lo : v > hi ? hi : v);
}

static int env_is_one(const char *name)
{
    const char *e = getenv(name);
    return e && e[0] == '1';
}

static void load_settings(void)
{
    static const struct { const char *name; float curve[4]; } looks[] = {
        { "original", { 1.0f, 1.0f, 1.0f, 1.0f } },
        { "modern", { 2.2f / 2.5f, 1.0f, 1.0f, 1.0f } },        /* brighter */
        { "warm", { 2.5f / 2.2f, 1.0f, 0.97f, 0.90f } },
    };
    const char *gamma_env = getenv("RECOMP_GAMMA"), *bloom_env = getenv("RECOMP_BLOOM");
    float amount = bloom_env ? (float)strtod(bloom_env, NULL) : 0.0f;   /* unset: no glow, the original look */
    size_t look = 0;                    /* unset or unknown: original */

    for (size_t i = 1; gamma_env && i < sizeof looks / sizeof looks[0]; i++)
        if (!strcmp(gamma_env, looks[i].name))
            look = i;
    s_cfg.stale = 0;
    memcpy(s_cfg.curve, looks[look].curve, sizeof s_cfg.curve);
    s_cfg.look.saturation = env_step("RECOMP_SATURATION", 0, 200, 100) / 100.0f;
    s_cfg.look.warmth = env_step("RECOMP_WARMTH", -100, 100, 0) / 100.0f;
    s_cfg.look.sharpening = env_step("RECOMP_SHARPENING", 0, 100, 0) / 100.0f;
    s_cfg.occlusion = env_is_one("RECOMP_AO");
    s_cfg.bloom = amount < 0.0f ? 0.0f : amount > 1.0f ? 1.0f : amount;
    s_cfg.debug = env_is_one("RECOMP_POST_DEBUG");
    env_float("RECOMP_AO_NEAR", &s_cfg.near_z);
    env_float("RECOMP_AO_FAR", &s_cfg.far_z);
    env_float("RECOMP_AO_FADE", &s_cfg.fade_far);
    env_float("RECOMP_AO_WFAR", &s_cfg.w_far);
    if (!(s_cfg.w_far > 0.0f))
        s_cfg.w_far = 480.0f;
    fprintf(stderr, "[post] gamma %s, ambient occlusion %s, bloom %.2f%s\n", looks[look].name,
            s_cfg.occlusion ? "on" : "off", s_cfg.bloom, s_cfg.debug ? " (debug: occlusion only)" : "");
    if (s_cfg.look.saturation != 1.0f || s_cfg.look.warmth != 0.0f || s_cfg.look.sharpening != 0.0f)
        fprintf(stderr, "[post] saturation %.2f, warmth %+.2f, sharpening %.2f\n", s_cfg.look.saturation, s_cfg.look.warmth,
                s_cfg.look.sharpening);
}

static int curve_is_identity(void)
{
    for (int i = 0; i < 4; i++)
        if (s_cfg.curve[i] != 1.0f)
            return 0;
    return 1;
}

static int look_is_original(void)
{
    return s_cfg.look.saturation == 1.0f && s_cfg.look.warmth == 0.0f && s_cfg.look.sharpening == 0.0f;
}

static int scene_effects_wanted(void) { return s_cfg.occlusion || s_cfg.bloom > 0.0f; }

/* ======================================================================
 * Setup
 * ====================================================================== */

static id<MTLRenderPipelineState> build_pipe_of(id<MTLLibrary> lib, const char *label, const char *vfn,
                                                 id<MTLFunction> fragment, MTLPixelFormat fmt)
{
    MTLRenderPipelineDescriptor *d = [MTLRenderPipelineDescriptor new];
    NSError *err = nil;
    id<MTLRenderPipelineState> p = nil;
    d.vertexFunction = [lib newFunctionWithName:@(vfn)];
    d.fragmentFunction = fragment;
    d.colorAttachments[0].pixelFormat = fmt;
    if (d.vertexFunction && d.fragmentFunction)
        p = [s_host.dev newRenderPipelineStateWithDescriptor:d error:&err];
    if (!p)
        PLOG("post pipeline %s: %s\n", label, err ? err.localizedDescription.UTF8String : "function missing");
    return p;
}

static id<MTLRenderPipelineState> build_pipe(id<MTLLibrary> lib, const char *label, const char *vfn,
                                              const char *ffn, MTLPixelFormat fmt)
{
    return build_pipe_of(lib, label, vfn, [lib newFunctionWithName:@(ffn)], fmt);
}

/* A present shader; extra: its fx_extra. */
static id<MTLRenderPipelineState> build_present_pipe(id<MTLLibrary> lib, const char *label, const char *ffn,
                                                      MTLPixelFormat fmt, bool extra)
{
    MTLFunctionConstantValues *set = [MTLFunctionConstantValues new];
    [set setConstantValue:&extra type:MTLDataTypeBool atIndex:0];
    return build_pipe_of(lib, label, "fx_quad", [lib newFunctionWithName:@(ffn) constantValues:set error:NULL], fmt);
}

static id<MTLLibrary> build_lib(const char *src, const char *label)
{
    NSError *err = nil;
    id<MTLLibrary> lib = [s_host.dev newLibraryWithSource:@(src) options:s_host.copts error:&err];
    if (!lib)
        PLOG("%s shaders: %s\n", label, err.localizedDescription.UTF8String);
    return lib;
}

void nv2a_post_init(const NvPostHost *h)
{
    id<MTLLibrary> lib;
    s_host = *h;
    /* RECOMP_FPS_COUNTER=1 turns the counter on once, at start (not at the first drawable); Cmd+Option+F and the
     * overlay row can still turn it off (the switch is the shared global, not a separate force) */
    if (mu_fps_counter_env(getenv("RECOMP_FPS_COUNTER")))
        nv2a_mtl_fps_overlay = 1;
    s_inited = 1;
    load_settings();

    if ((lib = build_lib(kCounterMsl, "counter")))
        s_pipe.solid = build_pipe(lib, "counter", "solid_vs", "solid_fs", MTLPixelFormatBGRA8Unorm);

    if (!(lib = build_lib([NSString stringWithFormat:@"#include <metal_stdlib>\nusing namespace metal;\n%s%s",
                                                     kPictureColourMsl, kFxMsl].UTF8String, "post")))
        return;                         /* effects stay off; the present copies plain */
    s_pipe.grade = build_present_pipe(lib, "gamma", "fx_grade", MTLPixelFormatBGRA8Unorm, false);
    s_pipe.edges = build_present_pipe(lib, "fxaa", "fx_smooth_edges", MTLPixelFormatBGRA8Unorm, false);
    s_pipe.present_ok = s_pipe.grade && s_pipe.edges;
    s_pipe.look_grade = build_present_pipe(lib, "look", "fx_grade", MTLPixelFormatBGRA8Unorm, true);
    s_pipe.look_edges = build_present_pipe(lib, "look, fxaa", "fx_smooth_edges", MTLPixelFormatBGRA8Unorm, true);
    s_pipe.look_ok = s_pipe.look_grade && s_pipe.look_edges;
    if (env_is_one("RECOMP_HDR")) {
        id<MTLLibrary> counter = build_lib(kCounterMsl, "counter");
        s_pipe.hdr_grade = build_present_pipe(lib, "hdr", "fx_grade", MTLPixelFormatRGBA16Float, true);
        s_pipe.hdr_edges = build_present_pipe(lib, "hdr, fxaa", "fx_smooth_edges", MTLPixelFormatRGBA16Float, true);
        if (counter)
            s_pipe.hdr_solid = build_pipe(counter, "hdr counter", "solid_vs", "solid_fs", MTLPixelFormatRGBA16Float);
        s_pipe.hdr_ok = s_pipe.present_ok && s_pipe.hdr_grade && s_pipe.hdr_edges && s_pipe.hdr_solid;
    }
    s_pipe.glow_pick = build_pipe(lib, "bright", "fx_quad", "fx_glow_pick", MTLPixelFormatRGBA16Float);
    s_pipe.glow_spread = build_pipe(lib, "blur", "fx_quad", "fx_glow_spread", MTLPixelFormatRGBA16Float);
    s_pipe.occlusion = build_pipe(lib, "occlusion", "fx_quad", "fx_occlusion", MTLPixelFormatR8Unorm);
    s_pipe.occlusion_smooth = build_pipe(lib, "occlusion blur", "fx_quad", "fx_occlusion_smooth", MTLPixelFormatR8Unorm);
    s_pipe.merge = build_pipe(lib, "composite", "fx_quad", "fx_merge", MTLPixelFormatBGRA8Unorm);
    s_pipe.scene_ok = s_pipe.glow_pick && s_pipe.glow_spread && s_pipe.occlusion && s_pipe.occlusion_smooth
                      && s_pipe.merge;
}

/* ======================================================================
 * Present: gamma, FXAA, present area
 * ====================================================================== */

int nv2a_post_fxaa_on(void)
{
    static int allowed = -1;
    if (allowed < 0) {
        const char *e = getenv("RECOMP_VK_FXAA");
        allowed = !(e && *e == '0');
    }
    return allowed && nv2a_vk_fxaa && s_pipe.present_ok;
}

/* ---- HDR (RECOMP_HDR=1, read at start): the drawable holds more than white, and the brightest parts of the picture use
 * it, up to twice as bright as white and never more than the screen allows now. The stored values up to white mean what
 * they mean without HDR: the layer's colour space is the screen's own, extended.
 * AppKit answers on the main thread only, so the start is in two steps: the main thread looks at the screen and sets the
 * layer's colour space, then the render thread takes the HDR drawable for its next picture. A Mac without an HDR screen
 * never gets that far and keeps the ordinary drawable. ---- */
#define HDR_MOST 2.0f

static struct {
    CAMetalLayer *layer;                /* nil: HDR is off */
    CGColorSpaceRef space;              /* the screen's own, as last seen (main thread) */
    _Atomic int ready;                  /* the screen can do it and the colour space is set */
    _Atomic float headroom;             /* 1: the screen shows nothing above white now */
    unsigned presents;                  /* render thread, as `on` */
    int on;                             /* the layer has the HDR drawable */
} s_hdr = { nil, NULL, 0, 1.0f, 0, 0 };

/* On the main thread (AppKit): what the layer's screen can do now, and its colour space. */
static void hdr_look_at_screen(void)
{
    NSView *view = [(id)s_hdr.layer.delegate isKindOfClass:NSView.class] ? (NSView *)s_hdr.layer.delegate : nil;
    NSScreen *screen = view.window.screen ? view.window.screen : NSScreen.mainScreen;
    __attribute__((objc_precise_lifetime)) NSColorSpace *profile = screen.colorSpace;   /* owns `own` */
    CGColorSpaceRef own = profile.CGColorSpace;
    float most = (float)screen.maximumExtendedDynamicRangeColorComponentValue;
    /* 7 % below the limit: the highlights use a plain 2.2 curve; with a screen's own of 2.4 twice white is still not cut */
    float now = fmaxf(1.0f, 0.93f * fminf(most, HDR_MOST));
    if (!s_hdr.ready && screen.maximumPotentialExtendedDynamicRangeColorComponentValue <= 1.0)
        return;                         /* no HDR screen (yet: the window can move to one) */
    if (own && (!s_hdr.space || !CFEqual(own, s_hdr.space))) {
        CGColorSpaceRef extended = CGColorSpaceCreateExtended(own);
        if (!extended) {                /* no other space means the same colours: nothing above white there */
            now = 1.0f;
        } else {
            CGColorSpaceRelease(s_hdr.space);
            s_hdr.space = CGColorSpaceRetain(own);
            s_hdr.layer.wantsExtendedDynamicRangeContent = YES;
            s_hdr.layer.colorspace = extended;
            CGColorSpaceRelease(extended);
            s_hdr.ready = 1;
        }
    }
    if (now != s_hdr.headroom) {
        fprintf(stderr, "[post] HDR: the brightest parts up to %.2f times white\n", now);
        s_hdr.headroom = now;
    }
}

int nv2a_post_hdr_start(CAMetalLayer *layer)
{
    if (!layer || !s_pipe.hdr_ok)
        return 0;
    s_hdr.layer = layer;
    dispatch_async(dispatch_get_main_queue(), ^{ hdr_look_at_screen(); });
    return 1;
}

void nv2a_post_before_drawable(void)
{
    if (s_cfg.stale)                    /* a movie on the overlay has no flips: the settings menu is open over it too */
        load_settings();
    if (!s_hdr.layer)
        return;
    if (!s_hdr.on && s_hdr.ready) {
        s_hdr.on = 1;
        s_hdr.layer.pixelFormat = MTLPixelFormatRGBA16Float;
        fprintf(stderr, "[post] HDR on\n");
    }
    if (++s_hdr.presents % 30 == 0)     /* the room above white follows the screen's brightness */
        dispatch_async(dispatch_get_main_queue(), ^{ hdr_look_at_screen(); });
}

/* The title's ramp as the shader reads it (r, g, b, unused per level), taken again when the title sets a new one. */
static uint8_t s_ramp[256][4];
static int s_ramp_on = -1;
static uint32_t s_ramp_gen;

static void sync_ramp(void)
{
    uint8_t rgb[768];
    uint32_t g = video_gamma_gen();
    if (s_ramp_on >= 0 && g == s_ramp_gen)
        return;
    s_ramp_gen = video_gamma_get(rgb);
    s_ramp_on = !video_gamma_is_identity(rgb);
    for (int i = 0; i < 256; i++) {
        s_ramp[i][0] = rgb[i];
        s_ramp[i][1] = rgb[256 + i];
        s_ramp[i][2] = rgb[512 + i];
        s_ramp[i][3] = 255;
    }
    if (s_ramp_on)
        fprintf(stderr, "[post] the title's gamma ramp applied at present (r/g/b at 128: %u/%u/%u)\n", rgb[128],
                rgb[384], rgb[640]);
}

void nv2a_post_bind_copy(id<MTLRenderCommandEncoder> e, int force_fxaa, MTLPixelFormat target)
{
    const int edges = force_fxaa || nv2a_post_fxaa_on();
    FxLook look = s_cfg.look;
    id<MTLRenderPipelineState> p = nil;
    if (!s_pipe.present_ok)
        return;
    sync_ramp();
    if (target == MTLPixelFormatRGBA16Float) {      /* the HDR drawable: only its own pipelines fit it */
        look.headroom = s_hdr.headroom;
        p = edges ? s_pipe.hdr_edges : s_pipe.hdr_grade;
    } else if (s_pipe.look_ok && !look_is_original()) {
        p = edges ? s_pipe.look_edges : s_pipe.look_grade;
    } else if (edges) {
        p = s_pipe.edges;
    } else if (!curve_is_identity() || s_ramp_on) {
        p = s_pipe.grade;
    }
    if (!p)
        return;                         /* the plain copy already set stays */
    [e setRenderPipelineState:p];
    [e setFragmentBytes:s_cfg.curve length:sizeof s_cfg.curve atIndex:0];
    [e setFragmentBytes:s_ramp length:sizeof s_ramp atIndex:1];
    [e setFragmentBytes:&look length:sizeof look atIndex:2];
}

/* One log line per new drawable size, for the first eight sizes. */
static void note_drawable(double win_w, double win_h)
{
    static double seen_w, seen_h;
    static int lines_left = 8;
    if (lines_left == 0 || (win_w == seen_w && win_h == seen_h))
        return;
    lines_left--;
    seen_w = win_w;
    seen_h = win_h;
    fprintf(stderr, "[metal] drawable %.0fx%.0f (%.3f)\n", win_w, win_h, win_w / win_h);
}

void nv2a_post_present_area(double win_w, double win_h, double pic_w, double pic_h, double *x, double *y,
                            double *w, double *h)
{
    double k = fmin(win_w / pic_w, win_h / pic_h);
    note_drawable(win_w, win_h);
    *w = floor(pic_w * k);
    *h = floor(pic_h * k);
    *x = (double)(int)((win_w - *w) / 2);
    *y = (double)(int)((win_h - *h) / 2);
}

/* ======================================================================
 * Scene effects
 * ====================================================================== */

/* The work texture `have` if it already is w x h (0 counts as 1), else a new one. */
static id<MTLTexture> work_tex(id<MTLTexture> have, MTLPixelFormat f, uint32_t w, uint32_t h)
{
    uint32_t want_w = w > 0 ? w : 1, want_h = h > 0 ? h : 1;
    if (have && have.width == want_w && have.height == want_h)
        return have;
    return s_host.make_tex(f, want_w, want_h, MTLTextureUsageShaderRead | MTLTextureUsageRenderTarget);
}

/* One render pass into dst on the frame's command buffer. With `pipe`: one
 * full-target strip, inputs t0..t2 (nil = unused) at texture slots 0..2, P at
 * fragment buffer 0. Without: dst is only cleared to `fill`. */
static void encode_pass(id<MTLTexture> dst, id<MTLRenderPipelineState> pipe, const FxParams *P,
                        id<MTLTexture> t0, id<MTLTexture> t1, id<MTLTexture> t2, const double *fill)
{
    static const float whole_target[4] = { 0, 0, 1, 1 };
    MTLRenderPassDescriptor *desc = [MTLRenderPassDescriptor renderPassDescriptor];
    MTLRenderPassColorAttachmentDescriptor *target = desc.colorAttachments[0];
    id<MTLRenderCommandEncoder> enc;

    target.texture = dst;
    target.storeAction = MTLStoreActionStore;
    if (fill) {
        target.loadAction = MTLLoadActionClear;
        target.clearColor = MTLClearColorMake(fill[0], fill[1], fill[2], fill[3]);
    } else {
        target.loadAction = MTLLoadActionDontCare;    /* every pixel is drawn */
    }
    enc = [s_host.cmd() renderCommandEncoderWithDescriptor:desc];
    if (pipe) {
        [enc setRenderPipelineState:pipe];
        [enc setVertexBytes:whole_target length:sizeof whole_target atIndex:0];
        [enc setFragmentBytes:P length:sizeof *P atIndex:0];
        [enc setFragmentSamplerState:s_host.linear atIndex:0];
        if (t0) [enc setFragmentTexture:t0 atIndex:0];
        if (t1) [enc setFragmentTexture:t1 atIndex:1];
        if (t2) [enc setFragmentTexture:t2 atIndex:2];
        [enc drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
    }
    [enc endEncoding];
}

/* (Re)make the work textures for a w x h scene; 0 when one could not be made. */
static int work_textures_for(uint32_t w, uint32_t h, uint32_t glow_w, uint32_t glow_h)
{
    s_work.copy = work_tex(s_work.copy, MTLPixelFormatBGRA8Unorm, w, h);
    s_work.occ_raw = work_tex(s_work.occ_raw, MTLPixelFormatR8Unorm, w / 2, h / 2);
    s_work.occ_soft = work_tex(s_work.occ_soft, MTLPixelFormatR8Unorm, w / 2, h / 2);
    s_work.glow_a = work_tex(s_work.glow_a, MTLPixelFormatRGBA16Float, glow_w, glow_h);
    s_work.glow_b = work_tex(s_work.glow_b, MTLPixelFormatRGBA16Float, glow_w, glow_h);
    return s_work.copy && s_work.occ_raw && s_work.occ_soft && s_work.glow_a && s_work.glow_b;
}

/* Bloom and ambient occlusion on the scene surface, in place, in this order:
 * copy the scene; occlusion (raw + smoothed, or the smoothed one cleared to
 * white); bloom (bright pick, then across / down blur at 1 and 2 texel steps,
 * or glow_a cleared to black); composite back into the scene. */
static void apply_scene_effects(const NvPostSurf *s, const NvPostDepth *d)
{
    static const double no_shade[4] = { 1, 1, 1, 1 }, no_glow[4] = { 0, 0, 0, 1 };
    const uint32_t w = s->w, h = s->h;
    const uint32_t glow_w = w >= 4 ? w / 4 : 1, glow_h = h >= 4 ? h / 4 : 1;
    const int shade_on = s_cfg.occlusion && d && d->tex && d->w == w && d->h == h;
    FxParams P = {
        .view = { d && d->linear ? -s_cfg.w_far : s_cfg.near_z, s_cfg.far_z, (float)w, (float)h },
        .ambient = { shade_on ? 0.9f : 0.0f, 1.0f, s_cfg.fade_far, s_cfg.debug ? 1.0f : 0.0f },
        .mixing = { s_cfg.bloom, s_detect.fade, 0.0f, 0.0f },
    };

    if (!work_textures_for(w, h, glow_w, glow_h)) {
        PLOG("post textures: allocation failed, effects off\n");
        s_pipe.scene_ok = 0;
        return;
    }

    s_host.close_render();
    s_host.close_blit();
    [s_host.blit() copyFromTexture:s->tex toTexture:s_work.copy];
    s_host.close_blit();

    if (shade_on) {
        static int said;
        if (d->linear && !said) {
            said = 1;
            PLOG("ambient occlusion on W-buffer depth: linear, depth 1 = %g units (RECOMP_AO_WFAR)\n", s_cfg.w_far);
        }
        encode_pass(s_work.occ_raw, s_pipe.occlusion, &P, d->tex, nil, nil, NULL);
        encode_pass(s_work.occ_soft, s_pipe.occlusion_smooth, &P, d->tex, s_work.occ_raw, nil, NULL);
    } else {
        encode_pass(s_work.occ_soft, nil, NULL, nil, nil, nil, no_shade);
    }

    if (s_cfg.bloom > 0.0f) {
        encode_pass(s_work.glow_a, s_pipe.glow_pick, &P, s_work.copy, nil, nil, NULL);
        for (int texels = 1; texels <= 2; texels++) {
            P.mixing[2] = (float)texels / (float)glow_w;          /* across: a -> b */
            P.mixing[3] = 0.0f;
            encode_pass(s_work.glow_b, s_pipe.glow_spread, &P, s_work.glow_a, nil, nil, NULL);
            P.mixing[2] = 0.0f;                                   /* down: b -> a */
            P.mixing[3] = (float)texels / (float)glow_h;
            encode_pass(s_work.glow_a, s_pipe.glow_spread, &P, s_work.glow_b, nil, nil, NULL);
        }
        P.mixing[2] = P.mixing[3] = 0.0f;
    } else {
        encode_pass(s_work.glow_a, nil, NULL, nil, nil, nil, no_glow);
    }

    encode_pass(s->tex, s_pipe.merge, &P, s_work.copy, s_work.occ_soft, s_work.glow_a, NULL);
    (*s->gen)++;                        /* copies made from the surface refresh */
    s_detect.run_count++;
}

/* Per draw, before its pass. A depth-tested draw votes for its surface as the
 * scene (a surface as wide as the last presented one, nearly: reflection maps
 * are narrower); the first draw without depth testing after enough votes is the
 * HUD, and the effects run on the scene just before it. */
int nv2a_post_scene_active(void)
{
    return s_inited && s_pipe.scene_ok && !s_detect.done && scene_effects_wanted();
}

/* Votes the detector needs: before the effects ran in a recent frame, and while they do (the game layer may set
 * them: its scenes have fewer depth-tested draws). */
static uint32_t s_votes_cold = 150, s_votes_warm = 60;

void nv2a_post_set_scene_votes(uint32_t cold, uint32_t warm)
{
    s_votes_cold = cold ? cold : 150;
    s_votes_warm = warm ? warm : 60;
}

static void cast_vote(SceneVote *v, const NvPostSurf *s, const NvPostDepth *d)
{
    if (v->valid && v->surf.key == s->key) {
        v->votes++;                     /* the same surface again: refresh its view */
    } else if (mu_scene_may_replace(v->votes, s_votes_cold) &&
               (uint64_t)s->w * 10 >= (uint64_t)s_detect.last_shown_w * 9) {
        v->valid = 1;                   /* a new candidate takes over */
        v->votes = 1;
    } else {
        return;
    }
    v->surf = *s;
    v->depth = *d;
}

void nv2a_post_scene_draw(const NvPostSurf *s, const NvPostDepth *d, const uint32_t *regs)
{
    SceneVote *v = &s_detect.vote;
    const int depth_tested = d && d->tex && regs[0x30C / 4] != 0;     /* SET_DEPTH_TEST_ENABLE */
    if (!nv2a_post_scene_active())
        return;
    if (depth_tested) {
        cast_vote(v, s, d);
        return;
    }
    if (!v->valid || !mu_scene_ready(v->votes, s_detect.warm, s_votes_cold, s_votes_warm))
        return;
    if (!s_detect.warm) {
        s_detect.warm = 1;
        s_detect.fade = 0.0f;
    }
    apply_scene_effects(&v->surf, &v->depth);
    s_detect.done = 1;
}

void nv2a_post_flip(const NvPostSurf *presented)
{
    if (!s_inited)
        return;
    if (s_cfg.stale)
        load_settings();
    if (!scene_effects_wanted())
        s_work.copy = s_work.occ_raw = s_work.occ_soft = s_work.glow_a = s_work.glow_b = nil;   /* free them */
    s_detect.flip_count++;
    if (s_detect.flip_count % 600 == 0 && scene_effects_wanted()) {
        fprintf(stderr, "[post] scene effects ran in %u of the last 600 frames\n", s_detect.run_count);
        s_detect.run_count = 0;
    }
    s_detect.last_shown_w = presented ? presented->w : 0;
    if (s_detect.done) {
        s_detect.fade = fminf(1.0f, s_detect.fade + 0.05f);
        s_detect.idle_flips = 0;
    } else if (s_detect.warm) {
        s_detect.idle_flips++;
        if (s_detect.idle_flips > 30)
            s_detect.warm = 0;
    }
    s_detect.vote = (SceneVote){ 0 };
    s_detect.done = 0;
}

/* ======================================================================
 * FPS counter
 * ====================================================================== */

/* 3x5 digits, one row of 3 bits per line, top line first (bit 2 = left column). */
static const uint8_t kDigits[10][5] = {
    { 7, 5, 5, 5, 7 }, { 2, 6, 2, 2, 7 }, { 7, 1, 7, 4, 7 }, { 7, 1, 7, 1, 7 }, { 5, 5, 7, 1, 1 },
    { 7, 4, 7, 1, 7 }, { 7, 4, 7, 5, 7 }, { 7, 1, 1, 1, 1 }, { 7, 5, 7, 5, 7 }, { 7, 5, 7, 1, 7 },
};

/* The counter's corner (0 top left, 1 top right, 2 bottom left, 3 bottom right) and size (0 small, 1 medium, 2 large):
 * set by the settings menu. The digit cell is 1/240, 1/160 or 1/120 of the drawable height (large is the old size). */
volatile int nv2a_mtl_fps_corner = 0;
volatile int nv2a_mtl_fps_size = 1;

static void counter_rect(id<MTLRenderCommandEncoder> e, float x, float y, float w, float h, const float *rgba)
{
    float r[4] = { x, y, w, h };
    [e setVertexBytes:r length:sizeof r atIndex:0];
    [e setFragmentBytes:rgba length:16 atIndex:0];
    [e drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
}

static int counter_digits(unsigned v)
{
    return v > 99 ? 3 : v > 9 ? 2 : 1;
}

/* One number (0..999) as digits from (x, y), cell c; every lit cell grown by `grow` on each side (the dark outline). */
static void counter_number(id<MTLRenderCommandEncoder> e, unsigned v, float x, float y, float c, float grow,
                           const float *rgba)
{
    char txt[8];
    int n = snprintf(txt, sizeof txt, "%u", v > 999 ? 999 : v);
    for (int i = 0; i < n; i++) {
        const uint8_t *g = kDigits[txt[i] - '0'];
        for (int row = 0; row < 5; row++)
            for (int col = 0; col < 3; col++)
                if (g[row] & (4 >> col))
                    counter_rect(e, x + (4 * i + col) * c - grow, y + row * c - grow, c + 2 * grow, c + 2 * grow, rgba);
    }
}

/* Measured at every present, drawn or not: frames per second and the longest
 * frame interval, both over windows of at least one second. */
static struct {
    double prev_t, window_t0, window_peak_ms;
    unsigned window_frames;
    unsigned rate_out, peak_out;        /* the last finished window, as drawn */
} s_fps;

static void fps_measure(double now)
{
    if (s_fps.window_t0 <= 0.0)
        s_fps.window_t0 = now;
    if (s_fps.prev_t > 0.0) {
        double interval_ms = (now - s_fps.prev_t) * 1000.0;
        s_fps.window_peak_ms = fmax(s_fps.window_peak_ms, interval_ms);
        s_fps.window_frames++;
    }
    s_fps.prev_t = now;
    if (now - s_fps.window_t0 < 1.0)
        return;
    s_fps.rate_out = (unsigned)lround(s_fps.window_frames / (now - s_fps.window_t0));
    s_fps.peak_out = (unsigned)lround(s_fps.window_peak_ms);
    if (getenv("RECOMP_FPS_LOG"))       /* what the counter shows, to compare with the [perf] lines and RECOMP_FRAME_CSV */
        fprintf(stderr, "[fps-counter] %u fps, slowest frame %u ms (%u frames, host time %.3f s)\n", s_fps.rate_out,
                s_fps.peak_out, s_fps.window_frames, now);
    s_fps.window_frames = 0;
    s_fps.window_peak_ms = 0.0;
    s_fps.window_t0 = now;
}

void nv2a_post_fps_counter(id<MTLCommandBuffer> cb, id<MTLTexture> dst, int count)
{
    static const float edge[4] = { 0.0f, 0.0f, 0.0f, 0.85f }, white[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
    static const float good[4] = { 0.2f, 1.0f, 0.3f, 1.0f }, fair[4] = { 1.0f, 0.8f, 0.2f, 1.0f },
                       poor[4] = { 1.0f, 0.25f, 0.2f, 1.0f };
    static const float divisor[3] = { 240.0f, 160.0f, 120.0f };
    MTLRenderPassDescriptor *desc;
    id<MTLRenderCommandEncoder> enc;
    id<MTLRenderPipelineState> solid;
    float height, cell, margin, size[2], grow, x1, x2, y1, y2;
    unsigned rate, peak;
    int corner = nv2a_mtl_fps_corner, sz = nv2a_mtl_fps_size;
    const float *col;

    if (count)
        fps_measure(CACurrentMediaTime());
    solid = dst.pixelFormat == MTLPixelFormatRGBA16Float ? s_pipe.hdr_solid : s_pipe.solid;
    if (!nv2a_mtl_fps_overlay || !solid || !cb || !dst)
        return;

    corner = corner < 0 || corner > 3 ? 0 : corner;
    sz = sz < 0 || sz > 2 ? 1 : sz;
    height = (float)dst.height;
    cell = fmaxf(2.0f, floorf(height / divisor[sz]));  /* one digit pixel */
    grow = fmaxf(1.0f, floorf(cell * 0.4f));           /* the dark outline: no box, the game shows through */
    margin = floorf(0.03f * height);
    size[0] = (float)dst.width;
    size[1] = height;
    rate = s_fps.rate_out;
    peak = s_fps.peak_out;
    /* two numbers, one under the other, 5 cells high with a 2 cell gap; right corners align the right edges */
    x1 = (corner & 1) ? size[0] - margin - (4 * counter_digits(rate) - 1) * cell : margin;
    x2 = (corner & 1) ? size[0] - margin - (4 * counter_digits(peak) - 1) * cell : margin;
    y1 = (corner & 2) ? height - margin - 12 * cell : margin;
    y2 = y1 + 7 * cell;
    /* coloured against the game's own 30: green at 29 or more (30 and 60 alike), yellow from 24, red below */
    col = rate >= 29 ? good : rate >= 24 ? fair : poor;

    s_host.close_render();
    s_host.close_blit();
    desc = [MTLRenderPassDescriptor renderPassDescriptor];
    desc.colorAttachments[0].texture = dst;
    desc.colorAttachments[0].loadAction = MTLLoadActionLoad;
    desc.colorAttachments[0].storeAction = MTLStoreActionStore;
    enc = [cb renderCommandEncoderWithDescriptor:desc];
    [enc setRenderPipelineState:solid];
    [enc setVertexBytes:size length:sizeof size atIndex:1];
    counter_number(enc, rate, x1, y1, cell, grow, edge);
    counter_number(enc, peak, x2, y2, cell, grow, edge);
    counter_number(enc, rate, x1, y1, cell, 0.0f, col);
    counter_number(enc, peak, x2, y2, cell, 0.0f, white);
    [enc endEncoding];
}

/* ======================================================================
 * Render scale and square pixels
 * ====================================================================== */

static struct {
    int follow_window;                  /* no Options value and no RECOMP_GL_SCALE: scale by window height */
    int square_known, square_used;      /* nv2a_vk_square as applied by the last surface rebuild */
} s_resize;

/* 480 title lines -> the window's height in pixels, 1x..4x. */
static double scale_for_height(double view_px)
{
    double k = view_px / 480.0;
    return k < 1.0 ? 1.0 : k > 4.0 ? 4.0 : k;
}

/* Square pixels: a widescreen title's 640-wide picture is stretched 4:3 -> 16:9
 * at render time instead of at present. nv2a_vk_square is the settings row (<PREFIX>_SQUARE). */
static int square_pixels(void)
{
    static int widescreen = -1;
    if (widescreen < 0)
        widescreen = xbox_video_widescreen() != 0;
    if (!s_resize.square_known) {
        s_resize.square_known = 1;
        s_resize.square_used = nv2a_vk_square != 0;
    }
    return s_resize.square_used && widescreen;
}

/* The render scale of one surface. 320x240 targets (the blur ring) render at
 * RECOMP_BLUR_SCALE (capped by the render scale) or, unset, half the render
 * scale when that is above 1; other small targets (under 512x384) at
 * RECOMP_OFFSCREEN_SCALE when it is lower than the render scale. */
static double scale_of_surface(uint32_t w, uint32_t h, double render)
{
    static int read;
    static double offscreen, ring;      /* ring < 0: unset */
    if (!read) {
        const char *e = getenv("RECOMP_OFFSCREEN_SCALE"), *b = getenv("RECOMP_BLUR_SCALE");
        read = 1;
        offscreen = e && *e ? strtod(e, NULL) : 1.0;
        if (offscreen > 0.0 && offscreen < 0.5)
            offscreen = 0.5;
        ring = b && *b ? strtod(b, NULL) : -1.0;
    }
    if (w == 320 && h == 240) {
        if (ring < 0.0 && render / 2.0 > 1.0)
            return render / 2.0;
        if (ring > 0.0)
            return ring < render ? ring : render;
    }
    if (offscreen > 0.0 && (w < 512 || h < 384) && offscreen < render)
        return offscreen;
    return render;
}

/* One axis: size * factor rounded to the nearest pixel, factor lowered so the
 * result stays within max_dim, at least 1. */
static uint32_t fit_axis(uint32_t size, double factor, uint32_t max_dim)
{
    double px;
    if (size * factor > max_dim)
        factor = (double)max_dim / size;
    px = floor(size * factor + 0.5);
    return px < 1.0 ? 1 : (uint32_t)px;
}

void nv2a_post_surface_dims(uint32_t w, uint32_t h, double scale, uint32_t max_dim,
                            uint32_t *out_w, uint32_t *out_h)
{
    double k = scale_of_surface(w, h, scale);
    /* square pixels widen 640 to the picture's shape (by 4/3 at 16:9); a 1280-wide (2x AA) surface is already
     * twice as wide */
    double wide = xbox_video_shown_aspect() * 0.75;
    double widen = square_pixels() ? (w < 1280 ? wide : wide / 2.0) : 1.0;
    *out_w = fit_axis(w, k * widen, max_dim);
    *out_h = fit_axis(h, k, max_dim);
}

double nv2a_post_scale_start(double view_px, uint32_t max_dim)
{
    const char *env = getenv("RECOMP_GL_SCALE");
    int pct = nv2a_vk_scale_pct, from_options = pct >= 50, from_env = env && *env;
    double k;
    const char *why;

    s_resize.follow_window = !from_options && !from_env;
    if (from_options) {
        k = pct / 100.0;
        why = "Options -> Video";
    } else if (from_env) {
        k = strtod(env, NULL);
        why = "RECOMP_GL_SCALE";
    } else {
        k = scale_for_height(view_px);
        why = "native";
    }
    if (k <= 0.0)
        k = 1.0;
    k = k < 0.5 ? 0.5 : k > 8.0 ? 8.0 : k;
    if (k != 1.0)
        PLOG("rendering at %gx (%s), surfaces up to %u\n", k, why, max_dim);
    return k;
}

int nv2a_post_scale_flip(double cur, double view_px, double *new_scale)
{
    int pct = nv2a_vk_scale_pct;
    double want = 0.0;
    int square_now = nv2a_vk_square != 0;

    if (pct >= 50) {
        want = fmin(pct / 100.0, 8.0);
        s_resize.follow_window = 0;     /* an Options value, for good */
    } else if (s_resize.follow_window && view_px > 0.0) {
        want = scale_for_height(view_px);
    }
    if (want > 0.0 && fabs(want - cur) > 0.01) {
        *new_scale = want;
        return 1;
    }
    if (s_resize.square_known && square_now != s_resize.square_used) {
        s_resize.square_used = square_now;
        *new_scale = cur;
        return 1;
    }
    {   /* the frames come at another shape (Picture row): square pixels size the surfaces by it */
        static double aspect_used;
        double aspect = xbox_video_shown_aspect();
        if (aspect_used == 0.0)
            aspect_used = aspect;
        if (aspect != aspect_used) {
            aspect_used = aspect;
            if (square_pixels()) {
                *new_scale = cur;
                return 1;
            }
        }
    }
    return 0;
}

/* ======================================================================
 * Present pacing
 * ====================================================================== */

/* RECOMP_PRESENT: free = 0 (no display sync), sync = 1, anything else = 2
 * (display sync, each drawable shown for at least one display frame). */
int nv2a_post_pace_mode(void)
{
    static int mode = -1;
    if (mode < 0) {
        const char *e = getenv("RECOMP_PRESENT");
        mode = e && !strcmp(e, "free") ? 0 : e && !strcmp(e, "sync") ? 1 : 2;
    }
    return mode;
}

double nv2a_post_pace_hold(void)
{
    return xbox_vblank_period_us() < 16000 ? 1.0 / 120.0 : 1.0 / 60.0;
}

/* The display's refresh period in seconds (1/120 on a ProMotion panel at its top rate), 0 until known: the main
 * screen's highest rate, read once on the main thread (AppKit). */
double nv2a_post_refresh(void)
{
    static dispatch_once_t once;
    static _Atomic double refresh;
    dispatch_once(&once, ^{
        dispatch_async(dispatch_get_main_queue(), ^{
            NSInteger hz = NSScreen.mainScreen.maximumFramesPerSecond;
            refresh = hz >= 24 && hz <= 500 ? 1.0 / (double)hz : 1.0 / 60.0;
            fprintf(stderr, "[present] display refresh %ld Hz: each frame shown at a set refresh after its vblank\n",
                    (long)hz);
        });
    });
    return refresh;
}

/* |phase error| of every shown frame, for the [present] line (the presented
 * handler adds, the frame-time report takes; different threads). */
static struct {
    pthread_mutex_t mu;
    double sum_us;
    unsigned count;
    long long max_us;
} s_pace_err = { PTHREAD_MUTEX_INITIALIZER, 0.0, 0, 0 };

static long long monotonic_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);     /* the kernel's vblank clock too */
    return (long long)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}

/* Phase lock, on Metal's presented-handler thread: keep the emulated vblank on
 * the display's refresh grid (RECOMP_PRESENT_PHASE us after a refresh, default
 * 0), so a frame shown a whole number of refreshes after its vblank
 * (mtl_pace.h) is half a refresh from either neighbour. Each shown drawable
 * gives the grid; the error is taken modulo the display's refresh, not the
 * vblank period: at 30 fps on a 120 Hz panel frames land on both phases of a
 * 60 Hz period, and modulo the vblank that read as a 4 ms error that never
 * settled. An eighth of the error, at most 250 us, is moved onto the next
 * vblank. RECOMP_PRESENT_LOCK=0: off. */
void nv2a_post_pace_shown(double presented_time)
{
    static dispatch_once_t once;
    static long long phase_us;
    static int locked;
    long long period = xbox_vblank_period_us(), want, err, half, nudge;
    double grid;

    dispatch_once(&once, ^{
        const char *p = getenv("RECOMP_PRESENT_PHASE"), *l = getenv("RECOMP_PRESENT_LOCK");
        phase_us = p ? atoll(p) : 0;
        locked = !(l && l[0] == '0');
    });
    if (nv2a_post_refresh() > 0.0)
        period = llround(nv2a_post_refresh() * 1e6);
    if (!locked || presented_time <= 0.0 || period < 2000 || period > 42000)
        return;
    grid = (double)monotonic_us() - (CACurrentMediaTime() - presented_time) * 1e6;
    want = phase_us % period;
    err = (xbox_vblank_next_us() - (long long)grid - want) % period;
    if (err < 0)
        err += period;
    half = period / 2;
    if (err > half)
        err -= period;                  /* (-P/2, P/2]: positive = the vblank is late */
    pthread_mutex_lock(&s_pace_err.mu);
    s_pace_err.sum_us += (double)llabs(err);
    s_pace_err.count++;
    if (llabs(err) > s_pace_err.max_us)
        s_pace_err.max_us = llabs(err);
    pthread_mutex_unlock(&s_pace_err.mu);
    nudge = -err / 8;
    nudge = nudge < -250 ? -250 : nudge > 250 ? 250 : nudge;
    if (nudge)
        xbox_vblank_nudge(nudge);
}

void nv2a_post_pace_error_take(double *mean_ms, double *max_ms)
{
    pthread_mutex_lock(&s_pace_err.mu);
    *mean_ms = s_pace_err.count ? s_pace_err.sum_us / s_pace_err.count / 1000.0 : 0.0;
    *max_ms = s_pace_err.max_us / 1000.0;
    s_pace_err.sum_us = 0.0;
    s_pace_err.count = 0;
    s_pace_err.max_us = 0;
    pthread_mutex_unlock(&s_pace_err.mu);
}
