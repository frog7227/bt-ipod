// The iPod side of the iPod Accessory Protocol: a port of ../ipod-bt/iapsrv,
// reduced to the iPod classic, which is what a 2020 Chevrolet Bolt accepts.
// Knows nothing about the hardware, test/compare.sh runs it on a PC.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
	ACT_PLAY, ACT_PAUSE, ACT_STOP, ACT_NEXT, ACT_PREVIOUS, ACT_FAST_FORWARD, ACT_REWIND,
	ACT_SHUFFLE_ON, ACT_SHUFFLE_OFF, ACT_REPEAT_OFF, ACT_REPEAT_ONE, ACT_REPEAT_ALL,
} action_t;

typedef enum { PLAYER_STOPPED, PLAYER_PLAYING, PLAYER_PAUSED } player_status_t;

// What the phone says. Strings are UTF-8.
typedef struct {
	bool connected;
	char device[64]; // name of the phone
	uint8_t status;  // player_status_t
	char title[251], artist[251], album[251], genre[64];
	uint32_t duration; // ms
	bool shuffle;
	uint8_t repeat; // 0 off, 1 one, 2 all
	uint32_t position, position_at; // ms, and when it was that
} player_state_t;

void iap_init(const char *name, const char *serial);
void iap_reset(void); // the car is gone
void iap_frame(const uint8_t *frame, size_t len); // one complete HID frame
void iap_set_state(const player_state_t *state);
void iap_tick(void); // several times per second
bool iap_engaged(void); // the car really uses us

// To be provided:
void iap_out(const uint8_t *packet, size_t len); // without start byte, length and checksum
void iap_action(action_t action);
uint32_t iap_now(void); // ms, may wrap around
void iap_log(const char *format, ...) __attribute__((format(printf, 1, 2)));

const char *action_name(action_t action);

// Adds start byte, length and checksum. Returns the size, up to len + 5.
size_t iap_wrap(uint8_t *out, const uint8_t *packet, size_t len);
