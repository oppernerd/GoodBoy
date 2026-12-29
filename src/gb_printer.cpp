#include "gb_printer.h"
#include <algorithm>
#include <utility>

// Packet and RLE format: Nintendo Game Boy Programming Manual, ch. 9;
// GBDevWiki Gameboy Printer. The protocol is byte-oriented, but the
// endpoint consumes only the bits actually shifted by serial.cpp.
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
	busy_frames_ = copies_ = 0;
	pending_.reset();
	join_pending_ = pending_continues_ = false;
}

void gb_printer::reset_session(std::string rom_path)
{
	rom_path_ = std::move(rom_path);
	reset_packet();
	reset_buffer();
	wire_started_ = prior_continues_ = false;
	wire_bits_ = idle_frames_ = 0;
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
	return errors_ | (busy_frames_ ? uint8_t(image_full | printing) :
		printed_ ? image_full : uint8_t((image_size_ || ended_ ? unprocessed : 0) |
		(image_size_ + max_packet > max_image ? image_full : 0)));
}

void gb_printer::control(uint8_t sc)
{
	if ((sc & 0x81) == 0x81) wire_started_ = true;
}

bool gb_printer::exchange_bit(bool outgoing)
{
	if (!wire_started_) return true;
	idle_frames_ = 0;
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
	if (busy_frames_ || compression_ > 1 || (ended_ && length_)) return false;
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
	if (length_ != 4 || compression_ || busy_frames_ || !ended_ ||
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
	// Virtual paper movement is deliberately accelerated and measured
	// in completed guest frames, not wall time. Report both busy and
	// completion even for a short job. No CPU/RTC clock is advanced here.
	busy_frames_ = (12 + height / 8) * (std::min)(copies_, 8u);
	printed_ = false;
	return true;
}

void gb_printer::finish_packet()
{
	errors_ = 0;
	reply_status_ = status();
	if (supplied_checksum_ != checksum_)
	{
		errors_ = checksum_error;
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
			case 0x01: // initialize (retain already printed paper)
			case 0x08: // break
				valid = !length_ && !compression_;
				if (valid)
				{
					reset_buffer();
					if (command_ == 0x08) prior_continues_ = false;
					reply_status_ = status();
				}
				break;
			case 0x02: valid = start_print(); break;
			case 0x04: valid = append_data(); break;
			case 0x0F: valid = !length_ && !compression_; break;
			default: valid = false; break;
			}
		}
		catch (...) { valid = false; } // no allocation failure escapes a serial edge
	}
	if (!valid)
	{
		errors_ = packet_error;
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

void gb_printer::advance_frame()
{
	// Recover from abandoned transfers without discarding already
	// accepted image data. This is a nominal guest-frame timeout.
	if (idle_frames_ < 15 && ++idle_frames_ == 15)
	{
		reset_packet();
		wire_bits_ = input_ = output_ = 0;
	}
	if (!busy_frames_ || --busy_frames_) return;
	try { finish_print(); }
	catch (...) { errors_ = packet_error; prior_continues_ = false; }
	pending_.reset();
	copies_ = image_size_ = 0;
	ended_ = false;
	printed_ = true;
}
