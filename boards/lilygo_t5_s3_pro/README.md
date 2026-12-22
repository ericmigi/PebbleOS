# LilyGO T5 ePaper S3 Pro

Experimental PebbleOS reader target for the 540 × 960 ED047TC1 and GT911.
The native board runs the PebbleOS launcher, compositor and shell. The same
pulse scheduler runs on both boards. SDL estimates luminance from the simulated drive
history and measured T5 reference levels. This does not predict optical ghosting, panel safety,
touch sensitivity or ESP32-S3 throughput.

## Native reader

From the configured PebbleOS development environment at the repo root:

```sh
pbl configure --board native_lilygo_t5_s3_pro -b build-t5sim
pbl build -b build-t5sim
build-t5sim/pebbleos -f /tmp/lilygo-t5-native.bin
```

Use a separate native flash image for this board. The native target boots
with a fresh image. The console can also launch Motion, Vortex, Waterfall
and Drifting Digits with `app launch -103` through `app launch -106`.

Open **Apps > Ink Demo** for Type, Read, Draw, Move, Drive and Play. Use
the back arrow or tap the selected tab to leave. Tap anywhere to stop Play.
The demo keyboard sends only to local chat. The 480 × 800 OS surface fills
540 × 960, with the inverse transform for touch. The T5 keyboard calibration
also applies to PebbleOS chat and typed replies. Calibrate uses 24 targets
and keeps the result until reboot. The default is the measured four-zone
profile.

### CrossPoint

For the paired macOS emulator, use the [reader build prerequisites](../../extras/xteink/reader/README.md)
and an isolated build directory. The build exports pinned reader and simulator
sources and applies T5-specific patches there. Place EPUBs under the output
directory's `data/` folder before starting the pair.

```sh
python extras/xteink/reader/build.py /tmp/t5-reader --sim --t5
/tmp/t5-reader/run-t5
```

Open **Apps > CrossPoint** or **Read** on TicToc. Tap the page edge or swipe
to turn pages. Tap the center for the reader menu. Escape goes back. Closing
the reader returns to PebbleOS. Reader preferences and progress stay in
`data/`. The native reader uses its own display backend and text antialiasing.
Ink Demo's Read tab is a motion test, separate from the EPUB reader. The T5
hardware image does not include a CrossPoint firmware port.

To exercise both launch paths, tap and swipe page turns, and compare
resumed pages on disposable storage, use a local copy of the
[Treasure Island EPUB](https://www.gutenberg.org/ebooks/120).

```sh
python extras/xteink/reader/smoke.py --t5 /tmp/t5-reader /path/to/treasure.epub
```

### Selective grayscale

Tap **Settings > Display > Grayscale** to cycle modes for this boot.
**Refresh Screen** forces a cleaning cycle and redraws the current page.

- **Auto** shows a monochrome preview during changes. After motion settles,
  area filtering computes 16 target tones. Blue noise mixes five optical
  reference levels (0, 79, 158, 213 and 255). The driver sends up to two
  reverse pulses at intermediate pixels. The 16 shades are patch averages.
- **Black and white** skips refinement.
- **Fast** skips area filtering and spatial mixing. It preserves up to four
  source tones from the compositor.

The scanner can interrupt refinement between 32-row strips. Before switching
away from a shaded frame, it reverses any correction pulses already sent.
Ink Demo uses its own full-resolution waveforms. The approach follows
[Caster's motion and grayscale stages](https://github.com/Modos-Labs/Caster/blob/2f714ab7c217e6441c46cfd647764d9a74967aec/rtl/pixel_processing.v).
Pulse counts and settling times are specific to this experiment.

Console examples:

```text
t5grey auto
t5grey fast
t5grey mono
t5grey auto
app launch -108
t5tap 324 757
t5tap 324 757 1
t5tap 324 757 0
t5ink
sdlshot /tmp/t5.bmp
t5demo play
t5demo os
```

The optional final argument to t5tap holds or releases a contact. Coordinates
are physical pixels. Both t5tap and SDL mouse events feed the input queue.
Run t5grey without arguments for the last pass's target tone count,
corrected pixel count and cumulative passes. t5ink counts scans including
clean cycles. last84_ms measures one uninterrupted
group of 84 scans. It is not an application frame rate.

## Bench and hardware

```sh
tests/t5/run.sh
python3 tests/t5/native.py build-t5sim/pebbleos
pbl itest -b build-t5sim --no-build notifications/test_reader_reply.py -q
pbl configure --board lilygo_t5_s3_pro -b build-t5hw
pbl build -b build-t5hw
```

The hardware build is for bring-up. Check PSRAM, expander power-good and power
down, VCOM against the panel label, LCD clock, row timing and GT911 reports
on the bench. Do not infer these from the native run. The hardware port
assumes the same dedicated GDMA TX0 and -1.56 V lab panel as the prototype.
Check t5gt before changing the controller. Boot retains the supplier matrix.
The explicit t5gt tune command requests the tested 5 ms interval, filter
0x21, zero press debounce and 60/50 thresholds on a recognized config.
Wait until idle before requesting it. Check t5gt again for readback and
errors. No firmware calibration data is written to the controller.

The lab port follows hardware-files cacofonix/lilygo-t5-keyboard d89f6d4.
The scheduler tracks pulse history per pixel with three protected opening
pulses, ten scans for full transitions and seven for automated scrolling.
A regional wash restores the text after motion. The light study includes
threshold, Bayer, blue noise, error diffusion, Fast Grey and a calibrated
preview followed by a quiet interval and two correction scans. The T5 demo
is a software adaptation of Caster techniques, not Modos FPGA firmware.

The lab directory contains the keyboard license and Caster noise license.
To regenerate the static layers in drivers/display/t5/lab, run assets.py,
ui_assets.py and pack.py there using Pillow and NumPy. Keep layers.rle,
ui.bin and caret.h. The uncompressed layers.bin is intermediate.
