/*
 * nv2a_post.h -- the picture effects of the Metal renderer, behind one interface.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 sanyokkua and contributors
 *
 * mtl_render.m calls these at fixed hook points and keeps no effect logic of
 * its own: gamma, FXAA, bloom, ambient occlusion, render scale, square pixels,
 * the 16:10 crop, the FPS counter and present pacing all live behind them.
 *
 */
#ifndef NV2A_POST_H
#define NV2A_POST_H

#import <Metal/Metal.h>
#import <QuartzCore/QuartzCore.h>
#include <stdint.h>

/* What the effects need from the renderer, handed over once by nv2a_post_init. */
typedef struct {
    id<MTLDevice> dev;
    MTLCompileOptions *copts;
    id<MTLSamplerState> linear;                     /* bilinear, clamp to edge */
    id<MTLTexture> (*make_tex)(MTLPixelFormat fmt, uint32_t w, uint32_t h, MTLTextureUsage usage);
    void (*close_render)(void);                     /* finish the render encoder that is open, if any */
    void (*close_blit)(void);                       /* finish the blit encoder that is open, if any */
    id<MTLBlitCommandEncoder> (*blit)(void);        /* the frame's blit encoder */
    id<MTLCommandBuffer> (*cmd)(void);              /* the frame's command buffer */
} NvPostHost;

/* A colour surface as the effects see it. */
typedef struct {
    const void *key;            /* identity, stable while the surface lives */
    id<MTLTexture> tex;
    uint32_t w, h;              /* stored size */
    uint32_t *gen;              /* the surface's change counter; the effects bump it */
} NvPostSurf;

typedef struct {
    id<MTLTexture> tex;         /* Depth32Float_Stencil8 with shader-read usage */
    uint32_t w, h;
    int linear;                 /* W-buffer depth (w / zmax, linear in distance), not z / w */
} NvPostDepth;

/* ---- settings ---- */
void nv2a_post_reload(void);                    /* RECOMP_GAMMA / _SATURATION / _WARMTH / _SHARPENING / _AO / _BLOOM changed: read them again at the next flip */
void nv2a_post_init(const NvPostHost *h);       /* never fails: a broken shader turns the effects off */

/* ---- scene effects (bloom, ambient occlusion) ---- */
int nv2a_post_scene_active(void);                                                              /* cheap: is a scene effect wanted and not yet run this frame */
void nv2a_post_scene_draw(const NvPostSurf *s, const NvPostDepth *d, const uint32_t *regs);   /* every draw, before its pass */
void nv2a_post_flip(const NvPostSurf *presented);                                             /* every flip, after present */
/* Depth-tested draws a frame needs before the effects run: cold, and warm while they ran in recent frames (and
 * cold caps a new candidate surface's take-over). 0 keeps the default, 150 / 60. Game layer, before the first frame. */
void nv2a_post_set_scene_votes(uint32_t cold, uint32_t warm);

/* ---- present: gamma, FXAA, area, counter ---- */
int nv2a_post_fxaa_on(void);
/* After the plain copy pipeline is set on e: swap in the gamma / FXAA / look one when due. target: the format drawn to
 * (RGBA16Float: the HDR drawable; no plain copy is set there, one of its own pipelines always is). */
void nv2a_post_bind_copy(id<MTLRenderCommandEncoder> e, int force_fxaa, MTLPixelFormat target);
/* RECOMP_HDR=1, once after nv2a_post_init: the layer gets an HDR drawable when its screen can do HDR. 0: HDR is off. */
int nv2a_post_hdr_start(CAMetalLayer *layer);
/* Render thread, before each nextDrawable. */
void nv2a_post_before_drawable(void);
/* Where a pic_w x pic_h picture goes in a win_w x win_h drawable: the whole picture, as large as fits, centred
 * (bars where the shapes differ; nothing is ever cut). */
void nv2a_post_present_area(double win_w, double win_h, double pic_w, double pic_h, double *x, double *y,
                            double *w, double *h);
/* Draw the FPS counter over dst; count: this frame was presented on screen (it moves the measured rate). */
void nv2a_post_fps_counter(id<MTLCommandBuffer> cb, id<MTLTexture> dst, int count);

/* ---- render scale and square pixels ---- */
/* Stored size of a w x h surface at render scale `scale` (per-surface scale, square pixels, size limit). */
void nv2a_post_surface_dims(uint32_t w, uint32_t h, double scale, uint32_t max_dim,
                            uint32_t *out_w, uint32_t *out_h);
/* The render scale at start-up, for a window view_px pixels high. */
double nv2a_post_scale_start(double view_px, uint32_t max_dim);
/* At every flip: 1 and *new_scale when the surfaces must be rebuilt. */
int nv2a_post_scale_flip(double cur, double view_px, double *new_scale);

/* ---- pacing: 0 free, 1 display sync, 2 display sync + minimum hold ---- */
int nv2a_post_pace_mode(void);
double nv2a_post_pace_hold(void);
void nv2a_post_pace_shown(double presented_time);
double nv2a_post_refresh(void);
void nv2a_post_pace_error_take(double *mean_ms, double *max_ms);

#endif
