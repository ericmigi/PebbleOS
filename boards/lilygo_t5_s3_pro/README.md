# LilyGO T5 ePaper S3 Pro

Experimental PebbleOS reader target for the 540 × 960 ED047TC1 and GT911.
The native board runs the PebbleOS launcher, compositor and shell. The same
pulse scheduler runs on both boards. SDL integrates the pulses into four
simulated shades. This does not predict optical ghosting, panel safety,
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

The top strip selects Type, Read, Draw, Move, Drive or Play. Tap the active
tab again to return to the OS. Tap during playback to stop. The keyboard
sends only to local demo chat. The reader uses a 480 × 800 logical surface
scaled by 9/8 below the strip. The T5 keyboard calibration also applies to
PebbleOS chat and typed replies. Calibrate uses 24 targets and keeps the
result until reboot. The default is the measured four-zone profile.

Console examples:

```text
t5demo type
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
t5ink counts scans including clean cycles. last84_ms measures one uninterrupted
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
