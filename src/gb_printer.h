#pragma once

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
	// Called on the existing serial wire, MSB first. A newly connected
	// device waits for the next fresh internal SC transfer.
	void control(uint8_t sc);
	bool exchange_bit(bool outgoing);
	// Called only after a normal completed guest frame while attached.
	// Nominal accelerated mechanical duration, never a host sleep.
	void advance_frame();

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

	phase phase_ = phase::magic1;
	uint8_t command_ = 0, compression_ = 0, reply_status_ = 0, errors_ = 0;
	uint16_t length_ = 0, checksum_ = 0, supplied_checksum_ = 0;
	unsigned received_ = 0;
	std::array<uint8_t, max_packet> packet_{};
	std::array<uint8_t, max_image> image_{};
	unsigned image_size_ = 0;
	bool ended_ = false, printed_ = false, wire_started_ = false;
	unsigned wire_bits_ = 0, busy_frames_ = 0, idle_frames_ = 0;
	uint8_t input_ = 0, output_ = 0;
	// A sheet is published only on completion. Copies share the same
	// immutable image; a continuous zero-margin print joins the last sheet.
	std::string rom_path_;
	std::shared_ptr<const gb_printer_page> pending_;
	unsigned copies_ = 0;
	bool prior_continues_ = false, join_pending_ = false, pending_continues_ = false;
	std::shared_ptr<const gb_printer_paper> paper_;
};
