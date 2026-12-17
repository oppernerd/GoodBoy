#include "link_bgb.h"
#include "serial.h"
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>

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
        return { {command, b1, b2, 0, uint8_t(stamp), uint8_t(stamp >> 8),
            uint8_t(stamp >> 16), uint8_t(stamp >> 24)} };
    }
    uint32_t timestamp(const packet& p)
    {
        return (uint32_t(p[4]) | uint32_t(p[5]) << 8 |
            uint32_t(p[6]) << 16 | uint32_t(p[7]) << 24) & timestamp_mask;
    }

    // 1 = ready, 0 = timeout, -1 = error. Use one absolute deadline.
    int ready(socket_handle s, bool write, clock_type::time_point deadline, socket_failure& failure)
    {
#ifndef _WIN32
        if (s >= FD_SETSIZE)
        {
            failure = { "select", "socket descriptor exceeds FD_SETSIZE", 0 };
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
            fd_set fds, errors;
            FD_ZERO(&fds); FD_SET(s, &fds);
            FD_ZERO(&errors); FD_SET(s, &errors);
#ifdef _WIN32
            int n = select(0, write ? nullptr : &fds, write ? &fds : nullptr, &errors, &tv);
#else
            int n = select(s + 1, write ? nullptr : &fds, write ? &fds : nullptr, &errors, &tv);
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
                    failure = { write ? "select(write)" : "select(read)", "exceptional socket condition", error };
                    return -1;
                }
                return n ? 1 : 0;
            }
            int error = socket_error();
            if (!interrupted(error))
            {
                failure = { write ? "select(write)" : "select(read)", "system call failed", error };
                return -1;
            }
            if (clock_type::now() >= deadline) return 0;
        }
    }

    struct tcp_stream
    {
        socket_handle socket = bad_socket;
        bool initialized = false;
        packet rx{};
        size_t used = 0;
        size_t sent = 0;
        socket_failure failure{};

        bool fail(const char* operation, const char* detail, int error = 0)
        {
            failure = { operation, detail, error };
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
        void close()
        {
            if (socket != bad_socket) close_socket(socket);
            socket = bad_socket;
            used = sent = 0;
#ifdef _WIN32
            if (initialized) WSACleanup();
#endif
            initialized = false;
        }
        bool open(const char* ip, uint16_t port, bool listen_mode, unsigned timeout)
        {
            failure = {};
            if (!initialize()) return false;
            sockaddr_in addr{};
            addr.sin_family = AF_INET;
            addr.sin_port = htons(port);
            int address_result = inet_pton(AF_INET, ip, &addr.sin_addr);
            if (address_result != 1)
                return fail("inet_pton", "invalid IPv4 endpoint", address_result < 0 ? socket_error() : 0);
            socket = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
            if (socket == bad_socket) return fail("socket", "creation failed", socket_error());
            if (!nonblocking(socket)) return fail("nonblocking", "configuration failed", socket_error());
            auto deadline = clock_type::now() + milliseconds(timeout);
            if (listen_mode)
            {
                if (::bind(socket, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0)
                    return fail("bind", "failed", socket_error());
                if (::listen(socket, 1) != 0) return fail("listen", "failed", socket_error());
                int r = ready(socket, false, deadline, failure);
                if (r != 1) return r == 0 ? fail("accept", "listener startup timed out") : false;
                socket_handle peer = ::accept(socket, nullptr, nullptr);
                if (peer == bad_socket) return fail("accept", "failed", socket_error());
                close_socket(socket);
                socket = peer;
                if (!nonblocking(socket)) return fail("nonblocking", "accepted socket configuration failed", socket_error());
            }
            else
            {
                int rc = ::connect(socket, reinterpret_cast<sockaddr*>(&addr), sizeof(addr));
                if (rc != 0)
                {
                    int connect_error = socket_error();
                    if (!pending(connect_error)) return fail("connect", "failed", connect_error);
                    int r = ready(socket, true, deadline, failure);
                    if (r != 1) return r == 0 ? fail("connect", "startup timed out") : false;
                    int error = 0;
#ifdef _WIN32
                    int len = sizeof(error);
#else
                    socklen_t len = sizeof(error);
#endif
                    if (getsockopt(socket, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&error), &len) != 0)
                        return fail("getsockopt(SO_ERROR)", "failed", socket_error());
                    if (error) return fail("connect", "asynchronous connect failed", error);
                }
            }
            int one = 1;
            if (setsockopt(socket, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&one), sizeof(one)) != 0)
                return fail("setsockopt(TCP_NODELAY)", "failed", socket_error());
            describe_buffers();
            return true;
        }
        bool send(const packet& p)
        {
            auto deadline = clock_type::now() + milliseconds(send_timeout_ms);
            failure = {};
            sent = 0;
            while (sent < p.size())
            {
#ifdef _WIN32
                int flags = 0;
#else
                int flags = MSG_NOSIGNAL;
#endif
                int n = ::send(socket, reinterpret_cast<const char*>(p.data() + sent),
                    static_cast<int>(p.size() - sent), flags);
                if (n > 0) { sent += n; continue; }
                if (n == 0) return fail("send", "zero bytes written");
                int e = socket_error();
                if (!pending(e) && !interrupted(e)) return fail("send", "system call failed", e);
                int r = ready(socket, true, deadline, failure);
                if (r != 1) return r == 0 ? fail("send", "write deadline expired") : false;
            }
            record_packet(true, p);
            return true;
        }
        int receive(packet& p, clock_type::time_point deadline)
        {
            // Preserve partial packets across nonblocking polls.
            failure = {};
            while (used < rx.size())
            {
                int n = ::recv(socket, reinterpret_cast<char*>(rx.data() + used),
                    static_cast<int>(rx.size() - used), 0);
                if (n > 0) { used += n; continue; }
                if (n == 0)
                {
                    fail("recv", used ? "peer closed with incomplete packet (TCP EOF)" :
                        "peer closed cleanly (TCP EOF)");
                    return -1;
                }
                int e = socket_error();
                if (!pending(e) && !interrupted(e))
                {
                    fail("recv", "system call failed", e);
                    return -1;
                }
                int r = ready(socket, false, deadline, failure);
                if (r != 1) return r;
            }
            p = rx;
            used = 0;
            record_packet(false, p);
            return 1;
        }
    };

    tcp_stream stream;
    uint64_t next_sync = frame_clocks;
    bool master_active = false, master_waiting = false;
    uint8_t master_reply = 0xFF, master_bits = 0;
    uint8_t slave_byte = 0, slave_bits = 0;
    uint64_t slave_edge = 0;
    bool remote_running = false, remote_paused = false, have_remote_time = false;
    uint32_t previous_remote_stamp = 0;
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
        master_active = master_waiting = false; master_bits = 0; master_reply = 0xFF;
        slave_bits = 0; slave_edge = 0;
        remote_running = remote_paused = have_remote_time = false;
        previous_remote_stamp = 0; remote_elapsed = 0; local_origin = 0;
    }
    void detach(const char* reason)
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
            if (stream.failure.operation && std::strcmp(stream.failure.operation, "send") == 0)
                std::fprintf(stderr, "[BGB link] incomplete send: %zu/8 bytes\n", stream.sent);
            report_state("disconnect");
            dump_history();
            serial_set_exchange_callback(nullptr);
            serial_set_control_callback(nullptr);
            serial_set_console_output(true);
        }
        link_bgb_connected = false;
        stream.close();
        stream.failure = {};
        reset_state();
    }
    bool send(const packet& p)
    {
        if (stream.send(p)) return true;
        detach("send failed");
        return false;
    }
    void observe_timestamp(uint32_t value)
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
        }
        else if (trace_level)
        {
            ++diag.stale_stamps;
            if (trace_level >= 2)
                std::fprintf(stderr, "[BGB trace] ignored stale timestamp prev=%08X new=%08X\n",
                    unsigned(previous_remote_stamp), unsigned(value));
        }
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
            observe_timestamp(timestamp(p));
            if (trace_level) ++diag.passive_requests;
            uint8_t outgoing = 0xFF;
            // Only normal-speed DMG transfers. No overlapping byte requests.
            if (p[2] != 0x81 || master_active || slave_bits ||
                !serial_get_external_byte(&outgoing))
            {
                if (trace_level)
                {
                    ++diag.passive_declines;
                    if (trace_level >= 2)
                        std::fprintf(stderr, "[BGB trace] passive declined: %s\n",
                            p[2] != 0x81 ? "unsupported speed/control" : master_active ? "local master active" :
                            slave_bits ? "previous passive transfer active" : "external port not armed");
                }
                send(make_packet(sync3, 1));
                break;
            }
            if (!send(make_packet(sync2, outgoing, 0x80))) break;
            slave_byte = p[1];
            slave_bits = 8;
            slave_edge = clocks + 512;
            break;
        }
        case sync2:
            if (master_waiting && p[2] == 0x80)
            {
                record_reply(false);
                master_reply = p[1];
                master_waiting = false;
            }
            else if (trace_level) ++diag.unexpected_replies;
            break;
        case sync3:
            if (p[1] == 1 && master_waiting)
            {
                record_reply(true);
                master_reply = 0xFF;
                master_waiting = false;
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
    bool pump(clock_type::time_point deadline)
    {
        packet p{};
        int r = stream.receive(p, deadline);
        if (r < 0) { detach("connection lost"); return false; }
        if (r == 0) return false;
        handle(p);
        return link_bgb_connected;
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
            master_waiting = true;
            if (trace_level)
            {
                ++diag.master_requests;
                diag.request_start = clock_type::now();
            }
            send(make_packet(sync1, outgoing, 0x81, stamp()));
        }
    }
    bool exchange_bit(bool, void*)
    {
        if (!link_bgb_connected || !master_active) return true;
        auto deadline = clock_type::now() + milliseconds(reply_timeout_ms);
        while (link_bgb_connected && master_waiting && clock_type::now() < deadline)
            if (!pump(deadline)) break;
        if (!link_bgb_connected) return true;
        if (master_waiting)
        {
            std::fprintf(stderr, "[BGB link] reply deadline exceeded (%u ms at first serial edge)\n", reply_timeout_ms);
            detach("byte reply timed out");
            return true;
        }
        bool bit = (master_reply & (0x80u >> master_bits)) != 0;
        if (++master_bits == 8) master_active = false;
        return bit;
    }
    bool open(const char* ip, uint16_t port, bool listen_mode, unsigned timeout)
    {
        link_bgb_close();
        begin_diagnostics();
        if (!ip || !port || !stream.open(ip, port, listen_mode, timeout))
        {
            std::fprintf(stderr, "[BGB link] could not open endpoint\n");
            print_failure(stream.failure);
            detach("open failed");
            return false;
        }
        // Both endpoints send version first, then confirm the other side.
        packet v = { {1, 1, 4, 0, 0, 0, 0, 0} };
        packet peer{};
        const char* handshake_error = nullptr;
        if (!stream.send(v)) handshake_error = "sending version";
        else
        {
            int r = stream.receive(peer, clock_type::now() + milliseconds(timeout));
            if (r != 1) handshake_error = r == 0 ? "version reply timed out" : "receiving version";
            else if (peer != v) handshake_error = "protocol version mismatch";
            else if (!stream.send(make_packet(status, 1))) handshake_error = "sending status";
            else if (!stream.send(make_packet(sync3, 0, 0, stamp()))) handshake_error = "sending timestamp";
        }
        if (handshake_error)
        {
            std::fprintf(stderr, "[BGB link] handshake failed: %s\n", handshake_error);
            print_failure(stream.failure);
            dump_history();
            detach("handshake failed");
            return false;
        }
        link_bgb_connected = true;
        serial_set_console_output(false);
        serial_set_control_callback(on_control);
        serial_set_exchange_callback(exchange_bit);
        std::fprintf(stderr, "[BGB link] connected\n");
        return true;
    }
} // namespace

bool link_bgb_connected = false;
bool link_bgb_connect(const char* ip, uint16_t port, unsigned timeout)
{
    return open(ip, port, false, timeout);
}
bool link_bgb_listen(const char* ip, uint16_t port, unsigned timeout)
{
    return open(ip, port, true, timeout);
}
void link_bgb_close() { detach("closed"); }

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
    return open(ip, static_cast<uint16_t>(port), listener, 10000);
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
    // Poll periodically, not at every T-clock.
    if ((clocks & 255) == 0)
        for (unsigned i = 0; i < 32 && link_bgb_connected; ++i)
            if (!pump(clock_type::now())) break;
    if (!link_bgb_connected || clocks < next_sync) return;
    next_sync += frame_clocks;
    if (!send(make_packet(sync3, 0, 0, stamp()))) return;

    // Coarse, bounded pacing only. A configurable lead window and
    // per-frame wait do not change the serial divider or hardware clocks.
    // A zero wait is useful when the peer is a serial terminal rather
    // than a second running emulator.
    auto wait_start = clock_type::now();
    auto deadline = wait_start + milliseconds(pace_wait_ms);
    bool waited = false;
    while (pace_wait_ms && link_bgb_connected && have_remote_time && remote_running && !remote_paused &&
        normalized_lead() > sync_lead_ticks &&
        clock_type::now() < deadline)
    {
        if (!waited && trace_level) ++diag.pace_waits;
        waited = true;
        if (!pump(deadline)) break;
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
