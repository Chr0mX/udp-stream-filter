// weapon_hud_filter.cpp -- "Colour OCR" filter. UDP video
// channel (OCR crop) with its target host / quality / payload size. Reuses capture_and_queue_frame /
// encode_thread_func / setup_socket_locked from the existing filter unchanged.
#include "weapon_hud_filter.h"

#include <cstdio>
#include <cstring>

static const char *whf_get_name(void *unused)
{
	UNUSED_PARAMETER(unused);
	return "UDP Hud (Colour)";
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
		if (!was_enabled || c->sock == INVALID_SOCKET || port != c->applied_port)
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

// --- settings -------------------------------------------------------------

static void whf_get_defaults(obs_data_t *s)
{
	// Shared by both video streams.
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
}

static void whf_update(void *data, obs_data_t *s)
{
	weapon_hud_filter *w = (weapon_hud_filter *)data;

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

// Rebinds the OCR stream to the new address.
static bool whf_apply_target(obs_properties_t *p, obs_property_t *prop, void *data)
{
	UNUSED_PARAMETER(p);
	UNUSED_PARAMETER(prop);
	if (!data)
		return false;
	weapon_hud_filter *w = (weapon_hud_filter *)data;
	whf_apply_net(&w->ocr);
	return true;
}

static obs_properties_t *whf_get_properties(void *data)
{
	UNUSED_PARAMETER(data);
	obs_properties_t *props = obs_properties_create();

	obs_properties_add_text(props, "shared_header", "OCR stream settings", OBS_TEXT_INFO);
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
	}

	// Original video always passes through untouched.
	obs_source_skip_video_filter(w->source);
}

static void *whf_create(obs_data_t *settings, obs_source_t *source)
{
	weapon_hud_filter *w = new weapon_hud_filter();
	w->source = source;
	channel_init(&w->ocr, source, "weapon-hud:ocr");
	whf_update(w, settings);
	return w;
}

static void whf_destroy(void *data)
{
	weapon_hud_filter *w = (weapon_hud_filter *)data;
	channel_stop(&w->ocr);

	obs_enter_graphics();
	channel_free_gpu(&w->ocr);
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
