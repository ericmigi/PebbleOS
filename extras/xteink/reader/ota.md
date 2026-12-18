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

Keep the phone nearby. Starting two minutes after boot, an unconfirmed trial
checks for a phone system session every 30 seconds. Three consecutive misses
trigger a normal reset to the previous confirmed image. A connection never
confirms an image automatically. This check requires the trial firmware to
reach service startup. Older builds without power-latch retention need USB
power for the reboot into their first update.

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

## Battery sampling during BLE trials

On X4 Pro developer OTA builds with battery logging, pass the previous
CSV data row to request up to 16 recent samples in one reply.

```sh
python tools/battery_ble.py --port "$PORT" --serial "$SERIAL" \
  --after "$(tail -1 previous.csv)" > next.csv
```

Keep the overlap row when checking continuity. Merge overlapping samples
before estimating drain. A missing overlap, a new boot, a clock reversal
or an unsupported command on older OTA builds triggers a full bank read.
Omit `--after` for the initial download or a reader without OTA support.

For X4 Pro light-sleep builds, add `--diagnostics sleep.jsonl` to each
poll. The developer session returns cumulative counters without requesting
a faster BLE interval. An older OTA image reports `unsupported`.

Compare adjacent samples within the same boot using the change in
`sleep_ms` divided by the change in `uptime_ms`. Compare uptime with
`host_utc` to detect resets. The raw ESP32-S3 reset cause is in
`reset_cause`. The BLE connection interval uses 1.25 ms units. Latency
counts connection events the peripheral may skip.

A supervision timeout (reason 8) after sleeping starts a 30-second pause.
Repeated losses during recovery double the pause up to 120 seconds.
The next five minutes cap each sleep window at 50 ms. A late radio wake
or a stalled timer disables sleep until reboot. Check `late`, `stalled`,
`retries`, `wait_ms`, `cautious`, and `ready` to distinguish those cases.
USB power, the first minute of boot, a lit frontlight and fast BLE mode
also prevent light sleep.
