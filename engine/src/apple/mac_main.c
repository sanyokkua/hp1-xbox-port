// SPDX-License-Identifier: MIT
// Copyright (c) 2026 sanyokkua and contributors
//
// mac_main.c: main() of the Mac app. AppKit and SDL own the main thread: the window, the Metal layer, the menu, the
// settings overlay's input, the event loop and the quit path. The game (game_main) runs on a thread of its own.
//
// Boot, in this order:
//   1. the player folder (apple_player.c: paths, log file, working directory)
//   2. pads keep reporting while another app is in front (SDL hint, GameController)
//   3. SDL video and game controllers; failure -> "[apple] SDL video: <e>", exit 1
//   4. the game files: <game dir>/default.xbe readable, else an error box (none with RECOMP_NO_DIALOG=1) and exit 1
//   5. settings.ini (the overlay) and the pad setup
//   6. "[apple] renderer: Metal"
//   7. the window (unless RECOMP_VK_HEADLESS=1): RECOMP_WINDOW=WxH points (1280x720), and its Metal layer, made here on
//      the main thread before the game starts so the renderer never waits for the main thread to get it
//   8. the menu item, the overlay, the overlay hook in the renderer, full screen unless RECOMP_FULLSCREEN=0
//   9. the "game returned" event
//  10. the game thread (16 MB stack, "game", user-interactive -1), the perf thread, the smoke timer
//  11. the event loop; it waits only in SDL_WaitEventTimeout
//
// One quit (Exit Game, the window's close button or Cmd+Q, the smoke timer): holds the game at a safe point when the game
// offers one (game_quit_hold: no save screen open, up to 10 s), saves settings.ini, stops the sound, waits
// for the game's file writes (a save in progress) and for the GPU and the shader cache file, then _exit(0). The guest
// and the renderer are not torn down.
//
// Env: RECOMP_VK_HEADLESS, RECOMP_WINDOW, RECOMP_FULLSCREEN, RECOMP_NOTCH (apple_window.m), RECOMP_SMOKE_SECONDS (1..600), RECOMP_SHOT_EVERY,
// RECOMP_PAD_HOTPLUG_TEST (ms), RECOMP_QOS (darwin_qos.c), RECOMP_FPS_LOG and RECOMP_FRAME_CSV (mac_perf.m).
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

#include <SDL.h>
#include <SDL_syswm.h>

#include "apple_menu.h"
#include "apu_xaudio2.h"
#include "host_calc.h"
#include "kernel/kernel_file_activity.h"

double xbox_video_aspect(void);
void xbox_video_set_aspect(double want);   /* kernel_xbox.c: the Picture row, while the game runs */
#include "mac_host.h"
#include "common/boot.h"
#include "common/game_api.h"
#include "nv2a_metal/mtl_renderer.h"
#include "overlay.h"
#include "platform/darwin_qos.h"

#define GAME_STACK (16u << 20)
#define DEFAULT_W 1280
#define DEFAULT_H 720

static SDL_Window *s_window;
static void *s_layer;
static int s_win_w = DEFAULT_W, s_win_h = DEFAULT_H;
static int s_fullscreen, s_full_panel;
static Uint32 s_game_event = (Uint32)-1;

// ---- the quit path -------------------------------------------------------------------------------------------

static long long ms_now(void)
{
    return (long long)(clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1000000);
}

__attribute__((weak)) int game_quit_hold(int timeout_ms)
{
    (void)timeout_ms;
    return -1;
}

static void host_quit(const char *reason) __attribute__((noreturn));
static void host_quit(const char *reason)
{
    long long t0;
    int quiet, held;
    fprintf(stderr, "[apple] quit (%s)\n", reason);
    t0 = ms_now();
    held = game_quit_hold(10000);   // a save screen open: up to 10 s for it to close
    if (held == 1)
        fprintf(stderr, "[apple] quit: the game is held at a safe point (%lld ms)\n", ms_now() - t0);
    else if (held == 0)
        fprintf(stderr, "[apple] quit: TIMEOUT after %lld ms waiting for a safe point in the game\n", ms_now() - t0);
    game_settings_flush();
    xa2_pause(1);
    t0 = ms_now();
    quiet = xbox_file_wait_quiet_writers(500, 5000, 15000);   // a save still open for writing gets up to 15 s in all
    if (quiet)
        fprintf(stderr, "[apple] quit: waited %lld ms for the game's file writes\n", ms_now() - t0);
    else
        fprintf(stderr, "[apple] quit: TIMEOUT after %lld ms waiting for the game's file writes (%d still open for writing, the save may be cut)\n",
                ms_now() - t0, xbox_file_writers_open());
    nv2a_mtl_wait_gpu(500);
    mac_perf_quit();
    fflush(stdout);
    fflush(stderr);
    _exit(0);
}

void overlay_host_quit(void)
{
    host_quit("Exit Game");
}

// ---- window, full screen, Metal layer ------------------------------------------------------------------------

static void *cocoa_window(void)
{
    SDL_SysWMinfo info;
    SDL_VERSION(&info.version);
    if (!s_window || !SDL_GetWindowWMInfo(s_window, &info) || info.subsystem != SDL_SYSWM_COCOA)
        return NULL;
    return (void *)info.info.cocoa.window;
}

void apple_set_fullscreen(int on)
{
    on = on != 0;
    if (!s_window || on == s_fullscreen)
        return;
    if (on) {
        s_full_panel = apple_window_notch_on();
        if (s_full_panel) {
            SDL_SetWindowBordered(s_window, SDL_FALSE);
            apple_window_full_panel(cocoa_window());
        } else {
            SDL_SetWindowFullscreen(s_window, SDL_WINDOW_FULLSCREEN_DESKTOP);
        }
    } else {
        if (s_full_panel)
            apple_window_restore(cocoa_window());
        else
            SDL_SetWindowFullscreen(s_window, 0);
        SDL_SetWindowBordered(s_window, SDL_TRUE);
        SDL_SetWindowSize(s_window, s_win_w, s_win_h);
        SDL_SetWindowPosition(s_window, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);
        if (s_full_panel)
            apple_window_resize(cocoa_window(), s_win_w, s_win_h);   // SDL still thinks the window has this size
    }
    s_fullscreen = on;
    fprintf(stderr, "[apple] full screen %s\n", on ? "on" : "off");
}

int apple_is_fullscreen(void)
{
    return s_fullscreen;
}

void overlay_host_fullscreen(int on)
{
    apple_set_fullscreen(on);
}

// The renderer asks for the layer from its own thread at its first frame; it was made at boot (NULL = headless).
void *nv2a_mtl_host_layer(void)
{
    return s_layer;
}

/* The Picture row (RECOMP_SCREEN) -> the picture's shape for the game: RECOMP_ASPECT, and 4:3 turns widescreen off.
 * Set before the game starts, which reads both once. A RECOMP_* value set by hand wins. */
/* Picture: the shape the Picture row asks for on this display (4:3 included: the widescreen flag stays on, the title
 * draws the same picture either way, and 4:3 is then just the shape). */
static double picture_aspect(const char *screen, int say)
{
    SDL_DisplayMode mode = { 0 };
    double aspect;
    if (SDL_GetDesktopDisplayMode(0, &mode) != 0)
        mode.w = mode.h = 0;
    aspect = hc_picture_aspect(screen, mode.w, mode.h);
    if (say)
        fprintf(stderr, "[apple] picture %s: %.3f (display %dx%d)\n", screen ? screen : "16:9", aspect, mode.w, mode.h);
    return aspect;
}

static void set_picture_shape(void)
{
    char text[32];
    snprintf(text, sizeof text, "%.6f", picture_aspect(getenv("RECOMP_SCREEN"), 1));
    setenv("RECOMP_ASPECT", text, 0);
}

/* The settings menu's Picture row, while the game runs. */
void game_picture_set(const char *screen)
{
    xbox_video_set_aspect(picture_aspect(screen, 1));
}

static void make_window(void)
{
    SDL_MetalView view;
    hc_window_size(getenv("RECOMP_WINDOW"), &s_win_w, &s_win_h);
    s_window = SDL_CreateWindow(game_title(), SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, s_win_w, s_win_h,
                                SDL_WINDOW_METAL | SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI);
    if (!s_window) {
        fprintf(stderr, "[apple] Metal window: %s\n", SDL_GetError());
        return;
    }
    view = SDL_Metal_CreateView(s_window);
    s_layer = view ? SDL_Metal_GetLayer(view) : NULL;
    if (!s_layer)
        fprintf(stderr, "[apple] Metal view: %s\n", SDL_GetError());
}

// ---- the game thread -----------------------------------------------------------------------------------------

static void *game_thread(void *arg)
{
    SDL_Event done;
    (void)arg;
    pthread_setname_np("game");
    xbox_apple_thread_qos(0);           // a NORMAL thread: user-interactive, relative -1
    SDL_zero(done);
    done.type = s_game_event;
    done.user.code = game_main();
    SDL_PushEvent(&done);
    return NULL;
}

static int start_game(void)
{
    pthread_attr_t attr;
    pthread_t t;
    int rc;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, GAME_STACK);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    rc = pthread_create(&t, &attr, game_thread, NULL);
    pthread_attr_destroy(&attr);
    return rc == 0;
}

// ---- RECOMP_PAD_HOTPLUG_TEST: a virtual pad comes and goes every N ms (pad hotplug stress) ------------------------

static long s_hotplug_ms;
static Uint64 s_hotplug_next;

static void pad_churn_step(Uint64 now)
{
    if (!s_hotplug_ms || now < s_hotplug_next)
        return;
    s_hotplug_next = now + (Uint64)s_hotplug_ms;
    for (int i = 0; i < SDL_NumJoysticks(); i++)
        if (SDL_JoystickIsVirtual(i)) {
            SDL_JoystickDetachVirtual(i);
            return;
        }
    {
        SDL_VirtualJoystickDesc d;
        SDL_zero(d);
        d.version = SDL_VIRTUAL_JOYSTICK_DESC_VERSION;
        d.type = SDL_JOYSTICK_TYPE_GAMECONTROLLER;
        d.naxes = SDL_CONTROLLER_AXIS_MAX;
        d.nbuttons = SDL_CONTROLLER_BUTTON_MAX;
        d.name = "Hotplug test";
        if (SDL_JoystickAttachVirtualEx(&d) < 0)
            fprintf(stderr, "[apple] hotplug test: %s\n", SDL_GetError());
    }
}

// ---- the event loop ------------------------------------------------------------------------------------------

static int handle(const SDL_Event *e)
{
    if (e->type == SDL_WINDOWEVENT && e->window.event == SDL_WINDOWEVENT_FOCUS_GAINED)
        fprintf(stderr, "[apple] window focus gained\n");
    else if (e->type == SDL_WINDOWEVENT && e->window.event == SDL_WINDOWEVENT_FOCUS_LOST)
        fprintf(stderr, "[apple] window focus lost\n");
    else if (e->type == SDL_CONTROLLERDEVICEADDED)
        fprintf(stderr, "[apple] controller added\n");
    else if (e->type == SDL_CONTROLLERDEVICEREMOVED)
        fprintf(stderr, "[apple] controller removed\n");

    if (overlay_sdl_event(e))
        return -1;
    if (e->type == SDL_QUIT) {
        fprintf(stderr, "[apple] window closed\n");
        host_quit("window closed");
    }
    if (e->type == s_game_event)
        return e->user.code;
    if (e->type == SDL_KEYDOWN && !e->key.repeat) {
        const SDL_Keysym *k = &e->key.keysym;
        if (k->scancode == SDL_SCANCODE_F11) {
            apple_set_fullscreen(!s_fullscreen);
        } else if (k->scancode == SDL_SCANCODE_F && (k->mod & KMOD_GUI) && (k->mod & KMOD_ALT)) {
            nv2a_mtl_fps_overlay = !nv2a_mtl_fps_overlay;
            fprintf(stderr, "[fps] show_frame_rate=%d\n", nv2a_mtl_fps_overlay ? 1 : 0);
        }
    }
    return -1;
}

/* Dev only: RECOMP_SHOT_EVERY=<seconds> with RECOMP_SHOT_DIR=<dir> asks the renderer for a picture of the shown frame
 * every <seconds> of wall time (<dir>/t<seconds>.bmp): a record of a bring-up run with no one watching. */
void nv2a_mtl_shot(const char *stem);
static void timed_shot(Uint64 now)
{
    static long every = -1;
    static Uint64 t0, next;
    const char *dir = getenv("RECOMP_SHOT_DIR");
    if (every < 0) {
        every = hc_number_in(getenv("RECOMP_SHOT_EVERY"), 1, 600);
        t0 = now;
        next = now + (Uint64)every * 1000;
    }
    if (!every || !dir || now < next)
        return;
    char stem[600];
    snprintf(stem, sizeof stem, "%s/t%04llu", dir, (unsigned long long)((now - t0) / 1000));
    nv2a_mtl_shot(stem);
    next += (Uint64)every * 1000;
}

/* The settings menu's Resolution Scale help asks for the display's native pixels from the render thread: kept here,
 * read again once a second on the main thread (the window may move to another display). */
static uint64_t s_disp;   /* width << 32 | height, one atomic word: a reader never pairs an old width with a new height */
int overlay_host_display_pixels(int *width, int *height)
{
    uint64_t v = __atomic_load_n(&s_disp, __ATOMIC_ACQUIRE);
    if (!v)
        return 0;
    *width = (int)(v >> 32);
    *height = (int)(v & 0xFFFFFFFFu);
    return 1;
}

void overlay_host_cursor(int shown)
{
    apple_cursor_show(shown);
}

static void display_pixels_refresh(Uint64 now)
{
    static Uint64 next;
    int w = 0, h = 0;
    uint64_t v;
    if (now < next)
        return;
    next = now + 1000;
    if (!apple_display_native_pixels(cocoa_window(), &w, &h) || w <= 0 || h <= 0)
        return;
    v = (uint64_t)(uint32_t)w << 32 | (uint32_t)h;
    if (v == __atomic_load_n(&s_disp, __ATOMIC_ACQUIRE))
        return;
    __atomic_store_n(&s_disp, v, __ATOMIC_RELEASE);
    fprintf(stderr, "[apple] display native pixels %dx%d\n", w, h);
}

static int run_loop(Uint64 smoke_at)
{
    for (;;) {
        SDL_Event e;
        Uint64 now = SDL_GetTicks64();
        int rc;
        if (smoke_at && now >= smoke_at) {
            fprintf(stderr, "[apple] smoke time limit reached\n");
            host_quit("smoke timer");
        }
        overlay_main_tick();
        display_pixels_refresh(now);
        pad_churn_step(now);
        timed_shot(now);
        if (!SDL_WaitEventTimeout(&e, overlay_input_blocked() ? 16 : 50))
            continue;
        rc = handle(&e);
        if (rc >= 0)
            return rc;
    }
}

int main(int argc, char **argv)
{
    const char *smoke;
    long smoke_s;
    (void)argc;
    (void)argv;

    apple_player_setup();
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
    apple_pads_background();
    apple_no_app_nap();
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMECONTROLLER) != 0) {
        fprintf(stderr, "[apple] SDL video: %s\n", SDL_GetError());
        return 1;
    }
    if (!apple_player_has_game()) {
        fprintf(stderr, "[apple] no game files: %s/default.xbe\n", game_dir());
        char text[256];
        snprintf(text, sizeof text, "The game files are not installed.\n\nInstall %s with its installer, then open "
                 "the game again.", game_title());
        recomp_error_box(text);
        return 1;
    }
    display_pixels_refresh(SDL_GetTicks64());   /* before the settings: Resolution Scale starts at this display's best step */
    overlay_settings_load();
    set_picture_shape();
#ifdef OVERLAY_PREFIX
    if (getenv(OVERLAY_PREFIX "_OVERLAY_SHOT"))    /* the renderer (a library without the prefix) keeps the drawable */
        setenv("RECOMP_OVERLAY_SHOT", "1", 0);
#endif
    game_pad_setup();

    if (__builtin_available(macOS 14, *))
        fprintf(stderr, "[apple] renderer: Metal\n");
    else
        fprintf(stderr, "[apple] the Metal renderer needs macOS 14 / iOS 17\n");

    if (!hc_flag(getenv("RECOMP_VK_HEADLESS"), 0))
        make_window();

    apple_menu_install(s_window);
    overlay_init(s_window);
    nv2a_mtl_overlay_warm = overlay_warm_metal;
    nv2a_mtl_overlay_hook = mac_perf_init() ? mac_perf_flip : overlay_present_metal;
    if (s_window && hc_flag(getenv("RECOMP_FULLSCREEN"), 1))
        apple_set_fullscreen(1);

    s_game_event = SDL_RegisterEvents(1);
    if (s_game_event == (Uint32)-1 || !start_game()) {
        fprintf(stderr, "[FATAL] cannot start the game thread\n");
        return 1;
    }
    mac_perf_start();
    s_hotplug_ms = hc_number_in(getenv("RECOMP_PAD_HOTPLUG_TEST"), 1, 3600000);
    s_hotplug_next = SDL_GetTicks64() + (Uint64)s_hotplug_ms;
    smoke = getenv("RECOMP_SMOKE_SECONDS");
    smoke_s = hc_number_in(smoke, 1, 600);
    if (smoke && *smoke && !smoke_s)
        fprintf(stderr, "[apple] WARNING: RECOMP_SMOKE_SECONDS=%s ignored: not a whole number from 1 to 600. This run has NO "
                "time limit\n", smoke);
    return run_loop(smoke_s ? SDL_GetTicks64() + (Uint64)smoke_s * 1000 : 0);
}
