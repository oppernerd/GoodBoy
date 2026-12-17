#pragma once
#include <stdint.h>

// Optional DMG TCP link endpoint. All calls belong on the emulation thread.
// Attach AFTER serial_init(); close BEFORE resetting the serial hardware.
// Numeric IPv4 endpoints only. No listener is opened by default.
enum class link_bgb_state { disconnected, listening, connecting, handshaking, connected };
link_bgb_state link_bgb_get_state();

// Initiates an outgoing connection, returns immediately. true means the
// attempt started, NOT that the handshake completed. timeout_ms bounds TCP
// connect and, separately, the subsequent protocol handshake.
bool link_bgb_connect(const char* ip, uint16_t port, unsigned timeout_ms = 10000);

// Starts listening and returns immediately. No timeout while waiting for a client.
// timeout_ms bounds each accepted client's handshake, not the listener.
// true means bound/listening, NOT connected.
bool link_bgb_listen(const char* ip, uint16_t port, unsigned timeout_ms = 10000);

// Call once per frame, even when link_bgb_connected is false.
// Advances accept, outbound connect and partial handshake without blocking.
void link_bgb_poll();
void link_bgb_poll_listener(); // compatible alias for the previous core integration
bool link_bgb_open_from_environment(); // true also means intentionally disabled
void link_bgb_close();

// At a safe CPU instruction boundary, returns true iff CPU execution
// should be suspended because the next internal serial edge is close
// and its peer byte is still pending. wait_ms=0 polls without waiting
// for a reply; larger values allow at most a 2 ms socket receive slice.
// Call again from the host loop without advancing hardware clocks.
bool link_bgb_poll_reply(unsigned wait_ms = 0);

// Optional host-only event/cancellation callback for the rare exact-edge
// fallback inside an instruction. Return false to cancel the link wait.
// Do not call CPU/peripheral ticks, core_on_frame(), or reenter the link.
using link_bgb_wait_callback = bool (*)(void* context);
void link_bgb_set_wait_callback(link_bgb_wait_callback callback, void* context = nullptr);


// Tick once per emulated T-clock, after serial_advance_clocks().
extern bool link_bgb_connected;
void link_bgb_tick();
