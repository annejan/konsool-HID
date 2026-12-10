# esp_hid, patched

A copy of `components/esp_hid` from ESP-IDF v6.0.2 (7101770d). A component in the project's
`components/` takes the place of ESP-IDF's own. Only `src/nimble_hidh.c` is changed: search for
`konsool-HID`.

- `LOCK_OPS()` takes a recursive mutex. `esp_ble_hidh_dev_open()` holds it while it calls
  `read_char()`, `read_descr()` and `attach_report_listeners()`, which take it again. With
  ESP-IDF's plain mutex the open deadlocks on the first characteristic it reads, the device name.
  Seen on the badge with a Stadia pad.
- A disconnect while the open still runs wakes the open, which then fails. Without this the
  open waits for ever.
- The open drops a wake-up left over from an earlier link before it connects.

Drop this copy when ESP-IDF has these fixes.
- `read_device_services()`: the braces of the Device Information and HID service branches
  follow ESP-IDF 5.5.1 again. In 6.0.2 the `else` of the HID service closed the `if` of a
  readable Device Information characteristic, so the HID service was never read: an empty
  report map and no reports. `report` is cleared for every characteristic.
