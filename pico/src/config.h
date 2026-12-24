#pragma once
#define DEFAULT_NAME "ipod-bt" // may be changed in CONFIG.TXT on the USB drive
#define BUFFER_MS 500          // sound kept in reserve against radio trouble

// Flash: program | logs of the last starts | link keys and settings (BTstack)
#define LOG_FLASH_OFFSET 0x180000
#define LOG_SLOT_SIZE 0x10000
#define LOG_SLOTS 4
