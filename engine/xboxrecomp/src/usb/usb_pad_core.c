/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 sanyokkua and contributors */
/* usb_pad_core.c -- see usb_pad_core.h. */
#include "usb_pad_core.h"

#include <stdlib.h>
#include <string.h>

static void put16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)(v >> 8);
}

void usb_pad_build_report(uint8_t out[USB_PAD_REPORT_LEN], uint16_t buttons,
                          const uint8_t analog[8], const int16_t sticks[4])
{
    int i;

    memset(out, 0, USB_PAD_REPORT_LEN);
    out[1] = USB_PAD_REPORT_LEN;
    out[2] = (uint8_t)(buttons & 0xFFu);
    out[3] = (uint8_t)(buttons >> 8);
    for (i = 0; analog && i < 8; i++)
        out[4 + i] = analog[i];
    for (i = 0; sticks && i < 4; i++)
        put16(&out[12 + 2 * i], (uint16_t)sticks[i]);
}

int usb_pad_parse_rumble(const uint8_t *buf, int len, uint16_t *left, uint16_t *right)
{
    if (!buf || len < 6 || buf[0] != 0 || buf[1] < 6)
        return 0;
    *left  = (uint16_t)(buf[2] | (buf[3] << 8));
    *right = (uint16_t)(buf[4] | (buf[5] << 8));
    return 1;
}

/* Name -> where it goes. Digital entries carry their byte-2 bit, analog
 * entries their index in bytes 4..11. */
static const struct { const char *name; uint8_t digital; int8_t analog; } k_names[] = {
    { "up", 0x01, -1 }, { "down", 0x02, -1 }, { "left", 0x04, -1 }, { "right", 0x08, -1 },
    { "start", 0x10, -1 }, { "back", 0x20, -1 }, { "lthumb", 0x40, -1 }, { "rthumb", 0x80, -1 },
    { "a", 0, 0 }, { "b", 0, 1 }, { "x", 0, 2 }, { "y", 0, 3 },
    { "black", 0, 4 }, { "white", 0, 5 }, { "lt", 0, 6 }, { "rt", 0, 7 },
};

int usb_pad_button(const char *name, size_t n, int allow_thumbs, UsbPadButtons *b)
{
    size_t i;

    for (i = 0; i < sizeof k_names / sizeof k_names[0]; i++) {
        if (strlen(k_names[i].name) != n || strncmp(k_names[i].name, name, n) != 0)
            continue;
        if (!allow_thumbs && (k_names[i].digital & 0xC0u))
            return 0;
        if (k_names[i].analog >= 0)
            b->analog[k_names[i].analog] = 0xFF;
        else
            b->digital |= k_names[i].digital;
        return 1;
    }
    return 0;
}

void usb_pad_buttons(const char *s, const char *end, int allow_thumbs, UsbPadButtons *b)
{
    if (!end)
        end = s + strlen(s);
    while (s < end) {
        const char *plus = s;
        while (plus < end && *plus != '+')
            plus++;
        usb_pad_button(s, (size_t)(plus - s), allow_thumbs, b);
        s = (plus < end) ? plus + 1 : end;
    }
}

/* "lx=<v>" etc. in [s, end) into the step; 0 when malformed. */
static int parse_stick(const char *s, const char *end, UsbPadStep *st)
{
    static const char *const axes[4] = { "lx", "ly", "rx", "ry" };
    char buf[16], *stop;
    size_t n = (size_t)(end - s);
    long v;
    int i;

    if (n < 4 || n >= sizeof buf || s[2] != '=')
        return 0;
    memcpy(buf, s, n);
    buf[n] = 0;
    for (i = 0; i < 4 && strncmp(buf, axes[i], 2) != 0; i++)
        ;
    if (i == 4 || !(buf[3] == '-' || (buf[3] >= '0' && buf[3] <= '9')))
        return 0;
    v = strtol(buf + 3, &stop, 10);
    if (*stop || v < -32768 || v > 32767)
        return 0;
    st->stick[i] = (int16_t)v;
    st->stick_mask |= (uint8_t)(1u << i);
    return 1;
}

/* A step's <buttons> field: button names and stick values joined by '+'. 0 on a bad stick. */
static int parse_step_inputs(const char *s, const char *end, UsbPadStep *st)
{
    while (s < end) {
        const char *plus = s;
        while (plus < end && *plus != '+')
            plus++;
        if (memchr(s, '=', (size_t)(plus - s))) {
            if (!parse_stick(s, plus, st))
                return 0;
        } else {
            usb_pad_button(s, (size_t)(plus - s), 1, &st->buttons);
        }
        s = (plus < end) ? plus + 1 : end;
    }
    return 1;
}

/* Decimal ms in [s, end): digits only, 0..2^31-1. 0 when not. */
static int parse_ms(const char *s, const char *end, uint32_t *out)
{
    uint64_t v = 0;

    if (s >= end)
        return 0;
    for (; s < end; s++) {
        if (*s < '0' || *s > '9')
            return 0;
        v = v * 10u + (uint64_t)(*s - '0');
        if (v > 0x7FFFFFFFu)
            return 0;
    }
    *out = (uint32_t)v;
    return 1;
}

int usb_pad_script_parse(const char *text, UsbPadStep *steps, int max)
{
    int n = 0;

    while (text && *text) {
        const char *step_end = strchr(text, ',');
        const char *c1, *c2;
        UsbPadStep s;

        if (!step_end)
            step_end = text + strlen(text);
        c1 = memchr(text, ':', (size_t)(step_end - text));
        c2 = c1 ? memchr(c1 + 1, ':', (size_t)(step_end - c1 - 1)) : NULL;
        if (!c2)
            return USB_PAD_SCRIPT_BAD_STEP;     /* a field missing: no prefix runs */
        memset(&s, 0, sizeof s);
        if (!parse_ms(text, c1, &s.t) || !parse_ms(c2 + 1, step_end, &s.hold))
            return USB_PAD_SCRIPT_BAD_TIME;
        if (!parse_step_inputs(c1 + 1, c2, &s))
            return USB_PAD_SCRIPT_BAD_STICK;
        if (n < max)
            steps[n] = s;
        n++;
        text = *step_end ? step_end + 1 : step_end;
    }
    return n;
}

int usb_pad_step_active(const UsbPadStep *s, uint32_t now)
{
    return now >= s->t && now - s->t < s->hold;
}

void usb_pad_press(const UsbPadButtons *b, uint8_t report[USB_PAD_REPORT_LEN])
{
    int i;

    report[2] |= b->digital;
    for (i = 0; i < 8; i++)
        report[4 + i] |= b->analog[i];
}

void usb_pad_step_press(const UsbPadStep *s, uint8_t report[USB_PAD_REPORT_LEN])
{
    int i;

    usb_pad_press(&s->buttons, report);
    for (i = 0; i < 4; i++) {
        if (s->stick_mask & (1u << i)) {
            report[12 + 2 * i] = (uint8_t)((uint16_t)s->stick[i] & 0xFFu);
            report[13 + 2 * i] = (uint8_t)((uint16_t)s->stick[i] >> 8);
        }
    }
}

void usb_pad_cmd_parse(const char *line, UsbPadButtons *b, uint32_t *hold_ms)
{
    const char *end = line + strcspn(line, ":\r\n");

    memset(b, 0, sizeof *b);
    usb_pad_buttons(line, end, 0, b);
    *hold_ms = (*end == ':') ? (uint32_t)strtoul(end + 1, NULL, 10) : 200u;
    if (!*hold_ms)
        *hold_ms = 200u;
}
