// The log: in memory, and in flash about a second later.
#pragma once
#include <stdint.h>

void log_init(void); // before core 1 runs
void log_line(const char *format, ...) __attribute__((format(printf, 1, 2)));
void log_packet(const char *arrow, const uint8_t *p, uint32_t n);
void log_save(void); // call it again and again, not from an interrupt // main loop of core 0, takes up to 2 ms
uint32_t log_read(uint32_t from, uint8_t *dst, uint32_t max); // of what is in memory
uint32_t log_end(void);
// of an earlier start, 0 is the current one
const uint8_t *log_slot(uint32_t age, uint32_t *len);
