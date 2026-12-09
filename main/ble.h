/*
 * Bluetooth LE over the radio coprocessor: for now it only scans, and keeps a list of what it
 * hears, so the screen can show whether the link to the radio works at all.
 *
 * The P4 has no radio of its own. The ESP32-C6 runs the BLE controller and hands its HCI to the
 * P4 over the ESP-Hosted SDIO link, and NimBLE runs here on the P4 as the host.
 *
 * Nothing in this header needs NimBLE, so the screen code can include it on a PC too.
 *
 * SPDX-FileCopyrightText: 2025 Badge.Team
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

/// How far bringing up Bluetooth has got
typedef enum {
    BLE_STATUS_OFF,       ///< Not started: the radio stays off until someone asks for it
    BLE_STATUS_STARTING,  ///< Powering the radio, opening the link, starting the controller
    BLE_STATUS_SCANNING,  ///< Up and listening for advertisements
    BLE_STATUS_FAILED,    ///< Something on the way up failed, see error
} ble_status_t;

/// What a device says it is, from its advertised appearance or the services it lists
typedef enum {
    BLE_KIND_OTHER,
    BLE_KIND_HID,  ///< Lists the HID service (0x1812) but no appearance that says which kind
    BLE_KIND_KEYBOARD,
    BLE_KIND_MOUSE,
    BLE_KIND_GAMEPAD,
} ble_kind_t;

/// One device that has been heard
typedef struct {
    uint8_t    addr[6];  ///< As it goes over the air: least significant byte first
    uint8_t    addr_type;
    char       name[32];  ///< Empty when it never sent one
    int8_t     rssi;
    ble_kind_t kind;
    uint32_t   seen_ms;  ///< When it was last heard, in milliseconds since boot
} ble_device_t;

#define BLE_MAX_DEVICES 24

/// A copy of everything there is to show, taken in one go
typedef struct {
    ble_status_t status;
    char         error[48];  ///< What failed, when status is BLE_STATUS_FAILED
    uint32_t     generation;  ///< Bumped on every change, so a reader can tell when to redraw
    uint32_t     adverts;     ///< Advertisements heard in all, a sign of life even when the list is full
    uint8_t      count;
    ble_device_t devices[BLE_MAX_DEVICES];  ///< HID devices first, then by signal strength
} ble_snapshot_t;

/// Power the radio and start scanning, in a task of its own. Returns at once; calling it again
/// does nothing.
void ble_start(void);

/// Copy the current state out
void ble_get_snapshot(ble_snapshot_t* out);
