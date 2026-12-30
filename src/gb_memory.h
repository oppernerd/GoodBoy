#pragma once
#include <stdint.h>
#include <stddef.h>

constexpr unsigned gb_memory_sram_size = 128 * 1024;
void gb_memory_reset(const uint8_t* rom, const uint8_t* map);
void gb_memory_power_mapping();
size_t gb_memory_boot_offset(const uint8_t* map);
uint32_t gb_memory_rom_address(uint16_t addr);
uint8_t gb_memory_read(uint16_t addr);
uint8_t gb_memory_peek(uint16_t addr);
void gb_memory_write(uint16_t addr, uint8_t value);
uint8_t* gb_memory_ram_cell(uint16_t addr);
bool gb_memory_take_reset();
class state_archive;
void gb_memory_state_fields(state_archive&);
