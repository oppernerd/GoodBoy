#pragma once

#include <array>
#include <cstdint>
#include <string>

// Explicitly selected host destination; port zero preserves the guest port.
// All Mobile Adapter state belongs to the emulation worker, not save states.
struct gb_mobile_server
{
	std::array<uint8_t, 4> address{};
	uint16_t port = 0;
};
bool gb_mobile_parse_server(const std::string& value, gb_mobile_server& server);

struct gb_mobile_info
{
	bool attached = false, session = false, dialed = false, online = false;
	unsigned sockets = 0;
};

gb_mobile_info gb_mobile_get_info();
bool gb_mobile_attached();
// Empty while disconnected; preserves the selected IPv4 address and port override.
std::string gb_mobile_endpoint();
bool gb_mobile_attach(const gb_mobile_server& server);
void gb_mobile_detach();
void gb_mobile_reset_guest();
void gb_mobile_frame();
