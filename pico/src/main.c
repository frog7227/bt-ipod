// ipod-bt for the Raspberry Pi Pico W: a Bluetooth receiver that a car takes
// for an iPod.  Core 0: Bluetooth and the iPod protocol. Core 1: USB and sound.
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "audio.h"
#include "bt.h"
#include "config.h"
#include "hardware/clocks.h"
#include "hardware/exception.h"
#include "hardware/watchdog.h"
#include "iap.h"
#include "log.h"
#include "pico/bootrom.h"
#include "pico/cyw43_arch.h"
#include "pico/flash.h"
#include "pico/multicore.h"
#include "pico/stdlib.h"
#include "pico/unique_id.h"
#include "usb.h"

static char serial[17];
static volatile uint32_t core1_alive;
static uint32_t core1_stack[2048];

// ---- for iap.c

uint32_t iap_now(void) { return to_ms_since_boot(get_absolute_time()); }

void iap_log(const char *format, ...) {
	char b[80];
	va_list ap;
	va_start(ap, format);
	vsnprintf(b, sizeof b, format, ap);
	va_end(ap);
	log_line("%s", b);
}

// The details of a song are a dozen answers each time. The first ones tell enough.
static uint32_t details;

void iap_out(const uint8_t *p, size_t n) {
	static uint8_t frame[330];
	if (!usb_active()) return;
	// not the position, it is sent twice per second
	bool dull = (n > 3 && p[0] == 4 && p[2] == 0x27 && p[3] == 4) || (p[0] == 3 && p[1] == 9 && p[2] == 0);
	if (n > 2 && p[0] == 4 && p[2] == 0x43 && ++details > 60) dull = true;
	if (!dull) log_packet(">", p, n);
	usb_send(frame, iap_wrap(frame, p, n));
}

// Called by Bluetooth's timer every 5 ms.
void main_tick(void) {
	static uint32_t session, alive, ticks;
	static uint8_t frame[2100];
	if (usb_sessions() != session) {
		session = usb_sessions();
		iap_reset();
		details = 0;
	}
	for (size_t n; (n = usb_receive(frame, sizeof frame));) {
		log_packet("<", frame, n);
		iap_frame(frame, n);
	}
	if (++ticks % 10 == 0 && usb_active()) iap_tick();
	static uint32_t late;
	if (late != audio_stats.late) {
		late = audio_stats.late;
		log_line("usb: packet of sound after %lu us, %ld us after a write", audio_stats.last_late, (int32_t)(audio_stats.late_at - audio_stats.write_at));
	}
	if (core1_alive != alive) {
		alive = core1_alive;
		watchdog_update();
	}
}

// ---- when something goes wrong: note it, start again. After three times in a
// row wait for a new program.

#define CRASH 0x43525348
static void __attribute__((noreturn)) crash(uint32_t where) {
	watchdog_hw->scratch[1] = watchdog_hw->scratch[0] == CRASH ? watchdog_hw->scratch[1] + 1 : 1;
	watchdog_hw->scratch[0] = CRASH;
	watchdog_hw->scratch[2] = where;
	watchdog_hw->scratch[3] = get_core_num();
	watchdog_reboot(0, 0, 0);
	for (;;) tight_loop_contents();
}
void __attribute__((noreturn)) app_panic(const char *format, ...) { (void)format; crash((uint32_t)__builtin_return_address(0)); }
static void __attribute__((naked)) hard_fault(void) {
	__asm volatile("mrs r0, msp\nldr r0, [r0, #24]\nldr r1, =crash_at\nbx r1\n");
}
void __attribute__((used)) crash_at(uint32_t pc) { crash(pc); }

static void core1(void) {
	flash_safe_execute_core_init();
	audio_init();
	usb_init(serial);
	for (;;) {
		core1_alive++;
		usb_work();
		audio_work();
	}
}

int main(void) {
	bool watchdog = watchdog_caused_reboot();
	uint32_t crashed = watchdog_hw->scratch[0] == CRASH ? watchdog_hw->scratch[1] : 0;
	if (crashed >= 3) {
		watchdog_hw->scratch[0] = 0;
		reset_usb_boot(0, 0);
	}
	exception_set_exclusive_handler(HARDFAULT_EXCEPTION, hard_fault);
	log_init();
	if (crashed) log_line("crashed at %08lx on core %lu", watchdog_hw->scratch[2], watchdog_hw->scratch[3]);
	else if (watchdog) log_line("restarted by the watchdog");
	log_line("clock %lu MHz", (unsigned long)clock_get_hz(clk_sys) / 1000000);

	pico_unique_board_id_t id;
	pico_get_unique_board_id(&id);
	snprintf(serial, sizeof serial, "000A2700%02X%02X%02X%02X", id.id[4], id.id[5], id.id[6], id.id[7]);
	iap_init(bt_name(), serial);

	// USB first: the car should not have to wait for Bluetooth
	multicore_launch_core1_with_stack(core1, core1_stack, sizeof core1_stack);
	watchdog_enable(8000, true);
	if (cyw43_arch_init()) panic("no radio");
	watchdog_update();
	cyw43_thread_enter();
	bt_load_name();
	bt_start();
	cyw43_thread_exit();

	uint32_t start = iap_now();
	for (;;) {
		sleep_ms(2);
		if (crashed && iap_now() - start > 60000) crashed = 0, watchdog_hw->scratch[0] = 0;
		log_save();
	}
}
