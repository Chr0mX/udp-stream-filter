#pragma once

#include "udp_stream_filter.h"
#include "weapon_hud_util.h"

// "UDP Stream (Weapon HUD)": two independent UDP video channels from one
// filter.
//   ocr -- fixed weapon-text crop for Axiom's OCR1 (default port 5602)
//   roi -- optional game-specific HUD ROI for Axiom's HUD V2 (default 5601)
// Both channels share one target host, JPEG quality and payload size. Each
// channel is a plain udp_stream_filter, so the existing capture, encode
// thread and chunked UDP sender are reused unchanged.
struct weapon_hud_filter {
	obs_source_t *source;
	udp_stream_filter ocr;
	udp_stream_filter roi;
	std::string games_file;
	std::vector<GameProfile> games;
};

void weapon_hud_register();
