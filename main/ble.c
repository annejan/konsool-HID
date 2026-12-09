/*
 * Bluetooth LE over the radio coprocessor, see ble.h
 *
 * The order of bringing it up follows ESP-Hosted's example host_nimble_bleprph_host_only_vhci:
 * open the link to the coprocessor, start its BT controller, then NimBLE. Connecting and the HID
 * side follow ESP-IDF's example esp_hid_host: ESP-IDF's esp_hidh connects, pairs, finds the HID
 * service and reads the report map, and hands over each input report.
 *
 * SPDX-FileCopyrightText: 2025 Badge.Team
 *
 * SPDX-License-Identifier: MIT
 */
#include "ble.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "badge_hid_host.h"
#include "bsp/power.h"
#include "esp_heap_caps.h"
#include "esp_hidh.h"
#include "esp_hosted.h"
#include "esp_hosted_misc.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "nvs.h"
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

// Set while connecting or connected, so the end of a scan does not start the next one
static volatile bool busy = false;

// The device to connect to, handed from ble_connect() to the task that connects
static ble_device_t target;

// The link to it, once there is one, so ble_cancel() can hang up. -1 when there is none.
static volatile int target_conn = -1;

// Not in a header of NimBLE: the example that uses it declares it the same way
void ble_store_config_init(void);

// Reconnecting by itself: the devices NimBLE has a bond with, as their identity addresses.
// Read on the host task only.
#define MAX_BONDS 8
static ble_addr_t bonded[MAX_BONDS];
static int        bonded_count = 0;

// False after Esc: a pad that was hung up on would otherwise be back a moment later
static volatile bool auto_connect = true;

// The last automatic attempt, so a pad that keeps refusing is not tried with every advertisement
static ble_addr_t last_auto_addr;
static uint32_t   last_auto_ms = 0;
#define AUTO_RETRY_MS 10000

// NVS: whether to start Bluetooth with the app, set once a device connected
static char const NVS_NAMESPACE[] = "usb-hid-host";
static char const NVS_AUTOSTART[] = "ble_autostart";

static void set_autostart(bool on) {
    nvs_handle_t nvs;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &nvs) != ESP_OK) {
        return;
    }
    nvs_set_u8(nvs, NVS_AUTOSTART, on ? 1 : 0);
    nvs_commit(nvs);
    nvs_close(nvs);
}

bool ble_autostart_wanted(void) {
    nvs_handle_t nvs;
    uint8_t      on = 0;
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &nvs) == ESP_OK) {
        nvs_get_u8(nvs, NVS_AUTOSTART, &on);
        nvs_close(nvs);
    }
    return on != 0;
}

/// Read the bonds again. On the host task, or before it runs.
static void load_bonds(void) {
    int count = 0;
    if (ble_store_util_bonded_peers(bonded, &count, MAX_BONDS) != 0) {
        count = 0;
    }
    bonded_count = count;
}

static bool is_bonded(ble_addr_t const* addr) {
    for (int i = 0; i < bonded_count; i++) {
        if (ble_addr_cmp(&bonded[i], addr) == 0) {
            return true;
        }
    }
    return false;
}

/// Free heap, to the log on the card: what Bluetooth costs at run time
static void log_heap(char const* when) {
    ESP_LOGI(TAG, "Heap %s: %u K internal free (smallest %u K), %u K PSRAM free", when,
             (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024),
             (unsigned)(heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL) / 1024),
             (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024));
}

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
void ble_connect(ble_device_t const* device);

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

    ble_device_t const heard_device = *device;

    qsort(state.devices, state.count, sizeof(state.devices[0]), compare_devices);
    state.generation++;
    taskEXIT_CRITICAL(&lock);

    // A device we have a bond with is back: connect, without waiting for a key
    if (auto_connect && !busy && is_bonded(&disc->addr)) {
        uint32_t const now = now_ms();
        bool const     same = ble_addr_cmp(&last_auto_addr, &disc->addr) == 0;
        if (!same || now - last_auto_ms > AUTO_RETRY_MS) {
            last_auto_addr = disc->addr;
            last_auto_ms   = now;
            ESP_LOGI(TAG, "%s has a bond, connecting by itself", heard_device.name);
            ble_connect(&heard_device);
        }
    }
}

static void scan(void);

static int gap_event(struct ble_gap_event* event, void* arg) {
    switch (event->type) {
        case BLE_GAP_EVENT_DISC:
            heard(&event->disc);
            return 0;
        case BLE_GAP_EVENT_DISC_COMPLETE:
            if (!busy) {
                scan();  // Never stop listening, unless a connection needs the radio
            }
            return 0;
        default:
            return 0;
    }
}

static void scan(void) {
    if (ble_gap_disc_active()) {
        return;
    }
    struct ble_gap_disc_params params = {
        .passive           = 0,  // Ask for scan responses: that is where most devices put their name
        .filter_duplicates = 0,  // Keep hearing them, so the signal strength stays current
    };
    int rc = ble_gap_disc(own_addr, BLE_HS_FOREVER, &params, gap_event, NULL);
    if (rc != 0) {
        fail("scan did not start", rc);
        return;
    }
    taskENTER_CRITICAL(&lock);
    state.status = BLE_STATUS_SCANNING;  // Keeps the error, so a failed connect stays readable
    state.generation++;
    taskEXIT_CRITICAL(&lock);
}

/// Back to scanning after a connection ended or never started, with what went wrong
static void connection_over(char const* error) {
    taskENTER_CRITICAL(&lock);
    strlcpy(state.error, error != NULL ? error : "", sizeof(state.error));
    state.peer[0] = '\0';
    taskEXIT_CRITICAL(&lock);
    busy = false;
    scan();
}

/// Watches every GAP event, also those of the connection esp_hidh opened. esp_hidh does not
/// notice when pairing fails or the device hangs up while it reads the services: it waits for
/// ever. This at least puts on the page what happened.
static int gap_watch(struct ble_gap_event* event, void* arg) {
    char text[48] = "";
    if (event->type == BLE_GAP_EVENT_CONNECT && event->connect.status == 0 && busy) {
        target_conn = event->connect.conn_handle;
    } else if (event->type == BLE_GAP_EVENT_ENC_CHANGE && event->enc_change.status != 0) {
        snprintf(text, sizeof(text), "pairing failed (0x%x)", event->enc_change.status);
    } else if (event->type == BLE_GAP_EVENT_DISCONNECT) {
        if (event->disconnect.conn.conn_handle == target_conn) {
            target_conn = -1;
        }
        snprintf(text, sizeof(text), "hung up (0x%x)", event->disconnect.reason);
    }
    if (text[0] == '\0') {
        return 0;
    }
    ESP_LOGW(TAG, "%s", text);
    taskENTER_CRITICAL(&lock);
    if (state.status == BLE_STATUS_CONNECTING) {
        strlcpy(state.error, text, sizeof(state.error));
        state.generation++;
    }
    taskEXIT_CRITICAL(&lock);
    return 0;
}

static struct ble_gap_event_listener gap_listener;

static void connect_task(void* arg) {
    // The controller cannot scan and connect at once
    ble_gap_disc_cancel();

    // Blocks until connected, paired and the HID service is read, or until it fails
    ESP_LOGI(TAG, "Connecting to %s, address type %u", target.name, target.addr_type);
    esp_hidh_dev_t* dev = esp_hidh_dev_open(target.addr, ESP_HID_TRANSPORT_BLE, target.addr_type);
    if (dev == NULL) {
        ESP_LOGW(TAG, "Could not connect to %s", target.name);
        char error[sizeof(state.error)];
        taskENTER_CRITICAL(&lock);
        strlcpy(error, state.error[0] != '\0' ? state.error : "could not connect", sizeof(error));
        taskEXIT_CRITICAL(&lock);
        target_conn = -1;
        connection_over(error);
    }
    vTaskDelete(NULL);
}

void ble_cancel(void) {
    auto_connect = false;  // Until the next connect by hand
    if (!busy) {
        return;
    }
    int const conn = target_conn;
    if (conn >= 0) {
        // The open or the HID close event takes it from here, back to scanning
        ble_gap_terminate((uint16_t)conn, BLE_ERR_REM_USER_CONN_TERM);
    } else {
        ble_gap_conn_cancel();  // Not connected yet: the open fails and goes back to scanning
    }
}

void ble_forget(void) {
    set_autostart(false);
    ble_cancel();
    ble_store_clear();
    bonded_count = 0;
    taskENTER_CRITICAL(&lock);
    strlcpy(state.error, "pairings forgotten", sizeof(state.error));
    state.generation++;
    taskEXIT_CRITICAL(&lock);
}

void ble_connect(ble_device_t const* device) {
    taskENTER_CRITICAL(&lock);
    bool const ready = state.status == BLE_STATUS_SCANNING && !busy;
    if (ready) {
        busy   = true;
        target = *device;
        state.status = BLE_STATUS_CONNECTING;
        state.error[0] = '\0';
        strlcpy(state.peer, device->name[0] != '\0' ? device->name : "(no name)", sizeof(state.peer));
        state.generation++;
    }
    taskEXIT_CRITICAL(&lock);
    if (!ready) {
        return;
    }
    if (xTaskCreate(connect_task, "ble_connect", 4096, NULL, 5, NULL) != pdPASS) {
        connection_over("no memory for a task");
    }
}

/// What esp_hidh tells about the device, on its own event task
static void hidh_event(void* arg, esp_event_base_t base, int32_t id, void* data) {
    esp_hidh_event_data_t* param = data;
    switch ((esp_hidh_event_t)id) {
        case ESP_HIDH_OPEN_EVENT: {
            esp_hidh_dev_t* dev = param->open.dev;
            if (param->open.status != ESP_OK || dev == NULL) {
                connection_over("could not open");
                break;
            }
            size_t                    num_maps = 0;
            esp_hid_raw_report_map_t* maps     = NULL;
            if (esp_hidh_dev_report_maps_get(dev, &num_maps, &maps) != ESP_OK || num_maps == 0) {
                esp_hidh_dev_close(dev);  // The close event goes back to scanning
                break;
            }
            ESP_LOGI(TAG, "Open: %u report maps, the first %u bytes", (unsigned)num_maps, maps[0].len);
            char const* name = esp_hidh_dev_name_get(dev);
            // A device with more than one report map is rare: the first is the one with the input
            badge_hid_bt_connected(maps[0].data, maps[0].len, esp_hidh_dev_vendor_id_get(dev),
                                   esp_hidh_dev_product_id_get(dev), name != NULL ? name : target.name);
            ESP_LOGI(TAG, "Report map read, connected");
            // From now on: start Bluetooth with the app, and connect to this one by itself
            auto_connect = true;
            set_autostart(true);
            load_bonds();
            log_heap("with a device connected");
            taskENTER_CRITICAL(&lock);
            state.status = BLE_STATUS_CONNECTED;
            if (name != NULL && name[0] != '\0') {
                strlcpy(state.peer, name, sizeof(state.peer));
            }
            state.generation++;
            taskEXIT_CRITICAL(&lock);
            break;
        }
        case ESP_HIDH_INPUT_EVENT: {
            if (param->input.map_index != 0) {
                break;
            }
            // Over USB the report ID is the first byte of the report. Over Bluetooth each report
            // has a characteristic of its own and comes without it, so put it back.
            uint8_t report[65];
            int     length = 0;
            if (param->input.report_id != 0) {
                report[length++] = (uint8_t)param->input.report_id;
            }
            size_t copy = param->input.length;
            if (copy > sizeof(report) - length) {
                copy = sizeof(report) - length;
            }
            memcpy(report + length, param->input.data, copy);
            badge_hid_bt_report(report, length + (int)copy);
            break;
        }
        case ESP_HIDH_CLOSE_EVENT: {
            char reason[48];
            snprintf(reason, sizeof(reason), "disconnected (%d)", param->close.reason);
            badge_hid_bt_disconnected();
            target_conn = -1;
            connection_over(reason);
            break;
        }
        default:
            break;
    }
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
    load_bonds();
    ESP_LOGI(TAG, "%d bonded devices", bonded_count);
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
    log_heap("before Bluetooth");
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

    ble_hs_cfg.sync_cb         = on_sync;
    ble_hs_cfg.reset_cb        = on_reset;
    ble_hs_cfg.store_status_cb = ble_store_util_status_rr;

    // After the callbacks above: esp_hidh wraps them, and sets up pairing with bonding
    esp_hidh_config_t const hidh_config = {
        .callback         = hidh_event,
        .event_stack_size = 4096,
        .callback_arg     = NULL,
    };
    res = esp_hidh_init(&hidh_config);
    if (res != ESP_OK) {
        fail("HID host init", res);
        vTaskDelete(NULL);
    }
    ble_store_config_init();  // Bonds, kept in NVS

    // esp_hidh asks for LE Secure Connections. With NimBLE's default crypto, TinyCrypt, that
    // failed: a Stadia pad answered DHKey Check Failed (0x50B). sdkconfigs/tanmatsu selects
    // mbedTLS instead (CONFIG_BT_NIMBLE_CRYPTO_STACK_MBEDTLS), and the same pad pairs.

    ble_gap_event_listener_register(&gap_listener, gap_watch, NULL);

    nimble_port_freertos_init(host_task);
    log_heap("with Bluetooth up");

    vTaskDelete(NULL);
}

void ble_start(void) {
    if (started) {
        return;
    }
    started = true;
    // Every step of connecting, for the end of the log the page shows while it connects
    esp_log_level_set("NIMBLE_HIDH", ESP_LOG_DEBUG);
    esp_log_level_set("ESP_HIDH", ESP_LOG_DEBUG);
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
