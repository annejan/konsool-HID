/*
 * What the panel shows: the gamepad, the mouse, the last input events and what is plugged in.
 *
 * Nothing in here talks to the badge. It draws into a pax buffer it is handed, so the same code
 * can be rendered on a PC (see tools/screenshot) to look at a change without a badge.
 *
 * SPDX-FileCopyrightText: 2025 Badge.Team
 *
 * SPDX-License-Identifier: MIT
 */
#include "screen.h"
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include "pax_fonts.h"
#include "pax_gfx.h"
#include "pax_text.h"

static pax_buf_t* fb              = NULL;
static char       device_name[32] = {0};

// Paper and ink, with one accent that means "this is happening right now"
#define COL_BG     0xFFF3F3F0
#define COL_CARD   0xFFFFFFFF
#define COL_INK    0xFF1B1B1B
#define COL_SOFT   0xFF8C8C86
#define COL_LINE   0xFFD9D9D3
#define COL_ACCENT 0xFFE23A2E

// One line per kind of input event the BSP delivers, so a device that only speaks one of them
// still shows what the others are missing

static char const* const event_title[SCREEN_EVENT_COUNT] = {"Keyboard", "Navigation", "Action", "Scancode"};
static char              event_line[SCREEN_EVENT_COUNT][48];
static int               event_latest = -1;


/// A card with a heading. Returns the top of the space left to draw in.
static float card(float x, float y, float w, float h, char const* title) {
    pax_draw_round_rect(fb, COL_CARD, x, y, w, h, 10);
    pax_outline_round_rect(fb, COL_LINE, x, y, w, h, 10);
    pax_draw_text(fb, COL_SOFT, pax_font_saira_regular, 15, x + 14, y + 8, title);
    return y + 32;
}

/// "Gamepad - Stadia Controller, Bluetooth 1", or that nothing is connected
static void card_title(char* text, size_t size, char const* what, badge_hid_device_t const* device) {
    if (!device->connected) {
        snprintf(text, size, "%s - nothing connected", what);
    } else if (device->bluetooth) {
        snprintf(text, size, "%s - %.32s, Bluetooth %u", what, device->product, device->bt_slot + 1);
    } else {
        snprintf(text, size, "%s - %.32s", what, device->product[0] != '\0' ? device->product : "USB");
    }
}

/// Before a part is drawn again on its own: paint over it, and the outline that reaches a pixel
/// past its fill, in the colour under it
static void clear_rect(pax_col_t under, float x, float y, float w, float h, float radius) {
    pax_draw_round_rect(fb, under, x - 1.5f, y - 1.5f, w + 3, h + 3, radius + 1.5f);
}

static void clear_circle(pax_col_t under, float cx, float cy, float r) {
    pax_draw_circle(fb, under, cx, cy, r + 1.5f);
}

/// A key, a button, a mouse button: filled when it is down, an outline when it is not
static void key_rect(float x, float y, float w, float h, float radius, bool down) {
    pax_draw_round_rect(fb, down ? COL_ACCENT : COL_LINE, x, y, w, h, radius);
    if (!down) {
        pax_outline_round_rect(fb, COL_SOFT, x, y, w, h, radius);
    }
}

static void key_circle(float cx, float cy, float r, bool down, char const* label) {
    pax_draw_circle(fb, down ? COL_ACCENT : COL_LINE, cx, cy, r);
    if (!down) {
        pax_outline_circle(fb, COL_SOFT, cx, cy, r);
    }
    if (label != NULL) {
        pax_vec2f size = pax_text_size(pax_font_saira_regular, 15, label);
        pax_draw_text(fb, down ? COL_CARD : COL_INK, pax_font_saira_regular, 15, cx - size.x / 2, cy - size.y / 2,
                      label);
    }
}

/// One analog stick: a ring, a knob where the stick is standing, a dot where the centre is
static void draw_stick(float cx, float cy, float r, uint8_t ax, uint8_t ay, bool pressed, char const* label,
                       bool full) {
    pax_draw_circle(fb, COL_BG, cx, cy, r);
    pax_outline_circle(fb, pressed ? COL_ACCENT : COL_SOFT, cx, cy, r);
    pax_draw_circle(fb, COL_LINE, cx, cy, 2);

    float const reach = r - 10;
    float const dx    = ((float)ax - 128.0f) / 128.0f * reach;
    float const dy    = ((float)ay - 128.0f) / 128.0f * reach;
    pax_draw_circle(fb, pressed ? COL_ACCENT : COL_INK, cx + dx, cy + dy, 8);

    if (!full) {
        return;  // The label is still there: text drawn over itself grows bolder at the edges
    }
    pax_vec2f size = pax_text_size(pax_font_sky_mono, 12, label);
    pax_draw_text(fb, COL_SOFT, pax_font_sky_mono, 12, cx - size.x / 2, cy + r + 4, label);
}

/// What a pad calls the buttons this project has generic names for
typedef struct {
    char const* select;
    char const* start;
    char const* l4;
    char const* r4;
} button_names_t;

static button_names_t button_names(badge_hid_device_t const* state) {
    if (state->vid == 0x18D1 && state->pid == 0x9400) {
        return (button_names_t){"options", "menu", "assist", "capture"};
    }
    switch (state->gamepad.numbering) {
        case GAMEPAD_NUMBERING_PLAYSTATION:
            return (button_names_t){"share", "options", "pad", "mute"};
        case GAMEPAD_NUMBERING_DUALSHOCK3:
            return (button_names_t){"select", "start", "L4", "R4"};
        case GAMEPAD_NUMBERING_STANDARD:
        default:
            return (button_names_t){"select", "start", "L4", "R4"};
    }
}

typedef enum {
    SYMBOL_TRIANGLE,
    SYMBOL_CIRCLE,
    SYMBOL_CROSS,
    SYMBOL_SQUARE,
} symbol_t;

/// A PlayStation face button, with its shape drawn on it rather than a letter
static void key_symbol(float cx, float cy, float r, bool down, symbol_t symbol) {
    key_circle(cx, cy, r, down, NULL);
    pax_col_t const ink  = down ? COL_CARD : COL_INK;
    float const     size = r * 0.45f;
    switch (symbol) {
        case SYMBOL_TRIANGLE:
            pax_outline_tri(fb, ink, cx, cy - size, cx - size, cy + size * 0.75f, cx + size, cy + size * 0.75f);
            break;
        case SYMBOL_CIRCLE:
            pax_outline_circle(fb, ink, cx, cy, size);
            break;
        case SYMBOL_CROSS:
            pax_draw_line(fb, ink, cx - size, cy - size, cx + size, cy + size);
            pax_draw_line(fb, ink, cx - size, cy + size, cx + size, cy - size);
            break;
        case SYMBOL_SQUARE:
            pax_outline_rect(fb, ink, cx - size * 0.85f, cy - size * 0.85f, size * 1.7f, size * 1.7f);
            break;
    }
}

/// A shoulder button with its trigger above it: the trigger fills as it is pulled in, and its
/// outline lights up when the pad also reports it as a button
static void draw_shoulder(float x, float y, float w, uint8_t trigger, bool trigger_down, bool shoulder_down,
                          char const* trigger_label, char const* shoulder_label, bool label_left, bool full) {
    float const bar_h = 14;
    if (!full) {
        clear_rect(COL_CARD, x, y, w, bar_h, 7);
        clear_rect(COL_CARD, x, y + bar_h + 8, w, 14, 7);
    }
    pax_draw_round_rect(fb, COL_BG, x, y, w, bar_h, 7);
    float const filled = w * (float)trigger / 255.0f;
    if (filled > 6) {
        pax_draw_round_rect(fb, COL_ACCENT, x, y, filled, bar_h, 7);
    }
    pax_outline_round_rect(fb, trigger_down ? COL_ACCENT : COL_SOFT, x, y, w, bar_h, 7);

    key_rect(x, y + bar_h + 8, w, 14, 7, shoulder_down);

    if (!full) {
        return;
    }
    float const label_x = label_left ? x - 26 : x + w + 8;
    pax_draw_text(fb, COL_SOFT, pax_font_sky_mono, 12, label_x, y + 1, trigger_label);
    pax_draw_text(fb, COL_SOFT, pax_font_sky_mono, 12, label_x, y + bar_h + 9, shoulder_label);
}

/// A small round button with its name under it
static void center_button(float cx, float cy, float r, bool down, char const* label, bool full) {
    key_circle(cx, cy, r, down, NULL);
    if (!full) {
        return;
    }
    pax_vec2f size = pax_text_size(pax_font_sky_mono, 11, label);
    pax_draw_text(fb, COL_SOFT, pax_font_sky_mono, 11, cx - size.x / 2, cy + r + 3, label);
}

/// The gamepad card. With `before` NULL it is drawn whole. Otherwise only the parts whose values
/// differ from `before` are drawn again: each part covers itself completely, so nothing under it
/// needs drawing, and a moving stick costs one stick rather than the whole card.
static void draw_gamepad(float x, float y, float w, float h, badge_hid_device_t const* state,
                         badge_hid_device_t const* before) {
    bool const              full = before == NULL;
    gamepad_report_t const* g    = &state->gamepad;
    gamepad_report_t const* b    = full ? NULL : &before->gamepad;
#define CHANGED(test) (full || (test))

    char title[64];
    card_title(title, sizeof(title), "Gamepad", state);
    float const top = full ? card(x, y, w, h, title) : y + 32;

    button_names_t const names = button_names(state);
    float const             cx    = x + w / 2;

    // Triggers and shoulders above the body, where a hand finds them
    float const shoulder_w = 92;
    if (CHANGED(g->lt != b->lt || g->buttons.l2 != b->buttons.l2 || g->buttons.l1 != b->buttons.l1)) {
        draw_shoulder(x + 50, top + 2, shoulder_w, g->lt, g->buttons.l2, g->buttons.l1, "L2", "L1", true, full);
    }
    if (CHANGED(g->rt != b->rt || g->buttons.r2 != b->buttons.r2 || g->buttons.r1 != b->buttons.r1)) {
        draw_shoulder(x + w - 50 - shoulder_w, top + 2, shoulder_w, g->rt, g->buttons.r2, g->buttons.r1, "R2", "R1",
                      false, full);
    }

    // The body: a slab with a grip hanging off each end. Every shape is drawn a little larger in
    // the outline colour first and then filled, so the outline runs round the whole silhouette.
    float const body_x = x + 28;
    float const body_y = top + 50;
    float const body_w = w - 56;
    float const body_h = 132;
    float const grip_r = 58;
    float const grip_y = body_y + body_h - 8;
    float const grip_l = x + w * 0.22f;
    float const grip_r_x = x + w * 0.78f;

    if (full) {
        pax_draw_round_rect(fb, COL_SOFT, body_x - 1.5f, body_y - 1.5f, body_w + 3, body_h + 3, 44);
        pax_draw_circle(fb, COL_SOFT, grip_l, grip_y, grip_r + 1.5f);
        pax_draw_circle(fb, COL_SOFT, grip_r_x, grip_y, grip_r + 1.5f);
        pax_draw_round_rect(fb, COL_BG, body_x, body_y, body_w, body_h, 43);
        pax_draw_circle(fb, COL_BG, grip_l, grip_y, grip_r);
        pax_draw_circle(fb, COL_BG, grip_r_x, grip_y, grip_r);
    }

    // The d-pad, which is whichever of the hat switch, the stick or four buttons the pad has
    float const dpad_cx = x + w * 0.21f;
    float const dpad_cy = body_y + 52;
    float const arm     = 20;
    float const thick   = 20;
    if (CHANGED(g->dpad_up != b->dpad_up)) {
        if (!full) {
            clear_rect(COL_BG, dpad_cx - thick / 2, dpad_cy - arm - thick / 2, thick, arm, 4);
        }
        key_rect(dpad_cx - thick / 2, dpad_cy - arm - thick / 2, thick, arm, 4, g->dpad_up);
    }
    if (CHANGED(g->dpad_down != b->dpad_down)) {
        if (!full) {
            clear_rect(COL_BG, dpad_cx - thick / 2, dpad_cy + thick / 2, thick, arm, 4);
        }
        key_rect(dpad_cx - thick / 2, dpad_cy + thick / 2, thick, arm, 4, g->dpad_down);
    }
    if (CHANGED(g->dpad_left != b->dpad_left)) {
        if (!full) {
            clear_rect(COL_BG, dpad_cx - arm - thick / 2, dpad_cy - thick / 2, arm, thick, 4);
        }
        key_rect(dpad_cx - arm - thick / 2, dpad_cy - thick / 2, arm, thick, 4, g->dpad_left);
    }
    if (CHANGED(g->dpad_right != b->dpad_right)) {
        if (!full) {
            clear_rect(COL_BG, dpad_cx + thick / 2, dpad_cy - thick / 2, arm, thick, 4);
        }
        key_rect(dpad_cx + thick / 2, dpad_cy - thick / 2, arm, thick, 4, g->dpad_right);
    }
    // The middle square overlaps the inner ends of the arms: always draw it after them
    pax_draw_rect(fb, COL_LINE, dpad_cx - thick / 2, dpad_cy - thick / 2, thick, thick);

    // Face buttons, in the diamond everybody expects
    float const face_cx = x + w * 0.79f;
    float const face_cy = dpad_cy;
    float const spread  = 27;
    bool const letters = g->numbering == GAMEPAD_NUMBERING_STANDARD;
    if (CHANGED(g->buttons.y != b->buttons.y)) {
        if (!full) {
            clear_circle(COL_BG, face_cx, face_cy - spread, 14);
        }
        letters ? key_circle(face_cx, face_cy - spread, 14, g->buttons.y, "Y")
                : key_symbol(face_cx, face_cy - spread, 14, g->buttons.y, SYMBOL_TRIANGLE);
    }
    if (CHANGED(g->buttons.x != b->buttons.x)) {
        if (!full) {
            clear_circle(COL_BG, face_cx - spread, face_cy, 14);
        }
        letters ? key_circle(face_cx - spread, face_cy, 14, g->buttons.x, "X")
                : key_symbol(face_cx - spread, face_cy, 14, g->buttons.x, SYMBOL_SQUARE);
    }
    if (CHANGED(g->buttons.b != b->buttons.b)) {
        if (!full) {
            clear_circle(COL_BG, face_cx + spread, face_cy, 14);
        }
        letters ? key_circle(face_cx + spread, face_cy, 14, g->buttons.b, "B")
                : key_symbol(face_cx + spread, face_cy, 14, g->buttons.b, SYMBOL_CIRCLE);
    }
    if (CHANGED(g->buttons.a != b->buttons.a)) {
        if (!full) {
            clear_circle(COL_BG, face_cx, face_cy + spread, 14);
        }
        letters ? key_circle(face_cx, face_cy + spread, 14, g->buttons.a, "A")
                : key_symbol(face_cx, face_cy + spread, 14, g->buttons.a, SYMBOL_CROSS);
    }

    // The middle: select, home and start in a row, and the pad's extra two under them
    float const mid_y = body_y + 30;
    if (CHANGED(g->buttons.select != b->buttons.select)) {
        if (!full) {
            clear_circle(COL_BG, cx - 44, mid_y, 8);
        }
        center_button(cx - 44, mid_y, 8, g->buttons.select, names.select, full);
    }
    if (CHANGED(g->buttons.start != b->buttons.start)) {
        if (!full) {
            clear_circle(COL_BG, cx + 44, mid_y, 8);
        }
        center_button(cx + 44, mid_y, 8, g->buttons.start, names.start, full);
    }
    if (CHANGED(g->buttons.home != b->buttons.home)) {
        if (!full) {
            clear_circle(COL_BG, cx, mid_y + 2, 13);
        }
        key_circle(cx, mid_y + 2, 13, g->buttons.home, NULL);
        pax_draw_circle(fb, g->buttons.home ? COL_CARD : COL_SOFT, cx, mid_y + 2, 4);
    }
    if (CHANGED(g->buttons.l4 != b->buttons.l4)) {
        if (!full) {
            clear_circle(COL_BG, cx - 32, mid_y + 46, 7);
        }
        center_button(cx - 32, mid_y + 46, 7, g->buttons.l4, names.l4, full);
    }
    if (CHANGED(g->buttons.r4 != b->buttons.r4)) {
        if (!full) {
            clear_circle(COL_BG, cx + 32, mid_y + 46, 7);
        }
        center_button(cx + 32, mid_y + 46, 7, g->buttons.r4, names.r4, full);
    }

    // The sticks, low and inboard, with their own presses
    float const stick_cy = body_y + body_h - 4;
    if (CHANGED(g->lx != b->lx || g->ly != b->ly || g->buttons.l3 != b->buttons.l3)) {
        draw_stick(x + w * 0.35f, stick_cy, 27, g->lx, g->ly, g->buttons.l3, "L3", full);
    }
    if (CHANGED(g->rx != b->rx || g->ry != b->ry || g->buttons.r3 != b->buttons.r3)) {
        draw_stick(x + w * 0.65f, stick_cy, 27, g->rx, g->ry, g->buttons.r3, "R3", full);
    }

    if (!CHANGED(g->usage_buttons != b->usage_buttons)) {
        return;
    }

    // The numbers the pad gives its own buttons, so an unfamiliar one can be worked out by
    // pressing them one at a time
    char  extra[64];
    char* p    = extra;
    char* end  = extra + sizeof(extra);
    p         += snprintf(p, end - p, "HID buttons down:");
    bool any   = false;
    for (int u = 1; u <= 32 && p < end; u++) {
        if (g->usage_buttons & ((uint32_t)1 << (u - 1))) {
            p   += snprintf(p, end - p, " %d", u);
            any  = true;
        }
    }
    if (!any) {
        snprintf(p, end - p, " none");
    }
    if (!full) {
        pax_draw_rect(fb, COL_CARD, x + 10, y + h - 20, w - 20, 16);  // The line before
    }
    pax_draw_text(fb, COL_SOFT, pax_font_sky_mono, 12, x + 14, y + h - 18, extra);
#undef CHANGED
}

/// The mouse card, whole when `before` is NULL, otherwise only the parts that changed
static void draw_mouse(float x, float y, float w, float h, badge_hid_device_t const* state,
                       badge_hid_device_t const* before) {
    bool const  full = before == NULL;
    char title[64];
    card_title(title, sizeof(title), "Mouse", state);
    float const top = full ? card(x, y, w, h, title) : y + 32;

    mouse_report_t const* m = &state->mouse;

    // The mouse itself: a body with two buttons and a wheel, which is also the middle button
    float const body_w = 58;
    float const body_h = h - (top - y) - 12;
    float const body_x = x + 18;
    float const body_y = top;

    float const button_h = body_h * 0.42f;
    if (full || m->buttons.val != before->mouse.buttons.val) {
        pax_draw_round_rect(fb, COL_BG, body_x, body_y, body_w, body_h, 26);
        pax_outline_round_rect(fb, COL_SOFT, body_x, body_y, body_w, body_h, 26);

        if (m->buttons.button1) {
            pax_draw_round_rect(fb, COL_ACCENT, body_x + 2, body_y + 2, body_w / 2 - 3, button_h, 14);
        }
        if (m->buttons.button2) {
            pax_draw_round_rect(fb, COL_ACCENT, body_x + body_w / 2 + 1, body_y + 2, body_w / 2 - 3, button_h, 14);
        }
        pax_draw_line(fb, COL_SOFT, body_x + body_w / 2, body_y + 4, body_x + body_w / 2, body_y + button_h);
        pax_draw_line(fb, COL_SOFT, body_x + 4, body_y + button_h, body_x + body_w - 4, body_y + button_h);
        key_rect(body_x + body_w / 2 - 5, body_y + 8, 10, 20, 5, m->buttons.button3);
    }

    bool const moved = full || state->mouse_x != before->mouse_x || state->mouse_y != before->mouse_y ||
                       state->mouse_scroll != before->mouse_scroll || state->mouse_tilt != before->mouse_tilt;
    if (!moved) {
        return;
    }

    // How far it has travelled, and how far the wheel has turned
    char        text[32];
    float const text_x = body_x + body_w + 16;
    float       text_y = top + 2;
    if (!full) {
        pax_draw_rect(fb, COL_CARD, text_x - 2, text_y - 2, x + w - body_h - 14 - 4 - (text_x - 2), 18 * 4 + 2);
    }
    snprintf(text, sizeof(text), "x     %d", state->mouse_x);
    pax_draw_text(fb, COL_INK, pax_font_sky_mono, 12, text_x, text_y, text);
    snprintf(text, sizeof(text), "y     %d", state->mouse_y);
    pax_draw_text(fb, COL_INK, pax_font_sky_mono, 12, text_x, text_y += 18, text);
    snprintf(text, sizeof(text), "wheel %d", state->mouse_scroll);
    pax_draw_text(fb, COL_INK, pax_font_sky_mono, 12, text_x, text_y += 18, text);
    snprintf(text, sizeof(text), "tilt  %d", state->mouse_tilt);
    pax_draw_text(fb, COL_INK, pax_font_sky_mono, 12, text_x, text_y += 18, text);

    // Where the mouse has walked to, so the axes can be checked by moving it about. Counts are
    // scaled down to keep a desk sized sweep on the card, and clamped so it cannot walk off.
    float const pad_h = body_h;
    float const pad_w = pad_h;
    float const pad_x = x + w - pad_w - 14;
    float const pad_y = top;
    pax_draw_round_rect(fb, COL_BG, pad_x, pad_y, pad_w, pad_h, 6);
    pax_outline_round_rect(fb, COL_LINE, pad_x, pad_y, pad_w, pad_h, 6);

    float const pad_cx = pad_x + pad_w / 2;
    float const pad_cy = pad_y + pad_h / 2;
    pax_draw_line(fb, COL_LINE, pad_x + 6, pad_cy, pad_x + pad_w - 6, pad_cy);
    pax_draw_line(fb, COL_LINE, pad_cx, pad_y + 6, pad_cx, pad_y + pad_h - 6);

    float const reach_x = pad_w / 2 - 8;
    float const reach_y = pad_h / 2 - 8;
    float       px      = (float)state->mouse_x / 6.0f;
    float       py      = (float)state->mouse_y / 6.0f;
    px                  = px > reach_x ? reach_x : (px < -reach_x ? -reach_x : px);
    py                  = py > reach_y ? reach_y : (py < -reach_y ? -reach_y : py);

    pax_draw_circle(fb, COL_LINE, pad_cx, pad_cy, 3);
    pax_draw_circle(fb, COL_ACCENT, pad_cx + px, pad_cy + py, 5);
}

/// The events card has a row per kind of event, and under them one for the last report
#define EVENT_ROWS (SCREEN_EVENT_COUNT + 1)

static float events_top, events_row_h;

static void draw_events(float x, float y, float w, float h) {
    float const top = card(x, y, w, h, "Last event of each kind");

    float const row_h = (h - (top - y) - 10) / EVENT_ROWS;
    events_top        = top;
    events_row_h      = row_h;
    for (int i = 0; i < SCREEN_EVENT_COUNT; i++) {
        float const row_y = top + i * row_h;
        if (i == event_latest) {
            pax_draw_round_rect(fb, COL_BG, x + 8, row_y - 2, w - 16, row_h - 2, 5);
            pax_draw_round_rect(fb, COL_ACCENT, x + 8, row_y - 2, 3, row_h - 2, 2);
        }
        pax_draw_text(fb, COL_INK, pax_font_saira_regular, 15, x + 18, row_y, event_title[i]);
        pax_draw_text(fb, COL_SOFT, pax_font_sky_mono, 13, x + 18, row_y + 17, event_line[i]);
    }
}

/// The last report of the device that sent one last: its bytes, and how long after the one before
/// it came. The row under the events.
static void draw_report_row(float x, float w, badge_hid_state_t const* state) {
    float const row_y = events_top + SCREEN_EVENT_COUNT * events_row_h;
    pax_draw_rect(fb, COL_CARD, x + 8, row_y - 2, w - 16, events_row_h);

    badge_hid_device_t const* d = state->latest >= 0 ? &state->devices[state->latest] : NULL;
    char                      title[96];
    char                      line[80];
    if (d == NULL || !d->connected) {
        snprintf(title, sizeof(title), "Last report");
        snprintf(line, sizeof(line), "nothing yet");
    } else {
        // Whose it is shows as the lit chip in the strip
        if (d->interval_us != 0) {
            snprintf(title, sizeof(title), "Report %lu, %lu.%lu ms since the last", (unsigned long)d->reports,
                     (unsigned long)(d->interval_us / 1000), (unsigned long)(d->interval_us % 1000 / 100));
        } else {
            snprintf(title, sizeof(title), "Report %lu", (unsigned long)d->reports);
        }
        char* p = line;
        for (int i = 0; i < d->raw_length && p < line + sizeof(line) - 3; i++) {
            p += snprintf(p, line + sizeof(line) - p, "%02x", d->raw[i]);
            if (i + 1 < d->raw_length && (i & 3) == 3) {
                *p++ = ' ';
                *p   = '\0';
            }
        }
    }
    pax_draw_text(fb, COL_INK, pax_font_saira_regular, 15, x + 18, row_y, title);
    pax_draw_text(fb, COL_SOFT, pax_font_sky_mono, 13, x + 18, row_y + 17, line);
}

/// One chip per connected device, lit for the one that sent the last report, or that nothing is
static void draw_device_strip(float x, float y, float w, float h, badge_hid_state_t const* state) {
    pax_draw_round_rect(fb, COL_CARD, x, y, w, h, 8);
    pax_outline_round_rect(fb, COL_LINE, x, y, w, h, 8);

    float chip_x = x + 8;
    int   shown  = 0;
    for (int i = 0; i < BADGE_HID_MAX_DEVICES; i++) {
        badge_hid_device_t const* d = &state->devices[i];
        if (!d->connected) {
            continue;
        }
        static char const* const kind_name[] = {"keyboard", "mouse", "pad"};
        char const*              name = d->product[0] != '\0' ? d->product : kind_name[d->kind];
        char                     text[48];
        if (d->bluetooth) {
            snprintf(text, sizeof(text), "BT%u %.16s", d->bt_slot + 1, name);
        } else {
            snprintf(text, sizeof(text), "USB %.16s", name);
        }
        pax_vec2f const size   = pax_text_size(pax_font_sky_mono, 13, text);
        float const     chip_w = size.x + 30;
        if (chip_x + chip_w > x + w - 8) {
            break;  // No room: the rest are left out
        }
        bool const latest = state->latest == i;
        pax_draw_round_rect(fb, latest ? COL_INK : COL_BG, chip_x, y + 5, chip_w, h - 10, (h - 10) / 2);
        pax_draw_circle(fb, latest ? COL_ACCENT : COL_LINE, chip_x + 12, y + h / 2, 4);
        pax_draw_text(fb, latest ? COL_CARD : COL_INK, pax_font_sky_mono, 13, chip_x + 22, y + h / 2 - 8, text);
        chip_x += chip_w + 6;
        shown++;
    }
    if (shown == 0) {
        pax_draw_circle(fb, COL_LINE, x + 16, y + h / 2, 5);
        pax_draw_text(fb, COL_INK, pax_font_saira_regular, 16, x + 30, y + h / 2 - 10,
                      "Nothing connected, plug in a keyboard, mouse or gamepad, or F4 for Bluetooth");
    }
}

typedef struct {
    float x, y, w, h;
} rect_t;

static rect_t rect_strip, rect_pad, rect_mouse, rect_events, rect_page;

/// Everything the panel shows that never changes: the paper, the header and the hints
static void draw_chrome(char const* hints) {
    float const width    = pax_buf_get_width(fb);
    float const height   = pax_buf_get_height(fb);
    float const margin   = 10;
    float const header_h = 44;
    float const footer_h = 22;
    float const strip_h  = 34;

    rect_strip = (rect_t){margin, header_h + margin, width - margin * 2, strip_h};

    // The gamepad gets the room, the mouse and the event log share the rest
    float const body_y  = rect_strip.y + strip_h + margin;
    float const body_h  = height - body_y - footer_h - margin;
    float const left_w  = (width - margin * 3) * 0.58f;
    float const right_x = margin + left_w + margin;
    float const right_w = width - right_x - margin;
    float const mouse_h = body_h * 0.36f;

    rect_pad    = (rect_t){margin, body_y, left_w, body_h};
    rect_mouse  = (rect_t){right_x, body_y, right_w, mouse_h};
    rect_events = (rect_t){right_x, body_y + mouse_h + margin, right_w, body_h - mouse_h - margin};

    // A page of its own gets everything between the header and the hints
    rect_page = (rect_t){margin, rect_strip.y, width - margin * 2, height - rect_strip.y - footer_h - margin};

    pax_background(fb, COL_BG);

    pax_draw_rect(fb, COL_INK, 0, 0, width, header_h);
    pax_draw_text(fb, COL_CARD, pax_font_saira_regular, 24, margin + 4, 9, "USB HID host");
    if (device_name[0] != '\0') {
        pax_vec2f size = pax_text_size(pax_font_sky_mono, 13, device_name);
        pax_draw_text(fb, COL_SOFT, pax_font_sky_mono, 13, width - margin - 4 - size.x, 17, device_name);
    }

    pax_draw_text(fb, COL_SOFT, pax_font_sky_mono, 13, margin + 4, height - footer_h, hints);
}

static char const HINTS_HID[] = "F1 launcher   F2 backlight off   F3 backlight on   F4 bluetooth";
static char const HINTS_BLE[] = "F1 launcher   F4 back   F5 forget pairings   arrows pick   enter connect or hang up";

/// Which devices there are, and which one reported last: what the strip shows
static bool strip_changed(badge_hid_state_t const* a, badge_hid_state_t const* b) {
    if (a->latest != b->latest) {
        return true;
    }
    for (int i = 0; i < BADGE_HID_MAX_DEVICES; i++) {
        badge_hid_device_t const* x = &a->devices[i];
        badge_hid_device_t const* y = &b->devices[i];
        if (x->connected != y->connected || x->vid != y->vid || x->pid != y->pid || x->kind != y->kind ||
            x->bt_slot != y->bt_slot || strcmp(x->product, y->product) != 0) {
            return true;
        }
    }
    return false;
}

static bool gamepad_changed(badge_hid_device_t const* a, badge_hid_device_t const* b) {
    gamepad_report_t const* x = &a->gamepad;
    gamepad_report_t const* y = &b->gamepad;
    return x->buttons.val != y->buttons.val || x->usage_buttons != y->usage_buttons || x->lx != y->lx ||
           x->ly != y->ly || x->rx != y->rx || x->ry != y->ry || x->lt != y->lt || x->rt != y->rt ||
           x->dpad_up != y->dpad_up || x->dpad_down != y->dpad_down || x->dpad_left != y->dpad_left ||
           x->dpad_right != y->dpad_right;
}

static bool mouse_changed(badge_hid_device_t const* a, badge_hid_device_t const* b) {
    return a->mouse.buttons.val != b->mouse.buttons.val || a->mouse_x != b->mouse_x || a->mouse_y != b->mouse_y ||
           a->mouse_scroll != b->mouse_scroll || a->mouse_tilt != b->mouse_tilt;
}

/// Whether a card must be drawn whole: it shows another device, or the same one changed shape
static bool card_changed(badge_hid_device_t const* a, badge_hid_device_t const* b) {
    return a->connected != b->connected || a->vid != b->vid || a->pid != b->pid || a->bt_slot != b->bt_slot ||
           a->bluetooth != b->bluetooth || a->gamepad_seen != b->gamepad_seen || a->mouse_seen != b->mouse_seen ||
           a->gamepad.numbering != b->gamepad.numbering || strcmp(a->product, b->product) != 0;
}

/// The device a card shows: the one of its kind that reported last, else the first that is
/// connected, else an empty one
static badge_hid_device_t const* shown_device(badge_hid_state_t const* state, int8_t latest, badge_hid_kind_t kind) {
    static badge_hid_device_t const nothing = {.gamepad = {.lx = 128, .ly = 128, .rx = 128, .ry = 128}};
    if (latest >= 0 && state->devices[latest].connected) {
        return &state->devices[latest];
    }
    for (int i = 0; i < BADGE_HID_MAX_DEVICES; i++) {
        if (state->devices[i].connected && state->devices[i].kind == kind) {
            return &state->devices[i];
        }
    }
    return &nothing;
}

static badge_hid_state_t  drawn_state;
static badge_hid_device_t drawn_pad;
static badge_hid_device_t drawn_mouse;
static bool               events_dirty = true;

/// Repaint what changed, and only that. Filling a card costs far more than sending the frame, so
/// leaving the other three alone is the difference between a display that keeps up and one that
/// does not.
bool screen_refresh(badge_hid_state_t const* now, bool everything) {
    static badge_hid_state_t state;  // Too big for the caller's stack, with several devices
    state = *now;

    bool painted = everything;
    if (everything) {
        draw_chrome(HINTS_HID);
    }

    if (everything || strip_changed(&drawn_state, &state)) {
        draw_device_strip(rect_strip.x, rect_strip.y, rect_strip.w, rect_strip.h, &state);
        painted = true;
    }

    // Whole cards when they show another device, otherwise only the parts that moved
    badge_hid_device_t const pad       = *shown_device(&state, state.latest_gamepad, BADGE_HID_KIND_GAMEPAD);
    bool const               pad_whole = everything || card_changed(&drawn_pad, &pad);
    if (pad_whole || gamepad_changed(&drawn_pad, &pad)) {
        draw_gamepad(rect_pad.x, rect_pad.y, rect_pad.w, rect_pad.h, &pad, pad_whole ? NULL : &drawn_pad);
        painted = true;
    }
    badge_hid_device_t const mouse       = *shown_device(&state, state.latest_mouse, BADGE_HID_KIND_MOUSE);
    bool const               mouse_whole = everything || card_changed(&drawn_mouse, &mouse);
    if (mouse_whole || mouse_changed(&drawn_mouse, &mouse)) {
        draw_mouse(rect_mouse.x, rect_mouse.y, rect_mouse.w, rect_mouse.h, &mouse, mouse_whole ? NULL : &drawn_mouse);
        painted = true;
    }

    bool const events_drawn = everything || events_dirty;
    if (events_drawn) {
        draw_events(rect_events.x, rect_events.y, rect_events.w, rect_events.h);
        events_dirty = false;
        painted      = true;
    }
    badge_hid_device_t const* was = drawn_state.latest >= 0 ? &drawn_state.devices[drawn_state.latest] : NULL;
    badge_hid_device_t const* is  = state.latest >= 0 ? &state.devices[state.latest] : NULL;
    if (events_drawn || drawn_state.latest != state.latest ||
        (is != NULL && was != NULL && is->reports != was->reports)) {
        draw_report_row(rect_events.x, rect_events.w, &state);
        painted = true;
    }

    drawn_state = state;
    drawn_pad   = pad;
    drawn_mouse = mouse;
    return painted;
}

void screen_init(pax_buf_t* buffer, char const* name) {
    fb = buffer;
    strlcpy(device_name, name != NULL ? name : "", sizeof(device_name));
    for (int i = 0; i < SCREEN_EVENT_COUNT; i++) {
        snprintf(event_line[i], sizeof(event_line[i]), "nothing yet");
    }
    event_latest = -1;
    events_dirty = true;
}

void screen_set_event(screen_event_t kind, char const* line) {
    if (kind < 0 || kind >= SCREEN_EVENT_COUNT) {
        return;
    }
    strlcpy(event_line[kind], line, sizeof(event_line[kind]));
    event_latest = kind;
    events_dirty = true;
}

// ---------------------------------------------------------------------------
// Bluetooth page
// ---------------------------------------------------------------------------

static char const* ble_hid_status_text(ble_hid_snapshot_t const* ble) {
    switch (ble->status) {
        case BLE_HID_STATUS_OFF:
            return "off";
        case BLE_HID_STATUS_STARTING:
            return "starting the radio...";
        case BLE_HID_STATUS_SCANNING:
            return "scanning";
        case BLE_HID_STATUS_CONNECTING:
            return "connecting";
        case BLE_HID_STATUS_FAILED:
        default:
            return "failed";
    }
}

static char const* ble_hid_kind_text(ble_hid_kind_t kind) {
    switch (kind) {
        case BLE_HID_KIND_KEYBOARD:
            return "keyboard";
        case BLE_HID_KIND_MOUSE:
            return "mouse";
        case BLE_HID_KIND_GAMEPAD:
            return "gamepad";
        case BLE_HID_KIND_HID:
            return "HID";
        case BLE_HID_KIND_OTHER:
        default:
            return "";
    }
}

/// The end of the log, newest line at the bottom
static void draw_log(float x, float top, float bottom, logtail_t const* log) {
    float const line_h = 15;
    int const   fits   = (int)((bottom - top) / line_h);
    int         first  = LOGTAIL_LINES - fits;
    if (first < 0) {
        first = 0;
    }
    float line_y = top;
    for (int i = first; i < LOGTAIL_LINES; i++) {
        if (log->lines[i][0] == '\0') {
            continue;
        }
        pax_draw_text(fb, COL_SOFT, pax_font_sky_mono, 11, x, line_y, log->lines[i]);
        line_y += line_h;
    }
}

static void draw_ble(float x, float y, float w, float h, ble_hid_snapshot_t const* ble, int selected,
                     logtail_t const* log) {
    char title[96];
    if (ble->status == BLE_HID_STATUS_CONNECTING) {
        snprintf(title, sizeof(title), "Bluetooth LE - %s: %s", ble_hid_status_text(ble), ble->connecting);
    } else {
        snprintf(title, sizeof(title), "Bluetooth LE - %s", ble_hid_status_text(ble));
    }
    float top = card(x, y, w, h, title);

    char text[96];
    if (ble->status == BLE_HID_STATUS_FAILED) {
        pax_draw_text(fb, COL_ACCENT, pax_font_saira_regular, 16, x + 14, top + 4, ble->error);
        return;
    }
    if (ble->status == BLE_HID_STATUS_SCANNING) {
        snprintf(text, sizeof(text), "%u devices, %" PRIu32 " advertisements heard", ble->count, ble->adverts);
        pax_vec2f size = pax_text_size(pax_font_sky_mono, 13, text);
        pax_draw_text(fb, COL_SOFT, pax_font_sky_mono, 13, x + w - 14 - size.x, y + 10, text);
    }
    if (ble->status == BLE_HID_STATUS_CONNECTING) {
        pax_draw_text(fb, COL_INK, pax_font_saira_regular, 16, x + 14, top + 4,
                      "Pairing and reading its HID service. Esc gives up.");
        float log_top = top + 34;
        if (ble->error[0] != '\0') {
            pax_draw_text(fb, COL_ACCENT, pax_font_saira_regular, 16, x + 14, top + 26, ble->error);
            log_top += 24;
        }
        draw_log(x + 14, log_top, y + h - 8, log);
        return;
    }
    if (ble->connected_count > 0) {
        // Who is connected, as the player each one is
        char* p   = text;
        char* end = text + sizeof(text);
        p        += snprintf(p, end - p, "Connected:");
        for (int i = 0; i < ble->connected_count && p < end; i++) {
            p += snprintf(p, end - p, "  BT%u %.20s", ble->connected[i].slot + 1, ble->connected[i].name);
        }
        pax_draw_text(fb, COL_INK, pax_font_saira_regular, 15, x + 14, top, text);
        top += 24;
    }
    if (ble->error[0] != '\0') {
        // What happened to the last connection, above the list
        pax_draw_text(fb, COL_ACCENT, pax_font_sky_mono, 13, x + 14, top + 2, ble->error);
        top += 22;
    }

    float const row_h = 22;
    int const   rows  = (int)((y + h - top - 8) / row_h);
    for (int i = 0; i < ble->count && i < rows; i++) {
        ble_hid_device_t const* d     = &ble->devices[i];
        float const         row_y = top + i * row_h;
        bool const          hid   = d->kind != BLE_HID_KIND_OTHER;

        if (i == selected) {
            pax_draw_round_rect(fb, COL_LINE, x + 8, row_y - 1, w - 16, row_h - 2, 5);
        } else if (hid) {
            pax_draw_round_rect(fb, COL_BG, x + 8, row_y - 1, w - 16, row_h - 2, 5);
        }
        if (hid) {
            pax_draw_round_rect(fb, COL_ACCENT, x + 8, row_y - 1, 3, row_h - 2, 2);
        }

        // The address the way it is usually written: most significant byte first
        snprintf(text, sizeof(text), "%02X:%02X:%02X:%02X:%02X:%02X", d->addr[5], d->addr[4], d->addr[3], d->addr[2],
                 d->addr[1], d->addr[0]);
        pax_draw_text(fb, COL_SOFT, pax_font_sky_mono, 13, x + 18, row_y + 2, text);

        pax_draw_text(fb, d->name[0] != '\0' ? COL_INK : COL_SOFT, pax_font_saira_regular, 15, x + 210, row_y,
                      d->name[0] != '\0' ? d->name : "(no name)");

        int connected_slot = -1;
        for (int c = 0; c < ble->connected_count; c++) {
            if (memcmp(ble->connected[c].addr, d->addr, 6) == 0) {
                connected_slot = ble->connected[c].slot;
            }
        }
        if (connected_slot >= 0) {
            snprintf(text, sizeof(text), "BT%d, connected", connected_slot + 1);
            pax_draw_text(fb, COL_INK, pax_font_sky_mono, 13, x + w - 250, row_y + 2, text);
        } else if (hid) {
            pax_draw_text(fb, COL_ACCENT, pax_font_sky_mono, 13, x + w - 210, row_y + 2, ble_hid_kind_text(d->kind));
        }

        // Signal strength: -100 dBm is nothing, -40 dBm is right next to it
        float const bar_x = x + w - 120;
        float const bar_w = 60;
        float       level = ((float)d->rssi + 100.0f) / 60.0f;
        level             = level < 0 ? 0 : (level > 1 ? 1 : level);
        pax_draw_round_rect(fb, COL_LINE, bar_x, row_y + 6, bar_w, 8, 4);
        pax_draw_round_rect(fb, hid ? COL_ACCENT : COL_SOFT, bar_x, row_y + 6, bar_w * level, 8, 4);
        snprintf(text, sizeof(text), "%d", d->rssi);
        pax_draw_text(fb, COL_SOFT, pax_font_sky_mono, 13, bar_x + bar_w + 8, row_y + 2, text);
    }
}

bool screen_refresh_ble(ble_hid_snapshot_t const* ble, int selected, logtail_t const* log, bool everything) {
    static uint32_t drawn_generation = 0;
    static int      drawn_selected   = -1;
    static uint32_t drawn_log        = 0;
    bool const      log_changed = ble->status == BLE_HID_STATUS_CONNECTING && log->sequence != drawn_log;
    if (!everything && ble->generation == drawn_generation && selected == drawn_selected && !log_changed) {
        return false;
    }
    if (everything) {
        draw_chrome(HINTS_BLE);
    }
    draw_ble(rect_page.x, rect_page.y, rect_page.w, rect_page.h, ble, selected, log);
    drawn_generation = ble->generation;
    drawn_log        = log->sequence;
    drawn_selected   = selected;
    return true;
}

