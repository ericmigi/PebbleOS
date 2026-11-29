# T-Deck Pro display refresh experiments

This is a checkpoint for the experimental branch based on `eink-devices` at
`3a7cc8a0eb`. The target was 30 distinct visible game frames per second with
stable contrast and no obvious trails. The T-Deck Pro did not reach that
target. The highest sustained controller count on the InkBoy workload was
20.2 scans/s. A live rerun around 18–19 scans/s looked nearly stationary.
The stock waveform visibly updates the game at roughly 1–2 frames/s.

## Hardware identification

- The test unit was the USB-connected LilyGO T-Deck Pro with a 240 × 320
  monochrome panel. A half-duplex read on the shared SDA line returned
  `REV (0x70) = 00 09 FF FF` followed by the remaining LUT revision byte.
  The UC8253 specifies chip revision `0x09`.
- Three reads from `ROTP (0xA2)` returned identical 4,096-byte bank 0 dumps.
  The header starts `A5 A5 D7 00`. The SHA-256 is
  `c7c4b14f7e24393eef569f8ff71ce462c40e1ffe0969a9947811e9da58c5e491`.
- LilyGO documents the GDEQ031T10. Good Display's replacement GDEY031T10
  has the same resolution and UC8253, so the ribbon label is needed to
  confirm the exact glass part. The waveform under test came from this
  unit's controller.
- GxEPD2's forced temperature value `0x79` selects bank 0 TR7
  (offset `0x689`), the factory partial waveform. Its leading drive is
  20 internal frames followed by a 10-frame tail at the 50 Hz PLL setting.
  TR4 supplies the room-temperature VCOM trim used for comparison.

[UC8253 datasheet](https://github.com/Xinyuan-LilyGO/T-Deck-Pro/blob/HD-V1-250326/hardware/UC8253.pdf) ·
[LilyGO hardware revisions](https://github.com/Xinyuan-LilyGO/T-Deck-Pro#0%EF%B8%8F%E2%83%A3-version-) ·
[Good Display GDEQ031T10](https://www.good-display.com/product/959.html) ·
[GDEY031T10 replacement](https://www.good-display.com/product/426.html) ·
[GxEPD2 panel driver](https://github.com/ZinggJM/GxEPD2/blob/master/src/gdeq/GxEPD2_310_GDEQ031T10.cpp)

## What was tried

| Experiment | Controller result and camera observation |
| --- | --- |
| Stock waveform and first synthetic moving-box tests | The InkBoy core ran at about 59–60 game FPS with stock display updates around 1–2/s. An early shortened one-pulse moving-box run was about 15.5 scans/s. The best small synthetic test approached 27.5 scans/s, with weak contrast and poor visible motion. |
| InkBoy-style transition masks and per-pixel follow-up pulses | Tested neutral hold, separate black/white masks, one to three frames per activation, up to eight total pulses per changed pixel, and both polarities. Fast BUSY polling was moved to the high queue. At up to 18.5 scans/s on the actual game, the image stayed nearly stationary or faded. |
| Smaller transfers and kept-alive panel rails | Packed dirty rectangles, tested gate-window and whole-gate scans, increased SPI from 4 MHz to a configured ceiling of 5.8 MHz, and held analog power between fast scans. The UC8253 specifies a 170 ns minimum write period. The changed window still covered much of the game during scrolling. |
| Game scheduling and compositor changes | Added screen-fixed Bayer dithering via a table, absolute frame deadlines, bounded catch-up and separate game/FPS layers. The X4-style compositor coalescing trial starved background work and tripped the task watchdog on the T-Deck. That change was removed. |
| Factory TR7 replay and shortening | The 20+10 profile at 50 Hz gave about 1.5 scans/s with visible motion and trails. Shortened profiles at 140–200 Hz raised the controller count. A 180 Hz run reached **20.2 scans/s**, while faster drive settings often left the image almost static or pale. Tested black reinforcement, both plane orders, and a no-reset trim-retention trial. |
| Gate/source timing | Changed TCON from factory `0x22` to `0x11` and `0x00`. The 200 Hz setting then visibly affected the ink, but contrast faded. The 180 Hz, 2+1, shortened-gate test reached about 19.8 scans/s with trails. |
| VCOM and calibration patches | Tested trim codes 0, 7, 9, 10, 11, 13 and 15, with stationary dark patches for comparison. Intermediate settings still faded in the game region. Higher trim darkened the background. Two drive frames at trim 10 did not cure it. The tests did not establish a stable DC-balanced waveform. |
| Periodic full refresh | Cleaned every 5 or 40 partial scans. It cleared the trails and flashed the full screen, yielding 15 or 80 fast scans respectively during the 10-second trials, with cleanup interruptions. |
| FreeInk-style asymmetric doses | Kept the T-Deck voltages and varied the black and white drive lengths independently, with black reinforcement and a neutral tail. The best run was **19.4 scans/s**, with fading and trails. |
| FreeInk-inspired controller RAM reuse | Seeded both planes, alternated which plane was written, swapped transition LUTs and included the previous dirty rectangle. At matched 180 Hz settings, mean preparation fell from 11.5 to 10.4 ms, but throughput fell from 19.1 to 16.7 scans/s and the footage still faded. |
| FreeInk-inspired controller reinitialization | Powered off and software-reset between scans to test whether retained state caused trails. The runs achieved about 6.6–9.7 scans/s and still faded. FreeInk's Murphy driver uses a hardware reset on its own board. |
| Live demo | Repeated the fastest factory-derived setting in 10-second bursts. At roughly 18–19 scans/s the camera and viewer saw barely any motion. Stopped the loop and verified actual sprite and background movement on the stock waveform. |

The [trial log](trial-log.txt) preserves available console commands and timing
samples from the synthetic and actual game runs, including failed trials.
Camera comparisons captured on the physical unit:

- [Factory profile comparison](factory-profiles.mp4) shows unshortened TR7,
  shortened 180 Hz, and 200 Hz with the shorter gate/source timing, left to right.
- [FreeInk-inspired transfer comparison](freeink-transfer.mp4) shows the
  matched two-plane run on the left and the one-plane run on the right.

The HUD's **Game FPS** is emulator throughput. **Draw FPS** counts PebbleOS
app drawing callbacks. `uc8253 stat` counts scans completed according to
BUSY. None of these alone measures distinct optical frames. The footage is
30 FPS camera capture. For runs with `fast_span_ms`, calculate sustained
controller scans/s as `1000 * (fast - 1) / fast_span_ms`. Divide the timing
totals by `fast - 1` for corresponding mean preparation and BUSY time.
Periodic cleanup pauses count against overall throughput.

## Reproduce the test

Set up the [PebbleOS toolchain](../../getting_started/index.md) for ESP32-S3 and use the normal
`pbl` firmware workflow. Fetch the public InkBoy repository and the specific
Game Boy fixture dependency:

```sh
git clone https://github.com/kuslota/InkBoy.git /tmp/tdeck-inkboy
git -C /tmp/tdeck-inkboy checkout fb52785d62cf552ff3d146415606f03908ba1bf4
git -C /tmp/tdeck-inkboy submodule update --init --depth 1 components/esp32-gameboy

pbl configure --board t_deck_pro -b build-tdeck-inkboy \
  -DCONFIG_DEMO_APP_INKBOY=y \
  -DINKBOY_GAMEBOY_DIR=/tmp/tdeck-inkboy/components/esp32-gameboy
pbl build -b build-tdeck-inkboy
```

The pinned Game Boy core is `ce29b56548e75b0dc9b996515ef75ada198ce617`.
The demo embeds its small test fixture at build time. The firmware branch
does not vendor the reference repositories.

Use `pbl lab --json` or USB enumeration to identify the T-Deck Pro port,
then flash and attach the console. Set `TDECK_PORT` to that port.

```sh
pbl run -b build-tdeck-inkboy --tty "$TDECK_PORT" --resources
pbl console -b build-tdeck-inkboy --tty "$TDECK_PORT"
```

Example console commands:

```text
app launch -252
uc8253 clean 0
uc8253 vcom 0
uc8253 factory 180 1 1 1 1
uc8253 stat
uc8253 freeink 180 2 1 1 0 0 0
uc8253 freeink 180 2 1 1 0 0 1
```

The custom modes are 10-second experiments. Wait for the stock clean and
ordinary redraws before starting another run. The factory arguments are
PLL Hz, drive frame count, tail frame count, black reinforcement, gate-window
scan, optional plane reversal and optional TCON index (0–2). The FreeInk
arguments are PLL Hz, white drive frames, black drive frames, tail frames,
TCON index, optional reversal, optional one-plane reuse and optional reset
between scans. Alternatively, use `uc8253 fast` for the original pulse-budget
experiment. Use `uc8253 otp` with the app idle to dump bytes 0–255, then
`uc8253 otp OFFSET` in 256-byte increments through 3840. OTP readback is
read-only.

[InkBoy display design](https://github.com/kuslota/InkBoy/blob/fb52785d62cf552ff3d146415606f03908ba1bf4/docs/how-it-works.md) ·
[InkBoy video](https://youtu.be/XiZmM6hwwAU?t=419) ·
[FreeInk UC8253 drivers](https://github.com/Free-Ink/freeink-sdk/tree/57cd928e7e2e59c109b4389d708e24633be8c7e5/libs/display/FreeInkDisplay/src/driver)

## Open for a future pass

- Confirm the ribbon part number and record panel temperature during tests.
- Measure black-to-white, white-to-black and unchanged pixels independently
  with a known optical target and a light sensor or a faster camera.
  The existing overhead camera captures up to 30 FPS.
- Calibrate pulse duration and hold balance before combining the waveform
  with aggressive scheduling. Check recovery after many cycles.
- Measure BUSY, SPI and compositor cadence separately. Benchmark DMA and a
  latest-frame handoff without reintroducing the observed workqueue starvation.
- A working 30 FPS mode, long-duration quality, and the panel's actual
  upper limit all remain open.
