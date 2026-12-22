# CrossPoint on PebbleOS

The `reader` board variant adds CrossPoint to Apps on X4 Pro and BOOX Picco.
Open a book through Browse Files or Library. Back from the reader returns to
CrossPoint Home. Back at Home or the PebbleOS row returns to Apps. Reader tries
the previously open book on the next launch. Sleeping while reading returns
to the same book and position on wake. If the book is missing, Reader opens Home.

## Runtime

PebbleOS and CrossPoint take turns owning the chip. A software reset hands off
the display, card and input controllers. PebbleOS tasks, alarms, notifications
and Bluetooth stop during reading. The normal PebbleOS startup restores the
Bluetooth preference. Wi-Fi startup fails closed in Reader and BLE page turning
is disabled. USB Drive remains available on hardware. Eject the drive before
leaving that screen.

The ROM loads a single image containing the Pebble trampoline and the IDF
second stage. A one-shot request in RTC slow memory at 0x50001ff0 selects IDF.
The trampoline consumes the request before transfer. CrossPoint sets it again
before sleep and after a rejected short wake press. Ordinary resets start
PebbleOS. CrossPoint uses its own SdFat and native board profile, including the
original filename hashes, timestamps, fonts, caches and /.crosspoint files.
The original settings and cache migrations run when it opens an existing card.
Use a copy of the card when testing a different firmware revision.

PebbleOS exposes FAT and exFAT through /sdcard. Its FatFs backend mounts on
first access, serializes callers and releases the host after the final close.
It never formats a card. Close files before swapping cards. PBL_FS_O_REPLACE
is unsupported. Native position APIs reject offsets above INT32_MAX. Reader
uses its original 64-bit file APIs. The emulators use a host directory and
have different hash and timestamp implementations from the ESP32. Never use
a physical library directly as emulator storage.

## Build

Use the normal PebbleOS development environment with the ESP32-S3 toolchain,
Python 3.12, CMake, Ninja, PlatformIO and SDL2 for native testing. Keep
crosspoint-reader beside the PebbleOS checkout with its freeink-sdk submodule
initialized, or pass --source. The build exports pinned commits, applies
offline.patch outside the checkouts and builds both devices. Build directories
are disposable. Do not edit the exported sources.

```sh
python extras/xteink/reader/build.py /tmp/reader-hw
python extras/xteink/reader/build.py /tmp/reader-sim --sim
mkdir -p /tmp/reader-sd
export CROSSPOINT_SIM_SD=/tmp/reader-sd
export PBL_CROSSPOINT=/tmp/reader-sim/crosspoint/.pio/build/simulator_x4_pro/program
/tmp/reader-sim/native_xteinkx4pro/pebbleos -f /tmp/reader.flash
```

The native PebbleOS launcher spawns the simulator and returns when it exits.
Set PBL_CROSSPOINT to the simulator_picco executable to use the Picco profile.

For the 540 × 960 LilyGO build, use `--sim --t5` in a separate output directory.
See the [T5 paired emulator instructions](../../../boards/lilygo_t5_s3_pro/README.md#crosspoint).
For a stock reference use the same pinned CrossPoint and simulator with only
the GfxRenderer displayWindow compatibility hunk applied. The regression test
uses a temporary directory, runs stock and both port profiles, checks the
PebbleOS launcher and the home screen Read shortcut, and compares warm page
screenshots and saved progress.

```sh
curl -fL https://www.gutenberg.org/cache/epub/120/pg120.epub -o /tmp/treasure.epub
python extras/xteink/reader/smoke.py /tmp/reader-sim /path/to/stock/program /tmp/treasure.epub
```

## Flash layout

For an X4 Pro with the optional [developer OTA build](ota.md), use its
separate install and update procedure. The addresses and commands below
apply to standard Reader builds.

Only use this layout on a verified 16 MiB PebbleOS X4 Pro or Picco. It replaces
the bootloader and partition table. A vendor Picco has a different recovery
layout. The standard flash runner refuses devices with a `safeboot` recovery
partition or a PebbleOS `crosspoint` partition. Direct esptool commands
bypass this check. Never use the stock CrossPoint uploader, or mix reader and normal
PebbleOS images.

| Offset | Contents |
| --- | --- |
| 0 | Combined boot image |
| 0x8000 | IDF partition table |
| 0x9000 | Reader NVS |
| 0x10000 | PebbleOS Reset_Handler |
| 0x300000 | System resources |
| 0x780000 | CrossPoint factory app, 5 MiB |
| 0xc80000 | PebbleOS PFS, 3 MiB |

Before first installation, **back up the entire 16 MiB flash** and keep the
backup private. Reader takes 5 MiB from the original 8 MiB PFS. Run migrate.py
on the pre-Reader PebbleOS backup to validate and repack live page chains.
Stop if validation fails. Keep the device in download mode between backup
and migration to avoid changes to files. The initial write uses the matching
board directory's pebbleos.bin at 0, system_resources.pbpack at 0x300000,
crosspoint.bin at 0x780000 and the migrated PFS at 0xc80000. Retain the flash
mode, size and frequency. Verify all four hashes. Never repeat the migration
during an update. Restoring the full backup reverts all internal file changes
since the backup.

For updates after migration, preserve Reader NVS by splitting pebbleos.bin
around 0x9000..0xffff. Use the matching board directory and a verified port.

```sh
dd if=pebbleos.bin of=boot.bin bs=4096 count=9
dd if=pebbleos.bin of=code.bin bs=65536 skip=1
esptool --chip esp32s3 --port "$PORT" write-flash \
  --flash-mode keep --flash-size keep --flash-freq keep \
  0 boot.bin 0x10000 code.bin 0x300000 system_resources.pbpack 0x780000 crosspoint.bin
```

CrossPoint and FreeInk keep their upstream notices. Before redistribution
consult the exported LICENSE and licenses/README.md, including the wolfSSL
and font terms. Build artifacts and books are excluded from this repository.
