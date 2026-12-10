# Tanmatsu HID Host Example

This project demonstrates a USB HID host implementation for the Tanmatsu platform.  
It can detect and handle the following USB HID device types:

- 🖱️ Mouse
- ⌨️ Keyboard
- 🎮 Game Controller

The screen draws what the device reports. A strip along the top says what is plugged in, with the
manufacturer, the product name and the vendor and product ID. Below it a gamepad is drawn as a
gamepad - d-pad, face buttons, shoulders, triggers that fill, and two sticks whose knobs stand
where the sticks do - and a mouse as a mouse, with its buttons, its wheel and where it has walked
to. Beside them is the last event of each kind the BSP delivers, so you can see what a device does
and does not report.

The gamepad panel also lists the numbers the pad gives its own buttons, which is how to work out
what an unfamiliar one calls them.

The same events go to the serial monitor. Note that the console goes quiet once the app switches
the USB port to host mode.

## Features

- Detects device connection and disconnection events
- Parses HID report descriptors to determine device capabilities
- Supports real-time input reporting (e.g. mouse movement, button presses)
- Designed to support hot-plugging

## How it works

Reading the USB HID report descriptor is done by
[badgeteam/hid-host](https://components.espressif.com/components/badgeteam/hid-host), which works out where
the axes, the hat switch and the buttons sit in a report and knows the quirks of pads that need a
nudge before they say anything. What is left in this project is `main/badge_hid_drivers.c`, which
turns that into the named buttons and byte sized axes the rest of the firmware navigates by.

## Bluetooth

The Tanmatsu's ESP32-P4 has no radio. The ESP32-C6 next to it runs the Bluetooth LE controller,
and the P4 talks to that controller over the ESP-Hosted SDIO link. NimBLE runs on the P4 as the
host. All of this is in a component of its own,
[badgeteam/esp32-component-ble-hid-host](https://github.com/badgeteam/esp32-component-ble-hid-host),
so other apps can use Bluetooth pads too. Pairings are shared: a pad paired here also connects
to every other app that uses the component. The C6 supports only Bluetooth LE, so pads that need Bluetooth Classic (DualShock 4,
DualSense, Switch Pro) cannot connect.

Press F4 to open the Bluetooth page. Up and down select a device, Enter connects to it, and Esc
gives up or hangs up. F5 forgets every pairing.

After the first connect, the app starts Bluetooth by itself at every start, and it connects to a
paired device as soon as it hears it: wake the pad and it comes back. After Esc it waits for the
next connect by hand. After F5, Bluetooth stays off until F4 again. The app pairs, reads the HID report map and sends each report to the same
parser as a USB device. Bonds stay in NVS. Tested with a Stadia pad in Bluetooth mode: all buttons
and both sticks work.

Limits:

- Only gamepads. A Bluetooth keyboard or mouse goes to the gamepad parser.
- Pairing uses LE Secure Connections, with NimBLE's crypto on mbedTLS. With the default,
  TinyCrypt, the Stadia refused the pairing (DHKey Check Failed).
- ESP-IDF 6.0.2's `esp_hid` cannot connect a BLE device over NimBLE. The component below has a
  fixed copy.

### What Bluetooth costs

The radio stays off until the Bluetooth page is first opened, or, once a device was connected,
until the app starts. While it is off, Bluetooth costs only flash and static RAM. Compared with `main` before Bluetooth (05bec01):

| | Without Bluetooth | With Bluetooth | Difference |
|---|---|---|---|
| `application.bin` | 571K, 9 AppFS pages | 1213K, 19 AppFS pages | +642K, more than twice the size |
| Code in flash (`.text`) | 357K | 792K | +435K |
| Constant data in flash (`.rodata`) | 118K | 321K | +203K |
| Static internal RAM (`.bss`, `.data`, IRAM code) | 104K | 124K | +21K |

Measured with `idf.py size` on the two builds. The Bluetooth build also contains:

- the ESP-Hosted Wi-Fi API, which `tanmatsu-wifi` brings in and this app does not use;
- mbedTLS for the pairing crypto, about 89K of it;
- the debug log lines of `esp_hid`;
- the log on the SD card.

At run time, Bluetooth takes internal RAM from the heap, and no PSRAM. Free internal heap, from
the app's log on the badge:

| | Free internal heap | Taken |
|---|---|---|
| Before Bluetooth | 432K | |
| Radio, ESP-Hosted and NimBLE up, scanning | 389K to 390K | 42K to 43K |
| A Stadia pad connected | 384K to 387K | 3K to 6K more |

So Bluetooth takes about 21K of static RAM and about 48K of heap, all internal RAM. Not measured
yet: the CPU time of its tasks, and the battery drain of the powered C6.

## Requirements

- ESP-IDF v6.0.2, which `make prepare` fetches into the project directory
- A Tanmatsu-compatible board with USB host support

## Tests

The mapping layer is plain C, so it builds and runs on a host against report descriptors captured
from real hardware. The hid-host component is fetched on the first run:

```
make -C test_native && test_native/test
```

Point it at a checkout of your own to test against unreleased component changes:

```
make -C test_native HID_HOST=/path/to/esp32-component-hid-host
```

## Screenshots without a badge

`main/screen.c` draws the screen into a pax buffer and does not touch the badge. You can render it
on a PC for a few example states, to look at a change before you flash it:

```
make -C tools/screenshot
```

This writes `idle.png`, `gamepad.png`, `dualshock.png`, `mouse.png` and `bluetooth.png` in
`tools/screenshot`. The tool uses pax-gfx from `managed_components`, so build the app once first.

## License

This project is based on the Tanmatsu PAX template and is released under the [MIT License](https://opensource.org/license/mit).  
You are free to use, modify, and distribute it — with proper attribution.
