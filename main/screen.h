/*
 * What the panel shows. Draws into a pax buffer and nothing else, so it also runs on a PC.
 *
 * SPDX-FileCopyrightText: 2025 Badge.Team
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <stdbool.h>
#include "badge_hid_host.h"
#include "ble_hid_host.h"
#include "logtail.h"
#include "pax_gfx.h"

/// One line per kind of input event the BSP delivers, so a device that only speaks one of them
/// still shows what the others are missing
typedef enum {
    SCREEN_EVENT_KEYBOARD,
    SCREEN_EVENT_NAVIGATION,
    SCREEN_EVENT_ACTION,
    SCREEN_EVENT_SCANCODE,
    SCREEN_EVENT_COUNT,
} screen_event_t;

/// Draw into this buffer from now on. The device name goes in the header.
void screen_init(pax_buf_t* buffer, char const* device_name);

/// The latest event of one kind, as one line of text
void screen_set_event(screen_event_t kind, char const* line);

/// Repaint what changed since the last call, or everything. Returns whether anything was drawn,
/// so the caller knows whether to send the frame to the panel.
bool screen_refresh(badge_hid_state_t const* state, bool everything);

/// Draw the Bluetooth page instead of the HID one, with row `selected` marked as the one Enter
/// connects to (-1 for none). While it connects, the page shows the end of the log instead of
/// the list. Returns whether anything was drawn.
bool screen_refresh_ble(ble_hid_snapshot_t const* ble, int selected, logtail_t const* log, bool everything);
