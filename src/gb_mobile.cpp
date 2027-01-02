#include "gb_mobile.h"
#include "gb_mobile_trace.h"
#include "gb_mobile_pop3_trace.h"
#include "options.h"
#include "serial.h"
#include "host_lookup.h"
#include <algorithm>
#include <array>
#include <cstring>
#include <initializer_list>
#include <string_view>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
using socket_handle = SOCKET;
static constexpr socket_handle no_socket = INVALID_SOCKET;
static int socket_error() { return WSAGetLastError(); }
static bool would_wait(int e) { return e == WSAEWOULDBLOCK || e == WSAEINPROGRESS || e == WSAEALREADY || e == WSAEINTR; }
static void close_socket(socket_handle s) { closesocket(s); }
static bool nonblocking(socket_handle s) { u_long enabled = 1; return ioctlsocket(s, FIONBIO, &enabled) == 0; }
#else
#include <cerrno>
#include <fcntl.h>
#include <unistd.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <poll.h>
using socket_handle = int;
static constexpr socket_handle no_socket = -1;
static int socket_error() { return errno; }
static bool would_wait(int e) { return e == EAGAIN || e == EWOULDBLOCK || e == EINPROGRESS || e == EALREADY || e == EINTR; }
static void close_socket(socket_handle s) { close(s); }
static bool nonblocking(socket_handle s)
{
	const int flags = fcntl(s, F_GETFL, 0);
	return flags >= 0 && fcntl(s, F_SETFL, flags | O_NONBLOCK) == 0;
}
#endif

namespace
{
	// Wire format and command semantics: Dan Docs, Mobile Adapter GB,
	// and REONTeam/libmobile's documented protocol behavior. The parser
	// and transport below are independent implementations.
	// The full 8-bit body length includes the socket slot byte:
	// a transfer can carry up to 254 network bytes in a 255-byte body.
	constexpr unsigned max_body = 0xff, idle_limit = 180, connect_limit = 120, receive_limit = 60;
	constexpr uint8_t idle_byte = 0xD2, adapter_id = 0x88;
	enum class phase { magic1, magic2, header, body, checksum_hi, checksum_lo,
		device, acknowledge, working, reply, reply_confirm };
	enum class work { command, resolving, connecting, transfer, listening };
	enum class peer_call { none, outgoing, incoming };
	constexpr uint16_t peer_port = 1027;
	using trace_kind = gb_mobile_trace::kind;
	using trace_reason = gb_mobile_trace::reason;

	struct connection
	{
		socket_handle socket = no_socket;
		bool udp = false;
		void close()
		{
			if (socket != no_socket) close_socket(socket);
			socket = no_socket;
			udp = false;
		}
	};

	// No blocking connect, select, receive or send. Poll only on a host
	// frame boundary, with an explicit zero timeout. On POSIX, poll also
	// avoids FD_SETSIZE assumptions for high numbered descriptors.
	int connection_ready(socket_handle s, int& error)
	{
#ifdef _WIN32
		fd_set write_set, errors;
		FD_ZERO(&write_set); FD_ZERO(&errors);
		FD_SET(s, &write_set); FD_SET(s, &errors);
		timeval timeout{};
		const int result = select(0, nullptr, &write_set, &errors, &timeout);
#else
		pollfd pfd{s, POLLOUT, 0};
		const int result = poll(&pfd, 1, 0);
#endif
		if (result < 0) { error = socket_error(); return would_wait(error) ? 0 : -1; }
		if (!result) return 0;
		error = 0;
#ifdef _WIN32
		int length = sizeof(error);
		if (getsockopt(s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&error), &length) != 0) { error = socket_error(); return -1; }
#else
		socklen_t length = sizeof(error);
		if (getsockopt(s, SOL_SOCKET, SO_ERROR, &error, &length) != 0) { error = socket_error(); return -1; }
#endif
		return error ? -1 : 1;
	}

	class adapter
	{
	public:
		gb_mobile_info info() const
		{
			unsigned count = 0;
			for (const auto& c : sockets_) if (c.socket != no_socket) ++count;
			return {attached_, session_, dialed_, online_, count, phase_ == phase::working && work_ == work::resolving, last_failure_,
				peer_ != peer_call::none, listener_ != no_socket};
		}
		gb_mobile_diagnostics diagnostics() const
		{
			auto result = observation_;
			result.peer_direction = peer_ == peer_call::incoming ? "Incoming" :
				peer_ == peer_call::outgoing ? "Outgoing" : "";
			if (!attached_) result.phase = "Offline";
			else if (phase_ == phase::working)
			{
				switch (work_)
				{
				case work::command: result.phase = "Command pending"; break;
				case work::resolving: result.phase = "Resolving hostname"; break;
				case work::connecting: result.phase = "Connecting socket"; break;
				case work::transfer: result.phase = "Transferring"; break;
				case work::listening: result.phase = "Listening for call"; break;
				}
			}
			else if (phase_ == phase::reply || phase_ == phase::reply_confirm)
				result.phase = "Reply pending";
			else if (phase_ != phase::magic1) result.phase = "Receiving request";
			else result.phase = "Waiting for request";
			return result;
		}
		bool attached() const { return attached_; }
		bool tracing() const { return trace_.enabled(); }
		void serial_rebind() { trace_.record(trace_kind::serial_rebind); }
		void console_output()
		{
			if (attached_) trace_.record(trace_kind::serial_console_output, 1);
			else if (watch_detached_console_)
			{
				watch_detached_console_ = false;
				trace_.record(trace_kind::serial_console_output, 0);
			}
		}
		std::string endpoint() const
		{
			if (!attached_) return {};
			if (server_.p2p_only) return "p2p://";
			if (server_.direct) return server_.p2p ? "p2p+direct://" : "direct://";
			std::string result = server_.hostname;
			if (result.empty()) for (uint8_t octet : server_.address)
			{
				if (!result.empty()) result += '.';
				result += std::to_string(octet);
			}
			if (server_.port) result += ":" + std::to_string(server_.port);
			return server_.p2p ? "p2p://" + result : result;
		}

		bool open_profile(const std::filesystem::path& path, std::string& error)
		{
			error.clear();
			if (attached_) { error = "Disconnect Mobile Adapter before opening configuration."; return false; }
			profile_path_ = path;
			persisted_.reset();
			configured_ = dirty_ = false;
			config_.fill(0);
			if (path.empty()) return true;
			gb_mobile_eeprom::image stored{};
			const auto result = gb_mobile_eeprom::load(path, stored);
			if (result == gb_mobile_eeprom::load_result::missing) return true;
			if (result != gb_mobile_eeprom::load_result::loaded)
			{
				error = "Mobile Adapter EEPROM is damaged or unreadable. Defaults will be used; rename the file and restart GoodBoy before saving a new profile.";
				return false;
			}
			config_ = stored;
			persisted_ = stored;
			configured_ = true;
			return true;
		}

		gb_mobile_profile profile() const
		{
			return configured_ ? gb_mobile_eeprom::fields(config_) : gb_mobile_profile{};
		}

		bool set_profile(const gb_mobile_profile& profile, bool reset, std::string& error)
		{
			error.clear();
			if (attached_) { error = "Disconnect Mobile Adapter before editing its configuration."; return false; }
			if (!gb_mobile_eeprom::valid(profile))
			{
				error = "Mobile Adapter fields must be nonempty printable ASCII, without spaces.";
				return false;
			}
			auto next = configured_ && !reset ? config_ : gb_mobile_eeprom::defaults();
			gb_mobile_eeprom::apply_profile(next, profile);
			if (!profile_path_.empty() && !gb_mobile_eeprom::save(profile_path_, next, persisted_, error))
				return false;
			config_ = next;
			configured_ = true;
			dirty_ = false;
			if (!profile_path_.empty()) persisted_ = next;
			return true;
		}

		bool flush_profile(std::string& error)
		{
			error.clear();
			if (!dirty_ || profile_path_.empty()) return true;
			if (attached_) { error = "Disconnect Mobile Adapter before flushing EEPROM."; return false; }
			if (!gb_mobile_eeprom::save(profile_path_, config_, persisted_, error)) return false;
			persisted_ = config_;
			dirty_ = false;
			return true;
		}

		bool open_trace(const std::filesystem::path& path, std::string& error)
		{
			if (attached_) { error = "Disconnect Mobile Adapter before starting a trace."; return false; }
			return trace_.open(path, error);
		}
		bool finish_trace(std::string& error)
		{
			if (attached_) { error = "Disconnect Mobile Adapter before finishing a trace."; return false; }
			return trace_.finish(error);
		}

		bool attach(const gb_mobile_server& server)
		{
			if (attached_) return false;
			observation_ = {};
			observation_.mode = server.p2p_only ? "P2P only" : server.direct ? "Direct IPv4" : "Replacement server";
			observation_.p2p_enabled = server.p2p;
#ifdef _WIN32
			WSADATA data{};
			if (WSAStartup(MAKEWORD(2, 2), &data) != 0) { observation_.last_error = "Network initialization failed"; return false; }
#endif
			server_ = server;
			watch_detached_console_ = false;
			if (!configured_) init_config();
			trace_.record(trace_kind::attach, server.port, unsigned(server.direct));
			redirect_ready_ = server.hostname.empty();
			reset_guest(trace_reason::attach);
			attached_ = true;
			return true;
		}

		void detach()
		{
			if (!attached_) return;
			trace_.record(trace_kind::detach);
			reset_guest(trace_reason::detach);
			attached_ = false;
			watch_detached_console_ = trace_.enabled();
#ifdef _WIN32
			WSACleanup();
#endif
		}

		void reset_guest(trace_reason why = trace_reason::guest_reset)
		{
			observation_.last_session_event = gb_mobile_trace::reason_name(why);
			trace_.record(trace_kind::reset, uint32_t(why));
			if (resolver_.active()) trace_.record(trace_kind::dns_result, 3);
			resolver_.cancel();
			last_failure_ = gb_mobile_failure::none;
			close_connections(why);
			session_ = dialed_ = online_ = false;
			reset_packet();
			wire_active_ = false;
			wire_bits_ = idle_frames_ = 0;
			input_ = output_ = 0;
		}

		void control(uint8_t sc)
		{
			// A new SC write starts a fresh hardware byte; an aborted
			// partial byte must never progress the packet or trigger I/O.
			wire_active_ = (sc & 0x81) == 0x81;
			wire_bits_ = input_ = output_ = 0;
		}

		bool exchange_bit(bool outgoing)
		{
			if (!wire_active_) return true;
			if (!wire_bits_)
			{
				wire_phase_ = phase_;
				output_ = response_byte();
			}
			const bool incoming = (output_ & 0x80) != 0;
			output_ = uint8_t(output_ << 1);
			input_ = uint8_t((input_ << 1) | unsigned(outgoing));
			if (++wire_bits_ == 8)
			{
				wire_active_ = false;
				wire_bits_ = 0;
				idle_frames_ = 0;
				// A pending frame job can finish in the middle of a
				// D2 byte. Consume the byte using its original phase.
				if (wire_phase_ == phase_) receive(input_);
				input_ = 0;
			}
			return incoming;
		}

		void frame()
		{
			if (!attached_) return;
			trace_.frame();
			if (idle_frames_ < idle_limit && ++idle_frames_ == idle_limit)
			{
				trace_.record(trace_kind::idle_timeout, idle_frames_, uint32_t(phase_));
				reset_guest(trace_reason::inactivity);
				idle_frames_ = idle_limit;
				return;
			}
			if (phase_ != phase::working) return;
			switch (work_)
			{
			case work::command: execute(); break;
			case work::resolving: poll_dns(); break;
			case work::connecting: poll_connect(); break;
			case work::transfer: poll_transfer(); break;
			case work::listening: poll_listen(); break;
			}
		}

	private:
		void init_config()
		{
			config_ = gb_mobile_eeprom::defaults(server_.address);
			configured_ = true;
		}

		void close_slot(unsigned slot, trace_reason why)
		{
			if (sockets_[slot].socket != no_socket)
			{
				observation_.last_socket_event = gb_mobile_trace::reason_name(why);
				if (trace_.enabled()) pop3_[slot].close(trace_, slot);
				trace_.record(trace_kind::socket_close, slot, uint32_t(why));
			}
			sockets_[slot].close();
		}
		void close_listener()
		{
			if (listener_ != no_socket) close_socket(listener_);
			listener_ = no_socket;
		}
		void close_connections(trace_reason why)
		{
			close_listener();
			peer_ = peer_call::none;
			for (unsigned i = 0; i < sockets_.size(); ++i) close_slot(i, why);
		}
		void socket_failure(trace_reason why, int os_error = 0)
		{
			last_failure_ = command_ == 0x15 ? gb_mobile_failure::transfer : gb_mobile_failure::connection;
			observation_.last_socket_event = gb_mobile_trace::reason_name(why);
			trace_.record(trace_kind::socket_failure, slot_, uint32_t(why), uint32_t(os_error));
			close_slot(slot_, why);
		}
		void reset_packet()
		{
			resolver_.cancel();
			phase_ = phase::magic1;
			header_pos_ = body_pos_ = length_ = checksum_ = supplied_ = 0;
			ack_ = 0xF0;
			reply_pos_ = reply_size_ = retries_ = 0;
			work_ = work::command;
			cancel_end_reply_ = false;
			job_frames_ = sent_ = slot_ = 0;
		}
		uint8_t response_byte() const
		{
			if (phase_ == phase::device) return adapter_id;
			if (phase_ == phase::acknowledge) return ack_;
			if (phase_ == phase::reply) return reply_[reply_pos_];
			return idle_byte;
		}
		bool known_command() const
		{
			switch (command_)
			{
			case 0x0F: case 0x10: case 0x11: case 0x12: case 0x13: case 0x14:
			case 0x15: case 0x16: case 0x17: case 0x18: case 0x19: case 0x1A:
			case 0x21: case 0x22: case 0x23: case 0x24: case 0x25: case 0x26: case 0x28:
				return true;
			default: return false;
			}
		}
		void receive(uint8_t byte)
		{
			// A client can abandon a wait-for-call without clocking out its
			// timeout response (e.g. cancelling from the game's UI). A new
			// packet's magic supersedes only that pending wait; ordinary
			// ISP responses and data transfers keep their existing parser.
			if (byte == 0x99 &&
				((listener_ != no_socket && command_ == 0x14 &&
				  ((phase_ == phase::working && work_ == work::listening) ||
				   (phase_ == phase::reply))) ||
				 (cancel_end_reply_ && phase_ == phase::reply)))
			{
				reset_packet();
				phase_ = phase::magic2;
				return;
			}
			switch (phase_)
			{
			case phase::magic1:
				if (byte == 0x99) phase_ = phase::magic2;
				break;
			case phase::magic2:
				if (byte == 0x66) { header_pos_ = checksum_ = 0; phase_ = phase::header; }
				else if (byte != 0x99) reset_packet();
				break;
			case phase::header:
				header_[header_pos_++] = byte;
				checksum_ = uint16_t(checksum_ + byte);
				if (header_pos_ == header_.size())
				{
					command_ = header_[0];
					length_ = (unsigned(header_[2]) << 8) | header_[3];
					if (length_ > max_body)
					{
						++observation_.rejected_requests;
						observation_.last_error = "Invalid request length";
						if (trace_.enabled()) trace_.record(trace_kind::header_rejected,
							known_command() ? command_ : 0, length_, unsigned(header_[1] != 0));
						reset_packet(); break;
					}
					// The reserved byte is included in the checksum, but is not
					// interpreted by the adapter (as in the libmobile wire parser).
					if (header_[1] && trace_.enabled()) trace_.record(trace_kind::header_reserved_ignored,
						known_command() ? command_ : 0, length_);
					body_pos_ = 0;
					phase_ = length_ ? phase::body : phase::checksum_hi;
				}
				break;
			case phase::body:
				body_[body_pos_++] = byte;
				checksum_ = uint16_t(checksum_ + byte);
				if (body_pos_ == length_) phase_ = phase::checksum_hi;
				break;
			case phase::checksum_hi:
				supplied_ = uint16_t(byte << 8);
				phase_ = phase::checksum_lo;
				break;
			case phase::checksum_lo:
				supplied_ |= byte;
				phase_ = phase::device;
				break;
			case phase::device:
				ack_ = supplied_ != checksum_ ? 0xF1 :
					byte != 0x80 || !known_command() ? 0xF0 : uint8_t(command_ ^ 0x80);
				if (trace_.enabled()) trace_.record(trace_kind::request, known_command() ? command_ : 0, length_, ack_);
				phase_ = phase::acknowledge;
				break;
			case phase::acknowledge:
				// Accept the zero dummy or the master wait byte used to
				// clock out the ACK. The validated checksum, device and
				// command still gate execution.
				if (known_command() && supplied_ == checksum_ && ack_ == uint8_t(command_ ^ 0x80) &&
					(byte == 0 || byte == 0x4B) && command_ != 0x0F)
				{
					phase_ = phase::working;
					work_ = work::command;
					job_frames_ = 0;
				}
				else
				{
					++observation_.rejected_requests;
					observation_.last_error = supplied_ != checksum_ ? "Request checksum mismatch" : "Request rejected";
					trace_.record(trace_kind::request_discarded, unsigned(byte == 0));
					reset_packet();
				}
				break;
			case phase::working: break;
			case phase::reply:
				if (reply_pos_ == reply_size_ - 2)
				{
					reply_peer_device_ = byte == 0x80;
					reply_peer_filler_ = byte == 0x4B;
				}
				if (++reply_pos_ == reply_size_)
				{
					// Some clients clock both footer bytes with the master
					// wait byte, then report their checksum verdict on a
					// third transfer. Keep the cached response for that ACK.
					if (reply_peer_filler_ && byte == 0x4B) phase_ = phase::reply_confirm;
					else finish_reply(byte);
				}
				break;
			case phase::reply_confirm:
				finish_reply(byte);
				// Preserve clients that used both fillers but immediately
				// started the next request, without a separate verdict.
				if (byte == 0x99) phase_ = phase::magic2;
				break;
			}
		}

		void finish_reply(uint8_t byte)
		{
			if (trace_.enabled()) trace_.record(trace_kind::reply_ack, reply_[2],
				uint32_t(gb_mobile_trace::classify_ack(byte)), unsigned(reply_peer_device_));
			// Only the already constructed response is retried:
			// never repeat writes or side effects on bad ACKs.
			if (byte == 0xF1 && retries_++ < 3)
			{
				trace_.record(trace_kind::reply_retry, retries_);
				reply_pos_ = 0;
				phase_ = phase::reply;
			}
			else
			{
				trace_.record(trace_kind::reply_done, unsigned(byte == 0xF1));
				reset_packet();
			}
		}

		void reply(uint8_t command, const uint8_t* data, unsigned size)
		{
			trace_.record(trace_kind::response, uint32_t(command | 0x80), size);
			reply_[0] = 0x99; reply_[1] = 0x66;
			reply_[2] = uint8_t(command | 0x80);
			reply_[3] = reply_[4] = 0; reply_[5] = uint8_t(size);
			uint16_t sum = uint16_t(reply_[2] + size);
			for (unsigned i = 0; i < size; ++i)
			{
				reply_[6 + i] = data[i];
				sum = uint16_t(sum + data[i]);
			}
			reply_[6 + size] = uint8_t(sum >> 8);
			reply_[7 + size] = uint8_t(sum);
			reply_[8 + size] = adapter_id; reply_[9 + size] = 0;
			reply_pos_ = retries_ = 0; reply_size_ = 10 + size;
			phase_ = phase::reply;
		}
		void reply(uint8_t command, std::initializer_list<uint8_t> data = {})
		{
			reply(command, data.begin(), unsigned(data.size()));
		}
		void fail(uint8_t code)
		{
			++observation_.protocol_errors;
			observation_.last_error = "Protocol error response";
			trace_.record(trace_kind::protocol_error, command_, code);
			reply(0x6E, {command_, code});
		}

		void finish_login()
		{
			// PPP is virtual in both modes. DNS server fields are informational;
			// direct mode consults the host resolver, not guest-provided DNS.
			std::array<uint8_t, 12> result{127, 0, 0, 1};
			std::copy(server_.address.begin(), server_.address.end(), result.begin() + 4);
			std::copy(server_.address.begin(), server_.address.end(), result.begin() + 8);
			online_ = true;
			observation_.last_session_event = "login";
			last_failure_ = gb_mobile_failure::none;
			reply(command_, result.data(), unsigned(result.size()));
		}

		void dns_failure(bool timed_out = false)
		{
			resolver_.cancel();
			last_failure_ = gb_mobile_failure::dns;
			observation_.last_socket_event = timed_out ? "DNS timeout" : "DNS failure";
			trace_.record(trace_kind::dns_result, timed_out ? 2 : 1);
			fail(command_ == 0x21 ? (timed_out ? 2 : 3) : 2);
		}

		void poll_dns()
		{
			host_lookup::addresses answers;
			const auto status = resolver_.poll(answers);
			if (status == host_lookup::status::waiting)
			{
				if (++job_frames_ >= connect_limit) dns_failure(true);
				return;
			}
			resolver_.cancel();
			if (status != host_lookup::status::found) { dns_failure(); return; }
			for (unsigned i = 0; i < answers.count; ++i)
			{
				const auto& addr = answers.values[i];
				if (!host_lookup::mobile_unicast(addr)) continue;
				observation_.last_socket_event = "DNS resolved";
				trace_.record(trace_kind::dns_result, 0);
				last_failure_ = gb_mobile_failure::none;
				if (command_ == 0x21)
				{
					std::copy_n(addr.bytes.begin(), 4, server_.address.begin());
					redirect_ready_ = true; // pin for the life of this attachment
					finish_login();
				}
				else reply(command_, addr.bytes.data(), 4);
				return;
			}
			dns_failure();
		}

		void start_dns(std::string_view host)
		{
			trace_.record(trace_kind::dns_start, unsigned(server_.direct));
			if (!resolver_.start(host, false)) { dns_failure(); return; }
			job_frames_ = 0;
			work_ = work::resolving;
			poll_dns();
		}

		void execute()
		{
			++observation_.commands;
			trace_.record(trace_kind::execute, command_, length_);
			if (!session_ && command_ != 0x10) { fail(1); return; }
			switch (command_)
			{
			case 0x10:
				if (session_ && listener_ == no_socket) { fail(1); break; }
				if (length_ != 8 || std::memcmp(body_.data(), "NINTENDO", 8) != 0) { fail(2); break; }
				// A fresh validated handshake also cancels an abandoned
				// incoming call wait, even if its client did not send END.
				close_listener();
				session_ = true;
				observation_.last_session_event = "handshake";
				reply(command_, body_.data(), length_);
				break;
			case 0x11: case 0x16:
				if (length_) { fail(2); break; }
				// A cancelled wait can send END without reading its reply.
				cancel_end_reply_ = command_ == 0x11 && listener_ != no_socket;
				close_connections(command_ == 0x16 ? trace_reason::reset : trace_reason::end);
				observation_.last_session_event = command_ == 0x16 ? "reset" : "end";
				dialed_ = online_ = false;
				session_ = command_ == 0x16;
				reply(command_);
				break;
			case 0x12:
			{
				if (dialed_ || listener_ != no_socket) { fail(1); break; }
				if (length_ < 2 || length_ > 33 || (body_[0] != 0 && body_[0] != 16)) { fail(2); break; }
				std::array<char, 32> digits{};
				unsigned count = 0;
				for (unsigned i = 1; i < length_; ++i)
				{
					const auto c = body_[i];
					if ((c >= '0' && c <= '9') || c == '#' || c == '*') digits[count++] = char(c);
				}
				const std::string_view number(digits.data(), count);
				if (number == "#9677" || number == "#9477")
				{
					if (server_.p2p_only) { fail(3); break; }
					dialed_ = true;
					observation_.last_session_event = "dial";
					reply(command_);
				}
				else if (server_.p2p) start_peer_call(number);
				else fail(3);
				break;
			}
			case 0x13:
				if (length_) { fail(2); break; }
				if (!dialed_) { fail(1); break; }
				close_connections(trace_reason::hangup);
				observation_.last_session_event = "hangup";
				dialed_ = online_ = false;
				reply(command_);
				break;
			case 0x14:
				if (dialed_) { fail(1); break; }
				if (!server_.p2p || length_) { fail(0); break; }
				start_listen();
				break;
			case 0x17:
				if (length_) { fail(2); break; }
				reply(command_, {uint8_t(peer_ == peer_call::incoming ? 5 : dialed_ ? 4 : 0), 0x4D, 0});
				break;
			case 0x18: // GBC byte mode only
				if (length_ != 1 || body_[0] != 0) { fail(2); break; }
				reply(command_);
				break;
			case 0x19:
			{
				if (length_ != 2 || body_[1] > 128 || unsigned(body_[0]) + body_[1] > config_.size())
				{ fail(2); break; }
				std::array<uint8_t, 129> result{};
				result[0] = body_[0];
				std::copy_n(config_.begin() + body_[0], body_[1], result.begin() + 1);
				reply(command_, result.data(), unsigned(body_[1]) + 1);
				break;
			}
			case 0x1A:
			{
				if (!length_ || length_ > 129 || unsigned(body_[0]) + length_ - 1 > config_.size())
				{ fail(2); break; }
				auto first = config_.begin() + body_[0];
				if (!std::equal(body_.begin() + 1, body_.begin() + length_, first))
				{
					std::copy_n(body_.begin() + 1, length_ - 1, first);
					dirty_ = true;
				}
				reply(command_, {body_[0], uint8_t(length_ - 1)});
				break;
			}
			case 0x21:
			{
				if (!dialed_ || peer_ != peer_call::none) { fail(1); break; }
				const unsigned login = length_ ? body_[0] : 255;
				if (login > 32 || login + 1 >= length_) { fail(2); break; }
				const unsigned password = body_[login + 1];
				if (password > 32 || login + password + 10 != length_) { fail(2); break; }
				// Never forward ISP credentials. Resolve the explicitly chosen
				// redirect server once, asynchronously, before successful login.
				if (!redirect_ready_) start_dns(server_.hostname);
				else finish_login();
				break;
			}
			case 0x22:
				if (!online_) { fail(dialed_ ? 0 : 1); break; }
				close_connections(trace_reason::logout);
				observation_.last_session_event = "logout";
				online_ = false;
				reply(command_);
				break;
			case 0x28:
			{
				if (!online_) { fail(1); break; }
				// The protocol carries an ASCII name, terminated by the
				// declared length or the first NUL. No guest DNS traffic
				// escapes explicit redirect mode.
				const auto end = std::find(body_.begin(), body_.begin() + length_, uint8_t(0));
				const std::string_view name(reinterpret_cast<const char*>(body_.data()), size_t(end - body_.begin()));
				if (!host_lookup::valid_host(name, false)) { dns_failure(); break; }
				if (server_.direct) start_dns(name);
				else { observation_.last_socket_event = "DNS redirected"; last_failure_ = gb_mobile_failure::none; reply(command_, server_.address.data(), 4); }
				break;
			}
			case 0x23: case 0x25: start_connect(); break;
			case 0x24: case 0x26:
				if (!online_) { fail(1); break; }
				if (length_ != 1 || body_[0] >= sockets_.size() ||
					sockets_[body_[0]].socket == no_socket || sockets_[body_[0]].udp != (command_ == 0x26))
				{ fail(0); break; }
				close_slot(body_[0], trace_reason::guest_close);
				reply(command_, {body_[0]});
				break;
			case 0x15:
				if (!online_ && peer_ == peer_call::none) { fail(dialed_ ? 0 : 1); break; }
				if (!length_) { fail(0); break; }
				// Phone calls use the single peer connection; the guest ID
				// (normally FF) is echoed, not interpreted as an ISP socket.
				slot_ = peer_ != peer_call::none ? 0 : body_[0];
				if (slot_ >= sockets_.size()) { fail(0); break; }
				if (sockets_[slot_].socket == no_socket)
				{
					if (peer_ != peer_call::none && length_ == 1) reply(command_, {body_[0]});
					else fail(0);
					break;
				}
				sent_ = 0; job_frames_ = 0;
				work_ = work::transfer;
				poll_transfer();
				break;
			default: fail(2); break;
			}
		}

		void start_peer_call(std::string_view number)
		{
			host_lookup::address target{};
			if (number.size() != 12) { fail(3); return; }
			for (unsigned i = 0; i < 4; ++i)
			{
				unsigned octet = 0;
				for (unsigned j = 0; j < 3; ++j)
				{
					const char digit = number[i * 3 + j];
					if (digit < '0' || digit > '9') { fail(3); return; }
					octet = octet * 10 + unsigned(digit - '0');
				}
				if (octet > 255) { fail(3); return; }
				target.bytes[i] = uint8_t(octet);
			}
			if (!host_lookup::mobile_unicast(target)) { fail(3); return; }
			slot_ = 0;
			open_connection(target, peer_port);
		}

		void start_listen()
		{
			if (listener_ == no_socket)
			{
				listener_ = socket(AF_INET, SOCK_STREAM, 0);
				if (listener_ == no_socket) { observation_.last_socket_event = "Listener open failed"; fail(0); return; }
				const int enabled = 1;
#ifdef _WIN32
				setsockopt(listener_, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&enabled), sizeof(enabled));
#else
				setsockopt(listener_, SOL_SOCKET, SO_REUSEADDR, &enabled, sizeof(enabled));
#endif
				sockaddr_in address{};
				address.sin_family = AF_INET;
				address.sin_port = htons(peer_port);
				address.sin_addr.s_addr = htonl(INADDR_ANY);
				if (!nonblocking(listener_) ||
					bind(listener_, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) != 0 ||
					listen(listener_, 1) != 0)
				{
					last_failure_ = gb_mobile_failure::connection;
					observation_.last_socket_event = "Listener bind failed";
					close_listener();
					fail(0); return;
				}
			}
			last_failure_ = gb_mobile_failure::none;
			observation_.last_socket_event = "Listening";
			job_frames_ = 0;
			work_ = work::listening;
			poll_listen();
		}
		void poll_listen()
		{
			const auto accepted = accept(listener_, nullptr, nullptr);
			if (accepted != no_socket)
			{
				close_listener();
				if (!nonblocking(accepted))
				{
					close_socket(accepted);
					last_failure_ = gb_mobile_failure::connection;
					observation_.last_socket_event = "Accepted socket setup failed";
					fail(3); return;
				}
#if defined(SO_NOSIGPIPE)
				const int enabled = 1;
				setsockopt(accepted, SOL_SOCKET, SO_NOSIGPIPE, &enabled, sizeof(enabled));
#endif
				sockets_[0].socket = accepted;
				peer_ = peer_call::incoming;
				observation_.last_session_event = "incoming call";
				observation_.last_socket_event = "connected";
				dialed_ = true;
				last_failure_ = gb_mobile_failure::none;
				trace_.record(trace_kind::socket_open, 0, peer_port, 0);
				trace_.record(trace_kind::socket_connected, 0);
				reply(command_);
			}
			else if (!would_wait(socket_error()))
			{
				last_failure_ = gb_mobile_failure::connection;
				observation_.last_socket_event = "Listener accept failed";
				close_listener();
				fail(3);
			}
			// A wait command ends after about a second. Keep the listener
			// until the next poll or session teardown, not the packet reset.
			else if (++job_frames_ >= receive_limit) fail(0);
		}

		void start_connect()
		{
			if (!online_) { fail(1); return; }
			if (length_ != 6) { fail(3); return; }
			const uint16_t port = server_.port ? server_.port : uint16_t(unsigned(body_[4]) << 8 | body_[5]);
			host_lookup::address target;
			std::copy_n(server_.direct ? body_.data() : server_.address.data(), 4, target.bytes.begin());
			if (!port || !host_lookup::mobile_unicast(target)) { observation_.last_socket_event = "Invalid connection target"; last_failure_ = gb_mobile_failure::connection; fail(3); return; }
			slot_ = 0;
			while (slot_ < sockets_.size() && sockets_[slot_].socket != no_socket) ++slot_;
			if (slot_ == sockets_.size()) { fail(0); return; }
			open_connection(target, port);
		}
		void complete_connect()
		{
			observation_.last_socket_event = "connected";
			last_failure_ = gb_mobile_failure::none;
			trace_.record(trace_kind::socket_connected, slot_);
			if (command_ == 0x12)
			{
				peer_ = peer_call::outgoing;
				observation_.last_session_event = "outgoing call";
				dialed_ = true;
				reply(command_);
			}
			else reply(command_, {uint8_t(slot_)});
		}
		void open_connection(const host_lookup::address& target, uint16_t port)
		{
			auto& c = sockets_[slot_];
			c.udp = command_ == 0x25;
			c.socket = socket(AF_INET, c.udp ? SOCK_DGRAM : SOCK_STREAM, 0);
			if (c.socket == no_socket || !nonblocking(c.socket))
			{
				socket_failure(trace_reason::open_error, trace_.enabled() ? socket_error() : 0);
				fail(3); return;
			}
			trace_.record(trace_kind::socket_open, slot_, port, unsigned(c.udp));
			if (trace_.enabled() && command_ != 0x12)
			{
				const unsigned guest_port = unsigned(body_[4]) << 8 | body_[5];
				pop3_[slot_].open(!c.udp && (guest_port == 110 || guest_port == 1100 || port == 110 || port == 1100));
			}
#if defined(SO_NOSIGPIPE)
			const int enabled = 1;
			setsockopt(c.socket, SOL_SOCKET, SO_NOSIGPIPE, &enabled, sizeof(enabled));
#endif
			sockaddr_in address{};
			address.sin_family = AF_INET;
			address.sin_port = htons(port);
			std::memcpy(&address.sin_addr, target.bytes.data(), 4);
			const int result = connect(c.socket, reinterpret_cast<const sockaddr*>(&address), sizeof(address));
			if (!result)
			{
				complete_connect(); return;
			}
			const int error = socket_error();
			if (!would_wait(error)) { socket_failure(trace_reason::connect_error, error); fail(3); return; }
			trace_.record(trace_kind::socket_pending, slot_);
			work_ = work::connecting;
			job_frames_ = 0;
		}
		void poll_connect()
		{
			auto& c = sockets_[slot_];
			int error = 0;
			const int ready = connection_ready(c.socket, error);
			if (ready > 0)
			{
				complete_connect();
			}
			else if (ready < 0 || ++job_frames_ >= connect_limit)
			{
				socket_failure(ready < 0 ? trace_reason::connect_error : trace_reason::connect_timeout, error);
				fail(3);
			}
		}
		void poll_transfer()
		{
			auto& c = sockets_[slot_];
			const unsigned payload = length_ - 1;
			if (sent_ < payload)
			{
#ifdef MSG_NOSIGNAL
				constexpr int flags = MSG_NOSIGNAL;
#else
				constexpr int flags = 0;
#endif
				const auto n = send(c.socket, reinterpret_cast<const char*>(body_.data() + 1 + sent_),
					int(payload - sent_), flags);
				if (n > 0)
				{
					trace_.record(trace_kind::socket_send, slot_, unsigned(n));
					if (trace_.enabled()) pop3_[slot_].sent(trace_, slot_, body_.data() + 1 + sent_, unsigned(n));
					sent_ += unsigned(n);
				}
				else if (n == 0) { socket_failure(trace_reason::send_error); fail(0); return; }
				else if (n < 0)
				{
					const int e = socket_error();
					if (!would_wait(e)) { socket_failure(trace_reason::send_error, e); fail(0); return; }
				}
				if (sent_ < payload)
				{
					if ((c.udp && sent_) || ++job_frames_ >= connect_limit)
					{
						socket_failure(trace_reason::send_timeout);
						fail(0);
					}
					return;
				}
			}
			// A one-byte larger UDP buffer detects an oversized datagram
			// instead of silently reporting a truncated successful packet.
			std::array<uint8_t, max_body + 1> result{};
			result[0] = peer_ != peer_call::none ? body_[0] : uint8_t(slot_);
			const auto n = recv(c.socket, reinterpret_cast<char*>(result.data() + 1), int(c.udp ? max_body : max_body - 1), 0);
			if (n > 0 || (n == 0 && c.udp))
				trace_.record(trace_kind::socket_receive, slot_, unsigned(n));
			if (n > 0 && trace_.enabled()) pop3_[slot_].received(trace_, slot_, result.data() + 1, unsigned(n));
			if (c.udp && n == int(max_body))
			{
				last_failure_ = gb_mobile_failure::transfer;
				observation_.last_socket_event = "oversized_datagram";
				trace_.record(trace_kind::socket_failure, slot_, uint32_t(trace_reason::oversized_datagram));
				fail(0);
			}
			else if (n > 0 || (n == 0 && c.udp))
			{
				last_failure_ = gb_mobile_failure::none;
				reply(command_, result.data(), unsigned(n) + 1);
			}
			else if (n == 0)
			{
				close_slot(slot_, trace_reason::remote_eof);
				// ISP streams signal DATA_END; telephone calls retain their
				// call state until hangup and return an empty data response.
				if (peer_ != peer_call::none) reply(command_, {result[0]});
				else reply(0x1F, {uint8_t(slot_)});
			}
			else
			{
				const int e = socket_error();
#ifdef _WIN32
				// A datagram bigger than the protocol payload is discarded,
				// not misreported as a partial TCP stream.
				if (c.udp && e == WSAEMSGSIZE)
				{
					last_failure_ = gb_mobile_failure::transfer;
					observation_.last_socket_event = "oversized_datagram";
					trace_.record(trace_kind::socket_failure, slot_, uint32_t(trace_reason::oversized_datagram), uint32_t(e));
					fail(0); return;
				}
#endif
				if (!would_wait(e)) { socket_failure(trace_reason::receive_error, e); fail(0); }
				else if (peer_ != peer_call::none || payload || ++job_frames_ >= receive_limit)
				{
					trace_.record(trace_kind::receive_empty, slot_, unsigned(payload != 0), job_frames_);
					reply(command_, {result[0]});
				}
			}
		}

		gb_mobile_diagnostics observation_;
		bool watch_detached_console_ = false;
		gb_mobile_trace::capture trace_;
		std::array<gb_mobile_trace::pop3_observer, 2> pop3_{};
		bool reply_peer_device_ = false, reply_peer_filler_ = false, cancel_end_reply_ = false;
		gb_mobile_server server_{};
		host_lookup::request resolver_;
		bool redirect_ready_ = false;
		gb_mobile_failure last_failure_ = gb_mobile_failure::none;
		bool attached_ = false, configured_ = false, session_ = false, dialed_ = false, online_ = false;
		std::array<connection, 2> sockets_{};
		peer_call peer_ = peer_call::none;
		socket_handle listener_ = no_socket;
		gb_mobile_eeprom::image config_{};
		std::filesystem::path profile_path_;
		std::optional<gb_mobile_eeprom::image> persisted_;
		bool dirty_ = false;
		phase phase_ = phase::magic1, wire_phase_ = phase::magic1;
		work work_ = work::command;
		std::array<uint8_t, 4> header_{};
		std::array<uint8_t, max_body> body_{};
		std::array<uint8_t, max_body + 10> reply_{};
		unsigned header_pos_ = 0, body_pos_ = 0, length_ = 0, reply_pos_ = 0, reply_size_ = 0, retries_ = 0;
		uint16_t checksum_ = 0, supplied_ = 0;
		uint8_t command_ = 0, ack_ = 0, input_ = 0, output_ = 0;
		bool wire_active_ = false;
		unsigned wire_bits_ = 0, idle_frames_ = 0, job_frames_ = 0, sent_ = 0, slot_ = 0;
	} mobile;
}

bool gb_mobile_parse_server(const std::string& value, gb_mobile_server& server)
{
	gb_mobile_server next;
	next.address = {127,0,0,1}; // virtual DNS placeholder until a name resolves
	if (value == "p2p://")
	{
		next.p2p = next.p2p_only = true;
		server = std::move(next);
		return true;
	}
	if (value == "direct://" || value == "p2p+direct://")
	{
		next.direct = true;
		next.p2p = value == "p2p+direct://";
		server = std::move(next);
		return true;
	}
	next.p2p = value.starts_with("p2p://");
	const std::string target = next.p2p ? value.substr(6) : value;
	options::endpoint endpoint;
	const bool port_given = target.find(':') != std::string::npos;
	if (!options::parse_endpoint((port_given ? target : target + ":1").c_str(), endpoint)) return false;
	next.port = port_given ? endpoint.port : 0;
	host_lookup::address addr;
	if (host_lookup::numeric(endpoint.address, addr))
	{
		if (!host_lookup::mobile_unicast(addr)) return false;
		std::copy_n(addr.bytes.begin(), 4, next.address.begin());
	}
	else next.hostname = endpoint.address;
	server = std::move(next);
	return true;
}

gb_mobile_info gb_mobile_get_info() { return mobile.info(); }
gb_mobile_diagnostics gb_mobile_get_diagnostics() { return mobile.diagnostics(); }
bool gb_mobile_attached() { return mobile.attached(); }
std::string gb_mobile_endpoint() { return mobile.endpoint(); }
namespace
{
	void bind_mobile_serial()
	{
		serial_set_console_output(false);
		if (mobile.tracing()) serial_set_console_observer([] { mobile.console_output(); });
		serial_set_control_callback([](uint8_t control, uint8_t, void*) { mobile.control(control); });
		serial_set_exchange_callback([](bool outgoing, void*) { return mobile.exchange_bit(outgoing); });
	}
}

bool gb_mobile_attach(const gb_mobile_server& server)
{
	if (!mobile.attach(server)) return false;
	bind_mobile_serial();
	return true;
}

void gb_mobile_detach()
{
	if (!mobile.attached()) return;
	serial_set_control_callback(nullptr);
	serial_set_exchange_callback(nullptr);
	// The opt-in observer stays armed for the first detached console byte.
	serial_set_console_output(true);
	mobile.detach();
}
void gb_mobile_reset_guest()
{
	if (!mobile.attached()) return;
	mobile.reset_guest();
	bind_mobile_serial();
	mobile.serial_rebind();
}
void gb_mobile_frame() { mobile.frame(); }

bool gb_mobile_open_profile(const std::filesystem::path& path, std::string& error) { return mobile.open_profile(path, error); }
gb_mobile_profile gb_mobile_get_profile() { return mobile.profile(); }
bool gb_mobile_set_profile(const gb_mobile_profile& profile, bool reset, std::string& error)
{
	return mobile.set_profile(profile, reset, error);
}
bool gb_mobile_flush_profile(std::string& error) { return mobile.flush_profile(error); }

bool gb_mobile_open_trace(const std::filesystem::path& path, std::string& error) { return mobile.open_trace(path, error); }
bool gb_mobile_finish_trace(std::string& error)
{
	if (!mobile.attached()) serial_set_console_observer(nullptr);
	return mobile.finish_trace(error);
}
