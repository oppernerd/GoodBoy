#include "link_bgb.h"
#include "serial.h"
#include <array>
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
#ifdef _MSC_VER
#pragma comment(lib, "Ws2_32.lib")
#endif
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

namespace {
using clock_type = std::chrono::steady_clock;
using milliseconds = std::chrono::milliseconds;
using packet = std::array<uint8_t, 8>;
constexpr uint8_t sync1 = 104, sync2 = 105, sync3 = 106, status = 108;
constexpr unsigned default_io_timeout = 250;
unsigned reply_timeout_ms = default_io_timeout;
unsigned send_timeout_ms = default_io_timeout;
unsigned pace_wait_ms = 10;
constexpr uint64_t frame_clocks = 70224;
constexpr uint32_t timestamp_mask = 0x7FFFFFFFu;
constexpr int64_t stamp_frequency = 2097152;
int64_t sync_lead_ticks = static_cast<int64_t>(frame_clocks);
uint64_t clocks = 0;

std::string read_environment(const char* name)
{
#ifdef _MSC_VER
    char* buffer = nullptr;
    auto result = _dupenv_s(&buffer, nullptr, name);
    std::unique_ptr<char, decltype(&std::free)> owner(buffer, &std::free);
    return result == 0 && buffer ? buffer : "";
#else
    const char* value = std::getenv(name);
    return value ? value : "";
#endif
}

unsigned read_ms_option(const char* name, unsigned fallback, unsigned minimum, unsigned maximum)
{
    const auto value = read_environment(name);
    if (value.empty()) return fallback;
    // Accept decimal values only; no sign, spaces or overflow.
    if (std::strspn(value.c_str(), "0123456789") == value.size())
    {
        char* end = nullptr;
        unsigned long parsed = std::strtoul(value.c_str(), &end, 10);
        if (!*end && parsed >= minimum && parsed <= maximum)
            return static_cast<unsigned>(parsed);
    }
    std::fprintf(stderr, "[BGB link] invalid %s (allowed %u..%u ms); using default\n",
        name, minimum, maximum);
    return fallback;
}

void configure_latency()
{
    reply_timeout_ms = read_ms_option("GOODBOY_BGB_REPLY_TIMEOUT_MS", default_io_timeout, 1, 10000);
    send_timeout_ms = read_ms_option("GOODBOY_BGB_SEND_TIMEOUT_MS", default_io_timeout, 1, 10000);
    pace_wait_ms = read_ms_option("GOODBOY_BGB_PACE_WAIT_MS", 10, 0, 100);
    // Keep the exact existing two-frame allowance unless explicitly configured.
    unsigned lead = read_ms_option("GOODBOY_BGB_LEAD_MS", 0xffffffffu, 0, 5000);
    sync_lead_ticks = lead == 0xffffffffu ? static_cast<int64_t>(frame_clocks) :
        static_cast<int64_t>(lead) * stamp_frequency / 1000;
}

struct socket_failure
{
    const char* operation = nullptr;
    const char* detail = nullptr;
    int code = 0;
};

void print_failure(const socket_failure& f)
{
    if (!f.operation) return;
    std::fprintf(stderr, "[BGB link] transport: %s: %s", f.operation, f.detail);
    if (f.code)
    {
#ifdef _WIN32
        char message[512]{};
        DWORD n = FormatMessageA(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
            nullptr, static_cast<DWORD>(f.code), 0, message, static_cast<DWORD>(sizeof(message)), nullptr);
        while (n && (message[n - 1] == '\r' || message[n - 1] == '\n'))
            message[--n] = 0;
        std::fprintf(stderr, " (Winsock %d: %s)", f.code, n ? message : "unknown error");
#else
        std::fprintf(stderr, " (errno %d: %s)", f.code, std::strerror(f.code));
#endif
    }
    std::fputc('\n', stderr);
}

int trace_level = 0;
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
    uint64_t tx = 0, rx = 0, master_requests = 0, active_replies = 0,
        inactive_replies = 0, passive_requests = 0, passive_declines = 0,
        unexpected_replies = 0, stale_stamps = 0, wraps = 0, pace_waits = 0;
    int64_t pace_us = 0, reply_total_us = 0, reply_max_us = 0, reply_last_us = 0;
    bool have_tx_byte = false, have_rx_byte = false;
    trace_event last_tx_byte{}, last_rx_byte{};
    clock_type::time_point last_rx{}, last_stamp{}, request_start{};
    clock_type::time_point rate_sample{};
    uint64_t rate_local = 0;
    int64_t rate_remote = 0;
    bool rate_valid = false;
} diag;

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
    case 109: return "DISCONNECT";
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
        ++diag.tx;
        if (byte_packet(p)) { diag.last_tx_byte = e; diag.have_tx_byte = true; }
    }
    else
    {
        ++diag.rx; diag.last_rx = now;
        if (byte_packet(p)) { diag.last_rx_byte = e; diag.have_rx_byte = true; }
    }
    if (trace_level >= 3 || (trace_level >= 2 && !(p[0] == sync3 && p[1] == 0)))
        print_event(e);
}
void begin_diagnostics()
{
    auto value = read_environment("GOODBOY_BGB_TRACE");
    trace_level = value == "3" ? 3 : value == "2" ? 2 : value == "1" ? 1 : 0;
    diag = diagnostics{};
    session_start = last_report = clock_type::now();
    configure_latency();
    if (trace_level || reply_timeout_ms != default_io_timeout || send_timeout_ms != default_io_timeout ||
        pace_wait_ms != 10 || sync_lead_ticks != static_cast<int64_t>(frame_clocks))
        std::fprintf(stderr, "[BGB link] reply_timeout=%u ms send_timeout=%u ms lead=%.3f ms pace_wait=%u ms%s\n",
            reply_timeout_ms, send_timeout_ms, sync_lead_ticks * 1000.0 / stamp_frequency,
            pace_wait_ms, pace_wait_ms == 0 ? " (pacing disabled)" : "");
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
        close_peer();
        if (listener != bad_socket) close_socket(listener);
        listener = bad_socket;
#ifdef _WIN32
        if (initialized) WSACleanup();
#endif
        initialized = false;
    }
    bool prepare_socket(const char* ip, uint16_t port, sockaddr_in& addr)
    {
        failure = {};
        if (!initialize()) return false;
        addr = {};
        addr.sin_family = AF_INET;
        addr.sin_port = htons(port);
        int address_result = inet_pton(AF_INET, ip, &addr.sin_addr);
        if (address_result != 1)
            return fail("inet_pton", "invalid IPv4 endpoint", address_result < 0 ? socket_error() : 0);
        socket = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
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
        sockaddr_in addr{};
        if (!prepare_socket(ip, port, addr)) return false;
        if (::bind(socket, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0)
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

    // Start one numeric IPv4 connection attempt on a nonblocking socket.
    // 1 = immediately connected, 0 = pending, -1 = error.
    int start_connect(const char* ip, uint16_t port)
    {
        sockaddr_in addr{};
        if (!prepare_socket(ip, port, addr)) return -1;
        if (::connect(socket, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0)
            return 1;
        int e = socket_error();
        if (pending(e) || interrupted(e)) return 0;
        fail("connect", "failed", e);
        return -1;
    }

    // Only poll writability/exceptional status; a writable socket alone
    // does not imply a successful connect. Check SO_ERROR before starting
    // the protocol handshake. No positive select timeout is used.
    int poll_connect()
    {
        failure = {};
        int r = ready(socket, true, clock_type::now(), failure);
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
            return -1;
        }
        if (error)
        {
            fail("connect", "asynchronous connect failed", error);
            return -1;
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
clock_type::time_point connect_deadline{}, handshake_deadline{};
unsigned handshake_timeout_ms = 10000;
const packet version_packet = {{1, 1, 4, 0, 0, 0, 0, 0}};
uint64_t next_sync = frame_clocks;
bool master_active = false, master_waiting = false;
bool master_deadline_valid = false;
clock_type::time_point master_deadline{};
// Sticky diagnostic notification until consumed by a caller. Mark
// blocking socket/peer waits, not a heartbeat or a connected socket.
bool host_wait_pending = false;
// Standalone callers retain the original in-tick pacing by default.
bool host_frame_pacing = false;
link_bgb_wait_callback host_wait_callback = nullptr;
void* host_wait_context = nullptr;
// A conservative instruction-boundary scheduling hint, not a hardware
// timing constant. If an instruction still crosses the edge, exchange_bit
// retains its exact-edge fallback.
constexpr uint16_t reply_guard_clocks = 64;
constexpr unsigned max_reply_slice_ms = 2;
uint8_t master_reply = 0xFF, master_bits = 0;
uint8_t slave_byte = 0, slave_bits = 0;
uint64_t slave_edge = 0;
bool passive_pending = false;
packet passive_request{};
uint64_t passive_deadline = 0;
bool have_previous_passive = false;
int64_t previous_passive_remote = 0;
uint64_t previous_passive_local = 0;
int64_t passive_remote = 0;
bool remote_running = false, remote_paused = false, have_remote_time = false;
uint32_t previous_remote_stamp = 0;
uint32_t last_advertised_stamp = 0;
int64_t remote_elapsed = 0;
uint64_t local_origin = 0;

uint32_t stamp() { return static_cast<uint32_t>(clocks / 2) & timestamp_mask; }
int64_t normalized_lead()
{
    return static_cast<int64_t>(clocks / 2 - local_origin) - remote_elapsed;
}
int64_t raw_stamp_delta()
{
    uint32_t delta = (stamp() - previous_remote_stamp) & timestamp_mask;
    return delta < 0x40000000u ? static_cast<int64_t>(delta) :
        static_cast<int64_t>(delta) - 0x80000000LL;
}
void report_state(const char* label)
{
    if (!trace_level) return;
    auto now = clock_type::now();
    std::fprintf(stderr, "[BGB trace] %s host=%.3f ms T=%llu local=%08X",
        label, elapsed_us(session_start, now) / 1000.0, unum(clocks), unsigned(stamp()));
    if (have_remote_time)
    {
        std::fprintf(stderr, " peer=%08X raw_delta=%lld normalized_lead=%lld (%.3f ms) stamp_age=%.3f ms",
            unsigned(previous_remote_stamp), num(raw_stamp_delta()), num(normalized_lead()),
            normalized_lead() * 1000.0 / 2097152.0, elapsed_us(diag.last_stamp, now) / 1000.0);
    }
    else std::fprintf(stderr, " peer_timestamp=unknown");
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
    std::fprintf(stderr, " running=%d paused=%d waiting=%d master_bits=%u slave_remaining=%u rx_partial=%zu/8",
        int(remote_running), int(remote_paused), int(master_waiting), unsigned(master_bits),
        unsigned(slave_bits), stream.used);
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
    if (!trace_level) return;
    if (inactive) ++diag.inactive_replies;
    else ++diag.active_replies;
    diag.reply_last_us = elapsed_us(diag.request_start, clock_type::now());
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
    slave_bits = 0; slave_edge = 0;
    passive_pending = false; passive_deadline = 0;
    have_previous_passive = false; previous_passive_remote = 0; previous_passive_local = 0; passive_remote = 0;
    remote_running = remote_paused = have_remote_time = false;
    previous_remote_stamp = 0; last_advertised_stamp = 0; remote_elapsed = 0; local_origin = 0;
}
void detach(const char* reason, bool keep_listener = true)
{
    if (link_bgb_connected)
    {
        std::fprintf(stderr, "[BGB link] %s\n", reason);
        print_failure(stream.failure);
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
        serial_set_exchange_callback(nullptr);
        serial_set_control_callback(nullptr);
        serial_set_console_output(true);
    }
    link_bgb_connected = false;
    handshake = handshake_phase::idle;
    if (keep_listener && stream.listener != bad_socket)
    {
        stream.close_peer();
        std::fprintf(stderr, "[BGB link] waiting for next client\n");
    }
    else stream.close();
    stream.failure = {};
    reset_state();
}
int flush_outgoing()
{
    int r = stream.flush_tx();
    if (r < 0) detach("send failed");
    return r;
}
bool send(const packet& p)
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
    if (p[0] == sync1 || (p[0] == sync3 && p[1] == 0))
        last_advertised_stamp = timestamp(p);
    return flush_outgoing() >= 0;
}
bool publish_progress()
{
    // Do not advance clocks or invent timestamp values. A peer should
    // see all actual progress before we enter a host-only hold.
    return stamp() == last_advertised_stamp ||
        send(make_packet(sync3, 0, 0, stamp()));
}
bool observe_timestamp(uint32_t value)
{
    if (!have_remote_time)
    {
        have_remote_time = true;
        previous_remote_stamp = value;
        local_origin = clocks / 2;
        if (trace_level)
        {
            diag.last_stamp = clock_type::now();
            std::fprintf(stderr, "[BGB trace] timestamp origin local=%08X remote=%08X\n", unsigned(stamp()), unsigned(value));
        }
        return true;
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
        return true;
    }
    else if (trace_level)
    {
        ++diag.stale_stamps;
        if (trace_level >= 2)
            std::fprintf(stderr, "[BGB trace] ignored stale timestamp prev=%08X new=%08X\n",
                unsigned(previous_remote_stamp), unsigned(value));
    }
    return false;
}
void deliver_passive(const packet& p, bool valid, int64_t sender_time)
{
    uint8_t outgoing = 0xFF;
    // Only normal-speed DMG transfers. No overlapping byte requests.
    if (p[2] != 0x81 || master_active || slave_bits ||
        !serial_get_external_byte(&outgoing))
    {
        if (trace_level)
        {
            ++diag.passive_declines;
            if (trace_level >= 2)
                std::fprintf(stderr, "[BGB trace] passive declined T=%llu lead=%lld: %s\n", unum(clocks), num(normalized_lead()),
                    p[2] != 0x81 ? "unsupported speed/control" : master_active ? "local master active" :
                    slave_bits ? "previous passive transfer active" : "external port not armed");
        }
        send(make_packet(sync3, 1));
        return;
    }
    if (!send(make_packet(sync2, outgoing, 0x80))) return;
    slave_byte = p[1];
    slave_bits = 8;
    slave_edge = clocks + 512;
    have_previous_passive = valid;
    previous_passive_remote = sender_time;
    previous_passive_local = clocks;
}
void handle(const packet& p)
{
    switch (p[0])
    {
    case status:
        remote_running = (p[1] & 1) != 0;
        remote_paused = (p[1] & 2) != 0;
        if (trace_level)
            std::fprintf(stderr, "[BGB trace] peer status=0x%02X running=%d paused=%d reconnect=%d\n",
                unsigned(p[1]), int(remote_running), int(remote_paused), int((p[1] & 4) != 0));
        break;
    case sync1:
    {
        const bool valid_stamp = observe_timestamp(timestamp(p));
        if (trace_level) ++diag.passive_requests;
        // A live master request is a timestamped event, not an instruction
        // to change SC at TCP receipt time. If the event is in the local
        // future, wait for that guest clock without blocking the host.
        // An already-armed, idle slave can reply immediately, as before.
        // Defer only a would-be decline for a future guest event.
        if (passive_pending)
        {
            detach("overlapping timestamped master requests");
            break;
        }
        if (valid_stamp && remote_running && !remote_paused &&
            p[2] == 0x81 && !master_active &&
            (slave_bits || !serial_get_external_byte(nullptr)))
        {
            uint64_t due = 2 * (local_origin + static_cast<uint64_t>(remote_elapsed));
            // An earlier received byte might have started late. Its
            // eight external edges still run at 512 T each. When the
            // sender has elapsed a whole byte, retain the observed
            // sender spacing rather than overlap those local edges.
            if (have_previous_passive && remote_elapsed - previous_passive_remote >= 2048)
            {
                const uint64_t relative_due = previous_passive_local +
                    2 * static_cast<uint64_t>(remote_elapsed - previous_passive_remote);
                if (relative_due > due) due = relative_due;
            }
            if (due > clocks)
            {
                passive_pending = true;
                passive_request = p;
                passive_remote = remote_elapsed;
                passive_deadline = due;
                if (trace_level >= 2)
                    std::fprintf(stderr, "[BGB trace] defer passive T=%llu until=%llu\n",
                        unum(clocks), unum(passive_deadline));
                break;
            }
        }
        deliver_passive(p, valid_stamp, remote_elapsed);
        break;
    }
    case sync2:
        if (master_waiting && p[2] == 0x80)
        {
            record_reply(false);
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
        else if (p[1] == 0) observe_timestamp(timestamp(p));
        else if (p[1] == 1 && trace_level) ++diag.unexpected_replies;
        break;
    case 109:
        detach("peer requested disconnect (command 109)");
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
    slave_bits = 0;
    master_active = (control & 0x81) == 0x81;
    master_bits = 0;
    master_reply = 0xFF;
    if (master_active)
    {
        // Both sides are driving the clock; don't leave an earlier
        // pending master event unanswered while waiting for our reply.
        if (passive_pending)
        {
            passive_pending = false;
            deliver_passive(passive_request, true, passive_remote);
            if (!link_bgb_connected) return;
        }
        master_waiting = true;
        master_deadline_valid = false;
        if (trace_level)
        {
            ++diag.master_requests;
            diag.request_start = clock_type::now();
        }
        send(make_packet(sync1, outgoing, 0x81, stamp()));
    }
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
        master_deadline = now + milliseconds(reply_timeout_ms);
        master_deadline_valid = true;
        if (!publish_progress()) return false;
        if (trace_level >= 2)
            std::fprintf(stderr, "[BGB trace] reply wait started T=%llu guard=%u\n",
                unum(clocks), unsigned(serial_clocks_until_internal_edge()));
    }
    if (wait_ms > max_reply_slice_ms) wait_ms = max_reply_slice_ms;
    auto slice = now + milliseconds(wait_ms);
    if (slice > master_deadline) slice = master_deadline;

    // First read may wait a short host-only slice if requested. All
    // subsequent reads are nonblocking; cap timestamp chatter per poll.
    for (unsigned i = 0; i < 32 && link_bgb_connected && master_waiting; ++i)
    {
        if (clock_type::now() >= master_deadline) break;
        if (!pump(i == 0 ? slice : clock_type::now())) break;
    }
    if (link_bgb_connected && master_waiting && clock_type::now() >= master_deadline)
    {
        std::fprintf(stderr, "[BGB link] reply deadline exceeded (%u ms at serial wait boundary)\n", reply_timeout_ms);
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
        // Fast path: consume an already available reply before servicing
        // the host. This also starts the shared absolute deadline.
        if (!service_reply(0)) break;
        if (host_wait_callback && !host_wait_callback(host_wait_context))
        {
            detach("reply wait cancelled by host", false);
            return true;
        }
        service_reply(max_reply_slice_ms);
    }
    if (!link_bgb_connected) return true;

    bool bit = (master_reply & (0x80u >> master_bits)) != 0;
    if (++master_bits == 8) master_active = false;
    return bit;
}
void activate_link()
{
    handshake = handshake_phase::idle;
    link_bgb_connected = true;
    serial_set_console_output(false);
    serial_set_control_callback(on_control);
    serial_set_exchange_callback(exchange_bit);
    std::fprintf(stderr, "[BGB link] connected\n");
}

void handshake_failed(const char* reason)
{
    std::fprintf(stderr, "[BGB link] handshake failed: %s\n", reason);
    print_failure(stream.failure);
    if (stream.used)
        std::fprintf(stderr, "[BGB link] incomplete receive: %zu/8 bytes\n", stream.used);
    if (stream.sent && stream.sent < version_packet.size())
        std::fprintf(stderr, "[BGB link] incomplete send: %zu/8 bytes\n", stream.sent);
    dump_history();
    detach("handshake failed");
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
                if (peer != version_packet) { handshake_failed("protocol version mismatch"); return; }
                handshake = handshake_phase::send_status;
            }
            break;
        }
        case handshake_phase::send_status:
            operation = "sending status";
            result = stream.try_send(make_packet(status, 1));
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
    std::fprintf(stderr, "[BGB link] TCP established; handshaking\n");
    return true;
}

void connect_failed(const char* reason)
{
    std::fprintf(stderr, "[BGB link] connect failed: %s\n", reason);
    print_failure(stream.failure);
    dump_history();
    detach("connect failed", false);
}
} // namespace

bool link_bgb_connected = false;

bool link_bgb_connect(const char* ip, uint16_t port, unsigned timeout)
{
    link_bgb_close();
    begin_diagnostics();
    if (!ip || !port || !timeout)
    {
        connect_failed("invalid endpoint or timeout");
        return false;
    }
    handshake_timeout_ms = timeout;
    connect_deadline = clock_type::now() + milliseconds(timeout);
    int r = stream.start_connect(ip, port);
    if (r < 0)
    {
        connect_failed("could not start endpoint");
        return false;
    }
    std::fprintf(stderr, "[BGB link] connecting to %s:%u (connect/handshake %u ms each)\n",
        ip, unsigned(port), timeout);
    if (r == 1) return start_handshake(); // no handshake I/O until frame poll
    handshake = handshake_phase::connecting;
    return true;
}

bool link_bgb_listen(const char* ip, uint16_t port, unsigned timeout)
{
    link_bgb_close();
    begin_diagnostics();
    if (!ip || !port || !timeout || !stream.start_listener(ip, port))
    {
        std::fprintf(stderr, "[BGB link] could not open listener\n");
        print_failure(stream.failure);
        detach("listen failed", false);
        return false;
    }
    handshake_timeout_ms = timeout;
    std::fprintf(stderr, "[BGB link] listening on %s:%u (no accept timeout; handshake %u ms)\n",
        ip, unsigned(port), handshake_timeout_ms);
    return true;
}

link_bgb_state link_bgb_get_state()
{
    if (link_bgb_connected) return link_bgb_state::connected;
    if (handshake == handshake_phase::connecting) return link_bgb_state::connecting;
    if (handshake != handshake_phase::idle) return link_bgb_state::handshaking;
    if (stream.listener != bad_socket) return link_bgb_state::listening;
    return link_bgb_state::disconnected;
}

// Call once per frame, even when no serial callbacks are installed.
void link_bgb_poll()
{
    if (link_bgb_connected)
    {
        flush_outgoing();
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
            std::fprintf(stderr, "[BGB link] listener failed\n");
            print_failure(stream.failure);
            detach("accept failed", false);
            return;
        }
        std::fprintf(stderr, "[BGB link] client accepted\n");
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

void link_bgb_close() { detach("closed", false); }

bool link_bgb_open_from_environment()
{
    const auto client_value = read_environment("GOODBOY_BGB_CONNECT");
    const auto server_value = read_environment("GOODBOY_BGB_LISTEN");
    const char* client = client_value.c_str();
    const char* server = server_value.c_str();
    if ((!client || !*client) && (!server || !*server)) return true;
    if (client && *client && server && *server)
    {
        std::fprintf(stderr, "[BGB link] configure only CONNECT or LISTEN\n");
        return false;
    }
    bool listener = server && *server;
    const char* endpoint = listener ? server : client;
    const char* colon = std::strrchr(endpoint, ':');
    char ip[16]{};
    if (!colon || colon == endpoint || static_cast<size_t>(colon - endpoint) >= sizeof(ip)) return false;
    std::memcpy(ip, endpoint, static_cast<size_t>(colon - endpoint));
    const char* digits = colon + 1;
    if (!*digits || std::strspn(digits, "0123456789") != std::strlen(digits)) return false;
    char* end = nullptr;
    unsigned long port = std::strtoul(digits, &end, 10);
    if (*end || !port || port > 65535) return false;
    return listener ? link_bgb_listen(ip, static_cast<uint16_t>(port))
        : link_bgb_connect(ip, static_cast<uint16_t>(port));
}

bool link_bgb_try_advance_quiet_clocks(uint8_t count)
{
    const uint64_t end = clocks + count;
    if (count >= 256 - (clocks & 255) ||
        (slave_bits && end >= slave_edge) ||
        (passive_pending && end >= passive_deadline) || end >= next_sync)
        return false;

    // Heartbeats are also poll boundaries (4096 is a multiple of 256).
    // No serial callback or peer service can observe the interior here.
    clocks = end;
    return true;
}

void link_bgb_tick()
{
    if (!link_bgb_connected) return;
    ++clocks;
    if (slave_bits && clocks >= slave_edge)
    {
        if (serial_external_clock_pulse((slave_byte & 0x80) != 0))
        {
            slave_byte <<= 1;
            --slave_bits;
            slave_edge += 512;
        }
        else slave_bits = 0;
    }
    if (passive_pending && clocks >= passive_deadline)
    {
        passive_pending = false;
        deliver_passive(passive_request, true, passive_remote);
        if (!link_bgb_connected) return;
    }
    // Poll periodically, not at every T-clock.
    if ((clocks & 255) == 0)
        for (unsigned i = 0; i < 32 && link_bgb_connected; ++i)
            if (!pump(clock_type::now())) break;
    if (!link_bgb_connected) return;
    // Keep the proven ~1 ms timestamp cadence independent of frame pacing.
    if ((clocks & 4095) == 0)
        if (!send(make_packet(sync3, 0, 0, stamp()))) return;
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
}

static void host_wait_slice(clock_type::time_point deadline)
{
    auto next = clock_type::now() + milliseconds(1);
    if (deadline < next) next = deadline;
    host_wait::sleep_until(next);
}

void link_bgb_service_until(clock_type::time_point deadline)
{
    if (link_bgb_connected && !publish_progress()) return;
    while (link_bgb_connected && clock_type::now() < deadline)
    {
        service_host_packets();
        if (link_bgb_connected && clock_type::now() < deadline)
            host_wait_slice(deadline);
    }
}

unsigned link_bgb_host_catchup_budget_ms()
{
    // With no active clocked peer (including a serial terminal or
    // explicitly disabled pacing), the host has no peer constraint.
    if (!link_bgb_connected || !pace_wait_ms || !have_remote_time ||
        !remote_running || remote_paused)
        return UINT32_MAX;

    // The local frame can repay only the spare time in the existing
    // peer lead window. Reserve the next nominal frame, since its
    // serial events must not depend on host/network scheduling.
    const int64_t spare = sync_lead_ticks - normalized_lead() -
        static_cast<int64_t>(frame_clocks / 2);
    if (spare <= 0) return 0;
    if (spare >= static_cast<int64_t>(UINT32_MAX) * stamp_frequency / 1000)
        return UINT32_MAX;
    return static_cast<unsigned>(spare * 1000 / stamp_frequency);
}

void link_bgb_pace_peer(unsigned max_wait_ms)
{
    if (!link_bgb_connected) return;

    // The host may have just slept through a full frame's heartbeats.
    // Drain queued timestamps without waiting before comparing clocks.
    service_host_packets();
    if (!link_bgb_connected) return;

    // Coarse, bounded pacing only. A configurable lead window and
    // per-frame wait do not change the serial divider or hardware clocks.
    // A zero wait is useful when the peer is a serial terminal rather
    // than a second running emulator.
    auto wait_start = clock_type::now();
    const unsigned wait_ms = pace_wait_ms < max_wait_ms ? pace_wait_ms : max_wait_ms;
    auto deadline = wait_start + milliseconds(wait_ms);
    bool waited = false;
    if (wait_ms && have_remote_time && remote_running && !remote_paused && normalized_lead() > sync_lead_ticks && !publish_progress()) return;
    while (wait_ms && link_bgb_connected && have_remote_time && remote_running && !remote_paused &&
        normalized_lead() > sync_lead_ticks &&
        clock_type::now() < deadline)
    {
        // A host deadline is not a request/reply timeout. Never let a
        // positive select timeout extend this discretionary wait.
        service_host_packets();
        if (!link_bgb_connected ||
            normalized_lead() <= sync_lead_ticks ||
            !remote_running || remote_paused || clock_type::now() >= deadline)
            break;
        if (!waited && trace_level) ++diag.pace_waits;
        waited = true;
        host_wait_pending = true;
        host_wait_slice(deadline);
    }
    if (link_bgb_connected && trace_level)
    {
        auto now = clock_type::now();
        if (waited) diag.pace_us += elapsed_us(wait_start, now);
        if (now - last_report >= std::chrono::seconds(1))
        {
            report_state("periodic");
            last_report = now;
        }
    }
}
