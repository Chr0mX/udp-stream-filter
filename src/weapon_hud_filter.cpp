// weapon_hud_filter.cpp -- LEGACY "UDP Hud (Colour)" filter (1.3.5). The HUD / OCR
// stream is now a section of the single "UDP Stream (Colour)" filter; this id stays
// registered (hidden, OBS_SOURCE_CAP_OBSOLETE) only so existing scenes keep working.
#include "weapon_hud_filter.h"

#include <cstdio>
#include <cstring>

static const char *whf_get_name(void *unused)
{
	UNUSED_PARAMETER(unused);
	return "UDP Hud (Colour, legacy - use UDP Stream)";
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

	udp_stream_apply_ocr_settings(&w->ocr, s, ip, quality, payload);
}

// Rebinds the OCR stream to the new address.
static bool whf_apply_target(obs_properties_t *p, obs_property_t *prop, void *data)
{
	UNUSED_PARAMETER(p);
	UNUSED_PARAMETER(prop);
	if (!data)
		return false;
	weapon_hud_filter *w = (weapon_hud_filter *)data;
	udp_channel_apply_net(&w->ocr);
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
		udp_channel_tick(&w->ocr, target, width, height);
	}

	// Original video always passes through untouched.
	obs_source_skip_video_filter(w->source);
}

static void *whf_create(obs_data_t *settings, obs_source_t *source)
{
	weapon_hud_filter *w = new weapon_hud_filter();
	w->source = source;
	udp_channel_init(&w->ocr, source, "weapon-hud:ocr");
	whf_update(w, settings);
	return w;
}

static void whf_destroy(void *data)
{
	weapon_hud_filter *w = (weapon_hud_filter *)data;
	udp_channel_stop(&w->ocr);

	obs_enter_graphics();
	udp_channel_free_gpu(&w->ocr);
	obs_leave_graphics();

	delete w;
}

void weapon_hud_register()
{
	struct obs_source_info info = {};
	info.id = "udp_stream_filter_weapon_hud";
	info.type = OBS_SOURCE_TYPE_FILTER;
	// Obsolete: hidden from the Add menu, but scenes saved with it still load
	// and stream. New scenes use the HUD / OCR section of "UDP Stream (Colour)".
	info.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_CAP_OBSOLETE;
	info.get_name = whf_get_name;
	info.create = whf_create;
	info.destroy = whf_destroy;
	info.update = whf_update;
	info.get_defaults = whf_get_defaults;
	info.get_properties = whf_get_properties;
	info.video_render = whf_video_render;
	obs_register_source(&info);
}
