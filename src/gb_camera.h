#pragma once

#include <array>
#include <cstdint>
#include <memory>

class state_archive;

inline constexpr unsigned gb_camera_width = 128, gb_camera_height = 112;
using gb_camera_image = std::array<uint8_t, gb_camera_width * gb_camera_height>;

// Immutable, normalized luminance from the host. A new source cannot
// change a capture already started by the ROM. Null selects the test card.
std::shared_ptr<const gb_camera_image> gb_camera_source();
void gb_camera_set_source(std::shared_ptr<const gb_camera_image> image);

inline constexpr uint8_t gb_camera_ram_window = 0xFB, gb_camera_register_window = 0xFC;
void gb_camera_reset(uint8_t* sram);
void gb_camera_detach();
void gb_camera_bind_frame_clock(const uint32_t& clock);
void gb_camera_frame_boundary(uint32_t clocks);
void gb_camera_synchronize();
bool gb_camera_busy();
uint8_t gb_camera_read_register(uint16_t address);
void gb_camera_write_register(uint16_t address, uint8_t value);
uint8_t gb_camera_read_ram(const uint8_t* cell);
void gb_camera_write_ram(uint8_t* cell, uint8_t value);
void gb_camera_state_fields(state_archive& ar);
