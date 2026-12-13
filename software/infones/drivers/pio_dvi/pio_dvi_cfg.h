/*
 * pio_dvi_cfg.h - pio_dvi's sizes, shared by the C and the assembly
 */
#ifndef _PIO_DVI_CFG_H_
#define _PIO_DVI_CFG_H_

#ifndef PIO_DVI_MAX_W
#define PIO_DVI_MAX_W  224        // widest source row (pixels, a multiple of 4)
#endif

// palette entries; every pixel value must be below this (InfoNES: 64)
#ifndef PIO_DVI_COLOURS
#define PIO_DVI_COLOURS 256
#endif

// 1: source pixels are 16 bits wide, so a renderer with 16-bit pixels needs
// no narrowing copy; bit 15 is ignored (InfoNES sets it on the background
// colour as a sprite priority flag), the rest must be below PIO_DVI_COLOURS.
// The row function still returns a byte pointer to them.
// 1: core 1 runs on the free bottom half of scratch X, so core 0's stack can
// grow 6 KB instead of 4 before it reaches core 1's (see pio_dvi.c)
#ifndef PIO_DVI_CORE1_STACK_LOW
#define PIO_DVI_CORE1_STACK_LOW 0
#endif

#ifndef PIO_DVI_SRC16
#define PIO_DVI_SRC16 0
#endif

#endif // _PIO_DVI_CFG_H_
