# A PicoCalc target: assessment

Written 2026-12-14. **Not started.** The question was whether to keep
developing the shapones fork (`chneeb/shapones`) on the ClockworkPi
PicoCalc, or to port this project to it with pico-snes as the hardware
reference. Re-check both repositories before acting on any of this: the
figures below are from that date.

## Recommendation

Port this project as a `PICOCALC` hardware target, and freeze the shapones
fork rather than delete it. The deciding reasons are mapper coverage and the
PSRAM bank cache the fork needs and this project does not. If the fork is
kept after all, merge upstream first: upstream merged a PicoCalc port of its
own in October 2026.

## The shapones fork as it stands

- **51 commits ahead** of `shapoco/shapones`, all in `samples/v3`; the last
  one is from 2026-09-23. Done there:
  - PAL detection and pacing from a NES 2.0 header;
  - the SD card leaving its 250 kHz identification clock (25 MHz now);
  - PSRAM at 75 MHz SPI;
  - Tetris (one-screen mirroring used a two-screen mask) and Bubble Bobble
    (every unrecognised write went to the mapper, which corrupts MMC1);
  - a data race in the PPU register read;
  - an offline host harness, `samples/hosttest`, which found the last two
    bugs in one sitting.
- **Open:**
  - Quad-SPI PSRAM, the largest speed-up left, is half-integrated on the
    `psram-qpi` branch.
  - Star Wars (NTSC) freezes at a different point each run. It does not
    reproduce in the harness; the leading suspect is the PSRAM PRG bank
    cache. Parked.
  - Save states: the core has them (`core/src/state.cpp`), but the PicoCalc
    build stubs the file functions out.
- **8 commits behind upstream.** Among them is a separate PicoCalc port
  (`samples/picocalc`, by another author, merged 2026-10-17): lines streamed
  to the panel without a frame buffer, ROMs up to 384 KB in RAM, launched
  from uf2loader. So there are now two PicoCalc ports of shapones, and the
  fork has merged neither direction.

## Comparison

| | shapones fork | InfoNES (this project) |
|---|---|---|
| Mappers | 0-4 | 137 |
| Large ROMs | in SRAM up to ~258 KB, beyond that PSRAM through a 12 x 8 KB bank cache | copied to flash, run from XIP, up to 1 MB |
| Save states | in the core, off on the PicoCalc | no (see below) |
| Battery saves | not in the PicoCalc build | `/SAVES/<rom>.sav` on the card |
| PAL | 50 Hz pacing | 50 Hz pacing and audio rate |
| uf2loader | upstream's port: yes | yes (`flash_offset.h`, the boot-cause check) |
| Back to menu | reboot | SELECT+START, no reboot |
| Sound mix | its own | the 2A03's two DACs, DC removed |
| PPU | its own, on core 1, with CPU on core 0 | InfoNES' scanline renderer on core 0 |
| Picture | 320x300, interlaced on NTSC | 320x232 in one DMA a frame (see below) |
| Timing reports | logs | `I2S_DEBUG` (where core 0 waits, transfer times) |
| Host harness | `samples/hosttest` | none yet (an idea, see CLAUDE.md) |

**Mappers are the main reason.** Common games outside 0-4 need, for
example: mapper 7, AxROM (Battletoads, Wizards & Warriors, most of Rare's
NES games); 9, MMC2 (Punch-Out!!); 5, MMC5 (Castlevania III); 21-26, the
Konami VRCs; 11, Color Dreams; 71, Camerica (Micro Machines); 66, GxROM
(Super Mario Bros. + Duck Hunt). Each would have to be written for shapones.

**The bank cache is the second.** Running every ROM from flash removes the
subsystem behind the fork's parked Star Wars freeze, its earlier eviction bug
(wrong bank mapped, runaway JSR) and its largest open work item (quad SPI).
The price is a few seconds of flash writing when a large ROM is chosen, and
some flash wear per load; this project already does that on every target.

**What would be given up:**

- **Accuracy.** InfoNES renders a scanline at a time and has its own known
  glitches. No game-by-game comparison has been made. Cheapest check: put the
  games that work in the fork on the ResTouch with this project's build and
  look for differences.
- **Save states.** InfoNES keeps the CPU registers file-scope in `K6502.cpp`
  and every mapper has private globals with no common save hook, so save
  states mean work per mapper (mappers 0-4 cover most of the library).
- **The two-core split.** shapones renders the PPU on core 1 while core 0
  runs the CPU. Here core 1 only does sound, and core 0 does both. At 300 MHz
  the ResTouch has time to spare at 60 fps, so this matters only for headroom.

## The PicoCalc's hardware

From pico-snes, `platform/rp2350/picocalc/board.h` (mainboard v2.0 with a
Pico 2, pins checked against the schematic there via pico-scumm, pico-286
and frank-quest):

| | |
|---|---|
| Panel | ST7365P (ILI9488-compatible), 320x320, write-only SPI: CLK GP10, DATA GP11, CS GP13, DC GP14, RST GP15 |
| Panel backlight | owned by the keyboard MCU (I2C command) |
| Keyboard | STM32 on i2c1, SDA GP6 / SCL GP7, address 0x1F |
| SD card | spi0 of its own: MISO GP16, CS GP17, SCK GP18, MOSI GP19 |
| Sound | PWM slice 5: GP26 left (A), GP27 right (B), into the board's filter, amplifier and speakers |
| Console | UART0 on GP0/1, carried by the USB-C port |
| PSRAM | 8 MB on GP20/21/2/3 (not needed by this plan) |

pico-snes drives the panel at 75 MHz, 16 bits a pixel, and is verified on
the device (2026-12-01).

## The port, part by part

### Build target

A `PICOCALC` branch in `CMakeLists.txt` with the pins above,
`-DPICO_BOARD=pico2`, `CPU_FREQ_KHZ` 300 MHz and `OVERCLOCK_VREG` as on the
ResTouch. Not `SHARED_SPI_BUS`: the SD card has its own bus, so none of the
CS juggling, baud-rate restoring or SPI mode switching applies.

### Display

**Reuse the ResTouch frame-buffer path.** 320x232 (NES lines 4-235, widened
256 to 320) is 148,480 bytes: **15.84 ms at 75 MHz**, inside NTSC's
16.64 ms, so 60 fps without interlacing, measured on the ResTouch. Centred
on the 320x320 panel that is rows 44-275, with black bands of 44 rows above
and below. It is also the right shape: 320x240 is how a TV shows 256x240,
where the fork's 320x300 makes pixels nearly square.

Larger pictures do not fit: widening vertically as well (320x290) is
19.8 ms, which only fits PAL's 20 ms, barely.

Two ways to drive it:

1. **Hardware spi1.** GP10 and GP11 are spi1's SCK and TX, the same pins the
   ResTouch uses, so the existing `display_spi_*` code, mode 3 and the single
   DMA per frame could stay as they are. **Unverified**: pico-snes, pico-scumm
   and pico-286 all use PIO here, and nobody has tried the hardware block on
   this panel. Try it first; it is the smaller change.
2. **PIO, as pico-snes** (`lcd_spi.pio`, from pico-286). The frame DMA then
   paces on the state machine's TX DREQ instead of spi1's. `present_frame()`
   and `wait_for_row_sent()` work unchanged, since the latter reads the DMA
   channel's `read_addr`. pico-snes sends pixels as 32-bit words of two
   RGB565 pixels, first pixel in the high half, because the PIO shifts MSB
   first.

Either way, the panel's init sequence (and the command/pixel switching) comes
from pico-snes's `lcd.c`; the ILI9341 and ST7789 sequences here do not fit an
ST7365P. The menu draws through the same display functions, so it needs the
320x320 geometry too (its layout is 320x240 today).

### Keyboard

pico-snes's `input.c` is the model: the register select is queued in the
I2C controller's FIFO and the reply collected a frame later, so core 0 never
waits on the bus. Same lesson as the NES Mini pad here (a blocking I2C
retry cost the ResTouch five frames a second) and the same technique as
`pizero_pads.c`.

Key map, as pico-snes: arrows for the d-pad, keys under the right hand for
A and B, `-`/`=` (or Space/Enter) for Select/Start. SELECT+START keeps
quitting to the menu; the console keys (`console_keys.c`) work as on every
target. The panel backlight has to be switched on through the keyboard MCU.

### Sound

Stereo PWM on slice 5. Do not reuse the PWM path as it is: it is 8-bit with
the old mix that wraps on loud passages (see "Audio output" in CLAUDE.md).
Instead feed the 2A03 mixer the I2S path uses (signed 16-bit, DC removed)
into a new sink. The slice wraps at the sample rate (300 MHz / 22050 = 13,605
steps, about 13.7 bits; 18350 for PAL), and DMA writes one 32-bit word per
sample to the slice's compare register, which sets A and B at once. That
keeps core 1's role as it is on the I2S targets.

### SD card and ROMs

The existing `sdcard.c` with the spi0 pins. ROMs are copied to flash at
`NES_FILE_ADDR` as on the other targets, through `flash_offset_of()`, which
already handles uf2loader's partition mapping. **To check**: that the
partition uf2loader gives the app on the PicoCalc's 4 MB flash reaches past
`NES_FILE_ADDR` + 1 MB (0x10180000 as the app sees it), with the save slots
below it.

### RAM

The ResTouch build uses 338 KB of the RP2350's 520 KB, 145 KB of it the
frame buffer; the PicoCalc would need the same. No PSRAM is involved.

## Effort

About a day or two:

- target and pins;
- the panel init;
- trying hardware spi1, or porting the PIO path;
- the keyboard;
- the stereo PWM sink;
- the 320x320 menu.

Much of it can be copied from pico-snes (~700 lines in
`platform/rp2350/picocalc/`).

## Before starting

1. Run the games the fork plays well on the ResTouch build of this project,
   to see whether InfoNES's accuracy is good enough for the games that matter.
2. Check uf2loader's app partition size on the PicoCalc (above).
3. Try hardware spi1 on the panel early: it decides whether the display code
   changes at all.
