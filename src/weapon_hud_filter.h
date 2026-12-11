#pragma once

#include "udp_stream_filter.h"
#include "weapon_hud_util.h"
#include "aim_lead.h"

// "UDP Stream (Weapon HUD)": two independent UDP video channels from one
// filter, plus a weapon detector fed by text from Axiom.
//   ocr -- fixed weapon-text crop for Axiom's OCR1 (default port 5602)
//   roi -- optional game-specific HUD ROI for Axiom's HUD V2 (default 5601)
// Both channels share one target host, JPEG quality and payload size. Each
// channel is a plain udp_stream_filter, so the existing capture, encode
// thread and chunked UDP sender are reused unchanged.
//
// Detection is decoupled from the frame loop: a listener thread receives
// "ocr1: weapon | scope | attachments" lines from Axiom, the pure
// WeaponDetector turns them into debounced state, and compute_aim_lead()
// maps that state to aim-lead parameters (same code for ocr1 and ocr2).
struct weapon_hud_filter {
	obs_source_t *source;
	udp_stream_filter ocr;
	udp_stream_filter roi;
	std::string games_file;
	std::vector<GameProfile> games;

	std::chrono::steady_clock::time_point t0{std::chrono::steady_clock::now()};

	// Detector + aim-lead table (weapon_profiles.json).
	std::string weapons_file;
	std::mutex table_mtx; // guards `table`
	AimLeadTable table;
	WeaponDetector detector;

	// Listener thread (UDP text from Axiom).
	std::thread listen_thread;
	std::atomic<bool> listen_running{false};
	SOCKET listen_sock{INVALID_SOCKET};
	int listen_port{0};

	// Aim-lead output datagrams (to the shared target host).
	std::mutex lead_mtx; // guards the three fields below
	bool lead_out_enabled{false};
	std::string lead_ip;
	int lead_port{5603};

	std::atomic<long long> last_observe_us{0};
};

void weapon_hud_register();
