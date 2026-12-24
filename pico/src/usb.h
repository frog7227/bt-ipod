// What the car sees on the USB port. Runs on core 1.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

void usb_init(const char *serial); // core 1
void usb_work(void);               // core 1, main loop

// core 0
void usb_send(const uint8_t *frame, size_t len);     // to the car
size_t usb_receive(uint8_t *frame, size_t max);      // from the car, 0 if there is nothing
uint32_t usb_sessions(void); // changes when a car appears or disappears
bool usb_active(void);       // the iPod configuration is selected
uint32_t usb_audio_at(void); // time in us when a packet of sound was last handed over
