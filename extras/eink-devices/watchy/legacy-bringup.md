# Original ESP32 Watchy bring-up

SQFMI published the [hardware design files](https://github.com/sqfmi/watchy-hardware),
[firmware library and examples](https://github.com/sqfmi/Watchy), and
[documentation sources](https://github.com/sqfmi/watchy-docs). The firmware
library's `src/config.h` records the GPIOs. Its RTC code probes the clock on the
I²C bus.

| Watchy revision | USB bridge | RTC | Up button | Battery ADC | Schematic |
| --- | --- | --- | --- | --- | --- |
| 1.0 | CP2104 | DS3231, 0x68 | GPIO32 | GPIO33 | [PDF](watchy-v1.0-schematic.pdf) |
| 1.5 | CP2104 | PCF8563, 0x51 | GPIO32 | GPIO35 | [PDF](watchy-v1.5-schematic.pdf) |
| 2.0 | CP2102 | PCF8563, 0x51 | GPIO35 | GPIO34 | [PDF](watchy-v2.0-schematic.pdf) |

All three use ESP32-PICO-D4 with 4 MiB of flash. Their 200 × 200 GDEH0154D67
panel uses the SSD1681 controller. Common signals are CS GPIO5, DC GPIO10,
reset GPIO9, BUSY GPIO19, select GPIO26, back GPIO25, down GPIO4, and vibration
GPIO13. SDA is GPIO21 and SCL is GPIO22. The USB bridge connects to UART0.

## Bench identification

The attached Watchy is revision 1.0. Its CP2104 bridge and ESP32-PICO-D4 were
confirmed over USB. A RAM-only I²C probe received an acknowledgement from
the DS3231 at 0x68. The probe released the bus and the watch was reset into
its existing firmware after the test.

## PebbleOS on revision 1.0

The `watchy_v1` target runs PebbleOS on the original ESP32 LX6. The
launcher, SSD1681 updates, DS3231 clock, flash writes and USB sideloading
were tested on a revision 1.0 watch. The system renders at 200 × 200. A
Flint watchface runs through Samsa at 144 × 168, centered in a white frame.
The watch has four active-high buttons with external pull-downs.

Revision 1.0 currently uses USB for sideloading. BLE, native LX6 apps,
battery sensing, the accelerometer and vibration still need support.
Watchy revisions 1.5 and 2.0 use a different RTC. The ESP32-S3
`watchy_v3` target has its own native SDK target and Bluetooth controller.

Espressif's ESP-IDF 5.4.2 NimBLE peripheral example advertised on the
revision 1.0 hardware and was detected by a separate BLE scanner. The
PebbleOS build still uses the simulated HCI transport. Its kernel RAM begins
at `0x3ffb0000`, which is also the start of the original ESP32 controller's
fixed exchange-memory region. A controller port must reserve that region
and the controller's other ROM data ranges before initializing the radio.
The [revision 1.0 mobile profile](watchy-v1-mobile-profile.json) imports
successfully and uses board marker `wtyv1` and Flint App Store builds.

Build with `-DCONFIG_ESP32_BT_RESERVE_MEMORY=y` to test the BLE-only
memory layout. It allocates display and runtime buffers to the unused
BR/EDR exchange memory and places several kernel stacks in the gap
between the controller's BSS and scratch ranges. It also drops the
NimBLE ISO buffers, which the original ESP32 controller does not use.

### Build and flash

Install the standard PebbleOS build dependencies and Espressif's
`xtensa-esp32-elf` toolchain. The unified `xtensa-esp-elf` distribution also
contains the classic ESP32 compiler. Put its `bin` directory on `PATH`.

```sh
pbl configure --board watchy_v1 -b build-watchy-v1
pbl build -b build-watchy-v1
```

Identify the serial port with `esptool --port "$PORT" flash-id`. The Watchy
v1.0 should report ESP32-PICO-D4 and 4 MiB. Back up all 4 MiB before installing
PebbleOS. Check that the read completed and save the hash alongside the
backup. Use 115200 baud on the CP2104 bridge.

```sh
esptool --chip esp32 --port "$PORT" --baud 115200 read-flash 0x0 0x400000 watchy-factory.bin
shasum -a 256 watchy-factory.bin
pbl run -b build-watchy-v1 --tty "$PORT" --resources
```

With PebbleOS running, install a PBW containing a Flint build over the
same USB cable. Open the face from **Watchfaces** on the watch.

```sh
python tools/install_eink_pbw.py --port "$PORT" --board watchy_v1 path/to/face.pbw
```

Keep the backup with that watch. To restore it, verify the saved hash and
write the full image back at offset zero.

```sh
esptool --chip esp32 --port "$PORT" --baud 115200 write-flash \
  --flash-mode keep --flash-size keep --flash-freq keep 0x0 watchy-factory.bin
```

### Clear a retained image

For a partial refresh, the driver programs the byte-aligned window of
changed pixels and re-seeds both controller RAM planes after BUSY clears.
It uses the panel maker's five-partial limit for menus and slow faces.
Fast watchface updates defer that count-based refresh until activity slows.
Switching between a watchface and the UI, changing at least a quarter of
the pixels, or updating after five minutes without a full refresh still
uses the full waveform. Stock Watchy normally updates its face once a minute.
See the [SQFMI display driver](https://github.com/sqfmi/Watchy/blob/master/src/Display.cpp)
and [Good Display's panel FAQ](https://www.good-display.com/faq/1/).

For visible ghosting, connect over USB and open the firmware console.

```sh
pbl console -b build-watchy-v1 --tty "$PORT"
```

At the `pebble>` prompt, run `display clear`. The panel cycles through a full
black frame and a full white frame. The next screen update redraws the UI.
Press a button to redraw if the current screen stays white.

