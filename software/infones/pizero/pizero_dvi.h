#ifndef _PIZERO_DVI_H_
#define _PIZERO_DVI_H_

// InfoNES on the RP2040-PiZero's HDMI port (PIO DVI). See pizero_dvi.cpp.

#include <stdint.h>
#include "InfoNES_Types.h"

// first thing in main(): core voltage and clk_sys for the DVI mode
void nes_dvi_set_clock(void);
// starts the picture on core 1; palette565: the 64 NES colours, big endian RGB565
void nes_dvi_init(const WORD *palette565);
// HDMI at ~50 Hz (a PAL game) or the mode's ~60 Hz, from the next frame on
void nes_dvi_set_50hz(bool on);
// InfoNES_PreDrawLine / PostDrawLine: where to render line 0-239, and that it's done.
// Waits while the emulator is a whole ring of rows ahead of the picture.
WORD *nes_dvi_line_buffer(int line);
void nes_dvi_line_done(int line);
// one mixed sample at the APU's rate (signed 16 bit)
void nes_dvi_audio(int16_t sample);
// a line of statistics on stdio every 5 s
void nes_dvi_stats(void);

#endif // _PIZERO_DVI_H_
