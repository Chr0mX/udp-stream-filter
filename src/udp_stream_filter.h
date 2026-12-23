#pragma once

#include "udp_stream_util.h"
#include "weapon_hud_util.h"

#include <obs-module.h>
#include <obs-source.h>
#include <graphics/graphics.h>
#include <util/platform.h>

#include <opencv2/core.hpp>

#ifdef _WIN32
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#pragma comment(lib, "ws2_32.lib")
#undef min
#undef max
#else
#include <arpa/inet.h>
#include <cerrno>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

typedef int SOCKET;
static const SOCKET INVALID_SOCKET = -1;
static const int SOCKET_ERROR = -1;
#define closesocket(s) close(s)
static int WSAGetLastError()
{
	return errno;
}
#endif

#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

// Wire header for each UDP packet (14 bytes, all fields big-endian):
//   frame_id     (4) - increments per source frame
//   total_size   (4) - total payload size across all chunks (JPEG + optional trailer)
//   chunk_index  (2) - 0-based index of this chunk
//   total_chunks (2) - total number of chunks for this frame
//   chunk_size   (2) - payload bytes carried in this packet
//
// PROTOCOL NOTE: the 14-byte header has no version field and must not change
// in place -- Axiom's udp_receiver.py unpacks ">IIHHH". Compatible evolution
// is append-only: an XUDP trailer may follow the JPEG EOI inside the chunked
// payload (see udp_stream_util.h). Receivers that only imdecode the assembled
// bytes keep working because JPEG parsers stop at EOI.

// One resolved destination and its socket. Held by shared_ptr so the sender
// can keep using it without a lock while another thread swaps or drops it; the
// socket closes when the last user lets go.
struct UdpSocket {
	SOCKET sock{INVALID_SOCKET};
	sockaddr_storage addr{};
	socklen_t addr_len{0};

	UdpSocket() = default;
	UdpSocket(const UdpSocket &) = delete;
	UdpSocket &operator=(const UdpSocket &) = delete;
	~UdpSocket()
	{
		if (sock != INVALID_SOCKET)
			closesocket(sock);
	}
};

struct udp_stream_filter {
	obs_source_t *source;
	gs_texrender_t *texrender;

	// Double-buffered GPU->CPU readback.
	gs_stagesurf_t *stagesurface[2];
	uint32_t stage_width[2];
	uint32_t stage_height[2];
	bool stage_valid[2];
	int stage_write_idx;

	// Settings -- written only by udp_stream_update() as one net_mtx-guarded
	// group; readers snapshot under the same lock.
	bool udp_enabled{false};
	std::string target_ip;
	int target_port{5600};
	int jpeg_quality{80};
	int max_fps{120};
	bool crop_enabled{false};
	int output_preset{0};
	int crop_width{320};
	int crop_height{320};
	int crop_anchor_x{-1};
	int crop_anchor_y{-1};
	// 0 = send native crop pixels; >0 = cv::resize to this square before JPEG.
	int downscale_to{0};
	// Datagram payload bytes (clamped); smaller = safer on Wi-Fi / WAN.
	int udp_payload_size{1400};
	bool show_crop_overlay{true};
	bool append_timestamp_trailer{true};
	// Stream-only sharpen / colour correction.
	StreamEffects fx;

	// GPU objects for the effects pass, created on first use. Render thread only.
	gs_texrender_t *fx_render{nullptr};
	gs_effect_t *fx_effect{nullptr};
	bool fx_failed{false};

	// Guards conn and every settings field above. Never held across a blocking
	// call (DNS, sendto): the render thread takes it every frame.
	std::mutex net_mtx;
	std::shared_ptr<UdpSocket> conn;
	std::string last_socket_error;
	// Last IP/port that rebind_socket() actually applied -- typing in
	// the Target Host field updates target_ip every keystroke but does not
	// recreate the socket until Apply (or until streaming is toggled on).
	std::string applied_ip;
	int applied_port;

	std::chrono::steady_clock::time_point last_send;
	uint32_t frames_sent;
	bool first_sent;

	// Set while the stream is off, to free the staging surfaces after a while.
	// Render thread only.
	bool idle{false};
	std::chrono::steady_clock::time_point idle_since;

	std::thread enc_thread;
	// Render -> encode handoff (latest frame wins); also wakes the worker to
	// rebind the socket.
	FrameMailbox mail;
	std::mutex enc_mtx; // guards the counters below
	uint64_t frames_dropped{0};

	std::atomic<double> measured_fps{0.0};
	std::atomic<double> measured_kbps{0.0};
	std::chrono::steady_clock::time_point fps_window_start;
	int fps_window_count = 0;
	uint64_t bytes_window = 0;
	std::chrono::steady_clock::time_point last_status_log;

	// Last-send diagnostics (encode/net thread writes; UI reads under enc_mtx
	// for the counter fields and under net_mtx for last_socket_error).
	uint32_t last_jpeg_size{0};
	uint16_t last_chunk_count{0};
	uint64_t send_errors{0};

	// Prefix for this instance's status log lines. The Weapon HUD filter
	// sets "weapon-hud:ocr" / "weapon-hud:roi" so streams can be told apart.
	std::string log_tag{"xudp"};

	// Optional second channel: the HUD / OCR crop stream (Axiom V1 OCR, port
	// 5602 by default). Owned by the main filter instance; null for a channel
	// that is itself the OCR stream. Same struct, same capture/encode/send code.
	udp_stream_filter *ocr{nullptr};
};

// --- udp_stream_net.cpp ---
// Resolves the current target and swaps in a new socket. Blocks on DNS, so only
// the encode thread calls it; others ask for it with f->mail.poke().
void rebind_socket(udp_stream_filter *f);
void send_jpeg_chunked(udp_stream_filter *f, const uint8_t *jpeg, unsigned long jpeg_size, uint32_t frame_id);

// --- udp_stream_effects.cpp ---
// Runs the effects pass over `input` into its own render target and returns
// that, or null (leaving the input to be streamed as it is) if it cannot run.
// Graphics context only.
gs_texture_t *apply_stream_effects(udp_stream_filter *f, const StreamEffects &fx, gs_texture_t *input, uint32_t width,
				   uint32_t height, int downscale_to);

// --- udp_stream_capture.cpp ---
void capture_and_queue_frame(udp_stream_filter *f, obs_source_t *target, uint32_t src_width, uint32_t src_height);
void encode_thread_func(udp_stream_filter *f);

// --- udp_stream_properties.cpp ---
void udp_stream_get_defaults(obs_data_t *settings);
obs_properties_t *udp_stream_get_properties(void *data);

// --- udp_stream_filter.cpp: registers the "UDP Stream (Colour)" filter ---
void udp_stream_register();

// --- udp_stream_filter.cpp: channel helpers shared by the filter and the legacy HUD filter ---
void udp_channel_init(udp_stream_filter *c, obs_source_t *source, const char *log_tag);
void udp_channel_stop(udp_stream_filter *c);
void udp_channel_free_gpu(udp_stream_filter *c);
void udp_channel_apply(udp_stream_filter *c, bool enabled, const std::string &ip, int port, int fps, int quality,
		       int payload, const HudCropSpec &crop);
void udp_channel_tick(udp_stream_filter *c, obs_source_t *target, uint32_t width, uint32_t height);
// Render thread, stream off: forgets staged frames and frees the surfaces after 5 s.
void udp_channel_idle(udp_stream_filter *c);
// Re-resolves/rebinds a channel's socket to its current target (Apply button).
void udp_channel_apply_net(udp_stream_filter *c);
// Reads the ocr_* settings and applies them to the OCR channel.
void udp_stream_apply_ocr_settings(udp_stream_filter *ocr, obs_data_t *settings, const std::string &ip, int quality,
				   int payload);

// --- udp_stream_filter.cpp helpers used by render ---
void draw_crop_overlay(float x, float y, float w, float h, float src_w, float src_h);
