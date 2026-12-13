#ifndef CONSOLE_KEYS_H
#define CONSOLE_KEYS_H

#include <stdint.h>

// Pad buttons from the stdio console, for driving the menu and games without
// a controller (or without being at the device): w a s d, k or space = A,
// j = B, q = Select, Enter = Start. Several keys in one write are held
// together (q + Enter = Select+Start, back to the menu). Every target with a
// console has them; the RP2040_PIZERO gamepad build has no console.
//
// The bits are the pad layout main.cpp and menu.cpp use: A 0, B 1, Select 2,
// Start 3, Up 4, Down 5, Left 6, Right 7.

#ifdef __cplusplus
extern "C" {
#endif

void console_keys_poll(void);       // reads what has arrived; once a frame
uint32_t console_keys_bits(void);   // buttons held right now

#ifdef __cplusplus
}
#endif

#endif
