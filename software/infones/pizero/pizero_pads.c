/*
 * pizero_pads.c - the RP2040-PiZero's controllers, as InfoNES pad bits
 *
 * From galagino's galagino_pico_common/pads (nes_pad.c, i2c_pad.c, same
 * author), with the arcade's BUTTON_* bits replaced by the NES pad's own
 * order, A B Select Start Up Down Left Right in bits 0-7 - which is also the
 * order an NES pad shifts them out, so its reading needs no mapping at all.
 *
 * - up to two original NES or SNES pads, read by PIO (nes_pad.pio): pins as
 *   pico-infonesPlus, clock / latch / data GP5 / GP9 / GP6 and
 *   GP10 / GP11 / GP12, 5 V as there (the user's pad needs it; a series
 *   resistor on data is advisable, the RP2040 isn't 5 V tolerant);
 * - a NES Classic Mini pad (Wii extension protocol) on I2C1, SDA GP2 /
 *   SCL GP3, 3.3 V.
 *
 * Both are polled once a frame and neither waits: each poll collects the
 * reading started a frame ago and starts the next. That matters here more
 * than on the LCD targets - the emulator races the HDMI beam with about a
 * millisecond in hand, and a blocking I2C read takes most of one.
 */
#include "pizero_pads.h"

#include <stdio.h>

#include "pico/stdlib.h"
#include "hardware/clocks.h"
#include "hardware/i2c.h"

#include "nes_pad.pio.h"

#ifdef PIZERO_USB_GAMEPAD
#include "usb_pad.h"
#endif

/* -------------------------- NES / SNES pads (PIO) ------------------------- */

#define MAX_PADS 2

static struct {
  PIO pio;
  unsigned sm;
  bool waiting;
  uint16_t held;          // pressed buttons, 1 = held, in the pad's order
  uint16_t raw;
  int type;               // 0 none, 1 NES, 2 SNES
} pads[MAX_PADS];
static int npads = 0;

static void nes_pad_init(PIO pio, unsigned clk, unsigned latch, unsigned data) {
  if(npads == MAX_PADS) return;
  static PIO loaded_pio = NULL;
  static unsigned offset;
  if(loaded_pio != pio) {
    offset = pio_add_program(pio, &nes_pad_program);
    loaded_pio = pio;
  }
  unsigned sm = (unsigned)pio_claim_unused_sm(pio, true);

  pio_sm_config c = nes_pad_program_get_default_config(offset);
  sm_config_set_sideset_pins(&c, clk);
  sm_config_set_set_pins(&c, latch, 1);
  sm_config_set_in_pins(&c, data);
  sm_config_set_in_shift(&c, true, false, 32);     // right: bit 16 = first
  sm_config_set_clkdiv(&c, clock_get_hz(clk_sys) / 1000000.0f);
  pio_gpio_init(pio, clk);
  pio_gpio_init(pio, latch);
  gpio_init(data);
  gpio_pull_up(data);
  pio_sm_set_pins_with_mask(pio, sm, 1u << clk, (1u << clk) | (1u << latch));
  pio_sm_set_pindirs_with_mask(pio, sm, (1u << clk) | (1u << latch),
                               (1u << clk) | (1u << latch) | (1u << data));
  pio_sm_init(pio, sm, offset, &c);
  pio_sm_set_enabled(pio, sm, true);

  pads[npads].pio = pio;
  pads[npads].sm = sm;
  pads[npads].waiting = false;
  pads[npads].held = 0;
  pads[npads].raw = 0xffff;
  pads[npads].type = 0;
  npads++;
}

static void nes_pad_poll(void) {
  for(int i=0;i<npads;i++) {
    PIO pio = pads[i].pio;
    unsigned sm = pads[i].sm;
    if(pads[i].waiting && !pio_sm_is_rx_fifo_empty(pio, sm)) {
      pads[i].raw = (uint16_t)(pio_sm_get(pio, sm) >> 16);
      uint16_t held = (uint16_t)~pads[i].raw;
      pads[i].waiting = false;
      if((held & 0xff00) == 0xff00) {          // trailing 0s: NES
        pads[i].type = 1;
        held &= 0xff;
      } else
        pads[i].type = held ? 2 : 0;           // trailing 1s: SNES or nothing
      pads[i].held = held;
    }
    if(!pads[i].waiting) {
      pio_sm_put(pio, sm, 0);
      pads[i].waiting = true;
    }
  }
}

// An NES pad's first eight bits are the InfoNES bits as they are. An SNES
// pad sends B Y Select Start Up Down Left Right A X: its B and Y land on NES
// A and B, which is where they sit under the thumb; A and X add to them.
static uint32_t nes_pad_bits(int i) {
  if(i >= npads) return 0;
  uint16_t h = pads[i].held;
  uint32_t b = h & 0xff;
  if(h & 0x0100) b |= PIZERO_PAD_A;
  if(h & 0x0200) b |= PIZERO_PAD_B;
  return b;
}

/* ---------------------------- NES Mini pad (I2C) -------------------------- */

#define MINI_I2C      i2c1
#define MINI_ADDR     0x52
#define MINI_SPEED    100000
#define MINI_TIMEOUT  2000   // us

// The report is read without waiting at all. At 100 kHz the 8 bytes take
// ~0.9 ms, which is most of the lead the emulator has on the HDMI beam when
// vblank starts, so the transfers are queued in the I2C block's FIFOs and
// left to run: the register pointer write at vblank (pizero_pads_poll), the
// read in the middle of the frame (pizero_pads_mid, line 120; the clone
// wants a pause between the two), and the bytes collected from the RX FIFO
// at the next vblank. One frame of latency, as galagino's version.
enum { MINI_IDLE, MINI_WROTE, MINI_READING };
static bool mini_connected = false;
static int mini_state = MINI_IDLE;
static uint32_t mini_retry_at = 0;
static uint32_t mini_bits = 0;
static uint8_t mini_raw[8];

static bool mini_write2(uint8_t reg, uint8_t val) {
  uint8_t buf[2] = { reg, val };
  return i2c_write_timeout_us(MINI_I2C, MINI_ADDR, buf, 2, false, MINI_TIMEOUT) == 2;
}

static bool mini_connect(void) {
  // unencrypted init, then the clone's 8 byte report mode (the SDK calls
  // also leave the target address set for the queued transfers)
  if(!mini_write2(0xf0, 0x55)) return false;
  sleep_us(500);
  if(!mini_write2(0xfb, 0x00)) return false;
  sleep_us(500);
  return mini_write2(0xfe, 0x03);
}

static void mini_init(unsigned sda, unsigned scl) {
  i2c_init(MINI_I2C, MINI_SPEED);
  gpio_set_function(sda, GPIO_FUNC_I2C);
  gpio_set_function(scl, GPIO_FUNC_I2C);
  gpio_pull_up(sda);
  gpio_pull_up(scl);
  mini_connected = mini_connect();
  mini_state = MINI_IDLE;
}

static void mini_decode(const uint8_t *d) {
  for(int i=0;i<8;i++) mini_raw[i] = d[i];
  // active low: byte 6 = right down . select . start . ., byte 7 = . B . A . . left up
  uint32_t b = 0;
  if(!(d[7] & 0x01)) b |= PIZERO_PAD_UP;
  if(!(d[6] & 0x40)) b |= PIZERO_PAD_DOWN;
  if(!(d[7] & 0x02)) b |= PIZERO_PAD_LEFT;
  if(!(d[6] & 0x80)) b |= PIZERO_PAD_RIGHT;
  if(!(d[7] & 0x10)) b |= PIZERO_PAD_A;
  if(!(d[7] & 0x40)) b |= PIZERO_PAD_B;
  if(!(d[6] & 0x10)) b |= PIZERO_PAD_SELECT;
  if(!(d[6] & 0x04)) b |= PIZERO_PAD_START;
  mini_bits = b;
}

// a queued transfer was refused (no pad, a glitch): start over
static bool mini_aborted(void) {
  i2c_hw_t *hw = i2c_get_hw(MINI_I2C);
  if(!(hw->raw_intr_stat & I2C_IC_RAW_INTR_STAT_TX_ABRT_BITS)) return false;
  (void)hw->clr_tx_abrt;
  while(hw->rxflr) (void)hw->data_cmd;
  mini_connected = false;
  mini_state = MINI_IDLE;
  mini_bits = 0;
  return true;
}

static void mini_poll(void) {
  i2c_hw_t *hw = i2c_get_hw(MINI_I2C);
  if(!mini_connected) {
    // retry about twice a second, so the pad can be plugged in later
    uint32_t now = to_ms_since_boot(get_absolute_time());
    if((int32_t)(now - mini_retry_at) < 0) return;
    mini_retry_at = now + 500;
    mini_connected = mini_connect();
    mini_state = MINI_IDLE;
    if(!mini_connected) { mini_bits = 0; return; }
  }
  if(mini_aborted()) return;
  if(mini_state == MINI_READING) {
    if(hw->rxflr >= 8) {
      uint8_t d[8];
      for(int i=0;i<8;i++) d[i] = (uint8_t)hw->data_cmd;
      mini_decode(d);
    } else {
      // still running (should not happen a frame later): drop it
      while(hw->rxflr) (void)hw->data_cmd;
      if(hw->txflr || (hw->status & I2C_IC_STATUS_ACTIVITY_BITS)) return;
    }
  }
  hw->data_cmd = 0x00 | I2C_IC_DATA_CMD_STOP_BITS;   // register pointer 0
  mini_state = MINI_WROTE;
}

static void mini_mid(void) {
  if(mini_state != MINI_WROTE || mini_aborted()) return;
  i2c_hw_t *hw = i2c_get_hw(MINI_I2C);
  for(int i=0;i<8;i++)
    hw->data_cmd = I2C_IC_DATA_CMD_CMD_BITS | (i == 7 ? I2C_IC_DATA_CMD_STOP_BITS : 0);
  mini_state = MINI_READING;
}

/* ------------------------------ console keys ------------------------------ */

// Keys from the stdio console, for testing without a pad (or without being
// at the monitor): w a s d, k = A, j = B, Enter = Start, q = Select. A
// terminal sends no key-up, so each press holds its button for 150 ms.
static uint32_t key_until[8];

static void console_poll(void) {
  int c;
  while((c = getchar_timeout_us(0)) >= 0) {
    int bit = -1;
    switch(c) {
      case 'k': case ' ': bit = 0; break;     // A
      case 'j':           bit = 1; break;     // B
      case 'q':           bit = 2; break;     // Select
      case '\r': case '\n': bit = 3; break;   // Start
      case 'w':           bit = 4; break;
      case 's':           bit = 5; break;
      case 'a':           bit = 6; break;
      case 'd':           bit = 7; break;
    }
    if(bit >= 0) key_until[bit] = time_us_32() + 150000u;
  }
}

static uint32_t console_bits(void) {
  uint32_t b = 0, now = time_us_32();
  for(int i=0;i<8;i++)
    if((int32_t)(key_until[i] - now) > 0) b |= 1u << i;
  return b;
}

/* ---------------------------------- API ----------------------------------- */

void pizero_pads_init(void) {
  nes_pad_init(pio1, 5, 9, 6);
  nes_pad_init(pio1, 10, 11, 12);
  mini_init(2, 3);
#ifdef PIZERO_USB_GAMEPAD
  usb_pad_init();
#endif
}

void pizero_pads_poll(void) {
  nes_pad_poll();
  mini_poll();
#ifdef PIZERO_USB_GAMEPAD
  usb_pad_task();       // the USB port is a host: no console keys
#else
  console_poll();
#endif
}

void pizero_pads_mid(void) {
  mini_mid();
}

uint32_t pizero_pads_read(int player) {
  // player 1: the first NES pad, the NES Mini pad, and USB pads and
  // keyboards (or, in the console build, the console keys)
#ifdef PIZERO_USB_GAMEPAD
  if(player == 0) return nes_pad_bits(0) | mini_bits | usb_pad_buttons();
#else
  if(player == 0) return nes_pad_bits(0) | mini_bits | console_bits();
#endif
  return nes_pad_bits(1);
}

void pizero_pads_print(void) {
  static const char *const names[3] = { "-", "NES", "SNES" };
  printf("pads: %s %04x, %s %04x, mini %s %02x%02x\n",
         names[npads > 0 ? pads[0].type : 0], npads > 0 ? pads[0].raw : 0xffff,
         names[npads > 1 ? pads[1].type : 0], npads > 1 ? pads[1].raw : 0xffff,
         mini_connected ? "ok" : "none", mini_raw[6], mini_raw[7]);
}
