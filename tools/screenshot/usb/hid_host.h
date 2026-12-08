// Just enough of the ESP-IDF USB HID host header for badge_hid_host.h to compile on a PC
#pragma once
typedef void* hid_host_device_handle_t;
typedef int   hid_host_driver_event_t;
typedef int   hid_host_interface_event_t;
typedef void* QueueHandle_t;  // from FreeRTOS, which the real header pulls in
