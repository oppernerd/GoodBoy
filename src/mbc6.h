#pragma once
#include <stdint.h>
#include <filesystem>
#include <string>
#include "macronix_flash.h"

constexpr unsigned mbc6_flash_size = macronix_flash_size;
constexpr unsigned mbc6_hidden_size = macronix_hidden_size;
constexpr unsigned mbc6_sram_size = 32 * 1024;

void mbc6_reset();
void mbc6_detach();
void mbc6_bind_frame_clock(const uint32_t& clock);
void mbc6_frame_boundary(uint32_t clocks);
void mbc6_synchronize();

enum class mbc6_mapping_change : uint8_t { none, rom, ram };
mbc6_mapping_change mbc6_write_control(uint16_t addr, uint8_t value);
uint8_t mbc6_rom_bank(unsigned window);
bool mbc6_flash_selected(unsigned window);
bool mbc6_flash_mapped(unsigned window);
bool mbc6_ram_enabled();
uint8_t mbc6_ram_bank(unsigned window);
uint8_t mbc6_read_flash(unsigned window, uint16_t addr);
uint8_t mbc6_peek_flash(unsigned window, uint16_t addr);
uint8_t mbc6_peek_physical_flash(uint32_t addr);
void mbc6_write_flash(unsigned window, uint16_t addr, uint8_t value);

void mbc6_load_flash(const std::filesystem::path& rom, std::string* errors);
void mbc6_save_flash(const std::filesystem::path& rom, std::string* errors);
bool mbc6_flash_alias(const std::filesystem::path& rom);
class state_archive;
void mbc6_state_fields(state_archive&);
