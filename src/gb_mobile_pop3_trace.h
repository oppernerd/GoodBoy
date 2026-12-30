#pragma once

#include "gb_mobile_trace.h"
#include <array>
#include <limits>
#include <string_view>

namespace gb_mobile_trace
{
	// An entirely passive observer of successful TCP sends/receives on
	// POP3 ports. No bytes are stored: only allowlist matches, counters
	// and line-ending states. It never feeds back into the adapter.
	class pop3_observer
	{
		struct pending
		{
			pop3_verb verb = pop3_verb::unknown;
			bool multiline = false;
		};
		static constexpr unsigned first_verb = unsigned(pop3_verb::user);
		static constexpr unsigned last_verb = unsigned(pop3_verb::stls);
		static constexpr uint32_t all_verbs = (1u << (last_verb + 1)) - (1u << first_verb);

	public:
		void open(bool pop3)
		{
			*this = {};
			active_ = pop3;
			if (active_) queue_[count_++] = {pop3_verb::greeting, false};
		}

		void close(capture& trace, unsigned slot)
		{
			if (active_ && count_)
				trace.record(kind::pop3_incomplete, slot, uint32_t(front().verb), multiline_bytes_);
			open(false);
		}

		void sent(capture& trace, unsigned slot, const uint8_t* data, unsigned size)
		{
			if (!active_) return;
			for (unsigned i = 0; i < size && active_; ++i)
			{
				const auto b = data[i];
				if (b == '\n')
				{
					if (word_pos_)
					{
						const auto verb = command();
						const bool multiline = verb == pop3_verb::top || verb == pop3_verb::retr ||
							verb == pop3_verb::capa || ((verb == pop3_verb::list || verb == pop3_verb::uidl) && !arguments_);
						trace.record(kind::pop3_command, slot, uint32_t(verb), unsigned(multiline));
						// AUTH continuation and TLS records are not command lines.
						if (verb == pop3_verb::auth || verb == pop3_verb::stls)
							stop(trace, slot, 3);
						else if (count_ == queue_.size()) stop(trace, slot, 1);
						else
						{
							queue_[(head_ + count_) % queue_.size()] = {verb, multiline};
							++count_;
						}
					}
					word_pos_ = 0;
					word_done_ = arguments_ = false;
					command_matches_ = all_verbs;
				}
				else if (separator(b)) word_done_ = true;
				else if (word_done_) arguments_ = true;
				else
				{
					const auto upper = b >= 'a' && b <= 'z' ? uint8_t(b - 'a' + 'A') : b;
					for (unsigned v = first_verb; v <= last_verb; ++v)
					{
						if (!(command_matches_ & (1u << v))) continue;
						const std::string_view name = pop3_name(pop3_verb(v));
						if (word_pos_ >= name.size() || upper != uint8_t(name[word_pos_]))
							command_matches_ &= ~(1u << v);
					}
					if (word_pos_ < 8) ++word_pos_;
				}
			}
		}

		void received(capture& trace, unsigned slot, const uint8_t* data, unsigned size)
		{
			if (!active_) return;
			bool progress = false;
			for (unsigned i = 0; i < size && active_; ++i)
			{
				const auto b = data[i];
				if (!count_) { stop(trace, slot, 2); break; }
				if (multiline_)
				{
					if (multiline_bytes_ < (std::numeric_limits<uint32_t>::max)()) ++multiline_bytes_;
					progress = true;
					if (b == '\n')
					{
						if (dot_ == 1 || dot_ == 2)
						{
							trace.record(kind::pop3_progress, slot, uint32_t(front().verb), multiline_bytes_);
							trace.record(kind::pop3_multiline_end, slot, uint32_t(front().verb),
								unsigned(dot_ != 2 || !boundary_crlf_ || !multiline_crlf_));
							pop();
							progress = false;
						}
						boundary_crlf_ = last_cr_;
						multiline_crlf_ = multiline_crlf_ && last_cr_;
						dot_ = 0;
					}
					else if (dot_ == 0 && b == '.') dot_ = 1;
					else if (dot_ == 1 && b == '\r') dot_ = 2;
					else dot_ = 3;
				}
				else if (b == '\n')
				{
					const unsigned result = (status_matches_ & 1) && status_pos_ == 3 ? 1 :
						(status_matches_ & 2) && status_pos_ == 4 ? 2 : 0;
					trace.record(kind::pop3_status, slot, uint32_t(front().verb),
						result | (last_cr_ ? 4u : 0u));
					if (!result) stop(trace, slot, 2);
					else if (result == 1 && front().multiline)
					{
						multiline_ = true;
						multiline_crlf_ = boundary_crlf_ = last_cr_;
					}
					else pop();
					status_matches_ = 3;
					status_pos_ = 0;
					status_done_ = false;
				}
				else if (!status_done_)
				{
					if (separator(b)) status_done_ = true;
					else
					{
						constexpr std::string_view ok = "+OK", error = "-ERR";
						if (status_pos_ >= ok.size() || b != uint8_t(ok[status_pos_])) status_matches_ &= ~1u;
						if (status_pos_ >= error.size() || b != uint8_t(error[status_pos_])) status_matches_ &= ~2u;
						if (status_pos_ < 8) ++status_pos_;
					}
				}
				last_cr_ = b == '\r';
			}
			if (active_ && progress)
				trace.record(kind::pop3_progress, slot, uint32_t(front().verb), multiline_bytes_);
		}

	private:
		static bool separator(uint8_t b) { return b == ' ' || b == '\t' || b == '\r'; }
		pop3_verb command() const
		{
			for (unsigned v = first_verb; v <= last_verb; ++v)
				if ((command_matches_ & (1u << v)) && std::string_view(pop3_name(pop3_verb(v))).size() == word_pos_)
					return pop3_verb(v);
			return pop3_verb::unknown;
		}
		const pending& front() const { return queue_[head_]; }
		void pop()
		{
			head_ = (head_ + 1) % queue_.size();
			--count_;
			multiline_ = false;
			multiline_bytes_ = dot_ = 0;
		}
		void stop(capture& trace, unsigned slot, unsigned why)
		{
			trace.record(kind::pop3_observer_stop, slot, why);
			open(false);
		}

		std::array<pending, 16> queue_{};
		unsigned head_ = 0, count_ = 0;
		uint32_t command_matches_ = all_verbs, multiline_bytes_ = 0;
		unsigned word_pos_ = 0, status_matches_ = 3, status_pos_ = 0, dot_ = 0;
		bool active_ = false, multiline_ = false, word_done_ = false, arguments_ = false;
		bool status_done_ = false, last_cr_ = false, boundary_crlf_ = false, multiline_crlf_ = true;
	};
}
