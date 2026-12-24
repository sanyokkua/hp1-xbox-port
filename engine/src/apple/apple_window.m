/* SPDX-License-Identifier: MIT */
/*
 * apple_window.m -- window helpers of the Mac host.
 * The full-panel (notch) window, its activation, pads in the background, and small display helpers.
 */
#import <AppKit/AppKit.h>
#import <objc/message.h>
#include <CoreGraphics/CoreGraphics.h>
#include <IOKit/graphics/IOGraphicsTypes.h>   /* kDisplayModeNativeFlag (a constant: no IOKit link) */

#include <stdio.h>
#include <stdlib.h>

/* ---- Focus after the launcher hands off ----
 * The launcher execs the game, so the game process is not the app LaunchServices activated, and its window does not
 * get keyboard focus by itself. Keys and controller input reach the active app only, so the helpers below restore
 * keyboard focus to the game window. Main thread only. */

/* Send one activation request, picked by OS version: -activate from macOS 14 on, where activation is cooperative,
 * and -activateIgnoringOtherApps: on older systems. The request completes later or is refused; its outcome is seen
 * by the focus watch below. */
static void host_request_activation(NSApplication *app)
{
    [app setActivationPolicy:NSApplicationActivationPolicyRegular];
    if (@available(macOS 14.0, *)) {
        [app activate];
    } else {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
        [app activateIgnoringOtherApps:YES];
#pragma clang diagnostic pop
    }
}

/* Restores keyboard focus to `w` after the launcher handoff: request activation, then make `w` the key window and
 * put it in front of every other window right away, so the game is visible while the request is pending. */
static void host_take_focus(NSWindow *w)
{
    host_request_activation(NSApplication.sharedApplication);
    [w makeKeyAndOrderFront:nil];
    [w orderFrontRegardless];
}

/* Background controller input. Called once from mac_main.c, before SDL_Init. GCController and its class method
 * setShouldMonitorBackgroundEvents: (macOS 11.3+) are looked up by name at that moment, so the host links no
 * GameController framework. If the class or the method is missing, nothing is changed and nothing is logged:
 * controllers then reach the game only while it is the active app. */
void apple_pads_background(void)
{
    Class gc = NSClassFromString(@"GCController");
    SEL sel = NSSelectorFromString(@"setShouldMonitorBackgroundEvents:");
    if (!gc || ![gc respondsToSelector:sel])
        return;
    ((void (*)(id, SEL, BOOL))objc_msgSend)(gc, sel, YES);
    fprintf(stderr, "[apple] GameController focus policy enabled\n");
}

/* No App Nap: macOS slows an installed app whose window nobody sees (locked screen, another space) after about 30 s,
 * from 60 to about 40 fps, sound and movies with it. The activity is held until the process ends; the Mac's own idle
 * sleep stays as the player set it. */
void apple_no_app_nap(void)
{
    static id<NSObject> activity;
    if (!activity)
        activity = [[NSProcessInfo processInfo]
            beginActivityWithOptions:NSActivityUserInitiatedAllowingIdleSystemSleep | NSActivityLatencyCritical
                              reason:@"The game is running"];
}

/* The focus watch: armed by each switch to the full-panel window, driven by AppKit's focus notifications.
 *  - the app or the window losing focus while armed: one early recovery request (host_take_focus);
 *  - the app active with the window key: logged once, the watch stays armed, since the launcher can still take
 *    focus while it exits;
 *  - the deadline, FOCUS_WATCH_SECONDS after arming: a recovery request if focus is not held then, a log line with
 *    the outcome, and the watch ends.
 * apple_window_restore() and a newer switch end it early. */
#define FOCUS_WATCH_SECONDS 3.0

static struct {
    __weak NSWindow *window;
    NSMutableArray *observers;          /* NSNotificationCenter tokens */
    NSTimer *deadline;
    BOOL early_recovery_used, settled_logged;
    CFAbsoluteTime armed_at;
} s_focus;

static BOOL host_has_focus(NSWindow *w)
{
    return w.isKeyWindow && NSApp.isActive;
}

static void host_focus_watch_end(void)
{
    for (id token in s_focus.observers)
        [NSNotificationCenter.defaultCenter removeObserver:token];
    [s_focus.deadline invalidate];
    s_focus.observers = nil;
    s_focus.deadline = nil;
    s_focus.window = nil;
}

static void host_focus_event(NSNotification *note)
{
    NSWindow *w = s_focus.window;
    if (!w)
        return;
    if (host_has_focus(w)) {
        if (!s_focus.settled_logged) {
            s_focus.settled_logged = YES;
            fprintf(stderr, "[apple] focus watch: settled after %.0f ms\n",
                    (CFAbsoluteTimeGetCurrent() - s_focus.armed_at) * 1000.0);
        }
        return;
    }
    BOOL lost = [note.name isEqualToString:NSApplicationDidResignActiveNotification]
             || [note.name isEqualToString:NSWindowDidResignKeyNotification];
    if (lost && !s_focus.early_recovery_used) {
        s_focus.early_recovery_used = YES;
        fprintf(stderr, "[apple] focus watch: lost (%s), asking again\n", note.name.UTF8String);
        host_take_focus(w);
    }
}

static void host_focus_deadline(void)
{
    NSWindow *w = s_focus.window;
    if (w) {
        BOOL key = w.isKeyWindow, active = NSApp.isActive, held = key && active;
        if (!held)
            host_take_focus(w);
        fprintf(stderr, "[apple] focus watch: deadline key_window=%d app_active=%d recovery=%s\n", key ? 1 : 0,
                active ? 1 : 0, held ? "none" : "requested");
    }
    host_focus_watch_end();
}

static void host_focus_watch_start(NSWindow *w)
{
    NSNotificationCenter *nc = NSNotificationCenter.defaultCenter;
    NSArray<NSNotificationName> *app_names = @[ NSApplicationDidBecomeActiveNotification,
                                                NSApplicationDidResignActiveNotification ];
    NSArray<NSNotificationName> *window_names = @[ NSWindowDidBecomeKeyNotification,
                                                   NSWindowDidResignKeyNotification ];
    void (^handler)(NSNotification *) = ^(NSNotification *note) { host_focus_event(note); };

    host_focus_watch_end();
    s_focus.window = w;
    s_focus.early_recovery_used = NO;
    s_focus.settled_logged = NO;
    s_focus.armed_at = CFAbsoluteTimeGetCurrent();
    s_focus.observers = [NSMutableArray array];
    for (NSNotificationName name in app_names)
        [s_focus.observers addObject:[nc addObserverForName:name object:NSApp queue:NSOperationQueue.mainQueue
                                                 usingBlock:handler]];
    for (NSNotificationName name in window_names)
        [s_focus.observers addObject:[nc addObserverForName:name object:w queue:NSOperationQueue.mainQueue
                                                 usingBlock:handler]];
    s_focus.deadline = [NSTimer scheduledTimerWithTimeInterval:FOCUS_WATCH_SECONDS repeats:NO
                                                         block:^(NSTimer *t) { (void)t; host_focus_deadline(); }];
}

/* ---- Presentation states ----
 * What the game window looks like in each mode, as data; host_present() applies one. */
typedef struct {
    NSApplicationPresentationOptions app_options;
    NSWindowLevel level;
    BOOL shadow;
    BOOL black_opaque;     /* an opaque black window background (no light shows at the edges) */
    BOOL whole_screen;     /* frame = the screen's full frame, the strips beside the camera housing included */
} HostPresentation;

/* Over the whole panel: no Dock or menu bar, one level above the menu bar. No shadow, because AppKit outlines a
 * shadowed window with a thin light line that showed as a rim around the picture. */
static const HostPresentation kPresentFullPanel = {
    NSApplicationPresentationHideDock | NSApplicationPresentationHideMenuBar,
    NSMainMenuWindowLevel + 1, NO, YES, YES,
};

/* Back to an ordinary window: menu bar and Dock, normal level and shadow (left above the menu bar, the window would
 * float over every other app). Background and frame are left alone: SDL and apple_window_resize() own them. */
static const HostPresentation kPresentWindowed = {
    NSApplicationPresentationDefault, NSNormalWindowLevel, YES, NO, NO,
};

/* Applies `p`. The app's presentation options go first: AppKit hides or shows the menu bar and Dock for the whole
 * app, and the window level and frame chosen next assume that state. The frame comes last, once the window is at
 * its level, so nothing places it under the menu bar meanwhile. */
static void host_present(NSWindow *w, NSScreen *sc, const HostPresentation *p)
{
    NSApp.presentationOptions = p->app_options;
    if (!w)
        return;
    w.level = p->level;
    w.hasShadow = p->shadow;
    if (p->black_opaque) {
        w.opaque = YES;
        w.backgroundColor = NSColor.blackColor;
    }
    if (p->whole_screen && sc)
        [w setFrame:sc.frame display:YES];
}

/* Full screen over the whole panel, taken instead of SDL's desktop full screen when apple_window_notch_on() returns
 * 1. The caller passes the already borderless SDL window; main thread. apple_window_restore() undoes it. */
void apple_window_full_panel(void *nswindow)
{
    NSWindow *w = (__bridge NSWindow *)nswindow;
    NSScreen *sc = w ? (w.screen ? w.screen : NSScreen.mainScreen) : nil;
    if (!w || !sc)
        return;
    host_present(w, sc, &kPresentFullPanel);
    CGFloat top_inset = 0;
    if (@available(macOS 12.0, *))
        top_inset = sc.safeAreaInsets.top;
    fprintf(stderr, "[apple] display points width=%.0f height=%.0f top_inset=%.0f\n", sc.frame.size.width,
            sc.frame.size.height, (double)top_inset);
    host_take_focus(w);
    host_focus_watch_start(w);
}

/* The full-panel window for full screen: on unless RECOMP_NOTCH starts with '0' (then SDL's desktop full screen). */
int apple_window_notch_on(void)
{
    const char *e = getenv("RECOMP_NOTCH");
    return !(e && e[0] == '0');
}

/* Back to a normal window after the full-panel one. */
void apple_window_restore(void *nswindow)
{
    host_focus_watch_end();
    host_present((__bridge NSWindow *)nswindow, nil, &kPresentWindowed);
}

/* Back in a window after the full-panel one: the size the player's window had (the window is SDL's, and SDL does not
 * know that apple_window_full_panel() gave it the whole panel, so SDL_SetWindowSize(w, h) finds nothing to change). */
void apple_window_resize(void *nswindow, int width_pt, int height_pt)
{
    NSWindow *w = (__bridge NSWindow *)nswindow;
    if (!w || width_pt < 1 || height_pt < 1)
        return;
    [w setContentSize:NSMakeSize(width_pt, height_pt)];
    [w center];
}

/* The native pixels of the display the window is on (the panel's own pixels, not the "looks like" points; macOS
 * flags that mode kDisplayModeNativeFlag, and the largest mode can be a scaled one), for the settings menu's
 * Resolution Scale help (porting-kit docs/settings-overlay.md, "Resolution Scale"). No native flag (some TVs): the
 * current mode's pixels. Main thread. 1 = filled. */
int apple_display_native_pixels(void *nswindow, int *width, int *height)
{
    @autoreleasepool {     /* called from the C event loop once a second: its temporaries go with each call */
    NSWindow *w = (__bridge NSWindow *)nswindow;
    NSScreen *sc = (w && w.screen) ? w.screen : [NSScreen mainScreen];
    NSNumber *num = sc ? sc.deviceDescription[@"NSScreenNumber"] : nil;
    CGDirectDisplayID d = num ? (CGDirectDisplayID)num.unsignedIntValue : CGMainDisplayID();
    const void *k[] = { kCGDisplayShowDuplicateLowResolutionModes }, *v[] = { kCFBooleanTrue };
    CFDictionaryRef opt = CFDictionaryCreate(NULL, k, v, 1, &kCFTypeDictionaryKeyCallBacks,
                                             &kCFTypeDictionaryValueCallBacks);
    CFArrayRef modes = CGDisplayCopyAllDisplayModes(d, opt);
    int ok = 0;
    CFRelease(opt);
    for (CFIndex i = 0; modes && i < CFArrayGetCount(modes) && !ok; i++) {
        CGDisplayModeRef m = (CGDisplayModeRef)CFArrayGetValueAtIndex(modes, i);
        if (CGDisplayModeGetIOFlags(m) & kDisplayModeNativeFlag) {
            *width = (int)CGDisplayModeGetPixelWidth(m);
            *height = (int)CGDisplayModeGetPixelHeight(m);
            ok = 1;
        }
    }
    if (modes)
        CFRelease(modes);
    if (!ok) {
        CGDisplayModeRef m = CGDisplayCopyDisplayMode(d);
        if (m) {
            *width = (int)CGDisplayModeGetPixelWidth(m);
            *height = (int)CGDisplayModeGetPixelHeight(m);
            CGDisplayModeRelease(m);
            ok = 1;
        }
    }
    return ok;
    }
}

/* 1 when the pointer is over the game's picture: the content of the app's key (or main) window, on screen. Not over
 * the menu bar, the title bar or another app's window beside a game window. */
static int apple_cursor_over_game(void)
{
    NSWindow *w = NSApp.keyWindow ? NSApp.keyWindow : NSApp.mainWindow;
    NSPoint p = [NSEvent mouseLocation];
    if (!w || !w.isVisible || !w.contentView)
        return 0;
    if ([NSWindow windowNumberAtPoint:p belowWindowWithWindowNumber:0] != w.windowNumber)
        return 0;   /* another window (the menu bar's, another app's) is on top there */
    return NSPointInRect(p, [w convertRectToScreen:[w.contentView convertRect:w.contentView.bounds toView:nil]]);
}

/* The settings menu's mouse pointer (overlay.h, overlay_host_cursor): SDL hides it with cursor rects, which apply only
 * when the mouse moves, so a still mouse stayed visible over the game after the start, a switch to full screen or
 * Cmd+Tab back. Hidden now until the mouse moves, but only while it is over the game's picture: over the menu bar or
 * the title bar of a window it stays (it used to go there too, until moved). From the first move on SDL's rects keep
 * it hidden over the game and shown elsewhere. Main thread. */
void apple_cursor_show(int shown)
{
    /* set on every call: a hide from an earlier call (full screen) is taken back once the pointer is outside the
     * game (F11 to a window that no longer reaches a still mouse) */
    [NSCursor setHiddenUntilMouseMoves:(!shown && apple_cursor_over_game()) ? YES : NO];
}
