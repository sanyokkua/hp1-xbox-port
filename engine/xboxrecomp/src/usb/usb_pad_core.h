/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 sanyokkua and contributors */
/*
 * usb_pad_core.h -- the pure parts of the emulated Xbox pad: the 20-byte input
 * report, the 6-byte rumble report, and the scripted-button format of
 * RECOMP_PAD_SCRIPT / RECOMP_PAD2_SCRIPT / RECOMP_PAD_CMD. No I/O, no clock,
 * no globals, so the unit test can drive every byte (engine/tests/test_usb_pad.c).
 */
#ifndef XBOX_USB_PAD_CORE_H
#define XBOX_USB_PAD_CORE_H

#include <stddef.h>
#include <stdint.h>

#define USB_PAD_REPORT_LEN 20      /* input report size, bytes                  */
#define USB_PAD_SCRIPT_MAX 1024    /* steps one script may hold (a longer one is refused) */

/* Input report: 0 id, 1 length, 2 digital buttons (low byte of the button
 * word), 3 high byte of that word, 4..11 analog A B X Y Black White LT RT,
 * 12..19 sticks LX LY RX RY, signed 16-bit little-endian. */
void usb_pad_build_report(uint8_t out[USB_PAD_REPORT_LEN], uint16_t buttons,
                          const uint8_t analog[8], const int16_t sticks[4]);

/* Rumble report: needs len >= 6, byte 0 == 0 and byte 1 (its length) >= 6.
 * Returns 1 and the two motor speeds, or 0 when the buffer is not one. */
int usb_pad_parse_rumble(const uint8_t *buf, int len, uint16_t *left, uint16_t *right);

/* A set of buttons: digital bits for byte 2 and analog presses for 4..11. */
typedef struct {
    uint8_t digital;
    uint8_t analog[8];             /* 0xFF = pressed                            */
} UsbPadButtons;

/* Add the button called name[0..n) to b. Known names: up down left right start
 * back lthumb rthumb (digital) and a b x y black white lt rt (analog); the
 * thumb clicks only when allow_thumbs. Returns 0 for an unknown name. */
int usb_pad_button(const char *name, size_t n, int allow_thumbs, UsbPadButtons *b);

/* Parse "name+name+..." up to `end` (or the string's end when end is NULL).
 * Unknown names are skipped. */
void usb_pad_buttons(const char *s, const char *end, int allow_thumbs, UsbPadButtons *b);

/* One step of a script: the buttons (and sticks) are held while t <= now < t + hold. */
typedef struct {
    uint32_t      t, hold;         /* milliseconds                              */
    UsbPadButtons buttons;
    int16_t       stick[4];        /* LX LY RX RY, where stick_mask has the bit */
    uint8_t       stick_mask;      /* bit i: the step sets stick[i]             */
} UsbPadStep;

#define USB_PAD_SCRIPT_BAD_STICK (-1)   /* usb_pad_script_parse: a malformed stick value */
#define USB_PAD_SCRIPT_BAD_TIME  (-2)   /* usb_pad_script_parse: a time or hold not in 0..2^31-1 ms */
#define USB_PAD_SCRIPT_BAD_STEP  (-3)   /* usb_pad_script_parse: a step without all three fields */

/* "<t>:<buttons>:<hold>,..." -> steps; at most `max` are stored. <buttons> are
 * names joined by '+' (unknown names are skipped) and stick values: lx=<v>,
 * ly=<v>, rx=<v>, ry=<v>, v a signed decimal -32768..32767 (no '+' sign: '+'
 * joins names; ly=32767 is full up, as the pad reports it), e.g.
 * "1000:ly=32767+lx=-16000+a:2000". A stick is held for the step's hold like a
 * button and then left to the pad (centre without one). The whole script is
 * checked before the caller runs any of it: one bad step refuses all. A
 * trailing comma ends the script. Returns the
 * number of steps the script holds: more than `max` means it does not fit,
 * and the caller must refuse it (a cut script would run a different route).
 * Returns USB_PAD_SCRIPT_BAD_STICK when a stick token (one with '=') is not
 * one of the four names with a value in range, and USB_PAD_SCRIPT_BAD_TIME
 * when <t> or <hold> is not a decimal number of ms in 0..2^31-1, and
 * USB_PAD_SCRIPT_BAD_STEP when a step (an empty one too) lacks one of its
 * three colon-separated fields: the script must not run. */
int usb_pad_script_parse(const char *text, UsbPadStep *steps, int max);

/* Apply a held step to an input report: its buttons ORed in, its sticks set. */
void usb_pad_step_press(const UsbPadStep *s, uint8_t report[USB_PAD_REPORT_LEN]);

/* 1 while the step is held at `now` (ms). */
int usb_pad_step_active(const UsbPadStep *s, uint32_t now);

/* OR the buttons into an input report. */
void usb_pad_press(const UsbPadButtons *b, uint8_t report[USB_PAD_REPORT_LEN]);

/* RECOMP_PAD_CMD's line, "buttons[:hold_ms]", thumb clicks not accepted;
 * hold defaults to 200 ms. */
void usb_pad_cmd_parse(const char *line, UsbPadButtons *b, uint32_t *hold_ms);

#endif /* XBOX_USB_PAD_CORE_H */
