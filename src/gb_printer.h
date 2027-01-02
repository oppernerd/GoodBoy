#pragma once

#include "link_session_diagnostics.h"
#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

// External peripheral, not guest hardware state. The worker alone owns
// the packet parser; the UI receives immutable completed paper snapshots.
struct gb_printer_page
{
	static constexpr unsigned width = 160;
	std::string rom_path;
	std::vector<uint8_t> pixels; // native grayscale, row-major
	unsigned height() const { return unsigned(pixels.size() / width); }
};
using gb_printer_paper = std::vector<std::shared_ptr<const gb_printer_page>>;

class gb_printer
{
public:
	static constexpr unsigned max_pages = 32, max_page_height = 4096;
	gb_printer() = default;
	// Keep completed paper across cartridge changes and disconnection.
	void reset_session(std::string rom_path = {});
	void clear_paper();
	const std::shared_ptr<const gb_printer_paper>& paper() const { return paper_; }
	uint8_t status() const;
	gb_printer_diagnostics diagnostics() const;
	// Called on the existing serial wire, MSB first. A newly connected
	// device waits for the next fresh internal SC transfer.
	void control(uint8_t sc, uint32_t dots);
	bool exchange_bit(bool outgoing, uint32_t dots);
	// Every timestamp is the shared scheduler's completed-window dot
	// position, including any final-instruction overshoot. Retire a
	// frame only after the worker finishes that normal guest iteration.
	// Neither this endpoint nor its deadlines advance guest clocks.
	void advance_frame(uint32_t dots);

private:
	enum class phase { magic1, magic2, command, compression, length_lo,
		length_hi, data, checksum_lo, checksum_hi, alive, status };
	static constexpr unsigned max_packet = 0x280, max_image = 0x2000;
	static constexpr uint8_t checksum_error = 1, printing = 2,
		image_full = 4, unprocessed = 8, packet_error = 16;
	void receive(uint8_t byte);
	uint8_t response() const;
	void finish_packet();
	bool append_data();
	bool start_print();
	void finish_print();
	void reset_buffer();
	void reset_packet();
	void settle(uint32_t dots);
	bool busy() const { return print_deadline_ != 0; }

	gb_printer_diagnostics observation_;
	phase phase_ = phase::magic1;
	uint8_t command_ = 0, compression_ = 0, reply_status_ = 0, errors_ = 0;
	uint16_t length_ = 0, checksum_ = 0, supplied_checksum_ = 0;
	unsigned received_ = 0;
	std::array<uint8_t, max_packet> packet_{};
	std::array<uint8_t, max_image> image_{};
	unsigned image_size_ = 0;
	bool ended_ = false, printed_ = false, wire_started_ = false;
	unsigned wire_bits_ = 0;
	uint64_t frame_base_ = 0, now_ = 0, last_edge_ = 0;
	uint64_t recover_at_ = 0, print_deadline_ = 0, idle_since_ = 0;
	bool activity_ = false, feed_only_ = false;
	uint8_t input_ = 0, output_ = 0;
	// A sheet is published only on completion. Copies share the same
	// immutable image; a continuous zero-margin print joins the last sheet.
	std::string rom_path_;
	std::shared_ptr<const gb_printer_page> pending_;
	unsigned copies_ = 0;
	bool prior_continues_ = false, join_pending_ = false, pending_continues_ = false;
	std::shared_ptr<const gb_printer_paper> paper_;
};
