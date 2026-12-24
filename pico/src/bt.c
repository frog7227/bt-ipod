#include "bt.h"

#include <inttypes.h>
#include <string.h>

#include "audio.h"
#include "btstack.h"
#include "btstack_tlv.h"
#include "config.h"
#include "iap.h"
#include "log.h"
#include "pico/cyw43_arch.h"
#include "pico/stdlib.h"
#include "usb.h"

void main_tick(void);

#define TAG_NAME 0x49504e4d // IPNM
#define TAG_LAST 0x49504c41 // IPLA

static char name[31] = DEFAULT_NAME;
static char new_name[31];
static volatile bool rename_wanted;

static btstack_packet_callback_registration_t hci_registration;
static btstack_timer_source_t timer;
static uint8_t sink_sdp[150], target_sdp[150], controller_sdp[200], id_sdp[100];

// SBC at 44.1 kHz only, which is what the car gets. Up to bitpool 53, that is
// 328 kbit/s and the most phones offer.
static uint8_t capabilities[] = {(AVDTP_SBC_44100 << 4) | 0x0f, 0xff, 2, 53};
static uint8_t configuration[4];
static uint8_t seid;

static bool up;
static bd_addr_t phone, last_phone;
static bool have_last;
static uint16_t a2dp_cid, avrcp_cid;
static bool connecting, streaming;
static uint32_t retry_at, avrcp_at;
static int attempts;

static player_state_t state, incoming;
static bool seeking;

// Requests to the phone, one at a time
static bool want_events, want_info, want_status, want_modes;
static uint32_t status_at, info_at;
static bool info_pending;
static uint16_t events;
static action_t actions[8];
static unsigned actions_w, actions_r;

static uint32_t now(void) { return to_ms_since_boot(get_absolute_time()); }
static bool due(uint32_t at) { return (int32_t)(now() - at) >= 0; }

const char *bt_name(void) { return name; }

static bool tlv(const btstack_tlv_t **impl, void **context) {
	*impl = NULL;
	btstack_tlv_get_instance(impl, context);
	return *impl != NULL;
}

const char *bt_load_name(void) {
	const btstack_tlv_t *impl;
	void *context;
	char b[31] = "";
	if (tlv(&impl, &context) && impl->get_tag(context, TAG_NAME, (uint8_t *)b, 30) > 0 && b[0]) strcpy(name, b);
	return name;
}

void bt_rename(const char *n) {
	strncpy(new_name, n, 30);
	rename_wanted = true;
}

static void publish(void) { iap_set_state(&state); }

// The door is open as long as there is no phone.
static void door(void) {
	bool open = !a2dp_cid && !connecting;
	gap_discoverable_control(open);
	gap_connectable_control(open);
}

// ---- the phone's player

void iap_action(action_t a) {
	if (actions_w - actions_r < 8) actions[actions_w++ % 8] = a;
}

static uint8_t perform(action_t a) {
	if (a == ACT_PLAY && seeking) {
		uint8_t s = avrcp_controller_release_press_and_hold_cmd(avrcp_cid);
		if (s == ERROR_CODE_SUCCESS) seeking = false;
		return s;
	}
	switch (a) {
	case ACT_PLAY: return avrcp_controller_play(avrcp_cid);
	case ACT_PAUSE: return avrcp_controller_pause(avrcp_cid);
	case ACT_STOP: return avrcp_controller_stop(avrcp_cid);
	case ACT_NEXT: return avrcp_controller_forward(avrcp_cid);
	case ACT_PREVIOUS: return avrcp_controller_backward(avrcp_cid);
	case ACT_FAST_FORWARD: seeking = true; return avrcp_controller_press_and_hold_fast_forward(avrcp_cid);
	case ACT_REWIND: seeking = true; return avrcp_controller_press_and_hold_rewind(avrcp_cid);
	case ACT_SHUFFLE_ON: return avrcp_controller_set_shuffle_mode(avrcp_cid, AVRCP_SHUFFLE_MODE_ALL_TRACKS);
	case ACT_SHUFFLE_OFF: return avrcp_controller_set_shuffle_mode(avrcp_cid, AVRCP_SHUFFLE_MODE_OFF);
	case ACT_REPEAT_OFF: return avrcp_controller_set_repeat_mode(avrcp_cid, AVRCP_REPEAT_MODE_OFF);
	case ACT_REPEAT_ONE: return avrcp_controller_set_repeat_mode(avrcp_cid, AVRCP_REPEAT_MODE_SINGLE_TRACK);
	case ACT_REPEAT_ALL: return avrcp_controller_set_repeat_mode(avrcp_cid, AVRCP_REPEAT_MODE_ALL_TRACKS);
	}
	return ERROR_CODE_SUCCESS;
}

// Repeat and shuffle only: the phone may refuse if asked for more.
static uint8_t ask_modes(void) {
	static const uint8_t ids[] = {2, 2, 3};
	return avrcp_controller_send_custom_command(avrcp_cid, AVRCP_CTYPE_STATUS, AVRCP_SUBUNIT_TYPE_PANEL, AVRCP_SUBUNIT_ID,
		AVRCP_PDU_ID_GET_CURRENT_PLAYER_APPLICATION_SETTING_VALUE, BT_SIG_COMPANY_ID, ids, sizeof ids);
}

static void ask_phone(void) {
	if (!avrcp_cid) { actions_r = actions_w; return; }
	uint8_t s;
	if (actions_r != actions_w) {
		action_t a = actions[actions_r % 8];
		if ((s = perform(a)) == ERROR_CODE_COMMAND_DISALLOWED) return; // busy
		if (s) log_line("bt: %s: error %02x", action_name(a), s);
		if (a >= ACT_SHUFFLE_ON) want_modes = true;
		actions_r++;
		return;
	}
	if (want_events) {
		if (!avrcp_controller_get_supported_events(avrcp_cid)) want_events = false;
	} else if (want_info && !info_pending) {
		if (!avrcp_controller_get_now_playing_info(avrcp_cid)) {
			memset(&incoming, 0, sizeof incoming);
			want_info = false;
		}
	} else if (want_status || due(status_at)) {
		if (!avrcp_controller_get_play_status(avrcp_cid)) {
			want_status = false;
			status_at = now() + 10000;
		}
	} else if (want_modes) {
		if (!ask_modes()) want_modes = false;
	}
}

static void set_status(uint8_t s) {
	uint8_t old = state.status;
	state.status = s == AVRCP_PLAYBACK_STATUS_PLAYING || s == AVRCP_PLAYBACK_STATUS_FWD_SEEK || s == AVRCP_PLAYBACK_STATUS_REV_SEEK ? PLAYER_PLAYING
		: s == AVRCP_PLAYBACK_STATUS_PAUSED ? PLAYER_PAUSED : PLAYER_STOPPED;
	if (old != state.status) log_line("bt: %s", state.status == PLAYER_PLAYING ? "playing" : state.status == PLAYER_PAUSED ? "paused" : "stopped");
}

static void copy(char *dst, size_t size, const uint8_t *src, size_t n) {
	if (n >= size) for (n = size - 1; n && (src[n] & 0xc0) == 0x80;) n--; // not within a character
	memcpy(dst, src, n);
	dst[n] = 0;
}

// use_info takes over the details of a song once all of them are here.
static void use_info(void) {
	info_pending = false;
	if (strcmp(incoming.title, state.title) || strcmp(incoming.artist, state.artist)) {
		state.position = 0, state.position_at = now(); // until the phone tells
		log_line("bt: \"%s\" by \"%s\", %lu s", incoming.title, incoming.artist, (unsigned long)incoming.duration / 1000);
	}
	strcpy(state.title, incoming.title);
	strcpy(state.artist, incoming.artist);
	strcpy(state.album, incoming.album);
	strcpy(state.genre, incoming.genre);
	state.duration = incoming.duration;
	publish();
	want_status = true;
}

static void set_mode(uint8_t id, uint8_t value) {
	static uint8_t logged[2];
	if (id != 2 && id != 3) return;
	if (id == 2) state.repeat = value == 2 ? 1 : value >= 3 ? 2 : 0;
	if (id == 3) state.shuffle = value >= 2;
	if (logged[id - 2] == value) return;
	logged[id - 2] = value;
	if (id == 2) log_line("bt: repeat %s", state.repeat == 0 ? "off" : state.repeat == 1 ? "one" : "all");
	else log_line("bt: shuffle %s", state.shuffle ? "on" : "off");
}

static void on_controller(uint8_t type, uint16_t channel, uint8_t *p, uint16_t size) {
	(void)channel, (void)size;
	if (type != HCI_EVENT_PACKET || p[0] != HCI_EVENT_AVRCP_META || !avrcp_cid) return;
	switch (p[2]) {
	case AVRCP_SUBEVENT_GET_CAPABILITY_EVENT_ID:
		events |= 1 << avrcp_subevent_get_capability_event_id_get_event_id(p);
		break;
	case AVRCP_SUBEVENT_GET_CAPABILITY_EVENT_ID_DONE:
		log_line("bt: the phone reports events %04x", events);
		avrcp_controller_enable_notification(avrcp_cid, AVRCP_NOTIFICATION_EVENT_PLAYBACK_STATUS_CHANGED);
		avrcp_controller_enable_notification(avrcp_cid, AVRCP_NOTIFICATION_EVENT_TRACK_CHANGED);
		if (events & 1 << AVRCP_NOTIFICATION_EVENT_PLAYER_APPLICATION_SETTING_CHANGED)
			avrcp_controller_enable_notification(avrcp_cid, AVRCP_NOTIFICATION_EVENT_PLAYER_APPLICATION_SETTING_CHANGED);
		if (events & 1 << AVRCP_NOTIFICATION_EVENT_NOW_PLAYING_CONTENT_CHANGED)
			avrcp_controller_enable_notification(avrcp_cid, AVRCP_NOTIFICATION_EVENT_NOW_PLAYING_CONTENT_CHANGED);
		want_info = want_status = want_modes = true;
		break;
	case AVRCP_SUBEVENT_NOTIFICATION_PLAYBACK_STATUS_CHANGED:
		state.position = state.duration || state.status == PLAYER_PLAYING ? state.position + (state.status == PLAYER_PLAYING ? now() - state.position_at : 0) : 0;
		state.position_at = now();
		set_status(avrcp_subevent_notification_playback_status_changed_get_play_status(p));
		publish();
		want_status = true;
		break;
	case AVRCP_SUBEVENT_NOTIFICATION_TRACK_CHANGED:
	case AVRCP_SUBEVENT_NOTIFICATION_NOW_PLAYING_CONTENT_CHANGED:
		want_info = want_status = true;
		break;
	case AVRCP_SUBEVENT_NOTIFICATION_EVENT_PLAYER_APPLICATION_SETTING_CHANGED:
		set_mode(p[6], p[7]);
		publish();
		break;
	case AVRCP_SUBEVENT_CUSTOM_COMMAND_RESPONSE: {
		const uint8_t *d = avrcp_subevent_custom_command_response_get_params(p);
		uint16_t n = avrcp_subevent_custom_command_response_get_params_len(p);
		if (n) for (int i = 0; i < d[0] && 2 + 2 * i < n; i++) set_mode(d[1 + 2 * i], d[2 + 2 * i]);
		publish();
		break;
	}
	case AVRCP_SUBEVENT_PLAY_STATUS: {
		uint32_t pos = avrcp_subevent_play_status_get_song_position(p), len = avrcp_subevent_play_status_get_song_length(p);
		uint8_t s = avrcp_subevent_play_status_get_play_status(p);
		if (s != AVRCP_PLAYBACK_STATUS_ERROR) set_status(s);
		if (pos != 0xffffffff) state.position = pos, state.position_at = now();
		if (len && len != 0xffffffff && !state.duration) state.duration = len;
		publish();
		break;
	}
	case AVRCP_SUBEVENT_NOW_PLAYING_TITLE_INFO:
		copy(incoming.title, sizeof incoming.title, avrcp_subevent_now_playing_title_info_get_value(p), avrcp_subevent_now_playing_title_info_get_value_len(p));
		break;
	case AVRCP_SUBEVENT_NOW_PLAYING_ARTIST_INFO:
		copy(incoming.artist, sizeof incoming.artist, avrcp_subevent_now_playing_artist_info_get_value(p), avrcp_subevent_now_playing_artist_info_get_value_len(p));
		break;
	case AVRCP_SUBEVENT_NOW_PLAYING_ALBUM_INFO:
		copy(incoming.album, sizeof incoming.album, avrcp_subevent_now_playing_album_info_get_value(p), avrcp_subevent_now_playing_album_info_get_value_len(p));
		break;
	case AVRCP_SUBEVENT_NOW_PLAYING_GENRE_INFO:
		copy(incoming.genre, sizeof incoming.genre, avrcp_subevent_now_playing_genre_info_get_value(p), avrcp_subevent_now_playing_genre_info_get_value_len(p));
		break;
	case AVRCP_SUBEVENT_NOW_PLAYING_SONG_LENGTH_MS_INFO:
		incoming.duration = avrcp_subevent_now_playing_song_length_ms_info_get_song_length(p);
		if (incoming.duration == 0xffffffff) incoming.duration = 0;
		break;
	}
	// The library announces the end of the details, but not reliably
	if (p[2] >= AVRCP_SUBEVENT_NOW_PLAYING_TRACK_INFO && p[2] <= AVRCP_SUBEVENT_NOW_PLAYING_INFO_DONE) {
		info_pending = true;
		info_at = now() + 20;
	}
}

static void on_target(uint8_t type, uint16_t channel, uint8_t *p, uint16_t size) {
	(void)channel, (void)size;
	// Always full level, the volume is up to the car.
	if (type == HCI_EVENT_PACKET && p[0] == HCI_EVENT_AVRCP_META && p[2] == AVRCP_SUBEVENT_NOTIFICATION_VOLUME_CHANGED)
		log_line("bt: volume %d of 127, ignored", avrcp_subevent_notification_volume_changed_get_absolute_volume(p));
}

static void on_avrcp(uint8_t type, uint16_t channel, uint8_t *p, uint16_t size) {
	(void)channel, (void)size;
	if (type != HCI_EVENT_PACKET || p[0] != HCI_EVENT_AVRCP_META) return;
	switch (p[2]) {
	case AVRCP_SUBEVENT_CONNECTION_ESTABLISHED: {
		uint8_t status = avrcp_subevent_connection_established_get_status(p);
		if (status) {
			log_line("bt: no remote control, error %02x", status);
			avrcp_at = now() + 5000;
			break;
		}
		avrcp_cid = avrcp_subevent_connection_established_get_avrcp_cid(p);
		log_line("bt: remote control connected");
		// Phones that may set our volume do not turn down the sound themselves
		avrcp_target_support_event(avrcp_cid, AVRCP_NOTIFICATION_EVENT_VOLUME_CHANGED);
		avrcp_target_volume_changed(avrcp_cid, 127);
		events = 0;
		want_events = true;
		want_info = want_status = want_modes = false;
		status_at = now() + 10000;
		break;
	}
	case AVRCP_SUBEVENT_CONNECTION_RELEASED:
		log_line("bt: remote control gone");
		avrcp_cid = 0;
		break;
	}
}

// ---- sound

static void on_media(uint8_t id, uint8_t *p, uint16_t size) {
	(void)id;
	if (size < 14) return;
	uint32_t pos = 12 + 4 * (p[0] & 0x0f); // RTP
	if (size <= pos + 1) return;
	uint32_t count = p[pos] & 0x0f;
	static uint16_t expected;
	uint16_t number = p[2] << 8 | p[3];
	if (number != expected && audio_stats.received) audio_stats.lost++;
	expected = number + 1;
	audio_stats.received++;
	audio_push(p + pos + 1, size - pos - 1, count);
}

// Without a key the phone would be asked to pair, out of the blue.
static bool paired(bd_addr_t addr) {
	link_key_t key;
	link_key_type_t type;
	return gap_get_link_key_for_bd_addr(addr, key, &type);
}

static void remember(void) {
	const btstack_tlv_t *impl;
	void *context;
	if (have_last && !bd_addr_cmp(phone, last_phone)) return;
	bd_addr_copy(last_phone, phone);
	have_last = true;
	if (tlv(&impl, &context)) impl->store_tag(context, TAG_LAST, last_phone, 6);
}

static void gone(void) {
	a2dp_cid = 0;
	connecting = streaming = false;
	audio_flush();
	memset(&state, 0, sizeof state);
	publish();
	retry_at = now() + (attempts < 3 ? 5000 : 20000);
	door();
}

static void on_a2dp(uint8_t type, uint16_t channel, uint8_t *p, uint16_t size) {
	(void)channel, (void)size;
	if (type != HCI_EVENT_PACKET || p[0] != HCI_EVENT_A2DP_META) return;
	switch (p[2]) {
	case A2DP_SUBEVENT_SIGNALING_CONNECTION_ESTABLISHED:
		if (a2dp_subevent_signaling_connection_established_get_status(p)) {
			log_line("bt: connection failed, error %02x", a2dp_subevent_signaling_connection_established_get_status(p));
			gone();
			break;
		}
		a2dp_subevent_signaling_connection_established_get_bd_addr(p, phone);
		a2dp_cid = a2dp_subevent_signaling_connection_established_get_a2dp_cid(p);
		connecting = false;
		attempts = 0;
		log_line("bt: %s connected", bd_addr_to_str(phone));
		door();
		state.connected = true;
		publish();
		gap_remote_name_request(phone, 1, 0);
		avrcp_at = now() + 1500;
		remember();
		break;
	case A2DP_SUBEVENT_SIGNALING_MEDIA_CODEC_SBC_CONFIGURATION:
		log_line("bt: SBC, %d Hz, bitpool up to %d, channel mode %d", a2dp_subevent_signaling_media_codec_sbc_configuration_get_sampling_frequency(p),
			a2dp_subevent_signaling_media_codec_sbc_configuration_get_max_bitpool_value(p), a2dp_subevent_signaling_media_codec_sbc_configuration_get_channel_mode(p));
		break;
	case A2DP_SUBEVENT_STREAM_ESTABLISHED:
		if (a2dp_subevent_stream_established_get_status(p)) log_line("bt: no stream, error %02x", a2dp_subevent_stream_established_get_status(p));
		break;
	case A2DP_SUBEVENT_STREAM_STARTED:
		log_line("bt: sound starts");
		audio_flush();
		streaming = true;
		break;
	case A2DP_SUBEVENT_STREAM_SUSPENDED:
	case A2DP_SUBEVENT_STREAM_STOPPED:
	case A2DP_SUBEVENT_STREAM_RELEASED:
		log_line("bt: sound stops");
		streaming = false;
		audio_flush();
		break;
	case A2DP_SUBEVENT_SIGNALING_CONNECTION_RELEASED:
		log_line("bt: disconnected");
		gone();
		break;
	}
}

static void on_hci(uint8_t type, uint16_t channel, uint8_t *p, uint16_t size) {
	(void)channel, (void)size;
	if (type != HCI_EVENT_PACKET) return;
	bd_addr_t addr;
	switch (hci_event_packet_get_type(p)) {
	case BTSTACK_EVENT_STATE:
		if (btstack_event_state_get_state(p) != HCI_STATE_WORKING) break;
		gap_local_bd_addr(addr);
		log_line("bt: \"%s\" is up, address %s", name, bd_addr_to_str(addr));
		up = true;
		door();
		retry_at = now() + 500;
		cyw43_arch_gpio_put(CYW43_WL_GPIO_LED_PIN, 1);
		break;
	case HCI_EVENT_CONNECTION_COMPLETE:
		hci_event_connection_complete_get_bd_addr(p, addr);
		if (hci_event_connection_complete_get_status(p)) break;
		retry_at = now() + 10000; // the phone was faster, do not get in its way
		if (a2dp_cid && bd_addr_cmp(addr, phone)) {
			log_line("bt: %s has to wait, another phone is connected", bd_addr_to_str(addr));
			gap_disconnect(hci_event_connection_complete_get_connection_handle(p));
		}
		break;
	case HCI_EVENT_AUTHENTICATION_COMPLETE: {
		uint8_t s = hci_event_authentication_complete_get_status(p);
		if (!s) break;
		log_line("bt: authentication failed, error %02x", s);
		// The phone has forgotten us. Leave it alone until it comes itself.
		if ((s == ERROR_CODE_PIN_OR_KEY_MISSING || s == ERROR_CODE_AUTHENTICATION_FAILURE) && have_last) {
			gap_drop_link_key_for_bd_addr(last_phone);
			have_last = false;
		}
		break;
	}
	case HCI_EVENT_USER_CONFIRMATION_REQUEST:
		hci_event_user_confirmation_request_get_bd_addr(p, addr);
		if (a2dp_cid && bd_addr_cmp(addr, phone)) {
			log_line("bt: refused to pair with %s", bd_addr_to_str(addr));
			gap_ssp_confirmation_negative(addr);
		} else gap_ssp_confirmation_response(addr);
		break;
	case HCI_EVENT_PIN_CODE_REQUEST:
		hci_event_pin_code_request_get_bd_addr(p, addr);
		gap_pin_code_negative(addr);
		break;
	case HCI_EVENT_SIMPLE_PAIRING_COMPLETE:
		hci_event_simple_pairing_complete_get_bd_addr(p, addr);
		retry_at = now() + 10000;
		log_line("bt: pairing with %s: %s", bd_addr_to_str(addr), hci_event_simple_pairing_complete_get_status(p) ? "failed" : "ok");
		break;
	case HCI_EVENT_REMOTE_NAME_REQUEST_COMPLETE:
		hci_event_remote_name_request_complete_get_bd_addr(p, addr);
		if (hci_event_remote_name_request_complete_get_status(p) || bd_addr_cmp(addr, phone)) break;
		strncpy(state.device, hci_event_remote_name_request_complete_get_remote_name(p), sizeof state.device - 1);
		log_line("bt: this is \"%s\"", state.device);
		publish();
		break;
	case HCI_EVENT_DISCONNECTION_COMPLETE:
		log_line("bt: link closed, reason %02x", hci_event_disconnection_complete_get_reason(p));
		break;
	}
}

// ---- several times per second

static void tick(btstack_timer_source_t *t) {
	btstack_run_loop_set_timer(t, 5);
	btstack_run_loop_add_timer(t);
	main_tick();
	if (!up) return;
	if (rename_wanted) {
		const btstack_tlv_t *impl;
		void *context;
		rename_wanted = false;
		if (tlv(&impl, &context)) impl->store_tag(context, TAG_NAME, (uint8_t *)new_name, strlen(new_name));
		log_line("renamed to \"%s\"", new_name);
	}
	if (info_pending && due(info_at)) use_info();
	ask_phone();
	if (a2dp_cid && !avrcp_cid && due(avrcp_at)) {
		uint16_t cid;
		avrcp_at = now() + 10000;
		avrcp_connect(phone, &cid);
	}
	if (!a2dp_cid && !connecting && have_last && due(retry_at) && !paired(last_phone)) have_last = false;
	if (!a2dp_cid && !connecting && have_last && due(retry_at)) {
		attempts++;
		connecting = !a2dp_sink_establish_stream(last_phone, &a2dp_cid);
		a2dp_cid = 0; // not before it is established
		retry_at = now() + 20000;
	}
}

void bt_start(void) {
	const btstack_tlv_t *impl;
	void *context;
	have_last = tlv(&impl, &context) && impl->get_tag(context, TAG_LAST, last_phone, 6) == 6;

	l2cap_init();
	sdp_init();
	a2dp_sink_init();
	avrcp_init();
	avrcp_controller_init();
	avrcp_target_init();

	a2dp_sink_register_packet_handler(on_a2dp);
	a2dp_sink_register_media_handler(on_media);
	avdtp_stream_endpoint_t *endpoint = a2dp_sink_create_stream_endpoint(AVDTP_AUDIO, AVDTP_CODEC_SBC,
		capabilities, sizeof capabilities, configuration, sizeof configuration);
	seid = avdtp_local_seid(endpoint);
	avrcp_register_packet_handler(on_avrcp);
	avrcp_controller_register_packet_handler(on_controller);
	avrcp_target_register_packet_handler(on_target);

	a2dp_sink_create_sdp_record(sink_sdp, sdp_create_service_record_handle(), AVDTP_SINK_FEATURE_MASK_SPEAKER, NULL, NULL);
	sdp_register_service(sink_sdp);
	avrcp_controller_create_sdp_record(controller_sdp, sdp_create_service_record_handle(),
		1 << AVRCP_CONTROLLER_SUPPORTED_FEATURE_CATEGORY_PLAYER_OR_RECORDER, NULL, NULL);
	sdp_register_service(controller_sdp);
	avrcp_target_create_sdp_record(target_sdp, sdp_create_service_record_handle(),
		1 << AVRCP_TARGET_SUPPORTED_FEATURE_CATEGORY_MONITOR_OR_AMPLIFIER, NULL, NULL);
	sdp_register_service(target_sdp);
	device_id_create_sdp_record(id_sdp, sdp_create_service_record_handle(), DEVICE_ID_VENDOR_ID_SOURCE_BLUETOOTH, BLUETOOTH_COMPANY_ID_BLUEKITCHEN_GMBH, 1, 1);
	sdp_register_service(id_sdp);

	gap_set_local_name(name);
	gap_set_class_of_device(0x240420); // car audio
	gap_set_default_link_policy_settings(LM_LINK_POLICY_ENABLE_ROLE_SWITCH | LM_LINK_POLICY_ENABLE_SNIFF_MODE);
	gap_set_allow_role_switch(true);
	gap_ssp_set_io_capability(SSP_IO_CAPABILITY_NO_INPUT_NO_OUTPUT);
	gap_ssp_set_authentication_requirement(SSP_IO_AUTHREQ_MITM_PROTECTION_NOT_REQUIRED_GENERAL_BONDING);
	gap_ssp_set_auto_accept(0);
	gap_set_page_timeout(0x1000); // 2.6 s

	hci_registration.callback = on_hci;
	hci_add_event_handler(&hci_registration);
	btstack_run_loop_set_timer_handler(&timer, tick);
	btstack_run_loop_set_timer(&timer, 5);
	btstack_run_loop_add_timer(&timer);
	hci_power_control(HCI_POWER_ON);
}
