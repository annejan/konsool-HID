/*
 * Bluetooth LE over the radio coprocessor: scans, keeps a list of what it hears, and connects to
 * one HID device at a time. Its reports go to the same parsing as those of a USB device.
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
    BLE_STATUS_CONNECTING,  ///< Connecting, pairing and reading the report map of one device
    BLE_STATUS_CONNECTED,   ///< One device is connected and its reports are being read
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
    char         error[48];  ///< What failed: the start when FAILED, else the last connect
    char         peer[32];   ///< The device that is connected, or being connected to
    uint32_t     generation;  ///< Bumped on every change, so a reader can tell when to redraw
    uint32_t     adverts;     ///< Advertisements heard in all, a sign of life even when the list is full
    uint8_t      count;
    ble_device_t devices[BLE_MAX_DEVICES];  ///< HID devices first, then by signal strength
} ble_snapshot_t;

/// Power the radio and start scanning, in a task of its own. Returns at once; calling it again
/// does nothing.
void ble_start(void);

/// @brief Connect to one device from the list, in the background
///
/// Stops the scan, connects, pairs and reads the report map. The scan starts again when the
/// device goes away, or when connecting fails. Does nothing unless the status is SCANNING.
void ble_connect(ble_device_t const* device);

/// @brief Give up connecting, or hang up the device that is connected, and scan again
///
/// Also stops connecting by itself to bonded devices, until the next connect by hand.
void ble_cancel(void);

/// @brief Forget every bond, and stop starting Bluetooth with the app
void ble_forget(void);

/// @brief Whether Bluetooth should start with the app: a device connected before. Reads NVS.
bool ble_autostart_wanted(void);


/// Copy the current state out
void ble_get_snapshot(ble_snapshot_t* out);
