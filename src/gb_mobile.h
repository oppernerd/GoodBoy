#pragma once
#include "link_session_diagnostics.h"

#include "gb_mobile_profile.h"
#include <array>
#include <cstdint>
#include <string>

// Explicitly selected host destination; port zero preserves the guest port.
// All Mobile Adapter state belongs to the emulation worker, not save states.
struct gb_mobile_server
{
	std::array<uint8_t, 4> address{};
	uint16_t port = 0;
	std::string hostname; // optional explicit redirect name, resolved at guest login
	bool direct = false; // explicit opt-in; honor guest IPv4 destinations
	bool p2p = false; // explicit opt-in; direct IPv4 telephone calls
	bool p2p_only = false; // no virtual ISP access
};
bool gb_mobile_parse_server(const std::string& value, gb_mobile_server& server);

enum class gb_mobile_failure { none, dns, connection, transfer };

struct gb_mobile_info
{
	bool attached = false, session = false, dialed = false, online = false;
	unsigned sockets = 0;
	bool resolving = false;
	gb_mobile_failure failure = gb_mobile_failure::none;
	bool peer = false, listening = false;
};

gb_mobile_info gb_mobile_get_info();
// Read-only metadata; no transport service or clock observation.
gb_mobile_diagnostics gb_mobile_get_diagnostics();
bool gb_mobile_attached();
// Empty while disconnected; preserves the selected redirect hostname/address and port, or an explicit direct/P2P mode.
std::string gb_mobile_endpoint();
bool gb_mobile_attach(const gb_mobile_server& server);
void gb_mobile_detach();
void gb_mobile_reset_guest();
void gb_mobile_frame();

// Host lifecycle entry points, called only on the emulation worker.
// Empty file path selects the original process-only behavior (headless).
bool gb_mobile_open_profile(const std::filesystem::path& path, std::string& error);
gb_mobile_profile gb_mobile_get_profile();
bool gb_mobile_set_profile(const gb_mobile_profile& profile, bool reset, std::string& error);
bool gb_mobile_flush_profile(std::string& error);


// Optional metadata-only diagnostics, owned by the worker. Open before
// loading a cartridge; finish after shutting down the core and links.
bool gb_mobile_open_trace(const std::filesystem::path& path, std::string& error);
bool gb_mobile_finish_trace(std::string& error);
