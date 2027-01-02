#pragma once
#include <array>
#include <cstddef>
#include <cstdint>

// Fixed-size, host-only observation data. Never retain packet bytes,
// EEPROM/profile data, login details, telephone numbers or mail content.
// The worker copies these values at its existing publication boundary.
// Labels are static protocol/lifecycle descriptions, not peer text.
struct link_diagnostic_endpoint
{
	std::array<char, 254> host{};
	uint16_t port = 0;
	bool listener = false;
	void set(const char* address, uint16_t number, bool listen)
	{
		host = {};
		if (address)
			for (std::size_t i = 0; i + 1 < host.size() && address[i]; ++i) host[i] = address[i];
		port = number;
		listener = listen;
	}
};

struct link_bgb_diagnostics
{
	link_diagnostic_endpoint endpoint;
	const char* phase = "Offline";
	const char* last_reason = "";
	const char* last_detail = "";
	bool local_running = false, local_paused = false;
	bool peer_status_seen = false, peer_running = false, peer_reconnect = false;
	uint64_t dots = 0, tx_packets = 0, rx_packets = 0;
	uint64_t master_requests = 0, active_replies = 0, inactive_replies = 0;
	uint64_t passive_requests = 0, passive_declines = 0;
};

struct link_ir_diagnostics
{
	link_diagnostic_endpoint endpoint;
	const char* last_reason = "";
	bool resolving = false, local_paused = false;
	bool tx_light = false, delivered_rx_light = false;
	uint64_t sent_progress = 0, peer_progress = 0;
	uint64_t sent_edges = 0, received_edges = 0, delivered_edges = 0;
};

struct gb_mobile_diagnostics
{
	const char* mode = "Not selected";
	const char* phase = "Offline";
	const char* peer_direction = "";
	const char* last_session_event = "";
	const char* last_socket_event = "";
	const char* last_error = "";
	bool p2p_enabled = false;
	uint64_t commands = 0, rejected_requests = 0, protocol_errors = 0;
};

struct gb_printer_diagnostics
{
	const char* phase = "Waiting for packet";
	const char* last_error = "";
	uint64_t packets = 0, checksum_errors = 0, packet_errors = 0, packet_timeouts = 0;
	uint64_t dots = 0;
	unsigned buffered_bytes = 0;
};
