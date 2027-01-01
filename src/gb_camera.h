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
// Source changes are rejected while a movie owns the input. Mark live
// devices before the first frame arrives, including permission waits.
bool gb_camera_set_source(std::shared_ptr<const gb_camera_image> image, bool live = false);
bool gb_camera_source_is_live();
bool gb_camera_movie_source_locked();
// With a null image, freeze a copy of the current static source for
// recording. Otherwise install the movie's embedded image for playback.
// The original host source is restored on unlock; no guest state changes.
bool gb_camera_lock_movie_source(std::shared_ptr<const gb_camera_image>& image);
void gb_camera_unlock_movie_source();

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
