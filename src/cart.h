
#pragma once

#include <stdint.h>
#include "hardware_model.h"
#include "cart_persistence.h"
#include <stddef.h>
#include <filesystem>
#include <vector>
#include <string>
#include <span>
#include <optional>
#include <stop_token>

constexpr size_t MAX_CART_SIZE = 8 * 1024 * 1024;
extern uint8_t cartridge_data[MAX_CART_SIZE];
extern bool cartridge_loaded;

extern size_t cartridge_rom_size;
extern uint32_t cartridge_rom_bank_count;

struct cart_header_struct
{
	uint8_t entry_point[4];
	uint8_t nintendo_logo[48];
	uint8_t title[15];
	uint8_t cgb_flag;
	uint8_t new_licensee_code[2];
	uint8_t sgb_flag;
	uint8_t cartridge_type;
	uint8_t rom_size;
	uint8_t ram_size;
	uint8_t destination_code;
	uint8_t old_licensee_code;
	uint8_t mask_rom_version_number;
	uint8_t header_checksum;
	uint8_t global_checksum_hi;
	uint8_t global_checksum_lo;
};

extern cart_header_struct* cartridge_header;
extern bool cartridge_mbc1_multicart;
extern bool cartridge_mbc30;
extern bool cartridge_gb_memory;
extern bool cartridge_tpp1;
// Legacy backing arrays keep their original size and identity. TPP1 may
// use larger storage allocated only for the loaded cartridge.
const uint8_t* cart_rom_data();
uint8_t* cart_sram_data();
const std::filesystem::path& cart_rom_path(); // existing persistent sidecar base
bool cart_persistence_safe(); // patched namespace only; ordinary ROM behavior unchanged
bool cart_protected_input(const std::filesystem::path& path);
void cart_print_info();
bool cart_load(const char* filename, hardware_request request = hardware_request::automatic,
			   compatibility_request compatibility = compatibility_request::automatic);

uint32_t cart_get_rom_bank_count();
uint16_t cart_get_ram_bank_count();

bool cart_has_rtc();

bool cart_has_battery();
bool cart_save_sram(std::string* errors = nullptr);
void cart_load_sram(std::string* errors = nullptr);
void cart_close();

// Worker-only immutable copy for the host Camera album viewer. Does not
// use banked reads, settle capture clocks, or flush the battery save.
bool cart_copy_camera_sram(std::span<uint8_t> destination);

// Host lifecycle: read and validate before replacing the running cartridge.
struct prepared_cartridge
{
	std::filesystem::path path;
	std::string filename;
	std::vector<uint8_t> bytes;
	std::vector<uint8_t> gb_memory_map; // normalized hidden flash image, empty for ordinary ROMs
	bool gb_memory_map_inferred = false;
	hardware_request model = hardware_request::automatic;
	compatibility_request compatibility = compatibility_request::automatic;
	std::filesystem::path patch_path, persistence_path;
};
bool cart_prepare(const char* filename, hardware_request request,
	compatibility_request compatibility, prepared_cartridge& result, std::string* errors = nullptr);
bool cart_prepare_patched(const char* filename, const char* patch, hardware_request request,
	compatibility_request compatibility, prepared_cartridge& result, std::string* errors = nullptr);
bool cart_commit(prepared_cartridge&& cartridge, std::string* errors = nullptr);

// Read-only catalog metadata. The scanner uses the same cartridge preparation
// and effective header selection as the loader, without accessing the active
// cartridge, applying a diagnostic override, or committing any guest data.
struct cart_file_info
{
	std::string title;
	size_t size = 0;
	uint64_t content_hash = 0;
	std::optional<uint64_t> map_hash;
	uint8_t cgb_flag = 0;
	bool sgb_enhanced = false;
	cart_persistence_info persistence;
};
bool cart_inspect(const char* filename, cart_file_info& info, std::stop_token stop = {});
bool cart_inspect_patched(const char* filename, const char* patch, cart_file_info& info,
	std::filesystem::path& persistence_path, std::string& error);
