// From SBC frames to packets for the USB port. Writers are on core 0, everything
// else happens on core 1.
#pragma once
#include <stdbool.h>
#include <stdint.h>

// core 0
void audio_push(const uint8_t *frames, uint32_t len, uint32_t count);
void audio_flush(void); // the phone paused: forget the reserve

// core 1
void audio_init(void);
bool audio_work(void);  // main loop, true if there was something to do
uint32_t audio_packet(uint8_t *dst); // interrupt, 1 ms of sound
void audio_streaming(bool on);       // the car wants sound or not

typedef struct {
	uint32_t packets, decoded, bad, overruns, underruns, starts;
	uint32_t level_ms, level_min_ms;
	int32_t ppm;
	uint32_t busy_us, busy_since; // time spent decoding
	uint32_t received, lost; // radio packets
	uint32_t late, latest; // USB packets that came later than after 1.5 ms, the worst in us
	uint32_t writes, write_us; // of the log to the flash, the longest
	uint32_t last_late, late_at, write_at;
} audio_stats_t;
extern volatile audio_stats_t audio_stats;
