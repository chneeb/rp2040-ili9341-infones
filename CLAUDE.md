# rp2040-ili9341-infones — Claude Notes

## Project Overview
RP2350-based handheld NES emulator using InfoNES, driving an ST7789 (or ILI9341) LCD via overclocked SPI. Despite the repo name referencing RP2040/ILI9341, the actual hardware is an RP2350 with an ST7789 display.

Everything here is the pico-sdk port (CMake, platform layer
`software/infones/main.cpp`); see
[Hardware Target Selection](#hardware-target-selection-cmakeliststxt) for the
boards. The emulator core and the 137 mappers are kept untouched so
`git fetch upstream` still merges.

**There used to be a second, Circle (bare-metal Raspberry Pi) port** in
`software/infones/circle/`, for a Pi Zero in the GamePi20 case and a Pi 3B
with an MHS35 panel. It was removed on 2026-12-14: `~/Source/circle-libretro`
runs fceumm on the same boards with more besides. Its code and notes are in
git history before that date; the pico port borrowed several of its schemes
(frame dropping, the PAL audio rate, the `.tmp` save swap), which the notes
below still mention.

## Key Files
- `software/infones/main.cpp` — main application: display init, DMA rendering loop, InfoNES callbacks, controller input, SD card init, ROM loading
- `software/infones/CMakeLists.txt` — build config; selects LCD controller, defines all pin assignments
- `software/infones/menu.cpp` / `menu.h` / `rom_selector.h` — SD card file browser menu; `menu()` never returns, reboots via watchdog on game selection; writes chosen path to `/currentloadedrom.txt`
- `software/infones/RomLister.cpp` / `RomLister.h` — enumerates `.nes` files on SD card for menu display
- `software/infones/FrensHelpers.cpp` — shared helper utilities
- `software/infones/drivers/sdcard/sdcard.c` — SD card driver (shared SPI bus handling)

## Hardware Configuration (Current)

### MCU & Clocks
- **MCU**: RP2350 (Cortex-M33) — default; RP2040 also supported (see Build)
- **CPU clock**: derived from chip via `PICO_RP2350` cmake variable — 300 MHz for RP2350, 252 MHz for RP2040
- **ST7789 SPI clock**: 80 MHz (`DISPLAY_SPI_CLOCK_SPEED_HZ 80000000`); on RP2040 actual rate is ~63 MHz (252 MHz sys / 4)
- **ILI9341 SPI clock**: 63 MHz (`DISPLAY_SPI_CLOCK_SPEED_HZ 63000000`)

### Pins: ST7789 on spi1 (shared with SD card)
| Signal       | GPIO |
|--------------|------|
| LCD SPI      | spi1 |
| LCD DC       | 8    |
| LCD CS       | 9    |
| LCD CLK      | 10   |
| LCD MOSI     | 11   |
| LCD RST      | 15   |
| LCD BL       | 13   |
| LCD MISO     | -1   |
| SD CS        | 22   |
| SD SCK       | 10   |
| SD MOSI      | 11   |
| SD MISO      | 12   |
| Touch CS     | 16   |
| Controller SDA | 4  |
| Controller SCL | 5  |
| I2S DIN      | 26   |
| I2S BCK      | 27   |
| I2S LRCK     | 28   |

**LCD MISO is -1**: `LCD_MISO = -1` prevents the firmware from configuring GPIO 12 as SPI for the display; the SD card still uses it as MISO.

**Touch CS (GP16) must be driven HIGH at startup**: The XPT2046 touch controller shares spi1 with the LCD and SD card. If GP16 floats low, the XPT2046 responds to all SPI traffic and drives MISO low, causing `wait_ready()` in `disk_initialize()` to time out and SD card init to fail with `FR_NOT_READY`. `main()` drives GP16 HIGH before `display_init()`.

### Input: NES Mini Classic clone (i2c0 on GP4/5, addr 0x52)
Init sequence (order matters):
```
{0xF0, 0x55}
{0xFB, 0x00}
{0xFE, 0x03}  ← required for this clone
```
Read: write `0x00`, wait 200 µs, read **8 bytes** (not 6).

Button mapping — active low, bytes 6 and 7:
| Button | Byte | Mask |
|--------|------|------|
| Up     | 7    | 0x01 |
| Down   | 6    | 0x40 |
| Left   | 7    | 0x02 |
| Right  | 6    | 0x80 |
| B      | 7    | 0x40 |
| A      | 7    | 0x10 |
| Select | 6    | 0x10 |
| Start  | 6    | 0x04 |

A CardKB keyboard (tiny_agi, addr 0x5F) can be chained on the same bus. A reset in
the middle of a transfer can leave either device holding SDA low, so
`nunchuck_init()` first clocks SCL until SDA is released and sends a STOP
(`nunchuck_bus_recover()`), and all controller transfers (also in `menu.cpp`) use
the `_timeout_us` variants with 10 ms.

**The in-game init retry must not block.** While the controller is not
answering (none plugged in, or refusing the init, which it does during a game)
`nunchuck_read()` repeats the init every 500 ms. That used to be the blocking
`nunchuck_init()`, whose `sleep_ms(10)` between refused writes held core 0 for
~45 ms twice a second: five frames a second lost, and the audio short with
them. `nunchuck_init_step()` now sends one write per frame instead, so the
10 ms the controller needs between writes is simply the next frame. Checked on the ResTouch
(2026-12-14): the pad plugged in, SMB played normally.

## Architecture

### Display Rendering
- NES native output: 256 pixels wide × 240 pixels tall
- **320-wide targets** (ORIGINAL_RP2040, PICO_RESTOUCH): scale 256→320 nearest-neighbor in-place (right-to-left); 4px border top/bottom; window columns 0–319, rows 4–235 (232 rows)
- **240-wide target** (WAVESHARE_LCD13): crop 256→240 (drop 8px overscan each side: `fb[i+8]`); full height; window columns 0–239, rows 0–239 (240 rows)
- ST7789 uses `DISPLAY_INVERT` define (set in CMakeLists.txt for ST7789 targets)

### Scanline DMA Flow
- Two ping-pong buffers: `scanline_buf_internal_1` / `scanline_buf_internal_2` (WORD[**`SCANLINE_BUF_WORDS`**] — `DISPLAY_WIDTH` for 320-wide targets, 256 for 240-wide targets; must be at least `DISPLAY_WIDTH` because the 320-wide scaling loop writes `fb[0..319]` in-place)
- InfoNES renders `NES_FIRST_SCANLINE`–`NES_LAST_SCANLINE` only, controlled in `InfoNES.cpp`
- `InfoNES_PreDrawLine(line)` — sets InfoNES line buffer (buf1 for even, buf2 for odd lines)
- `InfoNES_PostDrawLine(line)` — scales or crops in-place, waits for previous DMA, then starts DMA
- DMA: `DMA_SIZE_8`, `DISPLAY_WIDTH * 2` bytes per scanline, DREQ-paced to SPI TX FIFO
- At 80 MHz SPI, 320-wide: ~14.8 ms/frame → ceiling ~67 fps; 240-wide: ~11.5 ms/frame → ceiling ~87 fps (both sufficient for NES 60 fps)

### Frame Rate
- `speed_control()` in `InfoNES_LoadFrame()` paces frames at `nes_frame_period_us` — 16639 µs, NTSC's 60.0988 Hz, not the flat 16666 it used to use (waits if the frame finishes early). See [Region](#region-ntsc-and-pal) for the PAL value.
- **One DMA per frame, from a full frame buffer** (`frame_buf`, 320x232x2 =
  145 KB) — **RP2350 only**, see `DISPLAY_FRAME_BUFFER` below. `InfoNES_PreDrawLine()` points InfoNES at row `line` of it, so the
  frame accumulates with no copying; `InfoNES_PostDrawLine()` only widens that
  row in place; `present_frame()`, called from `InfoNES_LoadFrame()` at the
  start of vblank, hands the whole thing over in a single transfer.
- **Why the per-scanline DMA could not reach 60 fps.** 232 lines x 640 bytes at
  the **75 MHz the SPI actually runs** (300 MHz / 4 — the requested 80 is not
  reachable, the divider is even) is **15.8 ms of pure transfer against a
  16.64 ms budget**. The bus has to be busy essentially all of the time, and
  between lines it was not: it sat idle while the code returned from a blocking
  wait, scaled 320 pixels and re-armed the channel. A few microseconds each,
  232 times a frame, is milliseconds — and they are exactly the milliseconds
  that decide 60 fps. **No scheduler could fix that**, which is why three
  attempts at one (a frame deadline, the audio queue level, a steered cadence)
  all failed: a frozen picture, sound going slow and breaking up, and judder
  that felt worse than a lower steady rate.
- **The scheduling policy is now one line**: if the previous frame is still on
  the wire, drop this one. Nothing to tune — the transfer costs no CPU, so
  there is nothing to trade against emulation. It is what the old Circle port did.
- **One buffer, and the emulator is held off rows the transfer has not
  reached.** The next frame is rendered into the same memory the current one
  is being sent from. A row takes 68 µs to send and ~64 µs to emulate, so the
  emulator gains ~5 µs a row — 1.1 ms over 232 rows, against the ~1.4 ms head
  start vblank gives the transfer. That margin is thinner than the jitter, so
  occasionally the writer overtakes the reader near the bottom and part of the
  new frame appears inside the old one, seen as an intermittent flicker.
  `wait_for_row_sent()` reads the DMA channel's `read_addr` — which says
  exactly where the transfer is — and spins only while it is still short of the
  row about to be written. A few hundred µs once in a while, against the 145 KB
  a second buffer costs. **Double buffering does not fit**: with 338 KB already
  in use it overflows RAM by 21 KB, and shaving our own buffers only recovered
  12 KB of that (the rest is the core's own always-allocated mapper RAM —
  `Map6_Chr_Ram` alone is 32 KB).
- **Sprite flicker survives.** Mario's post-hit invincibility toggles every
  frame, and a picture at half rate can drop exactly the frames he is drawn on.
  At full rate the question does not arise; the parity-rotation hack the old
  scheduler needed is gone with it.
- `speed_control()` is a plain rate cap, and **never carries lateness forward**.
  During play the audio ring throttle in `InfoNES_SoundOutput()` is the real
  clock (it holds core0 until the DAC has drained, so the frame rate is *DAC
  rate / 367.5*); the cap is what paces the menu and `DISABLE_AUDIO` targets.
  A deadline that remembers lateness froze the picture twice, because a dropped
  frame does not finish early — the throttle paces it just the same.
- **The SPI must run in mode 3 for any of this to hold** (`DISPLAY_SPI_MODE3`,
  PICO_RESTOUCH only so far). In the SDK's default mode 0 the PL022 pulses its
  frame signal after every byte and the clock pauses for it: measured, a frame
  took **18.8 ms instead of 15.84**, and the game ran at 53 fps. In mode 3 the
  bytes go back to back and the transfer is exactly 75 MHz's worth. The SD
  card gets mode 0 back for each access (`FCLK_SLOW`/`FCLK_FAST` in
  `sdcard.c`) and `FCLK_DISPLAY` returns the bus to mode 3. Sending 16-bit SPI
  words as well was tried and gained nothing. GAMEPI20 and WAVESHARE_LCD13
  probably want the same switch; neither was tried on hardware.
- **Measured on the ResTouch (2026-12-13), `I2S_DEBUG` build:** NTSC 60.2 fps,
  PAL 50.2, no audio shortfall, every transfer 15,838 us. Before that fix and
  the NES Mini one below it was 49-50 NTSC and 46 PAL, with the DAC short
  ~4,200 samples a second, although this file already claimed 60.
- **RAM**: 338 KB of the RP2350's 520 KB, 182 KB left for stack and heap.
- **`DISPLAY_FRAME_BUFFER` is 0 on the RP2040**, which cannot afford any of
  this: 264 KB of SRAM against 145 KB of frame plus the ~184 KB the emulator
  already needs links **65 KB over**. That chip keeps the original
  per-scanline DMA path, which is still in `main.cpp` behind the switch
  (set from `PICO_RP2350` in CMakeLists.txt, printed at configure time). Its
  ceiling is lower and always was: at the RP2040's 63 MHz SPI a full 320-wide
  frame is 18.8 ms against a 16.64 ms budget, so 60 fps was never reachable
  there whatever the transfer looks like.
- **PICO_RESTOUCH on an RP2040 (a plain Pico on the ResTouch board)
  builds but has not been run** (`-DPICO_BOARD=pico
  -DHARDWARE_TARGET=PICO_RESTOUCH`, checked 2026-12-15: 197 KB of data+bss).
  Pins, flash (2 MB holds the 1 MB ROM region and the save slots), sound,
  menu, saves and uf2loader carry over. What does not: no frame buffer, so
  the per-scanline path; 252 MHz, so a 63 MHz link; a 320x232 frame is
  18.85 ms against NTSC's 16.64. Expect ~50-53 fps on NTSC games, with the
  audio short (crackle) since the throttle paces the emulator, as on the
  ResTouch before the mode 3 fix; PAL (20 ms) is closer but tight once the
  line gaps count. Two ways to 60, neither done: **1:1, 256 wide**
  (256x232 = 15.1 ms, black bars at the sides) as an RP2040-only option;
  or **300 MHz** for a 75 MHz link, an overclock not every RP2040 survives.
  The simple answer is a Pico 2.
- **Build all five targets after touching the video path.** The frame-buffer
  change was validated on two RP2350 targets and silently broke the RP2040 one
  for four commits; `-DPICO_BOARD=pico -DHARDWARE_TARGET=ORIGINAL_RP2040` is
  the one that catches it, and it is a link error, not a runtime surprise.
  `RP2040_PIZERO` has its own video path (`DISPLAY_DVI`) and only ~4 KB of RAM
  to spare, so it is the other one to check.

### Region (NTSC and PAL)

InfoNES has no PAL support at all — the core always runs 262 scanlines — so a
PAL ROM paced at the NTSC rate plays about **20% fast**, music and pitch
included.

**The frame period is the game speed.** `speed_control()` paces the emulator
itself, so one period governs gameplay, timers and music tempo together. The
audio rate below is not a second speed control but a consequence of it. `applyRegionTiming()` in `main.cpp` corrects most of that from the
ROM's 16 byte header, with the shared reader in `NesRegion.h`:

| | NTSC | PAL / Dendy |
|---|---|---|
| frame period | 16639 µs (60.0988 Hz) | **19997 µs** (50.007 Hz) |
| audio rate | 22050 Hz | **18350 Hz** |

**The sound rate is not optional and not obvious.** The APU emits a fixed
number of samples per *emulated* frame, so pacing at 50 Hz produces five
sixths as many samples a second. Left at 22050 that is a permanent underrun;
opening the DAC at five sixths balances it, and slows everything frame-based
(tempo, envelopes, length counters) to PAL's rate along with it.

**But pitch does not follow the frame rate; it follows the CPU clock.** A
note is clock / (16 (t+1)), and PAL's 1.662607 MHz is 0.929 of NTSC's
1.789773 MHz, not 0.832. Slowing the stream alone left every note ~1.9
semitones flat (10%). Until 2026-12-15 this file claimed 0.832 was what a
PAL game wants; that reasoning, carried over from the old Circle port, was
wrong. `InfoNES_pAPUSetRegion()` (`InfoNES_pAPU.cpp`, called from
`applyRegionTiming()`) now scales the APU's pitch constants and DMC cycle
rate to the region's clock and the rate the stream is really played at
(x1.116 for PAL at 18350; exactly 1 for NTSC), and swaps in PAL's noise and
DMC period tables, as fceumm does (`PALNoiseFreqTable`, `PALDMCTable`). Dendy
gets its 1.773448 MHz clock with the NTSC tables. The same correction holds
on every sink, the HDMI resampler included.
Built for all six targets; on the ResTouch (2026-12-15) the sound "somehow
better" by ear, heard together with the gain change below, so neither is
separately confirmed. The pitch itself was not measured.

Applied at game start (before `AUDIO_CORE_START()`, so core1 opens the DAC at
the right rate) and reset to NTSC when the menu comes back.

**Both sinks, not just I2S.** The audio rate has to follow the pacing or the
output starves 17% of every second. The I2S device is opened per game; the PWM
rate is only the slice's clock divider, so `audio_set_rate()` re-aims it in
place at any time, from either core, and even before `audio_init()` has run
(it records the rate and init picks it up, so a watchdog reboot straight into a
PAL game cannot race). GAMEPI20 has `DISABLE_AUDIO`, where it is a no-op on an
uninitialised slice — that target's game speed is still corrected.

**Detection: a NES 2.0 header, else the file name.** iNES 1.0's PAL bit is
clear on practically every dump, so it is never read. For an iNES 1.0 file
`NesRegionFromName()` looks at the parenthesised release tags as fceumm does
(`ines.c`): `(E)`, `(Europe)`, `(PAL)`, `(Australia)`, `(Germany)` and the
like mean PAL, unless the same group also names USA, Japan or World
(`(USA, Europe)` stays unknown). fceumm also has a CRC database of known PAL
dumps (`ines-correct.h`), which is not ported. The TAR flow passes no name.
An undetected PAL ROM runs exactly as it did before. Check a file with `xxd -l 16 game.nes` — byte 7 bits
2–3 must be 2, then byte 12 bits 0–1 are the region. The region is logged at
game start: `Region: P — frame 19997 us, audio 18350 Hz`.

**Still wrong afterwards:** 262 scanlines rather than PAL's 312, so games that
time raster effects to the longer frame can misbehave. Fixing that means real
PAL support in the core, which costs the untouched-upstream property.

### The region column in the ROM menu

Each ROM row is prefixed with the letter from its iNES header instead of the
old `R` (directories keep `D`), read once per file in `RomLister::list()` —
16 bytes each, after the directory is closed, never while drawing:

| | |
|---|---|
| `N` | NTSC |
| `P` | PAL — paced at 50 Hz, see [Region](#region-ntsc-and-pal) |
| `M` | multi-region |
| `D` | Dendy |
| `?` | iNES 1.0 header and no region tag in the file name: **not known** |

`?` rather than `N` for an unknown region is the whole point of the column:
most dumps are iNES 1.0, so calling them NTSC would put a confident letter on
exactly the case worth seeing — a PAL game whose header never admitted it,
which runs 20% fast with nothing on screen to explain why.

### ROM Loading Flow
1. At startup, `initSDCard()` is called if `SDCARD_PIN_SPI0_CS >= 0` (i.e., on targets with an SD slot). `isFatalError` is set to `!initSDCard()`.
2. On WAVESHARE_LCD13 (no SD slot), `isFatalError = true` always — the flash ROM at `NES_FILE_ADDR` is used directly.
3. If `watchdog_enable_caused_reboot() && !isFatalError`: read `/currentloadedrom.txt` from SD card for the ROM path and start the emulator immediately.
4. Otherwise: show the file-browser menu (`menu()`). If `isFatalError` (no SD card), the flash ROM (or TAR archive) at `NES_FILE_ADDR` runs instead — **if there is one**. With nothing playable there, or a ROM `loadAndReset()` rejects (`romLoadFailed`), `main()` shows the menu's fatal error screen ("No SD card, no ROM in flash"; "No ROM in flash" on WAVESHARE_LCD13, which has no slot), and START reboots to retry the card. Until 2026-12-13 `InfoNES_Menu()` ignored a failed load and the emulator ran on whatever the ROM pointers held: the board hung, USB included. `ROMSelector::init()` now also clears the previous call's ROM, since main()'s no-SD loop calls it on every pass.
5. `menu()` never returns — when a game is selected it writes the path to `/currentloadedrom.txt` and calls `watchdog_reboot()`.
6. **SELECT + START quits to the menu**: SRAM is saved, `quitToMenu` makes the
   next `InfoNES_Menu()` return -1, `InfoNES_Main()` returns, and `main()`
   clears `selectedRom` and calls `menu()` again — no reboot. `menu()` borrows
   the emulator's RAM and CHR buffer, which are free by then. Until 2026-12-13
   `InfoNES_Menu()` always reloaded the ROM, so the chord only restarted the
   game and this step was dead code. Without an SD card (`isFatalError`) there
   is no menu, and the chord still restarts the game; SELECT+LEFT/RIGHT (TAR
   archive) restart into the new ROM the same way. Verified on RP2040_PIZERO
   (including PAL 50 Hz HDMI back to 60 for the menu) and on PICO_RESTOUCH
   (the frame-buffer LCD path), 2026-12-13.

### Battery saves (cart SRAM)

Carts whose iNES header declares a battery keep their 8 KB at `$6000-$7fff`.
**Builds on all targets; not yet seen writing a `.sav` on hardware** (on the
ResTouch, Zelda II loaded with `save: none` and quit cleanly, but no blind
attempt at registering a name changed its SRAM).

| | where |
|---|---|
| SD card mounted | `/SAVES/<rom>.sav` on the card (`<rom>`: the menu's name, without `.nes`) |
| no SD card (flash ROM, TAR archive) | a flash slot per battery ROM of the archive, below `NES_FILE_ADDR` |

**Until 2026-12-13 the SD flow used the flash slots too, and that was
broken**: in the SD flow every game is "the single ROM", so every battery game
got slot 0 and they all shared one save (one game loading another's), and an
app uf2loader installed over that flash erased it. The `/SAVES` directory had
been created at boot all along and never used. Old saves in flash slot 0 are
not migrated (whose they are is unknowable); they are left in place.

**Saved when it changes, not only on quit** (`nvram_tick()` from
`InfoNES_LoadFrame()`): once a second SRAM is hashed (FNV-1a, ~0.1 ms), and
written when it differs from what is stored *and* has not changed since the
previous check. A save the game makes lands 1-2 s later; a game that uses its
battery RAM as scratch space and changes it constantly is not rewritten every
second (each write is a hitch), only on quit. Hash, not a shadow copy: 8 KB
the RP2040 does not have. SELECT+START and SELECT+LEFT/RIGHT still save
first.

On the card it is the old Circle port's scheme: write `<rom>.tmp`, unlink the
`.sav`, rename (FatFs will not rename onto an existing name); loading falls
back to the `.tmp`, and a file that is not exactly 8 KB is rejected.

**An SD access mid-game on a `SHARED_SPI_BUS` target** (`sd_claim_bus()`)
waits for the frame DMA and raises LCD CS first; the next frame re-sends the
address window, and the SD driver puts the display clock back after every
access (`FCLK_DISPLAY`). `display_deselect_for_sd()` in `menu.cpp` is not
enough in a game: it waits for the SPI shifter, not for a DMA still feeding it.

### Running under uf2loader

`~/Source/uf2loader` (branch `restouch-port`) installs infoNES.uf2 from the SD
card's `pico2-apps/`. Two things matter for that:
- **Flash offsets:** on the RP2350, uf2loader starts the app from a partition at
  8K that the bootrom maps to `0x10000000` (QMI ATRANS). `flash_range_*` take
  physical offsets, so ROM writes go through `flash_offset_of()`
  (`flash_offset.h`) instead of `addr - XIP_BASE`. On the RP2040 it returns the
  plain offset.
- **Menu vs. last ROM:** uf2loader starts apps with `watchdog_reboot(0, 0, 0)`,
  which `watchdog_caused_reboot()` also reports. Step 3 above therefore checks
  `watchdog_enable_caused_reboot()`, which only the ROM-selection reboot
  (`watchdog_enable()`) sets, so a launch from uf2loader shows the menu.

### Flash writes vs. core1 (CRITICAL)

XIP is unusable while flash is being erased or programmed, so **core1 must not
be executing from flash** during `flash_range_erase`/`flash_range_program`.
The symptom when it does is a hang partway through the menu's ROM copy —
"couldn't load a new ROM". The PWM consumer got away with it by being entirely
RAM-resident; the I2S one called `sleep_us` and `printf`, which are not.

Three things guard it now, in order of how much they actually carry:

1. **core1 only runs while a game runs** (I2S targets). `audio_core_start()` /
   `audio_core_stop()` bracket `InfoNES_Main()` in `main()`; the menu — which is
   what copies the ROM into flash — has no second core at all. `audio_core_stop()`
   resets core1 **and then** calls `i2s_output_stop()`: the two DMA channels are
   chained to each other and would otherwise keep replaying the last two buffers
   forever. `i2s_output_init()` is idempotent (claims the PIO SM and DMA channels
   once, restarts the stream on later calls) so a game can be started repeatedly.
   PWM targets keep the old behaviour — core1 launched once at boot — because
   `audio_init()` claims a DMA channel and an IRQ handler and is not written to be
   re-entered.
2. **core1's loop touches no flash.** Saves (`saveNVRAM()`) write flash *during* a
   game, so this still matters: the delay polls `timer_hw->timerawl` instead of
   calling `sleep_us()`, `AudioRingBuffer::read` and `i2s_output_get_stats` are
   `__not_in_flash_func`, and the `I2S_DEBUG` report is printed by core0 from
   `InfoNES_LoadFrame()`. Verify with `arm-none-eabi-nm`: everything core1 reaches
   must be at `0x2000xxxx`, not `0x10xxxxxx`.
3. **The multicore lockout**, via `Frens::flash_lockout_start()`/`flash_lockout_end()`
   around both flash sites. **It does not currently work on this board** — the
   handshake times out every time, although core1 is alive, has
   `multicore_lockout_victim_init()` called at the top of `core1_main`, and nothing
   else in the tree touches the SIO FIFO or its IRQ. Unexplained; left in with a
   5 ms timeout and a warn-once message (200 ms × ~10 flash blocks added seconds to
   every ROM load). Do not rely on it: 1 and 2 are what make flash writes safe.

### Shared SPI Bus (CRITICAL)
The SD card and LCD share **the same SPI bus (spi1)** with CLK/MOSI/MISO on GPIO 10/11/12. They use different CS pins (LCD CS=9, SD CS=22). If display CS is LOW while the SD card is accessed, the display receives SD card SPI traffic as pixel data, corrupting the write pointer.

**SD CS early init**: GPIO 22 is driven HIGH in `main()` before `display_init()` to prevent the SD card (which retains SPI mode across watchdog reboots) from receiving display init traffic on the shared bus.

**Menu SD access**: `menu.cpp` calls `display_deselect_for_sd()` (drives LCD CS HIGH, waits for SPI idle) before every SD card access on `SHARED_SPI_BUS` targets. DMA scanline rendering leaves LCD CS LOW after each frame, so this guard is required to avoid corrupting the display write pointer.

### SPI Baudrate After SD Card Access
The SD card driver switches to `CLK_SLOW` (100 kHz) for init then `CLK_FAST` (30 MHz) for data. After `initSDCard()` returns (all code paths), the SPI baudrate is restored to `DISPLAY_SPI_CLOCK_SPEED_HZ`.

## Fixed Bugs

### ST7789 Horizontal Image Wrap (CONFIRMED FIX)
**Symptom:** Image content shifted 20–40 pixels right with wrap-around.

**Root cause:** Frame timing init functions left display CS LOW. SD card traffic on the shared bus advanced the display write pointer by an unpredictable amount.

**Fix:**
1. Both `st7789_infones_frame_timing_register_init()` and `ili9341_infones_frame_timing_register_init()` no longer leave CS LOW.
2. `InfoNES_PostDrawLine` ST7789 path: on `line == 4`, drains SPI TX FIFO then calls `display_set_address` to reset the write pointer, then sets DC=1, CS=0 before DMA.

### SD Card Init Failure — Shared SPI Bus (CONFIRMED FIX)
**Symptom:** `f_mount()` returned `FR_NOT_READY` (3).

**Root cause 1:** `sdcard.c` called `gpio_init()` + `gpio_set_function()` on shared SCK/MOSI/MISO, resetting their SPI function.

**Root cause 2:** Just `spi_set_baudrate()` without a peripheral reset left residual SPI state from display operations, corrupting SD card CMD0 responses.

**Root cause 3:** GPIO 22 (SD CS) floated during `display_init()`. SD cards in SPI mode (retained across watchdog reboots) held MISO low while processing received display traffic, causing `wait_ready()` to time out.

**Root cause 4:** XPT2046 touch controller CS (GP16) was never driven HIGH. The touch controller shares spi1; with CS floating low it drove MISO low continuously, blocking all SD card init attempts.

**Fix:** `init_spi()` in `sdcard.c` calls `spi_init(SDCARD_SPI_BUS, CLK_SLOW)` (resets peripheral) but does NOT call `gpio_init()`/`gpio_set_function()` on the shared SCK/MOSI pins. It does call `gpio_set_function(SDCARD_PIN_SPI0_MISO, GPIO_FUNC_SPI)` + `gpio_pull_up()` for MISO (GPIO 12), which is safe because `display_init()` skips MISO when `LCD_MISO == -1`. After `spi_init()`, `disk_initialize()` sleeps 100 ms to let the card stabilize, then sends 160 dummy clocks (20 bytes, CS=HIGH) instead of the spec minimum 74 to flush any mid-response state from a watchdog reboot. `main()` drives SD CS (GP22) and touch CS (GP16) HIGH before `display_init()`.

### Scanline Buffer Overflow on 320-Wide Targets (CONFIRMED FIX)
**Symptom:** Every odd scanline had its left ~80 columns showing content from the right edge of the preceding even scanline — visible as repeated/garbled image data on the right side of the screen.

**Root cause:** Buffers were sized `[256]` (NES native width), but the 320-wide in-place scaling loop writes `fb[0..319]`. The overflow for even lines (buf1) spilled into `buf2[0..63]`, which InfoNES had just filled with the next odd line's pixel data. The odd line's scaling then read those corrupted bytes as source pixels for display columns 0–79, producing the wrong content.

**Fix:** Buffers are now sized via `SCANLINE_BUF_WORDS` = `max(DISPLAY_WIDTH, 256)`, resolving to 320 for 320-wide targets and 256 for 240-wide targets (where the crop path never writes past index 239).

## Build
```bash
mkdir software/infones/build && cd software/infones/build
cmake .. -DPICO_BOARD=pico2              # RP2350 (default; pico2 = RP2350A, 30 GPIOs)
# cmake .. -DPICO_BOARD=pico            # RP2040
make
# Flash infoNES.uf2 to the board
```

**GAMEPI20 must use the in-tree `waveshare_rp2350_pizero` board file** (RP2350B, 48 GPIOs):
```bash
mkdir software/infones/build-gamepi20 && cd software/infones/build-gamepi20
cmake .. -DPICO_BOARD=waveshare_rp2350_pizero -DHARDWARE_TARGET=GAMEPI20
make
```
The `pico2` board file sets `PICO_RP2350A=1` → `NUM_BANK0_GPIOS=30`. The Waveshare RP2350-PiZero is RP2350**B** and the SD card sits on GP30/31/40/43 — addressing those pins with the wrong board file silently scribbles over unrelated MMIO registers and hangs SPI1 mid-transaction (symptom: "Mounting SDcard" never returns). The custom board file under `software/infones/boards/waveshare_rp2350_pizero.h` overrides `PICO_RP2350A=0` and sets sensible defaults; CMakeLists.txt prepends `boards/` to `PICO_BOARD_HEADER_DIRS` so the SDK finds it.

**ROM loading (PICO_RESTOUCH / ORIGINAL_RP2040):** Copy `.nes` files to an SD card (FAT32). On first boot the file-browser menu appears; select a game to play. The selection is saved to `/currentloadedrom.txt` and the device reboots into the emulator. The menu reappears after the game exits.

**ROM loading (WAVESHARE_LCD13 / no SD card):** Flash a single ROM directly to flash with picotool:
```bash
picotool load path/to/game.nes -t bin -o 0x10080000
```

**ROM loading (GAMEPI20):** Same SD card flow as PICO_RESTOUCH — the RP2350-PiZero has an onboard SD slot. Copy `.nes` files to FAT32, pick from the menu, and the device reboots into the emulator.

`CPU_FREQ_KHZ` is set automatically from the cmake `PICO_RP2350` variable (300 MHz for RP2350, 252 MHz for RP2040) — it is not part of `HARDWARE_TARGET`.

## Hardware Target Selection (CMakeLists.txt)

Set `HARDWARE_TARGET` via `-DHARDWARE_TARGET=...` (or edit the default in CMakeLists.txt).

**Use a separate build directory per target/board.** e.g. `build-pico-restouch/`, `build-gamepi20/`, `build-waveshare-lcd13/`. CMake re-uses cached state per directory, so switching targets is just `cd build-foo && make` — no re-download of the SDK, no recompile of TinyUSB/Pico SDK objects. Wiping a build dir is only necessary when changing something CMake can't pick up incrementally (e.g. editing a board header file in place, switching `PICO_PLATFORM` within the same dir).

`HARDWARE_TARGET` describes peripheral wiring only (pins, display type, controller). Board/chip is selected separately via `-DPICO_BOARD`.

### Configuration comparison

| Aspect | ORIGINAL_RP2040 | PICO_RESTOUCH | WAVESHARE_LCD13 | GAMEPI20 |
|---|---|---|---|---|
| Tested MCU | RP2040 | RP2350 | RP2350 | RP2350 (Waveshare RP2350-PiZero) |
| LCD | ILI9341 320×240 | ST7789 320×240 | ST7789 240×240 | ILI9341 320×240 (GamePi20 HAT) |
| LCD bus | hardware spi0 | hardware spi1 | hardware spi1 | hardware spi1 |
| LCD DC/CS/CLK/MOSI | 20/17/18/19 | 8/9/10/11 | 8/9/10/11 | 25/8/10/11 |
| LCD RST / BL | 21 / 22 | 15 / 13 | 12 / 13 | 27 / 24 |
| SD SPI bus | spi1 (separate) | spi1 (shared, same pins) | none | spi1 (shared, separate pins) |
| SD pins SCK/MOSI/MISO/CS | 10/11/12/13 | 10/11/12/22 | — | 30/31/40/43 (RP2350-PiZero onboard) |
| Touch CS | none | GP16 | none | none |
| Controller | none | NES Mini (i2c0, GP4/5) | GPIO buttons+joystick | GPIO buttons+D-pad |
| Audio | PWM GP7 | I2S DAC GP26/27/28 | PWM GP7 | disabled (PWM GP18) |
| CPU clock | from chip (252/300 MHz) | from chip (252/300 MHz) | from chip (252/300 MHz) | from chip (252/300 MHz) |
| VREG | no | VREG_VOLTAGE_1_20 | VREG_VOLTAGE_1_20 | VREG_VOLTAGE_1_20 |
| `SHARED_SPI_BUS` | — | ✓ | — | ✓ |
| NES scanlines rendered | 4–235 (232 rows) | 4–235 (232 rows) | 0–239 (240 rows) | 4–235 (232 rows) |

### Waveshare RP2350-PiZero header GPIO mapping

The board is **not** a straight GP=BCM mapping. Waveshare swapped pins so the RP2350's hardware **SPI1** and **UART1** land at the Pi-standard SPI0 / UART0 positions on the 40-pin header. Verified from the silkscreen on the back of the board:

| Swap pair | Pi role on header | Pi BCM | RP2350 GP | RP2350 function |
|---|---|---|---|---|
| SPI MOSI/MISO/SCK | pin 19 (MOSI) | BCM10 | **GP11** | SPI1_TX |
| | pin 23 (SCLK) | BCM11 | **GP10** | SPI1_SCK |
| | pin 21 (MISO) | BCM9 | **GP12** | SPI1_RX |
| UART TX/RX | pin 8 (TX) | BCM14 | **GP4** | UART1_TX |
| | pin 10 (RX) | BCM15 | **GP5** | UART1_RX |
| (displaced) | pin 7 | BCM4 | **GP14** | — |
| (displaced) | pin 29 | BCM5 | **GP15** | — |
| (displaced) | pin 32 | BCM12 | **GP9** | — |

All other header GPIOs map GP*n* = BCM*n*.

**Practical implications for GAMEPI20:**
- The LCD uses hardware SPI1: `LCD_CLK=10`, `LCD_MOSI=11` — these land at pins 23/19 (BCM11/BCM10 = `LCD_SCK`/`LCD_MOSI` on the GamePi20). Hardware SPI works without jumpers because of the board's internal swap.
- The GamePi20 D-pad UP (BCM12, pin 32) lands on **GP9**, not GP12. Earlier the firmware used `JOY_UP=12` (assuming GP=BCM) — pressing UP did nothing because GP12 is actually at pin 21 (BCM9 / MISO position).
- B button (BCM4, pin 7) → **GP14**. TL shoulder (BCM5, pin 29) → **GP15**.
- An even earlier iteration drove the LCD via PIO with MOSI=GP10/SCK=GP11. On this board that routes MOSI to pin 23 (LCD_SCK) and SCK to pin 19 (LCD_MOSI) — the LCD never receives framed data, screen stays dark with backlight on. The fix is just to use hardware SPI1 with `LCD_CLK=10, LCD_MOSI=11`.
- If a future Pi-Zero-style RP2350 board uses a different mapping, the corresponding firmware changes are confined to the GPIO numbers in CMakeLists.txt — no driver changes needed.

### GAMEPI20 SD card (RP2350-PiZero onboard slot)

Hardware SPI1, SCK=GP30, MOSI=GP31, MISO=GP40, CS=GP43 — RP2350B extended GPIOs, internally wired on the board (do not pass through the 40-pin header).

Both the LCD (via GP10/11) and the SD card (via GP30/31/40) live on the *same* SPI1 peripheral. Configuring SPI1 with both pin sets means SPI1 drives them simultaneously (GP10 and GP30 both clock; GP11 and GP31 both carry MOSI data), with CS lines keeping the two devices separated. This is the "shared SPI1, separate physical wires" pattern — `SHARED_SPI_BUS` workarounds still apply (LCD CS HIGH during SD ops, SD CS HIGH at boot, baudrate restore after SD ops).

`sdcard.c`'s `init_spi()` calls `gpio_set_function(SCK/MOSI, GPIO_FUNC_SPI)` unconditionally. For PICO_RESTOUCH this is a harmless no-op (display init already set those same pins). For GAMEPI20 it's required because the LCD's SPI init configures GP10/11, not GP30/31.

### No-SD-card ROM library: TAR in the single-ROM region (working)

When no SD card is inserted, the firmware falls through to its "single-ROM" path: `RomSelector::init(NES_FILE_ADDR)` (rom_selector.h) inspects the bytes at `0x10080000`. If they start with `NES\x1A` it's treated as a raw `.nes` ROM; otherwise it's parsed as a **POSIX ustar archive** (`tar.cpp:parseTAR()`) and each `.nes` entry inside becomes a selectable ROM. The TAR header magic check is strict — `strcmp("ustar", header+257) == 0` — so the archive must be built with `tar --format=ustar` (GNU tar's default `--format=gnu` adds PaxHeader records that fail the check).

Building and flashing a TAR of ROMs:

```bash
tools/mkromtar.sh ~/roms/nes/ roms.tar                 # ustar archive of *.nes (case-insens.)
picotool load -F roms.tar -t bin -o 0x10080000 --family absolute
picotool reboot
```

The script forces `--format=ustar`, verifies the magic at offset 257, copies only top-level `.nes` files (case-insensitive — `.NES`, `.Nes`, `.nes`), and warns if the archive exceeds the 1 MB region between `NES_FILE_ADDR` and the next reserved area at `0x10180000`. ~15–25 typical NES ROMs fit comfortably.

**In-game ROM switching**: hold SELECT + tap LEFT to cycle to the previous ROM in the archive; SELECT + RIGHT for the next. `RomSelector::prev()`/`next()` (rom_selector.h) advance the in-archive index; the input handler in `main.cpp:InfoNES_PadState()` calls `saveNVRAM()` then sets `reset = true` so `InfoNES_Main()` exits cleanly; the outer loop re-runs it against the now-current ROM (via the `continue` in the fatal-error branch of `main()`). For single-ROM mode these calls are no-ops (`prev()`/`next()` early-return when `singleROM_` is set).

### GAMEPI20 flash-resident FAT32 fallback (DISABLED — picotool flash issue unresolved)

> Status: code in tree (`FLASHFS_ENABLED`-gated), default for GAMEPI20 enables it via `add_compile_definitions(FLASHFS_ENABLED)` in CMakeLists.txt. Currently *does not work end-to-end*: `picotool load -F romdisk.img -t bin -o 0x10200000 --family absolute` reports success and `picotool save` confirms the boot sector lands at `0x10200000` (passes the `flashfs_image_present()` 0x55AA preflight), but FatFs's `f_mount` returns `FR_NO_FILESYSTEM` (13). The image itself is valid — Linux's vfat driver mounts it fine. Root cause still TBD; suspect a picotool flash quirk on RP2350. Working alternative for now is the TAR path above.
>
> To disable the path entirely, delete `add_compile_definitions(FLASHFS_ENABLED)` (plus the two FLASHFS_* address defines) from the GAMEPI20 elseif in CMakeLists.txt; the rest compiles out.

When working, this mounts a **read-only** FAT32 image stored directly in XIP flash and serves ROMs from it. Implementation lives in `drivers/flashfs/` (`flashfs.c` + `flashfs.h`); the dispatcher in `drivers/sdcard/sdcard.c` routes FatFs drive 1 to it when `FLASHFS_ENABLED` is set. `FF_VOLUMES=2` in `ffconf.h` (drive 0 = SD, drive 1 = flash).

Flash layout (16 MB chip):
- `0x10000000+` — firmware (~290 KB observed; leaves room to grow)
- (grows downward to `0x10080000`) — NES SRAM save slots (`flash_range_erase`/`program`; one sector per ROM slot, indexed via `RomSelector`)
- `0x10080000` — `NES_FILE_ADDR`, the 1 MB single-ROM (or ustar TAR) region
- `0x10180000–0x101FFFFF` — reserved gap (512 KB)
- **`0x10200000` — `FLASHFS_BASE_ADDR`, 14 MB FAT32 image (disabled in practice)**
- `0x11000000` — end of flash

Save games are *not* in the FAT image — they continue to live in the dedicated flash sectors below `NES_FILE_ADDR`. The FAT image only carries ROMs, so it can stay read-only without breaking saves.

Boot sequence (GAMEPI20):
1. `main()` calls `initSDCard()` first. If the card mounts, behaviour is unchanged (drive 0, ROMINFOFILE/watchdog dance, etc.).
2. If SD fails and `FLASHFS_ENABLED`, `initFlashFS()` runs: preflights the 0x55AA boot signature, then `f_mount(&fsFlash, "1:", 1)` + `f_chdrive("1:")`. Sets the global `flashFsActive = true` on success.
3. If both fail, `isFatalError = true` → single-ROM/TAR fallback at `NES_FILE_ADDR` (which is where the TAR path lives).

Menu behaviour when `flashFsActive`:
- The ROM-copy step (`f_read` then `flash_range_erase`/`program` into `NES_FILE_ADDR`) runs unchanged — all reads on the FAT side.
- The `ROMINFOFILE` write is skipped (read-only filesystem).
- The post-selection `watchdog_enable()` is skipped; `menu()` instead copies the basename into `romName` and returns. The outer loop in `main()` runs `InfoNES_Main()` against the just-flashed ROM at `NES_FILE_ADDR`. On player quit, the loop empties `selectedRom` and calls `menu()` again — no reboot needed.

Tooling for the FAT image — `tools/mkromfs.sh` wraps `mkfs.fat` + `mtools`:

```bash
tools/mkromfs.sh ~/roms/nes/ romdisk.img       # build 14 MB image
picotool load -F romdisk.img -t bin -o 0x10200000 --family absolute
```

Requires `dosfstools` + `mtools` (`sudo apt install dosfstools mtools` on Debian/Ubuntu, `brew install dosfstools mtools` on macOS).

### GamePi20 button mapping

GPIOs reflect the Waveshare RP2350-PiZero's header swap (BCM↔GP not identity — see the mapping table above). NES A/B are reversed vs. the GamePi20's silkscreen so the rightmost face button registers as NES A (NES controller convention).

| NES button | GamePi20 input | BCM | GP |
|---|---|---|---|
| A | **B** button (rightmost on GamePi20 layout) | BCM4 | **GP14** |
| B | **A** button | BCM23 | GP23 |
| Select | SELECT | BCM16 | GP16 |
| Start | START | BCM26 | GP26 |
| Up | Up D-pad | BCM12 | **GP9** |
| Down | Down D-pad | BCM20 | GP20 |
| Left | Left D-pad | BCM21 | GP21 |
| Right | Right D-pad | BCM13 | GP13 |
| (quit/menu) | TL shoulder | BCM5 | **GP15** |

Bolded GPs are the ones that diverge from the naive GP=BCM assumption — those positions take their values from the RP2350-PiZero's internal header swap.

Unmapped GamePi20 buttons: X (BCM22/GP22), Y (BCM17/GP17), TR (BCM6/GP6). Extend `InfoNES_PadState()` to use them if needed.

Audio: `DISABLE_AUDIO` is currently defined for GAMEPI20 — the PWM audio output to GP18 (BCM18, header pin 12 / earphone jack) sounds wrong and is short-circuited until that's diagnosed. With the flag set, `InfoNES_SoundOutput` returns immediately and `multicore_launch_core1` is skipped (no PWM init, core1 stays idle). The pin selection itself is configurable per target via the `AUDIO_PIN` CMake variable (default GP7 preserves prior behaviour for non-GAMEPI20 targets); re-enable later by removing `add_compile_definitions(DISABLE_AUDIO)` from the GAMEPI20 elseif branch in CMakeLists.txt.

### Audio output: PWM or I2S

Per target via the `AUDIO_OUTPUT` CMake variable — `PWM` (default) or `I2S`.
Both sinks are fed by the same ring buffer (`audioRing` in `main.cpp`) written
by `InfoNES_SoundOutput`; only the consumer running on core1 differs. **The
sample type follows the sink** (`audio_sample_t`): 8-bit unsigned with 128 as
silence for PWM, which is what its DMA feeds the slice's compare register, and
**signed 16-bit for I2S**, so nothing on that path is squeezed through a byte. `DISABLE_AUDIO` still overrides
both (core1 is never launched).

- **PWM** (`audio.c`) — one GPIO, `AUDIO_PIN`. Historical default.
- **I2S** (`i2s_output.c` + `audio_i2s.pio`) — external DAC, e.g. the
  **Waveshare Pico Audio shield** on PICO_RESTOUCH: DIN=GP26, BCK=GP27,
  LRCK=GP28 (BCK/LRCK must be consecutive; the PIO program side-sets both).
  Borrowed from the working port in `~/Source/tiny_agi`
  (`tinyagi-rp2350/audio/`); the PIO program is byte-for-byte the same, the
  producer was rewired to InfoNES' ring.

**The I2S shield takes GP26/27, which is where the NES Mini nunchuck used to
sit.** PICO_RESTOUCH therefore moves the controller to **i2c0 on GP4/5**. Going
back to PWM audio means putting `NUNCHUCK_I2C_BUS`/`SDA`/`SCL` back to
`i2c1`/26/27 as well.

How the I2S path works: a PIO state machine (pio0, own SM) clocks out 32-bit
stereo frames at `sysclk/(rate*64)`; two DMA channels chain to each other over
a pair of 256-sample buffers for a gapless stream, with the read-address ring
wrapping inside each buffer. `core1_main()` spins on `i2s_output_pump()`, which
notices a ping-pong swap and refills the buffer that just drained from the
audio ring, padding any shortfall with silence. Its own PIO SM and DMA
channels, so it never touches the LCD's SPI or DMA channel.

**The mix formula differs by sink, and the existing ones overflow.** The five
APU channels do *not* share a range: the two pulses and the triangle are
0..255 (the pulse tables hold `0x11 * vol`, vol 0..15; `triangle_50` runs
0x00..0xff), **noise is only 0..15** (`ApuC4Vol`) and **DPCM 0..63**. The
ST7789/PWM branch scales the sum by 16 into a `BYTE`; the ILI9341 `/4` branch
reaches 332 on a loud frame — both wrap around inside the byte, heard as
crackle on peaks.

The I2S branch instead runs the channels through **the 2A03's own two
saturating DACs**, tabulated at compile time (`ApuMixTables` in `main.cpp`,
31 + 203 entries, two array reads per sample):

```
pulse_out = 95.52  / (8128  / (p1 + p2)       + 100)
tnd_out   = 163.67 / (24329 / (3t + 2n + d)   + 100)
```

InfoNES' buffers are recovered to the chip's own channel values first (a pulse
is `0x11 * vol`, the triangle a 0..255 waveform, noise already the 0..15
volume, DPCM the 7-bit level halved). Full scale is 32767, so `I2S_GAIN_PERCENT`
100 is unity.

**This is more correct but it is not a cure for harsh percussion — measured,
it is within 4% of the linear ×11 weight it replaced.** The three mixes, in
units of 32767:

| | nonlinear | linear ×11 | raw sum (old Circle port) |
|---|---|---|---|
| noise alone, vol 15 | 5887 | 4457 | 471 |
| one pulse alone, vol 15 | 4876 | 6888 | 8011 |
| what noise adds over a triangle | **4266** | **4457** | **471** |

So on the real chip **noise is about as loud as a pulse**, and the saturation
only trims it by a quarter when the triangle is also sounding. The old Circle port
was quiet there for an unintended reason: it sums the raw buffers
(`w1+w2+w3+w4+w5`), and noise's native range is 0..15 against a pulse's
0..255, so noise lands at 1/17 — about **9x quieter than the chip**. That, not
the mixer maths, was the whole audible difference between the two ports.

**So the noise channel is turned down to `APU_MIX_NOISE_PERCENT` 10**, and
the reason is not taste. The noise LFSR clocks far above the 22050 Hz InfoNES
renders at (`pAPU_QUALITY` 2), so it is sampled far below its own rate and
aliases into broadband hiss: correct amplitude, wrong spectrum. At chip level
that is heard as brushy percussion over everything — confirmed by ear, and it
is why re-weighting the mix (×17, ×14, ×11, nonlinear) never helped. 10 is
where the raw sum landed by accident, and where this port now starts.

The cause rather than the symptom would be **raising `pAPU_QUALITY` to 3**
(44100), which would let noise run at its proper level; it costs double the
APU work on core0, opens the DAC at 44100/36700, and needs an `#ifndef` guard
on the core's own `#define`. Not attempted yet.

Two things this cannot fix, worth not chasing: the mix is **linear** where the
chip's is compressive, so loud multi-channel passages sum harder than they
should; and the APU renders at 22050 Hz, so square-wave harmonics above 11 kHz
**alias** back down as inharmonic tones. Both are inherent and both ports
have them.

**The APU's signal is unipolar — silence is 0, not 128** — and its DC level
rides up and down with how many channels are sounding. That matters as soon as
any gain is applied: gaining about 128 pushes a quiet passage (which sits near
0) *further* below the rail, so everything clamps to 0 and the output becomes a
hard-clipped square — loud and buzzy, which is exactly how the first attempt
sounded. So the I2S path tracks the DC with a one-pole filter (shift 7, ~27 Hz
corner at 22050), subtracts it, and applies `I2S_GAIN_PERCENT` to what is left, centred on
128. At 100 the mixer's output spans the full 16 bits and cannot clip
digitally (the 2A03 tables top out at 32767 together, and the DC is removed
first); typical music sits 6-12 dB below that.

**PICO_RESTOUCH defaults to 50** (2026-12-15): at 100 the sound was loud and
harsh, possibly clipping in the Pico Audio's analog output stage; at 50 it
sounded better by ear. Other I2S targets keep 100. fceumm leaves headroom the
same way (its output is 3/4 of full scale by default, `filter.c`). If 50
ever still sounds harsh, the remaining suspect is aliasing: square-wave
harmonics above 11 kHz folding back at 22050 Hz, which only a higher
`pAPU_QUALITY` (or band-limited synthesis, as fceumm's high-quality mode)
removes. `i2s_fill()` then expands the byte to signed
16-bit in both I2S channels.

`I2S_DEBUG` (a CMake option: `cmake .. -DI2S_DEBUG=1`) prints **every 5 s**
(printing over USB holds core 0 for ~40 ms, so once a second skewed the
figures it reported) — samples/s actually consumed, samples padded, the
emulator's fps, where core 0 spent its waiting (display rows, DAC throttle,
rate cap), and the frame transfer's min/avg/max with a count of slow ones.
**To measure it, wait for the transfer at the last row, as the debug build
does**; it is how both the mode 0 cost and the controller stall were found. That is what separates a consumer running at the wrong rate
from a producer that cannot keep up; it is how the 45 fps above was found.
**Do not spin on `i2s_output_pump()`** — a buffer lasts ~11.6 ms, and a tight
loop hammers the DMA registers over the bus at the expense of core0 and the
display DMA. core1 polls every 500 µs.

A shortfall in `i2s_fill()` **holds the last sample** rather than padding with
the mid-point: a step to silence and back is a click at the buffer rate (~86 Hz),
the loudest part of an underrun. Same trap the old Circle port hit with Circle's
null frame.

### RP2040_PIZERO: Waveshare RP2040-PiZero over HDMI

No panel: picture and sound go out of the board's HDMI connector, DVI
generated by PIO on core 1. **Working on hardware** (2026-12-13): menu,
SD, ROM copy and reboot, SMB3 and Balloon Fight at a steady 60 fps over HDMI
with sound, at the default 252 MHz — 0 dropped frames, 0 late or black rows,
no audio underruns, and core 0 still idle ~22% of the time waiting for the
beam. Driven entirely from the console (keys below), the monitor unwatched.

```bash
cmake .. -DPICO_BOARD=waveshare_rp2040_pizero -DHARDWARE_TARGET=RP2040_PIZERO
#        [-DDVI_MODE=315|360|384]   default 252
#        [-DPIZERO_USB_GAMEPAD=OFF] console build, see below
```

**Two builds, because the native USB port can only be one thing**, and RAM
has room for one USB stack:

| | `PIZERO_USB_GAMEPAD=ON` (default) | `OFF` |
|---|---|---|
| USB port | host: USB gamepads and keyboards | USB CDC console |
| console | **none** — no UART either | stats every 5 s, console keys |
| flashing | hold BOOTSEL | 1200 baud open, then `picotool load -x` |
| heap left | ~5.7 KB | ~2.3 KB |

No UART in the gamepad build on purpose: nobody reads it, and a stats line at
115200 baud blocks core 0 for ~20 ms, a dropped frame each time.

| | |
|---|---|
| HDMI (TMDS + pins) | D0 26, D1 24, D2 22, CLK 28 (- is the next GPIO) |
| SD card | spi0, SCK 18 / MOSI 19 / MISO 20 / CS 21, a bus of its own |
| NES/SNES pads | PIO1: clock/latch/data GP5/9/6 and GP10/11/12, 5 V (as pico-infonesPlus) |
| NES Mini pad | I2C1, SDA GP2 / SCL GP3 |
| USB pads, keyboards | native USB port, TinyUSB host (gamepad build) |
| Console | USB CDC (console build only; a 1200 baud open drops it into BOOTSEL, so `picotool load -x` needs no button) |
| LED | none: GP25 is an HDMI lane, so `HAS_LED` keeps `main.cpp` off it |

**The driver** is galagino's `galagino_pico_common/pio_dvi` (same author),
copied to `drivers/pio_dvi/` with two build options added in `pio_dvi_cfg.h`:
`PIO_DVI_COLOURS` (65 here: saves 6 KB of TMDS tables) and `PIO_DVI_SRC16`
(the row encoder reads 16-bit pixels, so InfoNES renders into the rows the
driver encodes, with no narrowing copy). Galagino's `plans/rp2040-pizero-dvi-port.md`
has the driver's measurements: 65% of core 1 at 252 MHz, 40% at 384.

**Racing the beam** (`pizero/pizero_dvi.cpp`). There is no frame buffer — the
emulator already uses ~200 KB and 256x240 is 60 KB even at a byte a pixel —
and none is needed: an NES scanline is 63.6 us and the driver shows each NES
row on two 31.8 us lines, so both walk down the picture at the same pace.
InfoNES renders into a ring of 16 rows, and `nes_dvi_line_buffer()` holds it
off a slot until the driver has fetched the row after the one in it. That
wait is the only pacing: no `speed_control()`, no audio throttle, so **the
game runs at the HDMI frame rate, 59.94 Hz** in the standard mode. Rows carry
a sequence number (frame * 240 + row) on both sides; a frame started too late
for its first row joins the next HDMI frame instead (counted as `dropped`), a
row not ready in time is shown from the stale slot (`late rows`), and a slot
more than a frame old shows black (`black`: the emulator is stopped — SD
access, flash writes). All of it is printed every 5 s on the console.

**PAL games switch the HDMI output to 50 Hz**, because here the HDMI frame
*is* the game speed and `speed_control()` never runs. `applyRegionTiming()`
calls `nes_dvi_set_50hz()`: 105 more back-porch lines at the same line rate
(525 to 630, 49.95 Hz), taken up at the next frame wrap
(`pio_dvi_set_lines()`), with VIC 0 in the AVI infoframe since 640x480@50 is
no CEA mode. This is the same trick pico-snes uses (`V_FRONT_50HZ`), and the
same monitor accepts it; some TVs may not. Keeping 60 Hz and repeating every
fifth frame is not an option here: there is no frame buffer to repeat from.
The resampler's base ratio is scaled by 525/630 along with it, because the
APU makes a fixed number of samples per emulated frame and the fill-level
steering only reaches a few percent. The APU's pitch is corrected for that
slower playback like on the other targets (see [Region](#region-ntsc-and-pal)). Measured on SMB3 (PAL): 50.00 fps, 0 late rows, no
underruns, core 0 idle 35%. Detection is the shared `NesRegion.h`, so an
iNES 1.0 PAL dump (`?` in the menu) still runs at 60.

**NesPalette holds indices on this target** (1..64; 0 is black, because
InfoNES clears a blanked line with a raw 0, and so does the menu). The colours
are the LCD builds' table, unmasked, loaded into the driver's palette.

**Sound** is mixed as on I2S (the 2A03's DACs, DC removed), then resampled
linearly to 44.1 kHz with the ratio steered by how full the HDMI ring is, so
it settles on whatever the emulator really produces. `InfoNES_GetSoundBufferSize()`
never limits the APU here.

**Pads are never waited for.** Vblank is where the emulator has its lead on
the beam (~1 ms), and a blocking NES Mini read at 100 kHz takes 0.9 ms. So the
register write is queued in the I2C FIFO at vblank (`pizero_pads_poll()`), the
8-byte read at line 120 (`pizero_pads_mid()`), and the bytes collected at the
next vblank. The PIO pads work the same way, as in galagino.

**Flash writes are safe by construction**: everything core 1 runs is in RAM
(checked with `arm-none-eabi-nm`: driver, `hdmi.c`, `get_row`, `frame_cb` at
`0x2000xxxx`), and core 0 is the only one that stops. So the menu's
`multicore_reset_core1()` before the ROM copy is compiled out under
`DISPLAY_DVI`: on this target it would have killed the picture for good.

**Console keys** (`console_keys.c`, every target with a console, not just
this one), for driving it with no pad and no screen: `w a s d` d-pad,
`k`/space A, `j` B, `q` Select, Enter Start, each held 150 ms; several keys
in one write are held together (`q` + Enter is Select+Start). They are ORed
into whatever the target's controller reads, in the game and the menu. The
menu prints `menu: <dir>/<entry> (i of n)` on every move. On this target a
stats line comes every 5 s:

```
nes 60.00 fps (dropped 0), hdmi 60.00 fps | late rows 0, black 0 | idle 22% |
core1 irq 63% (max 6/33 us), restarts 0, missed 0 | audio queued 587, dry 0 |
sys 252000 kHz | stack0 2552, stack1 412
```

`idle` is core 0's time spent waiting for the beam — the headroom at this
clock. A HardFault on either core is caught (`isr_hardfault` in
`pizero_dvi.cpp`) and printed with the stats as `FAULT on core N: pc .. lr ..`;
a core 1 fault otherwise shows only as `hdmi 0.00 fps`.

Three things that each killed the picture, worth knowing before touching this:

- **Core 0's stack overflowed into core 1's.** The SDK puts core 1's stack at
  the top of scratch X (0x20040800–0x20041000), right under core 0's in
  scratch Y, with no guard. Core 0 is 2 KB nominal but really has 4 KB before
  it reaches core 1 — and the menu needs **4144 bytes** (`menu()` 1.5 KB,
  `RomLister::list()` 1 KB, FatFs below them). Entering a directory corrupted
  core 1's exception frame and it jumped to 0. `PIO_DVI_CORE1_STACK_LOW`
  moves core 1 into the empty bottom half of scratch X instead, which gives
  core 0 6 KB at no RAM cost. `stack0`/`stack1` in the stats are the painted
  high-water marks; 6144 or 2048 means it has hit the next thing down.
- **Bit 15 of a pixel.** InfoNES ORs 0x8000 into the background colour
  (`K6502_rw.h:349`, a sprite-priority flag in `PalTable`), so a
  "palette index" can be 0x8001. The encoder used the whole halfword as an
  offset into the TMDS table and read far outside it; it now drops bit 15
  (`PIO_DVI_SRC16` in `pio_dvi_enc.S`). That was "no signal once the game
  starts" — the menu never sets the bit.
- **UART stdio.** A stats line at 115200 baud blocks core 0 for ~20 ms, so
  every one cost a frame and 224 late rows. Only USB CDC is enabled now.

Known gaps:
- **USB gamepads: working on hardware** (2026-12-13, user-tested in menu and
  games). `pizero/usb_host/usb_pad.c`
  is galagino's `usb_input.c` with the NES A/B split: a pad's A and X are NES
  A, B and Y are NES B (as the SNES pads on PIO1); generic HID pads by button
  number, even A and odd B (right face button A, bottom B on both the
  DirectInput and the SNES-clone numbering); known SNES clones by galagino's
  measured byte maps; keyboards arrows, X/Ctrl A, Z/Alt B, Space/Shift
  Select, Enter Start. Polled from `pizero_pads_poll()`, so once a frame in
  the game and the menu. Enumeration on plug-in may stall core 0 briefly.
- **The HID parser allocates with malloc** (`hidparser.c`, `DYNAMIC` unless
  `HIDPARSER_STATIC`): galagino's static pools are 4.3 KB, mostly for size
  infos and collection paths that only live during a parse. Every acquire
  is now checked and a failure is `HID_PARSE_OutOfMemory` — the pad stays
  dead, the machine doesn't (the original `memset` a NULL). The filter keeps
  only the axes, hat, d-pad and buttons 1–10, so a pad's parsed descriptor
  is ~1 KB of heap while it is plugged in.

### Waveshare Pico LCD 1.3" button mapping

| NES button | Physical input |
|---|---|
| Up/Down/Left/Right | Joystick (GP2/18/16/20) |
| A | Button A (GP15) |
| B | Button B (GP17) |
| Select | Button X (GP19) |
| Start | Button Y (GP21) |

Joystick center (GP3) is currently unused; extend `key_init()` / `InfoNES_PadState()` if needed.

### Display orientation / DISPLAY_ADDRESS_MODE

Each target has its own `DISPLAY_ADDRESS_MODE` defined in `main.cpp`:

| Target | DISPLAY_ADDRESS_MODE | Value |
|---|---|---|
| ORIGINAL_RP2040 (ILI9341) | `DCS_ADDRESS_MODE_BGR \| DCS_ADDRESS_MODE_SWAP_XY` | 0x28 |
| GAMEPI20 (ILI9341) | `DCS_ADDRESS_MODE_RGB \| DCS_ADDRESS_MODE_SWAP_XY \| DCS_ADDRESS_MODE_MIRROR_Y` | 0xA0 |
| PICO_RESTOUCH (ST7789 320×240) | `DCS_ADDRESS_MODE_RGB \| DCS_ADDRESS_MODE_SWAP_XY \| DCS_ADDRESS_MODE_MIRROR_Y` | 0xA0 |
| WAVESHARE_LCD13 (ST7789 240×240) | `DCS_ADDRESS_MODE_MIRROR_X \| DCS_ADDRESS_MODE_SWAP_XY` | 0x60 |

GAMEPI20 also defines `DISPLAY_INVERT` (sent as `DCS_ENTER_INVERT_MODE`) — the specific ILI9341 panel on the GamePi20 boots with inverted pixel polarity.

**WAVESHARE_LCD13 GRAM offset**: No offset needed (`DISPLAY_OFFSET_X=0`, `DISPLAY_OFFSET_Y=0`). The MX mirror in `0x60` compensates for the 80-row portrait-mode GRAM offset of the ST7789 240×240 panel, so `CASET(0, 239)` and `RASET(0, 239)` map directly to the full visible area.

**PICO_RESTOUCH / ORIGINAL_RP2040**: also use `DISPLAY_OFFSET_X=0`, `DISPLAY_OFFSET_Y=0` — their panels expose the full address range without any offset.

### Key compile-time defines (set by CMakeLists.txt per target)

| Define | Purpose |
|---|---|
| `HARDWARE_TARGET_<name>` | e.g. `HARDWARE_TARGET_PICO_RESTOUCH` |
| `DISPLAY_WIDTH` / `DISPLAY_HEIGHT` | Display pixel dimensions |
| `NES_FIRST_SCANLINE` / `NES_LAST_SCANLINE` | NES scanline render window |
| `CPU_FREQ_KHZ` | System clock in kHz — set from `PICO_RP2350` cmake variable, not from `HARDWARE_TARGET` |
| `SHARED_SPI_BUS` | LCD and SD share a bus — enables shared-bus workarounds |
| `OVERCLOCK_VREG` | Enable `vreg_set_voltage(VREG_VOLTAGE_1_20)` before clock boost |
| `CONTROLLER_NUNCHUCK` | I2C NES Mini Classic input |
| `CONTROLLER_GPIO_BUTTONS` | GPIO button+joystick input |
| `NUNCHUCK_I2C_BUS` / `NUNCHUCK_SDA` / `NUNCHUCK_SCL` | Nunchuck I2C bus and pins |
| `BTN_A/B/X/Y` / `JOY_UP/DOWN/LEFT/RIGHT/CTR` | Waveshare button/joystick GPIO pins |
| `AUDIO_PIN` | PWM audio output GPIO. Per-target; default GP7. GAMEPI20 sets GP18 (earphone jack). |
| `I2S_AUDIO` | Use the external I2S DAC (PIO+DMA) instead of PWM. Set by `AUDIO_OUTPUT=I2S`. |
| `I2S_DATA_PIN` / `I2S_CLOCK_PIN_BASE` | I2S DIN, and BCK (=base) / LRCK (=base+1, must be consecutive). |
| `I2S_GAIN_PERCENT` | I2S output gain applied after DC removal, saturating. Default 100; PICO_RESTOUCH 50. Per-target value is a default only, so `-DI2S_GAIN_PERCENT=<n>` wins. |
| `DISABLE_AUDIO` | Short-circuit `InfoNES_SoundOutput` and skip `multicore_launch_core1` — emulator runs silent. Used by GAMEPI20 while the GP18 audio is being investigated. |
| `FLASHFS_ENABLED` | Compile and link `drivers/flashfs/`; `sdcard.c` dispatches FatFs drive 1 to it. GAMEPI20 only. |
| `FLASHFS_BASE_ADDR` / `FLASHFS_SIZE_BYTES` | XIP address and byte size of the flash-resident FAT32 image. GAMEPI20: `0x10200000` / 14 MB. |
## Not done yet (pico-sdk port)

Ideas taken from **`~/Source/shapones`** (Shapoco's NES emulator, actively
developed for the Clockworkpi Picocalc on RP2350 — a sibling project on this
machine, same chip, same 300 MHz, same 22050 Hz APU). Its `CLAUDE.md` is worth
reading alongside this one. A companion note listing what should go the *other*
way — PAL pacing, the noise-aliasing result, the per-row DMA arithmetic — was
left there as `NOTES-from-infones.md` (untracked, deliberately).

In the order they are worth doing:

1. **Live runtime toggles for anything tuned by ear.** Shapones flips its
   interlace mode with a key: a `volatile bool` set in the keyboard ISR and
   **latched once per frame** in the render loop, so a mid-frame toggle cannot
   split a frame. `APU_MIX_NOISE_PERCENT` and `I2S_GAIN_PERCENT` are both
   ear-tuned constants that currently cost a rebuild and a flash per value —
   the noise hunt alone went ×17 → ×14 → ×11 → 10% that way. A SELECT+button
   knob would collapse that into one sitting.

2. **Get the multiply out of the 256→320 scale loop.** `InfoNES_PostDrawLine()`
   does `fb[i] = fb[i * 256 / 320]`. The compiler turns that into `umull` +
   shift rather than a real divide, but the inner loop is still 7 instructions
   per pixel (`umull / lsrs / ldrh / sub / strh / cmp / bne`) — about **2 ms a
   frame** at 300 MHz for 74,000 pixels (estimate from the disassembly, not
   measured on hardware). 256→320 is exactly 4:5, so an unrolled 4-load /
   5-store block needs no per-pixel arithmetic at all; shapones uses Bresenham
   and the old Circle port used a precomputed column table.

   That 2 ms is the currency **`pAPU_QUALITY 3`** (44100 Hz) needs — the real
   fix for the noise aliasing that forces `APU_MIX_NOISE_PERCENT` down to 10,
   since doubling the APU's work is CPU and the scaler is CPU spent on a
   multiply we do not need.

3. **Interlaced transfer — optional, and not obviously worth it here.**
   Shapones sends every other row and lets the persistent panel keep the rest,
   which took it from 40 to 60 fps. It would not raise anything here (15.8 ms
   already fits the 16.64 ms budget) but it would finish the transfer in 7.9 ms,
   so the writer could never overtake the reader and the tearing race would be
   gone at the root rather than held off by `wait_for_row_sent()`. The cost is
   combing on fast vertical motion. Worth remembering if a higher-bandwidth
   mode is ever wanted.

4. **Open bus for write-only PPU registers — unverified here.** Shapones
   returns the last byte on the CPU data bus when $2000/$2001/$2003/$2005/$2006
   are read, and flags Bubble Bobble as the game that breaks without it (it
   RTIs into PPU address space and executes what comes back). InfoNES returns
   `wAddr >> 8` instead — the old upper-address-byte approximation, at the end
   of `K6502_Read` in `K6502_rw.h` — so it is not obviously broken. Cheap to
   test with a PAL Bubble Bobble.

**Not portable from there:** save states (their core exposes
`save_state`/`load_state`; InfoNES keeps the CPU registers file-scope in
`K6502.cpp` and every mapper has private globals — the same wall the old Circle
port documented), and the PSRAM/PRG-bank-cache work, which the flash-resident
ROM path here does not need.

**Two larger ideas, assessed 2026-12-14 and deferred:**

- **A PC test harness** in `software/infones/host/`: the shared core plus a
  headless implementation of the 13 `InfoNES_System.h` functions, with
  scripted presses, per-frame hashes and PPM/WAV dumps, after
  `~/Source/circle-libretro/host/` (whose code does not carry over: it drives
  libretro cores). Moving the 2A03 mixer and the scaler out of `main.cpp`
  would let both builds share them. It would catch core, mapper and APU
  regressions (the upstream pAPU fixes could have been checked as a WAV),
  but not timing or hardware bugs like the SPI mode or the blocking pad
  retry; those stay with the `I2S_DEBUG` build on the board. The old
  `software/infones/linux/` port is GTK 1 and not a usable start.
- **A `PICOCALC` target**, instead of continuing the shapones fork there
  (mappers 0-4 only, ROMs over ~258 KB through a PSRAM bank cache).
  `~/Source/pico-snes/platform/rp2350/picocalc/` is the hardware reference
  (PIO SPI panel at 75 MHz, I2C keyboard, stereo PWM on GP26/27, SD on its
  own spi0). The ResTouch frame-buffer path should fit as is: 320x232
  centred on the 320x320 panel is 15.84 ms, 60 fps without interlacing, with
  the frame DMA paced by the PIO's DREQ. Given up against shapones: its save
  states and its PPU on a second core. **The full assessment, with the
  pins, the part-by-part plan and what to check first, is in
  [`PICOCALC_PORT.md`](PICOCALC_PORT.md).**
