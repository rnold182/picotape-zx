# PicoTape ZX

A tape deck for the ZX Spectrum 48K, built on a Raspberry Pi RP2040.

A tape deck replacement built on a Waveshare RP2040-Zero. It plays `.TAP` and `.TZX` files
(including turbo and custom loaders) into the Spectrum's EAR socket and records `SAVE`s from its MIC socket into new `.TAP` files. Files
live in the Pico's flash and you copy them on and off over USB.

## Hardware

| Part | Connection |
|---|---|
| GM009605 OLED (SSD1306, I²C) | VCC→3V3, GND, SDA→GP4, SCL→GP5 |
| HW-040 rotary encoder | **+ → 3V3** (not 5V), GND, CLK→GP6, DT→GP7, SW→GP8 |
| Optional Back/Stop button | GP14 → button → GND |
| Mono 3.5 mm jack | see below |
| Status LED | on-board WS2812 (GP16) |

### Audio jack network

```
 PLAY:  GP2 ──[1k]─────────────────────┬── JACK TIP
                                      │
 REC:   3V3 ─[10k]─┬─[1k]── GP26     │
        GND ─[10k]─┴──────┤├─────────┘
                          1µF
        JACK SLEEVE ── GND
```

To play, plug the cable into the Spectrum's **EAR** socket. To record, plug it into **MIC**.
The full 3.3 V swing through 1k loads reliably on a 48K. A divider down to ~0.8 V was too quiet.

**Status:** playback and recording both work on a real 48K using the interim wiring below,
without the 1µF capacitor and the two 10k resistors.

**Interim REC wiring, until the 1µF capacitor arrives:** connect `JACK TIP ──[1k]── GP26` only,
and leave out the two 10k resistors as well. Without the capacitor they would pull the
playback signal toward 1.65 V. The Spectrum's MIC output is a small positive signal, and the
ADC can read it directly. The decoder's threshold follows the signal level, so it works with
or without the capacitor. When the capacitor arrives, add it together with the two 10k bias
resistors as drawn above.

If loading suddenly fails, check the wiring before suspecting anything else. A loose
connection on the tip or sleeve gives red/cyan border flicker with only occasional stripes.

## Build and flash

1. Install PlatformIO (the VS Code extension, or `pip install platformio`).
2. Hold BOOT on the RP2040-Zero while plugging in USB, then run:

```bash
pio run -t upload
```

On first boot the 1.5 MB storage area is formatted automatically.

## Controls

The list shows `[Record]` at the top, then your files, then `[USB drive]` and `[Settings]`.
Turning past either end wraps around.

| Where | Turn | Click | Hold / Back button |
|---|---|---|---|
| File list | move | play file / open item | file menu (on a file) |
| File menu | move | **Play**, **Blocks** (pick a block to start from), **Delete** (asks first) | back |
| Playing | choose a block to jump to | pause / resume, or jump to the chosen block | cancel the jump / stop |
| Recording | – | stop and **save** | stop and **discard** |
| Settings | move | change the value | save and exit |
| USB drive | – | – | cancel (before the PC mounts it) |

**Resuming in the middle of a block** restarts that block from its pilot tone, because the
Spectrum would reject a half-played block anyway. Pausing between blocks resumes normally.

**Multi-load games:** turn on *Stop after data*. The tape then pauses after every data block,
like pressing STOP on a real deck. Click to continue when the game asks for the next part,
or turn the knob to rewind to an earlier block.

**USB drive:** pick `[USB drive]`, wait for the drive to appear on your PC, and copy `.TAP`
or `.TZX` files to its root. Then **eject** the drive on the PC to get back to the deck. The drive is
only offered while nothing is playing, so the PC and the deck never write to flash at the
same time.

**Recording:** plug the cable into MIC, pick `[Record]`, then type `SAVE "name"` on the
Spectrum and press a key when it asks you to start the tape. The screen shows:
- what's happening right now (waiting, pilot tone, or bytes being received);
- each finished block, with its checksum result (`OK` or `ERR`);
- an input level bar.

When the Spectrum is done, click to save. The file is named from the first header, e.g.
`SAVE "boulder"` gives `boulder.TAP`; if that name exists, `boulder_2.TAP`. A block marked
`ERR` is still saved, but you should record it again.

LED: green = playing, amber = paused, red = recording, blue = USB.

## Settings

Changes take effect immediately and are saved to `settings.txt` when you leave the screen.
That file is plain `key=value` text, so you can also edit it from the PC over USB.

| Setting | Choices | What it does |
|---|---|---|
| Block gap | 0.5s / **1s** / 2s | Silence between blocks. 0.5 s loads a little faster. |
| Header pilot | **full** / short | Short uses the 2 s data pilot for headers too, saving ~3 s per header. |
| Stop after data | **off** / on | Pause after each data block, for multi-load games. |
| Rec auto-save | **off** / 8s | Save a recording automatically after 8 s of silence. |
| Knob | **normal** / reversed | Direction of the rotary encoder. |
| Contrast | low / med / high / **max** | OLED brightness. |
| LED | off / **dim** / bright | Status LED brightness. |
| Screen off | never / 1min / **5min** / 15min | Blank the OLED when idle. Never while the tape is running; any input wakes it. |

*About* shows the firmware version and the free space.

## TZX support

TZX files describe the tape signal itself, so games with turbo or custom loaders work too.
When a TZX file contains a *stop the tape* block, the deck pauses and shows **STOPPED**. Click to
continue when the game asks for the next part.

| Block | Status |
|---|---|
| 0x10 standard speed, 0x11 turbo speed | ✅ |
| 0x12 pure tone, 0x13 pulse sequence, 0x14 pure data | ✅ |
| 0x15 direct recording | ✅ |
| 0x18 CSW recording | ✅ RLE; ⬜ Z-RLE (zlib), which is skipped and shown in the block list |
| 0x19 generalized data | ✅ symbol tables up to 16 KB each |
| 0x20 pause / stop the tape, 0x2A stop if 48K | ✅ |
| 0x23 jump, 0x24/0x25 loop, 0x26/0x27 call/return | ✅ |
| 0x2B set signal level | ✅ |
| 0x21/0x22 group, 0x30 text, 0x31 message, 0x32 archive info, ... | shown in the block list, nothing to play |
| 0x28 select block | ignored: plays straight through |

The *Header pilot*, *Stop after data* and *Block gap* settings were made for TAP files. TZX
files carry their own pauses, so *Block gap* applies only to TAP. The other two also affect
standard-speed (0x10) blocks in TZX files.

## How playback works

- Core 0 runs `TapeGen`, which indexes the TAP/TZX blocks and turns them into a stream of
  `(level, duration)` pulse words. Markers between the words say "block N starts here",
  "block ends", "stop the tape" and "file position". Up to 4096 words are buffered, which is
  about 0.5 s even at turbo speeds.
- Core 1 sends the pulse words to the PIO, and acts on the markers: it updates the current
  block and progress, or pauses the tape.
- A 4-instruction PIO program clocked at 3.5 MHz (1 cycle = 1 Z80 T-state) toggles GP2 with
  exact timing.
- TAP blocks use the standard ROM timings: pilot 2168 T (8063 pulses for a header, 3223 for
  data), sync 667/735 T, bits 855/1710 T, then a pause.

## How recording works

- The ADC samples GP26 at 50 kHz (8-bit), and DMA writes the samples into a 32 KB ring buffer.
  DMA keeps running even while a flash write briefly pauses the CPU cores, so no samples are lost.
- Core 1 runs `TapDecoder`. A slicer finds the signal's edges, and its threshold follows the
  signal's peaks, so DC offset and level don't matter. A state machine then finds the pilot
  (at least 256 pulses), the two sync pulses and the bits: a full period over 2565 T is a 1.
  More than 4000 T without an edge ends the block.
- Core 0 collects each block in RAM and appends it to `REC.TMP`, which is renamed when you save.
- GP2 is switched to high impedance while recording, so it doesn't load the shared jack.

## Tests on a PC

The tape generator and the decoder are plain C++, so they can be tested with any desktop
compiler. On Windows with MinGW, add `-static`, so an older `libstdc++` DLL on the PATH can't
break the program.

**`tools/tzx_test.cpp`** encodes the same data with every TZX block type that can carry it,
and checks that the generated pulse trains are identical. It also covers loops, jumps, calls,
stop blocks, the settings, decoding everything back with the recorder's decoder, and
truncated or garbage files. Given a file, it lists the blocks and decodes the standard-speed
data:

```bash
g++ -O2 -std=c++17 -static -Isrc tools/tzx_test.cpp src/tape_gen.cpp src/tap_decoder.cpp -o tzx_test
```

Then run `tzx_test`, or `tzx_test game.tzx`.

**`tools/decoder_test.cpp`** runs the recording decoder against WAV files, and against
generated signals: various levels, DC offsets, noise, ±8% speed, timing jitter, and noise
with no signal:

```bash
g++ -O2 -std=c++17 -static -Isrc tools/decoder_test.cpp src/tap_decoder.cpp -o decoder_test
```

Then `decoder_test --synth`, or `decoder_test file.wav [volts_pp] [offset_v] [out.tap]`.

## Roadmap

1. ✅ Display, encoder, file list, USB drive
2. ✅ TAP playback (PIO)
3. ✅ Recording: ADC + DMA on GP26, pulse decoder, checksum check, naming from the header
4. ✅ Polish: block seek, file menu (block list, delete), settings screen, screen blanking
5. ✅ TZX playback (turbo and custom loaders, loops, stop blocks)
6. ⬜ Maybe: CSW Z-RLE, subfolders, 128K mode (ignore "stop if 48K")

## Troubleshooting

- **Cursor moves the wrong way:** set *Knob* to *reversed* in Settings.
- **Cursor moves 2 places per click, or needs 2 clicks per step:** change
  `COUNTS_PER_DETENT` in `src/input.cpp`.
- **LED shows the wrong colour:** change `NEO_GRB` to `NEO_RGB` in `src/main.cpp`.
- **Recording shows "Waiting for SAVE..." and the level bar stays near the tick mark:**
  the MIC signal isn't reaching GP26. Check the cable is in **MIC**, and check the
  tip → 1k → GP26 connection.
- **Blocks come in as ERR:** send me a WAV of the Spectrum's MIC output, or try recording
  from the Spectrum's EAR socket instead, which also outputs the signal during `SAVE`.
- **Checking the output:** record GP2 (through the divider) with a PC's line-in and open the
  WAV in an emulator, or use `audio2tape` from fuse-utils to compare it with the original TAP.

## License

GPL-3.0. See [LICENSE](LICENSE).
