#include "gb_mobile.h"
#include "options.h"
#include "serial.h"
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
	constexpr unsigned max_body = 254, idle_limit = 180, connect_limit = 120, receive_limit = 60;
	constexpr uint8_t idle_byte = 0xD2, adapter_id = 0x88;
	enum class phase { magic1, magic2, header, body, checksum_hi, checksum_lo,
		device, acknowledge, working, reply };
	enum class work { command, connecting, transfer };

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
	int connection_ready(socket_handle s)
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
		if (result < 0) return would_wait(socket_error()) ? 0 : -1;
		if (!result) return 0;
		int error = 0;
#ifdef _WIN32
		int length = sizeof(error);
		if (getsockopt(s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&error), &length) != 0) return -1;
#else
		socklen_t length = sizeof(error);
		if (getsockopt(s, SOL_SOCKET, SO_ERROR, &error, &length) != 0) return -1;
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
			return {attached_, session_, dialed_, online_, count};
		}
		bool attached() const { return attached_; }
		std::string endpoint() const
		{
			if (!attached_) return {};
			std::string result;
			for (uint8_t octet : server_.address)
			{
				if (!result.empty()) result += '.';
				result += std::to_string(octet);
			}
			if (server_.port) result += ":" + std::to_string(server_.port);
			return result;
		}

		bool attach(const gb_mobile_server& server)
		{
			if (attached_) return false;
#ifdef _WIN32
			WSADATA data{};
			if (WSAStartup(MAKEWORD(2, 2), &data) != 0) return false;
#endif
			server_ = server;
			if (!configured_) init_config();
			reset_guest();
			attached_ = true;
			return true;
		}

		void detach()
		{
			if (!attached_) return;
			reset_guest();
			attached_ = false;
#ifdef _WIN32
			WSACleanup();
#endif
		}

		void reset_guest()
		{
			close_connections();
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
			if (idle_frames_ < idle_limit && ++idle_frames_ == idle_limit)
			{
				reset_guest();
				idle_frames_ = idle_limit;
				return;
			}
			if (phase_ != phase::working) return;
			switch (work_)
			{
			case work::command: execute(); break;
			case work::connecting: poll_connect(); break;
			case work::transfer: poll_transfer(); break;
			}
		}

	private:
		void init_config()
		{
			// Synthetic, non-billable local adapter profile. No actual
			// ISP credentials or original service addresses are used.
			config_.fill(0);
			config_[0] = 'M'; config_[1] = 'A'; config_[2] = 0x81;
			std::copy(server_.address.begin(), server_.address.end(), config_.begin() + 4);
			std::copy(server_.address.begin(), server_.address.end(), config_.begin() + 8);
			auto field = [&](size_t offset, std::string_view value)
			{
				std::copy(value.begin(), value.end(), config_.begin() + offset);
			};
			field(0x0C, "g000000000");
			field(0x2C, "goodboy@local.invalid");
			field(0x4A, "mail.local.invalid");
			field(0x5E, "pop.local.invalid");
			for (unsigned offset : {0x76u, 0x8Eu, 0xA6u})
				std::fill_n(config_.begin() + offset, 8, uint8_t(0xFF));
			config_[0x76] = 0xA9; config_[0x77] = 0x67; config_[0x78] = 0x7F;
			field(0x7E, "DION PDC/CDMAONE");
			uint16_t sum = 0;
			for (unsigned i = 0; i < 0xBE; ++i) sum = uint16_t(sum + config_[i]);
			config_[0xBE] = uint8_t(sum >> 8); config_[0xBF] = uint8_t(sum);
			configured_ = true;
		}

		void close_connections()
		{
			for (auto& c : sockets_) c.close();
		}
		void reset_packet()
		{
			phase_ = phase::magic1;
			header_pos_ = body_pos_ = length_ = checksum_ = supplied_ = 0;
			ack_ = 0xF0;
			reply_pos_ = reply_size_ = retries_ = 0;
			work_ = work::command;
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
					length_ = header_[3];
					if (header_[1] || header_[2] || length_ > max_body) { reset_packet(); break; }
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
				phase_ = phase::acknowledge;
				break;
			case phase::acknowledge:
				if (known_command() && supplied_ == checksum_ && ack_ == uint8_t(command_ ^ 0x80) &&
					byte == 0 && command_ != 0x0F)
				{
					phase_ = phase::working;
					work_ = work::command;
					job_frames_ = 0;
				}
				else reset_packet();
				break;
			case phase::working: break;
			case phase::reply:
				if (++reply_pos_ == reply_size_)
				{
					// Only the already constructed response is retried:
					// never repeat writes or side effects on bad ACKs.
					if (byte == 0xF1 && retries_++ < 3) reply_pos_ = 0;
					else reset_packet();
				}
				break;
			}
		}

		void reply(uint8_t command, const uint8_t* data, unsigned size)
		{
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
		void fail(uint8_t code) { reply(0x6E, {command_, code}); }

		void execute()
		{
			if (!session_ && command_ != 0x10) { fail(1); return; }
			switch (command_)
			{
			case 0x10:
				if (session_) { fail(1); break; }
				if (length_ != 8 || std::memcmp(body_.data(), "NINTENDO", 8) != 0) { fail(2); break; }
				session_ = true;
				reply(command_, body_.data(), length_);
				break;
			case 0x11: case 0x16:
				if (length_) { fail(2); break; }
				close_connections();
				dialed_ = online_ = false;
				session_ = command_ == 0x16;
				reply(command_);
				break;
			case 0x12:
			{
				if (dialed_) { fail(1); break; }
				if (length_ < 2 || length_ > 33 || (body_[0] != 0 && body_[0] != 16)) { fail(2); break; }
				std::array<char, 32> digits{};
				unsigned count = 0;
				for (unsigned i = 1; i < length_; ++i)
				{
					const auto c = body_[i];
					if ((c >= '0' && c <= '9') || c == '#' || c == '*') digits[count++] = char(c);
				}
				const std::string_view number(digits.data(), count);
				// Only simulated service calls, no direct telephone/P2P.
				if (number != "#9677" && number != "#9477") { fail(3); break; }
				dialed_ = true;
				reply(command_);
				break;
			}
			case 0x13:
				if (length_) { fail(2); break; }
				if (!dialed_) { fail(1); break; }
				close_connections();
				dialed_ = online_ = false;
				reply(command_);
				break;
			case 0x14: fail(dialed_ ? 1 : 0); break;
			case 0x17:
				if (length_) { fail(2); break; }
				reply(command_, {uint8_t(dialed_ ? 4 : 0), 0x4D, 0});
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
				if (!length_ || length_ > 129 || unsigned(body_[0]) + length_ - 1 > config_.size())
				{ fail(2); break; }
				std::copy_n(body_.begin() + 1, length_ - 1, config_.begin() + body_[0]);
				reply(command_, {body_[0], uint8_t(length_ - 1)});
				break;
			case 0x21:
			{
				if (!dialed_) { fail(1); break; }
				const unsigned login = length_ ? body_[0] : 255;
				if (login > 32 || login + 1 >= length_) { fail(2); break; }
				const unsigned password = body_[login + 1];
				if (password > 32 || login + password + 10 != length_) { fail(2); break; }
				// A virtual local PPP connection; never forward credentials
				// or query the DNS servers supplied by the cartridge.
				std::array<uint8_t, 12> result{127, 0, 0, 1};
				std::copy(server_.address.begin(), server_.address.end(), result.begin() + 4);
				std::copy(server_.address.begin(), server_.address.end(), result.begin() + 8);
				online_ = true;
				reply(command_, result.data(), unsigned(result.size()));
				break;
			}
			case 0x22:
				if (!online_) { fail(dialed_ ? 0 : 1); break; }
				close_connections();
				online_ = false;
				reply(command_);
				break;
			case 0x28:
				if (!online_) { fail(1); break; }
				if (!length_ || !body_[0]) { fail(2); break; }
				// Deliberate one-server DNS redirection; no host lookup.
				reply(command_, server_.address.data(), 4);
				break;
			case 0x23: case 0x25: start_connect(); break;
			case 0x24: case 0x26:
				if (!online_) { fail(1); break; }
				if (length_ != 1 || body_[0] >= sockets_.size() ||
					sockets_[body_[0]].socket == no_socket || sockets_[body_[0]].udp != (command_ == 0x26))
				{ fail(0); break; }
				sockets_[body_[0]].close();
				reply(command_, {body_[0]});
				break;
			case 0x15:
				if (!online_) { fail(dialed_ ? 0 : 1); break; }
				if (!length_ || body_[0] >= sockets_.size() || sockets_[body_[0]].socket == no_socket)
				{ fail(0); break; }
				slot_ = body_[0];
				sent_ = 0; job_frames_ = 0;
				work_ = work::transfer;
				poll_transfer();
				break;
			default: fail(2); break;
			}
		}

		void start_connect()
		{
			if (!online_) { fail(1); return; }
			if (length_ != 6) { fail(3); return; }
			const uint16_t port = server_.port ? server_.port : uint16_t(unsigned(body_[4]) << 8 | body_[5]);
			if (!port) { fail(3); return; }
			slot_ = 0;
			while (slot_ < sockets_.size() && sockets_[slot_].socket != no_socket) ++slot_;
			if (slot_ == sockets_.size()) { fail(0); return; }
			auto& c = sockets_[slot_];
			c.udp = command_ == 0x25;
			c.socket = socket(AF_INET, c.udp ? SOCK_DGRAM : SOCK_STREAM, 0);
			if (c.socket == no_socket || !nonblocking(c.socket)) { c.close(); fail(3); return; }
#if defined(SO_NOSIGPIPE)
			const int enabled = 1;
			setsockopt(c.socket, SOL_SOCKET, SO_NOSIGPIPE, &enabled, sizeof(enabled));
#endif
			sockaddr_in address{};
			address.sin_family = AF_INET;
			address.sin_port = htons(port);
			std::memcpy(&address.sin_addr, server_.address.data(), 4);
			const int result = connect(c.socket, reinterpret_cast<const sockaddr*>(&address), sizeof(address));
			if (!result) { reply(command_, {uint8_t(slot_)}); return; }
			if (!would_wait(socket_error())) { c.close(); fail(3); return; }
			work_ = work::connecting;
			job_frames_ = 0;
		}
		void poll_connect()
		{
			auto& c = sockets_[slot_];
			const int ready = connection_ready(c.socket);
			if (ready > 0) reply(command_, {uint8_t(slot_)});
			else if (ready < 0 || ++job_frames_ >= connect_limit) { c.close(); fail(3); }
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
				if (n > 0) sent_ += unsigned(n);
				else if (n < 0 && !would_wait(socket_error())) { c.close(); fail(0); return; }
				if (sent_ < payload)
				{
					if ((c.udp && sent_) || ++job_frames_ >= connect_limit) { c.close(); fail(0); }
					return;
				}
			}
			// A one-byte larger UDP buffer detects an oversized datagram
			// instead of silently reporting a truncated successful packet.
			std::array<uint8_t, max_body + 1> result{};
			result[0] = uint8_t(slot_);
			const auto n = recv(c.socket, reinterpret_cast<char*>(result.data() + 1), int(c.udp ? max_body : max_body - 1), 0);
			if (c.udp && n == int(max_body)) fail(0);
			else if (n > 0 || (n == 0 && c.udp))
				reply(command_, result.data(), unsigned(n) + 1);
			else if (n == 0)
			{
				c.close();
				reply(0x1F);
			}
			else
			{
				const int e = socket_error();
#ifdef _WIN32
				// A datagram bigger than the protocol payload is discarded,
				// not misreported as a partial TCP stream.
				if (c.udp && e == WSAEMSGSIZE) { fail(0); return; }
#endif
				if (!would_wait(e)) { c.close(); fail(0); }
				else if (payload || ++job_frames_ >= receive_limit) reply(command_, {uint8_t(slot_)});
			}
		}

		gb_mobile_server server_{};
		bool attached_ = false, configured_ = false, session_ = false, dialed_ = false, online_ = false;
		std::array<connection, 2> sockets_{};
		std::array<uint8_t, 256> config_{};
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
	options::endpoint endpoint;
	const bool port_given = value.find(':') != std::string::npos;
	if (!options::parse_endpoint((port_given ? value : value + ":1").c_str(), endpoint)) return false;
	gb_mobile_server next;
	next.port = port_given ? endpoint.port : 0;
	unsigned index = 0, octet = 0;
	for (char c : endpoint.address)
	{
		if (c == '.') { next.address[index++] = uint8_t(octet); octet = 0; }
		else octet = octet * 10 + unsigned(c - '0');
	}
	next.address[3] = uint8_t(octet);
	if (next.address[0] == 0 || next.address[0] >= 224) return false;
	server = next;
	return true;
}

gb_mobile_info gb_mobile_get_info() { return mobile.info(); }
bool gb_mobile_attached() { return mobile.attached(); }
std::string gb_mobile_endpoint() { return mobile.endpoint(); }
bool gb_mobile_attach(const gb_mobile_server& server)
{
	if (!mobile.attach(server)) return false;
	serial_set_console_output(false);
	serial_set_control_callback([](uint8_t control, uint8_t, void*) { mobile.control(control); });
	serial_set_exchange_callback([](bool outgoing, void*) { return mobile.exchange_bit(outgoing); });
	return true;
}
void gb_mobile_detach()
{
	if (!mobile.attached()) return;
	serial_set_control_callback(nullptr);
	serial_set_exchange_callback(nullptr);
	serial_set_console_output(true);
	mobile.detach();
}
void gb_mobile_reset_guest() { if (mobile.attached()) mobile.reset_guest(); }
void gb_mobile_frame() { mobile.frame(); }
