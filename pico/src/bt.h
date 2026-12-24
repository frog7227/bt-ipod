// Bluetooth: the phone. Runs on core 0.
#pragma once
#include <stdbool.h>

const char *bt_load_name(void);  // after cyw43_arch_init
const char *bt_name(void);
void bt_rename(const char *name); // any core, takes effect at the next start
void bt_start(void);
bool bt_playing(void);
