/*
 * Turns what badgeteam/hid-host decodes into the reports this project prints and navigates by.
 *
 * SPDX-FileCopyrightText: 2024-2025 chegewara
 * SPDX-FileCopyrightText: 2025 Badge.Team
 *
 * SPDX-License-Identifier: MIT
 */
#include "badge_hid_drivers.h"
#include <string.h>
#include "esp_log.h"
#include "usb/hid.h"

static char const TAG[] = "BADGE_HID_DRIVER";

/// Buttons that fit in the named part of gamepad_report_t, before up/down/left/right
#define GAMEPAD_NAMED_BUTTONS 15

typedef struct {
    uint8_t  usage;
    uint32_t bit;
} button_name_t;

#define A      (1u << 0)
#define B      (1u << 1)
#define X      (1u << 2)
#define Y      (1u << 3)
#define SELECT (1u << 4)
#define START  (1u << 5)
#define L1     (1u << 6)
#define R1     (1u << 7)
#define L2     (1u << 8)
#define R2     (1u << 9)
#define L3     (1u << 10)
#define R3     (1u << 11)
#define HOME   (1u << 12)
#define L4     (1u << 13)
#define R4     (1u << 14)

/// The numbering Linux and Android name. SDL's Stadia driver (SDL_hidapi_stadia.c) reads the same
/// bits under the same names. The Stadia has no 9 and 10: its triggers press 19 and 20, and 17 and
/// 18 are its Assistant and Capture buttons.
static const button_name_t standard_names[] = {
    {1, A},       {2, B},       {4, X},   {5, Y},   {7, L1},   {8, R1},   {9, L2},   {10, R2},  {11, SELECT},
    {12, START},  {13, HOME},   {14, L3}, {15, R3}, {17, L4},  {18, R4},  {19, L2},  {20, R2},
};

/// DualShock 4 and DualSense, as their descriptors number the buttons. 14 is the touchpad click
/// and 15 the DualSense's mute button.
static const button_name_t playstation_names[] = {
    {1, X},       {2, A},       {3, B},   {4, Y},   {5, L1},   {6, R1},   {7, L2},   {8, R2},  {9, SELECT},
    {10, START},  {11, L3},     {12, R3}, {13, HOME}, {14, L4}, {15, R4},
};

/// DualShock 3. 5 to 8 are its d-pad, which hid-host turns into directions.
static const button_name_t dualshock3_names[] = {
    {1, SELECT}, {2, L3}, {3, R3}, {4, START}, {9, L2},  {10, R2}, {11, L1},
    {12, R1},    {13, Y}, {14, B}, {15, A},    {16, X},  {17, HOME},
};

#define COUNT(array) (sizeof(array) / sizeof((array)[0]))

static uint32_t name_buttons(uint32_t usage_buttons, gamepad_numbering_t numbering) {
    button_name_t const* names = standard_names;
    size_t               count = COUNT(standard_names);
    if (numbering == GAMEPAD_NUMBERING_PLAYSTATION) {
        names = playstation_names;
        count = COUNT(playstation_names);
    } else if (numbering == GAMEPAD_NUMBERING_DUALSHOCK3) {
        names = dualshock3_names;
        count = COUNT(dualshock3_names);
    }

    uint32_t named = 0;
    for (size_t i = 0; i < count; i++) {
        if (usage_buttons & ((uint32_t)1 << (names[i].usage - 1))) {
            named |= names[i].bit;
        }
    }
    return named;
}

#define SONY_VID        0x054C
#define DUALSHOCK3_PID  0x0268

gamepad_numbering_t gamepad_numbering(const hid_gamepad_t* gamepad, uint16_t vid, uint16_t pid) {
    if (vid == SONY_VID) {
        return pid == DUALSHOCK3_PID ? GAMEPAD_NUMBERING_DUALSHOCK3 : GAMEPAD_NUMBERING_PLAYSTATION;
    }

    // A clone of a DualShock 4 has its own IDs but keeps Sony's descriptor: a hat, buttons 1 to 14,
    // the sticks in x, y, z and rz, and the triggers in rx and ry. A pad that numbers the
    // standard way names its triggers as brake and accelerator, or has none.
    hid_layout_t const* layout = &gamepad->layout;
    if (layout->hat.present && layout->button_count == 14 && layout->z.present && layout->rz.present &&
        layout->rx.present && layout->ry.present && !layout->brake.present && !layout->accelerator.present) {
        for (uint16_t i = 0; i < 14; i++) {
            if (layout->button_usage[i] != i + 1) {
                return GAMEPAD_NUMBERING_STANDARD;
            }
        }
        return GAMEPAD_NUMBERING_PLAYSTATION;
    }

    return GAMEPAD_NUMBERING_STANDARD;
}

/// Mouse buttons that fit in mouse_report_t
#define MOUSE_BUTTONS 8

// The decoder of the functions without one
static hid_decoder_t shared = {0};

/// @brief Read an axis as a byte with 128 in the middle, whatever range the device reports in
///
/// Devices disagree about what a centered stick reads as: 128 on most, 0 on one that reports
/// signed. Both come out centered here, so the caller can subtract 128 and be done.
static uint8_t axis_to_byte(const uint8_t* data, int length, const hid_field_t* field) {
    if (!field->present) {
        return 128;
    }

    int32_t span = field->logical_max - field->logical_min;
    if (span <= 0) {
        return 128;
    }

    int32_t value = hid_layout_read(data, length, field);
    if (value < field->logical_min) {
        value = field->logical_min;
    }
    if (value > field->logical_max) {
        value = field->logical_max;
    }

    return (uint8_t)(((value - field->logical_min) * 255 + span / 2) / span);
}

/// @brief The right stick, which sits in z and rz on most pads and in rx and ry on the rest
static void right_stick(const hid_layout_t* layout, const hid_field_t** x, const hid_field_t** y) {
    *x = layout->z.present ? &layout->z : &layout->rx;
    *y = layout->rz.present ? &layout->rz : &layout->ry;
}

/// @brief The analog triggers: brake and accelerator on a pad that names them, and otherwise rx
/// and ry when the right stick took z and rz, as on a DualShock 4. NULL when there are none.
static void triggers(const hid_layout_t* layout, const hid_field_t** left, const hid_field_t** right) {
    *left  = NULL;
    *right = NULL;
    if (layout->brake.present || layout->accelerator.present) {
        *left  = &layout->brake;
        *right = &layout->accelerator;
    } else if (layout->z.present && layout->rz.present) {
        *left  = &layout->rx;
        *right = &layout->ry;
    }
}

/// @brief A trigger as a byte, 0 released and 255 pulled all the way, or 0 when there is none
static uint8_t trigger_to_byte(const uint8_t* data, int length, const hid_field_t* field) {
    if (field == NULL || !field->present || field->logical_max <= field->logical_min) {
        return 0;
    }
    return axis_to_byte(data, length, field);
}

mouse_report_t parse_mouse_report(const uint8_t* const data, const int length, const hid_layout_t* layout) {
    mouse_report_t report = {0};

    if (layout == NULL || !layout->valid) {
        ESP_LOGW(TAG, "No layout for mouse!");
        return report;
    }

    const uint8_t* body = data;
    int            left = length;
    if (!hid_layout_strip_report_id(layout, &body, &left)) {
        // A report for some other part of the device, a battery level or a media key
        return report;
    }

    for (uint16_t button = 0; button < layout->button_count && button < MOUSE_BUTTONS; button++) {
        if (hid_layout_read_button(body, left, layout, button)) {
            report.buttons.val |= (uint8_t)(1u << button);
        }
    }

    report.x_displacement = (int16_t)hid_layout_read(body, left, &layout->x);
    report.y_displacement = (int16_t)hid_layout_read(body, left, &layout->y);
    report.scroll         = (int8_t)hid_layout_read(body, left, &layout->wheel);

    return report;
}

gamepad_report_t parse_gamepad_report(const uint8_t* const data, const int length, const hid_gamepad_t* pad,
                                      gamepad_numbering_t numbering) {
    // Sticks centred, so a report that cannot be decoded never reads as pushed hard up-left.
    // `valid` stays false until the report has been decoded.
    gamepad_report_t report = {.lx = 128, .ly = 128, .rx = 128, .ry = 128};

    if (!hid_gamepad_is_open(pad)) {
        ESP_LOGW(TAG, "No layout for gamepad!");
        return report;
    }

    hid_gamepad_state_t state;
    if (!hid_gamepad_decode(pad, data, length, &state)) {
        // A report for some other part of the device
        return report;
    }

    report.report_id = pad->layout.report_id;
    report.numbering = numbering;

    // Buttons are named by the usage the descriptor gave them rather than by where they sit in the
    // report. A pad is free to list them in any order, and a Stadia controller lists them
    // backwards, so reading by position calls its Capture button "button one".
    report.buttons.val = name_buttons(state.usage_buttons, numbering);

    report.usage_buttons = state.usage_buttons;

    report.buttons.up    = state.up;
    report.buttons.down  = state.down;
    report.buttons.left  = state.left;
    report.buttons.right = state.right;

    report.dpad_up    = state.dpad_up;
    report.dpad_down  = state.dpad_down;
    report.dpad_left  = state.dpad_left;
    report.dpad_right = state.dpad_right;

    const uint8_t* body = data;
    int            left = length;
    if (!hid_layout_strip_report_id(&pad->layout, &body, &left)) {
        return report;
    }

    const hid_field_t* rx = NULL;
    const hid_field_t* ry = NULL;
    right_stick(&pad->layout, &rx, &ry);

    report.lx = axis_to_byte(body, left, &pad->layout.x);
    report.ly = axis_to_byte(body, left, &pad->layout.y);
    report.rx = axis_to_byte(body, left, rx);
    report.ry = axis_to_byte(body, left, ry);

    const hid_field_t* lt = NULL;
    const hid_field_t* rt = NULL;
    triggers(&pad->layout, &lt, &rt);
    report.lt = trigger_to_byte(body, left, lt);
    report.rt = trigger_to_byte(body, left, rt);

    report.valid = true;
    return report;
}

mouse_report_t handle_mouse_event(const uint8_t* const data, const int length) {
    return hid_decoder_mouse(&shared, data, length);
}

gamepad_report_t handle_gamepad_event(const uint8_t* const data, const int length) {
    return hid_decoder_gamepad(&shared, data, length);
}

const hid_gamepad_quirk_t* badge_hid_gamepad_quirk(void) {
    return hid_decoder_quirk(&shared);
}

mouse_report_t hid_decoder_mouse(const hid_decoder_t* decoder, const uint8_t* data, int length) {
    return parse_mouse_report(data, length, &decoder->mouse_layout);
}

gamepad_report_t hid_decoder_gamepad(const hid_decoder_t* decoder, const uint8_t* data, int length) {
    return parse_gamepad_report(data, length, &decoder->gamepad, decoder->numbering);
}

const hid_gamepad_quirk_t* hid_decoder_quirk(const hid_decoder_t* decoder) {
    return hid_gamepad_is_open(&decoder->gamepad) ? decoder->gamepad.quirk : NULL;
}

/// @brief Say where the controls of a mouse were found, for the log
static void log_mouse_layout(const hid_layout_t* layout) {
    ESP_LOGI(TAG, "Mouse layout: report id %d, %d buttons", layout->report_id, layout->button_count);
    if (layout->x.present) {
        ESP_LOGI(TAG, "  X: offset %u bits, size %u bits", layout->x.bit_offset, layout->x.bit_size);
    }
    if (layout->y.present) {
        ESP_LOGI(TAG, "  Y: offset %u bits, size %u bits", layout->y.bit_offset, layout->y.bit_size);
    }
    if (layout->wheel.present) {
        ESP_LOGI(TAG, "  Scroll: offset %u bits, size %u bits", layout->wheel.bit_offset, layout->wheel.bit_size);
    }
}

esp_err_t decode_descriptor_register_driver(const uint8_t* const desc, const int desc_len, const uint8_t proto,
                                            const uint16_t vid, const uint16_t pid) {
    return hid_decoder_open(&shared, desc, desc_len, proto, vid, pid);
}

esp_err_t hid_decoder_open(hid_decoder_t* decoder, const uint8_t* desc, int desc_len, uint8_t proto, uint16_t vid,
                           uint16_t pid) {
    memset(decoder, 0, sizeof(*decoder));
    decoder->proto = proto;

    if (HID_PROTOCOL_KEYBOARD == proto) {
        ESP_LOGI(TAG, "Keyboard uses generic (boot) driver");
        return ESP_OK;
    }

    if (HID_PROTOCOL_MOUSE == proto) {
        ESP_LOGI(TAG, "Mouse driver analysing");
        ESP_LOG_BUFFER_HEX(TAG, desc, desc_len);
        if (hid_layout_parse(desc, (size_t)desc_len, &decoder->mouse_layout)) {
            log_mouse_layout(&decoder->mouse_layout);
        } else {
            ESP_LOGW(TAG, "Could not parse mouse layout");
        }
        return ESP_OK;
    }

    ESP_LOGI(TAG, "Gamepad driver analysing");
    ESP_LOG_BUFFER_HEX(TAG, desc, desc_len);
    if (!hid_gamepad_open(&decoder->gamepad, desc, (size_t)desc_len, vid, pid)) {
        ESP_LOGW(TAG, "Could not identify gamepad-compatible descriptor");
        return ESP_OK;
    }

    static char const* const numbering_name[] = {"standard", "PlayStation", "DualShock 3"};
    decoder->numbering                        = gamepad_numbering(&decoder->gamepad, vid, pid);
    ESP_LOGI(TAG, "Gamepad buttons numbered the %s way", numbering_name[decoder->numbering]);

    return ESP_OK;
}
