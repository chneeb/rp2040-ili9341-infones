/*
 * pizero_dvi.cpp - InfoNES on HDMI: the Waveshare RP2040-PiZero's PIO DVI
 *
 * The picture comes from drivers/pio_dvi (from galagino, same author): the
 * NES's 256x240 doubled both ways to 512x480, centred on 640x480, sound as
 * HDMI audio at 44.1 kHz. Core 1 belongs to the driver entirely; everything
 * here runs on core 0 except get_row() and frame_cb(), which the driver
 * calls from core 1's interrupts and which are therefore in RAM.
 *
 * Racing the beam. A frame buffer is out of the question: the emulator
 * already takes ~190 KB of the RP2040's 264, and 256x240 is 60 KB even at a
 * byte a pixel. Nor is one needed, because the two sides run at the same
 * pace: an NES scanline lasts 63.6 us and the driver shows each NES row on
 * two 31.8 us lines, so both walk down the picture at the same speed. The
 * emulator renders straight into a ring of RING rows (16-bit, as InfoNES
 * writes them; NesPalette holds palette indices, 1..64 with 0 black, and the
 * encoder ignores bit 15, which InfoNES sets on the background colour) and stays
 * at most RING rows ahead of the rows the driver has fetched, which is all
 * the pacing there is: no timer, no audio throttle. The game runs at the HDMI
 * frame rate, 59.94 Hz in the standard mode.
 *
 * Every row carries a sequence number, frame * 240 + row, on both sides. The
 * driver's frame count is ours (frame_cb, once a frame in the bottom border);
 * the emulator's frame number snaps to the driver's whenever it starts a
 * frame too late to make the first row, so a slow frame costs one dropped
 * frame rather than a picture made of two.
 *
 * A row that is not ready when the driver fetches it ("late") is shown from
 * whatever the slot holds - the row RING above it, from the same frame, an
 * unpleasant but brief tear. A slot that is more than a frame old (the
 * emulator was stopped: loading a ROM, writing flash) shows black.
 */
#include "pizero_dvi.h"

#include <stdio.h>
#include <string.h>

#include "pico/stdlib.h"
#include "hardware/sync.h"
#include "hardware/clocks.h"
#include "hardware/structs/sio.h"

#include "pio_dvi.h"
#include "hdmi.h"

#ifndef NES_DVI_MODE
#define NES_DVI_MODE PIO_DVI_252
#endif

#define NES_W   256
#define NES_H   240
#define RING    16                    // rows, a power of two

// Waveshare RP2040-PiZero (uf2loader's boards/pizero.h): + pins of blue,
// green, red and the clock; - is the next GPIO
static const pio_dvi_pins_t pins = { 26, 24, 22, 28 };

static uint16_t ring[RING][NES_W] __attribute__((aligned(4)));
static volatile uint32_t ring_seq[RING];      // sequence held by each slot

static volatile uint32_t dvi_frames = 0;      // frame_cb calls (core 1)
static volatile uint32_t fetched = 0;         // rows fetched: the last one's sequence + 1
static volatile uint32_t late_rows = 0, black_rows = 0;

// core 0
static uint32_t eframe = 0;                   // frame being emulated
static int last_line = NES_H;                 // last line asked for
static uint32_t cur_seq = 0;                  // sequence of the line being rendered
static uint32_t dropped = 0, frames_done = 0;
static uint32_t wait_us = 0;                  // time spent waiting for the beam

/* --------------------------- core 1 (interrupts) -------------------------- */

static const uint8_t *__not_in_flash_func(get_row)(int y) {
  const uint32_t seq = dvi_frames * NES_H + (uint32_t)y;
  if((int32_t)(seq + 1 - fetched) > 0) fetched = seq + 1;   // never backwards (stream restart)
  const uint32_t s = seq & (RING - 1);
  const uint32_t w = ring_seq[s];
  if(w == seq) return (const uint8_t *)ring[s];
  if(seq - w < NES_H) {                        // this frame, not there yet
    late_rows = late_rows + 1;
    return (const uint8_t *)ring[s];
  }
  black_rows = black_rows + 1;                 // stale: the emulator isn't running
  return 0;
}

static void __not_in_flash_func(frame_cb)(void) {
  dvi_frames = dvi_frames + 1;
}

/* --------------------------------- audio ---------------------------------- */

// The APU makes 367.5 samples per emulated frame; at 59.94 frames a second
// that is ~22030 a second, resampled linearly to the 44.1 kHz HDMI wants.
// The ratio is steered by how full the HDMI ring is, so it settles on what
// the emulator actually produces (a PAL ROM, the 315 MHz modes) by itself.
#define AUDIO_TARGET (HDMI_AUDIO_RING / 2)        // samples queued (1024: 23 ms)
#define STEP_BASE_60 ((22050u << 16) / HDMI_AUDIO_RATE)
// The APU makes a fixed number of samples per emulated frame, so at 50 Hz it
// makes five sixths as many a second: the base ratio follows the frame
// length (the steering only reaches a few percent), and the pitch with it -
// 0.833, against the 0.832 a PAL game wants.
static uint32_t STEP_BASE = STEP_BASE_60;

static int16_t aud_in[128];
static int aud_n = 0;
static uint32_t res_phase = 0;
static int16_t res_prev = 0, res_cur = 0;

static void audio_flush(void) {
  if(aud_n == 0) return;
  const int queued = HDMI_AUDIO_RING - 1 - (int)hdmi_audio_space();
  int32_t step = (int32_t)STEP_BASE + ((int32_t)STEP_BASE * (queued - AUDIO_TARGET)) / 16384;
  if(step < (int32_t)STEP_BASE / 2) step = STEP_BASE / 2;
  if(step > (int32_t)STEP_BASE * 2) step = STEP_BASE * 2;

  static int16_t out[128];
  int o = 0, i = 0;
  for(;;) {
    while(res_phase >= 0x10000) {
      if(i == aud_n) goto done;
      res_phase -= 0x10000;
      res_prev = res_cur;
      res_cur = aud_in[i++];
    }
    out[o++] = (int16_t)(res_prev + (((res_cur - res_prev) * (int32_t)res_phase) >> 16));
    res_phase += (uint32_t)step;
    if(o == (int)(sizeof(out) / sizeof(out[0]))) {
      if(hdmi_audio_space() >= (uint32_t)o) hdmi_audio_write(out, (uint32_t)o);
      o = 0;
    }
  }
done:
  if(o && hdmi_audio_space() >= (uint32_t)o) hdmi_audio_write(out, (uint32_t)o);
  aud_n = 0;
}

void nes_dvi_audio(int16_t sample) {
  aud_in[aud_n++] = sample;
  if(aud_n == (int)(sizeof(aud_in) / sizeof(aud_in[0]))) audio_flush();
}

/* ---------------------------------- video --------------------------------- */

static void new_frame(void) {
  audio_flush();
  eframe++;
  frames_done++;
  // too late for this frame's first row: join the next one instead
  const uint32_t f = fetched;
  if((int32_t)(f - eframe * NES_H) > 0) {
    eframe = (f - 1) / NES_H + 1;
    dropped++;
  }
}

WORD *__not_in_flash_func(nes_dvi_line_buffer)(int line) {
  if(line <= last_line) new_frame();
  last_line = line;
  const uint32_t seq = eframe * NES_H + (uint32_t)line;
  cur_seq = seq;
  // the slot's previous row (seq - RING) must have been encoded, and it is
  // once the driver has fetched the row after it
  // (bounded: should the stream ever stop, the emulator carries on blind)
  if((int32_t)(seq + 2 - RING - fetched) > 0) {
    const uint32_t t0 = time_us_32();
    uint32_t t;
    while((int32_t)(seq + 2 - RING - fetched) > 0)
      if((t = time_us_32()) - t0 > 50000) break;
    wait_us += time_us_32() - t0;
  }
  return (WORD *)ring[seq & (RING - 1)];
}

void __not_in_flash_func(nes_dvi_line_done)(int line) {
  (void)line;
  __dmb();
  ring_seq[cur_seq & (RING - 1)] = cur_seq;
}

/* ------------------------------ fault capture ----------------------------- */

// A HardFault on either core lands here (the vector table is shared): the
// faulting core, PC and LR are kept for core 0's stats line. A fault on
// core 1 stops the picture (hdmi 0 fps) and is otherwise silent; a fault on
// core 0 stops everything, but survives for a debugger.
static volatile uint32_t fault_count = 0, fault_core = 0, fault_pc = 0, fault_lr = 0;

extern "C" void __not_in_flash_func(nes_dvi_fault_record)(const uint32_t *sp) {
  fault_core = sio_hw->cpuid;
  fault_pc = sp[6];
  fault_lr = sp[5];
  fault_count = fault_count + 1;
  for(;;) __wfi();
}

extern "C" void __attribute__((naked, section(".time_critical.isr_hardfault"))) isr_hardfault(void) {
  __asm volatile(
    "movs r0, #4        \n"
    "mov  r1, lr        \n"
    "tst  r0, r1        \n"
    "beq  1f            \n"
    "mrs  r0, psp       \n"
    "b    2f            \n"
    "1: mrs r0, msp     \n"
    "2: ldr r1, =nes_dvi_fault_record \n"
    "bx   r1            \n"
    ".ltorg             \n");
}

/* ------------------------------ setup, stats ------------------------------ */

void nes_dvi_set_clock(void) {
  pio_dvi_set_clock(&pio_dvi_modes[NES_DVI_MODE]);
}

// Stack depths. Core 0's runs down from __StackTop to __StackOneBottom
// (6 KB: scratch Y and the top of scratch X), core 1's from there to the
// bottom of scratch X (PIO_DVI_CORE1_STACK_LOW). Both are painted before
// core 1 starts, and the deepest point each has reached goes in the stats:
// core 0 at 6144 or core 1 at 2048 has run into the next thing down.
extern "C" uint32_t __StackTop, __StackOneBottom, __scratch_x_end__;
#define STACK_PAINT 0x57ac57acu

static void paint_stack(void) {
  uint32_t *p = &__scratch_x_end__, *sp;
  __asm volatile("mov %0, sp" : "=r"(sp));
  while(p < sp - 64) *p++ = STACK_PAINT;
}

static uint32_t stack_depth(const uint32_t *lo, const uint32_t *hi) {
  const uint32_t *p = lo;
  while(p < hi && *p == STACK_PAINT) p++;
  return (uint32_t)((uintptr_t)hi - (uintptr_t)p);
}

// 50 Hz for a PAL game: the HDMI frame is the emulator's clock here, so its
// length is the game speed. 105 more blank lines at the same line rate,
// 525 -> 630 (49.95 Hz), as pico-snes does; not a CEA mode (VIC 0).
void nes_dvi_set_50hz(bool on) {
  const uint32_t lines = on ? 630 : 525;
  pio_dvi_set_lines(lines, on ? 0 : pio_dvi_modes[NES_DVI_MODE].vic);
  STEP_BASE = STEP_BASE_60 * 525u / lines;
}

void nes_dvi_init(const WORD *palette565) {
  paint_stack();
  // NesPalette holds the indices; the colours are the LCD builds' own
  // palette (big endian RGB565), so both show the same picture
  // index 0 is black: InfoNES clears lines with a raw 0 (see NesPalette).
  // On the stack, as vmap: the driver copies both (RAM is short here), and
  // reads only the first PIO_DVI_COLOURS entries.
  uint8_t rgb[PIO_DVI_COLOURS][3] = {};
  for(int i=0;i<64;i++) {
    const uint32_t be = palette565[i];
    const uint32_t c = ((be >> 8) | (be << 8)) & 0xffff;
    rgb[i + 1][0] = (uint8_t)(((c >> 11) * 255 + 15) / 31);
    rgb[i + 1][1] = (uint8_t)((((c >> 5) & 63) * 255 + 31) / 63);
    rgb[i + 1][2] = (uint8_t)(((c & 31) * 255 + 15) / 31);
  }
  for(int i=0;i<RING;i++) ring_seq[i] = 0x80000000u;   // stale: black

  int16_t vmap[PIO_DVI_LINES];
  for(int v=0;v<PIO_DVI_LINES;v++) vmap[v] = (int16_t)(v / 2);

  pio_dvi_set_rows(get_row, frame_cb);
  pio_dvi_set_palette((const uint8_t (*)[3])rgb);
  pio_dvi_init(&pins, &pio_dvi_modes[NES_DVI_MODE], NES_W, NES_H, vmap);
  printf("DVI: %lu kHz, %d rows ahead at most\n",
         (unsigned long)pio_dvi_modes[NES_DVI_MODE].sys_khz, RING);
}

void nes_dvi_stats(void) {
  static uint32_t last_us = 0, last_frames = 0, last_dvi = 0, last_late = 0,
                  last_black = 0, last_dropped = 0, last_dry = 0;
  const uint32_t now = time_us_32();
  if(now - last_us < 5000000) return;
  const uint32_t ms = (now - last_us) / 1000;
  last_us = now;

  pio_dvi_stats_t s;
  pio_dvi_get_stats(&s);
  const uint32_t dvi = pio_dvi_frame(), late = late_rows, black = black_rows, dry = hdmi_audio_dry;
  // integers only: soft float formatting on the M0+ is slow enough to cost
  // the emulator its lead on the beam
  const uint32_t nes_c = (frames_done - last_frames) * 100000u / ms, dvi_c = (dvi - last_dvi) * 100000u / ms;
  printf("nes %lu.%02lu fps (dropped %lu), hdmi %lu.%02lu fps | late rows %lu, black %lu | "
         "idle %lu%% | core1 irq %lu%% (max %lu/%lu us), restarts %lu, missed %lu | audio queued %lu, dry %lu | sys %lu kHz | stack0 %lu, stack1 %lu\n",
         (unsigned long)(nes_c / 100), (unsigned long)(nes_c % 100), (unsigned long)(dropped - last_dropped),
         (unsigned long)(dvi_c / 100), (unsigned long)(dvi_c % 100), (unsigned long)(late - last_late),
         (unsigned long)(black - last_black), (unsigned long)(wait_us / (ms * 10)),
         (unsigned long)(s.busy_us / (ms * 10)),
         (unsigned long)s.isr_max_us, (unsigned long)s.enc_max_us,
         (unsigned long)s.restarts, (unsigned long)s.missed,
         (unsigned long)(HDMI_AUDIO_RING - 1 - hdmi_audio_space()), (unsigned long)(dry - last_dry),
         (unsigned long)frequency_count_khz(CLOCKS_FC0_SRC_VALUE_CLK_SYS), (unsigned long)stack_depth(&__StackOneBottom, &__StackTop),
         (unsigned long)stack_depth(&__scratch_x_end__, &__StackOneBottom));
  if(fault_count)
    printf("FAULT on core %lu: pc %08lx lr %08lx\n", (unsigned long)fault_core,
           (unsigned long)fault_pc, (unsigned long)fault_lr);
  last_frames = frames_done, last_dvi = dvi, last_late = late, last_black = black;
  last_dropped = dropped, last_dry = dry;
  wait_us = 0;
}
