/*
 * Renders the badge's screen on a PC, for a few made-up states, into PNG files. Run it to look at
 * a change to screen.c without a badge: make -C tools/screenshot
 *
 * SPDX-FileCopyrightText: 2025 Badge.Team
 *
 * SPDX-License-Identifier: MIT
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pax_gfx.h"
#include "screen.h"

// The Tanmatsu panel is 480 by 800, turned on its side
#define WIDTH  800
#define HEIGHT 480

static void save(pax_buf_t* buf, char const* name) {
    char path[128];
    snprintf(path, sizeof(path), "%s.ppm", name);
    FILE* f = fopen(path, "wb");
    if (f == NULL) {
        perror(path);
        exit(1);
    }
    fprintf(f, "P6\n%d %d\n255\n", WIDTH, HEIGHT);
    for (int y = 0; y < HEIGHT; y++) {
        for (int x = 0; x < WIDTH; x++) {
            pax_col_t c = pax_get_pixel(buf, x, y);
            fputc((c >> 16) & 0xFF, f);
            fputc((c >> 8) & 0xFF, f);
            fputc(c & 0xFF, f);
        }
    }
    fclose(f);
    printf("%s\n", path);
}

/// Draw `target` at rest, then move it to `target` with a partial redraw, and compare with a
/// whole redraw of `target`. Returns 1 when the pictures differ.
static int check_partial(pax_buf_t* buf, badge_hid_state_t const* target, char const* name) {
    badge_hid_state_t rest = *target;
    rest.gamepad.buttons.val   = 0;
    rest.gamepad.usage_buttons = 0;
    rest.gamepad.lx = rest.gamepad.ly = rest.gamepad.rx = rest.gamepad.ry = 128;
    rest.gamepad.lt = rest.gamepad.rt = 0;
    rest.gamepad.dpad_up = rest.gamepad.dpad_down = rest.gamepad.dpad_left = rest.gamepad.dpad_right = false;
    rest.mouse.buttons.val = 0;
    rest.mouse_x = rest.mouse_y = rest.mouse_scroll = rest.mouse_tilt = 0;

    size_t const   bytes = (size_t)pax_buf_get_width(buf) * pax_buf_get_height(buf) * 3;
    unsigned char* whole = malloc(bytes);
    screen_refresh(target, true);
    memcpy(whole, pax_buf_get_pixels(buf), bytes);

    screen_refresh(&rest, true);
    screen_refresh(target, false);
    unsigned char const* partial = pax_buf_get_pixels(buf);

    size_t differ = 0;
    int    width  = pax_buf_get_width(buf);
    int    x0 = width, y0 = 1 << 30, x1 = -1, y1 = -1;
    for (size_t i = 0; i < bytes; i += 3) {
        if (memcmp(whole + i, partial + i, 3) != 0) {
            differ++;
            if (getenv("SHOW_DIFF") != NULL) {
                printf("  %d,%d whole %02x%02x%02x partial %02x%02x%02x\n", (int)(i / 3) % width, (int)(i / 3) / width,
                       whole[i + 2], whole[i + 1], whole[i], partial[i + 2], partial[i + 1], partial[i]);
            }
            int const x = (int)(i / 3) % width;
            int const y = (int)(i / 3) / width;
            x0          = x < x0 ? x : x0;
            x1          = x > x1 ? x : x1;
            y0          = y < y0 ? y : y0;
            y1          = y > y1 ? y : y1;
        }
    }
    if (differ != 0) {
        printf("%s: differences between %d,%d and %d,%d\n", name, x0, y0, x1, y1);
    }
    free(whole);
    printf("%s: a partial redraw differs from a whole one in %zu pixels\n", name, differ);
    return differ != 0;
}

static badge_hid_state_t nothing(void) {
    badge_hid_state_t s = {0};
    s.gamepad.lx = s.gamepad.ly = s.gamepad.rx = s.gamepad.ry = 128;
    return s;
}

static void connected(badge_hid_state_t* s, char const* protocol, char const* maker, char const* product,
                      uint16_t vid, uint16_t pid) {
    s->device_connected = true;
    s->vid              = vid;
    s->pid              = pid;
    strlcpy(s->protocol, protocol, sizeof(s->protocol));
    strlcpy(s->manufacturer, maker, sizeof(s->manufacturer));
    strlcpy(s->product, product, sizeof(s->product));
}

int main(void) {
    pax_buf_t buf;
    pax_buf_init(&buf, NULL, WIDTH, HEIGHT, PAX_BUF_24_888RGB);

    // Just started, nothing plugged in
    screen_init(&buf, "Tanmatsu");
    badge_hid_state_t s = nothing();
    screen_refresh(&s, true);
    save(&buf, "idle");

    // A Stadia controller: sticks off centre, a trigger half in, some buttons down
    screen_init(&buf, "Tanmatsu");
    s = nothing();
    connected(&s, "NONE", "Google LLC", "Stadia Controller rev. A", 0x18D1, 0x9400);
    s.gamepad_seen               = true;
    s.gamepad.valid              = true;
    s.gamepad.lx                 = 60;
    s.gamepad.ly                 = 200;
    s.gamepad.rx                 = 230;
    s.gamepad.ry                 = 128;
    s.gamepad.lt                 = 128;
    s.gamepad.rt                 = 255;
    s.gamepad.buttons.a          = 1;
    s.gamepad.buttons.r1         = 1;
    s.gamepad.buttons.r2         = 1;
    s.gamepad.buttons.l3         = 1;
    s.gamepad.buttons.l4         = 1;
    s.gamepad.dpad_left          = 1;
    s.gamepad.usage_buttons      = 1u << 0 | 1u << 7 | 1u << 13 | 1u << 16 | 1u << 19;
    screen_set_event(SCREEN_EVENT_NAVIGATION, "gamepad A pressed  mods 0x0");
    screen_refresh(&s, true);
    save(&buf, "gamepad");
    badge_hid_state_t const stadia = s;

    // A DualShock 4 clone: Cross and L1 down, the right trigger half in
    screen_init(&buf, "Tanmatsu");
    s = nothing();
    connected(&s, "NONE", "Sony", "Wireless Controller", 0x054C, 0x05C4);
    s.gamepad_seen              = true;
    s.gamepad.valid             = true;
    s.gamepad.numbering         = GAMEPAD_NUMBERING_PLAYSTATION;
    s.gamepad.rt                = 128;
    s.gamepad.buttons.a         = 1;
    s.gamepad.buttons.l1        = 1;
    s.gamepad.buttons.l4        = 1;
    s.gamepad.dpad_up           = 1;
    s.gamepad.usage_buttons     = 1u << 1 | 1u << 4 | 1u << 13;
    screen_refresh(&s, true);
    save(&buf, "dualshock");

    // A mouse that has been moved about, with the left button down, and a keyboard event
    screen_init(&buf, "Tanmatsu");
    s = nothing();
    connected(&s, "MOUSE", "Logitech", "USB Optical Mouse", 0x046D, 0xC077);
    s.mouse_seen                 = true;
    s.mouse.buttons.button1      = 1;
    s.mouse_x                    = 180;
    s.mouse_y                    = -90;
    s.mouse_scroll               = -3;
    screen_set_event(SCREEN_EVENT_KEYBOARD, "'a' 0x61  a  mods 0x0");
    screen_set_event(SCREEN_EVENT_SCANCODE, "0x1E");
    screen_refresh(&s, true);
    save(&buf, "mouse");
    badge_hid_state_t const mouse = s;

    // A partial redraw must give the same picture as a whole one: draw the pad and the mouse at
    // rest, move them to the states above by redrawing only what changed, and compare.
    int failed = 0;
    failed += check_partial(&buf, &stadia, "gamepad");
    failed += check_partial(&buf, &mouse, "mouse");

    // The Bluetooth page while it scans: two HID devices and some others
    static ble_hid_snapshot_t ble = {.status = BLE_HID_STATUS_SCANNING, .adverts = 1234, .count = 5};
    ble.devices[0] = (ble_hid_device_t){{0x11, 0x22, 0x33, 0x44, 0x55, 0xC6}, 1, "Xbox Wireless Controller", -52, BLE_HID_KIND_GAMEPAD, 0};
    ble.devices[1] = (ble_hid_device_t){{0x01, 0x02, 0x03, 0x04, 0x05, 0xE1}, 1, "MX Keys", -67, BLE_HID_KIND_KEYBOARD, 0};
    ble.devices[2] = (ble_hid_device_t){{0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0x4F}, 1, "", -60, BLE_HID_KIND_OTHER, 0};
    ble.devices[3] = (ble_hid_device_t){{0x10, 0x20, 0x30, 0x40, 0x50, 0x60}, 0, "[TV] Samsung 7 Series", -78, BLE_HID_KIND_OTHER, 0};
    ble.devices[4] = (ble_hid_device_t){{0x99, 0x88, 0x77, 0x66, 0x55, 0x44}, 1, "", -95, BLE_HID_KIND_OTHER, 0};
    screen_init(&buf, "Tanmatsu");
    static logtail_t log = {0};
    screen_refresh_ble(&ble, 1, &log, true);
    save(&buf, "bluetooth");

    pax_buf_destroy(&buf);
    return failed;
}
