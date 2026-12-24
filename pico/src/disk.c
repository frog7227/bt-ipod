// The first USB configuration of an iPod is a disk. A PC selects that one, and
// finds the logs and the name to be changed on it. Cars take the second one.
#include <stdio.h>
#include <string.h>

#include "bt.h"
#include "log.h"
#include "pico/stdlib.h"
#include "tusb.h"
#include "config.h"

#define SECTOR 512
#define SECTORS 1024
#define FAT 1       // 3 sectors, FAT12, one sector per cluster
#define ROOT 4      // 1 sector
#define DATA 5      // cluster 2

typedef struct { char name[12]; const uint8_t *data; uint32_t len, first; } file_t;
static file_t files[1 + LOG_SLOTS];
static char config[120];
static int count;

static void look(void) {
	snprintf(config, sizeof config, "NAME=%s\r\n\r\nThe name for Bluetooth, up to 30 characters. Save, then unplug.\r\n", bt_name());
	files[0] = (file_t){"CONFIG  TXT", (const uint8_t *)config, strlen(config), 2};
	count = 1;
	uint32_t next = 3;
	for (uint32_t age = 1; age <= LOG_SLOTS; age++) { // the current one is about this PC
		uint32_t len;
		const uint8_t *text = log_slot(age, &len);
		if (!text || !len) continue;
		file_t *f = &files[count++];
		snprintf(f->name, sizeof f->name, "LOG%lu    TXT", (unsigned long)age);
		f->data = text, f->len = len, f->first = next;
		next += (len + SECTOR - 1) / SECTOR;
	}
}

static uint16_t fat_entry(uint32_t cluster) {
	if (cluster < 2) return cluster ? 0xfff : 0xff8;
	for (int i = 0; i < count; i++) {
		uint32_t last = files[i].first + (files[i].len + SECTOR - 1) / SECTOR - 1;
		if (cluster >= files[i].first && cluster <= last) return cluster == last ? 0xfff : cluster + 1;
	}
	return 0;
}

static void sector(uint32_t lba, uint8_t *b) {
	memset(b, 0, SECTOR);
	if (lba == 0) {
		static const uint8_t boot[] = {0xeb, 0x3c, 0x90, 'M', 'S', 'D', 'O', 'S', '5', '.', '0', SECTOR & 0xff, SECTOR >> 8, 1, 1, 0,
			1, 16, 0, SECTORS & 0xff, SECTORS >> 8, 0xf8, 3, 0, 1, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x80, 0, 0x29, 0x78, 0x56, 0x34, 0x12,
			'I', 'P', 'O', 'D', 'B', 'T', ' ', ' ', ' ', ' ', ' ', 'F', 'A', 'T', '1', '2', ' ', ' ', ' '};
		memcpy(b, boot, sizeof boot);
		b[510] = 0x55, b[511] = 0xaa;
	} else if (lba < ROOT) {
		for (uint32_t i = 0; i < SECTOR; i++) {
			uint32_t at = (lba - FAT) * SECTOR + i, pair = at / 3 * 2;
			uint32_t v = fat_entry(pair) | (uint32_t)fat_entry(pair + 1) << 12;
			b[i] = v >> 8 * (at % 3);
		}
	} else if (lba == ROOT) {
		memcpy(b, "IPODBT     \x08", 12);
		for (int i = 0; i < count; i++) {
			uint8_t *e = b + 32 * (i + 1);
			memcpy(e, files[i].name, 11);
			e[11] = i ? 0x01 : 0x20; // logs are read only
			e[24] = 0x21, e[25] = 0x5a; // some date
			e[26] = files[i].first, e[27] = files[i].first >> 8;
			memcpy(e + 28, &files[i].len, 4);
		}
	} else {
		uint32_t cluster = lba - DATA + 2;
		for (int i = 0; i < count; i++) {
			uint32_t n = (files[i].len + SECTOR - 1) / SECTOR;
			if (cluster < files[i].first || cluster >= files[i].first + n) continue;
			uint32_t at = (cluster - files[i].first) * SECTOR;
			memcpy(b, files[i].data + at, MIN(SECTOR, files[i].len - at));
		}
	}
}

void tud_msc_inquiry_cb(uint8_t lun, uint8_t vendor[8], uint8_t product[16], uint8_t rev[4]) {
	(void)lun;
	memcpy(vendor, "Apple   ", 8);
	memcpy(product, "iPod            ", 16);
	memcpy(rev, "1.62", 4);
	look();
}
bool tud_msc_test_unit_ready_cb(uint8_t lun) { (void)lun; return true; }
void tud_msc_capacity_cb(uint8_t lun, uint32_t *n, uint16_t *size) { (void)lun; *n = SECTORS; *size = SECTOR; }
bool tud_msc_is_writable_cb(uint8_t lun) { (void)lun; return true; }

int32_t tud_msc_read10_cb(uint8_t lun, uint32_t lba, uint32_t offset, void *buf, uint32_t size) {
	(void)lun;
	if (lba >= SECTORS || offset || size < SECTOR) return -1;
	sector(lba, buf);
	return SECTOR;
}

// Nothing is stored but the name, wherever on the disk the PC puts it.
int32_t tud_msc_write10_cb(uint8_t lun, uint32_t lba, uint32_t offset, uint8_t *buf, uint32_t size) {
	(void)lun, (void)lba;
	if (offset == 0 && size > 6 && !memcmp(buf, "NAME=", 5)) {
		char name[31] = "";
		for (uint32_t i = 0; i < 30 && 5 + i < size && buf[5 + i] >= ' '; i++) name[i] = buf[5 + i], name[i + 1] = 0;
		if (name[0]) bt_rename(name);
	}
	return size;
}
int32_t tud_msc_scsi_cb(uint8_t lun, uint8_t const cmd[16], void *buf, uint16_t size) {
	(void)cmd, (void)buf, (void)size;
	tud_msc_set_sense(lun, SCSI_SENSE_ILLEGAL_REQUEST, 0x20, 0);
	return -1;
}
