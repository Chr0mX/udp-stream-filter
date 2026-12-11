// weapon_hud_filter.cpp -- "UDP Stream (Weapon HUD)" filter. Two UDP video
// channels (OCR crop + optional game ROI) sharing one target host / quality /
// payload size, plus a weapon detector fed by text from Axiom and the
// aim-lead output derived from it. Reuses capture_and_queue_frame /
// encode_thread_func / setup_socket_locked from the existing filter unchanged.
#include "weapon_hud_filter.h"

#include <cstdio>
#include <cstring>
#ifndef _WIN32
#include <sys/time.h>
#endif

static const char *whf_get_name(void *unused)
{
	UNUSED_PARAMETER(unused);
	return "UDP Stream (Weapon HUD)";
}

static int64_t ms_since(const std::chrono::steady_clock::time_point &t0)
{
	return (int64_t)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0)
		.count();
}

// --- channel lifecycle (mirrors udp_stream_create/destroy) ----------------

static void channel_init(udp_stream_filter *c, obs_source_t *source, const char *log_tag)
{
	c->source = source;
	c->log_tag = log_tag;
	c->texrender = gs_texrender_create(GS_BGRA, GS_ZS_NONE);
	c->stagesurface[0] = c->stagesurface[1] = nullptr;
	c->stage_width[0] = c->stage_width[1] = 0;
	c->stage_height[0] = c->stage_height[1] = 0;
	c->stage_valid[0] = c->stage_valid[1] = false;
	c->stage_write_idx = 0;
	c->sock = INVALID_SOCKET;
	c->addr_len = 0;
	c->applied_port = 0;
	c->frames_sent = 0;
	c->first_sent = false;
	c->last_send = std::chrono::steady_clock::now();
	c->fps_window_start = std::chrono::steady_clock::now();
	c->last_status_log = std::chrono::steady_clock::now();
	c->pending_count = 0;
	c->udp_payload_size = 1400;
	c->downscale_to = 0;
	c->show_crop_overlay = false;
	c->append_timestamp_trailer = true;
	c->crop_enabled = true;

	c->enc_running = true;
	c->enc_thread = std::thread(encode_thread_func, c);
}

static void channel_stop(udp_stream_filter *c)
{
	c->enc_running = false;
	c->enc_cv.notify_all();
	if (c->enc_thread.joinable())
		c->enc_thread.join();
	if (c->sock != INVALID_SOCKET) {
		closesocket(c->sock);
		c->sock = INVALID_SOCKET;
	}
}

static void channel_free_gpu(udp_stream_filter *c)
{
	if (c->stagesurface[0])
		gs_stagesurface_destroy(c->stagesurface[0]);
	if (c->stagesurface[1])
		gs_stagesurface_destroy(c->stagesurface[1]);
	if (c->texrender)
		gs_texrender_destroy(c->texrender);
}

// Applies one channel's settings under its net_mtx; socket rules are the
// existing filter's: (re)build only when streaming turns on or never bound.
static void channel_apply(udp_stream_filter *c, bool enabled, const std::string &ip, int port, int fps, int quality,
			  int payload, const HudCropSpec &crop)
{
	std::lock_guard<std::mutex> lock(c->net_mtx);
	const bool was_enabled = c->udp_enabled;

	c->udp_enabled = enabled;
	c->jpeg_quality = std::max(1, std::min(100, quality));
	c->max_fps = std::max(0, std::min(240, fps));
	c->udp_payload_size = payload;
	c->crop_enabled = true;
	c->crop_width = crop.width;
	c->crop_height = crop.height;
	c->crop_anchor_x = crop.anchor_x;
	c->crop_anchor_y = crop.anchor_y;
	c->target_ip = ip;
	c->target_port = port;

	if (c->udp_enabled) {
		if (!was_enabled || c->sock == INVALID_SOCKET)
			setup_socket_locked(c);
	} else if (c->sock != INVALID_SOCKET) {
		closesocket(c->sock);
		c->sock = INVALID_SOCKET;
	}
}

// Non-blocking FPS gate + capture, same pattern as the existing filter's
// video_render: a channel that is not due simply skips this frame.
static void channel_tick(udp_stream_filter *c, obs_source_t *target, uint32_t width, uint32_t height)
{
	bool enabled;
	int max_fps;
	{
		std::lock_guard<std::mutex> lock(c->net_mtx);
		enabled = c->udp_enabled;
		max_fps = c->max_fps;
	}
	if (!enabled)
		return;

	if (max_fps > 0) {
		auto now = std::chrono::steady_clock::now();
		auto min_interval = std::chrono::duration_cast<std::chrono::steady_clock::duration>(
			std::chrono::duration<double>(1.0 / (double)max_fps));
		if (!c->first_sent) {
			c->last_send = now;
			c->first_sent = true;
		} else if (now - c->last_send < min_interval) {
			return;
		} else {
			c->last_send += min_interval;
			if (now - c->last_send > min_interval)
				c->last_send = now - min_interval;
		}
	}
	capture_and_queue_frame(c, target, width, height);
}

// --- game profiles (game.json) --------------------------------------------

static std::vector<GameProfile> load_user_games(const std::string &path)
{
	std::vector<GameProfile> out;
	if (path.empty())
		return out;
	obs_data_t *data = obs_data_create_from_json_file(path.c_str());
	if (!data) {
		blog(LOG_WARNING, "[weapon-hud] game profiles file unreadable or invalid JSON: %s", path.c_str());
		return out;
	}
	for (obs_data_item_t *it = obs_data_first(data); it; obs_data_item_next(&it)) {
		const char *name = obs_data_item_get_name(it);
		if (!name || !*name || obs_data_item_gettype(it) != OBS_DATA_STRING)
			continue;
		const char *val = obs_data_item_get_string(it);
		out.push_back(GameProfile{name, val ? val : ""});
	}
	obs_data_release(data);
	return out;
}

static std::vector<GameProfile> build_games(const std::string &path)
{
	return merge_game_profiles(default_game_profiles(), load_user_games(path));
}

static void fill_game_list(obs_property_t *list, const std::vector<GameProfile> &games)
{
	obs_property_list_clear(list);
	for (const GameProfile &g : games)
		obs_property_list_add_string(list, g.name.c_str(), g.name.c_str());
}

// --- aim-lead table (Axiom's weapon_profiles.json) ----------------------------------------

// "r301; r-301 carbine" -> {"r301", "r-301 carbine"}
static std::vector<std::string> split_aliases(const char *text)
{
	std::vector<std::string> out;
	std::string s = text ? text : "";
	size_t pos = 0;
	while (pos <= s.size()) {
		size_t semi = s.find(';', pos);
		std::string a = trim_copy(s.substr(pos, semi == std::string::npos ? std::string::npos : semi - pos));
		if (!a.empty())
			out.push_back(a);
		if (semi == std::string::npos)
			break;
		pos = semi + 1;
	}
	return out;
}

// Reads every object member of root[section] and calls fn(name, member).
template<typename Fn> static void for_each_member(obs_data_t *root, const char *section, Fn fn)
{
	obs_data_t *sec = obs_data_get_obj(root, section);
	if (!sec)
		return;
	for (obs_data_item_t *it = obs_data_first(sec); it; obs_data_item_next(&it)) {
		const char *name = obs_data_item_get_name(it);
		if (!name || !*name || obs_data_item_gettype(it) != OBS_DATA_OBJECT)
			continue;
		obs_data_t *m = obs_data_item_get_obj(it);
		if (m) {
			fn(std::string(name), m);
			obs_data_release(m);
		}
	}
	obs_data_release(sec);
}

static AimLeadTable load_weapons_table(const std::string &path)
{
	AimLeadTable t; // fallback: speed/gravity unknown, zoom 1
	if (path.empty())
		return t;
	obs_data_t *root = obs_data_create_from_json_file(path.c_str());
	if (!root) {
		blog(LOG_WARNING, "[weapon-hud] weapons file unreadable or invalid JSON: %s", path.c_str());
		return t;
	}
	// weapon_profiles.json: "weapons": {name: {projectile_speed_mps, gravity_mps2}}.
	// null / missing = unknown. Non-object members ("_readme" style notes) are skipped.
	for_each_member(root, "weapons", [&](const std::string &name, obs_data_t *m) {
		WeaponLeadEntry e;
		e.id.id = name;
		e.speed_known = obs_data_has_user_value(m, "projectile_speed_mps");
		e.projectile_speed_mps = e.speed_known ? obs_data_get_double(m, "projectile_speed_mps") : 0.0;
		e.gravity_known = obs_data_has_user_value(m, "gravity_mps2");
		e.gravity_mps2 = e.gravity_known ? obs_data_get_double(m, "gravity_mps2") : 0.0;
		t.weapons.push_back(e);
	});
	// "optics": {name: zoom}
	if (obs_data_t *optics = obs_data_get_obj(root, "optics")) {
		for (obs_data_item_t *it = obs_data_first(optics); it; obs_data_item_next(&it)) {
			const char *name = obs_data_item_get_name(it);
			if (!name || !*name)
				continue;
			enum obs_data_number_type nt = obs_data_item_numtype(it);
			if (obs_data_item_gettype(it) != OBS_DATA_NUMBER)
				continue;
			OpticEntry o;
			o.id.id = name;
			o.zoom = nt == OBS_DATA_NUM_INT ? (double)obs_data_item_get_int(it)
							: obs_data_item_get_double(it);
			t.optics.push_back(o);
		}
		obs_data_release(optics);
	}
	// Optional extra section (not in Axiom's file): "attachments": {name: {"aliases": "a; b"}}
	for_each_member(root, "attachments", [&](const std::string &name, obs_data_t *m) {
		CatalogEntry e;
		e.id = name;
		e.aliases = split_aliases(obs_data_get_string(m, "aliases"));
		t.attachments.push_back(e);
	});
	obs_data_release(root);
	blog(LOG_INFO, "[weapon-hud] weapon profiles loaded: %zu weapons, %zu optics, %zu attachments (%s)",
	     t.weapons.size(), t.optics.size(), t.attachments.size(), path.c_str());
	return t;
}

// --- detection: state text, aim-lead output, listener thread --------------

static std::string join_list(const std::vector<std::string> &v)
{
	std::string out;
	for (size_t i = 0; i < v.size(); i++)
		out += (i ? "," : "") + v[i];
	return out;
}

// One line describing a slot's detected state and the aim lead it maps to.
static std::string describe_slot(weapon_hud_filter *w, HudSlot slot)
{
	SlotState st = w->detector.state(slot, ms_since(w->t0));
	AimLeadParams lead;
	{
		std::lock_guard<std::mutex> lock(w->table_mtx);
		lead = compute_aim_lead(w->table, st);
	}
	char speed[32] = "null", grav[32] = "null";
	if (lead.speed_known)
		snprintf(speed, sizeof(speed), "%.1f", lead.projectile_speed_mps);
	if (lead.gravity_known)
		snprintf(grav, sizeof(grav), "%.2f", lead.gravity_mps2);
	char buf[512];
	snprintf(buf, sizeof(buf),
		 "%s valid=%d weapon=%s (conf %.2f) scope=%s (conf %.2f) attachments=[%s] age=%lldms -> "
		 "projectile_speed_mps=%s gravity_mps2=%s zoom=%.1f source=%s",
		 slot_name(slot), st.valid ? 1 : 0, st.weapon.empty() ? "-" : st.weapon.c_str(), st.weapon_confidence,
		 st.scope.empty() ? "-" : st.scope.c_str(), st.scope_confidence, join_list(st.attachments).c_str(),
		 (long long)st.age_ms, speed, grav, lead.zoom, lead.source.c_str());
	return buf;
}

// Fire-and-forget text datagram. Runs on the listener thread only.
static bool send_text_udp(const std::string &ip, int port, const std::string &text)
{
	char portstr[16];
	snprintf(portstr, sizeof(portstr), "%d", port);
	addrinfo hints = {};
	hints.ai_family = AF_UNSPEC;
	hints.ai_socktype = SOCK_DGRAM;
	addrinfo *res = nullptr;
	if (getaddrinfo(ip.c_str(), portstr, &hints, &res) != 0 || !res)
		return false;
	SOCKET s = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
	bool ok = false;
	if (s != INVALID_SOCKET) {
		ok = sendto(s, text.data(), (int)text.size(), 0, res->ai_addr, (socklen_t)res->ai_addrlen) >= 0;
		closesocket(s);
	}
	freeaddrinfo(res);
	return ok;
}

static void send_lead_for_slot(weapon_hud_filter *w, HudSlot slot)
{
	bool enabled;
	std::string ip;
	int port;
	{
		std::lock_guard<std::mutex> lock(w->lead_mtx);
		enabled = w->lead_out_enabled;
		ip = w->lead_ip;
		port = w->lead_port;
	}
	if (!enabled || ip.empty())
		return;
	// "AIMLEAD ocr1 valid=1 weapon=... -> projectile_speed_mps=... " is the same text
	// the log shows, so what Axiom receives is what you can verify in OBS.
	if (!send_text_udp(ip, port, "AIMLEAD " + describe_slot(w, slot)))
		blog(LOG_WARNING, "[weapon-hud] aim-lead send to %s:%d failed", ip.c_str(), port);
}

static void process_datagram(weapon_hud_filter *w, const char *data, int len)
{
	std::string text(data, (size_t)len);
	size_t pos = 0;
	while (pos < text.size()) {
		size_t nl = text.find('\n', pos);
		std::string line = trim_copy(text.substr(pos, nl == std::string::npos ? std::string::npos : nl - pos));
		pos = nl == std::string::npos ? text.size() : nl + 1;
		if (line.empty())
			continue;
		ParsedObservation obs;
		if (!parse_observation_line(line, &obs)) {
			blog(LOG_DEBUG, "[weapon-hud] ignored unparseable observation: %s", line.c_str());
			continue;
		}
		auto t_start = std::chrono::steady_clock::now();
		bool changed = w->detector.observe(obs, ms_since(w->t0));
		w->last_observe_us = (long long)std::chrono::duration_cast<std::chrono::microseconds>(
					     std::chrono::steady_clock::now() - t_start)
					     .count();
		if (changed) {
			blog(LOG_INFO, "[weapon-hud] detected: %s", describe_slot(w, obs.slot).c_str());
			send_lead_for_slot(w, obs.slot);
		}
	}
}

static void listener_func(weapon_hud_filter *w)
{
	char buf[2048];
	auto last_lead = std::chrono::steady_clock::now();
	auto last_diag = last_lead;
	while (w->listen_running) {
		int n = (int)recvfrom(w->listen_sock, buf, sizeof(buf), 0, nullptr, nullptr);
		if (n > 0)
			process_datagram(w, buf, n);

		auto now = std::chrono::steady_clock::now();
		if (now - last_lead >= std::chrono::seconds(1)) {
			last_lead = now;
			send_lead_for_slot(w, HudSlot::Ocr1);
			send_lead_for_slot(w, HudSlot::Ocr2);
		}
		if (now - last_diag >= std::chrono::seconds(5)) {
			last_diag = now;
			// Detector stage, independently of the two video stages (which
			// log their own fps/bitrate as [weapon-hud:ocr] / [weapon-hud:roi]).
			blog(LOG_INFO, "[weapon-hud] diag: listener port=%d observe=%lldus | %s | %s", w->listen_port,
			     w->last_observe_us.load(), describe_slot(w, HudSlot::Ocr1).c_str(),
			     describe_slot(w, HudSlot::Ocr2).c_str());
		}
	}
}

static void listener_stop(weapon_hud_filter *w)
{
	if (w->listen_running.exchange(false) && w->listen_thread.joinable())
		w->listen_thread.join();
	if (w->listen_sock != INVALID_SOCKET) {
		closesocket(w->listen_sock);
		w->listen_sock = INVALID_SOCKET;
	}
	w->listen_port = 0;
}

static void listener_start(weapon_hud_filter *w, int port)
{
	SOCKET s = socket(AF_INET, SOCK_DGRAM, 0);
	if (s == INVALID_SOCKET) {
		blog(LOG_WARNING, "[weapon-hud] detector socket create failed (%d)", WSAGetLastError());
		return;
	}
	sockaddr_in a = {};
	a.sin_family = AF_INET;
	a.sin_addr.s_addr = htonl(INADDR_ANY); // Axiom usually runs on another PC
	a.sin_port = htons((uint16_t)port);
	if (bind(s, (sockaddr *)&a, sizeof(a)) != 0) {
		blog(LOG_WARNING, "[weapon-hud] detector cannot bind UDP port %d (%d); detection is off", port,
		     WSAGetLastError());
		closesocket(s);
		return;
	}
#ifdef _WIN32
	DWORD tv = 200;
	setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char *)&tv, sizeof(tv));
#else
	timeval tv = {0, 200000};
	setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
#endif
	w->listen_sock = s;
	w->listen_port = port;
	w->listen_running = true;
	w->listen_thread = std::thread(listener_func, w);
	blog(LOG_INFO, "[weapon-hud] detector listening for 'ocr1:/ocr2:' lines on UDP port %d", port);
}

// --- settings -------------------------------------------------------------

static void whf_get_defaults(obs_data_t *s)
{
	// Shared by both video streams and the aim-lead output.
	obs_data_set_default_string(s, "target_ip", "127.0.0.1");
	obs_data_set_default_int(s, "jpeg_quality", 80);
	obs_data_set_default_int(s, "udp_payload_size", 1400);

	obs_data_set_default_bool(s, "ocr_enabled", false);
	obs_data_set_default_int(s, "ocr_port", 5602);
	obs_data_set_default_int(s, "ocr_fps", 2);
	obs_data_set_default_int(s, "ocr_x1", WHF_OCR_X1);
	obs_data_set_default_int(s, "ocr_y1", WHF_OCR_Y1);
	obs_data_set_default_int(s, "ocr_x2", WHF_OCR_X2);
	obs_data_set_default_int(s, "ocr_y2", WHF_OCR_Y2);

	obs_data_set_default_bool(s, "roi_enabled", false);
	obs_data_set_default_string(s, "roi_game", "Apex Legends");
	obs_data_set_default_int(s, "roi_port", 5601);
	obs_data_set_default_int(s, "roi_fps", 10);
	obs_data_set_default_string(s, "games_file", "");

	obs_data_set_default_bool(s, "detect_enabled", false);
	obs_data_set_default_int(s, "detect_port", 5604);
	obs_data_set_default_string(s, "weapons_file", "");
	obs_data_set_default_int(s, "detect_min_conf", 60);
	obs_data_set_default_int(s, "detect_confirm", 2);
	obs_data_set_default_int(s, "detect_stale_s", 5);
	obs_data_set_default_bool(s, "lead_out_enabled", false);
	obs_data_set_default_int(s, "lead_out_port", 5603);
}

static void whf_update(void *data, obs_data_t *s)
{
	weapon_hud_filter *w = (weapon_hud_filter *)data;

	std::string games_file = obs_data_get_string(s, "games_file");
	if (games_file != w->games_file || w->games.empty()) {
		w->games_file = games_file;
		w->games = build_games(games_file);
	}

	const std::string ip = obs_data_get_string(s, "target_ip");
	const int quality = (int)obs_data_get_int(s, "jpeg_quality");
	const int payload = (int)clamp_udp_payload((int)obs_data_get_int(s, "udp_payload_size"));

	HudRoi ocr_roi{(int)obs_data_get_int(s, "ocr_x1"), (int)obs_data_get_int(s, "ocr_y1"),
		       (int)obs_data_get_int(s, "ocr_x2"), (int)obs_data_get_int(s, "ocr_y2")};
	if (!roi_valid(ocr_roi))
		blog(LOG_WARNING, "[weapon-hud] OCR crop %d,%d,%d,%d is invalid; using the default %d,%d,%d,%d",
		     ocr_roi.x1, ocr_roi.y1, ocr_roi.x2, ocr_roi.y2, WHF_OCR_X1, WHF_OCR_Y1, WHF_OCR_X2, WHF_OCR_Y2);

	channel_apply(&w->ocr, obs_data_get_bool(s, "ocr_enabled"), ip, (int)obs_data_get_int(s, "ocr_port"),
		      (int)obs_data_get_int(s, "ocr_fps"), quality, payload, crop_spec_from_roi(ocr_roi));

	// ROI channel: only runs when enabled AND the chosen game has a usable
	// ROI. An unknown game, empty ROI or bad numbers disable it (logged),
	// never crash and never send a bogus crop.
	bool roi_on = obs_data_get_bool(s, "roi_enabled");
	HudRoi roi{};
	if (roi_on) {
		std::string game = obs_data_get_string(s, "roi_game");
		std::string text = roi_for_game(w->games, game);
		if (!parse_roi_string(text, &roi)) {
			blog(LOG_WARNING, "[weapon-hud] game '%s' has no usable ROI ('%s'); ROI stream stays off",
			     game.c_str(), text.c_str());
			roi_on = false;
		}
	}
	channel_apply(&w->roi, roi_on, ip, (int)obs_data_get_int(s, "roi_port"), (int)obs_data_get_int(s, "roi_fps"),
		      quality, payload,
		      crop_spec_from_roi(roi_on ? roi : HudRoi{WHF_OCR_X1, WHF_OCR_Y1, WHF_OCR_X2, WHF_OCR_Y2}));

	// Detector: reload the table only when the file path changes (the
	// Reload button clears weapons_file to force it).
	std::string weapons_file = obs_data_get_string(s, "weapons_file");
	if (weapons_file != w->weapons_file) {
		w->weapons_file = weapons_file;
		AimLeadTable t = load_weapons_table(weapons_file);
		std::lock_guard<std::mutex> lock(w->table_mtx);
		w->table = t;
	}
	DetectConfig cfg;
	cfg.min_confidence = std::max(0, std::min(100, (int)obs_data_get_int(s, "detect_min_conf"))) / 100.0;
	cfg.confirm_count = std::max(1, (int)obs_data_get_int(s, "detect_confirm"));
	cfg.stale_ms = (int64_t)std::max(1, (int)obs_data_get_int(s, "detect_stale_s")) * 1000;
	{
		std::lock_guard<std::mutex> lock(w->table_mtx);
		w->detector.configure(catalogs_from_table(w->table), cfg);
	}
	{
		std::lock_guard<std::mutex> lock(w->lead_mtx);
		w->lead_out_enabled = obs_data_get_bool(s, "lead_out_enabled");
		w->lead_ip = ip;
		w->lead_port = (int)obs_data_get_int(s, "lead_out_port");
	}

	const bool det_on = obs_data_get_bool(s, "detect_enabled");
	const int det_port = (int)obs_data_get_int(s, "detect_port");
	if (!det_on) {
		listener_stop(w);
	} else if (!w->listen_running || det_port != w->listen_port) {
		listener_stop(w);
		listener_start(w, det_port);
	}
}

static bool whf_apply_net(udp_stream_filter *c)
{
	std::lock_guard<std::mutex> lock(c->net_mtx);
	if (c->udp_enabled) {
		setup_socket_locked(c);
	} else if (setup_socket_locked(c) && c->sock != INVALID_SOCKET) {
		closesocket(c->sock);
		c->sock = INVALID_SOCKET;
	}
	return true;
}

// One Apply for the shared host: rebinds both streams to the new address.
static bool whf_apply_target(obs_properties_t *p, obs_property_t *prop, void *data)
{
	UNUSED_PARAMETER(p);
	UNUSED_PARAMETER(prop);
	if (!data)
		return false;
	weapon_hud_filter *w = (weapon_hud_filter *)data;
	whf_apply_net(&w->ocr);
	whf_apply_net(&w->roi);
	return true;
}

// Re-reads game.json and weapon_profiles.json from disk.
static bool whf_reload_files(obs_properties_t *p, obs_property_t *prop, void *data)
{
	UNUSED_PARAMETER(p);
	UNUSED_PARAMETER(prop);
	if (!data)
		return false;
	weapon_hud_filter *w = (weapon_hud_filter *)data;
	w->games_file.clear();
	w->games.clear();
	w->weapons_file = "\x01"; // never equals a real path -> forces reload
	obs_data_t *s = obs_source_get_settings(w->source);
	whf_update(w, s);
	obs_data_release(s);
	return true;
}

// Re-reads the profiles file when its path changes, so the dropdown follows.
static bool whf_games_file_modified(obs_properties_t *props, obs_property_t *prop, obs_data_t *s)
{
	UNUSED_PARAMETER(prop);
	obs_property_t *list = obs_properties_get(props, "roi_game");
	if (!list)
		return false;
	fill_game_list(list, build_games(obs_data_get_string(s, "games_file")));
	return true;
}

static obs_properties_t *whf_get_properties(void *data)
{
	weapon_hud_filter *w = (weapon_hud_filter *)data;
	obs_properties_t *props = obs_properties_create();

	obs_properties_add_text(props, "shared_header", "Shared by both streams and the aim-lead output",
				OBS_TEXT_INFO);
	obs_properties_add_text(props, "target_ip", "Target Host (Axiom)", OBS_TEXT_DEFAULT);
	obs_properties_add_button2(props, "target_apply", "Apply Target Address", whf_apply_target, data);
	obs_properties_add_int_slider(props, "jpeg_quality", "JPEG Quality", 1, 100, 1);
	obs_properties_add_int(props, "udp_payload_size", "UDP Payload Size (bytes)", 500, 60000, 100);

	obs_properties_add_text(props, "ocr_header", "OCR1 weapon text stream (Axiom V1 OCR)", OBS_TEXT_INFO);
	obs_properties_add_bool(props, "ocr_enabled", "Enable OCR stream");
	obs_properties_add_int(props, "ocr_port", "OCR Target Port", 1, 65535, 1);
	obs_properties_add_int(props, "ocr_x1", "OCR Crop X1 (left)", 0, 7680, 1);
	obs_properties_add_int(props, "ocr_y1", "OCR Crop Y1 (top)", 0, 4320, 1);
	obs_properties_add_int(props, "ocr_x2", "OCR Crop X2 (right)", 1, 7680, 1);
	obs_properties_add_int(props, "ocr_y2", "OCR Crop Y2 (bottom)", 1, 4320, 1);
	obs_properties_add_int(props, "ocr_fps", "OCR Max FPS (0 = uncapped)", 0, 60, 1);

	obs_properties_add_text(props, "roi_header", "Optional game ROI stream (Axiom HUD V2)", OBS_TEXT_INFO);
	obs_properties_add_bool(props, "roi_enabled", "Enable ROI stream");
	obs_property_t *games_list =
		obs_properties_add_list(props, "roi_game", "Game", OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);
	obs_properties_add_path(props, "games_file", "Game profiles file (game.json, optional)", OBS_PATH_FILE,
				"JSON (*.json)", nullptr);
	obs_property_set_modified_callback(obs_properties_get(props, "games_file"), whf_games_file_modified);
	obs_properties_add_int(props, "roi_port", "ROI Target Port", 1, 65535, 1);
	obs_properties_add_int(props, "roi_fps", "ROI Max FPS (0 = uncapped)", 0, 240, 1);

	obs_properties_add_text(props, "detect_header", "Weapon / scope / attachment detector and aim lead",
				OBS_TEXT_INFO);
	obs_properties_add_bool(props, "detect_enabled", "Enable detector (listen for Axiom OCR text)");
	obs_properties_add_int(props, "detect_port", "Detector Listen Port (UDP)", 1, 65535, 1);
	obs_properties_add_path(props, "weapons_file", "Weapon profiles file (weapon_profiles.json)", OBS_PATH_FILE,
				"JSON (*.json)", nullptr);
	obs_properties_add_int_slider(props, "detect_min_conf", "Min Match Confidence (%)", 0, 100, 1);
	obs_properties_add_int(props, "detect_confirm", "Confirmations Before Weapon Switch", 1, 10, 1);
	obs_properties_add_int(props, "detect_stale_s", "Forget State After (seconds)", 1, 120, 1);
	obs_properties_add_bool(props, "lead_out_enabled", "Send aim lead to target host");
	obs_properties_add_int(props, "lead_out_port", "Aim Lead Target Port", 1, 65535, 1);
	obs_properties_add_button2(props, "reload_files", "Reload game.json / weapon profiles", whf_reload_files, data);

	if (w) {
		fill_game_list(games_list, w->games.empty() ? default_game_profiles() : w->games);
	} else {
		fill_game_list(games_list, default_game_profiles());
	}
	return props;
}

// --- render ---------------------------------------------------------------

static void whf_video_render(void *data, gs_effect_t *effect)
{
	UNUSED_PARAMETER(effect);
	weapon_hud_filter *w = (weapon_hud_filter *)data;

	obs_source_t *target = obs_filter_get_target(w->source);
	uint32_t width = target ? obs_source_get_base_width(target) : 0;
	uint32_t height = target ? obs_source_get_base_height(target) : 0;

	if (target && width > 0 && height > 0) {
		channel_tick(&w->ocr, target, width, height);
		channel_tick(&w->roi, target, width, height);
	}

	// Original video always passes through untouched.
	obs_source_skip_video_filter(w->source);
}

static void *whf_create(obs_data_t *settings, obs_source_t *source)
{
	weapon_hud_filter *w = new weapon_hud_filter();
	w->source = source;
	channel_init(&w->ocr, source, "weapon-hud:ocr");
	channel_init(&w->roi, source, "weapon-hud:roi");
	whf_update(w, settings);
	return w;
}

static void whf_destroy(void *data)
{
	weapon_hud_filter *w = (weapon_hud_filter *)data;
	listener_stop(w);
	channel_stop(&w->ocr);
	channel_stop(&w->roi);

	obs_enter_graphics();
	channel_free_gpu(&w->ocr);
	channel_free_gpu(&w->roi);
	obs_leave_graphics();

	delete w;
}

void weapon_hud_register()
{
	struct obs_source_info info = {};
	info.id = "udp_stream_filter_weapon_hud";
	info.type = OBS_SOURCE_TYPE_FILTER;
	info.output_flags = OBS_SOURCE_VIDEO;
	info.get_name = whf_get_name;
	info.create = whf_create;
	info.destroy = whf_destroy;
	info.update = whf_update;
	info.get_defaults = whf_get_defaults;
	info.get_properties = whf_get_properties;
	info.video_render = whf_video_render;
	obs_register_source(&info);
}
