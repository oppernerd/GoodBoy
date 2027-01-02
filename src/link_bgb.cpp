#include "gb_mobile.h"
#include "host_console.h"
#include "debug_log.h"
#include "options.h"
#include "link_bgb.h"
#include "serial.h"
#include "cgb_clock.h"
#include <array>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <thread>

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

#include "host_wait.h"
#include "host_socket_address.h"

namespace {
using clock_type = std::chrono::steady_clock;
using milliseconds = std::chrono::milliseconds;
using packet = std::array<uint8_t, 8>;
constexpr uint8_t sync1 = 104, sync2 = 105, sync3 = 106, status = 108, wantdisconnect = 109;
constexpr uint8_t status_running = 0x01, status_paused = 0x02, status_support_reconnect = 0x04;
constexpr unsigned default_io_timeout = 250;
unsigned reply_timeout_ms = default_io_timeout;
unsigned send_timeout_ms = default_io_timeout;
unsigned pace_wait_ms = 10;
unsigned stall_progress_timeout_ms = 250;
constexpr uint64_t frame_clocks = 70224;
constexpr uint32_t timestamp_mask = 0x7FFFFFFFu;
constexpr int64_t stamp_frequency = 2097152;
// The wire clock is always 2^21 Hz, independent of CPU speed. clocks
// counts LCD dots (DMG T-clocks, two CGB master-clock periods),
// not CGB CPU edges. Catch-up and peer gates retain the same units.
constexpr int64_t frame_stamp_ticks = static_cast<int64_t>(frame_clocks / 2);
constexpr int64_t default_catchup_lead_ticks = 2 * frame_stamp_ticks;
constexpr int64_t default_stall_lead_ticks = 6 * frame_stamp_ticks;
int64_t sync_lead_ticks = default_catchup_lead_ticks;
int64_t stall_lead_ticks = default_stall_lead_ticks;
uint64_t clocks = 0;
// Diagnostic only: a constant wire origin for the lifetime of a TCP
// session. Never add it to guest clocks, reference elapsed counters,
// publication watermarks, audio or host pacing deadlines.
constexpr uint32_t wire_offset_512 = 0x40000000u;
uint32_t wire_timestamp_offset = 0;

uint32_t wire_stamp(uint64_t guest_stamp_ticks)
{
	return (static_cast<uint32_t>(guest_stamp_ticks) + wire_timestamp_offset) & timestamp_mask;
}

std::string read_option(const char* name)
{
	const auto* value = options::get(name);
	return value ? value : "";
}

// Read once, before the first timestamp of each fresh TCP handshake.
// Default/off produces exactly the original wire timestamps.
void configure_wire_timestamp_offset()
{
	const auto value = read_option("bgb-wire-offset-512");
	wire_timestamp_offset = value == "1" ? wire_offset_512 : 0;
	if (!value.empty() && value != "0" && value != "1")
		errorprintf("[BGB link] invalid bgb-wire-offset-512 (use 0 or 1); using 0\n");
}

unsigned read_ms_option(const char* name, unsigned fallback, unsigned minimum, unsigned maximum)
{
	const auto value = read_option(name);
	if (value.empty()) return fallback;
	// Accept decimal values only; no sign, spaces or overflow.
	if (std::strspn(value.c_str(), "0123456789") == value.size())
	{
		char* end = nullptr;
		unsigned long parsed = std::strtoul(value.c_str(), &end, 10);
		if (!*end && parsed >= minimum && parsed <= maximum)
			return static_cast<unsigned>(parsed);
	}
	errorprintf("[BGB link] invalid %s (allowed %u..%u ms); using default\n",
		name, minimum, maximum);
	return fallback;
}

void configure_latency()
{
	reply_timeout_ms = read_ms_option("bgb-reply-timeout-ms", default_io_timeout, 1, 10000);
	send_timeout_ms = read_ms_option("bgb-send-timeout-ms", default_io_timeout, 1, 10000);
	pace_wait_ms = read_ms_option("bgb-pace-wait-ms", 10, 0, 100);
	stall_progress_timeout_ms = read_ms_option("bgb-stall-timeout-ms", 250, 1, 10000);
	// Preserve the existing catch-up cap and its override. Only ordinary
	// discretionary peer stalls use the wider, independent six-frame limit.
	unsigned lead = read_ms_option("bgb-lead-ms", 0xffffffffu, 0, 5000);
	sync_lead_ticks = lead == 0xffffffffu ? default_catchup_lead_ticks :
		static_cast<int64_t>(lead) * stamp_frequency / 1000;
	unsigned stall = read_ms_option("bgb-stall-lead-ms", 0xffffffffu, 0, 5000);
	stall_lead_ticks = stall == 0xffffffffu ? default_stall_lead_ticks :
		static_cast<int64_t>(stall) * stamp_frequency / 1000;
}

struct socket_failure
{
	const char* operation = nullptr;
	const char* detail = nullptr;
	int code = 0;
};

void print_failure(const socket_failure& f, bool report_error = true)
{
	if (!f.operation) return;
	std::string text = std::string("[BGB link] transport: ") + f.operation + ": " + f.detail;
	if (f.code)
	{
#ifdef _WIN32
		char message[512]{};
		DWORD n = FormatMessageA(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
			nullptr, static_cast<DWORD>(f.code), 0, message, static_cast<DWORD>(sizeof(message)), nullptr);
		while (n && (message[n - 1] == '\r' || message[n - 1] == '\n'))
			message[--n] = 0;
		text += " (Winsock " + std::to_string(f.code) + ": " + (n ? message : "unknown error") + ")";
#else
		text += " (errno " + std::to_string(f.code) + ": " + std::strerror(f.code) + ")";
#endif
	}
	if (report_error) errorprintf("%s\n", text.c_str());
	else if (host_console::stderr_available()) std::fprintf(stderr, "%s\n", text.c_str());
}

int trace_level = 0;
// Explicit BGB tracing and command-line endpoints retain lifecycle messages.
#define bgb_info(...) do { if (trace_level || options::get("bgb-listen") || options::get("bgb-connect")) \
	std::fprintf(stderr, __VA_ARGS__); \
	else dbgfprintf(stderr, __VA_ARGS__); } while (false)
clock_type::time_point session_start, last_report;
struct trace_event
{
	int64_t host_us = 0;
	uint64_t tclock = 0;
	bool outgoing = false;
	packet bytes{};
};
struct diagnostics
{
	std::array<trace_event, 32> history{};
	size_t cursor = 0, count = 0;
	uint64_t passive_deferred = 0, passive_deferred_accepted = 0, passive_deferred_declined = 0;
	uint64_t turnaround_grants = 0, turnaround_denied = 0, turnaround_clocks = 0, turnaround_max = 0;
	uint64_t tx = 0, rx = 0, master_requests = 0, active_replies = 0,
		inactive_replies = 0, passive_requests = 0, passive_declines = 0,
		unexpected_replies = 0, stale_stamps = 0, wraps = 0, pace_waits = 0;
	int64_t pace_us = 0, reply_total_us = 0, reply_max_us = 0, reply_last_us = 0;
	bool have_tx_byte = false, have_rx_byte = false;
	bool have_reply_latency = false;
	trace_event last_tx_byte{}, last_rx_byte{};
	clock_type::time_point last_rx{}, last_stamp{}, request_start{};
	clock_type::time_point rate_sample{};
	uint64_t rate_local = 0;
	int64_t rate_remote = 0;
	bool rate_valid = false;
} diag;
link_bgb_diagnostics observation;

int64_t elapsed_us(clock_type::time_point from, clock_type::time_point to)
{
	return std::chrono::duration_cast<std::chrono::microseconds>(to - from).count();
}
long long num(int64_t value) { return static_cast<long long>(value); }
unsigned long long unum(uint64_t value) { return static_cast<unsigned long long>(value); }

const char* command_name(const packet& p)
{
	switch (p[0])
	{
	case 1: return "VERSION";
	case 101: return "JOYPAD";
	case sync1: return "SYNC1";
	case sync2: return "SYNC2";
	case sync3: return p[1] == 0 ? "TIMESTAMP" : "INACTIVE";
	case status: return "STATUS";
	case wantdisconnect: return "WANTDISCONNECT";
	default: return "UNKNOWN";
	}
}
bool byte_packet(const packet& p)
{
	return p[0] == sync1 || p[0] == sync2 || (p[0] == sync3 && p[1] == 1);
}
void print_event(const trace_event& e)
{
	std::fprintf(stderr, "[BGB trace] +%.3f ms T=%llu %s %-10s",
		e.host_us / 1000.0, unum(e.tclock), e.outgoing ? "TX" : "RX",
		command_name(e.bytes));
	for (uint8_t b : e.bytes) std::fprintf(stderr, " %02X", unsigned(b));
	std::fputc('\n', stderr);
}
void record_packet(bool outgoing, const packet& p)
{
	// Count only complete transport packets, on their existing delivery
	// paths. Trace history, packet contents and wall-clock sampling stay opt-in.
	if (outgoing) ++diag.tx;
	else ++diag.rx;
	if (!trace_level) return;
	auto now = clock_type::now();
	trace_event e{};
	e.host_us = elapsed_us(session_start, now);
	e.tclock = clocks; e.outgoing = outgoing; e.bytes = p;
	diag.history[diag.cursor] = e;
	diag.cursor = (diag.cursor + 1) % diag.history.size();
	if (diag.count < diag.history.size()) ++diag.count;
	if (outgoing)
	{
		if (byte_packet(p)) { diag.last_tx_byte = e; diag.have_tx_byte = true; }
	}
	else
	{
		diag.last_rx = now;
		if (byte_packet(p)) { diag.last_rx_byte = e; diag.have_rx_byte = true; }
	}
	if (trace_level >= 3 || (trace_level >= 2 && !(p[0] == sync3 && p[1] == 0)))
		print_event(e);
}
void begin_diagnostics()
{
	observation = {};
	auto value = read_option("bgb-trace");
	trace_level = value == "3" ? 3 : value == "2" ? 2 : value == "1" ? 1 : 0;
	if (trace_level) host_console::request_output(false, true);
	diag = diagnostics{};
	session_start = last_report = clock_type::now();
	configure_latency();
	if (trace_level || reply_timeout_ms != default_io_timeout || send_timeout_ms != default_io_timeout ||
		pace_wait_ms != 10 || sync_lead_ticks != default_catchup_lead_ticks ||
		stall_lead_ticks != default_stall_lead_ticks || stall_progress_timeout_ms != 250)
		std::fprintf(stderr, "[BGB link] reply_timeout=%u ms send_timeout=%u ms catchup_lead=%.3f ms stall_lead=%.3f ms pace_wait=%u ms stall_timeout=%u ms%s\n",
			reply_timeout_ms, send_timeout_ms, sync_lead_ticks * 1000.0 / stamp_frequency,
			stall_lead_ticks * 1000.0 / stamp_frequency,
			pace_wait_ms, stall_progress_timeout_ms, pace_wait_ms == 0 ? " (pacing disabled)" : "");
}
void dump_history()
{
	if (!trace_level) return;
	if (diag.have_tx_byte) { std::fprintf(stderr, "[BGB trace] last serial TX:\n"); print_event(diag.last_tx_byte); }
	if (diag.have_rx_byte) { std::fprintf(stderr, "[BGB trace] last serial RX:\n"); print_event(diag.last_rx_byte); }
	std::fprintf(stderr, "[BGB trace] last %zu complete packets (oldest first):\n", diag.count);
	size_t first = (diag.cursor + diag.history.size() - diag.count) % diag.history.size();
	for (size_t i = 0; i < diag.count; ++i)
		print_event(diag.history[(first + i) % diag.history.size()]);
}

packet make_packet(uint8_t command, uint8_t b1 = 0, uint8_t b2 = 0, uint32_t stamp = 0)
{
	return {{command, b1, b2, 0, uint8_t(stamp), uint8_t(stamp >> 8),
		uint8_t(stamp >> 16), uint8_t(stamp >> 24)}};
}
uint32_t timestamp(const packet& p)
{
	return (uint32_t(p[4]) | uint32_t(p[5]) << 8 |
		uint32_t(p[6]) << 16 | uint32_t(p[7]) << 24) & timestamp_mask;
}

// 1 = ready, 0 = timeout, -1 = error. Use one absolute deadline.
int ready(socket_handle s, bool write, clock_type::time_point deadline, socket_failure& failure,
	bool also_read = false)
{
#ifndef _WIN32
	if (s >= FD_SETSIZE)
	{
		failure = {"select", "socket descriptor exceeds FD_SETSIZE", 0};
		return -1;
	}
#endif
	for (;;)
	{
		auto us = std::chrono::duration_cast<std::chrono::microseconds>(deadline - clock_type::now()).count();
		if (us < 0) us = 0;
		timeval tv{};
		tv.tv_sec = static_cast<long>(us / 1000000);
		tv.tv_usec = static_cast<long>(us % 1000000);
		fd_set readers, writers, errors;
		FD_ZERO(&readers); FD_SET(s, &readers);
		FD_ZERO(&writers); FD_SET(s, &writers);
		FD_ZERO(&errors); FD_SET(s, &errors);
#ifdef _WIN32
		int n = select(0, (write && !also_read) ? nullptr : &readers, write ? &writers : nullptr, &errors, &tv);
#else
		int n = select(s + 1, (write && !also_read) ? nullptr : &readers, write ? &writers : nullptr, &errors, &tv);
#endif
		if (n >= 0)
		{
			if (FD_ISSET(s, &errors))
			{
				int error = 0;
#ifdef _WIN32
				int len = sizeof(error);
#else
				socklen_t len = sizeof(error);
#endif
				if (getsockopt(s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&error), &len) != 0)
					error = socket_error();
				failure = {write ? "select(write)" : "select(read)", "exceptional socket condition", error};
				return -1;
			}
			return n ? 1 : 0;
		}
		int error = socket_error();
		if (!interrupted(error))
		{
			failure = {write ? "select(write)" : "select(read)", "system call failed", error};
			return -1;
		}
		if (clock_type::now() >= deadline) return 0;
	}
}

struct tcp_stream
{
	socket_handle socket = bad_socket;
	socket_handle listener = bad_socket;
	bool initialized = false;
	packet rx{};
	size_t used = 0;
	size_t sent = 0;
	socket_failure failure{};
	host_lookup::request lookup;
	host_lookup::addresses candidates;
	unsigned next_candidate = 0;
	uint16_t destination_port = 0;

	// Established connection only. A packet owns its original wire
	// timestamp, even if TCP cannot accept it immediately.
	struct queued_packet
	{
		packet bytes{};
		clock_type::time_point enqueued{};
	};
	static constexpr size_t tx_capacity = 64;
	std::array<queued_packet, tx_capacity> tx{};
	size_t tx_head = 0, tx_count = 0, tx_offset = 0, tx_high_water = 0;
	uint64_t tx_would_block = 0, tx_partial = 0;

	clock_type::time_point tx_deadline() const
	{
		return tx[tx_head].enqueued + milliseconds(send_timeout_ms);
	}

	bool fail(const char* operation, const char* detail, int error = 0)
	{
		failure = {operation, detail, error};
		return false;
	}

	void describe_buffers()
	{
		if (!trace_level) return;
		// Winsock may return a one-byte boolean. Zero-initialize so the
		// untouched high bytes cannot turn TRUE into e.g. -255.
		int nodelay = 0, snd = 0, rcv = 0;
#ifdef _WIN32
		int len = sizeof(int);
#else
		socklen_t len = sizeof(int);
#endif
		if (getsockopt(socket, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<char*>(&nodelay), &len) != 0) nodelay = -1;
		else nodelay = nodelay != 0 ? 1 : 0;
		len = sizeof(int);
		if (getsockopt(socket, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<char*>(&snd), &len) != 0) snd = -1;
		len = sizeof(int);
		if (getsockopt(socket, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<char*>(&rcv), &len) != 0) rcv = -1;
		std::fprintf(stderr, "[BGB trace] TCP_NODELAY=%d SO_SNDBUF=%d SO_RCVBUF=%d (bytes; -1=unknown)\n",
			nodelay, snd, rcv);
	}

	bool initialize()
	{
#ifdef _WIN32
		WSADATA data{};
		int error = WSAStartup(MAKEWORD(2, 2), &data);
		if (error) return fail("WSAStartup", "initialization failed", error);
#endif
		initialized = true;
		return true;
	}
	void close_peer()
	{
		if (socket != bad_socket) close_socket(socket);
		socket = bad_socket;
		used = sent = 0;
		tx_head = tx_count = tx_offset = tx_high_water = 0;
		tx_would_block = tx_partial = 0;
	}
	void close()
	{
		lookup.cancel(); candidates = {}; next_candidate = 0;
		close_peer();
		if (listener != bad_socket) close_socket(listener);
		listener = bad_socket;
#ifdef _WIN32
		if (initialized) WSACleanup();
#endif
		initialized = false;
	}
	bool prepare_socket(const host_socket_address& addr)
	{
		failure = {};
		socket = ::socket(addr.family, SOCK_STREAM, IPPROTO_TCP);
		if (socket == bad_socket) return fail("socket", "creation failed", socket_error());
		if (!nonblocking(socket)) return fail("nonblocking", "configuration failed", socket_error());
		return true;
	}

	bool configure_peer()
	{
		int one = 1;
		if (setsockopt(socket, IPPROTO_TCP, TCP_NODELAY,
			reinterpret_cast<const char*>(&one), sizeof(one)) != 0)
			return fail("setsockopt(TCP_NODELAY)", "failed", socket_error());
		describe_buffers();
		return true;
	}

	bool start_listener(const char* ip, uint16_t port)
	{
		host_lookup::address literal;
		failure = {};
		if (!host_lookup::numeric(ip, literal)) return fail("bind", "invalid numeric IP endpoint");
		if (!initialize()) return false;
		const host_socket_address addr(literal, port);
		if (!prepare_socket(addr)) return false;
		if (literal.ipv6)
		{
			const int only = 1;
			if (setsockopt(socket, IPPROTO_IPV6, IPV6_V6ONLY, reinterpret_cast<const char*>(&only), sizeof(only)) != 0)
				return fail("setsockopt(IPV6_V6ONLY)", "failed", socket_error());
		}
#ifndef _WIN32
		// A deliberate close may leave an accepted connection in TIME_WAIT.
		// Let the user explicitly listen again on the same address/port;
		// this does not allow a second live TCP listener on that endpoint.
		int one = 1;
		if (setsockopt(socket, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one)) != 0)
			return fail("setsockopt(SO_REUSEADDR)", "failed", socket_error());
#endif
		if (::bind(socket, addr.data(), addr.length) != 0)
			return fail("bind", "failed", socket_error());
		if (::listen(socket, 1) != 0)
			return fail("listen", "failed", socket_error());
		listener = socket;
		socket = bad_socket;
		return true;
	}

	// One nonblocking accept attempt. The listening socket remains open
	// independently of the current peer, for later connections.
	// 1 = accepted, 0 = no client, -1 = accept error.
	int accept_peer()
	{
		failure = {};
		socket_handle peer = ::accept(listener, nullptr, nullptr);
		if (peer == bad_socket)
		{
			int e = socket_error();
			if (pending(e) || interrupted(e)) return 0;
#ifdef _WIN32
			if (e == WSAECONNRESET || e == WSAECONNABORTED) return 0;
#else
			if (e == ECONNABORTED) return 0;
#endif
			fail("accept", "failed", e);
			return -1;
		}
		socket = peer;
		used = sent = 0;
		return 1;
	}

	// Try each resolved address at most once under the original connect
	// deadline. Numeric endpoints take the existing immediate path.
	int try_candidates()
	{
		while (next_candidate < candidates.count)
		{
			close_peer();
			const host_socket_address addr(candidates.values[next_candidate++], destination_port);
			if (!prepare_socket(addr)) continue;
			if (::connect(socket, addr.data(), addr.length) == 0) return 1;
			const int e = socket_error();
			if (pending(e) || interrupted(e)) return 0;
			fail("connect", "failed", e);
		}
		return -1;
	}

	int poll_lookup()
	{
		const auto result = lookup.poll(candidates);
		if (result == host_lookup::status::waiting) return 0;
		lookup.cancel();
		if (result != host_lookup::status::found)
		{
			fail("getaddrinfo", "hostname could not be resolved");
			return -1;
		}
		return try_candidates();
	}

	int start_connect(const char* ip, uint16_t port)
	{
		failure = {};
		if (!initialize()) return -1;
		destination_port = port;
		next_candidate = 0; candidates = {};
		if (!lookup.start(ip, true))
		{
			fail("getaddrinfo", "invalid endpoint or resolver busy");
			return -1;
		}
		return poll_lookup();
	}

	// Only poll writability/exceptional status; a writable socket alone
	// does not imply a successful connect. Check SO_ERROR before starting
	// the protocol handshake. No positive select timeout is used.
	int poll_connect()
	{
		if (lookup.active()) return poll_lookup();
		failure = {};
		int r = ready(socket, true, clock_type::now(), failure);
		if (r < 0 && next_candidate < candidates.count) return try_candidates();
		if (r != 1) return r;
		int error = 0;
#ifdef _WIN32
		int len = sizeof(error);
#else
		socklen_t len = sizeof(error);
#endif
		if (getsockopt(socket, SOL_SOCKET, SO_ERROR,
			reinterpret_cast<char*>(&error), &len) != 0)
		{
			fail("getsockopt(SO_ERROR)", "failed", socket_error());
			return next_candidate < candidates.count ? try_candidates() : -1;
		}
		if (error)
		{
			fail("connect", "asynchronous connect failed", error);
			return next_candidate < candidates.count ? try_candidates() : -1;
		}
		return 1;
	}

	// Handshake-only I/O: at most one socket call per attempt.
	// Preserve incomplete packets across frames, without select or sleeps.
	// 1 = complete packet, 0 = would block / partial packet, -1 = error.
	int try_send(const packet& p)
	{
		failure = {};
#ifdef _WIN32
		int flags = 0;
#else
		int flags = MSG_NOSIGNAL;
#endif
		int n = ::send(socket, reinterpret_cast<const char*>(p.data() + sent),
			static_cast<int>(p.size() - sent), flags);
		if (n > 0) sent += n;
		else
		{
			if (n == 0) { fail("send", "zero bytes written"); return -1; }
			int e = socket_error();
			if (pending(e) || interrupted(e)) return 0;
			fail("send", "system call failed", e);
			return -1;
		}
		if (sent != p.size()) return 0;
		record_packet(true, p);
		sent = 0;
		return 1;
	}

	int try_receive(packet& p)
	{
		failure = {};
		int n = ::recv(socket, reinterpret_cast<char*>(rx.data() + used),
			static_cast<int>(rx.size() - used), 0);
		if (n > 0) used += n;
		else
		{
			if (n == 0)
			{
				fail("recv", used ? "peer closed with incomplete packet (TCP EOF)" :
					"peer closed cleanly (TCP EOF)");
				return -1;
			}
			int e = socket_error();
			if (pending(e) || interrupted(e)) return 0;
			fail("recv", "system call failed", e);
			return -1;
		}
		if (used != rx.size()) return 0;
		p = rx;
		used = 0;
		record_packet(false, p);
		return 1;
	}

	bool enqueue(const packet& p)
	{
		if (tx_count == tx_capacity)
			return fail("send", "outgoing packet queue full");
		tx[(tx_head + tx_count) % tx_capacity] = {p, clock_type::now()};
		++tx_count;
		if (tx_count > tx_high_water) tx_high_water = tx_count;
		return true;
	}

	// Never wait for socket writability here. Bound work even if many
	// packets can be sent at once. Preserve the head's byte offset.
	// -1 = fatal error, 0 = no progress, 1 = at least one byte written.
	int flush_tx()
	{
		if (!tx_count) return 0;
		failure = {};
		bool progress = false;
		for (unsigned attempt = 0; attempt < 8 && tx_count; ++attempt)
		{
			if (clock_type::now() >= tx_deadline())
			{
				fail("send", "queued packet write deadline expired");
				return -1;
			}
			const auto& p = tx[tx_head].bytes;
#ifdef _WIN32
			int flags = 0;
#else
			int flags = MSG_NOSIGNAL;
#endif
			const int n = ::send(socket, reinterpret_cast<const char*>(p.data() + tx_offset),
				static_cast<int>(p.size() - tx_offset), flags);
			if (n > 0)
			{
				progress = true;
				tx_offset += static_cast<size_t>(n);
				if (tx_offset != p.size()) { ++tx_partial; continue; }
				record_packet(true, p);
				tx_offset = 0;
				tx_head = (tx_head + 1) % tx_capacity;
				--tx_count;
				continue;
			}
			if (n == 0) { fail("send", "zero bytes written"); return -1; }
			const int e = socket_error();
			if (interrupted(e)) continue;
			if (pending(e)) { ++tx_would_block; break; }
			fail("send", "system call failed", e);
			return -1;
		}
		return progress ? 1 : 0;
	}

};

tcp_stream stream;
enum class handshake_phase { idle, connecting, send_version, receive_version, send_status, send_timestamp };
handshake_phase handshake = handshake_phase::idle;
// Transport availability is independent of cartridge/guest availability.
bool local_running = true, local_paused = false;
uint8_t handshake_status = status_running | status_support_reconnect;
uint8_t local_status_flags()
{
	return status_support_reconnect | (local_running ? status_running : 0) | (local_paused ? status_paused : 0);
}
clock_type::time_point connect_deadline{}, handshake_deadline{};
unsigned handshake_timeout_ms = 10000;
// Endpoint policy persists between TCP sessions, never guest timing state.
// Only an established peer that advertised reconnect can initiate a retry.
std::string connect_address;
uint16_t connect_port = 0;
bool reconnecting = false;
clock_type::time_point retry_at{};
constexpr auto reconnect_interval = milliseconds(1000);
bool peer_supports_reconnect = false, peer_wants_disconnect = false;
const packet version_packet = {{1, 1, 4, 0, 0, 0, 0, 0}};
uint64_t next_sync = frame_clocks;
bool master_active = false, master_waiting = false;
bool master_deadline_valid = false;
clock_type::time_point master_deadline{};
// Sticky until consumed by the host frame pacer. Mark potentially
// blocking socket waits, not a heartbeat or a connected socket.
bool host_wait_pending = false;
// Standalone callers retain the original in-tick pacing by default.
bool host_frame_pacing = false;
link_bgb_wait_callback host_wait_callback = nullptr;
void* host_wait_context = nullptr;
link_bgb_pause_requested pause_requested = nullptr;
link_bgb_pause_service pause_service = nullptr;
void* pause_context = nullptr;
// A conservative instruction-boundary scheduling hint, not a hardware
// timing constant. If an instruction still crosses the edge, exchange_bit
// retains its exact-edge fallback.
constexpr uint16_t reply_guard_clocks = 64;
constexpr unsigned max_reply_slice_ms = 2;
uint8_t master_reply = 0xFF, master_bits = 0;
uint8_t slave_byte = 0, slave_bits = 0;
uint64_t slave_edge = 0;
// The external wire is driven by the *master*, regardless of local CPU
// speed or SC bit 1. Capture its bit period when accepting a byte.
constexpr unsigned bgb_serial_bit_dots(uint8_t control)
{
	const unsigned cpu_clocks = (control & 2) ? 16 : 512;
	return cpu_clocks >> unsigned((control & 4) != 0);
}
constexpr bool valid_master_control(uint8_t control)
{
	return (control & 0xF9) == 0x81;
}
uint8_t master_wire_control(uint8_t control)
{
	// SC readback masks set reserved bits; in DMG bit 1 reads high.
	// Only native CGB SC bit 1 is the fast-clock selection.
	return uint8_t(0x81 | (cgb_clock.native_mode ?
		((control & 2) | (cgb_clock.double_speed ? 4 : 0)) : 0));
}
unsigned slave_period_dots = 512;
// A passive byte can complete between transport polls, before the guest
// has executed its next external SC write. This also occurs at DMG's
// slow serial rate when host scheduling compresses packet delivery.
// Retain a bounded turnaround opportunity after a completed passive byte.
// This is an eligibility deadline only, never a serial clock edge.
uint64_t slave_rearm_until = 0;
// BGB can finish an already answered master byte while the local guest
// is still frozen at a host frame boundary. Keep one unresolved SYNC1
// until the local byte finishes and the guest actually re-arms SC.
// Both bounds are local policy, not hardware clocks or BGB wire constants.
constexpr uint64_t passive_rearm_clocks = 8 * 512;
constexpr auto passive_deferral_window = milliseconds(50);
struct deferred_passive_transfer
{
	bool pending = false;
	packet request{};
	uint64_t guest_deadline = 0, id = 0;
	clock_type::time_point arrival{}, deadline{};
} deferred_passive;
uint64_t next_passive_id = 0;
// Only an already deferred slave request may borrow guest execution
// from a held frame gate. Credit is relative to the gate entry, not
// absolute wire clocks or a mutable reference correction.
constexpr uint64_t turnaround_allowance = 8 * 512 + passive_rearm_clocks;
struct serial_turnaround_state
{
	bool episode = false, active = false;
	uint64_t anchor_clocks = 0, start = 0, until = 0, request_id = 0;
	int64_t anchor_remote = 0, last_grant_remote = 0, last_progress = 0;
	clock_type::time_point progress_deadline{};
} turnaround;
bool turnaround_due(uint64_t at)
{
	return turnaround.active && deferred_passive.pending &&
		deferred_passive.id == turnaround.request_id && at >= turnaround.until;
}
bool remote_running = false, remote_paused = false, have_remote_time = false;
clock_type::time_point pause_started{};
bool serial_paused() { return local_paused || (remote_running && remote_paused); }
clock_type::time_point reply_clock()
{
	return serial_paused() ? pause_started : clock_type::now();
}
void update_pause_clock(bool was_paused)
{
	const auto now = clock_type::now();
	if (!was_paused && serial_paused()) pause_started = now;
	else if (was_paused && !serial_paused())
	{
		const auto held = now - pause_started;
		if (master_deadline_valid) master_deadline += held;
		if (deferred_passive.pending) deferred_passive.deadline += held;
		pause_started = {};
	}
}
uint32_t previous_remote_stamp = 0;
int64_t remote_elapsed = 0;
uint64_t local_origin = 0;
uint32_t remote_origin = 0;
// Only periodic SYNC3(0) packets represent the continuous peer clock
// stream. SYNC1 timestamps still feed the original serial/reference
// estimator, but cannot create or maintain host pacing authority.
// A 50 ms silence window is host policy, not a wire timing constant.
constexpr auto clock_stream_window = milliseconds(50);
constexpr unsigned clock_stream_required_advances = 2;
struct peer_clock_stream
{
	bool seen = false;
	unsigned advances = 0;
	int64_t elapsed = 0; // same unwrapped epoch as remote_elapsed
	clock_type::time_point last_packet{}, last_forward{};

	bool qualified() const { return advances >= clock_stream_required_advances; }
	bool live(clock_type::time_point now) const
	{
		return seen && qualified() && now - last_packet < clock_stream_window;
	}
	const char* name(clock_type::time_point now) const
	{
		if (!seen) return "none";
		if (now - last_packet >= clock_stream_window) return "silent";
		return qualified() ? "live" : "acquiring";
	}
	void observe(clock_type::time_point now, int64_t sample)
	{
		// Stale relative to the preceding heartbeat, not to an unrelated
		// newer SYNC1. A delayed advancing heartbeat can still be valid.
		if (seen && sample < elapsed) return;
		if (!seen || now - last_packet >= clock_stream_window ||
			(!qualified() && now - last_forward >= clock_stream_window))
		{
			seen = true;
			advances = 0;
			elapsed = sample;
			last_packet = last_forward = now;
			return;
		}
		last_packet = now;
		if (sample > elapsed)
		{
			elapsed = sample;
			last_forward = now;
			if (!qualified()) ++advances;
		}
		// Once qualified, equal SYNC3 values explicitly report a frozen
		// clock. They sustain liveness, not credit or watchdog progress.
	}
} clock_stream;
// Timestamp delivery is independent of CPU and frame pacing. Advertise
// already executed guest clocks at the nominal wire cadence (4096 T).
// The sub-nanosecond rounding is host-only, not a guest clock adjustment.
constexpr uint64_t timestamp_quantum = 2048;
constexpr auto timestamp_period = std::chrono::nanoseconds(976563);
constexpr auto frozen_timestamp_interval = milliseconds(2);
struct timestamp_delivery
{
	uint64_t published = 0;
	clock_type::time_point nominal_due{}, next_due{}, last_tx{};

	void immediate(clock_type::time_point now, uint64_t actual)
	{
		published = actual;
		last_tx = now;
		nominal_due = next_due = now + timestamp_period;
	}

	bool take(clock_type::time_point now, uint64_t actual, uint64_t& value)
	{
		if (now < next_due || actual < published) return false;
		const uint64_t available = actual - published;
		// Preserve the nominal wire phase across ordinary timer overshoot.
		// Repay a few missed slots with individually spaced real stamps,
		// rather than collapsing them into a single large clock jump.
		// No unbounded wall-time credit or back-to-back packet burst.
		if (!available)
		{
			// Keep the SAME wire cadence even when guest clocks are
			// frozen. A slower duplicate-only cadence can itself starve
			// a packet-sensitive peer during the six-frame hold. Drop
			// missed duplicate slots, not genuine advancing clock slots.
			nominal_due += timestamp_period * (1 + (now - nominal_due) / timestamp_period);
			next_due = (std::max)(nominal_due, now + timestamp_period / 2);
		}
		else
		{
			if (nominal_due < now - 4 * timestamp_period)
				nominal_due = now - 4 * timestamp_period;
			nominal_due += timestamp_period;
			next_due = (std::max)(nominal_due, now + timestamp_period / 2);
		}
		// During legitimate host catch-up, do not accumulate an unbounded
		// wire backlog. Advertise at least the last completed-frame range.
		// This is a delivery bound, NOT a change to the actual-clock gate.
		const uint64_t minimum = available > uint64_t(frame_stamp_ticks) ?
			available - uint64_t(frame_stamp_ticks) : 0;
		const uint64_t advance = (std::min)(available, (std::max)(timestamp_quantum, minimum));
		value = published += advance;
		last_tx = now;
		return true;
	}
} delivery;
host_wait::adaptive_margin timestamp_wait_margin;

// The first packet is a provisional phase, not proof both endpoints
// have reached a common running relation. Acquire at frame service
// boundaries where the local clock is not in the middle of a fast burst.
// Acquisition is bounded by time AND the original stall threshold once
// the peer has shown continuing clock progress. An isolated startup stamp
// remains provisional rather than freezing the guest against stale evidence.
// No recovery credit is granted while the initial reference is unconfirmed.
constexpr auto calibration_grace = milliseconds(1000);
constexpr size_t calibration_samples = 8;
constexpr int64_t calibration_spread_ticks = frame_stamp_ticks / 2;
constexpr int64_t calibration_min_progress = 4 * frame_stamp_ticks;
// Initial streaming evidence: two genuine forward observations following
// an anchor, with no silent gap longer than the existing serial window.
// A distinct serial-synchronized lock is also valid confirmation.
constexpr auto provisional_progress_window = milliseconds(50);
constexpr unsigned provisional_required_advances = 2;
enum class reference_stage { immediate, acquiring, provisional, calibrated, fallback };
struct phase_calibration
{
	struct sample { uint64_t local; int64_t remote, lead; };
	std::array<sample, calibration_samples> samples{};
	size_t count = 0;
	clock_type::time_point deadline{}, last_progress{};
	unsigned advances = 0;
	reference_stage stage = reference_stage::immediate;
	int64_t correction = 0;
	void begin(clock_type::time_point now)
	{
		*this = {};
		stage = reference_stage::acquiring;
		deadline = now + calibration_grace;
		last_progress = now;
	}
	bool unconfirmed() const
	{
		return stage == reference_stage::acquiring || stage == reference_stage::provisional;
	}
	bool streaming() const { return advances >= provisional_required_advances; }
	// Called only for a genuinely advancing unwrapped timestamp. Once
	// confirmed, neither a gap nor drift can re-anchor this reference.
	// Renew an isolated, still tentative anchor after a silent gap; the
	// unwrapped wire counters and any established serial epoch stay intact.
	bool forward(clock_type::time_point now, int64_t raw_lead)
	{
		if (!unconfirmed() || streaming()) return false;
		if (now - last_progress >= provisional_progress_window)
		{
			begin(now);
			correction = raw_lead;
			return true;
		}
		if (stage == reference_stage::provisional)
		{
			stage = reference_stage::acquiring;
			count = 0;
			deadline = now + calibration_grace;
		}
		last_progress = now;
		++advances;
		return false;
	}
	void observe(clock_type::time_point now, uint64_t local, int64_t remote, int64_t lead)
	{
		if (stage != reference_stage::acquiring) return;
		if (now >= deadline) { stage = reference_stage::fallback; return; }
		// Repeated service of the same or nearly same guest frame cannot
		// manufacture samples. Both counters must really have advanced.
		if (count && local - samples[count - 1].local < uint64_t(frame_stamp_ticks / 2)) return;
		if (count == samples.size())
		{
			for (size_t i = 1; i < count; ++i) samples[i - 1] = samples[i];
			--count;
		}
		samples[count++] = {local, remote, lead};
		if (count != samples.size() || local - samples[0].local < uint64_t(calibration_min_progress) ||
			remote - samples[0].remote < calibration_min_progress) return;
		std::array<int64_t, calibration_samples> sorted{};
		for (size_t i = 0; i < count; ++i) sorted[i] = samples[i].lead;
		std::sort(sorted.begin(), sorted.end());
		if (sorted.back() - sorted.front() > calibration_spread_ticks) return;
		correction = sorted[count / 2 - 1] + (sorted[count / 2] - sorted[count / 2 - 1]) / 2;
		stage = reference_stage::calibrated;
	}
	const char* name() const
	{
		switch (stage)
		{
		case reference_stage::acquiring: return "acquiring";
		case reference_stage::provisional: return "provisional";
		case reference_stage::calibrated: return "calibrated";
		case reference_stage::fallback: return "fallback";
		default: return "immediate";
		}
	}
} phase;
// Serial activity can establish a different clock relationship than idle
// timestamps. Acquire at the start of an accepted serial epoch, never on
// every byte or simply because the old reference is approaching its gate.
// Both clocks must advance for a new idle period; host stalls do not count.
constexpr int64_t serial_idle_ticks = 60 * frame_stamp_ticks;
constexpr auto serial_reference_window = milliseconds(50);
enum class serial_reference_stage { idle, awaiting, locked, fallback };
struct serial_reference_acquisition
{
	serial_reference_stage stage = serial_reference_stage::idle;
	bool have_exchange = false, have_sample = false;
	uint64_t last_local = 0, start_local = 0;
	int64_t last_remote = 0, sample_lead = 0, sample_remote = 0;
	clock_type::time_point deadline{};
	bool pending() const { return stage == serial_reference_stage::awaiting; }
} serial_reference;
bool peer_status_seen = false;
bool paced_timestamps() { return local_running && !local_paused && host_frame_pacing && remote_running && !remote_paused; }
uint32_t stamp() { return wire_stamp(clocks / 2); }
int64_t signed_stamp_delta(uint32_t local, uint32_t remote)
{
	const uint32_t delta = (local - remote) & timestamp_mask;
	return delta < 0x40000000u ? static_cast<int64_t>(delta) :
		static_cast<int64_t>(delta) - 0x80000000LL;
}
int64_t reference_offset()
{
	// Express this diagnostic in the same advertised wire epoch as
	// raw_stamp_delta(). The phase correction itself remains unshifted.
	return signed_stamp_delta(wire_stamp(static_cast<uint32_t>(local_origin) +
		static_cast<uint32_t>(phase.correction)), remote_origin);
}
int64_t normalized_lead()
{
	// Change in the relative offset since the start of this running
	// epoch. Unwrap elapsed clocks so even multiple 31-bit rollovers do
	// not create catch-up credit. Never compare the absolute clocks.
	return static_cast<int64_t>(clocks / 2 - local_origin) - remote_elapsed - phase.correction;
}
int64_t peer_clock_lead()
{
	// Use the same offset as the serial estimator but the independent
	// periodic-clock watermark. Never extrapolate missing peer clocks.
	return normalized_lead() + remote_elapsed - clock_stream.elapsed;
}
int64_t raw_stamp_delta()
{
	return signed_stamp_delta(stamp(), previous_remote_stamp);
}
void serial_reference_fallback(const char* reason)
{
	if (!serial_reference.pending()) return;
	serial_reference.stage = serial_reference_stage::fallback;
	if (trace_level)
		std::fprintf(stderr, "[BGB trace] serial reference fallback reason=%s offset=%lld\n",
			reason, num(reference_offset()));
}
void expire_serial_reference(clock_type::time_point now)
{
	if (serial_reference.pending() &&
		(now >= serial_reference.deadline ||
		 clocks / 2 - serial_reference.start_local > 2 * uint64_t(frame_stamp_ticks)))
		serial_reference_fallback("no stable fresh timestamp pair");
}
void sample_serial_reference(clock_type::time_point now)
{
	expire_serial_reference(now);
	auto& r = serial_reference;
	if (!r.pending() || !have_remote_time || !remote_running || remote_paused) return;
	if (remote_elapsed <= r.sample_remote) return; // duplicates/stale are never evidence
	const int64_t lead = normalized_lead() + phase.correction;
	const bool stable = r.have_sample &&
		lead >= r.sample_lead - calibration_spread_ticks &&
		lead <= r.sample_lead + calibration_spread_ticks;
	r.have_sample = true;
	r.sample_lead = lead;
	r.sample_remote = remote_elapsed;
	if (!stable) return;
	// Do not turn a runaway/watchdog escape into arbitrary recovery credit.
	// Permit a new phase within the actual gate plus one frame of sampling
	// overshoot. This is a bound on reference *change*, not absolute clocks.
	const int64_t shift = lead - phase.correction;
	const int64_t max_shift = stall_lead_ticks + frame_stamp_ticks;
	if (shift > max_shift || shift < -max_shift)
	{
		serial_reference_fallback("phase shift exceeds gate plus one frame");
		return;
	}
	phase.correction = lead;
	phase.stage = reference_stage::calibrated;
	r.stage = serial_reference_stage::locked;
	if (trace_level)
		std::fprintf(stderr, "[BGB trace] serial reference calibrated offset=%lld correction=%lld shift=%lld lead=%lld\n",
			num(reference_offset()), num(phase.correction), num(shift), num(normalized_lead()));
}
void accepted_serial_exchange(bool passive, bool fresh_request_stamp)
{
	if (!paced_timestamps() || !peer_status_seen || !have_remote_time) return;
	const auto now = clock_type::now();
	expire_serial_reference(now);
	auto& r = serial_reference;
	const uint64_t local = clocks / 2;
	const bool new_epoch = !r.have_exchange ||
		(local - r.last_local >= uint64_t(serial_idle_ticks) &&
		 remote_elapsed - r.last_remote >= serial_idle_ticks);
	r.have_exchange = true;
	r.last_local = local;
	r.last_remote = remote_elapsed;
	if (!new_epoch) return;
	r.stage = serial_reference_stage::awaiting;
	r.start_local = local;
	r.deadline = now + serial_reference_window;
	// SYNC2 has no timestamp. For an accepted external-clock request the
	// actual fresh SYNC1 timestamp is a valid first sample; otherwise wait
	// for TWO advancing SYNC3 timestamps AFTER the accepted exchange.
	r.have_sample = passive && fresh_request_stamp;
	r.sample_lead = normalized_lead() + phase.correction;
	r.sample_remote = remote_elapsed;
	if (trace_level)
		std::fprintf(stderr, "[BGB trace] serial reference acquiring role=%s offset=%lld lead=%lld\n",
			passive ? "slave" : "master", num(reference_offset()), num(normalized_lead()));
}
void invalidate_peer_reference()
{
	have_remote_time = false;
	previous_remote_stamp = remote_origin = 0;
	remote_elapsed = 0;
	local_origin = 0;
	phase = {};
	clock_stream = {};
	serial_reference = {};
	turnaround = {};
	diag.rate_valid = false;
}
void report_state(const char* label)
{
	if (!trace_level) return;
	auto now = clock_type::now();
	std::fprintf(stderr, "[BGB trace] %s host=%.3f ms T=%llu local=%08X",
		label, elapsed_us(session_start, now) / 1000.0, unum(clocks), unsigned(stamp()));
	if (have_remote_time)
	{
		std::fprintf(stderr, " peer=%08X raw_delta=%lld reference_offset=%lld normalized_lead=%lld (%.3f ms) stamp_age=%.3f ms",
			unsigned(previous_remote_stamp), num(raw_stamp_delta()), num(reference_offset()), num(normalized_lead()),
			normalized_lead() * 1000.0 / 2097152.0, elapsed_us(diag.last_stamp, now) / 1000.0);
		std::fprintf(stderr, " reference=%s wire_lag=%.3f ms", phase.name(),
			(clocks / 2 >= delivery.published ? clocks / 2 - delivery.published : 0) * 1000.0 / stamp_frequency);
	}
	else std::fprintf(stderr, " peer_timestamp=unknown");
	std::fprintf(stderr, " clock_stream=%s", clock_stream.name(now));
	if (clock_stream.seen)
	{
		std::fprintf(stderr, " clock_stamp_age=%.3f ms",
			elapsed_us(clock_stream.last_packet, now) / 1000.0);
		if (clock_stream.live(now) && !phase.unconfirmed())
			std::fprintf(stderr, " pacing_lead=%lld (%.3f ms)", num(peer_clock_lead()),
				peer_clock_lead() * 1000.0 / stamp_frequency);
	}
	if (have_remote_time)
	{
		const auto us = elapsed_us(diag.rate_sample, now);
		if (diag.rate_valid && us > 0)
		{
			double scale = 100000000.0 / (static_cast<double>(us) * stamp_frequency);
			std::fprintf(stderr, " local_rate=%.1f%% peer_stamp_rate=%.1f%%",
				(clocks / 2 - diag.rate_local) * scale, (remote_elapsed - diag.rate_remote) * scale);
		}
		diag.rate_sample = now;
		diag.rate_local = clocks / 2;
		diag.rate_remote = remote_elapsed;
		diag.rate_valid = true;
	}
	std::fprintf(stderr, " running=%d paused=%d waiting=%d master_bits=%u slave_remaining=%u passive_pending=%d rx_partial=%zu/8",
		int(remote_running), int(remote_paused), int(master_waiting), unsigned(master_bits),
		unsigned(slave_bits), int(deferred_passive.pending), stream.used);
	std::fprintf(stderr, " tx_queue=%zu/%zu tx_high_water=%zu tx_partial=%zu/8 tx_would_block=%llu tx_short_writes=%llu",
		stream.tx_count, tcp_stream::tx_capacity, stream.tx_high_water, stream.tx_offset,
		unum(stream.tx_would_block), unum(stream.tx_partial));
	if (stream.tx_count)
		std::fprintf(stderr, " tx_oldest_age=%.3f ms",
			elapsed_us(stream.tx[stream.tx_head].enqueued, now) / 1000.0);
	if (diag.rx) std::fprintf(stderr, " rx_age=%.3f ms", elapsed_us(diag.last_rx, now) / 1000.0);
	std::fputc('\n', stderr);
	std::fprintf(stderr, "[BGB trace] packets tx=%llu rx=%llu requests=%llu replies=%llu inactive=%llu "
		"passive=%llu declined=%llu unexpected=%llu wraps=%llu stale=%llu pace_waits=%llu pace_ms=%.3f\n",
		unum(diag.tx), unum(diag.rx), unum(diag.master_requests), unum(diag.active_replies),
		unum(diag.inactive_replies), unum(diag.passive_requests), unum(diag.passive_declines),
		unum(diag.unexpected_replies), unum(diag.wraps), unum(diag.stale_stamps),
		unum(diag.pace_waits), diag.pace_us / 1000.0);
	if (diag.passive_deferred)
		std::fprintf(stderr, "[BGB trace] deferred passive queued=%llu accepted=%llu declined=%llu pending=%d\n",
			unum(diag.passive_deferred), unum(diag.passive_deferred_accepted),
			unum(diag.passive_deferred_declined), int(deferred_passive.pending));
	if (diag.turnaround_grants || diag.turnaround_denied)
		std::fprintf(stderr, "[BGB trace] serial turnaround grants=%llu denied=%llu guest_T=%llu max_grant_T=%llu active=%d\n",
			unum(diag.turnaround_grants), unum(diag.turnaround_denied), unum(diag.turnaround_clocks),
			unum(diag.turnaround_max), int(turnaround.active));
	uint64_t replies = diag.active_replies + diag.inactive_replies;
	if (replies)
		std::fprintf(stderr, "[BGB trace] master reply latency last=%.3f ms mean=%.3f ms max=%.3f ms\n",
			diag.reply_last_us / 1000.0, diag.reply_total_us / 1000.0 / replies, diag.reply_max_us / 1000.0);
	if (master_waiting)
		std::fprintf(stderr, "[BGB trace] outstanding master request age=%.3f ms\n",
			elapsed_us(diag.request_start, now) / 1000.0);
}
void record_reply(bool inactive)
{
	diag.reply_last_us = elapsed_us(diag.request_start, clock_type::now());
	diag.have_reply_latency = true;
	if (inactive) ++diag.inactive_replies;
	else ++diag.active_replies;
	if (!trace_level) return;
	diag.reply_total_us += diag.reply_last_us;
	if (diag.reply_last_us > diag.reply_max_us) diag.reply_max_us = diag.reply_last_us;
	if (trace_level >= 2)
		std::fprintf(stderr, "[BGB trace] master reply %s latency=%.3f ms\n",
			inactive ? "inactive" : "active", diag.reply_last_us / 1000.0);
}
void reset_state()
{
	clocks = 0; next_sync = frame_clocks;
	master_active = master_waiting = master_deadline_valid = false; master_bits = 0; master_reply = 0xFF;
	slave_bits = 0; slave_edge = 0; slave_period_dots = 512; slave_rearm_until = 0;
	deferred_passive = {};
	next_passive_id = 0;
	remote_running = remote_paused = false;
	pause_started = local_paused ? clock_type::now() : clock_type::time_point{};
	invalidate_peer_reference();
	peer_status_seen = false;
	peer_supports_reconnect = peer_wants_disconnect = false;
	delivery = {};
	timestamp_wait_margin = {};
}
// A failed write can be observed before reading an already queued
// WANTDISCONNECT. Look for an intention/capability in complete buffered
// packets before choosing the transport policy, without accepting any
// more guest serial events. Never wait here.
void observe_final_intent()
{
	const auto failure = stream.failure;
	for (unsigned i = 0; i < 64; ++i)
	{
		packet p{};
		const auto before = stream.used;
		const int result = stream.try_receive(p);
		if (result < 0 || (!result && stream.used == before)) break;
		if (result != 1) continue;
		if (p[0] == status)
		{
			peer_status_seen = true;
			peer_supports_reconnect = peer_supports_reconnect || (p[1] & status_support_reconnect) != 0;
		}
		else if (p[0] == wantdisconnect)
			peer_wants_disconnect = true;
	}
	stream.failure = failure;
}

void detach(const char* reason, bool allow_reconnect = true)
{
	const bool established = link_bgb_connected;
	const bool version_validated = handshake == handshake_phase::send_status ||
		handshake == handshake_phase::send_timestamp;
	if ((established || version_validated) && allow_reconnect && !peer_wants_disconnect)
		observe_final_intent();
	// Even a final handshake write can race a peer's STATUS/WANTDISCONNECT.
	// Use new-session negotiation once seen; do not inherit old capability.
	const bool session = established || (version_validated && peer_status_seen);
	// Empty lifecycle closes must not erase the last observed failure.
	if (established || handshake != handshake_phase::idle || stream.listener != bad_socket ||
		stream.socket != bad_socket || reconnecting || std::strcmp(reason, "closed") != 0)
	{
		observation.dots = clocks;
		observation.last_reason = peer_wants_disconnect && allow_reconnect ? "Peer requested disconnect" : reason;
		observation.last_detail = stream.failure.detail ? stream.failure.detail : "";
	}
	const bool resume = allow_reconnect && !peer_wants_disconnect &&
		(session ? peer_supports_reconnect : reconnecting);
	// A listener can continue accepting during initial handshake failures,
	// but after a real session it must obey the same negotiated policy.
	const bool keep_listener = allow_reconnect && !peer_wants_disconnect &&
		stream.listener != bad_socket && (!session || resume);
	const bool retry_client = resume && stream.listener == bad_socket &&
		!connect_address.empty() && connect_port != 0;
	if (link_bgb_connected)
	{
		const bool clean_eof = std::strcmp(reason, "connection lost") == 0 &&
			stream.failure.detail && std::strcmp(stream.failure.detail, "peer closed cleanly (TCP EOF)") == 0;
		const bool normal_close = std::strcmp(reason, "closed") == 0 || clean_eof;
		if (normal_close) bgb_info("[BGB link] %s\n", reason);
		else errorprintf("[BGB link] %s\n", reason);
		print_failure(stream.failure, !normal_close);
		if (stream.used)
		{
			std::fprintf(stderr, "[BGB link] incomplete receive: %zu/8 bytes:", stream.used);
			for (size_t i = 0; i < stream.used; ++i)
				std::fprintf(stderr, " %02X", unsigned(stream.rx[i]));
			std::fputc('\n', stderr);
		}
		if (stream.tx_count)
			std::fprintf(stderr, "[BGB link] unsent queue: %zu packet(s), head offset=%zu/8 bytes\n",
				stream.tx_count, stream.tx_offset);
		report_state("disconnect");
		dump_history();
		if (local_running)
		{
			serial_set_exchange_callback(nullptr);
			serial_set_control_callback(nullptr);
			serial_set_console_output(true);
		}
	}
	link_bgb_connected = false;
	handshake = handshake_phase::idle;
	if (keep_listener)
	{
		stream.close_peer();
		bgb_info("[BGB link] waiting for next client\n");
	}
	else stream.close();
	stream.failure = {};
	reset_state();

	reconnecting = retry_client;
	if (reconnecting)
	{
		retry_at = clock_type::now() + reconnect_interval;
		bgb_info("[BGB link] reconnect scheduled in 1000 ms\n");
	}
	else
	{
		connect_address.clear();
		connect_port = 0;
		retry_at = {};
	}
}
int flush_outgoing()
{
	int r = stream.flush_tx();
	if (r < 0) detach("send failed");
	return r;
}
bool send(const packet& p, bool scheduled_timestamp = false)
{
	// Give a full queue one last nonblocking drain attempt before
	// failing the link; never overwrite a packet or reorder the stream.
	if (stream.tx_count == tcp_stream::tx_capacity && flush_outgoing() < 0)
		return false;
	if (!stream.enqueue(p))
	{
		detach("send failed");
		return false;
	}
	// A real serial request must never wait for the heartbeat schedule.
	// It advertises the exact current clock and supersedes any unpublished
	// older stamps. Existing queued packets retain their TCP order.
	if (!scheduled_timestamp && (p[0] == sync1 || (p[0] == sync3 && p[1] == 0)))
		delivery.immediate(clock_type::now(), clocks / 2);
	return flush_outgoing() >= 0;
}
bool publish_due_timestamp(clock_type::time_point now)
{
	// A blocked transport must not accumulate a burst of overdue
	// periodic packets behind pending serial traffic. Retry once drained.
	if (!paced_timestamps() || stream.tx_count) return true;
	uint64_t value = 0;
	if (!delivery.take(now, clocks / 2, value)) return true;
	return send(make_packet(sync3, 0, 0, wire_stamp(value)), true);
}
void observe_timestamp(uint32_t value)
{
	// A stopped/paused peer has no running-clock reference. Its next
	// active epoch may start at a different guest timestamp (new ROM,
	// reset, debugger resume). Do not carry that time into our lead.
	if (!local_running || local_paused || !remote_running || remote_paused) return;
	value &= timestamp_mask;
	if (!have_remote_time)
	{
		have_remote_time = true;
		previous_remote_stamp = remote_origin = value;
		local_origin = clocks / 2;
		if (host_frame_pacing && peer_status_seen)
			phase.begin(clock_type::now());
		if (trace_level)
		{
			diag.last_stamp = clock_type::now();
			std::fprintf(stderr, "[BGB trace] timestamp origin local=%08X remote=%08X reference_offset=%lld reference=%s\n",
				unsigned(stamp()), unsigned(value), num(reference_offset()), phase.name());
		}
		return;
	}
	uint32_t delta = (value - previous_remote_stamp) & timestamp_mask;
	// Ignore stale/out-of-order stamps (including timestamps far behind).
	if (delta < 0x40000000u)
	{
		if (trace_level)
		{
			if (value < previous_remote_stamp) ++diag.wraps;
			diag.last_stamp = clock_type::now();
		}
		remote_elapsed += delta;
		previous_remote_stamp = value;
		if (delta && phase.unconfirmed() && !phase.streaming())
		{
			const auto now = clock_type::now();
			if (phase.forward(now, normalized_lead() + phase.correction) && trace_level)
				std::fprintf(stderr, "[BGB trace] provisional reference renewed offset=%lld after quiet gap\n",
					num(reference_offset()));
		}
	}
	else if (trace_level)
	{
		++diag.stale_stamps;
		if (trace_level >= 2)
			std::fprintf(stderr, "[BGB trace] ignored stale timestamp prev=%08X new=%08X\n",
				unsigned(previous_remote_stamp), unsigned(value));
	}
}
void observe_clock_timestamp(uint32_t value)
{
	// Keep the original timestamp and serial phase handling intact.
	observe_timestamp(value);
	if (local_paused || !have_remote_time || !remote_running || remote_paused) return;
	// Map the periodic watermark into the existing unwrapped epoch. It
	// may trail a more recent serial event; rollover/stale handling for
	// the serial/reference estimator remains unchanged.
	const int64_t sample = remote_elapsed + signed_stamp_delta(value & timestamp_mask, previous_remote_stamp);
	clock_stream.observe(clock_type::now(), sample);
}
bool decline_passive(const char* reason)
{
	++diag.passive_declines;
	if (trace_level)
	{
		if (trace_level >= 2)
			std::fprintf(stderr, "[BGB trace] passive declined: %s\n", reason);
	}
	return send(make_packet(sync3, 1));
}
bool accept_passive(const packet& p, uint8_t outgoing, bool fresh_stamp)
{
	if (!send(make_packet(sync2, outgoing, 0x80))) return false;
	accepted_serial_exchange(true, fresh_stamp);
	slave_byte = p[1];
	slave_bits = 8;
	slave_rearm_until = 0;
	slave_period_dots = bgb_serial_bit_dots(p[2]);
	slave_edge = clocks + slave_period_dots;
	return true;
}
bool decline_deferred_passive(const char* reason)
{
	if (!deferred_passive.pending) return true;
	deferred_passive = {};
	if (trace_level) ++diag.passive_deferred_declined;
	return decline_passive(reason);
}
void defer_passive(const packet& p)
{
	// Called during an actual in-flight local passive byte, or its
	// bounded post-completion re-arm interval. The deadline
	// includes remaining real edges and a bounded ISR re-arm opportunity.
	const auto now = clock_type::now();
	deferred_passive.pending = true;
	deferred_passive.request = p;
	deferred_passive.id = ++next_passive_id;
	deferred_passive.guest_deadline = slave_bits ?
		slave_edge + uint64_t(slave_bits - 1) * slave_period_dots + passive_rearm_clocks : slave_rearm_until;
	deferred_passive.arrival = now;
	// Fast CGB traffic regularly crosses a host-frame delivery boundary.
	// Use the existing mandatory reply timeout rather than aborting a
	// real pending byte after only 50 ms of host scheduling delay. The
	// guest deadline and the six-frame/turnaround limits are unchanged;
	// the original DMG host deferral is unchanged as well.
	deferred_passive.deadline = reply_clock() + (hardware_is_cgb() ?
		milliseconds(reply_timeout_ms) : passive_deferral_window);
	if (trace_level)
	{
		++diag.passive_deferred;
		if (trace_level >= 2)
			std::fprintf(stderr, "[BGB trace] passive deferred T=%llu remaining=%u guest_deadline=%llu\n",
				unum(clocks), unsigned(slave_bits), unum(deferred_passive.guest_deadline));
	}
}
bool service_deferred_passive()
{
	if (!deferred_passive.pending || serial_paused()) return true;
	const auto now = clock_type::now();
	if (now >= deferred_passive.deadline)
		return decline_deferred_passive("deferred host deadline");
	if (clocks >= deferred_passive.guest_deadline)
		return decline_deferred_passive("deferred external port did not re-arm");
	if (turnaround_due(clocks))
		return decline_deferred_passive("serial turnaround credit exhausted");
	if (master_active)
		return decline_deferred_passive("deferred local master active");
	uint8_t outgoing = 0xFF;
	if (slave_bits || !serial_get_external_byte(&outgoing)) return true;

	const auto request = deferred_passive.request;
	const auto arrival = deferred_passive.arrival;
	deferred_passive = {};
	// The historical SYNC1 stamp was observed on arrival. It is not a
	// fresh paired sample at this delayed acceptance. Preserve the
	// serial epoch algorithm; use later advancing SYNC3s if it acquires.
	if (!accept_passive(request, outgoing, false)) return false;
	if (trace_level)
	{
		++diag.passive_deferred_accepted;
		if (trace_level >= 2)
			std::fprintf(stderr, "[BGB trace] passive deferred accepted T=%llu wait=%.3f ms\n",
				unum(clocks), elapsed_us(arrival, now) / 1000.0);
	}
	return true;
}
void handle(const packet& p)
{
	switch (p[0])
	{
	case status:
	{
		const bool was_running = remote_running, was_paused = serial_paused();
		const bool was_active = remote_running && !remote_paused;
		peer_status_seen = true;
		remote_running = (p[1] & status_running) != 0;
		remote_paused = (p[1] & status_paused) != 0;
		update_pause_clock(was_paused);
		// Negotiation is sticky for this TCP session, not a running flag.
		peer_supports_reconnect = peer_supports_reconnect || (p[1] & status_support_reconnect) != 0;
		const bool is_active = remote_running && !remote_paused;
		if (was_running != remote_running || was_active != is_active)
		{
			// Pause/resume preserves a byte in flight; stop/start may
			// instead represent cartridge replacement.
			if (was_running != remote_running)
			{
				if (!decline_deferred_passive("deferred peer status changed")) break;
				slave_rearm_until = 0;
			}
			invalidate_peer_reference();
		}
		if (trace_level)
			std::fprintf(stderr, "[BGB trace] peer status=0x%02X running=%d paused=%d reconnect=%d\n",
				unsigned(p[1]), int(remote_running), int(remote_paused), int(peer_supports_reconnect));
		break;
	}
	case sync1:
	{
		const bool had_time = have_remote_time;
		const int64_t before = remote_elapsed;
		observe_timestamp(timestamp(p));
		const bool fresh = have_remote_time && (!had_time || remote_elapsed > before);
		++diag.passive_requests;
		if (!local_running)
		{
			decline_passive("no local cartridge");
			break;
		}
		if (deferred_passive.pending)
		{
			// The wire has no request ID. A master must await its
			// response before sending another unresolved SYNC1. Do not
			// overwrite or send out-of-order replies to such a peer.
			if (decline_deferred_passive("deferred request superseded by pipelined SYNC1"))
				decline_passive("pipelined SYNC1 while passive reply pending");
			break;
		}
		if (!valid_master_control(p[2]) || master_active)
		{
			decline_passive(!valid_master_control(p[2]) ? "unsupported speed/control" : "local master active");
			break;
		}
		if (slave_bits)
		{
			defer_passive(p);
			break;
		}
		uint8_t outgoing = 0xFF;
		if (!serial_get_external_byte(&outgoing))
		{
			// A new link byte can arrive after the eighth edge but
			// before the receiving SC write, including DMG when wall-time
			// delivery bunches. Reuse deferred requests rather than returning
			// FF during that tiny transport-induced hole. No pending/old byte is
			// needed after the bounded post-completion interval expires.
			if (clocks < slave_rearm_until)
				defer_passive(p);
			else decline_passive("external port not armed");
			break;
		}
		accept_passive(p, outgoing, fresh);
		break;
	}
	case sync2:
		if (master_waiting && p[2] == 0x80)
		{
			record_reply(false);
			accepted_serial_exchange(false, false);
			master_reply = p[1];
			master_waiting = false;
			master_deadline_valid = false;
		}
		else if (trace_level) ++diag.unexpected_replies;
		break;
	case sync3:
		if (p[1] == 1 && master_waiting)
		{
			record_reply(true);
			master_reply = 0xFF;
			master_waiting = false;
			master_deadline_valid = false;
		}
		else if (p[1] == 0)
		{
			const int64_t before = remote_elapsed;
			observe_clock_timestamp(timestamp(p));
			if (serial_reference.pending() && remote_elapsed > before)
				sample_serial_reference(clock_type::now());
		}
		else if (p[1] == 1 && trace_level) ++diag.unexpected_replies;
		break;
	case wantdisconnect:
		// This is an intention, not a serial event or a disconnect ACK.
		// Honor the TCP close when it arrives; never reconnect afterward.
		peer_wants_disconnect = true;
		bgb_info("[BGB link] peer requested no reconnect (command 109)\n");
		break;
	default:
		// Includes optional joypad / unknown command.
		break;
	}
}
bool pump(clock_type::time_point deadline, bool record_host_wait = true)
{
	// While the guest waits for a reply or pacing, writes must remain
	// serviceable too: the peer may still be waiting for our request.
	// No additional positive wait is introduced by this queue.
	for (;;)
	{
		// Expire a pending passive response even if the guest is held
		// by the unchanged peer gate and the peer sends no more bytes.
		if (!service_deferred_passive()) return false;
		int written = flush_outgoing();
		if (written < 0) return false;
		packet p{};
		const size_t before = stream.used;
		int r = stream.try_receive(p);
		if (r < 0) { detach("connection lost"); return false; }
		if (r == 1) { handle(p); return link_bgb_connected; }
		if (written || stream.used != before) return true;
		if (clock_type::now() >= deadline) return false;

		auto until = deadline;
		const bool want_write = stream.tx_count != 0;
		if (want_write && stream.tx_deadline() < until) until = stream.tx_deadline();
		// A positive host wait deliberately stops emulated clock progress.
		if (record_host_wait) host_wait_pending = true;
		r = ready(stream.socket, want_write, until, stream.failure, want_write);
		if (r < 0) { detach("connection lost"); return false; }
		if (r == 0)
		{
			// A queued packet's own timeout may be earlier than this poll.
			flush_outgoing();
			return false;
		}
	}
}
void on_control(uint8_t control, uint8_t outgoing, void*)
{
	if (!link_bgb_connected) return;
	// A reply has no request ID. Don't mistake a late reply for a new byte.
	if (master_waiting) { detach("SC changed with unanswered request"); return; }
	// A guest SC write during the old byte aborts it, as before. Do not
	// lend an unresolved request from that aborted transfer to a new one.
	// Once the old byte finished, a real external SC re-arm can accept
	// the queued request using the newly written SB.
	if (deferred_passive.pending &&
		(slave_bits || (control & 0x81) != 0x80))
		if (!decline_deferred_passive("deferred SC aborted or changed mode")) return;
	slave_bits = 0;
	slave_rearm_until = 0; // explicit SC write consumes/cancels prior eligibility
	master_active = (control & 0x81) == 0x81;
	master_bits = 0;
	master_reply = 0xFF;
	if (master_active)
	{
		master_waiting = true;
		master_deadline_valid = false;
		diag.request_start = clock_type::now();
		++diag.master_requests;
		send(make_packet(sync1, outgoing, master_wire_control(control), stamp()));
	}
	else if (deferred_passive.pending)
		service_deferred_passive();
}
// Host-side wait only. A single absolute reply deadline is shared by
// the instruction-boundary poll and the exact-edge fallback. Neither
// path advances a T-clock or invents an incoming bit.
bool service_reply(unsigned wait_ms)
{
	if (!link_bgb_connected || !master_waiting) return false;
	auto now = clock_type::now();
	if (!master_deadline_valid)
	{
		master_deadline = reply_clock() + milliseconds(reply_timeout_ms);
		master_deadline_valid = true;
		if (trace_level >= 2)
			std::fprintf(stderr, "[BGB trace] reply wait started T=%llu guard=%u\n",
				unum(clocks), unsigned(serial_clocks_until_internal_edge()));
	}
	if (wait_ms > max_reply_slice_ms) wait_ms = max_reply_slice_ms;
	auto slice = now + milliseconds(wait_ms);
	if (!serial_paused() && slice > master_deadline) slice = master_deadline;

	// First read may wait a short host-only slice if requested. All
	// subsequent reads are nonblocking; cap timestamp chatter per poll.
	for (unsigned i = 0; i < 32 && link_bgb_connected && master_waiting; ++i)
	{
		const auto service_now = clock_type::now();
		if (!serial_paused() && service_now >= master_deadline) break;

		// A mandatory serial wait freezes guest time, not the heartbeat
		// stream. Keep advertising only already executed clocks, including
		// duplicates, so a live peer does not mistake a slow reply for
		// timestamp silence and abandon its relative-clock pacing gate.
		const bool paced = paced_timestamps();
		if (paced && !publish_due_timestamp(service_now)) return false;

		// Wake for the next existing wire deadline, but never extend
		// either the caller's wait slice or the absolute reply deadline.
		auto read_until = i == 0 ? slice : service_now;
		if (paced && !stream.tx_count)
			read_until = (std::min)(read_until, delivery.next_due);
		if (!pump(read_until)) break;
	}
	if (link_bgb_connected && master_waiting && !serial_paused() && clock_type::now() >= master_deadline)
	{
		errorprintf("[BGB link] reply deadline exceeded (%u ms at serial wait boundary)\n", reply_timeout_ms);
		detach("byte reply timed out");
	}
	return link_bgb_connected && master_waiting;
}

bool exchange_bit(bool, void*)
{
	if (!link_bgb_connected || !master_active) return true;

	// A guest may arm SC and reach its first bit edge in the very same
	// CPU instruction. We cannot return "not ready" to the serial bit
	// callback: preserve the call stack and exact edge while servicing
	// socket I/O and, optionally, host events in short slices.
	while (link_bgb_connected && master_waiting)
	{
		if (pause_service && link_bgb_pause_pending()) pause_service(pause_context);
		// Fast path: consume an already available reply before servicing
		// the host. This also starts the shared absolute deadline.
		if (!service_reply(0)) break;
		if (host_wait_callback && !host_wait_callback(host_wait_context))
		{
			link_bgb_close();
			return true;
		}
		service_reply(max_reply_slice_ms);
	}
	if (pause_service && link_bgb_pause_pending())
	{
		pause_service(pause_context);
		if (host_wait_callback && !host_wait_callback(host_wait_context))
		{
			link_bgb_close();
			return true;
		}
	}
	if (!link_bgb_connected) return true;

	bool bit = (master_reply & (0x80u >> master_bits)) != 0;
	if (++master_bits == 8) master_active = false;
	return bit;
}
void attach_serial()
{
	serial_set_console_output(false);
	serial_set_control_callback(on_control);
	serial_set_exchange_callback(exchange_bit);
}
void announce_local_status()
{
	if (send(make_packet(status, local_status_flags())) && local_running && !local_paused)
		send(make_packet(sync3, 0, 0, stamp()));
}
void activate_link()
{
	// A new TCP handshake must negotiate the capability again.
	reconnecting = false;
	retry_at = {};
	handshake = handshake_phase::idle;
	link_bgb_connected = true;
	delivery.immediate(clock_type::now(), clocks / 2);
	if (local_running) attach_serial();
	bgb_info("[BGB link] connected\n");
	// The ROM may have started while a fragmented handshake was in
	// progress. Finish the original packet before announcing the change.
	if (handshake_status != local_status_flags()) announce_local_status();
}

void handshake_failed(const char* reason, bool retry = true)
{
	if (!retry) reconnecting = false;
	errorprintf("[BGB link] handshake failed: %s\n", reason);
	print_failure(stream.failure);
	if (stream.used)
		std::fprintf(stderr, "[BGB link] incomplete receive: %zu/8 bytes\n", stream.used);
	if (stream.sent && stream.sent < version_packet.size())
		std::fprintf(stderr, "[BGB link] incomplete send: %zu/8 bytes\n", stream.sent);
	dump_history();
	detach("handshake failed");
	observation.last_detail = reason;
}

// Advance either TCP peer's handshake without blocking the emulation
// thread. At most four complete handshake stages per call.
void poll_handshake()
{
	if (clock_type::now() >= handshake_deadline)
	{
		handshake_failed("deadline exceeded");
		return;
	}
	for (unsigned i = 0; i < 4; ++i)
	{
		int result = 0;
		const char* operation = "";
		switch (handshake)
		{
		case handshake_phase::send_version:
			operation = "sending version";
			result = stream.try_send(version_packet);
			if (result == 1) handshake = handshake_phase::receive_version;
			break;
		case handshake_phase::receive_version:
		{
			operation = "receiving version";
			packet peer{};
			result = stream.try_receive(peer);
			if (result == 1)
			{
				if (peer != version_packet) { handshake_failed("protocol version mismatch", false); return; }
				handshake = handshake_phase::send_status;
			}
			break;
		}
		case handshake_phase::send_status:
			operation = "sending status";
			result = stream.try_send(make_packet(status, handshake_status));
			if (result == 1) handshake = handshake_phase::send_timestamp;
			break;
		case handshake_phase::send_timestamp:
			operation = "sending timestamp";
			result = stream.try_send(make_packet(sync3, 0, 0, stamp()));
			if (result == 1) { activate_link(); return; }
			break;
		case handshake_phase::idle:
		case handshake_phase::connecting:
			return;
		}
		if (result < 0) { handshake_failed(operation); return; }
		if (result == 0) return; // resume next frame
	}
}

// Once TCP is established, either endpoint follows exactly the same
// handshake. Establish a fresh link timestamp origin without resetting
// the emulated Game Boy or installing serial callbacks prematurely.
bool start_handshake()
{
	reset_state();
	observation.dots = 0;
	handshake_status = local_status_flags();
	configure_wire_timestamp_offset();
	if (trace_level || wire_timestamp_offset)
		std::fprintf(stderr, "[BGB link] wire_timestamp_offset=%08X (%u seconds)\n",
			unsigned(wire_timestamp_offset), unsigned(wire_timestamp_offset / stamp_frequency));
	diag = diagnostics{};
	session_start = last_report = clock_type::now();
	if (!nonblocking(stream.socket))
	{
		stream.fail("nonblocking", "peer socket configuration failed", socket_error());
		handshake_failed("peer socket configuration");
		return false;
	}
	if (!stream.configure_peer())
	{
		handshake_failed("peer socket configuration");
		return false;
	}
	handshake_deadline = clock_type::now() + milliseconds(handshake_timeout_ms);
	handshake = handshake_phase::send_version;
	bgb_info("[BGB link] TCP established; handshaking\n");
	return true;
}

void connect_failed(const char* reason)
{
	errorprintf("[BGB link] connect failed: %s\n", reason);
	print_failure(stream.failure);
	dump_history();
	detach("connect failed", reconnecting);
	observation.last_detail = reason;
}

// A clean local stop sends exactly one all-zero WANTDISCONNECT payload
// after any previously queued bytes. Use the existing FIFO and its
// partial-write handling. This is the only new positive host wait and
// occurs only on explicit close; never execute guest clocks here.
void notify_disconnect()
{
	if (!link_bgb_connected || !peer_supports_reconnect) return;
	const auto deadline = clock_type::now() + milliseconds((std::min)(send_timeout_ms, 250u));
	bool queued = false;
	while (clock_type::now() < deadline)
	{
		if (!queued && stream.tx_count < tcp_stream::tx_capacity)
		{
			if (!stream.enqueue(make_packet(wantdisconnect))) break;
			queued = true;
		}
		if (stream.flush_tx() < 0) break;
		if (queued && !stream.tx_count)
		{
			// FIN after the final packet, then discard incoming transport
			// data until the peer closes (or the same deadline expires).
			// Avoid a TCP reset from closing with unread incoming data.
#ifdef _WIN32
			if (::shutdown(stream.socket, SD_SEND) != 0) break;
#else
			if (::shutdown(stream.socket, SHUT_WR) != 0) break;
#endif
			while (clock_type::now() < deadline)
			{
				if (ready(stream.socket, false, deadline, stream.failure) != 1) break;
				char discarded[512];
				const int n = ::recv(stream.socket, discarded, static_cast<int>(sizeof(discarded)), 0);
				if (n > 0) continue;
				if (n == 0) break;
				const int error = socket_error();
				if (!pending(error) && !interrupted(error)) break;
			}
			return;
		}
		if (ready(stream.socket, true, deadline, stream.failure) != 1) break;
	}
	errorprintf("[BGB link] could not finish sending WANTDISCONNECT\n");
}

// Shared by the initial connect and subsequent reconnect attempts.
// Each attempt gets its own connect and handshake deadlines.
bool start_connect_attempt()
{
	connect_deadline = clock_type::now() + milliseconds(handshake_timeout_ms);
	const int r = stream.start_connect(connect_address.c_str(), connect_port);
	if (r < 0)
	{
		connect_failed("could not start endpoint");
		return false;
	}
	bgb_info("[BGB link] %s to %s:%u (connect/handshake %u ms each)\n",
		reconnecting ? "reconnecting" : "connecting", connect_address.c_str(),
		unsigned(connect_port), handshake_timeout_ms);
	if (r == 1) return start_handshake();
	handshake = handshake_phase::connecting;
	return true;
}
} // namespace

bool link_bgb_connected = false;

bool link_bgb_connect(const char* ip, uint16_t port, unsigned timeout)
{
	if (gb_mobile_attached()) return false;
	link_bgb_close();
	begin_diagnostics();
	observation.endpoint.set(ip, port, false);
	if (!ip || !port || !timeout)
	{
		connect_failed("invalid endpoint or timeout");
		return false;
	}
	handshake_timeout_ms = timeout;
	connect_address = ip;
	connect_port = port;
	return start_connect_attempt(); // no handshake I/O until frame poll
}

bool link_bgb_listen(const char* ip, uint16_t port, unsigned timeout)
{
	if (gb_mobile_attached()) return false;
	link_bgb_close();
	begin_diagnostics();
	observation.endpoint.set(ip, port, true);
	if (!ip || !port || !timeout || !stream.start_listener(ip, port))
	{
		errorprintf("[BGB link] could not open listener\n");
		print_failure(stream.failure);
		detach("listen failed", false);
		return false;
	}
	handshake_timeout_ms = timeout;
	bgb_info("[BGB link] listening on %s:%u (no accept timeout; handshake %u ms)\n",
		ip, unsigned(port), handshake_timeout_ms);
	return true;
}

link_bgb_state link_bgb_get_state()
{
	if (link_bgb_connected) return link_bgb_state::connected;
	if (handshake == handshake_phase::connecting || (reconnecting && handshake == handshake_phase::idle))
		return link_bgb_state::connecting;
	if (handshake != handshake_phase::idle) return link_bgb_state::handshaking;
	if (stream.listener != bad_socket) return link_bgb_state::listening;
	return link_bgb_state::disconnected;
}

link_bgb_info link_bgb_get_info()
{
	return {link_bgb_get_state(), stream.listener != bad_socket, reconnecting,
		link_bgb_connected && remote_paused,
		link_bgb_connected && diag.have_reply_latency,
		diag.reply_last_us / 1000.0};
}

link_bgb_diagnostics link_bgb_get_diagnostics()
{
	auto result = observation;
	switch (handshake)
	{
	case handshake_phase::connecting: result.phase = stream.lookup.active() ? "Resolving hostname" : "TCP connect"; break;
	case handshake_phase::send_version: result.phase = "Sending version"; break;
	case handshake_phase::receive_version: result.phase = "Awaiting version"; break;
	case handshake_phase::send_status: result.phase = "Sending status"; break;
	case handshake_phase::send_timestamp: result.phase = "Sending timestamp"; break;
	case handshake_phase::idle:
		result.phase = link_bgb_connected ? "Connected" : reconnecting ? "Reconnect scheduled" :
			stream.listener != bad_socket ? "Listening" : "Offline";
		break;
	}
	result.local_running = local_running;
	result.local_paused = local_paused;
	result.peer_status_seen = link_bgb_connected && peer_status_seen;
	result.peer_running = link_bgb_connected && remote_running;
	result.peer_reconnect = link_bgb_connected && peer_supports_reconnect;
	if (link_bgb_connected) result.dots = clocks;
	result.tx_packets = diag.tx; result.rx_packets = diag.rx;
	result.master_requests = diag.master_requests; result.active_replies = diag.active_replies;
	result.inactive_replies = diag.inactive_replies;
	result.passive_requests = diag.passive_requests; result.passive_declines = diag.passive_declines;
	return result;
}

void link_bgb_cancel_listen()
{
	if (stream.listener == bad_socket) return;
	close_socket(stream.listener);
	stream.listener = bad_socket;
	// Once accepted, the TCP connection owns a separate socket.
	if (stream.socket == bad_socket) { link_bgb_close(); observation.last_reason = "Listener cancelled"; observation.last_detail = ""; }
}

void link_bgb_set_local_running(bool running)
{
	if (running == local_running) return;
	if (!running)
	{
		if (link_bgb_get_state() != link_bgb_state::disconnected) link_bgb_close();
		local_running = local_paused = false;
		pause_started = {};
		return;
	}
	// Requests already queued before the cartridge was started cannot
	// receive a guest byte. Service them while the endpoint is stopped.
	for (unsigned i = 0; i < 32 && link_bgb_connected; ++i)
		if (!pump(clock_type::now(), false)) break;
	local_running = true;
	if (link_bgb_connected)
	{
		// The stopped epoch had no guest ticks or valid peer-clock anchor.
		invalidate_peer_reference();
		delivery.immediate(clock_type::now(), clocks / 2);
		attach_serial();
		announce_local_status();
	}
}

void link_bgb_set_local_paused(bool paused)
{
	paused = paused && local_running;
	if (local_paused == paused) return;
	const bool was_paused = serial_paused();
	local_paused = paused;
	update_pause_clock(was_paused);
	invalidate_peer_reference();
	if (link_bgb_connected) announce_local_status();
}

bool link_bgb_peer_paused()
{
	return link_bgb_connected && remote_running && remote_paused;
}

bool link_bgb_pause_pending()
{
	return link_bgb_peer_paused() || (pause_requested && pause_requested(pause_context));
}

void link_bgb_set_pause_callbacks(link_bgb_pause_requested requested,
	link_bgb_pause_service service, void* context)
{
	pause_requested = requested;
	pause_service = service;
	pause_context = context;
}

// Call once per frame, or from the idle frontend worker.
void link_bgb_poll()
{
	if (link_bgb_connected)
	{
		if (local_running && !serial_paused()) flush_outgoing();
		else
			for (unsigned i = 0; i < 32 && link_bgb_connected; ++i)
				if (!pump(clock_type::now(), false)) break;
		return;
	}

	if (reconnecting && handshake == handshake_phase::idle)
	{
		if (clock_type::now() >= retry_at) start_connect_attempt();
		return;
	}

	if (handshake == handshake_phase::connecting)
	{
		if (clock_type::now() >= connect_deadline)
		{
			connect_failed("deadline exceeded");
			return;
		}
		int r = stream.poll_connect();
		if (r == 0) return;
		if (r < 0)
		{
			connect_failed("TCP connection could not be established");
			return;
		}
		if (!start_handshake()) return;
	}
	else if (handshake == handshake_phase::idle)
	{
		if (stream.listener == bad_socket) return;
		int r = stream.accept_peer();
		if (r == 0) return;
		if (r < 0)
		{
			errorprintf("[BGB link] listener failed\n");
			print_failure(stream.failure);
			detach("accept failed", false);
			return;
		}
		bgb_info("[BGB link] client accepted\n");
		if (!start_handshake()) return;
	}

	poll_handshake();
}

// Source-compatible alias for the call added to core_on_frame() previously.
// It now services both inbound and outbound connections.
void link_bgb_poll_listener() { link_bgb_poll(); }

bool link_bgb_poll_reply(unsigned wait_ms)
{
	if (!link_bgb_connected || !master_waiting) return false;
	uint16_t remaining = serial_clocks_until_internal_edge();
	if (!remaining || remaining > reply_guard_clocks) return false;
	return service_reply(wait_ms);
}

bool link_bgb_take_host_wait()
{
	const bool waited = host_wait_pending;
	host_wait_pending = false;
	return waited;
}

void link_bgb_set_host_frame_pacing(bool enabled)
{
	host_frame_pacing = enabled;
}

void link_bgb_set_wait_callback(link_bgb_wait_callback callback, void* context)
{
	host_wait_callback = callback;
	host_wait_context = callback ? context : nullptr;
}

void link_bgb_close()
{
	notify_disconnect();
	// Also cancels a pending retry or an unaccepted listener.
	detach("closed", false);
}

bool link_bgb_open_from_options()
{
	const auto* client = options::get("bgb-connect");
	const auto* server = options::get("bgb-listen");
	if (!client && !server) return true;
	if (client && server)
	{
		errorprintf("[BGB link] configure only -bgb-connect or -bgb-listen\n");
		return false;
	}
	options::endpoint ep;
	if (!options::parse_endpoint(server ? server : client, ep, server != nullptr))
	{
		errorprintf("[BGB link] invalid endpoint.\n");
		return false;
	}
	return server ? link_bgb_listen(ep.address.c_str(), ep.port)
				  : link_bgb_connect(ep.address.c_str(), ep.port);
}

// Retain the newer bulk scheduler only between all old BGB observations.
// next_sync is not aligned to the 256-T poll grid.
bool link_bgb_try_advance_quiet_clocks(uint8_t count)
{
	if (!local_running) return false;
	const uint64_t end = clocks + count;
	if (count >= 256 - (clocks & 255) ||
		(slave_bits && end >= slave_edge) ||
		(deferred_passive.pending && (end >= deferred_passive.guest_deadline || turnaround_due(end))) || end >= next_sync)
		return false;
	clocks = end;
	return true;
}

void link_bgb_tick()
{
	if (!link_bgb_connected || !local_running) return;
	++clocks;
	if (slave_bits && clocks >= slave_edge)
	{
		if (serial_external_clock_pulse((slave_byte & 0x80) != 0))
		{
			slave_byte <<= 1;
			if (!--slave_bits)
				slave_rearm_until = clocks + passive_rearm_clocks;
			slave_edge += slave_period_dots;
		}
		else slave_bits = 0;
	}
	// A nonaligned guest deadline is an exact observation boundary.
	// Host deadline service otherwise occurs on the existing poll grid
	// and during host service; no clock reads on ordinary T-clock ticks.
	if (deferred_passive.pending && (clocks >= deferred_passive.guest_deadline || turnaround_due(clocks)))
		if (!service_deferred_passive()) return;
	// Poll periodically, not at every T-clock.
	if ((clocks & 255) == 0)
		for (unsigned i = 0; i < 32 && link_bgb_connected; ++i)
			if (!pump(clock_type::now())) break;
	if (!link_bgb_connected) return;
	// The guest observation boundary is unchanged. For a host-paced active
	// peer, publication is spread across the host frame instead of burst
	// sending all 17 guest-heartbeat stamps at the start of that frame.
	if ((clocks & 4095) == 0)
	{
		if (paced_timestamps())
		{
			if (!publish_due_timestamp(clock_type::now())) return;
		}
		else if (!send(make_packet(sync3, 0, 0, stamp()))) return;
	}
	if (clocks < next_sync) return;
	next_sync += frame_clocks;
	if (!host_frame_pacing) link_bgb_pace_peer();
}

// Service packets while the host would already be sleeping. The guest
// clock is frozen here, and this time belongs to the normal host pacing
// deadline rather than a deliberate network-induced throttle.
// Only the mandatory byte-reply path may use a positive socket wait.
// Host pacing already owns a deadline; use the same host sleep primitive
// as the frame pacer, with short slices for prompt packet service.
static void service_host_packets()
{
	for (unsigned i = 0; i < 32 && link_bgb_connected; ++i)
		if (!pump(clock_type::now(), false)) break;
	if (link_bgb_connected && paced_timestamps())
		publish_due_timestamp(clock_type::now());
}

static void host_wait_slice(clock_type::time_point deadline)
{
	const auto now = clock_type::now();
	const bool paced = link_bgb_connected && paced_timestamps();
	if (paced)
	{
		if (!publish_due_timestamp(now)) return;
	}
	else if (link_bgb_connected && local_running && !local_paused && remote_running && !remote_paused &&
		now - delivery.last_tx >= frozen_timestamp_interval)
		if (!send(make_packet(sync3, 0, 0, stamp()))) return;
	auto next = (std::min)(deadline, now + milliseconds(1));
	if (paced)
	{
		if (!stream.tx_count) next = (std::min)(next, delivery.next_due);
		// Use the existing high-resolution wait and adaptive wake margin
		// for regular host wire deadlines, never extend the frame deadline.
		host_wait::wait_until(next, timestamp_wait_margin, [](clock_type::time_point) {});
	}
	else host_wait::sleep_until(next);
}

void link_bgb_service_until(clock_type::time_point deadline)
{
	while (link_bgb_connected && clock_type::now() < deadline)
	{
		service_host_packets();
		if (link_bgb_connected && clock_type::now() < deadline)
			host_wait_slice(deadline);
	}
}

unsigned link_bgb_catchup_budget_ms()
{
	if (!link_bgb_connected || !pace_wait_ms) return UINT32_MAX;
	// Use observed, unwrapped peer time, not extrapolated host time.
	// Receive any available heartbeats before calculating permission.
	service_host_packets();
	if (!link_bgb_connected) return 0;
	expire_serial_reference(clock_type::now());
	if (!have_remote_time || !remote_running || remote_paused ||
		(phase.unconfirmed() || serial_reference.pending()) ||
		!clock_stream.live(clock_type::now())) return 0;

	// Stamp units are half T-clocks. Reserve one guest frame for the
	// next ordinary frame; only the remaining lead allowance can be
	// spent accelerating delivery. A slow peer cannot grant more credit
	// just because the local wall clock has advanced.
	const int64_t spare = sync_lead_ticks - peer_clock_lead() -
						  static_cast<int64_t>(frame_clocks / 2);
	if (spare <= 0) return 0;
	// Divide before multiplying over long sessions and saturate the API.
	const uint64_t ticks = static_cast<uint64_t>(spare);
	const uint64_t ms = ticks / stamp_frequency * 1000 +
		(ticks % stamp_frequency) * 1000 / stamp_frequency;
	return ms > UINT32_MAX ? UINT32_MAX : static_cast<unsigned>(ms);
}

static bool peer_gate_needed()
{
	return link_bgb_connected && !local_paused && have_remote_time && remote_running &&
		!remote_paused && !phase.unconfirmed() &&
		clock_stream.live(clock_type::now()) && peer_clock_lead() >= stall_lead_ticks;
}

// Called only at a host frame boundary or when resuming the same
// suspended gate at an instruction boundary. No guest ticking here.
static void pace_peer_impl(unsigned max_wait_ms, bool allow_turnaround)
{
	if (!link_bgb_connected) return;

	// Drain queued timestamps after the normal host wait.
	service_host_packets();
	if (!link_bgb_connected) return;

	const auto wait_start = clock_type::now();
	expire_serial_reference(wait_start);
	if (have_remote_time && remote_running && !remote_paused &&
		phase.stage == reference_stage::acquiring)
	{
		const int64_t provisional_lead = normalized_lead();
		if (!phase.streaming() && wait_start - phase.last_progress >= provisional_progress_window)
			phase.stage = reference_stage::provisional;
		else
		{
			// The estimator consumes the raw phase even if an unconfirmed
			// candidate was renewed. Normal established calibration is unchanged.
			if (!serial_reference.pending())
				phase.observe(wait_start, clocks / 2, remote_elapsed, provisional_lead + phase.correction);
			else if (wait_start >= phase.deadline)
				phase.stage = reference_stage::fallback;
			if (phase.stage == reference_stage::acquiring && provisional_lead >= stall_lead_ticks)
				phase.stage = reference_stage::fallback;
			// Do not turn a single isolated timestamp into a hard stall
			// or additional recovery permission. A confirmed streaming
			// peer still falls back at exactly the old gate threshold.
			if (!phase.streaming() && phase.stage == reference_stage::fallback)
				phase.stage = reference_stage::provisional;
		}
		if (trace_level && phase.stage != reference_stage::acquiring)
			std::fprintf(stderr, "[BGB trace] reference %s offset=%lld correction=%lld lead=%lld\n",
				phase.name(), num(reference_offset()), num(phase.correction), num(normalized_lead()));
	}
	const bool enforce = max_wait_ms == UINT32_MAX;
	const unsigned wait_ms = pace_wait_ms < max_wait_ms ? pace_wait_ms : max_wait_ms;
	// The normal frame path repeats bounded service slices until the
	// actual lead is below six frames. Do not repay/erase guest time or
	// shift the host frame epoch. Explicit finite callers still get the
	// original bounded service, and a zero option disables peer pacing.
	const auto progress_timeout = milliseconds(stall_progress_timeout_ms);
	auto deadline = wait_start + (enforce ? progress_timeout : milliseconds(wait_ms));
	int64_t last_progress = clock_stream.elapsed;
	bool waited = false;
	const bool allow = allow_turnaround && host_frame_pacing && enforce;
	if (allow && turnaround.episode)
	{
		deadline = turnaround.progress_deadline;
		last_progress = turnaround.last_progress;
	}
	while (wait_ms && peer_gate_needed() && !link_bgb_pause_pending())
	{
		service_host_packets();
		if (!peer_gate_needed() || link_bgb_pause_pending()) break;
		const auto now = clock_type::now();
		expire_serial_reference(now);
		// Renew only on actual periodic clock progress. A still-live
		// stream reporting a frozen clock retains the original watchdog;
		// absence of the stream itself releases host pacing authority.
		if (enforce && clock_stream.elapsed != last_progress)
		{
			last_progress = clock_stream.elapsed;
			deadline = now + progress_timeout;
		}
		if (now >= deadline)
		{
			if (enforce && trace_level)
				std::fprintf(stderr, "[BGB trace] peer gate no clock progress for %u ms; allowing one frame\n",
					stall_progress_timeout_ms);
			break;
		}
		if (allow && deferred_passive.pending)
		{
			const bool first = !turnaround.episode;
			int64_t room = static_cast<int64_t>(turnaround_allowance);
			if (!first)
			{
				// A frozen/duplicate peer timestamp cannot earn a second
				// grant. Only real unwrapped progress replenishes credit.
				const int64_t borrowed = static_cast<int64_t>(clocks - turnaround.anchor_clocks) -
					2 * (remote_elapsed - turnaround.anchor_remote);
				room -= borrowed;
				if (room > static_cast<int64_t>(turnaround_allowance)) room = turnaround_allowance;
			}
			if (room <= 0 || (!first && remote_elapsed <= turnaround.last_grant_remote))
			{
				if (trace_level) ++diag.turnaround_denied;
				if (!decline_deferred_passive("serial turnaround needs peer progress/credit")) break;
			}
			else
			{
				if (host_wait_callback && !host_wait_callback(host_wait_context)) break;
				if (first)
				{
					turnaround.episode = true;
					turnaround.anchor_clocks = clocks;
					turnaround.anchor_remote = remote_elapsed;
				}
				turnaround.active = true;
				turnaround.request_id = deferred_passive.id;
				turnaround.start = clocks;
				turnaround.until = clocks + static_cast<uint64_t>(room);
				if (turnaround.until > deferred_passive.guest_deadline)
					turnaround.until = deferred_passive.guest_deadline;
				turnaround.last_grant_remote = remote_elapsed;
				turnaround.last_progress = last_progress;
				turnaround.progress_deadline = deadline;
				if (trace_level)
				{
					++diag.turnaround_grants;
					if (trace_level >= 2)
						std::fprintf(stderr, "[BGB trace] serial turnaround grant T=%llu budget=%llu lead=%lld\n",
							unum(clocks), unum(turnaround.until - clocks), num(normalized_lead()));
				}
				// Yield to the existing CPU loop, never recursively enter
				// CPU/peripheral execution from core_on_frame().
				break;
			}
		}
		if (!waited && trace_level) ++diag.pace_waits;
		waited = true;
		host_wait_pending = true;
		if (enforce && host_wait_callback && !host_wait_callback(host_wait_context))
			break;
		// The existing 1 ms host sleep/poll handles prompt packet release.
		// Neither the repeatable service interval nor the independent
		// no-progress watchdog advances a guest clock.
		const auto slice = now + milliseconds(wait_ms);
		const auto expiry = clock_stream.last_packet + clock_stream_window;
		const auto wake = slice < deadline ? slice : deadline;
		host_wait_slice(wake < expiry ? wake : expiry);
	}
	if (allow && !turnaround.active) turnaround = {};
	if (link_bgb_connected && trace_level)
	{
		const auto now = clock_type::now();
		if (waited) diag.pace_us += elapsed_us(wait_start, now);
		if (now - last_report >= std::chrono::seconds(1))
		{
			report_state("periodic");
			last_report = now;
		}
	}
}


void link_bgb_pace_peer(unsigned max_wait_ms)
{
	pace_peer_impl(max_wait_ms, false);
}

void link_bgb_pace_peer_at_frame()
{
	pace_peer_impl(UINT32_MAX, true);
}

bool link_bgb_resume_turnaround()
{
	if (!turnaround.active) return false;
	const bool held = peer_gate_needed();
	if (held && deferred_passive.pending && deferred_passive.id == turnaround.request_id &&
		clocks < turnaround.until)
		return false;

	// Exact grant/guest deadlines are observed in tick/quiet-clock
	// service; the current CPU instruction may finish, not a new one.
	if (trace_level)
	{
		const auto used = clocks - turnaround.start;
		diag.turnaround_clocks += used;
		if (used > diag.turnaround_max) diag.turnaround_max = used;
		if (trace_level >= 2)
			std::fprintf(stderr, "[BGB trace] serial turnaround end T=%llu used=%llu held=%d\n",
				unum(clocks), unum(used), int(held));
	}
	turnaround.active = false;
	if (held)
		pace_peer_impl(UINT32_MAX, true);
	else
		turnaround = {};
	return true;
}
