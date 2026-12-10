# Renders the badge's screen on a PC, into idle.png, gamepad.png, dualshock.png, mouse.png, devices.png and bluetooth.png
#
#     make -C tools/screenshot
#
# pax-gfx comes from managed_components, so build the app once first to have it fetched.

ROOT     = ../..
PAX      = $(ROOT)/managed_components/robotman2412__pax-gfx
HID_HOST = $(ROOT)/managed_components/badgeteam__hid-host
BLE_HID  = $(ROOT)/managed_components/badgeteam__ble-hid-host
BUILD    = build

CFLAGS = -Wall -Wextra -g -I. -I$(ROOT)/main -I$(ROOT)/test_native -I$(HID_HOST)/include -I$(BLE_HID)/include \
         -I$(PAX)/core/include -I$(PAX)/core/include/fonts -I$(BUILD)/pax/include

PNGS = idle.png gamepad.png dualshock.png mouse.png devices.png bluetooth.png

all: $(PNGS)

$(BUILD)/pax/libpax_gfx.a:
	cmake -S $(PAX) -B $(BUILD)/pax -DPAX_STATIC=ON -DCMAKE_BUILD_TYPE=Release > /dev/null
	cmake --build $(BUILD)/pax -j > /dev/null

$(BUILD)/screenshot: screenshot.c $(ROOT)/main/screen.c $(ROOT)/main/screen.h $(BUILD)/pax/libpax_gfx.a
	$(CC) $(CFLAGS) -o $@ screenshot.c $(ROOT)/main/screen.c $(BUILD)/pax/libpax_gfx.a -lm -lpthread

$(PNGS) &: $(BUILD)/screenshot
	cd $(BUILD) && ./screenshot > /dev/null
	for p in $(PNGS); do pnmtopng $(BUILD)/$${p%.png}.ppm > $$p; done

.PHONY: clean
clean:
	rm -rf $(BUILD) $(PNGS)
