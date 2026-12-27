// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The porting kit authors
//
// overlay.h: the host API of the settings overlay (spec: docs/settings-overlay.md, section 4). C, no SDL include.
#ifndef OVERLAY_H
#define OVERLAY_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

union SDL_Event;                 /* SDL2 and SDL3 both declare it as "union SDL_Event" */
struct SDL_Window;

/* ---- the host calls ---- */
void overlay_settings_load(void);                   /* before the window and the runtime: reads settings.ini, applies */
void overlay_init(struct SDL_Window *window);       /* after the window exists */
int  overlay_sdl_event(const union SDL_Event *e);   /* each SDL event first; 1 = used, do not pass it on. Key-ups never. */
void overlay_main_tick(void);                       /* each main-loop pass: polls pads, runs main-thread requests */
void overlay_drain_game_jobs(void);                 /* game thread, at its frame boundary: runs queued game jobs */

/* ---- the host reads ---- */
int  overlay_input_blocked(void);                   /* 1: the game reads a neutral pad and no keys */

/* ---- the game calls (any thread) ---- */
void overlay_note(const char *text, int milliseconds);   /* one short line near the bottom while the menu is closed (Metal only); null takes it away */

/* ---- rows call (any thread) ---- */
void overlay_post_game_job(void (*fn)(void *), void *arg);   /* run fn on the game thread at the next overlay_drain_game_jobs */
enum { OVERLAY_REQ_FULLSCREEN_ON = 1, OVERLAY_REQ_FULLSCREEN_OFF, OVERLAY_REQ_QUIT, OVERLAY_REQ_OPEN_FOLDER };
void overlay_request(int what, const char *arg);    /* a main-thread request; run by overlay_main_tick. arg: the folder */

/* ---- the host provides (the core has weak defaults for pause, open_folder, display_pixels and cursor) ---- */
void overlay_host_pause(int paused);                /* 1 on open, 0 on close. The default does nothing and About says so */
void overlay_host_quit(void);                       /* Exit Game: the app's normal quit path */
void overlay_host_fullscreen(int on);               /* main thread */
void overlay_host_open_folder(const char *path);    /* main thread; default: runs "open" on it */
/* The native pixels of the display the game window is on (the panel's own pixels, not the "looks like" points), for
 * the Resolution Scale help. Any thread; keep it cheap (cache it, refresh on a display change). 1 = filled;
 * the default returns 0 (unknown: the help marks no step as best). */
int  overlay_host_display_pixels(int *width, int *height);
/* The mouse pointer, main thread: 0 when it goes over the game (at the first tick, when the menu closes, and again after
 * the window gains focus or changes size), 1 when the menu opens. The SDL adapter has already called SDL_ShowCursor;
 * on macOS that hides the pointer only once the mouse moves, so the host hides it now ([NSCursor
 * setHiddenUntilMouseMoves:]). Default: nothing. */
void overlay_host_cursor(int shown);

/* ---- backends: build one ---- */
void overlay_present_metal(void *command_buffer, void *texture);   /* id<MTLCommandBuffer>, id<MTLTexture> */
/* Optional, once before play: makes the menu's font and pipeline, so that its first opening compiles nothing. id<MTLCommandQueue>, MTLPixelFormat */
void overlay_warm_metal(void *command_queue, unsigned long pixel_format);

#ifdef VK_VERSION_1_0                                /* only where <vulkan/vulkan.h> came first */
typedef struct OverlayVulkan {
  PFN_vkGetInstanceProcAddr get_instance_proc_addr;
  VkInstance instance; VkPhysicalDevice physical_device; VkDevice device;
  uint32_t queue_family; VkQueue queue;              /* the renderer's; used on the render thread only */
} OverlayVulkan;
/* Render thread, after the game frame is in `image`, before present. `layout` is the layout the image is in and is left in.
 * `usage` is the swapchain's usage (COLOR_ATTACHMENT needed; TRANSFER_SRC for shots). */
void overlay_present_vulkan(const OverlayVulkan *vk, VkCommandBuffer cmd, VkImage image, VkFormat format,
                            uint32_t width, uint32_t height, VkImageUsageFlags usage, VkImageLayout layout);
#endif
void overlay_vulkan_swapchain_gone(void);            /* device idle, before the swapchain is destroyed or remade */

#ifdef __cplusplus
}
/* C++ hosts: the mapping and the values the game reads */
#include "input/input_map.h"
ov::InputMap *overlay_input_map(void);                 /* dead_zone, key bindings */
void overlay_set_dead_zone(float zone);               /* 0..1 of the stick travel; takes the input lock */
void overlay_set_trigger_zone(float zone);            /* 0 to below 1 of a trigger's way; takes the input lock */
void overlay_set_stick_range(int on);                /* InputMap::stick_range: stretch by the learned travel; input lock */
int overlay_input_read(ov::ConsoleValue *out);         /* any thread: fills one value per console control; returns the count.
                                                          Does not consume anything: the input test and tests use it. */
void overlay_set_keys_mode(int mode);                  /* ov::KeysMode: 0 off, 1 only without a pad, 2 a pad port of its own, 3 together with the first pad */
void overlay_set_latch(int enabled, int min_reads);   /* the press latch (default on, 2 reads); takes the input lock */
/* The game's own read, on its thread, once per report of that port. port 0 is the active pad, 1.. the other pads, and the
 * keyboard the last port when the keys mode gives it one (KEYS_WITH_PAD: part of port 0). It also consumes the press latch. Returns the number of controls,
 * or -1 when no pad is on that port. A blocked read (the menu has the input) is neutral and clears the latch. */
int overlay_input_read_game(int port, ov::ConsoleValue *out);
int overlay_input_ports(void);                         /* how many ports have a pad now (does not consume) */
void overlay_rumble(int port, uint16_t low, uint16_t high);   /* any thread: the game's motor speeds; overlay_main_tick plays them */
#endif

#endif
