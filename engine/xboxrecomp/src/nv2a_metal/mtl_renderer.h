/*
 * mtl_renderer.h -- the Metal back end of the NV2A pushbuffer executor.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 sanyokkua and contributors
 */
#ifndef MTL_RENDERER_H
#define MTL_RENDERER_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Register the back end with the executor (prints "[BOOT] NV2A Metal renderer registered"). */
void nv2a_mtl_install(void);
/* Quit: wait until every committed frame finished on the GPU (at most timeout_ms) and the
 * shader cache file is written. Any thread. */
void nv2a_mtl_wait_gpu(int timeout_ms);
/* Gamma / Effects rows changed their variables: read them again at the next flip. */
void nv2a_mtl_post_reload(void);
/* The effects' scene detector: depth-tested draws a frame needs before bloom / occlusion run, cold and while they
 * ran in recent frames (warm). 0 keeps the default (150 / 60). Game layer, before the first frame. */
void nv2a_mtl_set_scene_votes(unsigned cold, unsigned warm);

/* Host side (weak defaults in the renderer). */
void *nv2a_mtl_host_layer(void);        /* the CAMetalLayer; NULL = headless */
void nv2a_mtl_host_gate(void);          /* blocks while GPU work is not allowed */
extern void (*nv2a_mtl_overlay_hook)(void *command_buffer, void *texture);
/* Called once at the renderer's start for each format the drawable can have: builds the menu's pipelines. */
extern void (*nv2a_mtl_overlay_warm)(void *command_queue, unsigned long pixel_format);
extern volatile int nv2a_mtl_fps_overlay;

/* NFSU2's speed blur: 1 drops the composite of the 320x240 blur target over the picture
 * (Motion Blur Off), 0 draws it (the title's own, the default). Read at every draw. */
extern volatile int nv2a_mtl_no_speed_blur;
/* Game layer switch (0 off, the default): 1 makes stage 0 of a 2D screen quad sample clamp-to-edge where the title
 * set WRAP on both axes. A screen quad here: depth test off, 3 to 6 vertices, and a 2-component float attribute
 * (1..15) whose values all lie in [-0.001, 1.001] and span more than 0.5. For a title that tiles a picture with WRAP
 * addressing and overlapping tiles: upscaled, the overlap samples past u = 1 and bilinear filtering pulls in the
 * tile's opposite edge (a seam). A heuristic for such titles, not a hardware rule. Read at every draw. */
extern volatile int nv2a_mtl_quad_clamp;
/* Game layer switch (0 off, the default): 1 for a title that draws 4:3 and is widened by the port (Hor+): the video
 * overlay (movies), placed in the title's 4:3 display, goes to the 4:3 middle of a picture shown wider than 4:3, with
 * bars at the sides, instead of starting at its left edge. Read at every present. */
extern volatile int nv2a_mtl_overlay_43;
/* Game layer switch (off by default): on for a title whose models feed stage 0's texture again to a later combiner
 * stage (tex_s x r0 x 2 with tex_s the same image at the same coordinates, which squares the colour): such a stage
 * passes r0 through instead (mtl_repeat.h has the exact match). Fixed-function draws only. RECOMP_REPEAT_LAYER=0 turns
 * it off for A/B runs. Set by the game before boot; a live change takes effect at the next frame boundary (the renderer
 * latches it once per frame). Any thread. */
void nv2a_mtl_set_repeat_layer_fix(int on);
/* Game layer, any thread: the title updated a movie frame it draws as an ordinary texture over the whole picture.
 * With the widescreen flag on, the next presents (10, RECOMP_MOVIE43_HOLD=<n>) lay the picture out at 4:3, with bars,
 * instead of widening it; with the flag off nothing changes. Call once per movie frame. */
void nv2a_mtl_movie_frame(void);
/* Proof tool: write the next presented picture (and the RECOMP_GL_DUMP_SURF targets) as
 * <stem>.bmp at the next flip the renderer reaches. Any thread. */
void nv2a_mtl_shot(const char *stem);
/* The same, of the first flip the title issues after this call, however far behind the renderer is. next_fence: the
 * number D3D gives its next fence (mtl_shot.h). Requests queue; each gives one file. */
void nv2a_mtl_shot_after(const char *stem, uint32_t next_fence);

#ifdef __cplusplus
}
#endif
#endif
