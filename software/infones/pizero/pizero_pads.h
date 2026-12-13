#ifndef _PIZERO_PADS_H_
#define _PIZERO_PADS_H_

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// InfoNES' pad bits (PAD1_Latch), which are an NES pad's own shift order
#define PIZERO_PAD_A      0x01
#define PIZERO_PAD_B      0x02
#define PIZERO_PAD_SELECT 0x04
#define PIZERO_PAD_START  0x08
#define PIZERO_PAD_UP     0x10
#define PIZERO_PAD_DOWN   0x20
#define PIZERO_PAD_LEFT   0x40
#define PIZERO_PAD_RIGHT  0x80

void pizero_pads_init(void);
// once a frame: collects the readings started a frame ago, starts the next
void pizero_pads_poll(void);
// once a frame, half a frame after the poll: the NES Mini pad's read
void pizero_pads_mid(void);
// held buttons of player 0 or 1, as the bits above
uint32_t pizero_pads_read(int player);
// one line of raw readings, for the console
void pizero_pads_print(void);

#ifdef __cplusplus
}
#endif

#endif // _PIZERO_PADS_H_
