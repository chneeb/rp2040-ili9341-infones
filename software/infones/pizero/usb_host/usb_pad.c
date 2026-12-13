/*
 * usb_pad.c - USB gamepads and keyboards for the NES, on the RP2040-PiZero's
 * native USB port (TinyUSB host)
 *
 * From galagino's galagino_pico_common/usb_host/usb_input.c (same author),
 * with the NES' two buttons instead of galagino's one fire button, and none
 * of its console diagnostics: this build has no console.
 *
 * Gamepads are decoded generically from their HID report descriptor (the
 * LUFA-derived parser from msx2pico, in hidparser/, here allocating with
 * malloc): hat switch, X/Y axes or d-pad usages give directions, button
 * usages the buttons. Known cheap SNES clones, which don't describe
 * themselves reliably, use fixed byte maps measured for frank-snes. Boot
 * protocol keyboards work too. XInput (Xbox style) pads are not supported.
 *
 * A and B: a pad's A and X are NES A, its B and Y are NES B (as the SNES pads
 * on the PIO port map, pizero_pads.c). Generic pads number their buttons
 * differently; even numbers are A and odd ones B there, which puts the right
 * face button on A and the bottom one on B for both the DirectInput layout
 * (1 bottom, 2 right, 3 left, 4 top) and the SNES clones' (1 X, 2 A, 3 B, 4 Y).
 */

#include "usb_pad.h"

#include <string.h>

#include "tusb.h"
#include "hidparser/hidparser.h"
#include "pizero_pads.h"

#define PAD_FACE_LAST    6      // buttons 1..6: A (even) and B (odd)
#define PAD_SELECT_A     7      // select/back on most pads is 7 or 9
#define PAD_SELECT_B     9
#define PAD_START_A      8      // start is 8 or 10
#define PAD_START_B     10

#define MAX_DEV   (CFG_TUH_DEVICE_MAX + 2)   // device addresses start at 1, plus hub
#define MAX_ITF   CFG_TUH_HID

static HID_ReportInfo_t *pad_info[MAX_DEV][MAX_ITF];
static uint8_t itf_buttons[MAX_DEV][MAX_ITF];

#define U PIZERO_PAD_UP
#define D PIZERO_PAD_DOWN
#define L PIZERO_PAD_LEFT
#define R PIZERO_PAD_RIGHT
// hat: 0 = N, clockwise to 7 = NW, anything else = released
static const uint8_t hat_dirs[8] = { U, U | R, R, D | R, D, D | L, L, U | L };
#undef U
#undef D
#undef L
#undef R

// fixed-layout pads, from frank-snes' measured maps
typedef struct { uint8_t byte, mask; } pad_bit_t;
typedef struct {
  uint16_t vid, pid;
  bool hat;                  // false: axes at dx/dy (0x7f centre), true: hat in low nibble of dx
  uint8_t dx, dy;
  pad_bit_t face[4];         // A B X Y
  pad_bit_t start, select;
} pad_map_t;

#define SNES_CLONE_BUTTONS \
  { {5,0x20}, {5,0x40}, {5,0x10}, {5,0x80} }, {6,0x20}, {6,0x10}

static const pad_map_t pad_maps[] = {
  { 0x0079, 0x0006, false, 0, 1, SNES_CLONE_BUTTONS },   // DragonRise "USB Gamepad"
  { 0x0079, 0x0011, false, 3, 4, SNES_CLONE_BUTTONS },   // SNES clone
  { 0x081f, 0xe401, false, 0, 1, SNES_CLONE_BUTTONS },   // SNES clone
  { 0x0810, 0xe501, false, 3, 4, SNES_CLONE_BUTTONS },   // SNES clone variant (pico-infonesPlus)
  { 0x046d, 0xc219, true,  5, 0, SNES_CLONE_BUTTONS },   // Logitech
  { 0x11ff, 0x3331, false, 0, 1,
    { {5,0x80}, {5,0x40}, {5,0x20}, {5,0x10} }, {6,0x20}, {6,0x10} },
  { 0x2563, 0x0575, true,  2, 0,
    { {0,0x04}, {0,0x02}, {0,0x08}, {0,0x01} }, {1,0x02}, {1,0x01} },
  { 0xfeed, 0x2320, true,  5, 0,
    { {6,0x01}, {6,0x02}, {6,0x08}, {6,0x04} }, {7,0x08}, {7,0x04} },
};

static const pad_map_t *itf_map[MAX_DEV][MAX_ITF];

/* --------------------------------- setup -------------------------------- */

void usb_pad_init(void) {
  tuh_init(0);
}

void usb_pad_task(void) {
  tuh_task();
}

unsigned usb_pad_buttons(void) {
  unsigned b = 0;
  for(int d = 0; d < MAX_DEV; d++)
    for(int i = 0; i < MAX_ITF; i++)
      b |= itf_buttons[d][i];
  return b;
}

/* ------------------------------- gamepads ------------------------------- */

// called by the parser: keep only what a gamepad needs (each item kept costs
// heap for as long as the pad is plugged in)
bool CALLBACK_HIDParser_FilterHIDReportItem(HID_ReportItem_t *const item) {
  if(item->ItemType != HID_REPORT_ITEM_In) return false;

  switch(item->Attributes.Usage.Page) {
    case HID_USAGE_PAGE_DESKTOP:
      switch(item->Attributes.Usage.Usage) {
        case HID_USAGE_DESKTOP_X:
        case HID_USAGE_DESKTOP_Y:
        case HID_USAGE_DESKTOP_HAT_SWITCH:
        case HID_USAGE_DESKTOP_DPAD_UP:
        case HID_USAGE_DESKTOP_DPAD_DOWN:
        case HID_USAGE_DESKTOP_DPAD_LEFT:
        case HID_USAGE_DESKTOP_DPAD_RIGHT:
          return true;
      }
      return false;
    case HID_USAGE_PAGE_BUTTON:
      return item->Attributes.Usage.Usage <= PAD_START_B;
  }
  return false;
}

// item value as a signed number if its logical range is signed
static int32_t item_value(const HID_ReportItem_t *item) {
  int32_t v = item->Value;
  int32_t min = (int32_t)item->Attributes.Logical.Minimum;
  int bits = item->Attributes.BitSize;
  if(min < 0 && bits > 0 && bits < 32 && (v & (1 << (bits - 1))))
    v -= 1 << bits;
  return v;
}

// -1, 0 or 1 for an axis, with a dead zone of a quarter of each half
static int axis_dir(const HID_ReportItem_t *item) {
  int32_t min = (int32_t)item->Attributes.Logical.Minimum;
  int32_t max = (int32_t)item->Attributes.Logical.Maximum;
  if(max <= min) return 0;
  int32_t center = min + (max - min) / 2;
  int32_t dead = (max - min) / 8;
  int32_t v = item_value(item);
  if(v < center - dead) return -1;
  if(v > center + dead) return 1;
  return 0;
}

static uint8_t parse_gamepad(HID_ReportInfo_t *info, const uint8_t *report) {
  uint8_t b = 0;

  for(HID_ReportItem_t *item = info->FirstReportItem; item; item = item->Next) {
    // skip items belonging to another report id
    const uint8_t *data = report;
    if(item->ReportID) {
      if(item->ReportID != report[0]) continue;
      data++;
    }
    if(!USB_GetHIDReportItemInfo(item->ReportID, data, item)) continue;

    if(item->Attributes.Usage.Page == HID_USAGE_PAGE_DESKTOP) {
      switch(item->Attributes.Usage.Usage) {
        case HID_USAGE_DESKTOP_X: {
          int d = axis_dir(item);
          if(d < 0) b |= PIZERO_PAD_LEFT;
          if(d > 0) b |= PIZERO_PAD_RIGHT;
          break;
        }
        case HID_USAGE_DESKTOP_Y: {
          int d = axis_dir(item);
          if(d < 0) b |= PIZERO_PAD_UP;
          if(d > 0) b |= PIZERO_PAD_DOWN;
          break;
        }
        case HID_USAGE_DESKTOP_HAT_SWITCH: {
          uint32_t h = item->Value - item->Attributes.Logical.Minimum;
          if(h < 8) b |= hat_dirs[h];
          break;
        }
        case HID_USAGE_DESKTOP_DPAD_UP:    if(item->Value) b |= PIZERO_PAD_UP;    break;
        case HID_USAGE_DESKTOP_DPAD_DOWN:  if(item->Value) b |= PIZERO_PAD_DOWN;  break;
        case HID_USAGE_DESKTOP_DPAD_LEFT:  if(item->Value) b |= PIZERO_PAD_LEFT;  break;
        case HID_USAGE_DESKTOP_DPAD_RIGHT: if(item->Value) b |= PIZERO_PAD_RIGHT; break;
      }
    } else if(item->Attributes.Usage.Page == HID_USAGE_PAGE_BUTTON && item->Value) {
      int u = item->Attributes.Usage.Usage;
      if(u >= 1 && u <= PAD_FACE_LAST) b |= (u & 1) ? PIZERO_PAD_B : PIZERO_PAD_A;
      if(u == PAD_SELECT_A || u == PAD_SELECT_B) b |= PIZERO_PAD_SELECT;
      if(u == PAD_START_A || u == PAD_START_B)   b |= PIZERO_PAD_START;
    }
  }
  return b;
}

static inline bool pad_bit(const uint8_t *r, uint16_t len, pad_bit_t b) {
  return b.byte < len && (r[b.byte] & b.mask);
}

// fixed-layout pads, decoded like frank-snes' process_gamepad_report()
static uint8_t parse_mapped(const pad_map_t *m, const uint8_t *r, uint16_t len) {
  uint8_t b = 0;
  if(!m->hat) {
    if(m->dx < len && r[m->dx] < 0x40) b |= PIZERO_PAD_LEFT;
    if(m->dx < len && r[m->dx] > 0xc0) b |= PIZERO_PAD_RIGHT;
    if(m->dy < len && r[m->dy] < 0x40) b |= PIZERO_PAD_UP;
    if(m->dy < len && r[m->dy] > 0xc0) b |= PIZERO_PAD_DOWN;
  } else if(m->dx < len) {
    uint8_t h = r[m->dx] & 0x0f;
    if(h < 8) b |= hat_dirs[h];
  }
  if(pad_bit(r, len, m->face[0]) || pad_bit(r, len, m->face[2])) b |= PIZERO_PAD_A;   // A, X
  if(pad_bit(r, len, m->face[1]) || pad_bit(r, len, m->face[3])) b |= PIZERO_PAD_B;   // B, Y
  if(pad_bit(r, len, m->select)) b |= PIZERO_PAD_SELECT;
  if(pad_bit(r, len, m->start))  b |= PIZERO_PAD_START;
  return b;
}

/* ------------------------------- keyboards ------------------------------ */

// arrows; X or Ctrl A, Z or Alt B; Space or Shift Select; Enter Start
static uint8_t parse_keyboard(const hid_keyboard_report_t *r) {
  uint8_t b = 0;
  if(r->modifier & (KEYBOARD_MODIFIER_LEFTCTRL | KEYBOARD_MODIFIER_RIGHTCTRL)) b |= PIZERO_PAD_A;
  if(r->modifier & (KEYBOARD_MODIFIER_LEFTALT | KEYBOARD_MODIFIER_RIGHTALT))   b |= PIZERO_PAD_B;
  if(r->modifier & (KEYBOARD_MODIFIER_LEFTSHIFT | KEYBOARD_MODIFIER_RIGHTSHIFT)) b |= PIZERO_PAD_SELECT;

  for(int i = 0; i < 6; i++) {
    switch(r->keycode[i]) {
      case HID_KEY_ARROW_UP:    b |= PIZERO_PAD_UP;     break;
      case HID_KEY_ARROW_DOWN:  b |= PIZERO_PAD_DOWN;   break;
      case HID_KEY_ARROW_LEFT:  b |= PIZERO_PAD_LEFT;   break;
      case HID_KEY_ARROW_RIGHT: b |= PIZERO_PAD_RIGHT;  break;
      case HID_KEY_X:           b |= PIZERO_PAD_A;      break;
      case HID_KEY_Z:           b |= PIZERO_PAD_B;      break;
      case HID_KEY_SPACE:       b |= PIZERO_PAD_SELECT; break;
      case HID_KEY_ENTER:       b |= PIZERO_PAD_START;  break;
    }
  }
  return b;
}

/* --------------------------- TinyUSB callbacks -------------------------- */

void tuh_hid_mount_cb(uint8_t dev_addr, uint8_t instance, uint8_t const *desc_report, uint16_t desc_len) {
  uint8_t proto = tuh_hid_interface_protocol(dev_addr, instance);
  uint16_t vid = 0, pid = 0;
  tuh_vid_pid_get(dev_addr, &vid, &pid);

  if(dev_addr < MAX_DEV && instance < MAX_ITF) {
    itf_buttons[dev_addr][instance] = 0;
    itf_map[dev_addr][instance] = NULL;
    for(unsigned i = 0; i < sizeof(pad_maps) / sizeof(pad_maps[0]); i++)
      if(pad_maps[i].vid == vid && pad_maps[i].pid == pid)
        itf_map[dev_addr][instance] = &pad_maps[i];

    if(proto == HID_ITF_PROTOCOL_KEYBOARD) {
      tuh_hid_set_protocol(dev_addr, instance, HID_PROTOCOL_BOOT);
    } else if(proto == HID_ITF_PROTOCOL_NONE && !itf_map[dev_addr][instance]) {
      if(pad_info[dev_addr][instance]) USB_FreeReportInfo(pad_info[dev_addr][instance]);
      pad_info[dev_addr][instance] = NULL;
      // a descriptor that doesn't parse (or no heap left) leaves the pad dead,
      // never the machine
      if(USB_ProcessHIDReport(desc_report, desc_len, &pad_info[dev_addr][instance]) != HID_PARSE_Successful)
        pad_info[dev_addr][instance] = NULL;
    }
  }

  tuh_hid_receive_report(dev_addr, instance);
}

void tuh_hid_umount_cb(uint8_t dev_addr, uint8_t instance) {
  if(dev_addr < MAX_DEV && instance < MAX_ITF) {
    itf_buttons[dev_addr][instance] = 0;
    if(pad_info[dev_addr][instance]) USB_FreeReportInfo(pad_info[dev_addr][instance]);
    pad_info[dev_addr][instance] = NULL;
  }
}

void tuh_hid_report_received_cb(uint8_t dev_addr, uint8_t instance, uint8_t const *report, uint16_t len) {
  if(dev_addr < MAX_DEV && instance < MAX_ITF) {
    uint8_t proto = tuh_hid_interface_protocol(dev_addr, instance);
    const pad_map_t *map = itf_map[dev_addr][instance];
    uint8_t b = itf_buttons[dev_addr][instance];

    if(proto == HID_ITF_PROTOCOL_KEYBOARD && len >= sizeof(hid_keyboard_report_t))
      b = parse_keyboard((const hid_keyboard_report_t *)report);
    else if(map)
      b = parse_mapped(map, report, len);
    else if(pad_info[dev_addr][instance])
      b = parse_gamepad(pad_info[dev_addr][instance], report);

    itf_buttons[dev_addr][instance] = b;
  }

  tuh_hid_receive_report(dev_addr, instance);
}
