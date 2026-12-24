// Plays a script to iap.c and prints everything it answers. The same script
// goes to the Go version, see compare.sh.
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../src/iap.h"

static uint32_t now = 1000000;
uint32_t iap_now(void) { return now; }
void iap_log(const char *f, ...) { (void)f; }
void iap_action(action_t a) { printf("  ! %s\n", action_name(a)); }
void iap_out(const uint8_t *p, size_t n) {
	uint8_t w[400];
	size_t m = iap_wrap(w, p, n);
	printf("  > ");
	for (size_t i = 0; i < m; i++) printf("%02x", w[i]);
	printf("\n");
}

int main(void) {
	static char line[8192];
	iap_init("ipod-bt", "123");
	while (fgets(line, sizeof line, stdin)) {
		line[strcspn(line, "\n")] = 0;
		printf("%s\n", line);
		if (line[0] == 'T') { now += atoi(line + 2); iap_tick(); }
		else if (line[0] == 'R') iap_reset();
		else if (line[0] == 'F') {
			uint8_t f[4096];
			size_t n = 0;
			for (char *p = line + 2; p[0] && p[1]; p += 2) { unsigned v; sscanf(p, "%2x", &v); f[n++] = v; }
			iap_frame(f, n);
		} else if (line[0] == 'S') { // S|connected|device|status|title|artist|album|genre|ms|shuffle|repeat|position
			player_state_t s = {0};
			char *f[12], *p = line;
			for (int i = 0; i < 12; i++) f[i] = p ? strsep(&p, "|") : "";
			s.connected = atoi(f[1]); strncpy(s.device, f[2], 63); s.status = atoi(f[3]);
			strncpy(s.title, f[4], 250); strncpy(s.artist, f[5], 250); strncpy(s.album, f[6], 250); strncpy(s.genre, f[7], 63);
			s.duration = atoi(f[8]); s.shuffle = atoi(f[9]); s.repeat = atoi(f[10]); s.position = atoi(f[11]); s.position_at = now;
			iap_set_state(&s);
		}
	}
	return 0;
}
