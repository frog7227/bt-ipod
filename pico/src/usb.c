#include "usb.h"

#include <string.h>

#include "audio.h"
#include "device/usbd_pvt.h"
#include "hardware/irq.h"
#include "hardware/watchdog.h"
#include "hardware/sync.h"
#include "hardware/structs/usb.h"
#include "log.h"
#include "pico/bootrom.h"
#include "pico/stdlib.h"
#include "tusb.h"

// Descriptors as in ../ipod-gadget/gadget/ipod.h, at full speed.

#define EP_AUDIO 0x81
#define EP_HID 0x82
#define EP_MSC_IN 0x83
#define EP_MSC_OUT 0x03

static const tusb_desc_device_t device_desc = {
	.bLength = sizeof device_desc, .bDescriptorType = TUSB_DESC_DEVICE, .bcdUSB = 0x0200,
	.bMaxPacketSize0 = CFG_TUD_ENDPOINT0_SIZE, .idVendor = 0x05ac, .idProduct = 0x1261, .bcdDevice = 0x0001,
	.iManufacturer = 1, .iProduct = 2, .iSerialNumber = 3, .bNumConfigurations = 2,
};

#define LE16(v) (v) & 0xff, (v) >> 8
#define HZ(v) (v) & 0xff, (v) >> 8 & 0xff, (v) >> 16

// Configuration 1: a disk, here with the logs
static const uint8_t disk_config[] = {
	9, 2, LE16(32), 1, 1, 0, 0xc0, 250,
	9, 4, 0, 0, 2, 8, 6, 0x50, 5,
	7, 5, EP_MSC_IN, 2, LE16(64), 0,
	7, 5, EP_MSC_OUT, 2, LE16(64), 0,
};

static const uint8_t hid_report[] = {
	0x06, 0x00, 0xff, 0x09, 0x01, 0xa1, 0x01, 0x75, 0x08, 0x26, 0x80, 0x00, 0x15, 0x00, 0x09, 0x01, 0x85, 0x01, 0x95, 0x0c,
	0x82, 0x02, 0x01, 0x09, 0x01, 0x85, 0x02, 0x95, 0x0e, 0x82, 0x02, 0x01, 0x09, 0x01, 0x85, 0x03, 0x95, 0x14, 0x82, 0x02,
	0x01, 0x09, 0x01, 0x85, 0x04, 0x95, 0x3f, 0x82, 0x02, 0x01, 0x09, 0x01, 0x85, 0x05, 0x95, 0x08, 0x92, 0x02, 0x01, 0x09,
	0x01, 0x85, 0x06, 0x95, 0x0a, 0x92, 0x02, 0x01, 0x09, 0x01, 0x85, 0x07, 0x95, 0x0e, 0x92, 0x02, 0x01, 0x09, 0x01, 0x85,
	0x08, 0x95, 0x14, 0x92, 0x02, 0x01, 0x09, 0x01, 0x85, 0x09, 0x95, 0x3f, 0x92, 0x02, 0x01, 0xc0,
};

// Configuration 2: the iPod
#define HID_DESC 9, 0x21, 0x01, 0x01, 0, 1, 0x22, LE16(sizeof hid_report)
static const uint8_t ipod_config[] = {
	9, 2, LE16(149), 3, 2, 4, 0xc0, 250,
	9, 4, 0, 0, 0, 1, 1, 0, 0,                    // audio control
	9, 0x24, 1, LE16(0x0100), LE16(30), 1, 1,
	12, 0x24, 2, 1, LE16(0x0201), 2, 2, LE16(3), 0, 0,
	9, 0x24, 3, 2, LE16(0x0101), 1, 1, 0,
	9, 4, 1, 0, 0, 1, 2, 0, 0,                    // audio stream, off
	9, 4, 1, 1, 1, 1, 2, 0, 0,                    // and on
	7, 0x24, 1, 2, 1, LE16(1),
	35, 0x24, 2, 1, 2, 2, 16, 9, HZ(8000), HZ(11025), HZ(12000), HZ(16000), HZ(22050), HZ(24000), HZ(32000), HZ(44100), HZ(48000),
	9, 5, EP_AUDIO, 1, LE16(192), 1, 0, 0,
	7, 0x25, 1, 1, 0, LE16(0),
	9, 4, 2, 0, 1, 3, 0, 0, 0,                    // HID, that is iAP
	HID_DESC,
	7, 5, EP_HID, 3, LE16(64), 1,
};
_Static_assert(sizeof ipod_config == 149 && sizeof disk_config == 32 && sizeof hid_report == 96, "descriptor");

static const char *serial_number;

uint8_t const *tud_descriptor_device_cb(void) { return (const uint8_t *)&device_desc; }
uint8_t const *tud_descriptor_configuration_cb(uint8_t index) { return index == 1 ? ipod_config : index == 0 ? disk_config : NULL; }
uint16_t const *tud_descriptor_string_cb(uint8_t index, uint16_t lang) {
	static uint16_t s[33];
	(void)lang;
	const char *const strings[] = {NULL, "Apple Inc.", "iPod", serial_number, "iPod USB Interface", "Mass Storage"};
	if (index >= sizeof strings / sizeof *strings) return NULL;
	uint8_t n = 0;
	if (index == 0) s[++n] = 0x0409;
	else for (const char *p = strings[index]; *p && n < 32; p++) s[++n] = (uint8_t)*p;
	s[0] = TUSB_DESC_STRING << 8 | (2 * n + 2);
	return s;
}

// ---- reports: one writer and one reader each, on different cores

typedef struct { uint8_t len, data[64]; } report_t;
#define QUEUE 64
typedef struct { report_t r[QUEUE]; volatile uint32_t w, rd; } queue_t_;
static queue_t_ from_car, to_car;

static bool put(queue_t_ *q, const uint8_t *data, uint8_t len) {
	uint32_t w = q->w;
	if (w - q->rd >= QUEUE) return false;
	memcpy(q->r[w % QUEUE].data, data, len);
	q->r[w % QUEUE].len = len;
	__dmb();
	q->w = w + 1;
	return true;
}

// Reports of ours, and those of the car: payload after ID and link control byte.
static const uint8_t in_sizes[] = {11, 13, 19, 62}, out_sizes[] = {7, 9, 13, 19, 62}; // IDs from 1 and 5

void usb_send(const uint8_t *f, size_t len) {
	for (size_t done = 0; done < len;) {
		size_t left = len - done, id = 0;
		while (id < 3 && in_sizes[id] < left) id++;
		size_t n = MIN(left, in_sizes[id]);
		uint8_t r[64] = {id + 1, (done ? 1 : 0) | (n < left ? 2 : 0)}; // continues, more to follow
		memcpy(r + 2, f + done, n);
		done += n;
		absolute_time_t limit = make_timeout_time_ms(20);
		while (!put(&to_car, r, in_sizes[id] + 2))
			if (!usb_active() || time_reached(limit)) return;
	}
}

size_t usb_receive(uint8_t *out, size_t max) {
	static uint8_t buf[2100];
	static size_t n;
	while (from_car.rd != from_car.w) {
		__dmb();
		report_t *r = &from_car.r[from_car.rd % QUEUE];
		uint8_t id = r->data[0], link = r->data[1];
		size_t size = r->len > 2 && id >= 5 && id <= 9 ? MIN(out_sizes[id - 5], r->len - 2) : 0;
		if (!(link & 1)) n = 0;
		if (n + size <= sizeof buf) memcpy(buf + n, r->data + 2, size), n += size;
		__dmb();
		from_car.rd++;
		if (!(link & 2)) {
			size_t len = MIN(n, max);
			memcpy(out, buf, len);
			n = 0;
			return len;
		}
	}
	return 0;
}

// ---- driver of the three iPod interfaces

static volatile uint32_t sessions;
static volatile bool active;
static uint8_t alt;
static uint8_t __aligned(4) audio_buf[192], hid_buf[64], control_buf[256];

uint32_t usb_sessions(void) { return sessions; }
bool usb_active(void) { return active; }

static void ipod_reset(uint8_t rhport) {
	(void)rhport;
	if (active) {
		active = false;
		sessions++;
		log_line("usb: the car is gone");
	}
	alt = 0;
	audio_streaming(false);
	to_car.rd = to_car.w;
}
static void ipod_init(void) {}

static uint16_t ipod_open(uint8_t rhport, tusb_desc_interface_t const *itf, uint16_t max) {
	(void)max;
	switch (itf->bInterfaceClass) {
	case TUSB_CLASS_AUDIO:
		if (itf->bInterfaceSubClass == 1) return 9 + 30;
		usbd_edpt_iso_alloc(rhport, EP_AUDIO, 192);
		return 9 + 9 + 7 + 35 + 9 + 7;
	case TUSB_CLASS_HID:
		usbd_edpt_open(rhport, (tusb_desc_endpoint_t const *)((uint8_t const *)itf + 9 + 9));
		active = true;
		sessions++;
		log_line("usb: the car selected the iPod");
		return 9 + 9 + 7;
	}
	return 0;
}

// The packet that was waiting when the car stopped to fetch them. TinyUSB would
// stumble over it.
static void forget_packet(void) { usb_dpram->ep_buf_ctrl[EP_AUDIO & 0x0f].in = 0; }

static volatile uint32_t audio_at;
static void send_audio(void) {
	usbd_edpt_xfer(0, EP_AUDIO, audio_buf, audio_packet(audio_buf));
	audio_at = time_us_32();
}
uint32_t usb_audio_at(void) { return audio_at; }

static bool ipod_control(uint8_t rhport, uint8_t stage, tusb_control_request_t const *q) {
	if (stage == CONTROL_STAGE_DATA && q->bmRequestType == 0x21 && q->bRequest == 9) { // SET_REPORT: from the car
		if (!put(&from_car, control_buf, MIN(q->wLength, 64))) log_line("usb: lost a report");
		return true;
	}
	if (stage != CONTROL_STAGE_SETUP) return true;

	if (q->bmRequestType_bit.type == TUSB_REQ_TYPE_STANDARD) {
		uint8_t itf = q->wIndex & 0xff;
		switch (q->bRequest) {
		case TUSB_REQ_SET_INTERFACE: {
			if (itf == 1) {
				bool on = q->wValue == 1;
				if (on && !alt) {
					forget_packet();
					usbd_edpt_iso_activate(rhport, (tusb_desc_endpoint_t const *)&ipod_config[149 - 25 - 7 - 9]);
					audio_streaming(true);
					send_audio();
				} else if (!on) {
					audio_streaming(false);
					forget_packet();
				}
				alt = on;
				log_line("usb: the car %s", on ? "wants sound" : "wants no sound");
			}
			return tud_control_status(rhport, q);
		}
		case TUSB_REQ_GET_INTERFACE:
			control_buf[0] = itf == 1 ? alt : 0;
			return tud_control_xfer(rhport, q, control_buf, 1);
		case TUSB_REQ_GET_DESCRIPTOR:
			if (itf == 2 && q->wValue >> 8 == 0x22) return tud_control_xfer(rhport, q, (void *)(uintptr_t)hid_report, sizeof hid_report);
			if (itf == 2 && q->wValue >> 8 == 0x21) return tud_control_xfer(rhport, q, (void *)(uintptr_t)&ipod_config[149 - 16], 9);
		}
		return false;
	}
	if (q->wLength > sizeof control_buf) return false;
	if (q->bmRequestType == 0x21 || q->bmRequestType == 0xa1) { // HID
		switch (q->bRequest) {
		case 0x09: return tud_control_xfer(rhport, q, control_buf, q->wLength);
		case 0x0a: return tud_control_status(rhport, q);
		case 0x01:
			memset(control_buf, 0, q->wLength);
			return tud_control_xfer(rhport, q, control_buf, q->wLength);
		}
	}
	if (q->bmRequestType == 0x22) return tud_control_xfer(rhport, q, control_buf, q->wLength); // sampling rate, there is only one
	if (q->bmRequestType == 0xa2) {
		static const uint8_t rate[] = {HZ(44100)};
		memset(control_buf, 0, q->wLength);
		memcpy(control_buf, rate, MIN(q->wLength, 3));
		return tud_control_xfer(rhport, q, control_buf, q->wLength);
	}
	return false;
}

static bool ipod_xfer(uint8_t rhport, uint8_t ep, xfer_result_t result, uint32_t n) {
	(void)rhport, (void)result, (void)n;
	if (ep == EP_AUDIO && alt) send_audio();
	return true;
}

static const usbd_class_driver_t driver = {
	.name = "iPod", .init = ipod_init, .reset = ipod_reset, .open = ipod_open,
	.control_xfer_cb = ipod_control, .xfer_cb = ipod_xfer,
};
usbd_class_driver_t const *usbd_app_driver_get_cb(uint8_t *count) { *count = 1; return &driver; }

// ---- what Apple devices do beyond the standard, and access for the developer

#define DEBUG_REQUEST 0xb7
#define DEBUG_MAGIC 0x6970
bool tud_vendor_control_xfer_cb(uint8_t rhport, uint8_t stage, tusb_control_request_t const *q) {
	if (q->bRequest == DEBUG_REQUEST && q->wValue == DEBUG_MAGIC) {
		if (q->bmRequestType == 0x40 && stage == CONTROL_STAGE_ACK) {
			if (q->wIndex == 1) reset_usb_boot(0, 0);
			if (q->wIndex == 2) watchdog_reboot(0, 0, 0);
		}
		if (stage != CONTROL_STAGE_SETUP) return true;
		if (q->bmRequestType == 0x40) return tud_control_status(rhport, q);
		static uint32_t pos;
		if (q->wIndex == 3) { // next piece of the log
			if (log_end() - pos > 12000) pos = log_end() - 12000;
			uint32_t n = log_read(pos, control_buf, MIN(q->wLength, sizeof control_buf));
			pos += n;
			return tud_control_xfer(rhport, q, control_buf, n);
		}
		if (q->wIndex == 4) return tud_control_xfer(rhport, q, (void *)(uintptr_t)&audio_stats, MIN(q->wLength, sizeof audio_stats));
		return false;
	}
	if (stage != CONTROL_STAGE_SETUP) return true;
	log_line("usb: request %02x %02x value %04x index %04x", q->bmRequestType, q->bRequest, q->wValue, q->wIndex);
	// "You may draw so much current" is the only one an iPod classic accepts
	if (q->bmRequestType == 0x40 && q->bRequest == 0x40 && q->wLength == 0) return tud_control_status(rhport, q);
	return false;
}

void tud_umount_cb(void) { ipod_reset(0); }
void tud_suspend_cb(bool wakeup) { (void)wakeup; ipod_reset(0); }

// ---- TinyUSB runs in an interrupt of low priority, so that decoding does not
// delay the next packet of sound. It has to be ready within 1 ms.

static uint8_t soft_irq;
static void soft_handler(void) {
	tud_task();
	if (active && to_car.rd != to_car.w && usbd_edpt_ready(0, EP_HID)) {
		__dmb();
		report_t *r = &to_car.r[to_car.rd % QUEUE];
		uint8_t len = r->len;
		memcpy(hid_buf, r->data, len);
		to_car.rd++;
		usbd_edpt_xfer(0, EP_HID, hid_buf, len);
	}
}
static void usb_happened(void) { irq_set_pending(soft_irq); }

void usb_init(const char *serial) {
	serial_number = serial;
	soft_irq = user_irq_claim_unused(true);
	irq_set_exclusive_handler(soft_irq, soft_handler);
	irq_set_priority(soft_irq, PICO_LOWEST_IRQ_PRIORITY);
	tud_init(0);
	irq_add_shared_handler(USBCTRL_IRQ, usb_happened, PICO_SHARED_IRQ_HANDLER_LOWEST_ORDER_PRIORITY);
	irq_set_enabled(soft_irq, true);
}

void usb_work(void) {
	if (to_car.rd != to_car.w) irq_set_pending(soft_irq);
}
