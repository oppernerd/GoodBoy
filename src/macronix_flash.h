#pragma once
#include <stdint.h>
#include <filesystem>
#include <string>
#include <span>

// One physical flash device per loaded cartridge. MBC6 and G-MMC1
// share command decoding, oscillator timing, storage and serialization.
constexpr unsigned macronix_flash_size = 1024 * 1024;
constexpr unsigned macronix_hidden_size = 256;
// Main array, hidden array and persistent protection byte.
constexpr size_t macronix_flash_file_size = macronix_flash_size + macronix_hidden_size + 1;
inline bool macronix_validate_flash(std::span<const uint8_t> bytes)
{
	return bytes.size() == macronix_flash_file_size && bytes.back() <= 1;
}
void macronix_reset(uint8_t device_id, const uint8_t* rom = nullptr, const uint8_t* map = nullptr);
void macronix_detach();
void macronix_set_inferred_map(bool inferred);
void macronix_bind_frame_clock(const uint32_t&);
void macronix_frame_boundary(uint32_t clocks);
void macronix_synchronize();
void macronix_rebase_clock();
void macronix_reset_read_mode();
uint8_t macronix_read(uint32_t addr);
uint8_t macronix_peek(uint32_t addr);
uint8_t macronix_physical(uint32_t addr);
uint8_t macronix_hidden(uint8_t addr);
void macronix_write(uint32_t addr, uint8_t value, bool write_enabled);
bool macronix_flash_alias(const std::filesystem::path& rom);
void macronix_load_flash(const std::filesystem::path& rom, std::string* errors);
bool macronix_save_flash(const std::filesystem::path& rom, std::string* errors);
class state_archive;
void macronix_protection_state(state_archive&);
void macronix_state_fields(state_archive&);
