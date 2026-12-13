#include "console_keys.h"

#include <stdio.h>
#include "pico/stdlib.h"

// A terminal sends no key-up, so each press holds its button for 150 ms:
// long enough to span the frames a game or the menu needs to see it.
#define HOLD_US 150000u

static uint32_t key_until[8];

void console_keys_poll(void) {
  int c;
  while((c = getchar_timeout_us(0)) >= 0) {
    int bit = -1;
    switch(c) {
      case 'k': case ' ':   bit = 0; break;   // A
      case 'j':             bit = 1; break;   // B
      case 'q':             bit = 2; break;   // Select
      case '\r': case '\n': bit = 3; break;   // Start
      case 'w':             bit = 4; break;
      case 's':             bit = 5; break;
      case 'a':             bit = 6; break;
      case 'd':             bit = 7; break;
    }
    if(bit >= 0) key_until[bit] = time_us_32() + HOLD_US;
  }
}

uint32_t console_keys_bits(void) {
  uint32_t b = 0, now = time_us_32();
  for(int i = 0; i < 8; i++)
    if((int32_t)(key_until[i] - now) > 0) b |= 1u << i;
  return b;
}
