#include "gb_printer.h"
#include <algorithm>
#include <utility>
#include "host_pacing.h"
#include "hardware_model.h"

// Packet and RLE format: Nintendo Game Boy Programming Manual, ch. 9;
// GBDevWiki Gameboy Printer. The protocol is byte-oriented, but the
// endpoint consumes only the bits actually shifted by serial.cpp.
namespace
{
	// Link-capable models share the standard physical dot rate, even
	// in CGB double speed. Nintendo's ch. 9 specifies 5 ms/117 ms
	// maximum byte/packet gaps; firmware research reports 5.12/125 ms
	// timeout thresholds (SameBoy issue #799). No host sleeps or per-dot
	// printer polling. The 125 ms value is firmware-derived; reported
	// physical units have also exhibited longer idle timeouts.
	constexpr uint64_t dots_us(uint64_t us)
	{
		return (us * standard_clock_hz + 999999) / 1000000;
	}
	constexpr uint64_t packet_timeout = dots_us(5120);
	constexpr uint64_t idle_timeout = dots_us(125000);
	// Approximate motor duration from reported first/subsequent bands
	// and margin-feed timings, not a thermal or motor simulation.
	constexpr uint64_t first_band_us = 830000, next_band_us = 1200000, margin_us = 160000;
}

void gb_printer::reset_packet()
{
	phase_ = phase::magic1;
	command_ = compression_ = reply_status_ = 0;
	length_ = checksum_ = supplied_checksum_ = 0;
	received_ = 0;
}

void gb_printer::reset_buffer()
{
	image_size_ = 0;
	ended_ = printed_ = false;
	print_deadline_ = copies_ = 0;
	feed_only_ = false;
	pending_.reset();
	join_pending_ = pending_continues_ = false;
}

void gb_printer::reset_session(std::string rom_path)
{
	rom_path_ = std::move(rom_path);
	observation_ = {};
	reset_packet();
	reset_buffer();
	wire_started_ = prior_continues_ = false;
	wire_bits_ = 0;
	frame_base_ = now_ = last_edge_ = idle_since_ = recover_at_ = 0;
	activity_ = false;
	input_ = output_ = errors_ = 0;
}

void gb_printer::clear_paper()
{
	paper_.reset();
	prior_continues_ = false;
	join_pending_ = false;
}

uint8_t gb_printer::status() const
{
	return errors_ | (busy() ? uint8_t(image_full | printing) :
		printed_ ? image_full : uint8_t((image_size_ || ended_ ? unprocessed : 0) |
		(image_size_ + max_packet > max_image ? image_full : 0)));
}

gb_printer_diagnostics gb_printer::diagnostics() const
{
	auto result = observation_;
	result.dots = now_;
	result.buffered_bytes = image_size_;
	if (recover_at_) result.phase = "Packet recovery";
	else if (busy()) result.phase = "Printing / feeding";
	else if (phase_ == phase::alive || phase_ == phase::status) result.phase = "Reply pending";
	else if (phase_ != phase::magic1) result.phase = "Receiving packet";
	else if (printed_) result.phase = "Print complete";
	return result;
}

void gb_printer::control(uint8_t sc, uint32_t dots)
{
	settle(dots);
	if ((sc & 0x81) == 0x81) wire_started_ = true;
}

bool gb_printer::exchange_bit(bool outgoing, uint32_t dots)
{
	settle(dots);
	if (!wire_started_) return true;
	activity_ = true;
	idle_since_ = last_edge_ = now_;
	// A stalled partial packet puts the peripheral in high-output
	// recovery. Further clock edges restart the quiet recovery gap.
	if (recover_at_)
	{
		recover_at_ = now_ + packet_timeout;
		return true;
	}
	// Capture the whole reply at the first edge, so a frame boundary
	// cannot tear a reply byte while the mechanical status changes.
	if (!wire_bits_) output_ = response();
	const bool incoming = (output_ & 0x80) != 0;
	output_ = uint8_t(output_ << 1);
	input_ = uint8_t((input_ << 1) | unsigned(outgoing));
	if (++wire_bits_ == 8)
	{
		wire_bits_ = 0;
		receive(input_);
		input_ = 0;
	}
	return incoming;
}

uint8_t gb_printer::response() const
{
	if (phase_ == phase::alive) return 0x81;
	if (phase_ == phase::status) return reply_status_;
	return 0;
}

void gb_printer::receive(uint8_t byte)
{
	switch (phase_)
	{
	case phase::magic1:
		if (byte == 0x88) phase_ = phase::magic2;
		break;
	case phase::magic2:
		if (byte == 0x33) phase_ = phase::command;
		else if (byte != 0x88) phase_ = phase::magic1;
		break;
	case phase::command:
		command_ = byte;
		checksum_ = byte;
		phase_ = phase::compression;
		break;
	case phase::compression:
		compression_ = byte & 0x0F;
		checksum_ += byte;
		phase_ = phase::length_lo;
		break;
	case phase::length_lo:
		length_ = byte;
		checksum_ += byte;
		phase_ = phase::length_hi;
		break;
	case phase::length_hi:
		length_ |= uint16_t(byte) << 8;
		checksum_ += byte;
		received_ = 0;
		phase_ = length_ ? phase::data : phase::checksum_lo;
		break;
	case phase::data:
		// Consume an oversized packet to its declared checksum but
		// never allocate or index beyond the physical packet buffer.
		if (received_ < packet_.size()) packet_[received_] = byte;
		checksum_ += byte;
		if (++received_ == length_) phase_ = phase::checksum_lo;
		break;
	case phase::checksum_lo:
		supplied_checksum_ = byte;
		phase_ = phase::checksum_hi;
		break;
	case phase::checksum_hi:
		supplied_checksum_ |= uint16_t(byte) << 8;
		finish_packet();
		phase_ = phase::alive;
		break;
	case phase::alive:
		phase_ = phase::status;
		break;
	case phase::status:
		reset_packet();
		break;
	}
}

bool gb_printer::append_data()
{
	// Physical printer test (SameBoy #799): after a completed print,
	// DATA returns packet error + image full until INIT or idle reset.
	if (busy() || printed_ || compression_ > 1 || (ended_ && length_)) return false;
	if (!length_)
	{
		if (compression_) return false;
		ended_ = true;
		printed_ = false;
		return true;
	}
	// Decompress transactionally: a truncated run or overflow must
	// not change the image or advance its write position.
	std::array<uint8_t, max_packet> decoded{};
	unsigned count = 0;
	if (!compression_)
	{
		std::copy_n(packet_.begin(), length_, decoded.begin());
		count = length_;
	}
	else
	{
		for (unsigned pos = 0; pos < length_;)
		{
			const uint8_t run = packet_[pos++];
			const bool repeat = (run & 0x80) != 0;
			const unsigned size = (run & 0x7F) + (repeat ? 2 : 1);
			if (size > decoded.size() - count) return false;
			if (repeat)
			{
				if (pos == length_) return false;
				std::fill_n(decoded.begin() + count, size, packet_[pos++]);
			}
			else
			{
				if (size > length_ - pos) return false;
				std::copy_n(packet_.begin() + pos, size, decoded.begin() + count);
				pos += size;
			}
			count += size;
		}
	}
	if (count > image_.size() - image_size_) return false;
	std::copy_n(decoded.begin(), count, image_.begin() + image_size_);
	image_size_ += count;
	printed_ = false;
	return true;
}

bool gb_printer::start_print()
{
	static constexpr unsigned tile_row_bytes = 20 * 16;
	if (length_ != 4 || compression_ || busy() || !ended_ ||
		image_size_ % tile_row_bytes) return false;
	const unsigned sheets = packet_[0];
	const unsigned before = (packet_[1] >> 4) * 16;
	const unsigned after = (packet_[1] & 15) * 16;
	const unsigned rows = sheets ? image_size_ / tile_row_bytes * 8 : 0;
	// Feed-only copies and empty data issue only the trailing feed.
	const unsigned top = rows ? before : 0;
	const unsigned height = top + rows + after;
	const uint8_t palette = packet_[2];
	const int exposure = packet_[3] < 0x80 ? int(packet_[3]) - 64 : 0;
	auto page = std::make_shared<gb_printer_page>();
	page->rom_path = rom_path_;
	page->pixels.assign(size_t(height) * gb_printer_page::width, 255);
	for (unsigned y = 0; y < rows; ++y)
	{
		for (unsigned x = 0; x < gb_printer_page::width; ++x)
		{
			const unsigned offset = (y / 8 * 20 + x / 8) * 16 + (y & 7) * 2;
			const unsigned bit = 7 - (x & 7);
			const unsigned color = ((image_[offset] >> bit) & 1) | (((image_[offset + 1] >> bit) & 1) << 1);
			const unsigned shade = (palette >> (color * 2)) & 3;
			// Approximate the density control without a thermal model.
			const int darkness = std::clamp(int(shade * 85) * (256 + exposure) / 256, 0, 255);
			page->pixels[size_t(y + top) * gb_printer_page::width + x] = uint8_t(255 - darkness);
		}
	}
	pending_ = std::move(page);
	copies_ = (std::max)(1u, sheets);
	join_pending_ = prior_continues_ && !top;
	pending_continues_ = rows && !after;
	// One full feed/print duration per requested sheet; a partial
	// image band still takes a band operation. Feed-only omits top
	// margins as before. Publish immutable paper only on completion.
	feed_only_ = !rows;
	const unsigned bands = (rows + 15) / 16;
	const uint64_t duration = (bands ? first_band_us + (bands - 1) * next_band_us : 0) +
		uint64_t((top + after) / 16) * margin_us;
	print_deadline_ = now_ + dots_us((std::max)(uint64_t(1000), duration) * copies_);
	printed_ = false;
	return true;
}

void gb_printer::finish_packet()
{
	++observation_.packets;
	errors_ = 0;
	reply_status_ = status();
	if (supplied_checksum_ != checksum_)
	{
		errors_ = checksum_error;
		++observation_.checksum_errors;
		observation_.last_error = "Packet checksum mismatch";
		reply_status_ |= errors_;
		return;
	}
	bool valid = length_ <= max_packet;
	if (valid)
	{
		try
		{
			switch (command_)
			{
			case 0x01: // initialization is ignored while the motor is busy
				valid = !length_ && !compression_;
				if (valid && !busy())
				{
					reset_buffer();
					reply_status_ = status();
				}
				break;
			case 0x08: // break cancels an active print, not a feed-only job
				valid = !length_ && !compression_;
				if (valid && busy() && !feed_only_)
				{
					reset_buffer();
					prior_continues_ = false;
					reply_status_ = status();
				}
				break;
			case 0x02:
				valid = busy() ? length_ == 4 && !compression_ : start_print();
				break;
			case 0x04:
				// Busy DATA is ignored, not appended or a false packet error.
				valid = busy() ? compression_ <= 1 : append_data();
				break;
			case 0x0F: valid = !length_ && !compression_; break;
			default: valid = false; break;
			}
		}
		catch (...) { valid = false; } // no allocation failure escapes a serial edge
	}
	if (!valid)
	{
		errors_ = packet_error;
		++observation_.packet_errors;
		observation_.last_error = "Invalid packet";
		reply_status_ |= errors_;
	}
}

void gb_printer::finish_print()
{
	if (!pending_ || !pending_->height()) return;
	// Copy only the bounded list, not completed images. The UI can keep
	// displaying the prior generation while the next paper is assembled.
	auto next = paper_ ? std::make_shared<gb_printer_paper>(*paper_) : std::make_shared<gb_printer_paper>();
	for (unsigned i = 0; i < copies_; ++i)
	{
		if ((i == 0 ? join_pending_ : pending_continues_) && !next->empty())
		{
			const auto& last = next->back();
			if (last->rom_path == pending_->rom_path && last->height() + pending_->height() <= max_page_height)
			{
				auto joined = std::make_shared<gb_printer_page>(*last);
				joined->pixels.insert(joined->pixels.end(), pending_->pixels.begin(), pending_->pixels.end());
				next->back() = std::move(joined);
				continue;
			}
		}
		next->push_back(pending_);
		if (next->size() > max_pages) next->erase(next->begin());
	}
	paper_ = std::move(next);
	prior_continues_ = pending_continues_;
}

void gb_printer::settle(uint32_t dots)
{
	now_ = frame_base_ + dots;
	if (busy() && now_ >= print_deadline_)
	{
		// Inactivity while the motor was moving cannot erase the job.
		idle_since_ = (std::max)(idle_since_, print_deadline_);
		try { finish_print(); }
		catch (...) { errors_ = packet_error; prior_continues_ = false; ++observation_.packet_errors; observation_.last_error = "Paper publication failed"; }
		pending_.reset();
		copies_ = image_size_ = 0;
		ended_ = feed_only_ = false;
		print_deadline_ = 0;
		printed_ = true;
	}
	if (!activity_) return;
	if (!busy() && now_ - idle_since_ >= idle_timeout)
	{
		// Loss of synchronization is an implicit INIT, not a loss of
		// already printed paper. Do this once until the wire is active.
		reset_buffer();
		reset_packet();
		wire_bits_ = input_ = output_ = errors_ = 0;
		recover_at_ = 0;
		activity_ = false;
		return;
	}
	if (!recover_at_ && (phase_ != phase::magic1 || wire_bits_) &&
		now_ - last_edge_ >= packet_timeout)
	{
		reset_packet();
		wire_bits_ = input_ = output_ = 0;
		// One further nominal byte-gap of quiet permits resynchronization.
		// Anchor to the actual edge, independent of when settle is called.
		++observation_.packet_timeouts;
		observation_.last_error = "Incomplete packet timed out";
		recover_at_ = last_edge_ + 2 * packet_timeout;
	}
	if (recover_at_ && now_ >= recover_at_) recover_at_ = 0;
}

void gb_printer::advance_frame(uint32_t dots)
{
	settle(dots);
	frame_base_ += host_frame_pacer::clocks_per_frame;
}
