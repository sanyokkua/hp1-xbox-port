/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 sanyokkua and contributors */
/* The pure parts of the USB pad model: the input and rumble reports, the
 * RECOMP_PAD_SCRIPT / RECOMP_PAD_CMD formats (usb_pad_core.c), the bus-address
 * mapping, the held done queue and the pad lookup (ohci_core.c). */
#include "usb/ohci_core.h"
#include "usb/usb_pad_core.h"

#include <stdio.h>
#include <string.h>

static int fails;

static void check(int ok, const char *what)
{
    if (!ok) {
        printf("FAIL %s\n", what);
        fails++;
    }
}

static void test_report(void)
{
    const uint8_t analog[8] = { 1, 2, 3, 4, 5, 6, 7, 8 };
    const int16_t sticks[4] = { -2, 0x1234, -32768, 32767 };
    const uint8_t want[20] = { 0, 20, 0x31, 0xA5, 1, 2, 3, 4, 5, 6, 7, 8,
                               0xFE, 0xFF, 0x34, 0x12, 0x00, 0x80, 0xFF, 0x7F };
    uint8_t r[20];
    UsbPadButtons b;

    usb_pad_build_report(r, 0xA531, analog, sticks);
    check(memcmp(r, want, 20) == 0, "report layout");

    usb_pad_build_report(r, 0, NULL, NULL);
    check(r[0] == 0 && r[1] == 20 && r[2] == 0 && r[19] == 0, "empty report");

    memset(&b, 0, sizeof b);
    usb_pad_buttons("start+a+rt", NULL, 1, &b);
    usb_pad_press(&b, r);
    check(r[2] == 0x10 && r[4] == 0xFF && r[11] == 0xFF && r[5] == 0, "press into report");
}

static void test_rumble(void)
{
    const uint8_t ok[6] = { 0, 6, 0x34, 0x12, 0xCD, 0xAB };
    const uint8_t bad_id[6] = { 1, 6, 0, 0, 0, 0 };
    const uint8_t bad_len[6] = { 0, 5, 0, 0, 0, 0 };
    uint16_t l = 0, r = 0;

    check(usb_pad_parse_rumble(ok, 6, &l, &r) && l == 0x1234 && r == 0xABCD, "rumble speeds");
    check(!usb_pad_parse_rumble(ok, 5, &l, &r), "rumble too short");
    check(!usb_pad_parse_rumble(bad_id, 6, &l, &r), "rumble id");
    check(!usb_pad_parse_rumble(bad_len, 6, &l, &r), "rumble length byte");
}

static void test_names(void)
{
    static const char *const names[16] = { "up", "down", "left", "right", "start", "back",
                                           "lthumb", "rthumb", "a", "b", "x", "y",
                                           "black", "white", "lt", "rt" };
    int i;

    for (i = 0; i < 16; i++) {
        UsbPadButtons b;
        memset(&b, 0, sizeof b);
        check(usb_pad_button(names[i], strlen(names[i]), 1, &b), names[i]);
        if (i < 8)
            check(b.digital == (1u << i), "digital bit order");
        else
            check(b.analog[i - 8] == 0xFF && b.digital == 0, "analog index order");
    }
    {
        UsbPadButtons b;
        memset(&b, 0, sizeof b);
        check(!usb_pad_button("rthumb", 6, 0, &b) && b.digital == 0, "thumbs refused");
        check(!usb_pad_button("start2", 6, 1, &b), "unknown name");
    }
}

static void test_script(void)
{
    UsbPadStep s[64];
    int n;

    n = usb_pad_script_parse("3000:start:150,21000:a+bogus+up:150,80000:start:150", s, 64);
    check(n == 3, "three steps");
    check(s[0].t == 3000 && s[0].hold == 150 && s[0].buttons.digital == 0x10, "step 0");
    check(s[1].buttons.analog[0] == 0xFF && s[1].buttons.digital == 0x01, "unknown name skipped");
    check(s[2].t == 80000, "step 2");
    check(s[0].stick_mask == 0 && s[1].stick_mask == 0 && s[2].stick_mask == 0, "button steps set no stick");

    check(!usb_pad_step_active(&s[0], 2999), "before t");
    check(usb_pad_step_active(&s[0], 3000), "at t");
    check(usb_pad_step_active(&s[0], 3149), "inside hold");
    check(!usb_pad_step_active(&s[0], 3150), "at t + hold");

    /* A step missing a field refuses the whole script: no valid prefix runs. */
    check(usb_pad_script_parse("100:a:50,200:b,300:x:50", s, 64) == USB_PAD_SCRIPT_BAD_STEP,
          "a step without hold refuses the script");
    check(usb_pad_script_parse("1:a:1,2147483648:b", s, 64) == USB_PAD_SCRIPT_BAD_STEP,
          "a valid prefix before a short step is refused");
    check(usb_pad_script_parse("1:a:1,,2:b:1", s, 64) == USB_PAD_SCRIPT_BAD_STEP, "an empty step refused");
    check(usb_pad_script_parse("1:a", s, 64) == USB_PAD_SCRIPT_BAD_STEP, "one field missing refused");
    check(usb_pad_script_parse("1:a:1,", s, 64) == 1, "a trailing comma ends the script");
    n = usb_pad_script_parse("", s, 64);
    check(n == 0, "empty");
    n = usb_pad_script_parse(NULL, s, 64);
    check(n == 0, "unset");
    s[2].t = 77;
    n = usb_pad_script_parse("1:a:1,2:a:1,3:a:1", s, 2);
    check(n == 3, "a script longer than max: every step counted, so the caller can refuse it");
    check(s[1].t == 2 && s[2].t == 77, "only max steps stored");
}

static int16_t stick_at(const uint8_t *r, int i) { return (int16_t)(r[12 + 2 * i] | (r[13 + 2 * i] << 8)); }

/* Stick steps: lx= ly= rx= ry= with a signed value, among the button names, held like them. */
static void test_script_sticks(void)
{
    UsbPadStep s[4];
    uint8_t r[USB_PAD_REPORT_LEN];
    static const uint8_t no_analog[8];
    static const int16_t centre[4];
    int n;

    n = usb_pad_script_parse("100:lx=-32768+ly=32767+a:50,200:ry=-1:10,300:start:5", s, 4);
    check(n == 3, "stick steps parse");
    check(s[0].stick_mask == 0x3 && s[0].stick[0] == -32768 && s[0].stick[1] == 32767, "lx and ly values");
    check(s[0].buttons.analog[0] == 0xFF, "a button beside the sticks");
    check(s[1].stick_mask == 0x8 && s[1].stick[3] == -1, "ry value");
    check(s[2].stick_mask == 0 && s[2].buttons.digital == 0x10, "a step without sticks leaves them alone");

    /* apply: the step's sticks replace the report's, its buttons are ORed in */
    usb_pad_build_report(r, 0, no_analog, centre);
    check(usb_pad_step_active(&s[0], 100), "held at t");
    usb_pad_step_press(&s[0], r);
    check(stick_at(r, 0) == -32768 && stick_at(r, 1) == 32767, "lx ly in the report");
    check(stick_at(r, 2) == 0 && stick_at(r, 3) == 0, "rx ry untouched");
    check(r[4] == 0xFF, "a pressed");

    /* release: after t + hold the step is not applied, the report keeps the centred sticks */
    check(!usb_pad_step_active(&s[0], 150), "released at t + hold");
    usb_pad_build_report(r, 0, no_analog, centre);
    check(stick_at(r, 0) == 0 && stick_at(r, 1) == 0, "centre after the hold");

    /* malformed axis: the whole script is refused */
    check(usb_pad_script_parse("100:a:5,200:lx=abc:50", s, 4) == USB_PAD_SCRIPT_BAD_STICK, "lx=abc refused");
    check(usb_pad_script_parse("100:lx=40000:50", s, 4) == USB_PAD_SCRIPT_BAD_STICK, "out of range refused");
    check(usb_pad_script_parse("100:lx=-32769:50", s, 4) == USB_PAD_SCRIPT_BAD_STICK, "below range refused");
    check(usb_pad_script_parse("100:lz=5:50", s, 4) == USB_PAD_SCRIPT_BAD_STICK, "unknown axis refused");
    check(usb_pad_script_parse("100:lx=:50", s, 4) == USB_PAD_SCRIPT_BAD_STICK, "empty value refused");
    check(usb_pad_script_parse("100:lx=5x:50", s, 4) == USB_PAD_SCRIPT_BAD_STICK, "trailing junk refused");
}

/* Times and holds: decimal ms, 0..2^31-1; anything else refuses the script. */
static void test_script_times(void)
{
    UsbPadStep s[2];

    check(usb_pad_script_parse("2147483647:a:2147483647", s, 2) == 1, "2^31-1 ms accepted");
    check(s[0].t == 2147483647u && s[0].hold == 2147483647u, "2^31-1 ms kept");
    check(usb_pad_script_parse("2147483648:a:5", s, 2) == USB_PAD_SCRIPT_BAD_TIME, "t over 2^31-1 refused");
    check(usb_pad_script_parse("5:a:2147483648", s, 2) == USB_PAD_SCRIPT_BAD_TIME, "hold over 2^31-1 refused");
    check(usb_pad_script_parse("99999999999999999999:a:5", s, 2) == USB_PAD_SCRIPT_BAD_TIME, "huge t refused");
    check(usb_pad_script_parse("-5:a:5", s, 2) == USB_PAD_SCRIPT_BAD_TIME, "negative t refused");
    check(usb_pad_script_parse("5:a:-1", s, 2) == USB_PAD_SCRIPT_BAD_TIME, "negative hold refused");
    check(usb_pad_script_parse("1:a:1,x5:a:1", s, 2) == USB_PAD_SCRIPT_BAD_TIME, "not a number refused");
    check(usb_pad_script_parse(":a:5", s, 2) == USB_PAD_SCRIPT_BAD_TIME, "empty t refused");
}

/* A long scripted route (a menu walk, a play test) fits: 1024 steps. */
static void test_script_limit(void)
{
    static UsbPadStep s[USB_PAD_SCRIPT_MAX];
    static char text[USB_PAD_SCRIPT_MAX * 16 + 32];
    size_t len = 0;
    int i, n;

    check(USB_PAD_SCRIPT_MAX == 1024, "limit is 1024 steps");
    for (i = 0; i < USB_PAD_SCRIPT_MAX; i++)
        len += (size_t)snprintf(text + len, sizeof text - len, "%s%d:a:1", i ? "," : "", i * 10);
    n = usb_pad_script_parse(text, s, USB_PAD_SCRIPT_MAX);
    check(n == USB_PAD_SCRIPT_MAX, "1024 steps parse");
    check(s[USB_PAD_SCRIPT_MAX - 1].t == (uint32_t)(USB_PAD_SCRIPT_MAX - 1) * 10, "last step kept");
    snprintf(text + len, sizeof text - len, ",99999:b:1");
    n = usb_pad_script_parse(text, s, USB_PAD_SCRIPT_MAX);
    check(n == USB_PAD_SCRIPT_MAX + 1, "1025 steps: over the limit");
}

static void test_cmd(void)
{
    UsbPadButtons b;
    uint32_t hold;

    usb_pad_cmd_parse("start+a:500\n", &b, &hold);
    check(b.digital == 0x10 && b.analog[0] == 0xFF && hold == 500, "cmd with hold");
    usb_pad_cmd_parse("down\n", &b, &hold);
    check(b.digital == 0x02 && hold == 200, "cmd default hold");
    usb_pad_cmd_parse("lthumb", &b, &hold);
    check(b.digital == 0, "cmd refuses thumbs");
}

static int phys_lo_hi(uint32_t bus) { return bus >= 0x00400000u && bus < 0x04000000u; }

static void test_bus(void)
{
    check(ohci_bus_to_guest(0, phys_lo_hi) == 0, "null stays null");
    check(ohci_bus_to_guest(0x2BB, phys_lo_hi) == 0x800002BBu, "low physical");
    check(ohci_bus_to_guest(0x039F1000u, phys_lo_hi) == 0x839F1000u, "arena physical");
    check(ohci_bus_to_guest(0x002D452Cu, phys_lo_hi) == 0x002D452Cu, "guest pass-through");
    check(ohci_bus_to_guest(0x039F1000u, NULL) == 0x039F1000u, "no arena yet");
    check(ohci_bus_to_guest(0x04400000u | 0x0050u, phys_lo_hi) == 0x00400050u, "tagged heap address");
}

/* A fake guest: 64 words at bus 0x1000. */
static uint32_t g_mem[64];
static uint32_t fake_rd(uint32_t bus) { return g_mem[(bus - 0x1000u) / 4]; }
static void fake_wr(uint32_t bus, uint32_t v) { g_mem[(bus - 0x1000u) / 4] = v; }

static void test_done_queue(void)
{
    const uint32_t hcca = 0x1000, td1 = 0x1010, td2 = 0x1020, td3 = 0x1030;
    uint32_t held = 0, status = 0;

    memset(g_mem, 0, sizeof g_mem);
    check(!ohci_done_publish(&held, &status, hcca, fake_wr), "nothing to publish");

    ohci_done_push(&held, td1, fake_wr);
    ohci_done_push(&held, td2, fake_wr);
    check(held == td2 && fake_rd(td2 + 8) == td1 && fake_rd(td1 + 8) == 0, "newest first");
    check(ohci_done_publish(&held, &status, hcca, fake_wr), "published");
    check(fake_rd(hcca + 0x84) == td2 && held == 0 && (status & OHCI_INTR_WDH), "in HCCA, WDH up");

    /* The driver has not acknowledged: td3 is held, the HCCA keeps td2. */
    ohci_done_push(&held, td3, fake_wr);
    check(!ohci_done_publish(&held, &status, hcca, fake_wr), "held while WDH");
    check(fake_rd(hcca + 0x84) == td2 && held == td3, "HCCA untouched while WDH");

    /* Acknowledged (WDH cleared, HCCA zeroed): td3 goes out. */
    status &= ~OHCI_INTR_WDH;
    fake_wr(hcca + 0x84, 0);
    check(ohci_done_publish(&held, &status, hcca, fake_wr), "published after ack");
    check(fake_rd(hcca + 0x84) == td3 && fake_rd(td3 + 8) == 0, "only the held list");

    /* No HCCA yet: the list is still retired and WDH raised. */
    held = td1; status = 0;
    check(ohci_done_publish(&held, &status, 0, fake_wr) && held == 0, "no HCCA");
}

static void test_pick_pad(void)
{
    int live[2] = { 1, 1 };
    uint8_t addr[2] = { 1, 0 };
    uint32_t seq[2] = { 3, 5 };

    check(ohci_pick_pad(2, live, addr, seq, 1) == 0, "by address");
    check(ohci_pick_pad(2, live, addr, seq, 0) == 1, "address 0 = being enumerated");
    check(ohci_pick_pad(2, live, addr, seq, 2) == -1, "nobody at 2");

    addr[0] = 0;
    check(ohci_pick_pad(2, live, addr, seq, 0) == 1, "two at 0: the one reset last");
    seq[0] = 9;
    check(ohci_pick_pad(2, live, addr, seq, 0) == 0, "two at 0: reset order decides");

    live[0] = 0;
    check(ohci_pick_pad(2, live, addr, seq, 0) == 1, "unplugged pad ignored");
    live[1] = 0;
    check(ohci_pick_pad(2, live, addr, seq, 0) == -1, "no live pad");
}

static void test_plan_ports(void)
{
    int p[2];

    check(ohci_plan_pad_ports(NULL, NULL, NULL, 2, p) == 2 && p[0] == 0 && p[1] == 1, "default: ports 1 and 2");
    check(ohci_plan_pad_ports("1", NULL, NULL, 2, p) == 2 && p[0] == 1 && p[1] == 0, "pad 1 on port 2, pad 2 on port 1");
    check(ohci_plan_pad_ports("7", NULL, NULL, 2, p) == 2 && p[0] == 1 && p[1] == 0, "pad 1 port clamped high");
    check(ohci_plan_pad_ports("-3", NULL, NULL, 2, p) == 2 && p[0] == 0, "pad 1 port clamped low");
    check(ohci_plan_pad_ports(NULL, NULL, "1", 2, p) == 1 && p[0] == 0, "RECOMP_USB_PADS=1");
    check(ohci_plan_pad_ports(NULL, NULL, NULL, 1, p) == 1 && p[0] == 0, "one-port hub");
    check(ohci_plan_pad_ports("0", "0", NULL, 2, p) == 1, "same port: pad 2 out");
    check(ohci_plan_pad_ports(NULL, "5", NULL, 2, p) == 1, "pad 2 port out of range");
    check(ohci_plan_pad_ports(NULL, "3", NULL, 4, p) == 2 && p[1] == 3, "pad 2 on port 4 of 4");
    check(ohci_plan_pad_ports("x", NULL, NULL, 2, p) == 2 && p[0] == 0, "not a number");
}

static void test_reg_bits(void)
{
    uint32_t r = 0x42;

    ohci_reg_set(&r, 0x05);
    check(r == 0x47, "atomic set");
    ohci_reg_clear(&r, 0x42);
    check(r == 0x05, "atomic clear");
}

int main(void)
{
    test_report();
    test_rumble();
    test_names();
    test_script();
    test_script_limit();
    test_script_sticks();
    test_script_times();
    test_cmd();
    test_bus();
    test_done_queue();
    test_pick_pad();
    test_plan_ports();
    test_reg_bits();
    if (fails) {
        printf("%d failure(s)\n", fails);
        return 1;
    }
    printf("usb_pad: all passed\n");
    return 0;
}
