#include "audio.h"

#include <math.h>
#include <string.h>

#include "btstack.h"
#include "config.h"
#include "hardware/sync.h"
#include "log.h"
#include "pico/stdlib.h"

#define RATE 44100
#define TARGET (RATE / 1000 * BUFFER_MS) // samples in reserve
#define FRAME_SAMPLES 128

volatile audio_stats_t audio_stats;

// ---- compressed sound: one writer on core 0, one reader on core 1

#define SBC_BYTES 45056 // about a second, a power of two would not fit
static uint8_t sbc[SBC_BYTES];
static volatile uint32_t sbc_w, sbc_r;     // positions, only ever move forward modulo SBC_BYTES
static volatile uint32_t samples_in, samples_out;
static volatile uint32_t flush_wanted, flush_done;

static uint32_t sbc_used(void) {
	uint32_t w = sbc_w, r = sbc_r;
	return w >= r ? w - r : SBC_BYTES - r + w;
}

void audio_push(const uint8_t *p, uint32_t len, uint32_t count) {
	if (len + 1 > SBC_BYTES - sbc_used()) {
		audio_stats.overruns++;
		return;
	}
	uint32_t w = sbc_w, first = MIN(len, SBC_BYTES - w);
	memcpy(sbc + w, p, first);
	memcpy(sbc, p + first, len - first);
	__dmb();
	sbc_w = (w + len) % SBC_BYTES;
	samples_in += count * FRAME_SAMPLES;
}

void audio_flush(void) { flush_wanted++; }

static uint8_t peek(uint32_t i) {
	i += sbc_r;
	return sbc[i >= SBC_BYTES ? i - SBC_BYTES : i];
}

// frame_len of the next frame, 0 if there is none that is complete.
static uint32_t frame_len(void) {
	uint32_t used = sbc_used();
	if (used < 4) return 0;
	uint8_t h = peek(1), bitpool = peek(2);
	if (peek(0) != 0x9c || !(h & 1)) { // lost track, start all over
		sbc_r = sbc_w;
		samples_out = samples_in;
		audio_stats.bad++;
		return 0;
	}
	uint32_t blocks = ((h >> 4 & 3) + 1) * 4, mode = h >> 2 & 3; // mono, dual, stereo, joint
	uint32_t bits = mode == 0 || mode == 1 ? blocks * bitpool * (mode + 1) : blocks * bitpool + (mode == 3 ? 8 : 0);
	uint32_t len = 4 + (mode ? 8 : 4) + (bits + 7) / 8;
	return used >= len ? len : 0;
}

static void skip(uint32_t len) {
	uint32_t r = sbc_r + len;
	sbc_r = r >= SBC_BYTES ? r - SBC_BYTES : r;
	samples_out += FRAME_SAMPLES;
}

static int32_t level(void) { return (int32_t)(samples_in - samples_out); }

// ---- decoded sound, for the interrupt

#define PCM_FRAMES 2048
static uint32_t pcm[PCM_FRAMES]; // left and right in one
static volatile uint32_t pcm_w, pcm_r; // free running
static volatile bool usb_on;
static volatile uint32_t last_packet;
static volatile uint8_t starting;
static int32_t last_l, last_r, fade_in;

// The rate of the car's clock: 441 frames in 10 packets.
uint32_t __not_in_flash_func(audio_packet)(uint8_t *dst) {
	static uint8_t cycle;
	uint32_t n = 44, *d = (uint32_t *)dst, r = pcm_r, have = pcm_w - r;
	if (++cycle == 10) cycle = 0, n = 45;
	for (uint32_t i = 0; i < n; i++) {
		if (i < have) {
			uint32_t v = pcm[(r + i) % PCM_FRAMES];
			last_l = (int16_t)v, last_r = (int32_t)v >> 16;
			if (fade_in < 256) {
				last_l = last_l * fade_in >> 8, last_r = last_r * fade_in >> 8;
				fade_in++;
			}
		} else { // no click when it ends
			last_l -= last_l / 32 + (last_l > 0) - (last_l < 0);
			last_r -= last_r / 32 + (last_r > 0) - (last_r < 0);
			fade_in = 0;
		}
		d[i] = (uint16_t)last_l | (uint32_t)last_r << 16;
	}
	pcm_r = r + MIN(n, have);
	uint32_t t = time_us_32(), waited = t - last_packet;
	last_packet = t;
	if (starting) starting--; // the car takes its time
	else if (waited > 1500) {
		audio_stats.late++;
		audio_stats.last_late = waited;
		audio_stats.late_at = t;
		if (waited > audio_stats.latest) audio_stats.latest = waited;
	}
	audio_stats.packets++;
	return n * 4;
}

void audio_streaming(bool on) {
	starting = 2;
	usb_on = on;
	last_packet = time_us_32();
}

// ---- resampling: phone and car have clocks of their own

#define TAPS 24
#define PHASES 128
static int16_t filter[PHASES + 1][TAPS];
static int32_t hist[TAPS - 1 + FRAME_SAMPLES][2];
static uint32_t phase; // 0.32 fixed point
static uint32_t ahead; // input samples used of the next block
static int32_t step;   // deviation from 1, in units of 2^-32

static float bessel(float x) {
	float sum = 1, term = 1;
	for (int k = 1; k < 20; k++) sum += term *= (x / 2 / k) * (x / 2 / k);
	return sum;
}

static void make_filter(void) {
	const float beta = 7, pi = 3.14159265f;
	for (int p = 0; p <= PHASES; p++) {
		int32_t sum = 0;
		for (int t = 0; t < TAPS; t++) {
			float x = t - (TAPS / 2 - 1) - (float)p / PHASES, w = x / (TAPS / 2);
			float s = fabsf(x) < 1e-6f ? 1 : sinf(pi * x) / (pi * x);
			float k = fabsf(w) >= 1 ? 0 : bessel(beta * sqrtf(1 - w * w)) / bessel(beta);
			filter[p][t] = lroundf(s * k * 16384);
			sum += filter[p][t];
		}
		filter[p][TAPS / 2 - 1 + (p > PHASES / 2)] += 16384 - sum;
	}
}

static inline int32_t clip(int32_t v) { return v > 32767 ? 32767 : v < -32768 ? -32768 : v; }

static void __not_in_flash_func(resample)(const int16_t *in, uint32_t n, uint32_t channels) {
	for (uint32_t i = 0; i < n; i++) {
		hist[TAPS - 1 + i][0] = in[i * channels];
		hist[TAPS - 1 + i][1] = in[i * channels + channels - 1];
	}
	uint32_t w = pcm_w, ph = phase;
	const int32_t st = step;
	uint32_t i = ahead;
	while (i < n) {
		const int32_t (*h)[2] = (const int32_t (*)[2])&hist[i];
		const int16_t *a = filter[ph >> 25], *b = filter[(ph >> 25) + 1];
		const int32_t frac = ph >> 10 & 0x7fff;
		int32_t l = 8192, r = 8192;
		for (int t = 0; t < TAPS; t++) {
			int32_t c = a[t] + ((b[t] - a[t]) * frac >> 15);
			l += h[t][0] * c;
			r += h[t][1] * c;
		}
		pcm[w++ % PCM_FRAMES] = (uint16_t)clip(l >> 14) | (uint32_t)clip(r >> 14) << 16;
		// one input sample further, plus or minus a little
		uint32_t old = ph;
		ph += st;
		i++;
		if (st >= 0 ? ph < old : false) i++;
		if (st < 0 && ph > old) i--;
	}
	ahead = i - n;
	phase = ph;
	pcm_w = w;
	memmove(hist, hist + n, sizeof *hist * (TAPS - 1));
}

// ---- main loop

static btstack_sbc_decoder_bluedroid_t decoder;
static const btstack_sbc_decoder_t *decode;
static bool playing;
static float integral, smooth, target;
static uint32_t settling;

static void decoded(int16_t *data, int n, int channels, int rate, void *context) {
	(void)rate, (void)context;
	resample(data, n, channels);
	audio_stats.decoded++;
}

// Keeps the reserve where it is after the first two seconds by playing a little
// faster or slower. That is about the clocks only, so it may take its time: 10 ms
// too much make it 0.013 % faster.
static void regulate(void) {
	float l = (float)level();
	if (settling) {
		settling--;
		smooth += l / 700;
		if (!settling) target = smooth;
	} else smooth += (l - smooth) / 700;
	float e = settling ? 0 : smooth - target;
	integral += e * (1e-9f / 344);
	integral = MAX(-0.001f, MIN(0.001f, integral));
	float d = MAX(-0.004f, MIN(0.004f, e * 3e-7f + integral));
	step = (int32_t)(d * 4294967296.f);
	audio_stats.ppm = (int32_t)(d * 1e6f);
	uint32_t ms = MAX(level(), 0) / (RATE / 1000);
	audio_stats.level_ms = ms;
	if (ms < audio_stats.level_min_ms) audio_stats.level_min_ms = ms;
}

void audio_init(void) {
	make_filter();
	decode = btstack_sbc_decoder_bluedroid_init_instance(&decoder);
	decode->configure(&decoder, SBC_MODE_STANDARD, decoded, NULL);
	audio_stats.busy_since = time_us_32();
}

bool audio_work(void) {
	uint32_t f = flush_wanted;
	if (f != flush_done) {
		sbc_r = sbc_w;
		samples_out = samples_in;
		playing = false;
		flush_done = f;
	}
	uint32_t last = last_packet; // read first, the interrupt may change it
	if (!usb_on || time_us_32() - last > 50000) {
		// Nobody listens. Keep the newest, to have a reserve at once.
		playing = false;
		pcm_r = pcm_w;
		uint32_t len;
		if (level() > TARGET && (len = frame_len())) skip(len);
		return false;
	}
	if (!playing) {
		if (level() < TARGET) return false;
		playing = true;
		smooth = 0;
		settling = 700;
		audio_stats.starts++;
		audio_stats.level_min_ms = 9999;
	}
	if (PCM_FRAMES - (pcm_w - pcm_r) < FRAME_SAMPLES + 8) return false;
	uint32_t len = frame_len();
	if (!len) {
		if (pcm_w == pcm_r) { // used up: collect a new reserve
			playing = false;
			audio_stats.underruns++;
		}
		return false;
	}
	uint32_t t0 = time_us_32();
	uint8_t frame[260];
	if (len <= sizeof frame) {
		uint32_t r = sbc_r, first = MIN(len, SBC_BYTES - r);
		memcpy(frame, sbc + r, first);
		memcpy(frame + first, sbc, len - first);
		decode->decode_signed_16(&decoder, 0, frame, len);
	}
	skip(len);
	regulate();
	audio_stats.busy_us += time_us_32() - t0;
	return true;
}
