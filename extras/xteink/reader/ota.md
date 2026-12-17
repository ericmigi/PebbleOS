# X4 Pro developer firmware updates

This opt-in build supports updating **PebbleOS code only** over a private
CoreApp developer connection. It requires a 16 MiB X4 Pro already running
the Reader variant. Picco and standard builds still use USB. The phone's
**Update PebbleOS** button uses a different protocol and cannot install
these images. Keep a verified USB recovery path and backup.

## Update a provisioned reader

1. Build the X4 Pro Reader variant with `-DCONFIG_X4_READER_OTA=y`.
   Keep the exact first-install `pebbleos.bin` as a reference. Check that
   the new build uses the same system resource pack. The client checks the
   boot layout and the device compares the resource version before erasing.
2. Charge above 25%. Save open work. Keep the reader in PebbleOS with
   Bluetooth active. Enable CoreApp's developer connection on a trusted
   network and forward the phone's port 9000 to a local port. Install
   `websocket-client` in the host Python environment.
3. Set `SERIAL` to the 12-character reader serial, `PORT` to the forwarded
   port, `KEY` to the device's private provisioning key file, `BASE` to
   the first-install binary, and `IMAGE` to the new `pebbleos.bin`.

```sh
python tools/reader_ota.py --port "$PORT" --serial "$SERIAL" status
python tools/reader_ota.py --port "$PORT" --serial "$SERIAL" trial "$IMAGE" --base "$BASE" --key "$KEY"
```

The reader writes the inactive slot, verifies SHA-256 from flash and reboots
once. Allow a few minutes for transfer. A disconnect during upload leaves the
confirmed image intact. Check status after reconnecting before restarting an
interrupted transfer. A timed-out final acknowledgement can still mean the
trial started. Compare the running SHA-256 to the trial digest and check the
slot changed. The reader also shows the slot in **Settings → System → Information**. Reopen that screen to refresh the confirmation state.

```sh
python tools/reader_ota.py --port "$PORT" --serial "$SERIAL" status
```

Test the UI and Bluetooth connection. **Any reset before confirmation rolls
back**, including a restart to enter CrossPoint, deep sleep, or opening a USB
console that toggles reset. To keep the trial, use the exact file uploaded.

```sh
python tools/reader_ota.py --port "$PORT" --serial "$SERIAL" confirm "$IMAGE" --key "$KEY"
```

Disable the temporary developer connection and remove the forward. The next
update will reuse the older slot. Keep the key private. HMAC authenticates
the uploaded manifest and confirmation. This developer setup does not
provide hardware-backed secure boot or anti-rollback.

## First install over USB

Use a separate build directory. The standard X4 Pro release installer and
the X4 Pro and Picco esptool runners in this checkout reject a detected
Reader layout. Raw esptool commands and older tools can overwrite the
selector and leave stale slot records. Never write an OTA binary at
address zero. Identify the physical device by its USB serial, then read and
privately retain its entire flash. The preparation tool rejects a different
boot image, partition table, system resource pack, occupied scratch or
existing update records. Do not erase data to force the check to pass.

```sh
umask 077
esptool --chip esp32s3 --port "$USB" read-flash 0 0x1000000 before.bin
python tools/reader_ota_prepare.py before.bin "$BUILD" provision "$KEY"
esptool --chip esp32s3 --port "$USB" write-flash \
  0x10000 provision/selector.bin 0x20000 provision/slot-a.bin \
  0xfa5000 provision/record-a.bin 0xfa7000 "$KEY"
```

Verify the boot region against the backup after installation. The original
ROM image, IDF partition table and live NVS are below 0x10000. The fixed
PebbleOS selector occupies the next 64 KiB. Slot A starts at 0x20000.
Slot B maps scratch at 0x600000 followed by the unused end of the code
partition at 0x220000. Each slot holds 1,966,080 bytes. The two record
sectors start at 0xfa5000 and 0xfa6000. Neither the selector nor the
receiver installs new resources, changes CrossPoint, or moves the filesystem.
The one-shot trial request lives in RTC memory. The selector checks the
record CRC and image CRC before jumping to code. If both fail, recover by
USB using the saved device-specific files.
