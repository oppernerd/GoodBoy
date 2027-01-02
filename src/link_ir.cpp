#include "gb_mobile.h"
#include "link_ir.h"
#include "memory_bus.h"
#include "cartridge_infrared.h"
#include "cgb_clock.h"
#include <array>
#include <chrono>
#include <deque>
#include <utility>
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
using socket_handle = SOCKET;
static constexpr socket_handle bad_socket = INVALID_SOCKET;
static int socket_error() { return WSAGetLastError(); }
static bool interrupted(int e) { return e == WSAEINTR; }
static bool pending(int e) { return e == WSAEWOULDBLOCK || e == WSAEINPROGRESS || e == WSAEALREADY; }
static void close_socket(socket_handle s) { closesocket(s); }
static bool nonblocking(socket_handle s) { u_long n = 1; return ioctlsocket(s, FIONBIO, &n) == 0; }
#else
#include <cerrno>
#include <fcntl.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <sys/select.h>
using socket_handle = int;
static constexpr socket_handle bad_socket = -1;
static int socket_error() { return errno; }
static bool interrupted(int e) { return e == EINTR; }
static bool pending(int e) { return e == EAGAIN || e == EWOULDBLOCK || e == EINPROGRESS || e == EALREADY; }
static void close_socket(socket_handle s) { close(s); }
static bool nonblocking(socket_handle s) { int flags = fcntl(s, F_GETFL, 0); return flags >= 0 && fcntl(s, F_SETFL, flags | O_NONBLOCK) == 0; }
#endif

#include "host_socket_address.h"

namespace
{
	using clock_type = std::chrono::steady_clock;
	using namespace std::chrono_literals;
	using record = std::array<uint8_t, 12>;
	// Exclusive progress watermarks, in physical master periods. A small
	// constant propagation delay permits conservative synchronization even
	// when both games poll their optical receiver at the same guest tick.
	constexpr uint64_t propagation = 64;
	constexpr size_t max_queue = 65536;
	constexpr auto timeout = 5s;
	enum : uint8_t { hello = 1, progress = 2, edge = 3, pause_record = 4 };
	struct light_edge { uint64_t tick; bool light; };
	socket_handle sock = bad_socket;
	host_lookup::request lookup;
	host_lookup::addresses candidates;
	unsigned next_candidate = 0;
	uint16_t destination_port = 0;
	link_ir_info info;
	link_ir_diagnostics observation;
	std::string error;
	clock_type::time_point deadline;
	uint64_t origin = 0, sent_progress = 0, peer_progress = 0, peer_edge = 0;
	bool local_paused = false, output = false, received_hello = false, host_waited = false;
	bool (*keep_waiting)(void*) = nullptr;
	bool (*pause_requested)(void*) = nullptr;
	void (*service_pause)(void*) = nullptr;
	void* context = nullptr;
	std::deque<record> outgoing;
	std::deque<light_edge> incoming;
	record rx{};
	size_t rx_used = 0, tx_used = 0;
#ifdef _WIN32
	bool winsock = false;
#endif

	bool connected() { return info.state == link_ir_state::connected; }
	bool alive() { return !keep_waiting || keep_waiting(context); }
	uint64_t now_ticks() { return cartridge_clock_master_ticks() - origin; }

	void fail(const char* message)
	{
		link_ir_close();
		observation.last_reason = message;
		error = message;
	}

	bool queue(uint8_t kind, uint8_t value, uint64_t tick)
	{
		if (outgoing.size() >= max_queue)
		{
			fail("Infrared transmit queue exceeded its limit.");
			return false;
		}
		record r{kind, value, 'I', 1};
		for (unsigned i = 0; i < 8; ++i) r[4+i] = uint8_t(tick >> (8*i));
		outgoing.push_back(r);
		return true;
	}

	void sync_optical();
	void output_changed(bool, uint64_t tick)
	{
		if (!connected()) return;
		const bool light = memory_bus_infrared_led() || cartridge_ir_led();
		if (light == output) return;
		output = light;
		if (queue(edge, light, tick - origin)) ++observation.sent_edges;
	}

	void accept_record(const record& r)
	{
		uint64_t tick = 0;
		for (unsigned i = 0; i < 8; ++i) tick |= uint64_t(r[4+i]) << (8*i);
		if (r[2] != 'I' || r[3] != 1) { fail("Incompatible infrared protocol."); return; }
		if (!received_hello)
		{
			if (r[0] != hello || r[1] > 3 || tick != 0)
			{
				fail("Invalid infrared handshake.");
				return;
			}
			received_hello = true;
			info.state = link_ir_state::connected;
			info.peer_paused = (r[1] & 2) != 0;
			if (r[1] & 1) { incoming.push_back({0, true}); ++observation.received_edges; }
			memory_bus_set_infrared_sync_callback(sync_optical);
			memory_bus_set_infrared_output_callback(output_changed);
			cartridge_ir_set_sync_callback(sync_optical);
			cartridge_ir_set_output_callback(output_changed);
			return;
		}
		// Bounds protect timestamp arithmetic and reject out-of-order data.
		if (tick > UINT64_MAX - propagation || r[1] > 1)
		{
			fail("Invalid infrared record.");
			return;
		}
		switch (r[0])
		{
		case progress:
			if (r[1] || tick <= peer_progress || tick < peer_edge)
				fail("Invalid infrared progress watermark.");
			else peer_progress = tick;
			break;
		case edge:
			if (tick < peer_progress || tick < peer_edge || incoming.size() >= max_queue)
				fail("Invalid infrared edge or receive queue overflow.");
			else
			{
				peer_edge = tick;
				incoming.push_back({tick, r[1] != 0});
				++observation.received_edges;
			}
			break;
		case pause_record:
			if (tick) fail("Invalid infrared pause record.");
			else info.peer_paused = r[1] != 0;
			break;
		default:
			fail("Unknown infrared record.");
			break;
		}
	}

	void pump()
	{
		if (sock == bad_socket) return;
		for (unsigned i = 0; i < 512 && sock != bad_socket; ++i)
		{
			const int n = int(recv(sock, reinterpret_cast<char*>(rx.data()) + rx_used,
				int(rx.size() - rx_used), 0));
			if (n > 0)
			{
				rx_used += size_t(n);
				if (rx_used == rx.size())
				{
					rx_used = 0;
					accept_record(rx);
				}
			}
			else if (!n)
			{
				if (connected()) { link_ir_close(); observation.last_reason = "Peer closed connection"; }
				else fail("Infrared peer disconnected during handshake.");
				return;
			}
			else
			{
				const int e = socket_error();
				if (interrupted(e)) continue;
				if (!pending(e)) fail("Infrared receive failed.");
				break;
			}
		}
		for (unsigned i = 0; i < 512 && sock != bad_socket && !outgoing.empty(); ++i)
		{
			const auto& r = outgoing.front();
#ifdef MSG_NOSIGNAL
			const int flags = MSG_NOSIGNAL;
#else
			const int flags = 0;
#endif
			const int n = int(send(sock, reinterpret_cast<const char*>(r.data()) + tx_used,
				int(r.size() - tx_used), flags));
			if (n > 0)
			{
				tx_used += size_t(n);
				if (tx_used == r.size()) { outgoing.pop_front(); tx_used = 0; }
			}
			else
			{
				const int e = socket_error();
				if (n < 0 && interrupted(e)) continue;
				if (!n || !pending(e)) fail("Infrared send failed.");
				break;
			}
		}
	}

	// Wait for at most a millisecond so GUI cancellation and local pause
	// requests can be serviced even if the peer sends nothing.
	int ready(bool write)
	{
		if (sock == bad_socket) return 0;
#ifndef _WIN32
		if (sock >= FD_SETSIZE) { fail("Infrared socket exceeds select capacity."); return -1; }
#endif
		fd_set fds, exceptions;
		FD_ZERO(&fds); FD_SET(sock, &fds);
		FD_ZERO(&exceptions); FD_SET(sock, &exceptions);
		timeval tv{0, 1000};
		const int n = select(
#ifdef _WIN32
			0,
#else
			sock + 1,
#endif
			write ? nullptr : &fds, write ? &fds : nullptr, &exceptions, &tv);
		if (n < 0 && !interrupted(socket_error())) fail("Infrared socket wait failed.");
		return n;
	}

	bool setup_peer()
	{
		int yes = 1;
		if (!nonblocking(sock) ||
			setsockopt(sock, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&yes), sizeof(yes)) != 0)
		{
			fail("Could not configure infrared connection.");
			return false;
		}
#ifdef SO_NOSIGPIPE
		if (setsockopt(sock, SOL_SOCKET, SO_NOSIGPIPE, &yes, sizeof(yes)) != 0)
		{
			fail("Could not configure infrared socket.");
			return false;
		}
#endif
		origin = cartridge_clock_master_ticks();
		output = memory_bus_infrared_led() || cartridge_ir_led();
		info.state = link_ir_state::handshaking;
		host_waited = true; // no guest clocks run during handshake
		deadline = clock_type::now() + timeout;
		if (!queue(hello, uint8_t((output ? 1 : 0) | (local_paused ? 2 : 0)), 0)) return false;
		pump();
		return info.state != link_ir_state::disconnected;
	}

	void announce(uint64_t tick)
	{
		if (tick <= sent_progress) return;
		sent_progress = tick;
		queue(progress, 0, tick);
	}

	// Shared connect path for numeric endpoints and resolved candidates.
	bool try_candidates()
	{
		while (next_candidate < candidates.count)
		{
			if (sock != bad_socket) close_socket(sock);
			const host_socket_address addr(candidates.values[next_candidate++], destination_port);
			sock = socket(addr.family, SOCK_STREAM, IPPROTO_TCP);
			if (sock == bad_socket || !nonblocking(sock)) continue;
			if (connect(sock, addr.data(), addr.length) == 0) return setup_peer();
			const int e = socket_error();
			if (pending(e) || interrupted(e)) return true;
		}
		fail("Could not connect to infrared peer.");
		return false;
	}
	bool poll_lookup()
	{
		const auto result = lookup.poll(candidates);
		if (result == host_lookup::status::waiting) return true;
		lookup.cancel();
		if (result != host_lookup::status::found)
		{
			fail("Could not resolve infrared hostname.");
			return false;
		}
		return try_candidates();
	}

	void sync_optical()
	{
		if (!connected()) return;
		const uint64_t tick = now_ticks();
		pump();
		if (!connected()) return;
		// Advertise before waiting. A timestamp promises no *earlier*
		// subsequent edges; edges at that exact timestamp remain legal.
		if (tick >= sent_progress + propagation ||
			(tick >= propagation && peer_progress <= tick - propagation))
			announce(tick);
		pump();
		auto last_progress = peer_progress;
		auto limit = clock_type::now() + timeout;
		while (connected() && alive())
		{
			if (service_pause && (info.peer_paused || (pause_requested && pause_requested(context))))
			{
				host_waited = true;
				service_pause(context);
				limit = clock_type::now() + timeout;
			}
			if (!connected() || !alive()) break;
			if (tick < propagation || peer_progress > tick - propagation) break;
			host_waited = true;
			if (peer_progress != last_progress)
			{
				last_progress = peer_progress;
				limit = clock_type::now() + timeout;
			}
			if (clock_type::now() >= limit) { fail("Infrared peer progress timed out."); break; }
			ready(!outgoing.empty());
			pump();
		}
		if (connected() && !alive()) { link_ir_close(); return; }
		if (!connected()) return;
		while (!incoming.empty() && incoming.front().tick + propagation <= tick)
		{
			const auto e = incoming.front();
			incoming.pop_front();
			memory_bus_set_infrared_input_at(origin + e.tick + propagation, e.light);
			cartridge_ir_set_input(e.light);
			observation.delivered_rx_light = e.light;
			++observation.delivered_edges;
		}
	}
}

bool link_ir_supported() { return cgb_clock.native_mode || cartridge_ir_attached(); }
link_ir_info link_ir_get_info() { return info; }
link_ir_diagnostics link_ir_get_diagnostics()
{
	auto result = observation;
	result.resolving = lookup.active();
	result.local_paused = local_paused;
	result.tx_light = connected() && output;
	result.delivered_rx_light = connected() && observation.delivered_rx_light;
	if (info.state != link_ir_state::disconnected)
	{
		result.sent_progress = sent_progress;
		result.peer_progress = peer_progress;
	}
	return result;
}

bool link_ir_open(const char* address, uint16_t port, bool listen)
{
	if (gb_mobile_attached()) return false;
	if (info.state != link_ir_state::disconnected || !link_ir_supported()) return false;
	error.clear();
	observation = {};
	observation.endpoint.set(address, port, listen);
#ifdef _WIN32
	WSADATA data;
	if (WSAStartup(MAKEWORD(2, 2), &data) != 0) { error = "Could not initialize infrared networking."; observation.last_reason = "Could not initialize infrared networking."; return false; }
	winsock = true;
#endif
	if (!address || !port) { fail("Invalid infrared endpoint."); return false; }
	if (listen)
	{
		host_lookup::address literal;
		if (!host_lookup::numeric(address, literal))
		{
			fail("Invalid numeric infrared listening address.");
			return false;
		}
		const host_socket_address addr(literal, port);
		sock = socket(addr.family, SOCK_STREAM, IPPROTO_TCP);
		if (sock == bad_socket || !nonblocking(sock)) { fail("Could not open infrared socket."); return false; }
		if (literal.ipv6)
		{
			const int only = 1;
			if (setsockopt(sock, IPPROTO_IPV6, IPV6_V6ONLY, reinterpret_cast<const char*>(&only), sizeof(only)) != 0)
			{ fail("Could not configure IPv6-only infrared listener."); return false; }
		}
#ifndef _WIN32
		// Permit another explicit listen after an accepted socket closes.
		int one = 1;
		if (setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one)) != 0)
		{
			fail("Could not configure infrared listener.");
			return false;
		}
#endif
		if (bind(sock, addr.data(), addr.length) != 0 || ::listen(sock, 1) != 0)
		{
			fail("Could not listen for infrared peers.");
			return false;
		}
		info.state = link_ir_state::listening;
		return true;
	}
	info.state = link_ir_state::connecting;
	deadline = clock_type::now() + timeout;
	destination_port = port;
	candidates = {}; next_candidate = 0;
	if (!lookup.start(address, true)) { fail("Invalid infrared hostname or resolver busy."); return false; }
	return poll_lookup();
}

void link_ir_close()
{
	if (info.state != link_ir_state::disconnected || sock != bad_socket || lookup.active())
	{
		observation.last_reason = "Locally closed";
		observation.sent_progress = sent_progress;
		observation.peer_progress = peer_progress;
	}
	lookup.cancel(); candidates = {}; next_candidate = 0;
	if (received_hello)
	{
		memory_bus_set_infrared_sync_callback(nullptr);
		memory_bus_set_infrared_output_callback(nullptr);
		cartridge_ir_set_sync_callback(nullptr);
		cartridge_ir_set_output_callback(nullptr);
		memory_bus_set_infrared_input(false);
		cartridge_ir_set_input(false);
	}
	if (sock != bad_socket) close_socket(sock);
	sock = bad_socket;
#ifdef _WIN32
	if (winsock) WSACleanup();
	winsock = false;
#endif
	info = {};
	local_paused = output = received_hello = false;
	sent_progress = peer_progress = peer_edge = 0;
	rx_used = tx_used = 0;
	outgoing.clear();
	incoming.clear();
}

void link_ir_poll()
{
	if (sock == bad_socket && !lookup.active()) return;
	if (!alive()) { link_ir_close(); return; }
	if (info.state == link_ir_state::listening)
	{
		const auto peer = accept(sock, nullptr, nullptr);
		if (peer != bad_socket)
		{
			close_socket(sock);
			sock = peer;
			setup_peer();
		}
		else if (!pending(socket_error()) && !interrupted(socket_error())) fail("Infrared accept failed.");
	}
	else if (info.state == link_ir_state::connecting)
	{
		if (clock_type::now() >= deadline) { fail("Infrared connection timed out."); return; }
		if (lookup.active()) { poll_lookup(); return; }
		if (ready(true) > 0 && sock != bad_socket)
		{
			int e = 0;
#ifdef _WIN32
			int size = sizeof(e);
#else
			socklen_t size = sizeof(e);
#endif
			if (getsockopt(sock, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&e), &size) != 0 || e)
				try_candidates();
			else setup_peer();
		}
	}
	else pump();
	if ((info.state == link_ir_state::connecting || info.state == link_ir_state::handshaking) &&
		clock_type::now() >= deadline) fail("Infrared connection timed out.");
}

void link_ir_frame()
{
	if (connected()) sync_optical();
}

void link_ir_set_local_paused(bool paused)
{
	if (local_paused == paused) return;
	local_paused = paused;
	if (info.state == link_ir_state::handshaking || connected())
	{
		queue(pause_record, paused, 0);
		pump();
	}
}

void link_ir_set_callbacks(bool (*wait)(void*), bool (*requested)(void*), void (*service)(void*), void* arg)
{
	keep_waiting = wait;
	pause_requested = requested;
	service_pause = service;
	context = arg;
}

bool link_ir_take_host_wait() { return std::exchange(host_waited, false); }
std::string link_ir_take_error() { return std::exchange(error, {}); }
