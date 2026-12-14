# rp2040-ili9341-infones — Claude Notes

## Project Overview
RP2350-based handheld NES emulator using InfoNES, driving an ST7789 (or ILI9341) LCD via overclocked SPI. Despite the repo name referencing RP2040/ILI9341, the actual hardware is an RP2350 with an ST7789 display.

**There are two ports in this repository, and they target the same handheld.**
The Waveshare GamePi20 is a case: a panel, a d-pad and six buttons around a
Pi-Zero-shaped hole. Either mainboard can go in it, and there is a port for
each.

| | mainboard | build | platform layer |
|---|---|---|---|
| pico-sdk port | Waveshare RP2350-PiZero | CMake, `HARDWARE_TARGET=GAMEPI20` | `software/infones/main.cpp` |
| Circle port | Raspberry Pi Zero (W) | Make, bare metal | `software/infones/circle/` |

Everything below describes the pico-sdk port unless it says otherwise; the
Circle one has [its own section](#the-circle--gamepi20-port). The pico-sdk port
also covers four other boards that have nothing to do with the GamePi20 — see
[Hardware Target Selection](#hardware-target-selection-cmakeliststxt).

They share the emulator core and the 137 mappers untouched; only the platform
layer differs. CMake never looks at `circle/` and the Circle Makefile reaches
the shared sources by relative path, so the two builds coexist in one tree and
`git fetch upstream` still merges.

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
  there is nothing to trade against emulation. It is what the Circle port does.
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
opening the DAC at five sixths balances it *and* fixes the pitch in one
stroke, since samples computed for 22050 played at 18350 come out a factor
0.8322 lower against the 0.8321 a PAL game wants. Same reasoning as
[the Circle port's](#region-ntsc-and-pal).

Applied at game start (before `AUDIO_CORE_START()`, so core1 opens the DAC at
the right rate) and reset to NTSC when the menu comes back.

**Both sinks, not just I2S.** The audio rate has to follow the pacing or the
output starves 17% of every second. The I2S device is opened per game; the PWM
rate is only the slice's clock divider, so `audio_set_rate()` re-aims it in
place at any time, from either core, and even before `audio_init()` has run
(it records the rate and init picks it up, so a watchdog reboot straight into a
PAL game cannot race). GAMEPI20 has `DISABLE_AUDIO`, where it is a no-op on an
uninitialised slice — that target's game speed is still corrected.

**Detection believes only a NES 2.0 header**, for the reason given in the
Circle section: iNES 1.0's PAL bit is clear on practically every dump, so
reading it would mislabel more often than it helps. An undetected PAL ROM runs
exactly as it did before. Check a file with `xxd -l 16 game.nes` — byte 7 bits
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
| `?` | iNES 1.0 header: **not known** |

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

On the card it is the Circle port's scheme: write `<rom>.tmp`, unlink the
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

| | nonlinear | linear ×11 | Circle |
|---|---|---|---|
| noise alone, vol 15 | 5887 | 4457 | 471 |
| one pulse alone, vol 15 | 4876 | 6888 | 8011 |
| what noise adds over a triangle | **4266** | **4457** | **471** |

So on the real chip **noise is about as loud as a pulse**, and the saturation
only trims it by a quarter when the triangle is also sounding. The Circle port
is quiet there for an unintended reason: it sums the raw buffers
(`w1+w2+w3+w4+w5`), and noise's native range is 0..15 against a pulse's
0..255, so noise lands at 1/17 — about **9x quieter than the chip**. That, not
the mixer maths, is the whole audible difference between the two ports.

**So the noise channel is turned down to `APU_MIX_NOISE_PERCENT` 10**, and
the reason is not taste. The noise LFSR clocks far above the 22050 Hz InfoNES
renders at (`pAPU_QUALITY` 2), so it is sampled far below its own rate and
aliases into broadband hiss: correct amplitude, wrong spectrum. At chip level
that is heard as brushy percussion over everything — confirmed by ear, and it
is why re-weighting the mix (×17, ×14, ×11, nonlinear) never helped. 10 is
where Circle lands by accident, and where this port now starts.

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
corner at 22050), subtracts it, and applies `I2S_GAIN_PERCENT` (default 100 —
the plain normalised average, which cannot clip) to what is left, centred on
128. Raise it if a particular setup is too quiet. `i2s_fill()` then expands the byte to signed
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
the loudest part of an underrun. Same trap the Circle port hit with Circle's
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
steering only reaches a few percent. That lowers the pitch to 0.833, against
the 0.832 PAL wants. Measured on SMB3 (PAL): 50.00 fps, 0 late rows, no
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
| `I2S_GAIN_PERCENT` | I2S output gain applied after DC removal, saturating. Default 100. Per-target value is a default only, so `-DI2S_GAIN_PERCENT=<n>` wins. |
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
   and **our own Circle port already uses a precomputed column table**.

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
`K6502.cpp` and every mapper has private globals — the same wall the Circle
port documents), and the PSRAM/PRG-bank-cache work, which the flash-resident
ROM path here does not need.

## The Circle / GamePi20 port

In `software/infones/circle/`. The same InfoNES core, running bare metal on a
Raspberry Pi Zero (W) in a Waveshare GamePi20, through
[Circle](https://github.com/rsta2/circle) instead of the pico-sdk. No OS.

**This is the same case as the pico-sdk `GAMEPI20` target, with a Pi Zero in it
instead of a Waveshare RP2350-PiZero.** The two are unrelated codebases that
happen to drive the same buttons and the same panel; nothing is shared between
them but the emulator core. Note they configure *different display
controllers* — ST7789 here, ILI9341 there — which is worth checking against
the HAT revision in hand if either is ever brought up on the other's hardware.

Working on hardware: picture, colour, buttons, sound, frame pacing, the ROM
menu, cart battery saves and USB transfer mode. See
[Not done yet](#not-done-yet) for what is left.

**The same port also builds for a Pi 2B/3B with a goodtft MHS35 (ILI9486,
480x320) panel and a USB gamepad** — `make MHS35=1`. See
[The MHS35 / Pi 3B variant](#the-mhs35--pi-3b-variant); everything in this
section is the GamePi20/Zero default unless noted.

The display driver, pin numbers and the bring-up approach come from the
`circle-arcade` project (github.com/chneeb/circle-arcade), which was taken
through the same hardware first. Its CLAUDE.md documents how each value was
arrived at and is worth reading alongside this.

### Layout

```
circle/                                  submodule, pinned to Step51
configure-gamepi20.sh                    builds Circle RASPPI=1, stashes libs
configure-mhs35.sh                       builds Circle RASPPI=2, stashes libs
software/infones/
├── InfoNES.cpp, K6502.cpp, mapper/      shared with the pico build, untouched
├── InfoNES_System.h                     the porting seam: 13 functions
├── main.cpp, CMakeLists.txt             pico platform layer
├── linux/InfoNES_System_Linux.cpp       reference port, not built
└── circle/                              this port
    ├── Makefile                         dispatcher: builds per target dir
    ├── infones.mk                        shared recipe, run in a build dir
    ├── main.cpp, kernel.{cpp,h}
    ├── InfoNES_System_Circle.cpp        the 13 functions, plus NesPalette
    ├── ST7789DMADisplay.{h,cpp}         GamePi20 panel driver, frames over DMA
    ├── ILI9486DMADisplay.{h,cpp}        MHS35 panel driver
    ├── DisplayConfig.h, InputConfig.h   pins and panel settings
    ├── GamePi20.h                       bridge: emulator <-> kernel
    ├── pico.h, PicoCompat.h             stand-ins, see below
    ├── stdshim/                         four C++ headers, see below
    ├── build-gamepi20/, build-mhs35/    per-target objects + image (gitignored)
    └── libs/{gamepi20,mhs35}/           per-target Circle .a stash (gitignored)
```

CMake never looks at `circle/`, so the two builds coexist. The Circle Makefile
reaches the shared sources by relative path, so nothing is duplicated and
`git fetch upstream` still merges.

### Build

The two panels need different Circle builds (RASPPI 1 vs 2, and different
sysconfig), but they coexist: each is built in its own directory against its own
stashed copy of the Circle libraries, so building one never disturbs the other.

```bash
# From the repository root, once per panel. Each rebuilds Circle for its chip
# and copies the resulting .a files into software/infones/circle/libs/<panel>/.
./configure-gamepi20.sh          # RP Zero, ST7789   -> libs/gamepi20/
./configure-mhs35.sh             # Pi 2/3, ILI9486   -> libs/mhs35/

cd software/infones/circle
make                             # -> build-gamepi20/kernel.img
make MHS35=1                     # -> build-mhs35/kernel7.img
```

**Once both `libs/` stashes exist, switching panels needs no reconfigure and no
clean** - just the other `make` line. This works because Circle's *headers* are
config-independent (the chip difference is `-D` flags and `-mcpu`); only the
compiled `.a` libraries differ, and those are stashed per panel. The dispatcher
Makefile passes `RASPPI` on the sub-make command line, which overrides whatever
the submodule's `Config.mk` currently says, so the app objects are built for the
right chip regardless of how Circle was last configured. `circle.ld` is tracked
and config-independent, so both link against the live one.

`infones.mk` runs inside the build directory and finds the sources one and two
levels up via `VPATH`, flattening the port layer and the shared core into that
one directory. `make clean` removes the selected target's build dir;
`make clean-all` removes both.

**Why the configure scripts `makeall clean` first:** a bare `./configure -r N`
does not invalidate the existing objects - Make cannot see that `RASPPI` or the
sysconfig flags changed - so an incremental `makeall` silently keeps the
previous target's objects and you stash the wrong libraries (identical `.a` for
both panels is the tell). The scripts clean the Circle tree and every linked
addon before rebuilding.

SD card: `bootcode.bin`, `start.elf`, `fixup.dat` (from `make` in
`circle/boot`), `config.txt` (copy `boot/config.txt` from this repo, **not**
`circle/boot/config32.txt` — it is that file plus the pinned core clock),
`cmdline.txt`, `kernel.img` (from `build-gamepi20/`; the MHS35's `kernel7.img`
is in `build-mhs35/`), and the games in a `nes/` directory.

`config.txt` also pins the core clock (`core_freq=250`, `core_freq_min=250`,
above the `[model]` markers) so the SPI rate derived from it stays put. See the
display notes.

**Hold Up while powering on** to boot into USB mass storage mode instead of the
emulator - see [USB transfer mode](#usb-transfer-mode).

### Four things the core needs that it does not advertise

Each of these fails in a way that does not point at its cause:

- **`<pico.h>` is included directly** by `InfoNES.cpp`, `K6502.cpp` and
  `InfoNES_Mapper.cpp`, for `__not_in_flash_func()`. The local `pico.h` takes
  that name on the include path and defines the pico macros away. It also has
  to supply `<stdint.h>`, which the real one pulls in — without it `uint16_t`
  is undeclared and the errors point at `makeTag` instead.
- **The 137 mappers are `#include`d into `InfoNES_Mapper.cpp`**, so they are
  not separate translation units. Listing them as objects gives a wall of
  `'BYTE' does not name a type`.
- **`<cstddef>`, `<cstdio>`, `<tuple>` and `<algorithm>`** are included, but
  only `std::min` and `std::max` are ever used. Circle builds with
  `-nostdinc++`; raising `STDLIB_SUPPORT` to 3 works but links all of libstdc++
  and then wants `abort`, `getenv`, `printf` and RTTI. `stdshim/` supplies the
  four headers instead, and Circle stays at its default level.
- **`NesPalette` belongs to the platform layer**, not the core. It is in
  `InfoNES_System_Circle.cpp`.

### The palette is big endian RGB565

Carried over from the pico build, and **that is why this port sets
`ST7789_SWAP_COLOR_BYTES` to TRUE where circle-arcade sets it FALSE** — that
project's LMI assets are plain RGB565.

Read as plain RGB565 the palette is wrong in a specific way: red and blue
exchange, so white stays white while sky blue turns beige. Checked against the
real 2C02 colours, entry 0x21 comes out (255, 230, 238) read straight and
(57, 190, 255) read byte swapped, against a true (63, 191, 255).

The pico build masks each entry with 32767. That is dropped here: measured
against the real palette it roughly doubles the error.

### Video path

The core is scanline based. `InfoNES_PreDrawLine(line)` points its line buffer
at row `line` of a full 256x240 frame, so the frame accumulates with no copying,
and `InfoNES_LoadFrame()` hands the whole thing over at once.

That is deliberately simpler than the pico build's ping-ponged scanline DMA,
which exists because an RP2350 has 264 KB of RAM. A Pi has 512 MB, and
`ST7789DMADisplay::SetArea` already returns while the frame is still going out,
so the next frame is emulated during the transfer either way.

#### Full width, and the frame rate it costs

The picture fills the panel: `NES_FILL_WIDTH` is 1. That is the more faithful
image rather than a stretch - NES pixels are not square, and on a 4:3 set
256x240 is displayed as 320x240 - and 256 to 320 is exactly 4:5, so every fourth
pixel doubles and nothing else shifts. The scale uses a precomputed
source-column table, the same approach as nesemu (`spi_lcd.c`, `scaleX[]`).

It costs bandwidth. Against the 16.64 ms budget of one frame:

| | frame time | |
|---|---|---|
| 320 px @ 62.5 MHz | 19.7 ms | every second frame - 30 Hz picture |
| 320 px @ 87.5 MHz (default) | 14.0 ms | every frame - 60 Hz picture |
| 320 px @ 100 MHz | 12.3 ms | every frame, but degrades the panel |

**The picture rate is set from `boot/config.txt`, not from a rebuild.** The bus
rate is `ST7789_CLOCK_DIVISOR` (4) into the core clock as measured once at
boot, so `core_freq` is the only knob:

| `core_freq` | bus | picture |
|---|---|---|
| 250 | 62.5 MHz | 30 Hz, gentler on the battery |
| 350 (shipped) | 87.5 MHz | 60 Hz |

Boot holding Up for USB transfer mode, edit the line, power cycle. No toolchain
involved. `ST7789_CLOCK_CEILING` caps the result at 90 MHz whatever `core_freq`
says, because an unpinned core caught boosting at boot would divide to exactly
the 100 MHz that degrades this panel.

The derivation is `CST7789DMADisplay::TargetClock()`, which reads the core
**once** and caches it — the first call is the display's own constructor
argument, before anything has had a chance to load the core and move it. A
target that drifted with the core is precisely what `SetTargetClock()` exists
to correct for, so re-reading would cancel the whole arrangement out.

**The display rate looks after itself.** `InfoNES_LoadFrame()` drops a frame if
the previous one is still going out, rather than waiting for the bus. Waiting
would stall the emulator and cost the game its speed and its audio pitch;
dropping only costs smoothness. So the picture runs as fast as the bus allows
and the game always runs at the right speed.

That matters because **the core clock does not stay put on its own**. It is
roughly 250 MHz idle and 400 under load, and Circle measures it once at init,
computes the SPI divisor and never looks again - so an uncontrolled core takes
the bus rate with it. At divisor 4 that is 62.5 MHz at core 250 and 100 MHz at
core 400, and 100 degrades this panel until the core drops back.

Two things keep it in hand, and either would do on its own:

- **`config.txt` pins the core**, and `boot/config.txt` in this repo is the
  copy to use — it has `core_freq`/`core_freq_min` already in the right place.
  **These must sit above the `[pi4]`/`[cm4]` markers.**
  Anything after a `[model]` filter applies only to that model, so a `core_freq`
  at the end of the file is silently ignored on a Zero - which is exactly what
  happened for several rounds here, and is why an earlier version of this note
  wrongly claimed the firmware ignores `core_freq` altogether. It does not; it
  was in the wrong section.
- **`CST7789DMADisplay::SetTargetClock()` re-aims the bus** once a second from
  `CKernel::WaitForNextFrame()`, holding it at `TargetClock()` whatever
  the core is doing. Re-requesting the rate is not enough by itself:
  `CSPIMasterDMA` divides by the core rate it captured at construction, equally
  stale, so the request is scaled by how far the core has moved since. With the
  core pinned this is a no-op; it is the belt to config.txt's braces, and it
  covers the case where the pin is ever lost.

The menu's status line shows the current core clock (which still moves) and the
held bus rate.

##### The bug that made all of this look like a clock problem

`InfoNES_System_Circle.cpp` did not include `DisplayConfig.h`, so
`NES_FILL_WIDTH` was undefined there - and an undefined name in `#if` is
silently 0. The scaling was compiled out and the 256 wide buffer was sent, while
`kernel.cpp`, which does include the config, set a 320 wide window. `SetArea`
then read 153,600 bytes out of a 122,880 byte buffer, past its end and with
every row offset by 64 pixels.

That garbling was blamed on the SPI clock, and 87.5, 100 and 125 MHz were each
condemned on the strength of it. Once the include was added, 100 MHz ran fine.
**`-Wundef` would have caught this** and is worth adding to the build.

`NES_FIRST_SCANLINE=0` and `NES_LAST_SCANLINE=239` are set in the Makefile;
they are the only two of the pico build's compile definitions that reach
`InfoNES.cpp` itself.

### Display

ST7789VW, 240x320 native, driven as 320x240 landscape. `ST7789DMADisplay` sends
frames over DMA rather than the polled writes Circle's own `CST7789Display`
uses. Three things about Circle's DMA SPI that the headers do not make obvious:

- `StartWriteRead` asserts `nCount <= 0xFFFF`, but a frame is bigger, so it
  goes out in chunks of 61,440 chained through the completion routine.
- It also asserts a non-null read buffer. Not waste: with no RX DMA the receive
  FIFO is never drained and the controller stalls.
- Chip select is driven by hand so it can stay low across every chunk of one
  frame; letting the peripheral toggle CE0 would break the RAMWR stream at each
  chunk boundary.

The panel is mounted upside down; MADCTL `0xB0` turns the picture around in
hardware at no cost. `ST7789_TEST_PATTERN` in `DisplayConfig.h` draws bars,
a border and corner markers and stops — the quickest way to separate wiring,
orientation and colour order from emulator problems.

### Input

The board's buttons on GPIO, sampled once per frame in `CKernel::ReadPad()` and
handed over by `InfoNES_PadState()`. Active low with internal pull-ups; no
debounce needed at that rate. The map is the table at the top of `kernel.cpp`
and is the only place any of this lives.

| Board button | BCM | NES |
|---|---|---|
| A | 23 | **B** |
| B | 4 | **A** |
| X | 22 | B |
| Y | 17 | A |
| Up / Down / Left / Right | 12 / 20 / 21 / 13 | D-pad |
| SELECT / START | 16 / 26 | Select / Start; together, quit to the ROM menu |
| TL / TR | 5 / 6 | volume, not the pad — see below |

**A and B are crossed on purpose.** The board's silkscreen does not follow the
convention NES games expect, where A is the primary action and falls under the
thumb on the right; mapped literally it plays wrong. Swapping the two lines
back gives the literal mapping.

X and Y are not spare in any useful sense — they duplicate A and B. If
something better comes up (a reset combo, an on-screen indicator) they are the
buttons to take.

**TL and TR work the volume**, not the pad: TL down, TR up, both together to
mute and unmute. Nothing is lost by taking them, as SELECT and START both have
buttons of their own.

A step is taken when a button is **released**, not pressed. Two buttons are
never pressed at quite the same moment, so acting on the press would step the
volume for whichever arrived first every single time the mute chord was used.
Waiting for the release lets the chord be recognised first and the step
suppressed. The cost is that the change lands on the release, which nobody can
perceive for a volume control and would be wrong for anything twitchy.

#### USB gamepad (optional, alongside the GPIO buttons)

A USB gamepad works **in addition to** the GPIO buttons on the GamePi20, gated by
`USB_GAMEPAD` in `InputConfig.h` (default on; set 0 to leave the USB host stack
out entirely). `ReadPad()` is one function that ORs the two sources - GPIO
buttons and pad - and merges their L/R volume signals, so either can drive the
game. Hot-plug works (`UpdatePlugAndPlay` every frame, as on the MHS35). The pad
decode is the same "SimpleGamePad" bit layout the MHS35 uses (see
[the MHS35 input section](#the-mhs35--pi-3b-variant)); a *different* pad model
may need its bits read off with a menu readout.

**The one constraint is the Zero's single USB OTG port: host (a pad) or device
(the mass-storage gadget), never both.** It is resolved by latching the choice
once at boot. `Initialize()` sets `m_bUSBGadgetBoot = UpHeldAtBoot()` and only
brings the USB host up (`m_bUSBHostActive`) when Up is *not* held; `Run()` uses
that latch to enter [USB transfer mode](#usb-transfer-mode) or the emulator.
`PollGamePad()` no-ops unless `m_bUSBHostActive`, so gadget mode - which calls
`ReadPad()` to catch START - never touches the uninitialised host and cleanly
sees GPIO only. `m_USBHCI` is still *constructed* in gadget mode (it is a
member), but never `Initialize()`d, so it does not claim the controller; gadget
mode is confirmed to still work with it present.

The MHS35 has no GPIO buttons, so there `USB_GAMEPAD` is the only input and a
failed host is fatal; on the GamePi20 a failed host is not fatal - the buttons
carry on.

### Sound

This section is the PWM jack path, used undocked. When docked (HDMI connected at
boot) audio routes to HDMI instead - see [HDMI audio](#hdmi-audio-docked).

PWM on GPIO 18, mono, 22050 Hz (`pAPU_QUALITY` is 2 in `InfoNES_pAPU.h`). The
APU produces 8 bit unsigned, which Circle takes directly as
`SoundFormatUnsigned8`, so nothing is converted. The five channels - two pulse,
triangle, noise, DPCM - are averaged, as the reference ports do.

Volume is a percentage applied while mixing: the channels are summed and
scaled by `volume / 500`, so **50 is unity** — the plain average the reference
ports use. 100 is twice that and clips the loudest passages. A single NES
channel only reaches a fifth of full scale, which is why unity is quiet to
begin with. Muting is separate state, so the level survives it; `GetVolume()`
returns 0 while muted and nothing downstream knows.

`VOLUME_DEFAULT` is **15**, well below unity: the board drives a small speaker
straight off the PWM pin, and TL/TR step up from there. Starting low costs a
couple of presses; starting too loud cannot be taken back.

`CPWMSoundBaseDevice` with the queue API: `AllocateQueue`, `SetWriteFormat`,
`Start`, then `Write` per frame. 100 ms of queue. Anything that does not fit is
dropped rather than waited for, so audio never holds up a frame.

**Two traps, either of which gives perfect silence with everything apparently
working:**

- `InfoNES_GetSoundBufferSize()` must return **room left**, not data queued.
  The APU clamps how much it generates to it
  (`InfoNES_pAPUHsync` -> `std::min(bufferLeft, n)`), so returning Circle's
  `GetQueueFramesAvail()` - which is frames *waiting to be sent*, despite the
  name - deadlocks: an empty queue reads as no room, so nothing is generated,
  so the queue stays empty. Use
  `GetQueueSizeFrames() - GetQueueFramesAvail()`.
- **`APU_Mute` starts at 1** (`InfoNES.cpp:261`) and the platform layer owns
  clearing it; the pico build does it in `main.cpp`. While set,
  `InfoNES_pAPUHsync()` zeroes all five wave buffers and `K6502_rw.h:386` drops
  APU register writes. `InfoNES_SoundOpen()` clears it here.

If sound ever goes quiet, the fastest split is a test tone straight to
`CKernel::SoundOpen`/`SoundWrite` before the emulator starts: audible means the
Circle half is fine and the emulator is not feeding it.

### Frame pacing

The menu's status line reports the frame rate the **last game** achieved,
snapshotted when the menu opens - the menu is paced by the same code, so a live
reading would just measure the menu. Expect 60 or 61: the target is 60.0988 Hz
and counting whole frames in a one second window lands either side of it.

**This is the game (paced) rate, NOT the picture rate.** The counter increments
in `WaitForNextFrame`, which runs once per emulated frame unconditionally; the
actual present is separately skipped when the bus is still busy
(`GamePi20_DisplayBusy`). So the number confirms the emulation runs at the right
speed for its region (60 NTSC, 50 PAL) - it does not say how many frames reached
the panel. On a bandwidth-limited panel the picture can be half that while this
still reads 60/50 (see the MHS35 Speed note). A true picture-rate readout would
need a second counter incremented only on an actual present.

InfoNES has no PAL support at all, so the core always runs 262 scanlines at the
NTSC rate. The platform layer corrects most of what that costs a PAL ROM — see
[Region](#region-ntsc-and-pal) below.

`InfoNES_LoadFrame()` presents and then waits, in that order - the frame is
going out over DMA during the wait, so the transfer costs nothing extra while
it fits in the period.

The period is 16639 us, NTSC's 60.0988 Hz, not the flat 16666 the pico build
uses. The deadline is carried forward rather than set from whenever the wait
ended, which is what that build does and what makes it drift. A frame that
overruns writes the lost time off instead of making it up: catching up means
sprinting through the frames after it, which looks worse than one late frame.

### Region (NTSC and PAL)

A PAL game on NTSC timing expects 50 frames a second and gets 60.1, so it plays
about 20% fast with the music pitched up to match. Two constants in the
platform layer fix that, and the shared core is not touched:

- **Frame period 19997 µs** instead of 16639 (50.007 Hz against 60.0988).
  `GamePi20_SetFramePeriod()`, set from `InfoNES_ReadRom()`.
- **Sound device opened at 18347 Hz** instead of 22050.

The second one is not optional and is not obvious. The APU's output per second
is tied to the frame rate — it generates a fixed number of samples per scanline
(`ApuQual[]` in `InfoNES_pAPU.cpp`, 22050/60/262 of them) — so pacing at 50 Hz
produces five sixths as many samples a second. Left at 22050 that is a
permanent underrun, breaking up fifty times a second. Opening at five sixths of
the rate balances it *and* fixes the pitch in the same stroke: samples computed
for 22050 Hz played at 18347 come out a factor 0.83207 lower, against the
0.83208 a PAL game wants. One change, both problems.

`CKernel::SoundOpen()` rebuilds the device when the rate changes, since
`CPWMSoundBaseDevice` takes its rate at construction and going from an NTSC
game to a PAL one changes it.

**A happy accident:** the APU frame counter ticks per scanline, so slowing to
50 Hz puts it at 240 × 50/60 = 200 Hz, which is the real PAL rate. Envelopes
and sweeps come right for free.

**What is still wrong.** A PAL machine has 312 scanlines and correspondingly
more vblank; this still has 262. Games that do heavy work in vblank, or time
raster effects to the longer frame, can still misbehave. Fixing that means real
PAL support in the core, which would cost the untouched-upstream property.

**Detection is deliberately half-blind.** `NesRegion.h` believes only a NES 2.0
header — byte 7 bits 2–3 == 2, then byte 12 bits 0–1, where 1 is PAL. iNES
1.0's PAL bit at byte 9 bit 0 is ignored, because practically every dump leaves
it clear whatever the game is, so reading it would mislabel PAL ROMs as NTSC
far more often than it helped. An undetected PAL ROM behaves exactly as it did
before, which is the safe way to be wrong.

`NesRegion.h` is the single copy of that bit twiddling, used by both the
emulator side and the ROM menu, so the letter shown in the list and the timing
actually used can never disagree about a file. It lives at the top of
`software/infones/` rather than in `circle/`, because **the pico-sdk port uses
it too** — Circle's `-I $(INFONES)` already reached it there, so no include
changed when it moved.

To check a ROM by hand: `xxd -l 16 game.nes`, then read bytes 7 and 12.

### The region column in the ROM menu

Each row is prefixed with one letter, read from the file's header once during
`Scan()` — sixteen bytes per file, never while drawing:

| | |
|---|---|
| `N` | NTSC |
| `P` | PAL — paced at 50 Hz, see above |
| `M` | multi-region |
| `D` | Dendy |
| `?` | iNES 1.0 header: **not known** |

**`?` rather than `N` for an unknown region, and that distinction is the whole
point of the column.** Most dumps in the wild are iNES 1.0, so calling them
NTSC would put a confident letter on exactly the case worth seeing — a PAL game
whose header never admitted to it, which will run 20% fast with nothing on
screen to explain why. `?` says "this one is on its own".

### Tearing the sound device down

`CPWMSoundBaseDevice::Cancel()` only *requests* the stop — the header says it
"takes effect after a short delay" — and the destructor does not wait. Deleting
straight after the Cancel tears the DMA buffers down underneath a transfer that
is still running, and the machine hangs.

`CKernel::SoundClose()` now spins on `IsActive()` first, bounded at 100 ms so a
device that never goes idle costs a moment's silence rather than the whole
machine.

This was latent for a long time because nothing called `SoundClose()` during
play. It only became reachable when PAL pacing arrived, since switching between
an NTSC and a PAL ROM is the one path that has to reopen the device at a
different rate — so the symptom was "loading a ROM fails, but only if the
previous game was from the other region".

### ROM menu

`RomMenu.{h,cpp}`. Lists the `.nes` files in `/nes` on the card, Up and Down to
move, A or START to launch, SELECT + START to quit back to it.

Drawn with `C2DGraphics`, which comes free: `ST7789DMADisplay` is a `CDisplay`,
so `C2DGraphics` attaches straight to it and brings `DrawText` and Circle's
built-in fonts along. No font assets, nothing extra on the card. The menu uses
the whole 320x240; the emulator keeps handing its 256x240 frame to the display
directly, and the two never draw at once.

**The loop belongs to InfoNES, not to the kernel.** `InfoNES_Main()` runs
`InfoNES_Menu()` then `InfoNES_Cycle()`, over and over; `PAD_SYS_QUIT` in
`InfoNES_PadState()` unwinds out of the cycle (`InfoNES.cpp:864`, checked once
a scanline) and lands back in the menu. So the ROM picker *is*
`InfoNES_Menu()`, and `InfoNES_Load()` - which releases the old ROM, reads the
new one and resets - is all the teardown a game change needs. An earlier
version drove this from `CKernel::Run()` instead, which meant quitting would
have restarted the same ROM.

The menu blacks out the whole panel before returning. That matters when
`NES_FILL_WIDTH` is 0 and the emulator only writes the 256 wide strip in the
middle - the menu's background would otherwise stay in the bars either side for
the whole game.

Presses are edge-detected against a snapshot taken when the menu opens: at
60 Hz a held button runs through the list in well under a second, and the quit
chord means SELECT and START are usually still down on the way in.

### Underruns must pad with the level we output

The mix is offset so that **silence is 128, not 0**:

```c
int nValue = 128 + (nSum * nVolume) / 500;
```

This is not cosmetic. The APU's silence is 0, which is 0% PWM duty - the bottom
rail. Circle pads an underrun with its null frame, and for PWM that is half
scale (`CSoundBaseDevice` fills it with `m_nRangeMax / 2`, and the hardware
format is `SoundFormatUnsigned32` with range 0..m_nRange-1). With silence at 0,
every underrun stepped the output half of full scale and back - a click, sixty
times a second, heard as a steady chug under otherwise correct music.

Two things about that symptom are worth remembering, because they misdirect:

- **Muting made it no better.** Muting drives the samples to 0, the value
  *furthest* from the null frame, so it made each step larger. That ruled out
  the sample data as the source and sent the search towards electrical coupling
  from the display's SPI bursts, which was wrong.
- **circle-arcade does not have the problem**, with the same board, the same
  GPIO 18 and the same three PWM options. It uses `CPWMSoundDevice` for one-shot
  buffers, so it is never streaming and never underruns. The difference is the
  class, not the configuration - which is what finally pointed at the null
  frame.

Centring costs half the dynamic range; the divisor of 500 rather than 250 keeps
volume 50 at the level the reference ports produce, and the volume control makes
the rest back. Muting is now genuinely silent, since 128 is exactly the null
level.

`SKIP_DISPLAY` in `DisplayConfig.h` remains from that search: it runs the
emulator and its sound but never sends a frame, which separates anything
audible into "follows the display" and "does not".

### USB transfer mode

Holding **Up at power-on** boots into USB mass storage instead of the emulator:
the SD card appears as a drive on an attached PC. `CKernel::UpHeldAtBoot()`
reads the pin once after the pull-ups settle - latched into `m_bUSBGadgetBoot`
in `Initialize()` so the USB host is left alone (see
[USB gamepad](#usb-gamepad-optional-alongside-the-gpio-buttons)) - and `Run()`
hands to `RunUSBGadget()`.

Deliberately stateless - nothing is written and no flag survives a boot, so a
plain power cycle is always an emulator again and the device cannot be stranded
in transfer mode. The file system is never mounted in this mode either, so the
two sides never hold the same FAT.

Three things Circle's gadget support requires, each of which failed silently
when missing:

- **A valid USB vendor ID.** Circle ships `USB_GADGET_VENDOR_ID` as `0x0000`,
  which `CDWUSBGadget::Initialize()` rejects outright, so a gadget with the
  default never starts. `USB_GADGET_VID`/`_PID` in `InputConfig.h` pass
  `0x1209:0x0001` (pid.codes, the open-source VID) explicitly.
- **The gadget must never be destroyed** - `~CUSBMSDGadget()` is `assert(0)`.
  It is heap allocated and leaked on purpose; the only way out is a reboot.
- **Wait for the async frame before touching USB.** `SetArea` returns while the
  DMA is still running, so halting or reconfiguring mid-transfer leaves half a
  screen - which is what a failed gadget start looked like before the wait was
  added.

`CUSBMSDGadget::Update()` does the actual block I/O rather than just pumping
state, so it cannot be called from the 16 ms game loop - which is the other
reason this is a separate boot mode rather than something offered mid-game.

Links `lib/usb/gadget/libusbgadget.a` and `lib/usb/libusb.a`. `MachineModelZeroW`
is on the gadget-capable whitelist in `dwusbgadget.cpp`.

### Battery backed SRAM

Carts that declare a battery (`ROM_SRAM`, from the iNES header) keep their 8 KB
at `0x6000-0x7fff` in `<game>.sav` next to the ROM in `/nes`. All of it is in
`InfoNES_System_Circle.cpp`; no new files, so the Makefile is untouched.

This is the cart's own battery, **not a save state**. Zelda and Final Fantasy
keep their slots; a passwords game still uses passwords.

Loaded in `InfoNES_Menu()` *after* `InfoNES_Load()`, which is the only correct
point: `InfoNES_ReadRom()` zeroes SRAM and `InfoNES_Reset()` is what sets
`ROM_SRAM`, so neither is known before it returns.

**Flushed every 300 frames, not on quit.** The device is switched off mid-game
far more often than it is quit to the menu, so a quit-only flush would lose
most saves. Five seconds bounds the loss.

**The trigger is a memcmp against a shadow copy, not `SRAMwritten`.** That flag
is set by *any* write to the region, and plenty of games use the area as
scratch work RAM and set it every frame — flushing on it would rewrite an
identical 8 KB forever. Comparing against what is already on the card costs a
few microseconds at 0.2 Hz and writes only on a real change.

**Written to a `.tmp` and swapped in, never over the `.sav` in place.** The
flush is periodic and unannounced, so the machine is most likely to be switched
off during exactly this. Writing in place means truncating a good save and then
taking milliseconds to replace it — power off in between and everything is
gone. Building beside it makes the worst case a throwaway `.tmp` and a `.sav`
a few seconds stale.

The swap is `f_unlink` then `f_rename` (FatFs will not rename onto an existing
name), so there is still an instant with no `.sav`. It is metadata rather than
8 KB of data — microseconds against milliseconds — and `LoadSRAM()` falls back
to the `.tmp` to cover it. A file of the wrong length from either name is
rejected rather than half loaded.

The flush sits between the frame present and `GamePi20_WaitForNextFrame()`, so
it comes out of the slack already in the frame rather than adding to it, and
EMMC is a different peripheral from the panel's SPI so it does not disturb the
transfer in flight.

### The MHS35 / Pi 3B variant

The same Circle port also builds for a **goodtft MHS35 (ILI9486, 480x320) on a
Raspberry Pi 2B/3B**, selected at build time. It is a second panel and board
sharing everything above; only the display driver, the scaling, and the input
differ. Verified on a Pi 3B: menu, game video and gamepad all working.

```bash
./configure-mhs35.sh              # from the repo root, once (RASPPI=2 + stash)
cd software/infones/circle
make MHS35=1                       # -DPANEL_MHS35 -> build-mhs35/kernel7.img
```

`configure-mhs35.sh` builds Circle `RASPPI=2` and stashes its libraries under
`libs/mhs35/` (see the Build section above for how the two panels coexist).
`RASPPI=2` boots on both Pi 2B and Pi 3B (shared peripheral base) and produces
`kernel7.img`, which the firmware auto-selects. It configures Circle **without**
the Zero-only `*_ON_ZERO` PWM audio symbols, so audio routes to the Pi's real
jack; see Sound below. SD card: MBR + FAT32 (a GPT
card leaves a Pi 3B dead at power-on), the Circle boot files, `config.txt`
(a `config32.txt` with **`core_freq=250` + `core_freq_min=250` added above the
`[pi4]`/`[cm4]` markers** — the SPI rate is a divisor of the core clock, so
pinning the core keeps it stable; see Speed below), `kernel7.img`, and
`/nes/*.nes`.

**Panel selection.** `DisplayConfig.h` branches on `PANEL_MHS35` and defines a
`CPanelDisplay` typedef — `CILI9486DMADisplay` or `CST7789DMADisplay`, same
constructor signature, both `CDisplay` subclasses — so the kernel treats them
alike. The Makefile compiles only the selected driver. The historical `ST7789_*`
config names are reused for whichever panel is built.

**The ILI9486 needs a 16-bit register interface (`regwidth = 16`) — the one
non-obvious thing.** Every command and parameter goes out as a 16-bit word
(`0x00` high byte, value low byte), matching the goodtft `mhs35` overlay
(`dmesg`: `regwidth = 16`) and Linux fbtft's `write_reg16_bus8`. Sending 8-bit
commands leaves the controller latching half a word each time and it desyncs
forever, staying **dead white with no other symptom**. `ST7789` is a true 8-bit
controller, so this is ILI9486-specific and cost a long diagnostic session
(register dumps to SD all read correct) before the Linux driver revealed it.
`CILI9486DMADisplay` does the 16-bit framing in `Command`/`Data`; the DMA pixel
path (RGB565, chunked, hand-CS) is identical to `ST7789DMADisplay`. Other
confirmed facts: SPI **mode 0**, hardware **CE0**, LCD has **no MISO** (touch is
on CE1), backlight hardwired on, MADCTL **0xE8** (landscape, rotate-270).

**Scaling.** The NES 256x240 frame is nearest-neighbour scaled to fill 480x320
in both axes (`ScaleFrame` in `InfoNES_System_Circle.cpp`, now with a row table
as well as a column table; on the GamePi20 the row table is the identity and it
is the old width-only behaviour). It fills the panel, slightly wide (panel 3:2,
NES 4:3), the same trade the GamePi20 makes.

**Input is a USB gamepad**, not GPIO buttons (`ReadPad` branches on
`PANEL_MHS35`). The HCI + discovery + hat/axis normalisation are lifted from
`circle-arcade`, which uses the same pad. That pad is a **"SimpleGamePad"**
whose bits do NOT follow Circle's semantic button names — read off the hardware:

| X | A | B | Y | L | R | Select | Start |
|---|---|---|---|---|---|---|---|
| 0x01 | 0x02 | 0x04 | 0x08 | 0x10 | 0x20 | 0x100 | 0x200 |

Circle's `GamePadButtonA` is `0x200`, which is actually this pad's **Start** —
mapping by name sent Start to NES A. NES A←A, B←B, Select←Select, Start←Start;
d-pad via the normalised `GamePadButtonUp/Down/Left/Right`. L/R work the volume
(see Sound); X/Y are free.

The pad is **hot-pluggable**: `PollGamePad` runs `UpdatePlugAndPlay` every frame
(cheap - `InfoNES_PadState` is once a frame, in vblank), so an unplug fires
`GamePadRemovedHandler` (clears `m_pGamePad`; `ReadPad` then returns 0, no stuck
buttons) and a re-plug is re-detected. Discovery scans `upad1..upad4` rather
than assuming index 1, since a re-plugged pad can come back on a higher slot.

**USB transfer mode is compiled out** (`#ifndef PANEL_MHS35`): the Pi 2B/3B USB
is host-only behind the LAN9514 hub and cannot be a gadget at all.

**Sound** goes to the Pi's 3.5mm jack. `CPWMSoundBaseDevice` picks the analog
audio pins (GPIO 40/41, via Circle's virtual `GPIOPinAudioLeft/Right`)
automatically on a Pi 3 when the `*_ON_ZERO` symbols are absent — so it works
with no pin config, just `SOUND_ENABLED 1`. The whole InfoNES→queue→PWM path is
the same code the GamePi20 uses. The one board difference: the jack is
**stereo**, so `SoundOpen` sets 2 channels and `SoundWrite` duplicates each mono
NES sample to L+R (`#ifdef PANEL_MHS35`); writing 1 channel left the right side
undriven, heard as noise. The **L/R shoulders work the volume** (L down, R up,
both together mute/unmute) — the same `UpdateVolume` state machine the GamePi20
uses on its TL/TR, now taking the two button states as parameters so the GPIO
and gamepad paths share it. Starts at `VOLUME_DEFAULT` (15, low) and is not
persisted across reboots.

**Speed.** The SPI bus requests 100 MHz — `CILI9486DMADisplay`'s `SPI_CLOCK_HZ`,
held by `SetTargetClock` (re-aimed once a second against the current core,
mirroring the ST7789 path) with a 120 MHz hard ceiling. At the pinned
`core_freq=250` the divisor is ÷2, so the **actual bus is ~125 MHz** - the menu
prints 100 (the request), the wire runs 125 (250 ÷ 2). **Pin the core**
(config.txt): unpinned, a boost to ~400 would double the rate between re-aims.

**~125 MHz is this panel's real safe ceiling, NOT the 133 Linux reports.**
`core_freq=266` (÷2 = 133 MHz actual) was tried and **white-screened** - the
init commands corrupt at that rate on this wiring, whatever `fbtft` claims. 125
works, 133 does not; treat anything above 125 as unsafe here. (An absolute
request would also be dangerous: at core 250, requesting 133 divides to 1 =
250 MHz. If SPI_CLOCK_HZ is ever raised, make it divisor-derived like the ST7789
path so a wrong core can only slow it, not overspeed it.)

**Picture rate is not the FPS the menu shows** (see Frame pacing - that is the
game/paced rate). The picture rate is how many frames clear the bus: a full
480x320 is 307 KB, ~19.7 ms at 125 MHz. Against NTSC's 16.6 ms budget that
overruns -> every other frame -> **~30 Hz picture** (game still 60). Against
PAL's 20 ms budget it fits -> **~50 Hz picture**. So on the MHS35, PAL is
full-rate and full-fill-correct (see aspect note); NTSC is the half-rate,
stretched one.

**`mhs35probe/`** is a standalone throwaway bring-up tool (its own Makefile,
shares nothing but the driver). It went through register-dump diagnostics, a
polled colour-bar test, and a DMA/landscape/scaling test; its final state drives
`CILI9486DMADisplay` directly. Handy for isolating a panel problem from the
emulator.

### Simultaneous HDMI output (both boards, video)

The emulator drives **HDMI at 640x480 at the same time as the SPI panel** -
handheld panel plus a docked-TV view - on both the MHS35/Pi 3B and the
GamePi20/Pi Zero. Verified on hardware. Gated by `HDMI_OUTPUT` in
DisplayConfig.h (1 for both panels now). Docked play (a monitor connected at
boot) also switches the GamePi20's panel off and routes NTSC audio over HDMI -
see [Docked mode](#docked-mode-hdmi-only) and
[HDMI audio](#hdmi-audio-docked) below.

**Independent hardware, no contention.** HDMI is the VideoCore's framebuffer
(`CBcmFrameBuffer`), scanned out by the GPU on its own; the SPI panel is
Circle's DMA. So both run at once, and HDMI has **none of the SPI bandwidth
wall** - it shows the full 60 Hz (NTSC) / 50 Hz (PAL) while the SPI panel keeps
its bandwidth-limited rate, both from the one emulation.

**How it is wired:**
- `CKernel::PresentHDMI(pSrc, srcW, srcH)` nearest-neighbour scales any RGB565
  source to fill the 640x480 framebuffer, and **byte-swaps each pixel**: the NES
  palette and the C2DGraphics buffer are big-endian RGB565 (for the RGB565_BE
  panel), the framebuffer is native RGB565. Source tables are recomputed only
  when the source size changes, so the game path stays free.
- The **game** calls it with the raw 256x240 frame from `InfoNES_LoadFrame`
  (`GamePi20_PresentHDMI`), every frame.
- The **menu** reaches HDMI too: `CRomMenu::PushDisplay()` does the panel
  `UpdateDisplay()` then mirrors the C2DGraphics off-screen buffer
  (`GetBuffer()`, panel size) to HDMI. All three menu update points call it, so
  every menu state shows on both.
- **Detection is by EDID, not by framebuffer init.** `HdmiConnected()` reads
  EDID block 0 over the VideoCore mailbox (`PROPTAG_GET_EDID_BLOCK`); only a
  real display answers `EDID_STATUS_SUCCESS`. **`CBcmFrameBuffer::Initialize()`
  must NOT be used as the test** - the firmware allocates a framebuffer at a
  default mode whether or not anything is plugged in, so it succeeds with no
  monitor, and keying the panel-off on that darkened the handheld screen. The
  framebuffer is created only when EDID says a monitor is there; otherwise
  `m_pHDMI` is 0 and every HDMI call is a no-op. Read once at boot, so this is a
  "connect before power-on" output, not hotplug. (`config.txt` here has no
  `hdmi_force_hotplug`, so the probe is honest.)

**Notes / caveats:**
- Colours are byte-swapped as above; if HDMI colour ever looks wrong the swap or
  the framebuffer's RGB-vs-BGR order is the first thing to check.
- The menu mirror assumes the C2DGraphics buffer row stride equals its width; if
  the menu is ever skewed on HDMI, use the real stride.
- 640x480 fill is correct 4:3 by the CRT convention; the aspect note below still
  applies to the *panel*, not HDMI (HDMI has the bandwidth to be correct).
- **Pi Zero is single-core** (ARM11) with no offload, yet runs the game at speed
  with HDMI + panel at 640x480 - confirmed. When docked it does not even pay the
  panel cost: its backlight is GPIO, so the GamePi20 switches the panel off (see
  Docked mode). The MHS35's backlight is hardwired on, so it keeps both.

### Docked mode (HDMI-only)

When a monitor is connected at boot, the port treats the device as *docked* and
runs one display at a time rather than two - the panel is redundant with a TV in
front of you. This is per board, via `TFT_OFF_WHEN_HDMI` in DisplayConfig.h:

- **GamePi20: 1.** The panel stops being fed and its backlight (a real GPIO) is
  switched off, so it goes genuinely dark. `GamePi20_PanelActive()` returns
  false; the game (`InfoNES_LoadFrame`) and the menu (`CRomMenu::PushDisplay`)
  skip **both** the 256->320 scale and the SPI transfer, saving the work rather
  than hiding it - ~0.5-1 ms/frame back on the single-core Zero.
- **MHS35: 0.** Its backlight is hardwired on, so a panel that stopped being fed
  would sit lit showing stale GRAM (reads as white). It keeps mirroring to both,
  which the Pi 3B's spare cores make nearly free.

The switch is decided once at boot from `HdmiConnected()` (EDID), so it is
dock-and-boot, not hotplug. Undocked, `m_bPanelActive` stays true and the
handheld path is byte-for-byte as before.

### HDMI audio (docked)

Docked audio goes out over HDMI instead of the PWM jack, on both boards and for
both regions. `CHDMISoundBaseDevice` is a `CSoundBaseDevice`, so it takes the
same queue API (`AllocateQueue`/`SetWriteFormat`/`Write`) the PWM path uses;
`m_pSound` is a base-class pointer that holds whichever device is open. The HDMI
device always runs at **44100** (HDMI needs a standard rate; the APU's 22050 and
~18347 are not), and the APU's samples are rate-converted up to it. The routing
decision is in `InfoNES_SoundOpen` (which knows the region) via
`GamePi20_HdmiActive()`, handing over the APU's effective input rate:

- **NTSC (22050):** exact 2:1, so each sample is written **twice** - correct
  pitch, no resampler. The doubling is in `SoundWrite` (two stereo frames per
  sample, mono duplicated to L/R since HDMI is stereo).
- **PAL (~18347):** a fractional 2.4037:1, done by a **streaming linear
  resampler** in `SoundWrite`. Stretching the ~18347/s stream over 44100/s in
  real time drops the pitch to 0.83 - exactly what the slow PWM clock gives PAL
  on the jack (see [Region](#region-ntsc-and-pal)), done in software because
  HDMI cannot be clocked slow. The resampler state (a 16.16 phase accumulator
  and the previous sample) carries across `SoundWrite` calls so interpolation is
  continuous across block boundaries.

`SoundBufferAvail` scales the free frames by `m_nResampleStep` (inputRate/44100
in 16.16, the frames-per-input reciprocal) for both regions, so the APU
generates the right number of input samples and does not over-generate and buzz.
Any tiny rate error cannot accumulate: the loop is closed - the APU generates
`min(room, n)` - so the queue level feeds back into how much is asked for
(measured drift is ~1 sample in 10 s for PAL).

Switching NTSC<->PAL while docked reopens the device (the input rate, stored in
`m_nSoundRate`, changes) through the existing bounded `SoundClose` (which waits
out `IsActive()` so the DMA is not torn down mid-transfer). Undocked, none of
this runs and the PWM path is unchanged.

**MHS35 note:** docked audio moves to HDMI even though the MHS35 keeps its panel
*and* its analog jack - a monitor with no speakers means silence there. Making
HDMI-audio GamePi20-only, or feeding both jack and HDMI, is a small change if it
ever matters.

### Not done yet

- **MHS35 aspect ratio.** Currently fills 480x320. This is really an *NTSC*
  problem, because NTSC and PAL differ in pixel aspect:
  - **PAL** pixels are wide (~1.39), so 256x240 is ~1.48 - almost exactly the
    panel's 3:2. Filling gives ~1.41, only ~1.4% off (invisible). And PAL runs
    at 50 Hz (20 ms budget), so the ~19.7 ms full-panel transfer at 125 MHz
    *fits* - PAL already gets full screen + correct aspect + 50 Hz. No change
    wanted.
  - **NTSC** pixels are near-square (~1.14, or 1.25 by the 4:3 convention), so
    filling stretches it ~12-23% too wide, and the 19.7 ms transfer overruns
    the 16.64 ms (60 Hz) budget -> ~30 Hz.
  So the fixes are NTSC-only. Two options:
  - **Pillar-box 400x300** (`NES_OUT_WIDTH/HEIGHT` in the MHS35 branch): correct
    4:3 *and* 60 Hz at the safe 125 MHz, with ~40 px side / 10 px top-bottom
    bars. Two-line change. (416x312 would fill more but needs ~128 MHz, above
    this panel's safe ceiling - 133 MHz white-screened.)
  - **Per-region aspect** (the nice one): the port already knows NTSC vs PAL, so
    fill the panel for PAL (correct, 50 Hz) and pillar-box to 4:3 for NTSC
    (correct, 60 Hz) - both regions correct automatically. Needs
    `NES_OUT_WIDTH/HEIGHT` to become runtime values chosen at ROM load rather
    than compile-time macros (they feed the scaler tables, the SetArea window
    and the offsets), so a bigger change than the two-liner.
  Cropping the NES to fill at correct aspect is out: on a *wider* panel that
  means cropping top/bottom (~27 rows), which clips status bars, and it does not
  help 60 Hz anyway (a filled panel always transfers the full 480x320).
- Save states (a full machine snapshot, as opposed to the cart battery above).
  The core has no interface for it: `A/X/Y/SP/F` are file-scope in `K6502.cpp`
  and not in `K6502.h`; `ROMBANK`/`PPUBANK`/`SRAMBANK` are raw pointers that
  have to be stored as offsets and re-derived; and each of the 137 mappers
  keeps private globals (`Map4_Regs`, `Map4_IRQ_Cnt`, …) with no common save
  hook, so it would have to be done per mapper. Mappers 0–4 cover most of the
  library. `ChrBuf` need not be saved — set `ChrBufUpdate = 0xFF` and let it
  regenerate.
- An on-screen volume indicator (X and Y are the only spare buttons).
- **Persisting the volume**, which currently resets to `VOLUME_DEFAULT` every
  boot. Designed but not written; the shape it should take:

  Kernel side, not the InfoNES platform layer — `CKernel` already owns both
  `m_nVolume` and the FATFS mount, so routing it through `GamePi20.h` would
  drag it across the bridge for nothing.

  Text `key=value` at `SD:/settings.txt`. `FF_USE_STRFUNC` is 1, so `f_printf`
  and `f_gets` are there and no parser is needed; the root of the card puts it
  beside `config.txt` for editing over USB transfer mode; and it extends to a
  last-played ROM or a brightness without a format change.

  **Flush lazily, not on change.** Holding TR from 0 to 100 is twenty steps in
  a few seconds. Mark dirty and write from the once-a-second branch already in
  `WaitForNextFrame()` (`m_nFramesThisSecond == 0`, where the clock is
  re-aimed), so it is at most one write a second and only after a real change.

  **No `.tmp` and rename, unlike the SRAM path** - deliberately. That protects
  8 KB of irreplaceable progress; this is twenty bytes recreated with two
  button presses, in a single sector, behind a one second window. Writing in
  place is right, and duplicating the crash-safe dance would be cargo cult.

  Load after the mount and before `SoundOpen()`, clamped to `VOLUME_MAX` so a
  hand-edited file cannot hand the mixer a silly number.

  Persist the volume but **not** the mute: booting silent with no on-screen
  indicator reads as broken hardware, and mute is one chord to restore.
