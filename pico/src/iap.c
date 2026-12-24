// See iap.h, and ../ipod-bt/iapsrv for the reasons behind the answers.
#include "iap.h"

#include <string.h>

// The car sees a playlist of three with the current song in the middle.
#define PLAYLIST_LEN 3
#define CURRENT_TRACK 1

#define MAX_STRING 250       // bytes, without the final 0
#define SETUP_TIME 2000      // what a car sets that soon was not a button
#define BUTTON_TIMEOUT 1000  // a held button repeats its status every 30-100 ms
#define POSITION_INTERVAL 500
#define OBEY_TIME 1500       // how long the phone may take to play or pause

enum { LINGO_GENERAL = 0, LINGO_SIMPLE_REMOTE = 2, LINGO_DISPLAY_REMOTE = 3, LINGO_EXTENDED = 4, LINGO_AUDIO = 10 };
enum { OK = 0, FAILED = 2, BAD_PARAM = 4 };

// bits and codes of the notifications of the extended interface
enum { EV_EXTENDED = 1 << 1, EV_INDEX = 1 << 2, EV_MS = 1 << 3, EV_SEC = 1 << 4, EV_UID = 1 << 8,
	EV_SHORT = 1 << 0 | 1 << 2 | 1 << 3 | 1 << 5 };
enum { CH_INDEX = 1, CH_MS = 4, CH_EXTENDED = 6, CH_SEC = 7, CH_UID = 10 };
// kinds of information of the display remote
enum { INFO_MS = 0, INFO_INDEX = 1, INFO_STATUS = 3, INFO_SHUFFLE = 7, INFO_REPEAT = 8, INFO_SEC = 15 };
enum { DB_PLAYLIST = 1, DB_ARTIST, DB_ALBUM, DB_GENRE, DB_TRACK };

static const char *own_name = "", *own_serial = "";
static player_state_t state;
static bool extended_mode, db_tracks, engaged;
static action_t told; // the last ACT_PLAY or ACT_PAUSE
static uint32_t told_at;
static bool told_valid;
static uint32_t buttons, buttons_at;
static bool seeking;
static uint32_t ext_events, disp_events, changed;
static uint32_t last_pos, last_pos_at;
static bool last_pos_valid;

// ---- output

static uint8_t out[320];
static size_t out_len;

static void begin(uint8_t lingo, uint16_t cmd) {
	out_len = 0;
	out[out_len++] = lingo;
	if (lingo == LINGO_EXTENDED) out[out_len++] = cmd >> 8;
	out[out_len++] = cmd & 0xff;
}
static void put8(uint8_t v) { if (out_len < sizeof out) out[out_len++] = v; }
static void put16(uint16_t v) { put8(v >> 8); put8(v & 0xff); }
static void put32(uint32_t v) { put16(v >> 16); put16(v & 0xffff); }
static void put64(uint64_t v) { put32(v >> 32); put32((uint32_t)v); }
static void put_zero(int n) { while (n-- > 0) put8(0); }

// put_string cuts long ones between two characters.
static void put_string(const char *s) {
	size_t n = strlen(s);
	if (n > MAX_STRING) {
		n = MAX_STRING;
		while (n > 0 && ((uint8_t)s[n] & 0xc0) == 0x80) n--;
	}
	while (n--) put8((uint8_t)*s++);
	put8(0);
}
static void end(void) { iap_out(out, out_len); }

static void ack_general(uint8_t status, uint8_t cmd) { begin(LINGO_GENERAL, 2); put8(status); put8(cmd); end(); }
static void ack_remote(uint8_t status, uint8_t cmd) { begin(LINGO_SIMPLE_REMOTE, 1); put8(status); put8(cmd); end(); }
static void ack_display(uint8_t status, uint8_t cmd) { begin(LINGO_DISPLAY_REMOTE, 0); put8(status); put8(cmd); end(); }
static void ack_ext(uint8_t status, uint16_t cmd) { begin(LINGO_EXTENDED, 1); put8(status); put16(cmd); end(); }

size_t iap_wrap(uint8_t *dst, const uint8_t *packet, size_t len) {
	size_t n = 0;
	dst[n++] = 0x55;
	if (len >= 253) { // the longer form
		dst[n++] = 0;
		dst[n++] = len >> 8;
	}
	dst[n++] = len & 0xff;
	memcpy(dst + n, packet, len);
	n += len;
	uint8_t sum = 0;
	for (size_t i = 1; i < n; i++) sum += dst[i];
	dst[n++] = -sum;
	return n;
}

// ---- what gets displayed, the title is never empty

static const char *title_of(const player_state_t *s) {
	if (!s->connected) return own_name;
	if (s->title[0]) return s->title;
	return s->artist[0] ? "Unknown" : "Bluetooth Audio";
}
static const char *artist_of(const player_state_t *s) {
	if (!s->connected) return "Waiting for Bluetooth";
	return !s->title[0] && !s->artist[0] ? s->device : s->artist;
}
static const char *album_of(const player_state_t *s) { return s->connected ? s->album : ""; }
static const char *genre_of(const player_state_t *s) { return s->connected ? s->genre : ""; }
static uint32_t duration_of(const player_state_t *s) { return s->connected ? s->duration : 0; }

static uint64_t hash(uint64_t h, const char *s, size_t n) {
	while (n--) h = (h ^ (uint8_t)*s++) * 0x100000001b3ull;
	return h;
}
// track_uid tells songs apart. Cars may keep what they know about one.
static uint64_t track_uid(void) {
	const char *t = title_of(&state), *a = artist_of(&state), *b = album_of(&state);
	uint64_t h = hash(0xcbf29ce484222325ull, t, strlen(t) + 1);
	h = hash(h, a, strlen(a) + 1);
	return hash(h, b, strlen(b));
}

static uint32_t position_of(const player_state_t *s) {
	uint32_t pos = s->position;
	if (s->status == PLAYER_PLAYING) {
		int32_t d = (int32_t)(iap_now() - s->position_at);
		if (d > 0) pos += d;
	}
	return s->duration && pos > s->duration ? s->duration : pos;
}
static uint32_t position(void) { return position_of(&state); }

// Never "stopped": head units take it as the end of the playlist and tend to
// switch to another source.
static uint8_t play_status(const player_state_t *s) { return s->status == PLAYER_PLAYING ? 1 : 2; }

// ---- controls

const char *action_name(action_t a) {
	static const char *const names[] = {"play", "pause", "stop", "next", "previous", "fast forward", "rewind",
		"shuffle on", "shuffle off", "repeat off", "repeat one", "repeat all"};
	return names[a];
}

static void act(action_t a) {
	iap_log("car: %s", action_name(a));
	if (a == ACT_PLAY || a == ACT_PAUSE) {
		told = a;
		told_at = iap_now();
		told_valid = true;
	}
	iap_action(a);
}

// playing is what the phone does, or is about to do.
static bool playing(void) {
	if (told_valid && iap_now() - told_at < OBEY_TIME) return told == ACT_PLAY;
	return state.status == PLAYER_PLAYING;
}
static void play_pause(void) { act(playing() ? ACT_PAUSE : ACT_PLAY); }
static void seek(action_t a) { seeking = true; act(a); }
static void end_seek(void) {
	if (!seeking) return;
	seeking = false;
	act(ACT_PLAY); // AVRCP ends a seek this way
}

// select_track makes the best out of an index into the made up playlist.
static void select_track(uint32_t index) {
	bool was_playing = playing();
	if (index > CURRENT_TRACK) act(ACT_NEXT);
	else if (index < CURRENT_TRACK) act(ACT_PREVIOUS);
	// Some head units pause before they select and expect it to play
	if (index == CURRENT_TRACK || !was_playing) act(ACT_PLAY);
}

// Some cars know "repeat" only as on or off, and set theirs without being asked
// when they connect: a 2012 Chevrolet Cruze says "all" and means "not this song".
// That would change the phone every time. Leave the phone alone then, and make
// all three modes available with two: "on" repeats the song, "off" goes back and
// forth between off and all. A 2020 Bolt has three and sets none by itself.
static bool two_modes;
static uint8_t repeat_seen;          // modes the car has set, one bit each
static uint8_t repeat_far, repeat_on; // last one of off and all, of all and one
static uint32_t setup_at;
static bool setup;

static bool knows_one(void) { return repeat_seen & 2 || !(repeat_seen & 1); }

static uint8_t set_repeat(uint8_t mode) {
	static const action_t actions[] = {ACT_REPEAT_OFF, ACT_REPEAT_ONE, ACT_REPEAT_ALL};
	if (mode > 2) return BAD_PARAM;
	if (setup && iap_now() - setup_at < SETUP_TIME) {
		two_modes = true;
		repeat_seen = 1u << mode;
		if (mode != 1) {
			iap_log("car: %s by itself, ignored", action_name(actions[mode]));
			return OK;
		}
	}
	repeat_seen |= 1u << mode;
	if (repeat_seen == 7) two_modes = false;
	if (two_modes) {
		if (knows_one()) mode = mode == 1 ? 1 : 2 - repeat_far;
		else if (mode == 2) mode = repeat_on = repeat_on == 2 ? 1 : 2;
	}
	if (mode != 1) repeat_far = mode;
	act(actions[mode]);
	return OK;
}

// told_repeat is the mode of the phone in terms of the car.
static uint8_t told_repeat(void) {
	if (!two_modes) return state.repeat;
	if (knows_one()) return state.repeat == 1 ? 1 : repeat_seen & 4 ? 2 : 0;
	return state.repeat ? 2 : 0;
}

static void reset_repeat(void) {
	two_modes = setup = false;
	repeat_seen = repeat_on = 0;
	repeat_far = state.repeat == 1 ? 0 : state.repeat;
}
static void set_shuffle(uint8_t mode) { act(mode ? ACT_SHUFFLE_ON : ACT_SHUFFLE_OFF); }

// ---- notifications

static bool begin_change(uint32_t event, uint8_t code) {
	if (!(ext_events & event)) return false;
	begin(LINGO_EXTENDED, 0x27);
	put8(code);
	return true;
}

static bool state_info(uint8_t info);

static void notify_display(uint8_t info) {
	changed |= 1u << info;
	if (!(disp_events & 1u << info)) return;
	begin(LINGO_DISPLAY_REMOTE, 0x09);
	put8(info);
	state_info(info);
	end();
}

static void notify_position(uint32_t pos) {
	bool seconds = pos / 1000 != (last_pos_valid ? last_pos / 1000 : 0);
	last_pos = pos;
	last_pos_at = iap_now();
	last_pos_valid = true;
	if (begin_change(EV_MS, CH_MS)) { put32(pos); end(); }
	notify_display(INFO_MS);
	if (seconds) {
		if (begin_change(EV_SEC, CH_SEC)) { put32(pos / 1000); end(); }
		notify_display(INFO_SEC);
	}
}

static void notify_track(void) {
	if (begin_change(EV_INDEX, CH_INDEX)) { put32(CURRENT_TRACK); end(); }
	if (begin_change(EV_UID, CH_UID)) { put64(track_uid()); end(); }
	notify_display(INFO_INDEX);
}

void iap_set_state(const player_state_t *new) {
	static player_state_t old; // too large for the stack
	old = state;
	state = *new;
	state.title[sizeof state.title - 1] = state.artist[sizeof state.artist - 1] = 0;
	state.album[sizeof state.album - 1] = state.genre[sizeof state.genre - 1] = state.device[sizeof state.device - 1] = 0;

	uint32_t a = old.duration, b = state.duration;
	if (strcmp(title_of(&old), title_of(&state)) || strcmp(artist_of(&old), artist_of(&state)) ||
			strcmp(album_of(&old), album_of(&state)))
		notify_track();
	else if ((a > b ? a - b : b - a) >= 1000)
		notify_track(); // makes the car fetch the length again

	if (play_status(&old) != play_status(&state)) {
		if (begin_change(EV_EXTENDED, CH_EXTENDED)) {
			put8(state.status == PLAYER_PLAYING ? 0x0a : 0x0b);
			end();
		}
		notify_display(INFO_STATUS);
	}
	if (old.shuffle != state.shuffle) notify_display(INFO_SHUFFLE);
	if (old.repeat != state.repeat) {
		if (state.repeat != 1) repeat_far = state.repeat;
		notify_display(INFO_REPEAT);
	}
	if (old.position != state.position || old.status != state.status) notify_position(position());
}

void iap_tick(void) {
	uint32_t now = iap_now();
	if (buttons && now - buttons_at > BUTTON_TIMEOUT) { // the release got lost
		uint32_t released = buttons;
		buttons = 0;
		if (released & (1u << 20 | 1u << 21)) end_seek();
	}
	if (last_pos_valid && now - last_pos_at < POSITION_INTERVAL) return;
	uint32_t pos = position();
	if (last_pos_valid && pos == last_pos) return;
	notify_position(pos);
}

// ---- general lingo

static uint32_t get32(const uint8_t *p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }

static void general(uint8_t cmd, const uint8_t *p, size_t n) {
	switch (cmd) {
	case 0x03: begin(LINGO_GENERAL, 0x04); put8(extended_mode); end(); break;
	case 0x05: case 0x06:
		if (cmd == 0x05) setup = true, setup_at = iap_now();
		if (extended_mode != (cmd == 0x05)) {
			begin(LINGO_GENERAL, 2); put8(6); put8(cmd); put32(300); end(); // busy, for so many ms
			extended_mode = cmd == 0x05;
			if (!extended_mode) ext_events = 0, db_tracks = false;
		}
		ack_general(OK, cmd);
		break;
	case 0x07: begin(LINGO_GENERAL, 0x08); put_string(own_name); end(); break;
	case 0x09: begin(LINGO_GENERAL, 0x0a); put8(1); put8(1); put8(2); end(); break;
	case 0x0b: begin(LINGO_GENERAL, 0x0c); put_string(own_serial); end(); break;
	case 0x0d: begin(LINGO_GENERAL, 0x0e); put32(0x00130000); put_string("MB147LL"); end(); break;
	case 0x0f: {
		static const uint8_t versions[][3] = {{0, 1, 7}, {2, 1, 2}, {3, 1, 5}, {4, 1, 13}, {10, 1, 3}};
		if (n < 1) break;
		for (size_t i = 0; i < sizeof versions / sizeof *versions; i++)
			if (versions[i][0] == p[0]) {
				begin(LINGO_GENERAL, 0x10);
				put8(p[0]); put8(versions[i][1]); put8(versions[i][2]);
				end();
				return;
			}
		ack_general(BAD_PARAM, cmd);
		break;
	}
	case 0x13: // IdentifyDeviceLingoes
		if (n < 12) break;
		ack_general(OK, cmd);
		if (get32(p + 8)) { begin(LINGO_GENERAL, 0x14); end(); } // who are you?
		break;
	case 0x15: { // the certificate of the car, nobody checks it
		if (n < 2 || (p[0] >= 2 && n < 4)) break;
		bool last = p[0] < 2 || p[2] >= p[3];
		if (last) { begin(LINGO_AUDIO, 0x02); end(); } // which sample rates?
		if (!last) { ack_general(OK, cmd); break; }
		begin(LINGO_GENERAL, 0x16); put8(0); end();
		if (p[0] >= 2) { begin(LINGO_GENERAL, 0x17); put_zero(21); end(); }
		break;
	}
	case 0x18: begin(LINGO_GENERAL, 0x19); put8(0); end(); break;
	case 0x1a: begin(LINGO_GENERAL, 0x1b); put8(1); put8(1); put8(0); put8(0); end(); break;
	case 0x1d:
		if (n < 21) break;
		begin(LINGO_GENERAL, 0x1e);
		for (int i = 0; i < 20; i++) put8(p[i]);
		end();
		break;
	case 0x24: begin(LINGO_GENERAL, 0x25); put64(1); end(); break;
	case 0x29:
		if (n < 1) break;
		begin(LINGO_GENERAL, 0x2a); put8(p[0]); put8(0); end();
		break;
	case 0x2b: if (n >= 3) ack_general(OK, cmd); break;
	case 0x01: case 0x20: case 0x21: case 0x22: case 0x26: case 0x2c: // do not exist
		ack_general(BAD_PARAM, cmd);
		break;
	}
}

// ---- simple remote: buttons

static void simple_remote(uint8_t cmd, const uint8_t *p, size_t n) {
	if ((cmd != 0 && cmd != 4) || n < 1) { ack_remote(BAD_PARAM, cmd); return; }
	uint32_t bits = 0;
	for (size_t i = 0; i < n && i < 4; i++) bits |= (uint32_t)p[i] << 8 * i;
	if (cmd == 4) {
		// the first 13 bits are the same as those of the context buttons
		bits &= 0x1fff;
		ack_remote(OK, cmd);
	}
	uint32_t pressed = bits & ~buttons, released = buttons & ~bits;
	buttons = bits;
	buttons_at = iap_now();

	if (pressed & 1u << 0) play_pause();
	if (pressed & 1u << 8) act(ACT_PLAY);
	if (pressed & (1u << 9 | 1u << 7 | 1u << 18)) act(ACT_PAUSE); // pause, stop, off
	if (pressed & (1u << 3 | 1u << 5 | 1u << 11)) act(ACT_NEXT); // track, album, chapter
	if (pressed & (1u << 4 | 1u << 6 | 1u << 12)) act(ACT_PREVIOUS);
	if (pressed & 1u << 15) set_shuffle(!state.shuffle);
	if (pressed & 1u << 16) act(state.repeat == 0 ? ACT_REPEAT_ALL : state.repeat == 2 ? ACT_REPEAT_ONE : ACT_REPEAT_OFF);
	if (pressed & 1u << 20) seek(ACT_FAST_FORWARD);
	if (pressed & 1u << 21) seek(ACT_REWIND);
	if (released & (1u << 20 | 1u << 21)) end_seek();
}

// ---- display remote

static bool state_info(uint8_t info) {
	switch (info) {
	case INFO_MS: put32(position()); break;
	case INFO_INDEX: put32(CURRENT_TRACK); break;
	case 2: put32(CURRENT_TRACK); put16(0); put16(0xffff); break; // chapter
	case INFO_STATUS: put8(play_status(&state)); break;
	case 4: put8(0); put8(255); break;         // volume
	case 5: put8(5); put8(255); break;         // power
	case 6: put32(0); break;                   // equalizer
	case INFO_SHUFFLE: put8(state.shuffle); break;
	case INFO_REPEAT: put8(told_repeat()); break;
	case 9: put16(2026); put8(1); put8(1); put8(0); put8(0); break; // there is no clock
	case 10: put_zero(3); break;               // alarm
	case 11: put8(255); break;                 // backlight
	case 12: case 13: case 14: put8(0); break; // hold, sound check, audiobook speed
	case INFO_SEC: put16(position() / 1000); break;
	case 16: put8(0); put8(255); put8(255); break; // volume again
	default: return false;
	}
	return true;
}

static uint8_t set_state_info(uint8_t info, const uint8_t *p, size_t n) {
	if (n == 0) return BAD_PARAM;
	switch (info) {
	case INFO_INDEX:
		if (n < 4 || get32(p) >= PLAYLIST_LEN) return BAD_PARAM;
		select_track(get32(p));
		return OK;
	case INFO_MS: case INFO_SEC:
		// Bluetooth has no way to jump to a position. Make the next tick
		// correct the display of the car.
		last_pos_valid = false;
		return FAILED;
	case INFO_STATUS:
		switch (p[0]) {
		case 0: case 2: act(ACT_PAUSE); return OK;
		case 1: act(ACT_PLAY); return OK;
		case 3: seek(ACT_FAST_FORWARD); return OK;
		case 4: seek(ACT_REWIND); return OK;
		case 5: end_seek(); return OK;
		}
		return BAD_PARAM;
	case INFO_SHUFFLE: set_shuffle(p[0]); return OK;
	case INFO_REPEAT: return set_repeat(p[0]);
	case 4: case 6: case 16: return OK; // the volume is up to the car
	}
	return FAILED;
}

static bool display_track_info(uint8_t info) {
	switch (info) {
	case 0: put32(0); put32(duration_of(&state)); put16(0); break;
	case 1: put32(0); put8(0); break; // chapter
	case 2: put_string(artist_of(&state)); break;
	case 3: put_string(album_of(&state)); break;
	case 4: put_string(genre_of(&state)); break;
	case 5: put_string(title_of(&state)); break;
	case 6: put8(0); break;           // composer
	case 7: put_zero(4); break;       // lyrics
	case 8: put8(8); break;           // artwork: none
	default: return false;
	}
	return true;
}

static void display_remote(uint8_t cmd, const uint8_t *p, size_t n) {
	static const uint8_t need[0x20] = {[0x00] = 2, [0x03] = 5, [0x06] = 4, [0x08] = 4, [0x0c] = 1, [0x0e] = 1,
		[0x11] = 4, [0x12] = 7, [0x1e] = 2, [0x1f] = 10};
	if (cmd >= sizeof need || n < need[cmd]) { ack_display(BAD_PARAM, cmd); return; }
	switch (cmd) {
	case 0x00: return;
	case 0x01: begin(LINGO_DISPLAY_REMOTE, 0x02); put32(0); break; // equalizer
	case 0x03: ack_display(get32(p) ? BAD_PARAM : OK, cmd); return;
	case 0x04: begin(LINGO_DISPLAY_REMOTE, 0x05); put32(1); break;
	case 0x06: begin(LINGO_DISPLAY_REMOTE, 0x07); put_string("Off"); break;
	case 0x08:
		disp_events = get32(p);
		changed = 0;
		ack_display(OK, cmd);
		return;
	case 0x0a: begin(LINGO_DISPLAY_REMOTE, 0x0b); put32(changed); changed = 0; break;
	case 0x0c:
		begin(LINGO_DISPLAY_REMOTE, 0x0d);
		put8(p[0]);
		if (!state_info(p[0])) { ack_display(BAD_PARAM, cmd); return; }
		break;
	case 0x0e: ack_display(set_state_info(p[0], p + 1, n - 1), cmd); return;
	case 0x0f:
		begin(LINGO_DISPLAY_REMOTE, 0x10);
		put8(play_status(&state)); put32(CURRENT_TRACK); put32(duration_of(&state)); put32(position());
		break;
	case 0x11: {
		uint32_t index = get32(p);
		ack_display(index < PLAYLIST_LEN ? OK : BAD_PARAM, cmd);
		if (index < PLAYLIST_LEN) select_track(index);
		return;
	}
	case 0x12:
		begin(LINGO_DISPLAY_REMOTE, 0x13);
		put8(p[0]);
		if (!display_track_info(p[0])) { ack_display(BAD_PARAM, cmd); return; }
		break;
	case 0x14: begin(LINGO_DISPLAY_REMOTE, 0x15); put32(PLAYLIST_LEN); break;
	case 0x16: begin(LINGO_DISPLAY_REMOTE, 0x17); break; // artwork: none
	case 0x1a: begin(LINGO_DISPLAY_REMOTE, 0x1b); put8(5); put8(255); break;
	case 0x1c: begin(LINGO_DISPLAY_REMOTE, 0x1d); put8(0); break;
	case 0x1e: ack_display(OK, cmd); return;
	case 0x1f: begin(LINGO_DISPLAY_REMOTE, 0x20); break;
	default: ack_display(BAD_PARAM, cmd); return;
	}
	end();
}

// ---- extended interface

static uint32_t record_count(uint8_t category) {
	switch (category) {
	case DB_PLAYLIST: return 2; // 0 is the iPod itself
	case DB_ARTIST: case DB_ALBUM: case DB_GENRE: return 1;
	case DB_TRACK: return PLAYLIST_LEN;
	}
	return 0;
}

// The first row is the current song: a 2020 Bolt always marks that one.
static const char *record_name(uint8_t category, uint32_t index) {
	static const char *const tracks[PLAYLIST_LEN] = {"Current song", "Next song", "Previous song"};
	const char *s;
	switch (category) {
	case DB_PLAYLIST: return index ? "Bluetooth" : own_name;
	case DB_ARTIST: s = artist_of(&state); return *s ? s : "Unknown Artist";
	case DB_ALBUM: s = album_of(&state); return *s ? s : "Unknown Album";
	case DB_GENRE: s = genre_of(&state); return *s ? s : "Unknown Genre";
	}
	return tracks[index % PLAYLIST_LEN];
}

static void select_record(uint8_t category, uint32_t index) {
	db_tracks = true;
	if (category == DB_TRACK && index < PLAYLIST_LEN) select_track((index + CURRENT_TRACK) % PLAYLIST_LEN);
}

static uint8_t play_control(uint8_t cmd) {
	switch (cmd) {
	case 0x01: play_pause(); break;
	case 0x02: case 0x0b: act(ACT_PAUSE); break;
	case 0x03: case 0x08: case 0x0c: act(ACT_NEXT); break;
	case 0x04: case 0x09: case 0x0d: act(ACT_PREVIOUS); break;
	case 0x05: seek(ACT_FAST_FORWARD); break;
	case 0x06: seek(ACT_REWIND); break;
	case 0x07: end_seek(); break;
	case 0x0a: act(ACT_PLAY); break;
	default: return BAD_PARAM;
	}
	return OK;
}

static bool ext_track_info(uint8_t info) {
	switch (info) {
	case 0: put32(0); put32(duration_of(&state)); put16(0); break;
	case 1: case 6: put8(0); break;       // podcast, composer
	case 2: put_zero(8); break;           // release date
	case 3: case 4: put_zero(4); break;   // description, lyrics
	case 5: put_string(genre_of(&state)); break;
	case 7: break;                        // artwork: none
	default: return false;
	}
	return true;
}

// One kind of information of RetPBTrackInfo. All of those a car asks for have
// to come, or it shows no title.
static bool pb_track_info(uint8_t kind) {
	switch (kind) {
	case 0: put32(0); break; // no chapters, artwork, lyrics or video
	case 1: put_string(title_of(&state)); break;
	case 2: put_string(artist_of(&state)); break;
	case 3: put_string(album_of(&state)); break;
	case 4: put_string(genre_of(&state)); break;
	case 5: put8(0); break;       // composer
	case 6: put32(duration_of(&state)); break;
	case 7: put64(track_uid()); break;
	case 8: put16(0); break;      // number of chapters
	case 9: put_zero(6); break;   // their times
	case 10: put_zero(3); break;  // and names
	case 12: put_zero(4); break;  // description
	case 19: put16(0); break;     // year
	default: return false;
	}
	return true;
}

static bool playing_track_info(const uint8_t *p, size_t n) {
	uint32_t first = get32(p), count = get32(p + 4);
	bool sent = false;
	if (first >= PLAYLIST_LEN) return false;
	if (count > PLAYLIST_LEN - first) count = PLAYLIST_LEN - first;
	for (uint32_t index = first; index < first + count; index++)
		for (size_t kind = 0; kind < (n - 8) * 8 && kind < 256; kind++) {
			if (!(p[8 + kind / 8] & 1 << kind % 8)) continue;
			begin(LINGO_EXTENDED, 0x43);
			put32(index);
			put8(kind);
			if (!pb_track_info(kind)) continue;
			end();
			sent = true;
		}
	return sent;
}

static void extended(uint16_t cmd, const uint8_t *p, size_t n) {
	static const uint8_t need[0x3c] = {[0x01] = 3, [0x04] = 4, [0x05] = 4, [0x07] = 4, [0x0b] = 1, [0x0c] = 7,
		[0x10] = 10, [0x17] = 5, [0x18] = 1, [0x1a] = 9, [0x20] = 4, [0x22] = 4, [0x24] = 4, [0x26] = 1,
		[0x28] = 4, [0x29] = 1, [0x2a] = 10, [0x2e] = 1, [0x31] = 1, [0x37] = 4, [0x38] = 6, [0x3b] = 1};
	if (cmd == 0x42) {
		if (n < 8 || !playing_track_info(p, n)) ack_ext(BAD_PARAM, cmd);
		return;
	}
	if (cmd >= sizeof need || n < need[cmd]) { ack_ext(BAD_PARAM, cmd); return; }
	switch (cmd) {
	case 0x01: return;
	case 0x02: begin(LINGO_EXTENDED, 0x03); put32(0xffffffff); put32(0); break; // chapters: none
	case 0x04: ack_ext(FAILED, cmd); return;
	case 0x05: begin(LINGO_EXTENDED, 0x06); put_zero(8); break;
	case 0x07: begin(LINGO_EXTENDED, 0x08); put8(0); break;
	case 0x09: begin(LINGO_EXTENDED, 0x0a); put8(0); break; // audiobook speed
	case 0x0b: ack_ext(OK, cmd); return;
	case 0x0c:
		begin(LINGO_EXTENDED, 0x0d);
		put8(p[0]);
		if (!ext_track_info(p[0])) { ack_ext(BAD_PARAM, cmd); return; }
		break;
	case 0x0e: begin(LINGO_EXTENDED, 0x0f); break;
	case 0x10: ack_ext(FAILED, cmd); return;
	case 0x12: begin(LINGO_EXTENDED, 0x13); put8(1); put8(13); break;
	case 0x14: begin(LINGO_EXTENDED, 0x15); put_string(own_name); break;
	case 0x16: db_tracks = true; ack_ext(OK, cmd); return;
	case 0x17: case 0x38: ack_ext(OK, cmd); select_record(p[0], get32(p + 1)); return;
	case 0x18: begin(LINGO_EXTENDED, 0x19); put32(record_count(p[0])); break;
	case 0x1a: {
		uint32_t first = get32(p + 1), count = get32(p + 5), last = record_count(p[0]);
		if (first >= last || count == 0) { ack_ext(BAD_PARAM, cmd); return; }
		if (count < last - first) last = first + count; // 0xffffffff is all
		for (uint32_t i = first; i < last; i++) {
			begin(LINGO_EXTENDED, 0x1b);
			put32(i);
			put_string(record_name(p[0], i));
			end();
		}
		return;
	}
	case 0x1c:
		begin(LINGO_EXTENDED, 0x1d);
		put32(duration_of(&state)); put32(position()); put8(play_status(&state));
		break;
	case 0x1e: begin(LINGO_EXTENDED, 0x1f); put32(CURRENT_TRACK); break;
	// Only the current song is known, the index is ignored.
	case 0x20: begin(LINGO_EXTENDED, 0x21); put_string(title_of(&state)); break;
	case 0x22: begin(LINGO_EXTENDED, 0x23); put_string(artist_of(&state)); break;
	case 0x24: begin(LINGO_EXTENDED, 0x25); put_string(album_of(&state)); break;
	case 0x26:
		if (n >= 4) ext_events = get32(p);
		else if (n == 1) ext_events = p[0] ? EV_SHORT : 0;
		else { ack_ext(BAD_PARAM, cmd); return; }
		ack_ext(OK, cmd);
		return;
	case 0x28: {
		uint32_t index = get32(p);
		ack_ext(OK, cmd);
		// After browsing the index is relative to the selection. Without, it
		// is another way to skip.
		if (!db_tracks && index < PLAYLIST_LEN) select_track(index);
		else if (!playing()) act(ACT_PLAY);
		db_tracks = false;
		return;
	}
	case 0x29: ack_ext(play_control(p[0]), cmd); return;
	case 0x2a: begin(LINGO_EXTENDED, 0x2b); break;
	case 0x2c: begin(LINGO_EXTENDED, 0x2d); put8(state.shuffle); break;
	case 0x2e: ack_ext(OK, cmd); set_shuffle(p[0]); return;
	case 0x2f: begin(LINGO_EXTENDED, 0x30); put8(told_repeat()); break;
	case 0x31: ack_ext(set_repeat(p[0]), cmd); return;
	case 0x32: ack_ext(OK, cmd); return;
	case 0x33: case 0x39: // display, black and white or color
		begin(LINGO_EXTENDED, cmd + 1);
		put16(640); put16(960); put8(cmd == 0x33 ? 1 : 2);
		break;
	case 0x35: begin(LINGO_EXTENDED, 0x36); put32(PLAYLIST_LEN); break;
	case 0x37: {
		uint32_t index = get32(p);
		ack_ext(index < PLAYLIST_LEN ? OK : BAD_PARAM, cmd);
		if (index < PLAYLIST_LEN) select_track(index);
		return;
	}
	case 0x3b:
		db_tracks = true;
		ack_ext(p[0] == 1 ? OK : FAILED, cmd);
		return;
	default: ack_ext(BAD_PARAM, cmd); return;
	}
	end();
}

// ---- input

static void packet(const uint8_t *p, size_t n) {
	if (n < 2) return;
	// everything newer than the iPod classic, and the greeting of iAP2
	if (p[0] == LINGO_GENERAL && (p[1] == 0x11 || p[1] >= 0x2d)) { ack_general(BAD_PARAM, p[1]); return; }
	if (p[0] != LINGO_GENERAL || p[1] == 0x18) engaged = true;
	switch (p[0]) {
	case LINGO_GENERAL: general(p[1], p + 2, n - 2); break;
	case LINGO_SIMPLE_REMOTE: simple_remote(p[1], p + 2, n - 2); break;
	case LINGO_DISPLAY_REMOTE: display_remote(p[1], p + 2, n - 2); break;
	case LINGO_EXTENDED: if (n >= 3) extended(p[1] << 8 | p[2], p + 3, n - 3); break;
	case LINGO_AUDIO:
		if (p[1] == 0x03) { begin(LINGO_AUDIO, 0x04); put32(44100); put32(0); put32(0); end(); }
		break;
	}
}

void iap_frame(const uint8_t *f, size_t len) {
	for (;;) {
		while (len && *f != 0x55) f++, len--;
		if (len < 4) return;
		f++, len--;
		size_t head = 1, n = f[0];
		if (n == 0) head = 3, n = f[1] << 8 | f[2];
		if (len < head + n + 1) return;
		uint8_t sum = 0;
		for (size_t i = 0; i < head + n + 1; i++) sum += f[i];
		if (sum) return;
		packet(f + head, n);
		f += head + n + 1;
		len -= head + n + 1;
	}
}

void iap_reset(void) {
	buttons = 0;
	seeking = extended_mode = db_tracks = engaged = told_valid = false;
	ext_events = disp_events = changed = 0;
	reset_repeat();
}

void iap_init(const char *name, const char *serial) {
	own_name = name;
	own_serial = serial;
	memset(&state, 0, sizeof state);
	last_pos = 0;
	last_pos_at = iap_now() - POSITION_INTERVAL;
	last_pos_valid = true;
	iap_reset();
}

bool iap_engaged(void) { return engaged; }
