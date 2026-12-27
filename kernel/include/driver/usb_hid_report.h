#ifndef _DRIVER_USB_HID_REPORT_H
#define _DRIVER_USB_HID_REPORT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <driver/input_ps2.h>
#include <uapi/mouse.h>

#define USB_HID_MAX_FRAMES 20

typedef struct {
    uint8_t modifiers;      /* bitmask of currently held modifiers (bits 0..7) */
    uint8_t keys[6];        /* sorted array of currently held valid HID usages */
    uint8_t key_count;      /* number of valid usages in keys (0..6) */
} usb_hid_keyboard_t;

typedef struct {
    bool    use_report_protocol; /* true => send SET_PROTOCOL(1) instead of Boot (0) */
    uint8_t report_id;           /* Report ID prefix byte (non-zero when use_report_protocol) */
    uint8_t btn_byte;            /* byte offset of button bitfield (low 3 bits used) */
    uint8_t x_byte;              /* byte offset of signed 8-bit relative X */
    uint8_t y_byte;              /* byte offset of signed 8-bit relative Y */
    uint8_t wheel_byte;          /* byte offset of signed 8-bit wheel, or 0xFF if absent */
    uint8_t min_len;             /* minimum valid report byte length */
    uint8_t reserved;
} usb_hid_mouse_layout_t;

int usb_hid_keyboard_update(usb_hid_keyboard_t *state, const uint8_t *report,
                            size_t len, input_ps2_frame_t out[USB_HID_MAX_FRAMES]);

size_t usb_hid_keyboard_release(usb_hid_keyboard_t *state,
                               input_ps2_frame_t out[USB_HID_MAX_FRAMES]);

/* Parse a HID Report Descriptor for a mouse collection that uses Report IDs.
 * Returns 0 with out->use_report_protocol=true if a byte-aligned relative
 * 8-bit mouse report (buttons + X + Y, optional Wheel) with a non-zero Report
 * ID is found; returns -ENOTSUP to stay on standard Boot Protocol. */
int usb_hid_mouse_parse_report_desc(const uint8_t *desc, size_t len,
                                    usb_hid_mouse_layout_t *out);

int usb_hid_mouse_decode(const uint8_t *report, size_t len, uint16_t mps,
                         mouse_event_t *out);

/* Decode a mouse report using layout. Returns 0 on decoded mouse event,
 * 1 if report carries a different Report ID (non-mouse report, skip cleanly),
 * or negative errno on malformed input. */
int usb_hid_mouse_decode_ex(const usb_hid_mouse_layout_t *layout,
                            const uint8_t *report, size_t len, uint16_t mps,
                            mouse_event_t *out);

#endif /* _DRIVER_USB_HID_REPORT_H */
