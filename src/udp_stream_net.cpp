// udp_stream_net.cpp -- UDP socket lifecycle and the chunked wire-protocol
// send path. See udp_stream_filter.h for the wire header layout and the
// net_mtx contract these functions rely on.
#include "udp_stream_filter.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

// Blocking (getaddrinfo); call without any lock. Returns null and sets `error`
// on failure.
static std::shared_ptr<UdpSocket> open_socket(const std::string &ip, int port, std::string &error)
{
	char port_str[16];
	snprintf(port_str, sizeof(port_str), "%d", port);

	addrinfo hints;
	memset(&hints, 0, sizeof(hints));
	hints.ai_family = AF_UNSPEC;
	hints.ai_socktype = SOCK_DGRAM;
	hints.ai_protocol = IPPROTO_UDP;

	addrinfo *res = nullptr;
	int err = getaddrinfo(ip.c_str(), port_str, &hints, &res);
	if (err != 0 || !res) {
		char buf[256];
		snprintf(buf, sizeof(buf), "resolve failed for '%s' (getaddrinfo=%d)", ip.c_str(), err);
		error = buf;
		blog(LOG_ERROR, "[xudp] %s", buf);
		return nullptr;
	}

	auto conn = std::make_shared<UdpSocket>();
	for (addrinfo *ai = res; ai; ai = ai->ai_next) {
		conn->sock = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
		if (conn->sock == INVALID_SOCKET)
			continue;

		memcpy(&conn->addr, ai->ai_addr, ai->ai_addrlen);
		conn->addr_len = (socklen_t)ai->ai_addrlen;
		break;
	}
	freeaddrinfo(res);

	if (conn->sock == INVALID_SOCKET || conn->addr_len == 0) {
		char buf[128];
		snprintf(buf, sizeof(buf), "failed to create UDP socket: %d", WSAGetLastError());
		error = buf;
		blog(LOG_ERROR, "[xudp] %s", buf);
		return nullptr;
	}

	// Larger send buffer so bursts of multi-chunk frames don't get dropped
	// at the socket layer before reaching the wire.
	int sndbuf = 1 * 1024 * 1024;
	if (setsockopt(conn->sock, SOL_SOCKET, SO_SNDBUF, (const char *)&sndbuf, sizeof(sndbuf)) == SOCKET_ERROR)
		blog(LOG_WARNING, "[xudp] could not raise SO_SNDBUF: %d", WSAGetLastError());

	return conn;
}

void rebind_socket(udp_stream_filter *f)
{
	std::string ip;
	int port;
	{
		std::lock_guard<std::mutex> net_lock(f->net_mtx);
		ip = f->target_ip;
		port = f->target_port;
	}

	std::string error;
	std::shared_ptr<UdpSocket> conn = open_socket(ip, port, error);

	std::lock_guard<std::mutex> net_lock(f->net_mtx);
	f->last_socket_error = error;
	if (conn) {
		f->applied_ip = ip;
		f->applied_port = port;
	}
	// Not kept while streaming is off: Apply then only validates the host.
	f->conn = f->udp_enabled ? std::move(conn) : nullptr;
}

void send_jpeg_chunked(udp_stream_filter *f, const uint8_t *jpeg, unsigned long jpeg_size, uint32_t frame_id)
{
	if (jpeg_size == 0)
		return;

	// The lock only covers this snapshot; sending holds our own reference, so
	// a slow sendto never blocks the render or UI thread.
	size_t payload_size;
	std::shared_ptr<UdpSocket> conn;
	{
		std::lock_guard<std::mutex> net_lock(f->net_mtx);
		payload_size = clamp_udp_payload(f->udp_payload_size);
		conn = f->conn;
	}
	if (!conn)
		return;

	const unsigned long long max_representable_size = 65535ULL * (unsigned long long)payload_size;
	if ((unsigned long long)jpeg_size > max_representable_size) {
		blog(LOG_WARNING,
		     "[xudp] encoded frame too large to send (%lu bytes, max %llu representable "
		     "in a uint16_t chunk count) -- dropping frame",
		     jpeg_size, max_representable_size);
		std::lock_guard<std::mutex> lock(f->enc_mtx);
		f->send_errors++;
		return;
	}

	uint16_t total_chunks = (uint16_t)((jpeg_size + payload_size - 1) / payload_size);
	if (total_chunks == 0)
		total_chunks = 1;

	thread_local std::vector<uint8_t> packet;
	packet.resize(UDP_HEADER_SIZE + payload_size);
	size_t offset = 0;
	uint64_t bytes_this_frame = 0;
	bool had_error = false;

	for (uint16_t i = 0; i < total_chunks; i++) {
		size_t remaining = jpeg_size - offset;
		size_t this_size = std::min(remaining, payload_size);

		pack_udp_header(packet.data(), frame_id, (uint32_t)jpeg_size, i, total_chunks, (uint16_t)this_size);
		memcpy(packet.data() + UDP_HEADER_SIZE, jpeg + offset, this_size);

		int sent = sendto(conn->sock, (const char *)packet.data(), (int)(UDP_HEADER_SIZE + this_size), 0,
				  (const sockaddr *)&conn->addr, conn->addr_len);

		if (sent == SOCKET_ERROR) {
			int e = WSAGetLastError();
			char buf[128];
			snprintf(buf, sizeof(buf), "sendto failed: %d", e);
			{
				std::lock_guard<std::mutex> net_lock(f->net_mtx);
				f->last_socket_error = buf;
			}
			blog(LOG_WARNING, "[xudp] %s", buf);
			had_error = true;
			break;
		}

		bytes_this_frame += (uint64_t)sent;
		offset += this_size;
	}

	{
		std::lock_guard<std::mutex> lock(f->enc_mtx);
		f->last_jpeg_size = (uint32_t)jpeg_size;
		f->last_chunk_count = total_chunks;
		f->bytes_window += bytes_this_frame;
		if (had_error)
			f->send_errors++;
	}
}
