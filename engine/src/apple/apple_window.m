/*
 * apple_window.m -- fullscreen over the whole panel, the notch strip included
 * (v1.0.1, owner 2026-11-07 "чорні смуги"). macOS keeps a fullscreen window
 * (a Space or SDL's non-Space one) below the camera housing: a black strip
 * at the top of a 16:10 MacBook. Hiding the menu bar and the Dock and giving
 * the window the screen's whole frame puts the picture there too (the
 * camera covers a few pixels in the middle). The window is SDL's, borderless
 * (mac_main.c), not in fullscreen mode: AppKit keeps a fullscreen window's
 * frame. RECOMP_NOTCH=0: SDL's fullscreen as before.
 */
#import <AppKit/AppKit.h>
#import <objc/message.h>
#include <CoreGraphics/CoreGraphics.h>
#include <IOKit/graphics/IOGraphicsTypes.h>   /* kDisplayModeNativeFlag (a constant: no IOKit link) */

#include <stdio.h>
#include <stdlib.h>

/* After the launcher's execv the game image is not the app LaunchServices activated:
 * macOS 14+ cooperative activation ignores activateIgnoringOtherApps there, so ask with
 * -activate as well, and bring the window in front of the Finder's (owner 2026-11-07:
 * "треба мишою клацнути по екрану"). */
static void apple_activate(NSWindow *w)
{
    [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
    if ([NSApp respondsToSelector:@selector(activate)])
        [NSApp performSelector:@selector(activate)];
    [NSApp activateIgnoringOtherApps:YES];
    [[NSRunningApplication currentApplication] activateWithOptions:NSApplicationActivateAllWindows];
    [w makeKeyAndOrderFront:nil];
    [w orderFrontRegardless];
}

/* Pads keep sending while another app is in front (GameController's own switch; SDL's
 * JOYSTICK_ALLOW_BACKGROUND_EVENTS hint covers SDL's side). No link to the framework:
 * SDL has loaded it. Call before SDL_Init. */
void apple_pads_background(void)
{
    Class gc = NSClassFromString(@"GCController");
    if (gc && [gc respondsToSelector:@selector(setShouldMonitorBackgroundEvents:)]) {
        ((void (*)(id, SEL, BOOL))objc_msgSend)(gc, @selector(setShouldMonitorBackgroundEvents:), YES);
        fprintf(stderr, "[apple] pads monitored in the background\n");
    }
}

void apple_window_full_panel(void *nswindow)
{
    NSWindow *w = (__bridge NSWindow *)nswindow;
    NSScreen *sc;
    if (!w)
        return;
    sc = w.screen ? w.screen : [NSScreen mainScreen];
    if (!sc)
        return;
    [NSApp setPresentationOptions:NSApplicationPresentationHideDock | NSApplicationPresentationHideMenuBar];
    w.level = NSMainMenuWindowLevel + 1;
    /* No rim (owner 2026-11-09 "біла рамка"): macOS draws a 1 px light outline with the
     * shadow of every non-fullscreen window, borderless ones too; over the game it is a
     * white frame round the screen. */
    w.hasShadow = NO;
    w.opaque = YES;
    w.backgroundColor = NSColor.blackColor;
    [w setFrame:sc.frame display:YES];
    /* Key and active: macOS gives pad (GameController) and key input to the active app only. */
    apple_activate(w);
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 3 * NSEC_PER_SEC), dispatch_get_main_queue(), ^{
        if (!w.isKeyWindow || !NSApp.isActive)
            apple_activate(w);
        fprintf(stderr, "[apple] window key %d, app active %d (3 s)\n", (int)w.isKeyWindow, (int)NSApp.isActive);
    });
    fprintf(stderr, "[apple] window over the whole panel %.0fx%.0f pt (notch %.0f pt)\n",
            sc.frame.size.width, sc.frame.size.height,
            [sc respondsToSelector:@selector(safeAreaInsets)] ? sc.safeAreaInsets.top : 0.0);
}

int apple_window_notch_on(void)
{
    const char *e = getenv("RECOMP_NOTCH");
    return !(e && *e == '0');
}

/* Back to a normal window: menu bar and Dock, the normal window level and shadow (the full-panel window sat above the
 * menu bar, so it would otherwise float over every other app). */
void apple_window_restore(void *nswindow)
{
    NSWindow *w = (__bridge NSWindow *)nswindow;
    [NSApp setPresentationOptions:NSApplicationPresentationDefault];
    if (!w)
        return;
    w.level = NSNormalWindowLevel;
    w.hasShadow = YES;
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
