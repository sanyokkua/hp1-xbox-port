/*
 * usb_gamepad.c -- an Xbox controller, as the console's USB stack expects it.
 *
 * Descriptors and the input report, from the USB 2.0 specification for the
 * standard requests and from the device's own published interface class for
 * the rest. The gamepad is not a HID device: it reports interface class 0x58
 * subclass 0x42, which is Microsoft's own, and its report has a fixed layout
 * rather than one described by a HID report descriptor. That is why there is
 * no report descriptor here and why nothing asks for one.
 *
 * Input comes from the host through the existing xbox_input layer, so a real
 * pad plugged into the PC drives this one.
 */
#include "usb_gamepad.h"
#include "usb_pad_core.h"

#include <stdio.h>
#include <stdlib.h>

#include <string.h>

/* ---- descriptors ------------------------------------------------------- */

static const uint8_t s_device_desc[18] = {
    18,             /* bLength                                    */
    0x01,           /* bDescriptorType: DEVICE                    */
    0x10, 0x01,     /* bcdUSB 1.10                                */
    0x00,           /* bDeviceClass: per interface                */
    0x00,           /* bDeviceSubClass                            */
    0x00,           /* bDeviceProtocol                            */
    0x08,           /* bMaxPacketSize0: 8                         */
    0x5E, 0x04,     /* idVendor  0x045E Microsoft                 */
    0x89, 0x02,     /* idProduct 0x0289 Controller S              */
    0x21, 0x01,     /* bcdDevice                                  */
    0x00,           /* iManufacturer: none                        */
    0x00,           /* iProduct: none                             */
    0x00,           /* iSerialNumber: none                        */
    0x01            /* bNumConfigurations                         */
};

/* Configuration, interface and both endpoints, in the one block a
 * GET_DESCRIPTOR(CONFIGURATION) returns. wTotalLength covers all of it. */
static const uint8_t s_config_desc[32] = {
    /* configuration */
    9, 0x02, 32, 0x00, 0x01, 0x01, 0x00, 0x80, 50,
    /* interface: class 0x58 subclass 0x42, the Xbox gamepad's own */
    9, 0x04, 0x00, 0x00, 0x02, 0x58, 0x42, 0x00, 0x00,
    /* endpoint 0x81 IN, interrupt, 32 bytes, 4 ms */
    7, 0x05, 0x81, 0x03, 0x20, 0x00, 0x04,
    /* endpoint 0x02 OUT, interrupt, 32 bytes, 4 ms -- rumble */
    7, 0x05, 0x02, 0x03, 0x20, 0x00, 0x04
};

/* Per pad: what SET_ADDRESS and SET_CONFIGURATION gave it. */
static uint8_t s_address[USB_GAMEPAD_MAX];
static uint8_t s_configuration[USB_GAMEPAD_MAX];

static int pad_ok(int pad) { return pad >= 0 && pad < USB_GAMEPAD_MAX; }

uint8_t usb_gamepad_address(int pad) { return pad_ok(pad) ? s_address[pad] : 0; }

void usb_gamepad_bus_reset(int pad)
{
    if (!pad_ok(pad))
        return;
    s_address[pad] = 0;
    s_configuration[pad] = 0;
}

/* ---- control transfers ------------------------------------------------- */

#define REQ_GET_STATUS         0x00
#define REQ_CLEAR_FEATURE      0x01
#define REQ_SET_FEATURE        0x03
#define REQ_SET_ADDRESS        0x05
#define REQ_GET_DESCRIPTOR     0x06
#define REQ_GET_CONFIGURATION  0x08
#define REQ_SET_CONFIGURATION  0x09
#define REQ_SET_INTERFACE      0x0B

#define DESC_DEVICE            0x01
#define DESC_CONFIGURATION     0x02
#define DESC_STRING            0x03

static int copy_out(uint8_t *out, int max, const uint8_t *src, int len,
                    uint16_t wLength)
{
    /* A device sends the smaller of what was asked for and what it has. */
    if (len > (int)wLength) len = (int)wLength;
    if (len > max)          len = max;
    if (len > 0)            memcpy(out, src, (size_t)len);
    return len;
}

int usb_gamepad_control(int pad, const UsbSetup *setup, uint8_t *out, int max)
{
    int is_in = (setup->bmRequestType & 0x80) != 0;
    int type  = (setup->bmRequestType >> 5) & 3;   /* 0 standard, 1 class */

    if (!pad_ok(pad))
        return -1;
    if (type == 0) {
        switch (setup->bRequest) {
        case REQ_GET_DESCRIPTOR:
            switch (setup->wValue >> 8) {
            case DESC_DEVICE:
                return copy_out(out, max, s_device_desc,
                                (int)sizeof s_device_desc, setup->wLength);
            case DESC_CONFIGURATION:
                return copy_out(out, max, s_config_desc,
                                (int)sizeof s_config_desc, setup->wLength);
            case DESC_STRING:
                /* No string descriptors. Stalling is the correct answer and
                 * the one a host expects; returning an empty descriptor gets
                 * read as a malformed one. */
                return -1;
            default:
                return -1;
            }

        case REQ_SET_ADDRESS:
            s_address[pad] = (uint8_t)(setup->wValue & 0x7F);
            return 0;                    /* zero-length status stage */

        case REQ_SET_CONFIGURATION:
            s_configuration[pad] = (uint8_t)(setup->wValue & 0xFF);
            return 0;

        case REQ_GET_CONFIGURATION:
            if (!is_in || max < 1) return -1;
            out[0] = s_configuration[pad];
            return 1;

        case REQ_GET_STATUS:
            /* Bus-powered, no remote wakeup. */
            if (!is_in || max < 2) return -1;
            out[0] = 0; out[1] = 0;
            return 2;

        case REQ_CLEAR_FEATURE:
        case REQ_SET_FEATURE:
        case REQ_SET_INTERFACE:
            return 0;

        default:
            return -1;
        }
    }

    /* Class requests on the interface -- GET_REPORT.
     *
     * XAPI reads the pad through the interrupt endpoint and also asks for
     * the same report over the control pipe. Stalling that is not a small
     * omission: a stalled control transfer reads to the driver as a broken
     * device, and because the stall also halts the endpoint, the pad stops
     * being polled for good.
     *
     * Measured on Shin Megami Tensei: Nine, the periodic list runs at about
     * a hundred descriptors a second and then collapses to nothing the
     * moment one `A1 01 value 0100 len 20` arrives.
     *
     * The answer is the report the interrupt endpoint would have sent.
     */
    if ((setup->bmRequestType & 0x60u) == 0x20u        /* class */
        && setup->bRequest == 0x01u                    /* GET_REPORT */
        && is_in) {
        uint8_t report[20];
        int n = usb_gamepad_report(pad, report, (int)sizeof report);
        if (n <= 0)
            return -1;
        return copy_out(out, max, report, n, setup->wLength);
    }

    /* SET_REPORT (class, host to device): the rumble report. Its data stage
     * comes as an OUT transfer that ohci.c hands to usb_gamepad_out_report; the
     * request itself only needs its zero-length status stage. */
    if ((setup->bmRequestType & 0x60u) == 0x20u && setup->bRequest == 0x09u && !is_in)
        return 0;

    /* Vendor requests on the interface -- the XID protocol.
     *
     * This is how XAPI tells a controller from any other USB device. The
     * standard descriptors say "interface class 0x58", which gets the device
     * enumerated and no further: XAPI then asks for the XID descriptor to
     * learn what kind of controller it is and how big its reports are, and a
     * stall there means "not a controller", so the device is enumerated,
     * configured, and then ignored. Which is exactly what it looked like --
     * a clean enumeration and a title that still saw no gamepad.
     */
    if ((setup->bmRequestType & 0x60u) == 0x40u) {   /* vendor */
        static const uint8_t xid_desc[16] = {
            0x10,           /* bLength                                  */
            0x42,           /* bDescriptorType: XID                     */
            0x00, 0x01,     /* bcdXid 1.00                              */
            0x01,           /* bType: gamepad                           */
            0x02,           /* bSubType: gamepad S                      */
            20,             /* bMaxInputReportSize                      */
            6,              /* bMaxOutputReportSize                     */
            0xFF, 0xFF, 0xFF, 0xFF,   /* wAlternateProductIds[0..1]     */
            0xFF, 0xFF, 0xFF, 0xFF    /* wAlternateProductIds[2..3]     */
        };
        /* Capabilities are the report with every supported field set to all
         * ones: the same layout, read as a mask. A gamepad S supports every
         * field of both, so both are filled in apart from the id and length
         * bytes, which are values rather than flags. */
        static const uint8_t caps_in[20] = {
            0x00, 20,
            0xFF, 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
            0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF
        };
        static const uint8_t caps_out[6] = {
            0x00, 6, 0xFF, 0xFF, 0xFF, 0xFF
        };

        if (!is_in)
            return 0;                     /* accept, nothing to send back */
        if (setup->bRequest == REQ_GET_DESCRIPTOR
                && (setup->wValue >> 8) == 0x42)
            return copy_out(out, max, xid_desc, (int)sizeof xid_desc,
                            setup->wLength);
        if (setup->bRequest == 0x01) {    /* GET_CAPABILITIES */
            if ((setup->wValue >> 8) == 0x01)
                return copy_out(out, max, caps_in, (int)sizeof caps_in,
                                setup->wLength);
            if ((setup->wValue >> 8) == 0x02)
                return copy_out(out, max, caps_out, (int)sizeof caps_out,
                                setup->wLength);
        }
        return -1;
    }

    /* Class requests: not ours to guess at. */
    return -1;
}

/* ---- the input report -------------------------------------------------- */

/* The host's own pad, through the layer that already maps one to XInput.
 * A real controller plugged into the PC drives this emulated one. */
#include "../input/xinput_xbox.h"

/*
 * The Xbox report is 20 bytes and fixed:
 *
 *   0      report id, always 0
 *   1      length, always 20
 *   2      digital buttons: dpad, start, back, thumb clicks
 *   3      reserved
 *   4..11  analog buttons A B X Y Black White, then the two triggers
 *   12..19 four signed 16-bit stick axes, little endian
 */
/* A synthetic press, for bringing a title up without a pad on the desk.
 *
 * RECOMP_PAD_PRESS=0x10 holds Start for a quarter of a second every two
 * seconds. A title sitting on a "press Start" screen needs an edge, not a
 * level, so this pulses rather than latching -- and it repeats because the
 * moment the title starts reading input is not knowable from here.
 *
 * Bit values are the Xbox digital button mask: 0x01/02/04/08 dpad
 * up/down/left/right, 0x10 Start, 0x20 Back, 0x40/0x80 thumb clicks.
 *
 * This is a bring-up probe and nothing else. It is off unless the variable
 * is set, and a real pad on the host is always the better input.
 */
static uint8_t synthetic_buttons(void)
{
    static int      configured = -1;
    static unsigned mask, period_ms, hold_ms;
    static unsigned long t0;
    unsigned long now, phase;

    if (configured < 0) {
        const char *spec = getenv("RECOMP_PAD_PRESS");
        configured = 0;
        if (spec && *spec) {
            char *end;
            mask = (unsigned)strtoul(spec, &end, 0) & 0xFFu;
            period_ms = (*end == ',') ? (unsigned)strtoul(end + 1, &end, 0)
                                      : 2000u;
            hold_ms   = (*end == ',') ? (unsigned)strtoul(end + 1, &end, 0)
                                      : 250u;
            if (!period_ms) period_ms = 2000u;
            if (!hold_ms || hold_ms >= period_ms) hold_ms = period_ms / 4u;
            if (mask) {
                configured = 1;
                t0 = (unsigned long)GetTickCount();
                fprintf(stderr, "  PAD: synthesising button mask 0x%02X for "
                        "%u ms every %u ms\n", mask, hold_ms, period_ms);
                fflush(stderr);
            }
        }
    }
    if (!configured)
        return 0;
    now = (unsigned long)GetTickCount();
    phase = (now - t0) % period_ms;
    return (uint8_t)((phase < hold_ms) ? mask : 0u);
}

/* ---- scripted buttons ---------------------------------------------------
 *
 * RECOMP_PAD_SCRIPT="<t>:<buttons>:<hold>,..." presses buttons on pad 1 for
 * `hold` ms from `t` ms, the clock starting at the first report pad 1 serves
 * (so a slow boot does not shift it). Names: up down left right start back
 * lthumb rthumb a b x y black white lt rt, joined by '+', and the sticks as
 * lx=<v> ly=<v> rx=<v> ry=<v> (signed, -32768..32767; ly=32767 is up) among
 * them, held like a button (usb_pad_core.h). Used by the docs'
 * menu route and the release checks. At most USB_PAD_SCRIPT_MAX (1024) steps:
 * a longer script, a time or hold that is not 0..2^31-1 ms, or a bad stick
 * value is an error on stderr, and the script does not run at all. RECOMP_PAD2_SCRIPT is the same for pad 2,
 * on pad 1's clock, and puts pad 2 on the bus. RECOMP_PAD_CMD=<file> drives
 * pad 1 live from a shell: the file's first line is "buttons[:hold_ms]", read
 * and deleted every 50 ms or more.
 */
typedef struct {
    int        loaded;
    int        count;
    UsbPadStep steps[USB_PAD_SCRIPT_MAX];
    uint8_t    announced[USB_PAD_SCRIPT_MAX]; /* step i has become active once */
} PadScript;

static PadScript     s_script[USB_GAMEPAD_MAX];
static unsigned long s_clock0;      /* first report of pad 1                  */
static int           s_clock_running;

static PadScript *script_of(int pad)
{
    static const char *const vars[USB_GAMEPAD_MAX] = { "RECOMP_PAD_SCRIPT", "RECOMP_PAD2_SCRIPT" };
    PadScript *ps = &s_script[pad];

    if (!ps->loaded) {
        const char *spec = getenv(vars[pad]);
        ps->loaded = 1;
        ps->count = usb_pad_script_parse(spec, ps->steps, USB_PAD_SCRIPT_MAX);
        if (ps->count == USB_PAD_SCRIPT_BAD_STICK) {
            fprintf(stderr, "  PAD%d: ERROR: %s has a malformed stick value (lx= ly= rx= ry=, -32768..32767): "
                    "the script is not run\n", pad + 1, vars[pad]);
            fflush(stderr);
            ps->count = 0;
        } else if (ps->count == USB_PAD_SCRIPT_BAD_TIME) {
            fprintf(stderr, "  PAD%d: ERROR: %s has a time or hold that is not 0..2147483647 ms: "
                    "the script is not run\n", pad + 1, vars[pad]);
            fflush(stderr);
            ps->count = 0;
        } else if (ps->count == USB_PAD_SCRIPT_BAD_STEP) {
            fprintf(stderr, "  PAD%d: ERROR: %s has a step without <t>:<inputs>:<hold>: "
                    "the script is not run\n", pad + 1, vars[pad]);
            fflush(stderr);
            ps->count = 0;
        } else if (ps->count > USB_PAD_SCRIPT_MAX) {
            fprintf(stderr, "  PAD%d: ERROR: %s has %d steps, the limit is %d: the script is not run\n",
                    pad + 1, vars[pad], ps->count, USB_PAD_SCRIPT_MAX);
            fflush(stderr);
            ps->count = 0;
        } else if (ps->count > 0) {
            fprintf(stderr, "  PAD%d: script with %d step(s)\n", pad + 1, ps->count);
            fflush(stderr);
        }
    }
    return ps;
}

static void pad_script_apply(int pad, unsigned long now_ticks, uint8_t *report)
{
    PadScript *ps = script_of(pad);
    uint32_t now;
    int i;

    if (!ps->count || !s_clock_running)
        return;
    now = (uint32_t)(now_ticks - s_clock0);
    for (i = 0; i < ps->count; i++) {
        if (!usb_pad_step_active(&ps->steps[i], now))
            continue;
        usb_pad_step_press(&ps->steps[i], report);
        if (!ps->announced[i]) {
            ps->announced[i] = 1;
            fprintf(stderr, "  PAD%d: step %d at %u ms\n", pad + 1, i, now);
            fflush(stderr);
        }
    }
}

/* RECOMP_PAD_CMD: pad 1 only. */
static void pad_cmd_apply(unsigned long now, uint8_t *report)
{
    static int            on = -1;
    static const char    *path;
    static unsigned long  last_check, until;
    static UsbPadButtons  held;

    if (on < 0) {
        path = getenv("RECOMP_PAD_CMD");
        on = path && *path;
    }
    if (!on)
        return;
    if (now - last_check >= 50) {
        FILE *f = fopen(path, "r");
        last_check = now;
        if (f) {
            char line[128] = "";
            uint32_t hold;
            if (fgets(line, (int)sizeof line, f))
                line[strcspn(line, "\r\n")] = 0;
            fclose(f);
            remove(path);
            usb_pad_cmd_parse(line, &held, &hold);
            until = now + hold;
            fprintf(stderr, "  PAD1: live %.*s for %u ms\n",
                    (int)strcspn(line, ":"), line, hold);
            fflush(stderr);
        }
    }
    if ((long)(until - now) > 0)
        usb_pad_press(&held, report);
}

int usb_gamepad_present(int pad)
{
    XBOX_INPUT_STATE probe;

    if (pad == 0)
        return 1;                    /* on the bus with or without a host pad */
    if (!pad_ok(pad))
        return 0;
    return script_of(pad)->count > 0 || xbox_InputGetState((DWORD)pad, &probe) == 0;
}

/* Called with each report's digital-button byte before the report goes out;
 * the host's overlay (the game's host file) sets it. `pad` is the pad index. It may
 * set or clear bits of that byte; nothing else of the report. */
void (*usb_pad_buttons_hook)(int pad, uint8_t *buttons);

int usb_gamepad_report(int pad, uint8_t *out, int max)
{
    XBOX_INPUT_STATE state;
    uint8_t synth = (pad == 0) ? synthetic_buttons() : 0;
    unsigned long now = (unsigned long)GetTickCount();

    if (max < USB_PAD_REPORT_LEN || !pad_ok(pad))
        return 0;
    if (pad == 0 && !s_clock_running) {
        s_clock0 = now;
        s_clock_running = 1;
    }

    /* RECOMP_INPUT_DIAG: the whole chain on one line, once a second.
     *
     * "Nothing happens when I press a key" has several candidate causes and
     * guessing between them costs a rebuild each: the variable not read,
     * XInput claiming a pad so the keyboard fallback never runs, the window
     * not receiving the key, or the report going out without it. Printing
     * all four together answers it in one run.
     *
     * It samples the held state, so pair it with the window's own
     * RECOMP_KEY_TRACE: that answers "did the key arrive", this answers
     * "is the chain wired". */
    if (pad == 0) {
        static int diag = -1;
        if (diag < 0)
            diag = getenv("RECOMP_INPUT_DIAG") != NULL;
        if (diag) {
            extern int xbox_FramebufferKeyDown(int vk);
            static unsigned long last;
            if (now - last > 1000) {
                XBOX_INPUT_STATE probe;
                DWORD rc = xbox_InputGetState(0, &probe);
                last = now;
                fprintf(stderr, "  [INPUT] kbd_env=%d window_has_RETURN=%d "
                        "InputGetState=%lu buttons=0x%04X\n",
                        getenv("RECOMP_KEYBOARD") ? 1 : 0,
                        xbox_FramebufferKeyDown(0x0D),
                        (unsigned long)rc,
                        rc == 0 ? probe.Gamepad.wButtons : 0);
                fflush(stderr);
            }
        }
    }

    /* A disconnected host pad is not an error here: the device is present on
     * the bus either way, it just reports nothing pressed. */
    if (xbox_InputGetState((DWORD)pad, &state) == 0) {
        const XBOX_GAMEPAD *g = &state.Gamepad;
        const int16_t sticks[4] = { g->sThumbLX, g->sThumbLY, g->sThumbRX, g->sThumbRY };
        usb_pad_build_report(out, g->wButtons, g->bAnalogButtons, sticks);
    } else {
        usb_pad_build_report(out, 0, NULL, NULL);
    }
    out[2] |= synth;
    pad_script_apply(pad, now, out);
    if (pad == 0)
        pad_cmd_apply(now, out);
    if (usb_pad_buttons_hook)
        usb_pad_buttons_hook(pad, &out[2]);
    return USB_PAD_REPORT_LEN;
}

/* ---- the output report (rumble) ----------------------------------------- */

void usb_gamepad_out_report(int pad, const uint8_t *buf, int len)
{
    /* The title sends the same speeds every frame, and the host call behind
     * xbox_InputSetState may be slow; pass changes only. 0xFFFF first, so the
     * first report goes through even when it is (0, 0). */
    static uint16_t last_left[USB_GAMEPAD_MAX] = { 0xFFFF, 0xFFFF };
    static uint16_t last_right[USB_GAMEPAD_MAX] = { 0xFFFF, 0xFFFF };
    static int trace;                       /* RECOMP_RUMBLE_TRACE: 0 not looked up yet, 1 off, 2 on */
    XBOX_VIBRATION v;
    uint16_t left, right;

    if (!pad_ok(pad) || !usb_pad_parse_rumble(buf, len, &left, &right))
        return;
    if (left == last_left[pad] && right == last_right[pad])
        return;
    last_left[pad] = left;
    last_right[pad] = right;
    if (!trace)
        trace = getenv("RECOMP_RUMBLE_TRACE") ? 2 : 1;
    if (trace == 2) {
        fprintf(stderr, "[pad %d] rumble: left %u, right %u\n", pad + 1, left, right);
        fflush(stderr);
    }
    v.wLeftMotorSpeed = left;
    v.wRightMotorSpeed = right;
    xbox_InputSetState((DWORD)pad, &v);
}
