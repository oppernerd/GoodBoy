#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <new>
#include <string>
#include <utility>

namespace gb_mobile_trace
{
	// Temporary diagnostics. Events are deliberately limited to protocol
	// metadata: never pass payloads, checksums, addresses or credentials.
	enum class kind
	{
		attach, detach, reset, idle_timeout, header_rejected, header_reserved_ignored,
		request, request_discarded, execute, response, protocol_error, reply_retry, reply_done,
		socket_open, socket_pending, socket_connected, socket_close,
		socket_send, socket_receive, receive_empty, socket_failure,
		reply_ack, serial_console_output, pop3_command, pop3_status,
		pop3_progress, pop3_multiline_end, pop3_incomplete, pop3_observer_stop,
		dns_start, dns_result, serial_rebind
	};

	// Only fixed, allowlisted command names and classifications are exposed.
	enum class pop3_verb : uint32_t
	{
		unknown, greeting, user, pass, apop, stat, list, uidl, top, retr,
		dele, noop, rset, quit, capa, auth, stls
	};
	inline const char* pop3_name(pop3_verb verb)
	{
		switch (verb)
		{
		case pop3_verb::greeting: return "GREETING";
		case pop3_verb::user: return "USER";
		case pop3_verb::pass: return "PASS";
		case pop3_verb::apop: return "APOP";
		case pop3_verb::stat: return "STAT";
		case pop3_verb::list: return "LIST";
		case pop3_verb::uidl: return "UIDL";
		case pop3_verb::top: return "TOP";
		case pop3_verb::retr: return "RETR";
		case pop3_verb::dele: return "DELE";
		case pop3_verb::noop: return "NOOP";
		case pop3_verb::rset: return "RSET";
		case pop3_verb::quit: return "QUIT";
		case pop3_verb::capa: return "CAPA";
		case pop3_verb::auth: return "AUTH";
		case pop3_verb::stls: return "STLS";
		default: return "UNKNOWN";
		}
	}

	enum class reply_ack_class : uint32_t { accepted, checksum_error, rejected, other };
	inline reply_ack_class classify_ack(uint8_t byte)
	{
		return byte == 0 ? reply_ack_class::accepted : byte == 0xF1 ? reply_ack_class::checksum_error :
			byte == 0xF0 ? reply_ack_class::rejected : reply_ack_class::other;
	}
	inline const char* ack_name(reply_ack_class ack)
	{
		switch (ack)
		{
		case reply_ack_class::accepted: return "accepted";
		case reply_ack_class::checksum_error: return "checksum_error";
		case reply_ack_class::rejected: return "rejected";
		default: return "other";
		}
	}

	enum class reason : uint32_t
	{
		attach, detach, guest_reset, inactivity, end, reset, hangup,
		logout, guest_close, open_error, connect_error, connect_timeout,
		send_error, send_timeout, receive_error, remote_eof, oversized_datagram
	};

	inline const char* reason_name(reason value)
	{
		switch (value)
		{
		case reason::attach: return "attach";
		case reason::detach: return "detach";
		case reason::guest_reset: return "guest_reset";
		case reason::inactivity: return "inactivity";
		case reason::end: return "end";
		case reason::reset: return "reset";
		case reason::hangup: return "hangup";
		case reason::logout: return "logout";
		case reason::guest_close: return "guest_close";
		case reason::open_error: return "open_error";
		case reason::connect_error: return "connect_error";
		case reason::connect_timeout: return "connect_timeout";
		case reason::send_error: return "send_error";
		case reason::send_timeout: return "send_timeout";
		case reason::receive_error: return "receive_error";
		case reason::remote_eof: return "remote_eof";
		case reason::oversized_datagram: return "oversized_datagram";
		}
		return "unknown";
	}

	class capture
	{
		struct event
		{
			uint64_t sequence, frame;
			kind type;
			uint32_t a, b, c;
		};
		static constexpr std::size_t capacity = 32768;

	public:
		// Startup only. Refuse an existing path (including a dangling
		// symlink). Choose a fresh filename in a private directory.
		bool open(const std::filesystem::path& path, std::string& error)
		{
			error.clear();
			if (events_) { error = "Mobile Adapter trace already open."; return false; }
			if (path.empty()) return true;
			std::error_code ec;
			const auto status = std::filesystem::symlink_status(path, ec);
			if (status.type() != std::filesystem::file_type::not_found ||
				(ec && ec != std::errc::no_such_file_or_directory))
			{
				error = "Mobile Adapter trace needs a new, unused output filename.";
				return false;
			}
			std::unique_ptr<event[]> storage(new (std::nothrow) event[capacity]);
			if (!storage) { error = "Cannot allocate Mobile Adapter trace buffer."; return false; }
			file_.clear();
			file_.open(path, std::ios::out | std::ios::binary);
			if (!file_) { error = "Cannot open Mobile Adapter trace output."; return false; }
			events_ = std::move(storage);
			sequence_ = frame_ = 0;
			return true;
		}
		bool enabled() const noexcept { return bool(events_); }
		void frame() noexcept { if (events_) ++frame_; }
		void record(kind type, uint32_t a = 0, uint32_t b = 0, uint32_t c = 0) noexcept
		{
			if (!events_) return;
			events_[std::size_t(sequence_ % capacity)] = {sequence_ + 1, frame_, type, a, b, c};
			++sequence_;
		}

		// Called once after the worker's core/link shutdown. No files,
		// allocation, formatting, locks or wall-clock samples in record().
		bool finish(std::string& error)
		{
			error.clear();
			if (!events_) return true;
			const uint64_t dropped = sequence_ > capacity ? sequence_ - capacity : 0;
			file_ << "GoodBoy Mobile Adapter diagnostic trace v2\n"
				"Metadata only; frame = completed attached guest frames (across attachments).\n"
				<< "events=" << sequence_ << " dropped=" << dropped << '\n';
			for (uint64_t i = dropped; i < sequence_; ++i)
				write(events_[std::size_t(i % capacity)]);
			file_.close();
			const bool ok = bool(file_);
			events_.reset();
			if (!ok) error = "Cannot finish Mobile Adapter trace output.";
			return ok;
		}

	private:
		void write(const event& e)
		{
			file_ << "seq=" << e.sequence << " frame=" << e.frame << ' ';
			switch (e.type)
			{
			case kind::attach: file_ << "ATTACH port_override=" << e.a; if (e.b) file_ << " mode=direct"; break;
			case kind::detach: file_ << "DETACH"; break;
			case kind::reset: file_ << "RESET reason=" << reason_name(reason(e.a)); break;
			case kind::idle_timeout: file_ << "IDLE_TIMEOUT idle_frames=" << e.a << " phase=" << e.b; break;
			case kind::header_rejected:
				file_ << "HEADER_REJECTED reason=length_out_of_range cmd=0x" << std::hex << e.a
					<< std::dec << " declared_size=" << e.b << " reserved_nonzero=" << e.c; break;
			case kind::header_reserved_ignored:
				file_ << "HEADER_RESERVED_IGNORED cmd=0x" << std::hex << e.a << std::dec << " size=" << e.b; break;
			case kind::request:
				file_ << "REQUEST cmd=0x" << std::hex << e.a << " ack=0x" << e.c << std::dec << " size=" << e.b; break;
			case kind::request_discarded: file_ << "REQUEST_DISCARDED peer_ack_zero=" << e.a; break;
			case kind::execute:
				file_ << "EXECUTE cmd=0x" << std::hex << e.a << std::dec << " size=" << e.b; break;
			case kind::response:
				file_ << "RESPONSE cmd=0x" << std::hex << e.a << std::dec << " size=" << e.b; break;
			case kind::protocol_error:
				file_ << "PROTOCOL_ERROR cmd=0x" << std::hex << e.a << " code=0x" << e.b << std::dec; break;
			case kind::reply_retry: file_ << "REPLY_RETRY attempt=" << e.a; break;
			case kind::reply_done: file_ << "REPLY_DONE checksum_retries_exhausted=" << e.a; break;
			case kind::socket_open:
				file_ << "SOCKET_OPEN slot=" << e.a << " port=" << e.b << " transport=" << (e.c ? "UDP" : "TCP"); break;
			case kind::socket_pending: file_ << "SOCKET_PENDING slot=" << e.a; break;
			case kind::socket_connected: file_ << "SOCKET_CONNECTED slot=" << e.a; break;
			case kind::socket_close:
				file_ << "SOCKET_CLOSE slot=" << e.a << " reason=" << reason_name(reason(e.b)); break;
			case kind::socket_send: file_ << "SOCKET_SEND slot=" << e.a << " bytes=" << e.b; break;
			case kind::socket_receive: file_ << "SOCKET_RECEIVE slot=" << e.a << " bytes=" << e.b; break;
			case kind::receive_empty:
				file_ << "RECEIVE_EMPTY slot=" << e.a << " after_send=" << e.b << " waited_frames=" << e.c; break;
			case kind::reply_ack:
				file_ << "REPLY_ACK cmd=0x" << std::hex << e.a << std::dec
					<< " result=" << ack_name(reply_ack_class(e.b)) << " peer_device_expected=" << e.c; break;
			case kind::serial_console_output: file_ << "SERIAL_CONSOLE_OUTPUT while_attached=" << e.a; break;
			case kind::pop3_command:
				file_ << "POP3_COMMAND slot=" << e.a << " command=" << pop3_name(pop3_verb(e.b))
					<< " multiline_expected=" << e.c; break;
			case kind::pop3_status:
				file_ << "POP3_STATUS slot=" << e.a << " command=" << pop3_name(pop3_verb(e.b))
					<< " result=" << ((e.c & 3) == 1 ? "ok" : (e.c & 3) == 2 ? "error" : "other")
					<< " ending=" << ((e.c & 4) ? "crlf" : "lf_only"); break;
			case kind::pop3_progress:
				file_ << "POP3_PROGRESS slot=" << e.a << " command=" << pop3_name(pop3_verb(e.b))
					<< " multiline_bytes=" << e.c; break;
			case kind::pop3_multiline_end:
				file_ << "POP3_MULTILINE_END slot=" << e.a << " command=" << pop3_name(pop3_verb(e.b))
					<< " ending=" << (e.c == 0 ? "crlf" : "non_crlf"); break;
			case kind::pop3_incomplete:
				file_ << "POP3_INCOMPLETE slot=" << e.a << " command=" << pop3_name(pop3_verb(e.b))
					<< " multiline_bytes=" << e.c; break;
			case kind::pop3_observer_stop:
				file_ << "POP3_OBSERVER_STOP slot=" << e.a << " reason="
					<< (e.b == 1 ? "queue_full" : e.b == 2 ? "non_pop3_status" : "auth_or_tls"); break;
			case kind::dns_start: file_ << "DNS_START mode=" << (e.a ? "direct" : "redirect"); break;
			case kind::dns_result: file_ << "DNS_RESULT outcome=" << (e.a == 0 ? "success" : e.a == 1 ? "failed" : e.a == 2 ? "timeout" : "cancelled"); break;
			case kind::serial_rebind: file_ << "SERIAL_REBIND while_attached=1"; break;
			case kind::socket_failure:
				file_ << "SOCKET_FAILURE slot=" << e.a << " reason=" << reason_name(reason(e.b)) << " os_error=" << e.c; break;
			}
			file_ << '\n';
		}

		std::unique_ptr<event[]> events_;
		std::ofstream file_;
		uint64_t sequence_ = 0, frame_ = 0;
	};
}
