/*
 * Bluetooth LE over the radio coprocessor, see ble.h
 *
 * The order of bringing it up follows ESP-Hosted's example host_nimble_bleprph_host_only_vhci:
 * open the link to the coprocessor, start its BT controller, then NimBLE.
 *
 * SPDX-FileCopyrightText: 2025 Badge.Team
 *
 * SPDX-License-Identifier: MIT
 */
#include "ble.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "bsp/power.h"
#include "esp_hosted.h"
#include "esp_hosted_misc.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "wifi_remote.h"

static char const TAG[] = "ble";

#define BLE_UUID_HID_SERVICE 0x1812

// Appearance values from the Bluetooth Assigned Numbers, category HID
#define APPEARANCE_KEYBOARD 0x03C1
#define APPEARANCE_MOUSE    0x03C2
#define APPEARANCE_JOYSTICK 0x03C3
#define APPEARANCE_GAMEPAD  0x03C4

static portMUX_TYPE   lock     = portMUX_INITIALIZER_UNLOCKED;
static ble_snapshot_t state    = {0};
static bool           started  = false;
static uint8_t        own_addr = 0;

static uint32_t now_ms(void) {
    return (uint32_t)(esp_timer_get_time() / 1000);
}

static void set_status(ble_status_t status, char const* error) {
    taskENTER_CRITICAL(&lock);
    state.status = status;
    strlcpy(state.error, error != NULL ? error : "", sizeof(state.error));
    state.generation++;
    taskEXIT_CRITICAL(&lock);
}

static void fail(char const* what, int code) {
    char text[48];
    snprintf(text, sizeof(text), "%s (%d)", what, code);
    ESP_LOGE(TAG, "%s", text);
    set_status(BLE_STATUS_FAILED, text);
}

static ble_kind_t kind_of(struct ble_hs_adv_fields const* fields) {
    if (fields->appearance_is_present) {
        switch (fields->appearance) {
            case APPEARANCE_KEYBOARD:
                return BLE_KIND_KEYBOARD;
            case APPEARANCE_MOUSE:
                return BLE_KIND_MOUSE;
            case APPEARANCE_JOYSTICK:
            case APPEARANCE_GAMEPAD:
                return BLE_KIND_GAMEPAD;
            default:
                break;
        }
    }
    for (int i = 0; i < fields->num_uuids16; i++) {
        if (fields->uuids16[i].value == BLE_UUID_HID_SERVICE) {
            return BLE_KIND_HID;
        }
    }
    return BLE_KIND_OTHER;
}

/// HID devices first, then the strongest signal
static int compare_devices(void const* a, void const* b) {
    ble_device_t const* x     = a;
    ble_device_t const* y     = b;
    bool const          x_hid = x->kind != BLE_KIND_OTHER;
    bool const          y_hid = y->kind != BLE_KIND_OTHER;
    if (x_hid != y_hid) {
        return x_hid ? -1 : 1;
    }
    return (int)y->rssi - (int)x->rssi;
}

/// Note one advertisement or scan response. Called from the NimBLE host task.
static void heard(struct ble_gap_disc_desc const* disc) {
    struct ble_hs_adv_fields fields;
    bool const parsed = ble_hs_adv_parse_fields(&fields, disc->data, disc->length_data) == 0;

    taskENTER_CRITICAL(&lock);
    state.adverts++;

    ble_device_t* device = NULL;
    for (int i = 0; i < state.count; i++) {
        if (memcmp(state.devices[i].addr, disc->addr.val, 6) == 0 &&
            state.devices[i].addr_type == disc->addr.type) {
            device = &state.devices[i];
            break;
        }
    }
    if (device == NULL) {
        if (state.count < BLE_MAX_DEVICES) {
            device = &state.devices[state.count++];
        } else {
            // Full: make room by forgetting the one heard longest ago
            device = &state.devices[0];
            for (int i = 1; i < state.count; i++) {
                if (state.devices[i].seen_ms < device->seen_ms) {
                    device = &state.devices[i];
                }
            }
        }
        memset(device, 0, sizeof(*device));
        memcpy(device->addr, disc->addr.val, 6);
        device->addr_type = disc->addr.type;
    }

    device->rssi    = disc->rssi;
    device->seen_ms = now_ms();
    if (parsed) {
        // A scan response carries the name and an advertisement the rest, so only ever add
        if (fields.name != NULL && fields.name_len > 0) {
            size_t length = fields.name_len < sizeof(device->name) - 1 ? fields.name_len : sizeof(device->name) - 1;
            memcpy(device->name, fields.name, length);
            device->name[length] = '\0';
        }
        ble_kind_t kind = kind_of(&fields);
        if (kind != BLE_KIND_OTHER) {
            device->kind = kind;
        }
    }

    qsort(state.devices, state.count, sizeof(state.devices[0]), compare_devices);
    state.generation++;
    taskEXIT_CRITICAL(&lock);
}

static void scan(void);

static int gap_event(struct ble_gap_event* event, void* arg) {
    switch (event->type) {
        case BLE_GAP_EVENT_DISC:
            heard(&event->disc);
            return 0;
        case BLE_GAP_EVENT_DISC_COMPLETE:
            scan();  // Never stop listening
            return 0;
        default:
            return 0;
    }
}

static void scan(void) {
    struct ble_gap_disc_params params = {
        .passive           = 0,  // Ask for scan responses: that is where most devices put their name
        .filter_duplicates = 0,  // Keep hearing them, so the signal strength stays current
    };
    int rc = ble_gap_disc(own_addr, BLE_HS_FOREVER, &params, gap_event, NULL);
    if (rc != 0) {
        fail("scan did not start", rc);
        return;
    }
    set_status(BLE_STATUS_SCANNING, NULL);
}

static void on_sync(void) {
    int rc = ble_hs_util_ensure_addr(0);
    if (rc != 0) {
        fail("no Bluetooth address", rc);
        return;
    }
    rc = ble_hs_id_infer_auto(0, &own_addr);
    if (rc != 0) {
        fail("no address type", rc);
        return;
    }
    scan();
}

static void on_reset(int reason) {
    fail("controller reset", reason);
}

static void host_task(void* arg) {
    nimble_port_run();  // Returns only when nimble_port_stop() is called
    nimble_port_freertos_deinit();
}

static void start_task(void* arg) {
    // The launcher turns the radio off before it starts an app. ESP-Hosted does not survive being
    // opened again on a live link, so a radio that is on anyway is restarted first.
    bsp_radio_state_t previous = BSP_POWER_RADIO_STATE_OFF;
    bsp_power_get_radio_state(&previous);
    if (previous != BSP_POWER_RADIO_STATE_OFF) {
        bsp_power_set_radio_state(BSP_POWER_RADIO_STATE_OFF);
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    esp_err_t res = bsp_power_set_radio_state(BSP_POWER_RADIO_STATE_APPLICATION);
    if (res != ESP_OK) {
        fail("radio power", res);
        vTaskDelete(NULL);
    }

    res = wifi_remote_initialize();
    if (res != ESP_OK) {
        fail("ESP-Hosted init", res);
        vTaskDelete(NULL);
    }

    int rc = esp_hosted_connect_to_slave();
    if (rc != 0) {
        fail("no link to the radio", rc);
        vTaskDelete(NULL);
    }

    res = esp_hosted_bt_controller_init();
    if (res != ESP_OK) {
        fail("BT controller init", res);
        vTaskDelete(NULL);
    }
    res = esp_hosted_bt_controller_enable();
    if (res != ESP_OK) {
        fail("BT controller enable", res);
        vTaskDelete(NULL);
    }

    res = nimble_port_init();
    if (res != ESP_OK) {
        fail("NimBLE init", res);
        vTaskDelete(NULL);
    }

    ble_hs_cfg.sync_cb  = on_sync;
    ble_hs_cfg.reset_cb = on_reset;
    nimble_port_freertos_init(host_task);

    vTaskDelete(NULL);
}

void ble_start(void) {
    if (started) {
        return;
    }
    started = true;
    set_status(BLE_STATUS_STARTING, NULL);
    if (xTaskCreate(start_task, "ble_start", 4096, NULL, 5, NULL) != pdPASS) {
        fail("no memory for a task", 0);
    }
}

void ble_get_snapshot(ble_snapshot_t* out) {
    taskENTER_CRITICAL(&lock);
    *out = state;
    taskEXIT_CRITICAL(&lock);
}
