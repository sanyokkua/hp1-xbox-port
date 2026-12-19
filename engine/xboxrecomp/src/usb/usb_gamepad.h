/*
 * usb_gamepad.h -- the device on the other end of the wire.
 *
 * A host controller moves bytes; it does not know what they mean. This is the
 * thing that answers them: an Xbox controller, as the console's own USB stack
 * expects to find it -- standard descriptors over endpoint 0, and a 20-byte
 * report over interrupt endpoint 1.
 *
 * Kept apart from ohci.c because it is a different concern. The controller
 * walks descriptor lists and raises interrupts and would do the same for a
 * memory unit or a headset; this knows one device and nothing about lists.
 */
#ifndef XBOX_USB_GAMEPAD_H
#define XBOX_USB_GAMEPAD_H

#include <stdint.h>

/* USB setup packet, as it arrives in a SETUP transfer's buffer. */
typedef struct {
    uint8_t  bmRequestType;
    uint8_t  bRequest;
    uint16_t wValue;
    uint16_t wIndex;
    uint16_t wLength;
} UsbSetup;

/* Answer a control request.
 *
 * Returns the number of bytes written to `out` (at most `max`), or -1 if the
 * request is not one this device answers -- which the caller reports as a
 * stall rather than as a short transfer, because those mean different things
 * to a driver.
 */
int usb_gamepad_control(int pad, const UsbSetup *setup, uint8_t *out, int max);

/* Fill in the 20-byte input report. Returns the byte count written. */
int usb_gamepad_report(int pad, uint8_t *out, int max);

/* The address the host assigned with SET_ADDRESS, 0 until it does. */
uint8_t usb_gamepad_address(int pad);

/* Pads this device model can put on the bus; `pad` is 0-based everywhere. */
#define USB_GAMEPAD_MAX 2

/* Bus reset of one pad: back to address 0, unconfigured. */
void usb_gamepad_bus_reset(int pad);

/* 1 when the pad belongs on the bus: pad 0 always; another pad while its host
 * pad is connected or its RECOMP_PAD2_SCRIPT has steps. */
int usb_gamepad_present(int pad);

/* An output report (rumble) the host sent on the OUT endpoint or with
 * SET_REPORT. */
void usb_gamepad_out_report(int pad, const uint8_t *buf, int len);

#endif /* XBOX_USB_GAMEPAD_H */
