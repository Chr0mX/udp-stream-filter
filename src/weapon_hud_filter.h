#pragma once

#include "udp_stream_filter.h"
#include "weapon_hud_util.h"

// Legacy "UDP Hud (Colour)" (hidden): one UDP video channel, the fixed weapon-text crop for
// Axiom's OCR1 (default port 5602). The channel is a plain udp_stream_filter, so
// the existing capture, encode thread and chunked UDP sender are reused.
struct weapon_hud_filter {
	obs_source_t *source;
	udp_stream_filter ocr;
};

void weapon_hud_register();
