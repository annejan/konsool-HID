#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include "badge_hid_host.h"
#include "ble.h"
#include "logtail.h"
#include "esp_timer.h"
#include "screen.h"
#include "bsp/device.h"
#include "bsp/display.h"
#include "bsp/input.h"
#include "bsp/power.h"
#include "bsp/storage.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "nvs_flash.h"
#include "pax_fonts.h"
#include "pax_gfx.h"
#include "pax_text.h"
#include "portmacro.h"

// Constants
static char const TAG[] = "main";

// Global variables
static size_t                     display_h_res        = 0;
static size_t                     display_v_res        = 0;
static bsp_display_color_format_t display_color_format = BSP_DISPLAY_COLOR_FORMAT_16_565RGB;
static bsp_display_endianness_t   display_data_endian  = BSP_DISPLAY_ENDIAN_LITTLE;
static pax_buf_t                  fb                   = {0};
static QueueHandle_t              input_event_queue    = NULL;
static char                       device_name[32]      = {0};

void blit(void) {
    esp_err_t res = bsp_display_blit(0, 0, display_h_res, display_v_res, pax_buf_get_pixels(&fb));
    if (res != ESP_OK) {
        ESP_LOGE(TAG, "Failed to blit to display: %s", esp_err_to_name(res));
    }
}

static char const* navigation_key_name(bsp_input_navigation_key_t key) {
    switch (key) {
        case BSP_INPUT_NAVIGATION_KEY_ESC:
            return "escape";
        case BSP_INPUT_NAVIGATION_KEY_LEFT:
            return "left";
        case BSP_INPUT_NAVIGATION_KEY_RIGHT:
            return "right";
        case BSP_INPUT_NAVIGATION_KEY_UP:
            return "up";
        case BSP_INPUT_NAVIGATION_KEY_DOWN:
            return "down";
        case BSP_INPUT_NAVIGATION_KEY_HOME:
            return "home";
        case BSP_INPUT_NAVIGATION_KEY_END:
            return "end";
        case BSP_INPUT_NAVIGATION_KEY_PGUP:
            return "page up";
        case BSP_INPUT_NAVIGATION_KEY_PGDN:
            return "page down";
        case BSP_INPUT_NAVIGATION_KEY_MENU:
            return "menu";
        case BSP_INPUT_NAVIGATION_KEY_START:
            return "start";
        case BSP_INPUT_NAVIGATION_KEY_SELECT:
            return "select";
        case BSP_INPUT_NAVIGATION_KEY_RETURN:
            return "return";
        case BSP_INPUT_NAVIGATION_KEY_SUPER:
            return "super";
        case BSP_INPUT_NAVIGATION_KEY_TAB:
            return "tab";
        case BSP_INPUT_NAVIGATION_KEY_BACKSPACE:
            return "backspace";
        case BSP_INPUT_NAVIGATION_KEY_SPACE_L:
            return "space (left)";
        case BSP_INPUT_NAVIGATION_KEY_SPACE_M:
            return "space";
        case BSP_INPUT_NAVIGATION_KEY_SPACE_R:
            return "space (right)";
        case BSP_INPUT_NAVIGATION_KEY_F1:
            return "F1";
        case BSP_INPUT_NAVIGATION_KEY_F2:
            return "F2";
        case BSP_INPUT_NAVIGATION_KEY_F3:
            return "F3";
        case BSP_INPUT_NAVIGATION_KEY_F4:
            return "F4";
        case BSP_INPUT_NAVIGATION_KEY_F5:
            return "F5";
        case BSP_INPUT_NAVIGATION_KEY_F6:
            return "F6";
        case BSP_INPUT_NAVIGATION_KEY_F7:
            return "F7";
        case BSP_INPUT_NAVIGATION_KEY_F8:
            return "F8";
        case BSP_INPUT_NAVIGATION_KEY_F9:
            return "F9";
        case BSP_INPUT_NAVIGATION_KEY_F10:
            return "F10";
        case BSP_INPUT_NAVIGATION_KEY_F11:
            return "F11";
        case BSP_INPUT_NAVIGATION_KEY_F12:
            return "F12";
        case BSP_INPUT_NAVIGATION_KEY_GAMEPAD_A:
            return "gamepad A";
        case BSP_INPUT_NAVIGATION_KEY_GAMEPAD_B:
            return "gamepad B";
        case BSP_INPUT_NAVIGATION_KEY_GAMEPAD_X:
            return "gamepad X";
        case BSP_INPUT_NAVIGATION_KEY_GAMEPAD_Y:
            return "gamepad Y";
        case BSP_INPUT_NAVIGATION_KEY_JOYSTICK_PRESS:
            return "joystick press";
        case BSP_INPUT_NAVIGATION_KEY_VOLUME_UP:
            return "volume up";
        case BSP_INPUT_NAVIGATION_KEY_VOLUME_DOWN:
            return "volume down";
        case BSP_INPUT_NAVIGATION_KEY_NONE:
        default:
            return "unknown";
    }
}

static bool showing_ble = false;

// The Bluetooth page: what it showed last, and the device picked on it. The pick is kept by
// address, because the list sorts itself again with every advertisement.
static ble_snapshot_t ble;  // Too big for the main task's stack
static logtail_t      log_tail;
static ble_status_t   ble_status_seen = BLE_STATUS_OFF;
static uint8_t        picked_addr[6];
static bool           picked          = false;

/// Where the picked device is in the list now, or the first one when it is gone
static int picked_row(void) {
    if (ble.count == 0) {
        return -1;
    }
    for (int i = 0; i < ble.count; i++) {
        if (picked && memcmp(ble.devices[i].addr, picked_addr, 6) == 0) {
            return i;
        }
    }
    memcpy(picked_addr, ble.devices[0].addr, 6);
    picked = true;
    return 0;
}

static void pick_row(int row) {
    if (row < 0 || row >= ble.count) {
        return;
    }
    memcpy(picked_addr, ble.devices[row].addr, 6);
    picked = true;
}

/// Repaint what changed, and send the frame only if something did
static void refresh(bool everything) {
    if (showing_ble) {
        // A scan changes something with every advertisement it hears, many times a second: a
        // redraw for each would take all the time there is
        static int64_t        last_drawn = 0;
        int64_t const now = esp_timer_get_time();
        if (!everything && now - last_drawn < 50 * 1000) {
            return;
        }
        ble_get_snapshot(&ble);
        if (ble.status != ble_status_seen) {
            bool const just_connected = ble.status == BLE_STATUS_CONNECTED;
            ble_status_seen           = ble.status;
            if (just_connected) {
                // Show what the device sends rather than the list it was picked from
                showing_ble = false;
                refresh(true);
                return;
            }
        }
        logtail_get(&log_tail);
        int const row = ble.status == BLE_STATUS_SCANNING ? picked_row() : -1;
        if (screen_refresh_ble(&ble, row, &log_tail, everything)) {
            blit();
            last_drawn = now;
        }
        return;
    }

    badge_hid_state_t state;
    badge_hid_get_state(&state);
    int64_t const start = esp_timer_get_time();
    if (screen_refresh(&state, everything)) {
        int64_t const drawn = esp_timer_get_time();
        blit();
        int64_t const sent = esp_timer_get_time();
        // To the log on the card: where the time of a slow frame goes
        if (sent - start > 20 * 1000) {
            ESP_LOGI(TAG, "Slow frame: %d ms drawing, %d ms sending", (int)((drawn - start) / 1000),
                     (int)((sent - drawn) / 1000));
        }
    }
}

void app_main(void) {
    // Start the GPIO interrupt service
    gpio_install_isr_service(0);

    // The console goes quiet once USB runs as a host: keep the log for the screen
    logtail_start();

    // Initialize the Non Volatile Storage service
    esp_err_t res = nvs_flash_init();
    if (res == ESP_ERR_NVS_NO_FREE_PAGES || res == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        res = nvs_flash_init();
    }
    ESP_ERROR_CHECK(res);

    // Ask for the colour format the panel actually runs at. Handed no configuration the BSP falls
    // back to 16 bit, and the display stays dark.
    bsp_configuration_t const bsp_configuration = {
        .display =
            {
                .requested_color_format = BSP_DISPLAY_COLOR_FORMAT_24_888RGB,
                .num_fbs                = 1,
            },
    };
    ESP_ERROR_CHECK(bsp_device_initialize(&bsp_configuration));

    if (bsp_device_get_name(device_name, sizeof(device_name)) != ESP_OK) {
        device_name[0] = '\0';
    }

    // The log to the card too, when there is one: the console is gone once USB runs as a host
    if (bsp_storage_mount(BSP_STORAGE_TYPE_SDCARD, "/sd") == ESP_OK) {
        mkdir("/sd/usb-hid-host", 0777);
        logtail_to_file("/sd/usb-hid-host/log.txt");
    }

    // Get display parameters and rotation
    res = bsp_display_get_parameters(&display_h_res, &display_v_res, &display_color_format, &display_data_endian);
    ESP_ERROR_CHECK(res);  // Check that the display parameters have been initialized
    bsp_display_rotation_t display_rotation = bsp_display_get_default_rotation();

    // Nothing turns the backlight on for us, and whatever ran before us may well have turned it off
    bsp_display_set_backlight_brightness(100);

    // Convert BSP color format into PAX buffer type
    pax_buf_type_t format = PAX_BUF_24_888RGB;
    switch (display_color_format) {
        case BSP_DISPLAY_COLOR_FORMAT_16_565RGB:
            format = PAX_BUF_16_565RGB;
            break;
        case BSP_DISPLAY_COLOR_FORMAT_24_888RGB:
            format = PAX_BUF_24_888RGB;
            break;
        default:
            break;
    }

    // Convert BSP display rotation format into PAX orientation type
    pax_orientation_t orientation = PAX_O_UPRIGHT;
    switch (display_rotation) {
        case BSP_DISPLAY_ROTATION_90:
            orientation = PAX_O_ROT_CCW;
            break;
        case BSP_DISPLAY_ROTATION_180:
            orientation = PAX_O_ROT_HALF;
            break;
        case BSP_DISPLAY_ROTATION_270:
            orientation = PAX_O_ROT_CW;
            break;
        case BSP_DISPLAY_ROTATION_0:
        default:
            orientation = PAX_O_UPRIGHT;
            break;
    }

    // Initialize graphics stack
    pax_buf_init(&fb, NULL, display_h_res, display_v_res, format);
    pax_buf_reversed(&fb, display_data_endian == BSP_DISPLAY_ENDIAN_BIG);
    pax_buf_set_orientation(&fb, orientation);

    // Get input event queue from BSP
    ESP_ERROR_CHECK(bsp_input_get_queue(&input_event_queue));

    // Put something on screen before bringing up USB, so the display says what this is even if no
    // device ever turns up
    screen_init(&fb, device_name);
    refresh(true);

    // Power to USB
    bsp_power_set_usb_host_boost_enabled(true);

    ESP_ERROR_CHECK(badge_hid_init(input_event_queue));

    // A Bluetooth device connected before: start the radio now, so it reconnects by itself
    if (ble_autostart_wanted()) {
        ble_start();
    }

    ESP_LOGI(TAG, "Waiting for USB HID input on %s", device_name[0] != '\0' ? device_name : "this device");

    while (1) {
        bsp_input_event_t event;
        char              line[48];

        // Sticks and mouse movement do not turn into BSP events, so the queue is polled rather
        // than waited on and the reports are picked up in between
        if (xQueueReceive(input_event_queue, &event, pdMS_TO_TICKS(10)) == pdTRUE) {
            switch (event.type) {
                case INPUT_EVENT_TYPE_KEYBOARD: {
                    if (event.args_keyboard.ascii == '\b' || event.args_keyboard.ascii == '\t') {
                        continue;  // Ignore backspace & tab keyboard events
                    }
                    ESP_LOGI(TAG, "Keyboard event %c (%02x) %s", event.args_keyboard.ascii,
                             (uint8_t)event.args_keyboard.ascii, event.args_keyboard.utf8);
                    snprintf(line, sizeof(line),
                             "'%c' 0x%02x  %s  mods 0x%" PRIX32, event.args_keyboard.ascii,
                             (uint8_t)event.args_keyboard.ascii, event.args_keyboard.utf8,
                             event.args_keyboard.modifiers);
                    screen_set_event(SCREEN_EVENT_KEYBOARD, line);
                    break;
                }

                case INPUT_EVENT_TYPE_NAVIGATION: {
                    char const* key_name = navigation_key_name(event.args_navigation.key);
                    ESP_LOGI(TAG, "Navigation event %s: %s", key_name,
                             event.args_navigation.state ? "pressed" : "released");

                    if (event.args_navigation.key == BSP_INPUT_NAVIGATION_KEY_F1) {
                        // A restart resets the USB host anyway, so there is nothing to shut down
                        // first. Waiting for the driver to unwind would only hang here as long as
                        // a device is still plugged in.
                        bsp_power_set_usb_host_boost_enabled(false);
                        bsp_device_restart_to_launcher();
                    }
                    if (event.args_navigation.key == BSP_INPUT_NAVIGATION_KEY_F2) {
                        bsp_display_set_backlight_brightness(0);
                        bsp_input_set_backlight_brightness(0);
                    }
                    if (event.args_navigation.key == BSP_INPUT_NAVIGATION_KEY_F3) {
                        bsp_display_set_backlight_brightness(100);
                        bsp_input_set_backlight_brightness(100);
                    }
                    if (event.args_navigation.key == BSP_INPUT_NAVIGATION_KEY_F4 && event.args_navigation.state) {
                        // The radio stays off until the Bluetooth page is first opened
                        showing_ble = !showing_ble;
                        if (showing_ble) {
                            ble_start();
                        }
                        refresh(true);
                    }
                    if (showing_ble && event.args_navigation.state) {
                        // The list as it was last drawn, so a key acts on what is on screen
                        int const row = picked_row();
                        if (event.args_navigation.key == BSP_INPUT_NAVIGATION_KEY_UP) {
                            pick_row(row - 1);
                            refresh(false);
                        } else if (event.args_navigation.key == BSP_INPUT_NAVIGATION_KEY_DOWN) {
                            pick_row(row + 1);
                            refresh(false);
                        } else if (event.args_navigation.key == BSP_INPUT_NAVIGATION_KEY_RETURN && row >= 0) {
                            ble_connect(&ble.devices[row]);
                            refresh(true);
                        } else if (event.args_navigation.key == BSP_INPUT_NAVIGATION_KEY_ESC) {
                            ble_cancel();
                        } else if (event.args_navigation.key == BSP_INPUT_NAVIGATION_KEY_F5) {
                            ble_forget();
                        }
                    }

                    snprintf(line, sizeof(line),
                             "%s %s  mods 0x%" PRIX32, key_name, event.args_navigation.state ? "pressed" : "released",
                             event.args_navigation.modifiers);
                    screen_set_event(SCREEN_EVENT_NAVIGATION, line);
                    break;
                }

                case INPUT_EVENT_TYPE_ACTION: {
                    ESP_LOGI(TAG, "Action event 0x%0" PRIX32 ": %s", (uint32_t)event.args_action.type,
                             event.args_action.state ? "yes" : "no");
                    snprintf(line, sizeof(line), "type 0x%" PRIX32 "  %s",
                             (uint32_t)event.args_action.type, event.args_action.state ? "yes" : "no");
                    screen_set_event(SCREEN_EVENT_ACTION, line);
                    break;
                }

                case INPUT_EVENT_TYPE_SCANCODE: {
                    ESP_LOGI(TAG, "Scancode event 0x%0" PRIX32, (uint32_t)event.args_scancode.scancode);
                    snprintf(line, sizeof(line), "0x%" PRIX32,
                             (uint32_t)event.args_scancode.scancode);
                    screen_set_event(SCREEN_EVENT_SCANCODE, line);
                    break;
                }

                default:
                    continue;
            }
        }

        // refresh works out what actually changed, so there is nothing to track here
        refresh(false);
    }
}
