#pragma once
#include <stdint.h>
#include <chrono>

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

// Consume an actual socket/peer wait since the previous observation.
// Diagnostic/standalone notification only; wall-clock debt is independent.
bool link_bgb_take_host_wait();

// Opt in to host-frame peer pacing instead of waiting inside T-clock
// ticks. Call pace_peer AFTER the normal host frame deadline, so the
// peer hold is not absorbed by the ordinary frame sleep.
void link_bgb_set_host_frame_pacing(bool enabled);
// Bound optional throttling to the host latency budget; zero still polls.
void link_bgb_pace_peer(unsigned max_wait_ms = UINT32_MAX);
// Extra host catch-up time available before the peer lead window is full.
// This is permission to deliver frames faster, never a wall-clock reanchor.
unsigned link_bgb_host_catchup_budget_ms();
// Poll the peer during time already reserved for the normal host sleep.
void link_bgb_service_until(std::chrono::steady_clock::time_point deadline);

// Optional host-only event/cancellation callback for the rare exact-edge
// fallback inside an instruction. Return false to cancel the link wait.
// Do not call CPU/peripheral ticks, core_on_frame(), or reenter the link.
using link_bgb_wait_callback = bool (*)(void* context);
void link_bgb_set_wait_callback(link_bgb_wait_callback callback, void* context = nullptr);


// Tick once per emulated T-clock, after serial_advance_clocks().
extern bool link_bgb_connected;
void link_bgb_tick();
// Ordinary active-clock windows with no serial edge or DMA observation.
// Advance only if no network poll, heartbeat, peer pacing or external
// serial pulse falls inside the window. Failure leaves all state untouched.
bool link_bgb_try_advance_quiet_clocks(uint8_t count);
