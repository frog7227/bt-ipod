#include "log.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "audio.h"
#include "config.h"
#include "hardware/flash.h"
#include "hardware/sync.h"
#include "pico/critical_section.h"
#include "pico/flash.h"
#include "pico/stdlib.h"
#include "usb.h"

#define RING 16384
static char ring[RING];
static volatile uint32_t head; // bytes ever written
static uint32_t saved;
static critical_section_t lock;
static uint32_t slot, start; // of this start

// The first 8 bytes of a slot: magic and the number of the start.
#define MAGIC 0x31474f4cu
static const uint32_t *slot_header(uint32_t i) {
	return (const uint32_t *)(XIP_BASE + LOG_FLASH_OFFSET + i * LOG_SLOT_SIZE);
}

typedef struct { uint32_t offset; const uint8_t *data; } flash_job_t;
static bool done;

// Writing stops both cores for about half a millisecond. While there is sound the
// USB needs a packet every millisecond, so start only when one was just handed over.
#define SOUND_GAP 200 // us
static bool sound(void) { return time_us_32() - usb_audio_at() < 50000; }
static void do_program(void *p) {
	uint32_t t = time_us_32(), t0 = t;
	done = !sound() || t - usb_audio_at() < SOUND_GAP;
	if (!done) return;
	flash_range_program(((flash_job_t *)p)->offset, ((flash_job_t *)p)->data, FLASH_PAGE_SIZE);
	t = time_us_32() - t;
	audio_stats.writes++;
	audio_stats.write_at = t0;
	if (t > audio_stats.write_us) audio_stats.write_us = t;
}

void log_init(void) {
	critical_section_init(&lock);
	uint32_t newest = 0, number = 0;
	for (uint32_t i = 0; i < LOG_SLOTS; i++)
		if (slot_header(i)[0] == MAGIC && slot_header(i)[1] >= number) newest = i, number = slot_header(i)[1];
	slot = number ? (newest + 1) % LOG_SLOTS : 0;
	uint32_t irq = save_and_disable_interrupts();
	flash_range_erase(LOG_FLASH_OFFSET + slot * LOG_SLOT_SIZE, LOG_SLOT_SIZE);
	restore_interrupts(irq);
	start = number + 1;
	uint32_t header[2] = {MAGIC, start};
	memcpy(ring, header, sizeof header);
	head = sizeof header;
	log_line("start %lu, ipod-bt for the Pico W " VERSION, (unsigned long)start);
}

static void add(const char *s, uint32_t n) {
	critical_section_enter_blocking(&lock);
	for (uint32_t i = 0; i < n; i++) ring[(head + i) % RING] = s[i];
	head += n;
	critical_section_exit(&lock);
}

void log_line(const char *format, ...) {
	char b[200];
	uint32_t ms = to_ms_since_boot(get_absolute_time());
	int n = snprintf(b, sizeof b, "%02lu:%02lu.%03lu ", ms / 60000, ms / 1000 % 60, ms % 1000);
	va_list ap;
	va_start(ap, format);
	n += vsnprintf(b + n, sizeof b - n - 2, format, ap);
	va_end(ap);
	n = MIN(n, (int)sizeof b - 3);
	b[n++] = '\r';
	b[n++] = '\n';
	add(b, n);
}

void log_packet(const char *arrow, const uint8_t *p, uint32_t n) {
	char b[32 * 3 + 8];
	int k = 0;
	uint32_t max = *arrow == '<' ? 32 : 12; // the requests matter most
	for (uint32_t i = 0; i < n && i < max; i++) k += sprintf(b + k, "%02x ", p[i]);
	log_line("iap %s %s%s", arrow, b, n > max ? "..." : "");
}

void log_save(void) {
	static uint8_t page[FLASH_PAGE_SIZE];
	static uint32_t since;
	uint32_t n = head - saved, at = saved;
	if (!n) return;
	if (n > RING) at = head - RING + 256, at -= at % FLASH_PAGE_SIZE, n = head - at; // lost some
	// complete pages at once, the rest when nothing happened for a second
	if (n < FLASH_PAGE_SIZE) {
		static uint32_t seen;
		if (seen != head) { seen = head; since = time_us_32(); return; }
		if (time_us_32() - since < 1000000) return;
	} else n = FLASH_PAGE_SIZE;
	if (at + n > LOG_SLOT_SIZE) { saved = head; return; } // full
	// A page may be programmed again as long as only more bits become 0
	uint32_t base = at - at % FLASH_PAGE_SIZE, skip = at - base;
	n = MIN(n, FLASH_PAGE_SIZE - skip);
	memset(page, 0xff, sizeof page);
	for (uint32_t i = 0; i < n; i++) page[skip + i] = ring[(at + i) % RING];
	flash_job_t job = {LOG_FLASH_OFFSET + slot * LOG_SLOT_SIZE + base, page};
	if (sound()) {
		uint32_t last = usb_audio_at(), t = time_us_32();
		while (usb_audio_at() == last && time_us_32() - t < 1500) tight_loop_contents();
	}
	// Core 1 waits a little before and after, too. Without this, Bluetooth could get
	// in between and make it wait for much longer.
	uint32_t irq = save_and_disable_interrupts();
	bool ok = flash_safe_execute(do_program, &job, 100) == PICO_OK && done;
	restore_interrupts(irq);
	if (ok) saved = at + n;
}

uint32_t log_end(void) { return head; }

uint32_t log_read(uint32_t from, uint8_t *dst, uint32_t max) {
	uint32_t n = MIN(head - from, max);
	for (uint32_t i = 0; i < n; i++) dst[i] = ring[(from + i) % RING];
	return n;
}

const uint8_t *log_slot(uint32_t age, uint32_t *len) {
	*len = 0;
	for (uint32_t i = 0; i < LOG_SLOTS; i++) {
		const uint32_t *h = slot_header(i);
		if (h[0] != MAGIC || h[1] + age != start) continue;
		const uint8_t *text = (const uint8_t *)(h + 2);
		uint32_t n = LOG_SLOT_SIZE - 8;
		while (n && text[n - 1] == 0xff) n--;
		*len = n;
		return text;
	}
	return NULL;
}
