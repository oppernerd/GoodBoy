#pragma once
#include "link_session_diagnostics.h"
#include <stdint.h>
#include <string>

// Host transport only. All calls belong to the emulation worker.
enum class link_ir_state { disconnected, listening, connecting, handshaking, connected };
struct link_ir_info
{
	link_ir_state state = link_ir_state::disconnected;
	bool peer_paused = false;
};

bool link_ir_supported();
link_ir_info link_ir_get_info();
// Read-only metadata; no transport service or clock observation.
link_ir_diagnostics link_ir_get_diagnostics();
bool link_ir_open(const char* address, uint16_t port, bool listen);
void link_ir_close();
void link_ir_poll();
void link_ir_frame();
void link_ir_set_local_paused(bool paused);
void link_ir_set_callbacks(bool (*keep_waiting)(void*), bool (*pause_requested)(void*),
	void (*service_pause)(void*), void* context);
bool link_ir_take_host_wait();
std::string link_ir_take_error();
