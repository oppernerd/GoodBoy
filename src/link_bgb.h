#pragma once
#include "link_session_diagnostics.h"
#include <stdint.h>
#include <chrono>

// Optional DMG/CGB TCP link endpoint. All calls belong on the emulation thread.
// Mark the endpoint stopped before opening a link without a cartridge.
// Enable guest serial only AFTER serial_init(); close BEFORE resetting it.
// Listeners use numeric IPv4/IPv6; clients also accept DNS names. No default listener.
enum class link_bgb_state { disconnected, listening, connecting, handshaking, connected };
link_bgb_state link_bgb_get_state();
struct link_bgb_info
{
	link_bgb_state state = link_bgb_state::disconnected;
	bool listener = false;
	bool reconnecting = false;
	bool peer_paused = false;
	// Host elapsed time between a master request and matching reply.
	// Not a network-only RTT: includes peer emulation and delivery.
	bool have_reply_latency = false;
	double reply_latency_ms = 0;
};
link_bgb_info link_bgb_get_info();
// Read-only metadata; no transport service or clock observation.
link_bgb_diagnostics link_bgb_get_diagnostics();
// Stop accepting future clients, without closing an accepted connection.
void link_bgb_cancel_listen();

// Initiates an outgoing connection, returns immediately. true means the
// attempt started, NOT that the handshake completed. timeout_ms bounds TCP
// connect and, separately, the subsequent protocol handshake. An unexpected
// loss of a session that advertised reconnect schedules a fresh attempt.
bool link_bgb_connect(const char* ip, uint16_t port, unsigned timeout_ms = 10000);

// Starts listening and returns immediately. No timeout while waiting for a client.
// timeout_ms bounds each accepted client's handshake, not the listener.
// true means bound/listening, NOT connected. Unexpected loss of a negotiated
// reconnect-capable session retains this listener; deliberate close does not.
bool link_bgb_listen(const char* ip, uint16_t port, unsigned timeout_ms = 10000);

// A stopped endpoint can negotiate TCP/BGB and declines byte requests.
// The first transition to running attaches initialized guest serial hardware
// without reopening an existing transport. Stopping a running cartridge
// closes its link. Default running preserves direct core-only callers.
void link_bgb_set_local_running(bool running);
// STATUS advertises only an independently requested local pause, not a
// hold caused by our peer. Never echo received pause status.
void link_bgb_set_local_paused(bool paused);
bool link_bgb_peer_paused();
bool link_bgb_pause_pending();
// Separate from cancellation: hold an exact-edge call stack while the
// host services pause/resume and TCP, without ticking guest hardware.
using link_bgb_pause_requested = bool (*)(void*);
using link_bgb_pause_service = void (*)(void*);
void link_bgb_set_pause_callbacks(link_bgb_pause_requested requested,
	link_bgb_pause_service service, void* context = nullptr);

// Call once per frame, or regularly while stopped, even when disconnected.
// Advances accept, outbound connect/retry and partial handshake without blocking.
void link_bgb_poll();
void link_bgb_poll_listener(); // compatible alias for the previous core integration
bool link_bgb_open_from_options(); // true also means intentionally disabled
// Explicitly close and cancel automatic reconnect/listen. If negotiated,
// send WANTDISCONNECT in FIFO order before closing (bounded host-only wait).
void link_bgb_close();

// At a safe CPU instruction boundary, returns true iff CPU execution
// should be suspended because the next internal serial edge is close
// and its peer byte is still pending. wait_ms=0 polls without waiting
// for a reply; larger values allow at most a 2 ms socket receive slice.
// Call again from the host loop without advancing hardware clocks.
bool link_bgb_poll_reply(unsigned wait_ms = 0);

// Consume an actual socket wait since the last host frame. The host can
// observe network waits separately from ordinary frame delivery.
bool link_bgb_take_host_wait();

// Opt in to host-frame peer pacing instead of waiting inside T-clock
// ticks. Call pace_peer AFTER the normal host frame deadline, so the
// peer hold is not absorbed by the ordinary frame sleep.
void link_bgb_set_host_frame_pacing(bool enabled);
// Additional host recovery credit from the last observed peer clock.
// No timestamp, stopped/paused peer or exhausted credit returns zero;
// explicitly disabled peer pacing returns unlimited credit.
unsigned link_bgb_catchup_budget_ms();
// Default frame-boundary gate holds until the running peer is below the
// stall threshold. An explicit finite budget retains a bounded poll.
// A stalled peer with no clock progress gets a bounded escape.
void link_bgb_pace_peer(unsigned max_wait_ms = UINT32_MAX);
// Core-only frame gate: may release a bounded pending slave turnaround.
void link_bgb_pace_peer_at_frame();
// Before each CPU instruction: re-enter a suspended gate when the grant ends.
// Returns true if a grant was ended (the host may have serviced events).
bool link_bgb_resume_turnaround();
// Poll the peer during time already reserved for the normal host sleep.
void link_bgb_service_until(std::chrono::steady_clock::time_point deadline);

// Host-only cancellation/service callback for exact-edge reply waits and
// the enforced frame gate. Return false to cancel the wait. Do not call
// CPU/peripheral ticks, core_on_frame(), or reenter socket service.
using link_bgb_wait_callback = bool (*)(void* context);
void link_bgb_set_wait_callback(link_bgb_wait_callback callback, void* context = nullptr);


// Tick once per active LCD-dot period (DMG T-clock), after the local
// serial phase. On CGB the CPU may have two T-clocks per dot; never
// tick the wire clock twice. The oscillator continues during speed hold.
extern bool link_bgb_connected;
void link_bgb_tick();

// Ordinary active-clock windows with no serial edge or DMA observation.
// Advance only if no network poll, heartbeat, external serial pulse or
// old frame-sync boundary falls inside the window.
bool link_bgb_try_advance_quiet_clocks(uint8_t count);
