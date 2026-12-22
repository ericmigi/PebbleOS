# PebbleOS for e-ink devices

[Install on Xteink](#xteink-x4-and-x4-pro) · [Install on T-Deck Pro](#lilygo-t-deck-pro) · [Install on Watchy](#sqfmi-watchy-v10) · [Build for BOOX Picco](#boox-picco) · [Set up the Pebble mobile app](#pebble-mobileapp-and-json-device-profiles) · [Build and test](#build-firmware-from-source)

| Device | Firmware board | App target |
| --- | --- | --- |
| Xteink X4 | `xteink_x4` | `xteinkx4` native RISC-V |
| Xteink X4 Pro | `xteink_x4_pro` | `xteinkx4pro` native Xtensa and compatible Flint, Diorite or Aplite ARM apps through Samsa |
| LilyGO T-Deck Pro | `t_deck_pro` | `tdeckpro` native Xtensa and compatible Flint, Diorite or Aplite ARM apps through Samsa |
| SQFMI Watchy v1.0 | `watchy_v1` | Compatible Flint, Diorite or Aplite ARM apps through Samsa |
| SQFMI Watchy v3 | `watchy_v3` | `watchy` native Xtensa and compatible Flint, Diorite or Aplite ARM apps through Samsa. Experimental build target. |
| BOOX Picco | `boox_picco` | `xteinkx4pro` native Xtensa. Experimental build target. |
| [LilyGO T5 ePaper S3 Pro](../../boards/lilygo_t5_s3_pro/README.md) | `lilygo_t5_s3_pro`, `native_lilygo_t5_s3_pro` | Experimental ESP32-S3 target and SDL reader with the ED047TC1 pulse model. |

[Firmware prereleases and downloads](https://github.com/ericmigi/PebbleOS/releases)

On e-ink builds, pressing **Up** once on the watchface opens Notifications by
default. Change it under **Settings → Quick Launch → Tap Up**. Saved shortcuts
stay in place. A disabled shortcut stays disabled. If Up was assigned to
Health, it opens Notifications while
Health is unavailable. On X4 Pro and Picco, choose **Actions → Toggle Frontlight**
to use a shortcut for the light.

Health, Workout and the Health settings screen are opt-in. Add
`-DCONFIG_APPS_HEALTH=y` when configuring the firmware to include them.
Default builds omit the tracking algorithms, workout service and Health
database. Existing data stays on flash. The SDK reports Health as unavailable.
The Sports companion can still display metrics sent by a phone.

## Xteink X4 and X4 Pro

Both readers have a 480 × 800 physical panel. The original X4 uses a 240 × 400 app canvas. Normal X4 Pro and BOOX Picco builds draw the system UI at 480 × 800. A legacy 144 × 168 framebuffer appears at 3× scale, centered on white. A 240 × 400 framebuffer fills the panel at 2× scale. The release includes a collection of 34 X4 Pro watchfaces.

### Reader controls

On X4 Pro and Picco, classic 144 × 168 watchapps keep their original layout.
Tap the arrow next to the app name for Back. The three buttons below the
app are Up, Select and Down. Hold a button for apps that use long presses
or auto-repeat, such as Timer. Slide off the button to stop repeating.
The controls stay hidden on watchfaces and when touch navigation is off.

- On the TicToc home screen, tap **Apps**, **Inbox**, or **Read**. Builds without CrossPoint show **Settings** in place of **Read**.
- Tap the sun on TicToc or the Apps screen to switch the frontlight on or off. Choose a level under **Settings → Display → Brightness**. Choosing a level turns the light on. The reader remembers the switch and brightness separately.
- On X4 Pro and Picco, open **Settings → Display → Warmth** to mix the cool and warm LEDs. Picking a tone switches the light on at the saved brightness. If the phone has enabled a day/night schedule, **Night warmth** edits the night setting during night hours. The other setting stays unchanged.
- Press Up on the watchface to open Notifications. Under **Settings → Quick Launch**, choose separate shortcuts for tapping and holding each rocker button. X4 Pro also supports **Hold Home** and **Hold Back**.
- On X4 Pro and Picco, open **Settings → Display → Text Size** to preview Standard, Large and Extra Large. Under **Settings → Notifications → Text Size**, choose a separate size or **Same as System**.
- Press Down on the watchface to open Timeline by default. When events span two dates, the divider shows the second date. Tap either visible event. Drag to read its details, or use Up and Down to page. Tap the three dots for event actions when available.
- On X4 Pro and Picco, Timeline and Notifications can read up to 2,048 bytes of body text per item. A phone app may send less. The reader adds an ellipsis when it truncates a longer body.
- On X4 Pro and Picco, tap the magnifying glass in **Chat** to search through the connected phone. The keyboard keeps names as typed. Tap **Search** to submit or **Back** to cancel.
- Tap the keyboard icon in a conversation to write or resume a draft. The readers have no microphone.
- To answer a notification that supports text replies, choose **Reply → Type Reply**. The field expands to show the full reply while the keys stay in place. Type up to 160 characters and tap **Send**. **Back** or **Cancel** discards the unsent reply. A draft already open in Chat stays separate. Canned messages and emoji remain available when supported.
- Tap **Read** while writing a reply to page through the original message. Tap **Reply** or press Back to return to the same draft. If delivery fails, choose **Edit reply**. If delivery is unknown, check your phone before sending again.
- In **Reminder**, type up to 64 characters, tap **Next**, pick a delay and tap **Set**. Back from the delay picker returns to your draft. The reader can alert you without a phone. Offline, use **Completed** to keep a record in Timeline, **Postpone** to change the alert time, or **Remove** to delete a reminder created on this reader.
- Tap the upper-left chevron to go back from a menu. Physical buttons still work.
- For an incoming call, tap the checkmark to answer or the X to decline. During an active call, tap the X to hang up when available. The back arrow hides the call screen. Swiping up or down cannot answer or decline.
- Choose **Settings → Display → Refresh Screen** to clear a lingering image with the panel's full waveform.
- In development builds, the top-right number shows delivered frames per second. It returns to zero at rest. On a connected computer, compare two `epdfast` readings after the display has settled. A static screen should show no new scans, differential refreshes or cleans.

X4 Pro and Picco keep the frontlight under manual control. Notifications and Quiet Time leave it unchanged. Neither reader has a vibration motor, so Settings omits vibration patterns and timing.

X4 Pro has no accelerometer. It skips motion-based standby so a missing sensor cannot disconnect Bluetooth. Picco supports **Settings → System → Stand-By Mode**. A touch that can navigate the UI wakes it from standby even when it lies flat.

Both readers enable Bluetooth modem sleep between radio events. An unpaired
reader advertises rapidly for 30 seconds, then about once per second. Open
**Settings → Bluetooth** to restart rapid discovery while pairing.

TicToc shows the latest battery percentage on the next clock tick. In Apps,
the Settings row updates on the next menu redraw. Ordinary percentage changes
leave the idle panel asleep. Plugging in, unplugging and low battery warnings
still trigger an immediate update.

To check idle behavior over USB, compare two sets of readings at least 15 seconds apart.

- `bt advertising` shows whether the firmware requested discovery or reconnection, the interval in milliseconds, or `off` while connected.
- `btc status` shows controller activity and modem sleep entries. If the link is unstable, rebuild with `-DCONFIG_ESP32S3_BT_MODEM_SLEEP=n` to test with modem sleep disabled.
- `sys irqstats` lists interrupt counts since boot. Match the numbers to `soc/espressif/esp32s3/soc_irqs.h`. Reading the console itself generates USB interrupts.
- `sys cpustats` shows CPU running and idle time since the last analytics collection. Subtract successive running times and divide by elapsed time. Discard intervals that cross a collection reset.

These counters help identify activity. Measuring battery current requires a power meter.

### Check unplugged battery drain

Normal X4 Pro and Picco builds enable `CONFIG_SERVICE_BATTERY_LOG=y`.
PebbleOS saves voltage, battery percentage,
USB status and a boot flag about once a minute. Note the firmware version,
Bluetooth state and frontlight level before each trial. Unplug the reader for
at least 30 minutes, preferably several hours. Reconnect and run `battery log`
in the USB console. Save the CSV from `utc,mv,percent,usb,boot` through the last
sample as `battery.csv`, then run `python tools/battery_drain.py battery.csv`
from the repository root. Add `--json` for machine-readable results.

For a development build, you can also collect a snapshot without reconnecting
USB. Install `websocket-client`, pair the reader with CoreApp, enable its
developer connection and forward the phone's port 9000 to a local port.
Use the serial from `version` to check the active reader before download.

```sh
python tools/battery_ble.py --port "$LOCAL_PORT" --serial "$READER_SERIAL" > battery.csv
python tools/battery_drain.py battery.csv
```

Disable the developer connection and remove the forward after collection.
Use occasional snapshots since the transfer itself wakes the radio.
Release builds omit file access over Bluetooth.

The report uses the change in indicated charge divided by elapsed hours.
It skips rates for runs under 30 minutes or drops under two percentage points.
A USB sample, boot, clock rollback or gap over 150 seconds starts a new run.
Dates come from the reader's clock, which can reset. Deep sleep leaves a gap
in the log. Use an external meter to measure sleep current.

### Check deep sleep and wake

On X4 Pro and Picco, run `sys sleep_test 60` in the PebbleOS USB console for a
one-minute sleep trial. Save open work first. This shuts down the system and
boots it again. The power key can wake it early. The optional duration is
1–86,400 seconds and defaults to five seconds. The internal RTC timer is approximate.

Wait for USB to disappear and return before reopening the console. Run
`sys wake` to see the reset and RTC wake causes. Connecting a terminal can
trigger a USB reset. In that case the latched RTC cause describes an earlier
wake. Check the elapsed disconnect time too. Ordinary shutdown keeps the
timer disabled.

### Flash a release over USB

Standard builds install firmware over USB. A provisioned X4 Pro with CrossPoint
can also [trial and confirm developer firmware over Bluetooth](../xteink/reader/ota.md).
For an X4 Pro or Picco running PebbleOS with CrossPoint, follow the
[Reader update instructions](../xteink/reader/README.md#flash-layout).
Standard firmware writes at address zero and can replace the Reader boot image.
Both readers support installing PBW apps over Bluetooth. Neither accepts
CoreApp PBZ firmware updates.

1. Download your board’s `*-pebbleos.bin`, `*-system_resources.pbpack` and `SHA256SUMS` from the **same release** into a directory such as `downloads`. Get this guide and its scripts from the matching source tag.
2. Connect the reader using a USB data cable. Close any console or other process holding that port. Run the following in the repository root and set `PORT` to the actual reader from the port listing. On Linux the device commonly appears as `/dev/ttyACM0`.

   ```sh
   python3 -m venv .venv
   . .venv/bin/activate
   python -m pip install 'esptool>=5,<6'
   python -m serial.tools.list_ports -v
   PORT=/dev/cu.usbmodemEXAMPLE
   BOARD=xteink_x4_pro                  # original X4: xteink_x4
   ```

3. Before replacing the reader’s factory firmware, save its full 16 MiB flash to a new file and keep it for recovery. `read-flash` enters the ROM download mode and reads the existing contents.

   ```sh
   python -m esptool --port "$PORT" read-flash 0 0x1000000 factory-backup.bin
   wc -c factory-backup.bin             # 16777216
   ```

4. Run the installer from the matching source checkout. The preview checks files and checksums offline. The second command checks the installed partition table on X4 Pro before writing. This check can reset the reader. It stops if it detects the CrossPoint layout. Running the printed esptool command directly bypasses this check.

   ```sh
   python extras/xteink/flash.py "$BOARD" --port "$PORT" --assets downloads --dry-run
   python extras/xteink/flash.py "$BOARD" --port "$PORT" --assets downloads
   ```

   The ROM boots `pebbleos.bin` at `0x0`. System resources start at `0x300000`. This works on the first install and updates an existing PebbleOS reader without erasing its filesystem. The first PebbleOS boot initializes that filesystem and can take several minutes. To restore the factory image, use the full backup belonging to this same reader. Restoring it replaces every flash partition, including saved applications and pairing data.

   ```sh
   python -m esptool --port "$PORT" write-flash 0x0 factory-backup.bin
   ```

### Install watchfaces with a paired phone

Use this route for faces with weather, configuration, or other PebbleKit JS. CoreApp installs the native binary and resources on the watch and runs the bundled JavaScript on Android. Each face can request its own network, location or other permissions. Open its settings in CoreApp to configure services and keys it needs.

1. Install the [e-ink companion build](#build-the-android-companion) and pair the reader in **Devices**. On the Pro, the connected device identifies itself as **Xteink X4 Pro**.
2. For one face, open its `.pbw` on Android with CoreApp and select the connected reader. For the collection, extract the PBWs on the computer and enable **Devices → your reader → More options → Dev Connection**. Select the correct reader if several are paired.
3. With Node.js 22.4 or newer on the computer, send the files to the phone’s developer WebSocket. Use the phone’s LAN IP on the same trusted network, or forward phone TCP port 9000 to a local port on your computer. The examples use the latter endpoint.

   ```sh
   unzip downloads/watchfaces.zip -d pro-watchfaces
   node extras/xteink/install-phone.mjs ws://127.0.0.1:9000/ pro-watchfaces/*.pbw
   ```

   For a USB-connected Android phone, create the forward before running the installer with `adb -s PHONE_SERIAL forward tcp:9000 tcp:9000` and remove it afterward with `adb -s PHONE_SERIAL forward --remove tcp:9000`. On the project’s shared lab phones use `simlock adb` through the device lease in place of `adb`. With no forwarding, substitute `ws://PHONE_LAN_IP:9000/`. The installer waits for the phone’s success status for each PBW and stops at the first failure. Rerun the remaining files after resolving it. The last successfully launched face is visible on the watch. Turn off Dev Connection and remove the forwarding rule when done.

**Original X4 with a phone.** This CoreApp revision recognizes the Pro’s native target. For an original X4 that CoreApp identifies as Flint, build an original-X4 RISC-V face, then make a reader-specific phone copy. This keeps its phone-side JavaScript in the bundle. The released Pro collection requires Pro hardware.

```sh
python3 tools/pbw_as_platform.py face.pbw face-original-x4-phone.pbw
node extras/xteink/install-phone.mjs ws://127.0.0.1:9000/ face-original-x4-phone.pbw
```

### Install over the reader’s USB console

Activate the repository’s Python environment and install its dependencies as below. Use the reader’s USB port, with the firmware running normally. The installer selects the board’s native code first and installs the matching resources and worker. The Pro also accepts compatible legacy ARM variants. Rerunning the command with the same app UUID updates its installed copy.

```sh
python tools/install_eink_pbw.py --board xteink_x4_pro --port "$PORT" pro-watchfaces/*.pbw
python tools/install_eink_pbw.py --board xteink_x4 --port "$PORT" original-x4-faces/*.pbw
```

USB installation handles the watch portion only. A face can draw on the reader with its companion features unavailable until its complete PBW is installed in CoreApp. For a new native original-X4 build, use its unmodified PBW with the USB installer.

### Help improve the e-paper display

We’d love help making scrolling, animation and small text look better on both readers. Our target is **20 visible updates per second with a clear image**. So far the result depends on what moves and how much of the panel changes. These are hardware measurements from driver development.

| Reader | What we tried | What reached the panel |
| --- | --- | --- |
| X4 · SSD1677 | Short differential waveforms for small changes, with a longer refresh for large or static changes | A 48 × 48 patch reached 20.0 updates/s over 64 frames. Native TetrisTime reached 13.7 updates/s with the default two-frame waveform and 16.5 with a lighter waveform. |
| X4 Pro · UC8279 | Fast monochrome updates during motion, followed by a local repair of the tiles that changed. Menu highlights get a fast preview before the grayscale text pass. | In a tuned four-second TetrisTime benchmark, native code averaged 14 updates/s and peaked at 20 for one second. The comparable ARM build averaged 10.25. A separate test with the face’s own timer recorded 27 panel drives in four seconds. |

**Ghosting is still visible during motion.** On the Pro, falling blocks left bright tracks on black. After local repair, the share of one measured digit column more than 15 luma levels brighter than nearby black fell from 54% to 0%. In Settings, the camera saw all five highlights in each trial at 2, 4 and 6 presses/s from a settled screen. Start pressing during the roughly 850 ms grayscale pass and intermediate highlights can still disappear.

Can you keep those highlights visible during grayscale, shorten the time until text settles, or sustain 20 updates/s with a real watchface? Try a change on either reader and share the board, workload, panel timing and a short before/after video. The emulator is useful for checking what the OS drew. A camera shows what the ink actually did. [X4 driver](../../drivers/display/ssd1677.c) · [Pro driver](../../drivers/display/uc8279_x4.c) · [Run the emulator](#run-the-xteink-emulators)

### High-FPS e-paper engine (`epd_fast`)

**Experimental.** Watchy v1/v3 (SSD1681), Xteink X4 Pro (UC8279/UC8179/SSD1677), BOOX Picco (SSD1677 fallback), and T-Deck Pro (UC8253) share a unified per-pixel optical drive planner (`drivers/display/epd_fast_plan.c` and `drivers/display/epd_fast.c`, selected via `CONFIG_DISPLAY_EPD_FAST`). On UC8279 X4 Pro readers, scrolling uses a single symmetric four-frame pulse for each changed pixel. A stock differential refresh restores contrast when motion stops. Grayscale edges follow on a separate short pass. The controller writes the same span of the panel that the differential waveform scans. The fast path powers down the analog supply after 450 ms of inactivity on grayscale readers. On hardware, a cumulative budget of 240 custom scans on the UC8279 reader requests a full clean when motion stops or the display stays idle. An uninterrupted animation triggers a clean after 480 custom scans. The no-PSRAM Xteink X4 (`xteink_x4`) keeps its 480 × 800 text path and uses the high-frequency `0x88` differential waveform (`~50 ms`) in `ssd1677.c`.

The short waveform is not one the panel maker characterised: it may cause image retention or wear the panel, and long-term life has not been validated. `epdfast off` returns to stock/full refreshes until the next boot.

Pick **Motion** in Settings → Watchfaces for a face made to judge it: an analog clock with a sweeping second hand, a moon and its satellite circling the dial, and a bar the minute fills.

For a full-screen test on X4 Pro, open **Waterfall** and let two cascades finish. Run `epdfast reset` and sample `epdfast` during the next few cycles. The falling digits pause briefly at the end of each cycle. **Drifting Digits** exercises smaller moving regions. Return to a static face and check `epd stat` for panel power off after settling.

The UC8279 uses different pulse lengths for scrolling and animation. During animation, the planner counts down each pixel over several scans. The controller applies one short pulse per scan at the default strength. Applying the grouped scrolling waveform to each of those scans would multiply the intended drive time. Keep pulse selection and plane encoding together in [uc8279_fast_drive.h](../../drivers/display/uc8279_fast_drive.h).

Tune and measure from the USB console:

| Command | What it does |
| --- | --- |
| `epdfast` | Live delivered FPS, peak FPS, frame/scan/pair/clean/error counts, average upload and BUSY timing, and pool/history stats |
| `epdfast fps on\|off` | Toggle the top-right on-screen FPS meter (enabled in development builds) |
| `epdfast fr CODE` | Override controller frame-rate selector (e.g. `2` or `7` on SSD1681, `0x88` on SSD1677, `0x0f` on UC8279) |
| `epdfast period MS` | Minimum period between scan-pair starts in ms (default `30` ms = 33.3 FPS safety ceiling) |
| `epdfast hold 0\|1` | Enable or disable PAIR HOLD follow-up scans |
| `epdfast clean` | Trigger an immediate full clean clearing refresh |
| `epdfast clean_scans N` | Set the idle clean threshold to `N` scans. Zero disables that timer. |
| `epdfast clean_s SECONDS` | Optional periodic full clean interval while continuously animating (`0` = off) |
| `epdfast on`, `off`, `reset` | Enable, disable, or reset counters |

On PSRAM-equipped ESP32-S3 boards using the fast planner (X4 Pro and Picco with SSD1677), `ssd1677_fast` allocates full 4-shade per-pixel optical state in PSRAM (`epdfast` reports `gray-full`). On Watchy v1/v3 (`ssd1681`), `CONFIG_DISPLAY_SSD1681_MONO_TILED` defaults on (`mono-tiled`): exact per-pixel active masks with static 4×4 Bayer dithering and packed 4-bit 8×4 tile timers fit in 10.6 KiB with zero tile spills (`CONFIG_DISPLAY_SSD1681_MONO_TILED=n` selects 4-shade `gray-pool` / `gray-full`). On T-Deck Pro (`uc8253`), bit-sliced 4-bit monochrome counters run in 38 KiB of SRAM (`mono-full`).

**PSRAM.** `CONFIG_SOC_ESP32S3_PSRAM` (on for the X4 Pro) finds the 8 MiB octal PSRAM at boot, runs it at 40 MHz, maps it at `0x3d000000` and tests it; `pbl_psram_alloc()` hands it out, and nothing is given back. It is not part of the kernel or app heaps. The board boots without the memory when the chip does not answer or fails the test, and the `psram` shell command reports the state and the chip's mode registers. `-DCONFIG_SOC_ESP32S3_PSRAM=n` leaves the memory bus as the ROM set it.

### Check picker controls

Use a disposable native emulator image for clock and schedule changes.

- In **Settings > Date & Time**, switch the time source to Manual. Open Set
  Time, tap the plus above minutes and the minus below hours, then tap the
  checkmark. Verify both fields changed. Change a day in Set Date and use
  Back to check that the original date remains.
- In **Settings > Quiet Time > Schedule**, add an Every Day schedule. Edit
  Start, tap the arrow, edit End and tap the checkmark. Verify the saved
  range, including AM and PM in 12-hour mode.
- In **Alarms**, create a visual alarm. Adjust the minutes, pick a repeat
  schedule and verify the saved time. On X4 Pro and Picco, tap the upper
  button to snooze or the lower button to dismiss. An unattended alert
  closes after ten minutes. With Health disabled, existing Smart Alarms
  fire at their scheduled time.

### Check X4 Pro motion and idle behavior

On the Apps screen, use the USB shell to run an alternating swipe test.
Start the camera first so the recording includes the initial, moving and
settled frames.

```text
epdfast reset
touch swipe 240 670 190 450 8
epdfast
```

Read `epdfast` again after the panel settles and once more ten seconds later.
The FPS display should return to zero and the scan, DU and clean counters
should stay unchanged on a static screen. The FPS display counts delivered
frames. The controller may use several scans to drive one image. Preparation
can overlap the previous scan, so adding upload time to BUSY double-counts
part of that interval.

On X4 Pro, compare the BUSY_N edge and timed check counters in `epd stat`
before and after the swipe test. Expect interrupts during motion. Long
refreshes can require timed checks. The scroll buckets group completed scans
by the number of panel gates driven. They accumulate since boot and include
the time until the driver collects completion, which may overlap preparation
of the next frame.

From the top of Settings, repeat with
`touch swipe 240 195 675 500 1`. The list should stay put without a bounce.
Compare `touch swipe 180 277 285 155` with `touch tap 180 277 155`, returning
to Settings before each. Both should open Quiet Time and use the same
refresh path. An eight-pixel drift falls within the tap recognizer's limit.

On UC8279, menu motion uses four frames of drive per changed pixel. Text
widens by one pixel during motion. The final redraw uses the original glyphs.
On release, the driver tracks which pixels received a motion pulse, including
those that changed back during the swipe. The contrast pass forces transitions
only there and where the target changed. In `epd stat`, compare `Last forced DU`
with the 384,000 pixels in a full frame. This counts transitions. The panel
can still scan unchanged pixels, so the count alone cannot predict power use.

An isolated watchface update after at least 650 ms uses the stock differential
waveform. That keeps a ticking seconds hand from starting a video pulse train.
For an animation, check for trails both during motion and after it stops.

### Help improve fonts

The X4 Pro and Picco use Ubuntu for the native UI. The renderer preserves edge coverage in PSRAM and combines it with the monochrome framebuffer for a four-level target. The original X4 retains its separate high-resolution text path.

Font and graphics contributors are welcome. Small labels, thin strokes and white text on a dark selection are good places to start. Try different hinting, weights or coverage-to-tone mappings, and share close-ups of the same Settings screen alongside the resource-size and refresh-time changes. [Font generator](../../tools/font/fontgen.py) · [Text renderer](../../pebble/applib/graphics/text_grey.c) · [Pro grayscale driver](../../drivers/display/uc8279_x4_grey.c)

### PebbleOS on the X4 Pro

Settings, Display and Backlight, photographed on the physical Pro:

<p>
  <img src="../xteink/images/pro-settings.png" width="200" alt="PebbleOS Settings with Display selected">
  <img src="../xteink/images/pro-display.png" width="200" alt="Display menu showing backlight, touch, text size and language">
  <img src="../xteink/images/pro-backlight.png" width="200" alt="Backlight menu with the Advanced preset selected">
</p>

[![34 watchfaces photographed on the X4 Pro, including Arcminute, Big Shadow and TimeStyle](../xteink/images/pro-watchfaces.png)](../xteink/images/pro-watchfaces.png)

## LilyGO T-Deck Pro

Use the `t_deck_pro` firmware board and `tdeckpro` native Xtensa app target. The 240 × 320 GDEQ031T10 panel uses the UC8253 controller. The driver uses the software reset, factory waveform and differential partial-update sequence validated by Newton-re. The Cyberdeck TCA8418 driver scans the 35-key T-Deck matrix. The right-side rocker has two contacts. The upper BOOT contact is GPIO0 and acts as Back in PebbleOS. The lower contact drives the ESP32-S3 reset/enable line and resets the chip when pressed. It has no GPIO input for a PebbleOS action. Press **Enter** or tap the selected menu item for Select. Outside the editor, **U**, **D**, and **Backspace** also provide navigation. [LilyGO’s hardware reference](https://github.com/Xinyuan-LilyGO/T-Deck-Pro/tree/master/hardware)

The CST328 touchscreen supports PebbleOS touch navigation. To go back, start a rightward swipe within the leftmost 20 pixels. An interior swipe remains available to app gesture handlers. Charger telemetry, GPS, LoRa, cellular and microSD need additional integration. The display sequence is for the original T-Deck Pro with the GDEQ031T10 panel.

### Build, back up and flash over USB

Set up the [PebbleOS tools and Espressif Xtensa compiler](#build-firmware-from-source), then build:

```sh
pbl configure --board t_deck_pro -b build-t-deck
pbl build -b build-t-deck
```

Set `PORT` to the T-Deck Pro’s USB-Serial/JTAG device. Before replacing its existing firmware, make a full flash backup and verify it is 16,777,216 bytes. If the old firmware occupies the PebbleOS filesystem region, erase that region once after making the backup. This clears the device’s existing data in that range.

```sh
esptool --chip esp32s3 --port "$PORT" read-flash 0 0x1000000 t-deck-pro-backup.bin
wc -c t-deck-pro-backup.bin
esptool --chip esp32s3 --port "$PORT" erase-region 0x780000 0x800000
pbl run -b build-t-deck --tty "$PORT" --resources
```

For subsequent PebbleOS updates, run only the last command. To return to the previous firmware and its data, use the complete backup from the same device with `esptool --chip esp32s3 --port "$PORT" write-flash 0 t-deck-pro-backup.bin`.

### Notes and the OS text editor

Open **Notes** from the Launcher. It has six local notes of up to 1,023 characters each. Open one with Enter and type on the keyboard. Changes are saved with **Shift+Enter**. Back leaves the editor without saving. Clearing the note and saving makes its slot empty.

- **Space** corrects an unrecognized lowercase word when one likely spelling is sufficiently ahead of the other candidates. Common contractions gain their apostrophe, for example `hows` becomes `how's`. **Backspace** immediately after a correction restores what you typed. Press **Space** again to keep that spelling. Ambiguous pairs such as `its` and `it's` stay as entered.
- **Alt+Space** cycles the suggestions at the bottom of the editor. **Alt+Enter** inserts the highlighted suggestion. **Enter** starts a new line, **Sym+J/L** moves the caret, and **Alt** or **Sym** selects the printed number and punctuation layer.
- **Sym+0** starts dictation through the paired Pebble app. A microphone icon and **Recording** appear in the keyboard row. Press **Sym+0** again to send the recording or **Backspace** to cancel. PebbleOS inserts the result at the caret in sentence case. On Android, enable a speech recognizer in **Settings → Phone → Speech Recognition**. **Offline Speech Recognition → Local Only** uses a model downloaded to the phone.

The en-US prototype stores 24,576 frequency-ranked words and a prefix index in roughly 205 KiB of read-only flash. It checks the full list for intact words and uses the 1,024 most frequent words for one-edit spelling correction. It uses a frequency gap to avoid ambiguous substitutions. A single word list fits the device’s memory budget and runs locally. Context-sensitive prediction, a personal dictionary and other languages are future work. The dictionary data is derived from [SymSpell’s MIT-licensed frequency list](https://github.com/wolfgarbe/SymSpell/blob/91fe939e9c1259813ee817e95239629c5badf8ec/SymSpell/frequency_dictionary_en_82_765.txt). [AOSP LatinIME suggestion ranking](https://android.googlesource.com/platform/packages/inputmethods/LatinIME/)

To rebuild the dictionary from the linked frequency list, run `python tools/make_text_entry_lexicon.py frequency_dictionary_en_82_765.txt pebble/applib/ui/text_entry/lexicon_en_us.inc`.

### Audio

The onboard PDM microphone captures mono audio at 16 kHz. Run `audio rec mic 1000` in the USB console to check the sample count, levels and overruns.

Open **Voice Recorder** from the Launcher to test both paths without a phone. Select **Record**, speak, then select **Stop** or let the recorder stop at the displayed limit. It records up to four seconds, depending on available memory. Select **Play** to hear the clip. The modem starts when the app opens and receives the clip as soon as recording stops. You can select **Play** while it is preparing. Replays use the cached clip while the modem is awake. The modem powers down after 20 idle seconds or when you close the app.

On the cellular hardware variant, the A7682E modem drives the speaker. Run `audio speaker_test` to queue a short WAV and `audio speaker_status` to see the result. Playback takes a few seconds to start while the modem boots. Firmware can queue a complete PCM WAV with `pbl_audio_a7682e_play_wav()`. A driver thread uploads the clip and can replay it while the modem stays awake. PebbleOS's live PCM app speaker API needs a streaming backend. The separate PCM5102A daughterboard shares several of the modem pins and uses a different audio path. [LilyGO hardware reference](https://github.com/Xinyuan-LilyGO/T-Deck-Pro)

### Native and legacy apps

Use `tdeckpro` to build an app for the full 240 × 320 display. Existing compatible Pebble Time 2 (Emery), Flint, Diorite and Aplite PBWs run through Samsa in a centered viewport with a white frame. Time 2 builds retain their 200 × 228 layout. Flint builds retain their 144 × 168 layout. Touch coordinates are relative to the app viewport. The phone prefers a native T-Deck Pro build when the bundle offers one, then the Time 2 build, followed by Flint, Diorite and Aplite. Install the current firmware and [import or re-import the T-Deck Pro profile](#import-a-device-profile) in MobileApp. Reinstall any apps for which you want MobileApp to select a different build.

### My Simple Analog watchface

The T-Deck Pro port of My Simple Analog scales and centers the dial, hands and date together on the 240 × 320 display. The moving second hand can leave a faint trail during partial e-ink refreshes. [Download the native PBW](../t-deck-pro/watchfaces/simple-analog/tdeck-analog.pbw) or [view the MIT-licensed source](../t-deck-pro/watchfaces/simple-analog/).

To install it, open the PBW on the phone with the paired companion app, or install it from the repository root over USB. If the paired phone supplies an older copy of the face during USB installation, briefly disconnect Bluetooth and reconnect it after the install.

```sh
python tools/install_eink_pbw.py --board t_deck_pro --port "$PORT" \
  extras/t-deck-pro/watchfaces/simple-analog/tdeck-analog.pbw
```

To rebuild from the repository root, activate the Python environment from the PebbleOS setup above, set `PEBBLE_SDK` to the exported SDK’s `sdk-core/pebble` directory, and run:

```sh
cmake -S extras/t-deck-pro/watchfaces/simple-analog -B build-tdeck-analog -G Ninja \
  -DPEBBLE_PLATFORMS=tdeckpro
cmake --build build-tdeck-analog
```

The rebuilt PBW is at `build-tdeck-analog/simple-analog.pbw`.

[Manufacturer pinout and schematics](https://wiki.lilygo.cc/products/t-deck-series/t-deck-pro/) · [Manufacturer reference repository and datasheets](https://github.com/Xinyuan-LilyGO/T-Deck-Pro) · [Newton-re hardware notes](https://github.com/dparnell/newton-re/blob/0e2fc147/docs/host-tdeck-pro.md)

## BOOX Picco

The experimental `boox_picco` board uses the ESP32-S3 and a 480 × 800 panel. It probes for an SSD2677 and falls back to the SSD1677 driver. It shares the X4 Pro app target. Build the firmware with the [host and toolchain setup below](#build-firmware-from-source).

```sh
pbl configure --board boox_picco -b build-picco
pbl build -b build-picco
```

### Picco controls

Use the rocker for Up and Down. Tap an item to select it. A short press of
Power opens Apps from the watchface and goes back elsewhere.

If **Touch** or **Touch Navigation** is off, hold Power for one second and
release to select the highlighted item. To restore touch after a restart,
open Apps, use the rocker to highlight **Settings**, then select **Display**
and the disabled switch. A two-second hold still powers off the reader.

To test the three-button layout in the native reader emulator, configure
`native_xteinkx4pro` with `-DCONFIG_READER_THREE_BUTTON=y` and
`-DCONFIG_INPUT_SHELL=y`. Run `system/test_picco_buttons.py` with the
integration harness. The emulator still models the X4 Pro display.

### Check the Picco display

On the SSD2677, use `epd stat` for refresh timings and BUSY interrupts.
This panel uses the SE0400 factory tables from FreeInk. The `epdfast`
tuning commands apply only to the SSD1677 fallback. The SSD2677 worker
keeps two 144,000-byte frames in PSRAM. Each stores the binary image
and separate light and dark grey masks.

1. Open Settings, move the selection several rows and let it rest. The
   black base should appear first. After 650 ms of idle time, text edges
   should lighten in a single pass. Check that the overlay count increases.
2. Move the selection back. Look for grey specks where the old text was
   and check that unchanged text stays at the same contrast.
3. Compare two `epd stat` readings on a static screen. Completed updates
   and grey overlays should stay constant. During navigation, BUSY edges
   should increase without missed releases. If interrupts are unavailable,
   the driver polls the pin instead.
4. Repeat after rotating the display. Verify text edges line up at all
   four corners.

### Install Reader and pair with CoreApp

For the dual-runtime build, follow the [Reader instructions](../xteink/reader/README.md).
Samsa allocates its working buffers in PSRAM on first use. Picco builds that
previously reserved SRAM2 for Samsa use a different boot stub. Update the stub
and firmware together when switching between those builds.

Import the [BOOX Picco profile](boox_picco/mobile-profile.json) in CoreApp,
then select Add Watch while PebbleOS is running. The BLE advertisement uses
board marker `picco` and protocol 15. CoreApp reserves `xteinkx4pro` for its
built-in X4 Pro profile, so Picco uses a distinct phone-side `boox_picco` target.
For existing PBWs, include a Flint, Diorite or Aplite variant for Samsa.
CrossPoint stops Bluetooth until you return to PebbleOS.

Run `imu accel read` for a single QMI8658 sample in milli-g, in sensor
coordinates. The normal firmware also supports `accel_service_peek()`.
Each read enables only the accelerometer, waits for fresh data and powers down
the sensor. There is no streaming, gesture detection or gyroscope sampling.
The mounting orientation still needs hardware verification.

Run `sgm41562` in the Picco shell to check external power and charge phase.
The driver reads the SGM41562 at 0x03 or checks the AW32001 chip ID at
0x49 before reading its status. It leaves charger settings untouched.

Run `picco_mv` for three GPIO1 ADC samples and their median calibrated
voltage. The battery service estimates percentage using the Picco charging
and discharge curves from FreeInk. Check `battery status` for the current
estimate. Voltage accuracy across a full discharge still needs validation
against a meter. Battery current and temperature are unavailable.

## SQFMI Watchy v1.0

The original ESP32-PICO-D4 Watchy uses the `watchy_v1` target. It runs PebbleOS
at 200 × 200 on the SSD1681 display (with Deep Sleep Mode 1 between refreshes),
four active-high buttons, DS3231 RTC, GPIO vibration motor, eFuse-calibrated
ESP32 SAR ADC1 battery sensing, Bosch BMA423 accelerometer (FIFO watermark on
INT1), and Bluetooth LE with modem sleep (160 MHz active, 2 MHz XTAL idle). Import the
[Watchy v1.0 MobileApp profile](watchy/watchy-v1-mobile-profile.json) (`wtyv1`)
in CoreApp to pair over BLE, sync time, receive notifications, take BLE
screenshots, and install Flint watchfaces directly from the Pebble App Store
(running through Samsa at 144 × 168 centered in a white frame; apps up to ~21 KB
binary size fit the ESP32 app segment). USB sideloading also works. Native LX6
apps still need support; Watchy v1.0 does not wire TP4054 charge status to the
ESP32. See the
[v1.0 schematic and build, backup, flashing and sideloading instructions](watchy/legacy-bringup.md).

## SQFMI Watchy v3

The `watchy_v3` board targets the ESP32-S3FN8 with 8 MiB of flash and the
200 × 200 GDEY0154D67 panel. See the [Watchy v3 schematic](watchy/watchy-v3-schematic.pdf)
and [SQFMI's hardware documentation](https://watchy.sqfmi.com/docs/hardware/).
The v3 board uses USB Serial/JTAG. Check that `esptool --port "$PORT" flash-id`
reports ESP32-S3 and 8 MB before flashing. The earlier ESP32-PICO-D4 Watchy
needs the [original ESP32 port](watchy/legacy-bringup.md).

The firmware is experimental pending a hardware boot test. It includes the
four buttons, e-paper output, GPIO vibration motor, the ESP32-S3 retained clock,
and BLE. Accelerometer and battery sensing still use simulated drivers.

```sh
pbl configure --board watchy_v3 -b build-watchy
pbl build -b build-watchy
pbl run -b build-watchy --tty "$PORT" --resources
python tools/install_eink_pbw.py --port "$PORT" --board watchy_v3 path/to/face.pbw
```

The [Watchy MobileApp profile](watchy/mobile-profile.json) picks Flint from the
App Store. Flint faces run in Samsa at 144 × 168 centered on the panel.
A PBW with a native `watchy` variant uses the full 200 × 200 display and runs
as Xtensa code. The graphics API accepts ARGB2222 and the driver maps its
luminance to grayscale with ordered dithering on the monochrome panel.

## Pebble MobileApp and JSON device profiles

Install a build from the [MobileApp `eink-devices` branch](https://github.com/ericmigi/mobileapp/tree/eink-devices) to use the profile importer. The companion connects over Bluetooth LE.

### Import a device profile

1. Save the device's `.json` profile to Files or Downloads on your phone. For
   the LilyGO T-Deck Pro, download
   [mobile-profile.json](https://raw.githubusercontent.com/ericmigi/PebbleOS/eink-devices/extras/t-deck-pro/mobile-profile.json).
   For the SQFMI Watchy v1.0, download
   [watchy-v1-mobile-profile.json](https://raw.githubusercontent.com/ericmigi/PebbleOS/eink-devices/extras/eink-devices/watchy/watchy-v1-mobile-profile.json).
2. In the Pebble app, open **Devices** and tap **Import profile** in the top
   bar. Choose the JSON file. The app confirms the import with the device name
   and keeps the profile on that phone.
3. In **Devices**, choose **Add Watch** and pair the device running PebbleOS.
   To install an app or watchface, open a compatible `.pbw` on the phone or send
   it through Developer Connection. The T-Deck Pro profile tries
   `tdeckpro`, then Flint, Diorite and Aplite, in that order. The Xteink X4 Pro
   uses its built-in profile.

If the device does not appear, confirm Bluetooth is on and check that the
profile's board marker and protocol number match the firmware. If the app
rejects a PBW as incompatible, check that the bundle includes the board's native
target or a compatible variant declared by the profile.

### Define a profile for another device

Start from the T-Deck Pro JSON and set these fields to match the firmware and
SDK:

| Field | Meaning |
| --- | --- |
| `schemaVersion` | Set to `1`. |
| `displayName` | Device name shown in the companion app. |
| `board` | Firmware board marker used in BLE discovery and version data. Use up to eight lowercase letters, digits or underscores, starting with a letter or digit. |
| `protocolNumber` | Hardware protocol number in the firmware, from 1 to 255. Discovery matches this number together with the board marker. |
| `nativePlatform` | SDK target and PBW variant directory. Use up to 32 lowercase letters, digits or underscores, starting with a letter. |
| `compatiblePlatforms` | Optional ordered list of stock Pebble targets whose apps the firmware can run. The app tries the native variant first. |
| `storePlatform` | Optional App Store target for catalog requests. When set, it must appear in `compatiblePlatforms`. |

Use a board marker and native platform unique to the device. Re-importing a
profile with the same board marker, protocol number and native platform
updates its settings. Share the JSON alongside the firmware so others can
import it without rebuilding the companion app.

### Build the Android companion

The app offers Flint store downloads on the X4 Pro. Install a JDK and Android SDK Platform 37. The Android build derives its version from a numeric Git tag, so use a full clone with tags. For local development the public repository supplies a sample Firebase configuration.

```sh
git clone --branch eink-devices https://github.com/ericmigi/mobileapp.git
cd mobileapp
export ANDROID_HOME="$HOME/Library/Android/sdk"   # Linux default: $HOME/Android/Sdk
cp androidApp/src/google-services-dummy.json androidApp/src/google-services.json
./gradlew :androidApp:assembleDebug
```

Install `androidApp/build/outputs/apk/debug/androidApp-debug.apk` on Android and pair the reader in **Devices**. An in-place upgrade requires the same signing key as the installed app. The sample configuration covers local builds; the [upstream README](https://github.com/coredevices/mobileapp#mobile-app) lists services that need developer credentials.

### Add a compatible firmware board

Enable `CONFIG_SAMSA` in the board’s normal firmware to run ARM PBWs. On ESP32-S3 boards that use the 32 KiB data-cache layout, `CONFIG_ESP32S3_SAMSA_SRAM2` places Samsa’s app arena and scratch space in SRAM2. On rectangular boards, `CONFIG_WATCHFACE_BEZEL` gives legacy faces a centered viewport, and `CONFIG_APP_BEZEL_WHITE` selects a white frame. List only the Pebble targets your firmware can run in the JSON profile.

## Build firmware from source

Use a full-history checkout so the firmware version and frozen SDK headers can be derived from Git history. To reproduce a release, check out its tag before initializing the pinned submodules. The branch below tracks ongoing development.

```sh
git clone --branch eink-devices https://github.com/ericmigi/PebbleOS.git
cd PebbleOS
git submodule update --init --recursive
python3 -m venv .venv
. .venv/bin/activate
python -m pip install -r requirements.txt 'esptool>=5,<6'
```

Install the host packages and the ARM PebbleOS SDK described in the [getting-started guide](../../docs/getting_started/index.md). On macOS the host packages are also listed in `requirements-brew.txt`. Install Espressif’s RISC-V and Xtensa GCC cross-toolchains. ESP-IDF’s installer can provision both. The firmware uses these compilers directly.

```sh
git clone --branch v5.5.5 --depth 1 https://github.com/espressif/esp-idf.git ../esp-idf
../esp-idf/install.sh esp32,esp32c3,esp32s3
. ../esp-idf/export.sh
. .venv/bin/activate
riscv32-esp-elf-gcc --version
xtensa-esp32s3-elf-gcc --version

pbl configure --board xteink_x4 -b build-x4
pbl build -b build-x4
pbl configure --board xteink_x4_pro -b build-pro
pbl build -b build-pro
```

Each build directory contains `pebbleos.bin` and `system_resources.pbpack`. To flash your local build, run **one** matching command with the reader’s port. The runner reads the resource partition address from the built board description.

```sh
pbl run -b build-x4 --tty "$PORT" --resources
pbl run -b build-pro --tty "$PORT" --resources
```

## Build the SDK and a watchface

With the firmware environment active, export the X4, X4 Pro, T-Deck Pro, Watchy and Flint app targets from the same checkout.

```sh
pbl sdk 4.47-eink-devices --board xteink_x4 --board xteink_x4_pro --board t_deck_pro --board watchy_v3 --board qemu_flint --tarball -b build-eink-sdk
export PEBBLE_SDK="$PWD/build-eink-sdk/sdk-core/pebble"
```

Alternatively, extract the prebuilt SDK with `tar xzf downloads/eink-devices-sdk-core.tar.gz` and set `PEBBLE_SDK="$PWD/sdk-core/pebble"`. Install the SDK’s JavaScript bundler dependencies for multi-file PKJS projects. From an app project with a `CMakeLists.txt`, install its own npm packages for code, Clay or other dependencies, then build. Select the platforms declared under `pebble.targetPlatforms` in its `package.json`.

```sh
npm install --prefix "$PEBBLE_SDK/.." --ignore-scripts
cd /path/to/watchface
npm install
cmake -S . -B build -G Ninja \
  '-DPEBBLE_PLATFORMS=xteinkx4;xteinkx4pro;flint' \
  -DPEBBLE_NODE_MODULES="$PEBBLE_SDK/../node_modules"
cmake --build build
ls build/*.pbw
```

For Pro-only source select `-DPEBBLE_PLATFORMS=xteinkx4pro`. The release’s `watchface-sources.zip` contains the individual Pro projects and their build script. See [app projects](../../docs/sdk/app_build.md) and [SDK packaging](../../docs/sdk/building.md) for the platform layout, compiler selection and 144 × 168 compatibility mode.

## Run the Xteink emulators

The `qemu_esp32c3` board runs the original X4’s RISC-V apps. The `qemu_esp32s3` board runs the Pro’s Xtensa apps. Both boot PebbleOS with a virtual framebuffer. Use the physical reader to evaluate e-paper refresh, ghosting, power consumption and touch.

From the repository root, complete the firmware build prerequisites above. Install Espressif’s two QEMU binaries using ESP-IDF’s tools installer. Install the system libraries listed in [Espressif’s QEMU guide](https://docs.espressif.com/projects/esp-idf/en/stable/esp32s3/api-guides/tools/qemu.html) and make sure your Python installation includes Tk for the desktop viewer.

```sh
python "$IDF_PATH/tools/idf_tools.py" install qemu-riscv32 qemu-xtensa
. "$IDF_PATH/export.sh"
. .venv/bin/activate
qemu-system-riscv32 -machine help | grep esp32c3
qemu-system-xtensa -machine help | grep esp32s3
python -c 'import tkinter'

pbl configure --board qemu_esp32c3 -b build-emu-x4
pbl build -b build-emu-x4
pbl configure --board qemu_esp32s3 -b build-emu-pro
pbl build -b build-emu-pro
```

Start either emulator, or run both commands in separate terminals. The viewer opens upright. Use Up and Down to navigate, Right or Return for Select, and Left or Escape for Back. Each build directory retains its own emulated flash between launches.

```sh
pbl run -b build-emu-x4 --console-port 5721
pbl run -b build-emu-pro --console-port 5722
```

In a second terminal with the same environment, install a native PBW through the loopback console. This example extracts Arcminute from the bundled Pro collection. For the original X4, supply a PBW built with the `xteinkx4` target from the SDK instructions above.

```sh
unzip -p extras/xteink/watchfaces.zip arcminute-xteinkx4pro.pbw > build-emu-pro/arcminute.pbw
python tools/install_eink_pbw.py --board xteink_x4_pro \
  --port socket://127.0.0.1:5722 build-emu-pro/arcminute.pbw
python tools/install_eink_pbw.py --board xteink_x4 \
  --port socket://127.0.0.1:5721 /path/to/native-x4-face.pbw
```

The face opens in the viewer after installation. Once the desired frame is visible, press Ctrl-C in that emulator’s terminal. Its last framebuffer capture is saved as `qemu-view.ppm`. To save an upright 480 × 800 PNG, run the following for the desired build directory.

```sh
python - build-emu-pro <<'PY'
from pathlib import Path
import sys
from PIL import Image

build = Path(sys.argv[1])
with Image.open(build / "qemu-view.ppm") as frame:
    frame.transpose(Image.Transpose.ROTATE_90).save(build / "watchface.png")
PY
```

### See the Pro's panel refresh

The emulators above show what the OS drew. The `native_xteinkx4pro` board shows what the panel would: it runs the Pro's display driver on your computer against a model of the UC8279 and of its ink, so a refresh takes as long as its waveform and a pixel that was driven halfway is grey. It needs a host C compiler and SDL2, no cross-compiler, and runs ARM watchfaces through Samsa.

```sh
pbl configure --board native_xteinkx4pro -b build-sim-pro
pbl build -b build-sim-pro
pbl run -b build-sim-pro
```

In its console, `app launch -103` starts the Motion face, `epdfast` reports delivered FPS, scans, upload/busy timing, and error counts, and `epdsim` what the model saw: refreshes by kind, pixels still on their way, and what a real controller would not forgive, such as bytes sent while BUSY. `epdsim shot FILE.bmp` saves the ink as it stands. The model's timings and its ink are plausible, not measured: contrast, ghosting and the real frame rate need the reader.

Run the firmware version integration test on each emulator. The test harness starts its own instance and checks the running firmware through its console.

```sh
pbl -b build-emu-x4 itest system/test_boot.py::test_version -q
pbl -b build-emu-pro itest system/test_boot.py::test_version -q
```
