# PebbleOS on the LilyGO T-Deck Pro

Use the `t_deck_pro` firmware board and `tdeckpro` native Xtensa app target. The 240 × 320 GDEQ031T10 panel uses the UC8253 controller. The driver uses the software reset, factory waveform and differential partial-update sequence validated by Newton-re. The Cyberdeck TCA8418 driver scans the 35-key T-Deck matrix. The right-side rocker has two contacts. The upper BOOT contact is GPIO0 and acts as Back in PebbleOS. The lower contact drives the ESP32-S3 reset/enable line and resets the chip when pressed. It has no GPIO input for a PebbleOS action. Press **Enter** or tap the selected menu item for Select. Outside the editor, **U**, **D**, and **Backspace** also provide navigation. [LilyGO’s hardware reference](https://github.com/Xinyuan-LilyGO/T-Deck-Pro/tree/master/hardware)

The CST328 touchscreen supports PebbleOS touch navigation. To go back, start a rightward swipe within the leftmost 20 pixels. An interior swipe remains available to app gesture handlers. Charger telemetry, GPS, LoRa, cellular and microSD need additional integration. The display sequence is for the original T-Deck Pro with the GDEQ031T10 panel.

## Build, back up and flash over USB

Set up the [PebbleOS tools and Espressif Xtensa compiler](../xteink/README.md#build-firmware-from-source), then build:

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

## Notes and the OS text editor

Open **Notes** from the Launcher. It has six local notes of up to 1,023 characters each. Open one with Enter and type on the keyboard. Changes are saved with **Shift+Enter**. Back leaves the editor without saving. Clearing the note and saving makes its slot empty.

- **Space** corrects an unrecognized lowercase word when one likely spelling is sufficiently ahead of the other candidates. Common contractions gain their apostrophe, for example `hows` becomes `how's`. **Backspace** immediately after a correction restores what you typed. Press **Space** again to keep that spelling. Ambiguous pairs such as `its` and `it's` stay as entered.
- **Alt+Space** cycles the suggestions at the bottom of the editor. **Alt+Enter** inserts the highlighted suggestion. **Enter** starts a new line, **Sym+J/L** moves the caret, and **Alt** or **Sym** selects the printed number and punctuation layer.
- **Sym+0** starts dictation through the paired Pebble app. A microphone icon and **Recording** appear in the keyboard row. Press **Sym+0** again to send the recording or **Backspace** to cancel. PebbleOS inserts the result at the caret in sentence case. On Android, enable a speech recognizer in **Settings → Phone → Speech Recognition**. **Offline Speech Recognition → Local Only** uses a model downloaded to the phone.

The en-US prototype stores 24,576 frequency-ranked words and a prefix index in roughly 205 KiB of read-only flash. It checks the full list for intact words and uses the 1,024 most frequent words for one-edit spelling correction. It uses a frequency gap to avoid ambiguous substitutions. A single word list fits the device’s memory budget and runs locally. Context-sensitive prediction, a personal dictionary and other languages are future work. The dictionary data is derived from [SymSpell’s MIT-licensed frequency list](https://github.com/wolfgarbe/SymSpell/blob/91fe939e9c1259813ee817e95239629c5badf8ec/SymSpell/frequency_dictionary_en_82_765.txt). [AOSP LatinIME suggestion ranking](https://android.googlesource.com/platform/packages/inputmethods/LatinIME/)

To rebuild the dictionary from the linked frequency list, run `python tools/make_text_entry_lexicon.py frequency_dictionary_en_82_765.txt pebble/applib/ui/text_entry/lexicon_en_us.inc`.

## Audio

The onboard PDM microphone captures mono audio at 16 kHz. Run `audio rec mic 1000` in the USB console to check the sample count, levels and overruns.

Open **Voice Recorder** from the Launcher to test both paths without a phone. Select **Record**, speak, then select **Stop** or let the recorder stop at the displayed limit. It records up to four seconds, depending on available memory. Select **Play** to hear the clip. The modem starts when the app opens and receives the clip as soon as recording stops. You can select **Play** while it is preparing. Replays use the cached clip while the modem is awake. The modem powers down after 20 idle seconds or when you close the app.

On the cellular hardware variant, the A7682E modem drives the speaker. Run `audio speaker_test` to queue a short WAV and `audio speaker_status` to see the result. Playback takes a few seconds to start while the modem boots. Firmware can queue a complete PCM WAV with `pbl_audio_a7682e_play_wav()`. A driver thread uploads the clip and can replay it while the modem stays awake. PebbleOS's live PCM app speaker API needs a streaming backend. The separate PCM5102A daughterboard shares several of the modem pins and uses a different audio path. [LilyGO hardware reference](https://github.com/Xinyuan-LilyGO/T-Deck-Pro)

## Apps and the phone

Download [mobile-profile.json](https://raw.githubusercontent.com/ericmigi/PebbleOS/codex/eink-devices/extras/t-deck-pro/mobile-profile.json) to the phone and import it with **Devices → Import profile**. Then pair in **Devices → Add Watch** in the [public MobileApp fork](https://github.com/ericmigi/mobileapp/tree/codex/eink-devices#e-ink-devices). It identifies the device as **LilyGO T-Deck Pro** and selects the `tdeckpro` binary from compatible PBWs. Export the SDK with `pbl sdk 4.47-tdeckpro --board t_deck_pro --tarball -b build-t-deck-sdk`. Use `tdeckpro` in the app’s `targetPlatforms` and build with that SDK.

For USB app installation, run:

```sh
python tools/install_eink_pbw.py --board t_deck_pro --port "$PORT" path/to/app.pbw
```

### My Simple Analog watchface

The T-Deck Pro port of My Simple Analog scales and centers the dial, hands and date together on the 240 × 320 display. The moving second hand can leave a faint trail during partial e-ink refreshes. [Download the native PBW](watchfaces/simple-analog/tdeck-analog.pbw) or [view the MIT-licensed source](watchfaces/simple-analog/).

To install it, open the PBW on the phone with the paired companion app, or use the USB command above with `extras/t-deck-pro/watchfaces/simple-analog/tdeck-analog.pbw`. If the paired phone answers the USB installer’s request with an older copy of the face, briefly disconnect Bluetooth during the USB install, then reconnect it.

To rebuild from the repository root, activate the Python environment from the PebbleOS setup above, set `PEBBLE_SDK` to the exported SDK’s `sdk-core/pebble` directory, and run:

```sh
cmake -S extras/t-deck-pro/watchfaces/simple-analog -B build-tdeck-analog -G Ninja \
  -DPEBBLE_PLATFORMS=tdeckpro
cmake --build build-tdeck-analog
```

The rebuilt PBW is at `build-tdeck-analog/simple-analog.pbw`.

[Manufacturer pinout and schematics](https://wiki.lilygo.cc/products/t-deck-series/t-deck-pro/) · [Manufacturer reference repository and datasheets](https://github.com/Xinyuan-LilyGO/T-Deck-Pro) · [Newton-re hardware notes](https://github.com/dparnell/newton-re/blob/0e2fc147/docs/host-tdeck-pro.md)
