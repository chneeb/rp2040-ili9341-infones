#ifndef _USB_PAD_H_
#define _USB_PAD_H_

// USB gamepads and keyboards on the RP2040-PiZero's native USB port
// (TinyUSB host). Only in the PIZERO_USB_GAMEPAD build: the port is then a
// host, so there is no USB console.

#ifdef __cplusplus
extern "C" {
#endif

void usb_pad_init(void);

// services the host stack; call once a frame
void usb_pad_task(void);

// held buttons of every attached pad and keyboard, as PIZERO_PAD_* bits
unsigned usb_pad_buttons(void);

#ifdef __cplusplus
}
#endif

#endif // _USB_PAD_H_
