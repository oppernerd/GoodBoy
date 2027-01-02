
#include "host_file_error.h"
#include "debug_log.h"
#include "cart.h"
#include "cgb_clock.h"
#include "host_path.h"
#include "options.h"
#include "cart_type.h"
#include "memory_bus.h"
#include "mbc2.h"
#include "mbc3.h"
#include "mbc7.h"
#include "mbc6.h"
#include "macronix_flash.h"
#include "gb_memory.h"
#include "tama5.h"
#include "tpp1.h"
#include "mmm01.h"
#include "gb_camera.h"
#include "huc1.h"
#include "huc3.h"

#include <algorithm>
#include <iostream>
#include <fstream>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include "rtc.h"
#include "state_storage.h"
#include "host_rom_identity.h"
#include "rom_patch.h"
#include "rom_patch_storage.h"
static std::filesystem::path current_rom, current_source, current_patch;
bool cart_persistence_safe()
{
	return current_patch.empty() || rom_patch::storage_safe(current_rom, current_source, current_patch, false);
}
bool cart_protected_input(const std::filesystem::path& path)
{
	return host_paths_alias(path, current_rom) ||
		(!current_patch.empty() && (host_paths_alias(path, current_source) ||
			host_paths_alias(path, current_patch) ||
			host_paths_alias(path, cart_sidecar_path(current_source, cart_sidecar::map))));
}

const std::filesystem::path& cart_rom_path() { return current_rom; }

uint8_t cartridge_data[MAX_CART_SIZE] = {};
bool cartridge_loaded = false;
bool cartridge_mbc1_multicart = false;
bool cartridge_mbc30 = false;
bool cartridge_gb_memory = false;
bool cartridge_tpp1 = false;
static std::vector<uint8_t> tpp1_rom, tpp1_sram;
const uint8_t* cart_rom_data() { return cartridge_tpp1 ? tpp1_rom.data() : cartridge_data; }
uint8_t* cart_sram_data() { return cartridge_tpp1 && !tpp1_sram.empty() ? tpp1_sram.data() : eram; }
static size_t cart_sram_capacity() { return cartridge_tpp1 ? tpp1_sram.size() : ERAM_SIZE; }

size_t cartridge_rom_size = 0;
uint32_t cartridge_rom_bank_count = 0;

size_t cartridge_ram_size = 0;
uint16_t cartridge_ram_bank_count = 0;

cart_header_struct* cartridge_header =
reinterpret_cast<cart_header_struct*>(cartridge_data + 0x100);

// --------------------------------------------------
// ROM SIZE
// --------------------------------------------------

static uint16_t rom_banks_from_size_code(uint8_t code)
{
	switch (code)
	{
	case 0x00: return 2;
	case 0x01: return 4;
	case 0x02: return 8;
	case 0x03: return 16;
	case 0x04: return 32;
	case 0x05: return 64;
	case 0x06: return 128;
	case 0x07: return 256;
	case 0x08: return 512;

		// Special ROM sizes
	case 0x52: return 72;
	case 0x53: return 80;
	case 0x54: return 96;

	default:
		return 0;
	}
}

uint32_t cart_get_rom_bank_count()
{
	return cartridge_loaded ? cartridge_rom_bank_count : 0;
}

// The same mapper/size rules are used at load and during passive inspection.
static uint16_t ram_banks_for(uint8_t type, uint8_t ram_code, bool gb_memory, bool tpp1, uint8_t tpp1_ram)
{
	if (gb_memory) return 16;
	if (tpp1) return tpp1_ram_banks(tpp1_ram);
	if (type == 0x22 || type == 0xFD) return 0;
	if (type == 0xFC) return 16;
	if (type == 0x20) return 4;
	if (type == 0x0B) return 0;
	switch (ram_code)
	{
	case 0x01: return 1;
	case 0x02: return 1;
	case 0x03: return 4;
	case 0x04: return 16;
	case 0x05: return 8;
	default: return 0;
	}
}

uint16_t cart_get_ram_bank_count()
{
	if (!cartridge_loaded) return 0;
	return ram_banks_for(cartridge_header->cartridge_type, cartridge_header->ram_size,
		cartridge_gb_memory, cartridge_tpp1, cartridge_tpp1 ? tpp1_rom[0x152] : 0);
}

static size_t ram_size_for(uint8_t type, uint8_t ram_code, bool gb_memory, bool tpp1, uint16_t banks)
{
	if (gb_memory) return gb_memory_sram_size;
	if (tpp1) return size_t(banks) * 0x2000;
	switch (cart_type_data[type].type)
	{
	case CART_TYPE::MBC2: return mbc2_ram_size;
	case CART_TYPE::MBC6: return mbc6_sram_size;
	case CART_TYPE::BANDAI_TAMA5: return tama5_ram_size;
	case CART_TYPE::MBC7: return mbc7_eeprom_size;
	case CART_TYPE::POCKET_CAMERA: return 16 * 0x2000u;
	default: break;
	}
	if (type == 0x0B) return 0;
	if (ram_code == 0x01) return 0x0800;
	return size_t(banks) * 0x2000u;
}

static bool battery_for(uint8_t t, bool gb_memory, bool tpp1, uint8_t features)
{
	if (gb_memory) return true;
	if (tpp1) return (features & 8) != 0;
	return t == 0x03 || t == 0x06 || t == 0x09 || t == 0x0D ||
		t == 0x0F || t == 0x10 || t == 0x13 || t == 0x1B ||
		t == 0x1E || t == 0x1C || t == 0x1D || t == 0x22 || t == 0x20 ||
		t == 0xFC || t == 0xFD || t == 0xFE || t == 0xFF;
}

static rtc_record_kind rtc_for(uint8_t type, bool gb_memory, bool tpp1, uint8_t features)
{
	if (gb_memory) return rtc_record_kind::none;
	if (tpp1) return (features & 4) ? rtc_record_kind::tpp1 : rtc_record_kind::none;
	if (type == 0xFD) return rtc_record_kind::tama5;
	if (type == 0xFE) return rtc_record_kind::huc3;
	return type == 0x0F || type == 0x10 ? rtc_record_kind::mbc3 : rtc_record_kind::none;
}

bool cart_has_battery()
{
	return cartridge_loaded && battery_for(cartridge_header->cartridge_type,
		cartridge_gb_memory, cartridge_tpp1, tpp1_features());
}

void cart_load_sram(std::string* errors)
{
	if (!cart_persistence_safe()) { report_file_error(errors, "Unsafe patched-ROM persistence directory."); return; }
	if ((cartridge_gb_memory || cartridge_header->cartridge_type == 0x20) && !current_rom.empty())
	{
		macronix_load_flash(current_rom, errors);
		if (cartridge_gb_memory) gb_memory_power_mapping();
		if (macronix_flash_alias(current_rom)) return;
	}
	if (cartridge_ram_size == 0 ||
		cartridge_ram_size > cart_sram_capacity() ||
		current_rom.empty())
	{
		return;
	}

	const auto sav_path = cart_sidecar_path(current_rom, cart_sidecar::sram);
	const auto map = cart_sidecar_path(current_rom, cart_sidecar::map);
	if (host_paths_alias(current_rom, sav_path) || (cartridge_gb_memory && host_paths_alias(map, sav_path)))
	{
		report_file_error(errors, std::string(cartridge_gb_memory ? "SRAM path points to the ROM or GB Memory map file: " :
			"SRAM path points to the ROM file: ") + host_path_to_utf8(sav_path));
		return;
	}

	dbgprintf("Loading persistent SRAM: %s\n", host_path_to_utf8(sav_path).c_str());

	std::ifstream file(sav_path,
		std::ios::binary | std::ios::ate);

	if (!file.is_open())
	{
		// A new battery-backed game normally has no save yet.
		std::error_code ec;
		const auto status = std::filesystem::symlink_status(sav_path, ec);
		if (status.type() == std::filesystem::file_type::not_found &&
			(!ec || ec == std::errc::no_such_file_or_directory))
			dbgprintf("No SRAM file yet.\n");
		else
			report_file_error(errors, "Could not open SRAM file: " + host_path_to_utf8(sav_path)
				+ (ec ? " (" + ec.message() + ")" : ""));
		return;
	}

	const std::streamoff file_size = file.tellg();

	dbgprintf("SRAM file size: %lld bytes\n",
		static_cast<long long>(file_size));

	if (file_size != cartridge_ram_size)
	{
		report_file_error(errors, "Invalid SRAM file size: " + host_path_to_utf8(sav_path) +
			" (expected " + std::to_string(cartridge_ram_size) + " bytes, got " + std::to_string(file_size) + ")");
		return;
	}

	file.seekg(0, std::ios::beg);

	if (!file.read(reinterpret_cast<char*>(cart_sram_data()),
		static_cast<std::streamsize>(cartridge_ram_size)))
	{
		report_file_error(errors, "Could not read SRAM file: " + host_path_to_utf8(sav_path));
	}

	dbgprintf("SRAM bytes loaded: %lld / %u\n",
		static_cast<long long>(file.gcount()),
		static_cast<unsigned>(cartridge_ram_size));

}
bool cart_save_sram(std::string* errors)
{
	if (!cart_persistence_safe()) { report_file_error(errors, "Unsafe patched-ROM persistence directory."); return false; }
	bool ok = true;
	// Settle elapsed cartridge work before saving battery-backed storage.
	if (!cartridge_gb_memory && cartridge_header->cartridge_type == 0x22) mbc7_synchronize();
	if ((cartridge_gb_memory || cartridge_header->cartridge_type == 0x20) && !current_rom.empty())
	{
		ok = macronix_save_flash(current_rom, errors);
		if (macronix_flash_alias(current_rom)) return false;
	}
	if (!cartridge_gb_memory && cartridge_header->cartridge_type == 0xFC) gb_camera_synchronize();

	if (cartridge_ram_size == 0) return ok;
	if (cartridge_ram_size > cart_sram_capacity() || current_rom.empty()) return false;

	const auto sav_path = cart_sidecar_path(current_rom, cart_sidecar::sram);
	const auto map = cart_sidecar_path(current_rom, cart_sidecar::map);
	if (host_paths_alias(current_rom, sav_path) || (cartridge_gb_memory && host_paths_alias(map, sav_path)))
	{
		report_file_error(errors, std::string(cartridge_gb_memory ? "SRAM path points to the ROM or GB Memory map file: " :
			"SRAM path points to the ROM file: ") + host_path_to_utf8(sav_path));
		return false;
	}
	dbgprintf("Saving persistent SRAM: %s.\n", host_path_to_utf8(sav_path).c_str());

	std::ofstream file(sav_path, std::ios::binary);

	if (!file.is_open())
	{
		report_file_error(errors, "Could not open SRAM file for writing: " + host_path_to_utf8(sav_path));
		return false;
	}

	if (!file.write(reinterpret_cast<const char*>(cart_sram_data()),
		static_cast<std::streamsize>(cartridge_ram_size)))
	{
		report_file_error(errors, "Could not write SRAM file: " + host_path_to_utf8(sav_path));
		return false;
	}

	file.close();

	if (!file)
	{
		report_file_error(errors, "Could not flush or close SRAM file: " + host_path_to_utf8(sav_path));
		return false;
	}

	dbgprintf("SRAM bytes saved: %u\n",
		static_cast<unsigned>(cartridge_ram_size));
	return ok;
}

bool cart_copy_camera_sram(std::span<uint8_t> destination)
{
	if (!cartridge_loaded || cartridge_gb_memory || cartridge_header->cartridge_type != 0xFC ||
		cartridge_ram_size != 0x20000 || destination.size() != cartridge_ram_size)
		return false;
	std::memcpy(destination.data(), eram, cartridge_ram_size);
	return true;
}

bool cart_has_rtc()
{
	return cartridge_loaded && rtc_for(cartridge_header->cartridge_type,
		cartridge_gb_memory, cartridge_tpp1, tpp1_features()) != rtc_record_kind::none;
}

// --------------------------------------------------
// PRINT CARTRIDGE INFO
// --------------------------------------------------

void cart_print_info()
{
	if (!cartridge_loaded)
		return;

	dbgprintf("Entry point: %.2X%.2X%.2X%.2X\n",
		cartridge_header->entry_point[0],
		cartridge_header->entry_point[1],
		cartridge_header->entry_point[2],
		cartridge_header->entry_point[3]);

	dbgprintf("Title: %.*s\n",
		15,
		reinterpret_cast<const char*>(
			cartridge_header->title));

	dbgprintf("CGB Flag: %.2X\n",
		cartridge_header->cgb_flag);

	dbgprintf("New Licensee code: %.2X%.2X\n",
		cartridge_header->new_licensee_code[0],
		cartridge_header->new_licensee_code[1]);

	dbgprintf("SGB Flag: %.2X\n",
		cartridge_header->sgb_flag);

	dbgprintf("Type: %.2X (%s%s)\n",
		cartridge_header->cartridge_type,
		cart_type_data[
			cartridge_header->cartridge_type
		].readable_name, cartridge_gb_memory ? "; Nintendo Power GB Memory" : cartridge_mbc30 ? "; MBC30" : "");

	dbgprintf("ROM Size: %.2X\n",
		cartridge_header->rom_size);

	dbgprintf("RAM Size: %.2X\n",
		cartridge_header->ram_size);

	dbgprintf("Actual ROM size: %zu bytes\n",
		cartridge_rom_size);

	dbgprintf("Cartridge RAM size: %zu bytes\n",
		cartridge_ram_size);
	dbgprintf("ROM banks: %u\n",
		cartridge_rom_bank_count);
	dbgprintf("RAM banks: %u\n",
		cartridge_ram_bank_count);

	dbgprintf("Destination code: %.2X\n",
		cartridge_header->destination_code);

	dbgprintf("Old Licensee code: %.2X\n",
		cartridge_header->old_licensee_code);

	dbgprintf("Version: %.2X\n",
		cartridge_header->mask_rom_version_number);

	dbgprintf("Header Checksum: %.2X\n",
		cartridge_header->header_checksum);

	dbgprintf("Global Checksum: %.2X%.2X\n",
		cartridge_header->global_checksum_hi,
		cartridge_header->global_checksum_lo);
}

// --------------------------------------------------
// LOAD ROM
// --------------------------------------------------

// Save files must never be treated as cartridges, even if they happen to
// contain a valid-looking header. Match suffixes case-insensitively and
// account for Windows' trailing-dot/space filename aliases.
static bool cartridge_save_filename(const std::filesystem::path& path)
{
	auto name = host_path_to_utf8(path.filename());
	for (char& c : name)
		if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
	while (!name.empty() && (name.back() == '.' || name.back() == ' '))
		name.pop_back();
	for (const char* suffix : {".sav", ".srm", ".sram", ".eep", ".eeprom", ".rtc", ".state", ".gbst", ".flash", ".flash.inferred", ".map"})
		if (name.ends_with(suffix)) return true;
	// Older numbered save-state files are not cartridges either.
	const auto state = name.rfind(".state");
	if (state != std::string::npos && state + 6 < name.size())
	{
		for (size_t i = state + 6; i < name.size(); ++i)
			if (name[i] < '0' || name[i] > '9') return false;
		return true;
	}
	return false;
}

static bool cartridge_sidecar_alias(const std::filesystem::path& candidate,
	const std::filesystem::path& rom)
{
	if (rom.empty()) return false;
	auto save = rom;
	save.replace_extension(".sav");
	auto rtc = rom;
	rtc += ".rtc";
	auto flash = rom; flash += ".flash";
	auto inferred = rom; inferred += ".flash.inferred";
	auto map = rom; map.replace_extension(".map");
	return host_paths_alias(candidate, save) || host_paths_alias(candidate, rtc) || host_paths_alias(candidate, flash) ||
		host_paths_alias(candidate, map) || host_paths_alias(candidate, inferred);
}

static bool cartridge_header_fields_valid(const uint8_t* bytes)
{
	uint8_t checksum = 0;
	for (size_t i = 0x134; i <= 0x14C; ++i)
		checksum = uint8_t(checksum - bytes[i] - 1);
	return checksum == bytes[0x14D] &&
		cart_type_data[bytes[0x147]].type != CART_TYPE::UNUSED &&
		rom_banks_from_size_code(bytes[0x148]) != 0 &&
		bytes[0x149] <= 5;
}

static bool cartridge_header_plausible(const uint8_t* bytes)
{
	// Hash the first 24 bytes of the standard boot logo field (0104-011B).
	// CGB boot ROMs only check this half. This is format recognition, not
	// boot-ROM validation; retain support for inaccurate dumps/test headers.
	uint32_t logo_hash = 2166136261u;
	for (size_t i = 0x104; i < 0x11C; ++i)
		logo_hash = (logo_hash ^ bytes[i]) * 16777619u;
	if (logo_hash == 0x14bddd1bu) return true;

	// Homebrew may use a custom logo. Its header must otherwise look like
	// a cartridge. Never require the declared ROM size to match the file.
	return cartridge_header_fields_valid(bytes);
}

// A standalone NP release has an ordinary Game Boy header, so its name
// must explicitly identify it as Nintendo Power. A known menu title is
// independent evidence and also works for renamed physical dumps.
static bool gb_memory_filename_hint(const std::filesystem::path& path)
{
	auto name = host_path_to_utf8(path.stem());
	for (char& c : name)
		if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
	return name.find("(np)") != std::string::npos ||
		name.find("(nintendo power)") != std::string::npos ||
		name.find("(gb memory)") != std::string::npos;
}

static size_t gb_memory_menu_stride(const uint8_t* rom)
{
	// Official final and prototype menu headers; table starts in bank 7.
	if (std::memcmp(rom + 0x134, "NP M-MENU MENU", 14) == 0) return 0x200;
	if (std::memcmp(rom + 0x134, "DMG MULTI MENU ", 15) == 0) return 0x800;
	return 0;
}

// Derive the three hardware fields from a checked game header. Clock,
// motion, camera and other special devices cannot be inferred as G-MMC1.
static bool gb_memory_game_fields(const uint8_t* rom, unsigned& mbc,
	unsigned& rom_code, unsigned& ram_code)
{
	if (!cartridge_header_fields_valid(rom) || rom[0x148] > 5) return false;
	rom_code = rom[0x148];
	constexpr unsigned ram_codes[] = {0, 1, 2, 3, 5, 4};
	ram_code = ram_codes[rom[0x149]];
	const auto type = rom[0x147];
	switch (type)
	{
	case 0x00: case 0x08: case 0x09: mbc = 0; break;
	case 0x01: case 0x02: case 0x03: mbc = 1; break;
	case 0x05: case 0x06:
		mbc = 2;
		if (ram_code || rom_code > 3) return false;
		ram_code = 1;
		return true;
	case 0x11: case 0x12: case 0x13: mbc = 3; break;
	case 0x19: case 0x1A: case 0x1B:
	case 0x1C: case 0x1D: case 0x1E: mbc = 5; break;
	default: return false;
	}
	const bool has_ram = type != 0x00 && type != 0x01 && type != 0x11 &&
		type != 0x19 && type != 0x1C;
	if (has_ram != (ram_code != 0)) return false;
	if (mbc == 0 && (rom_code || ram_code > 2)) return false;
	if ((mbc == 1 || mbc == 3) && ram_code > 3) return false;
	if (type >= 0x1C && type <= 0x1E && ram_code > 4) return false;
	return true;
}

static void gb_memory_encode_entry(uint8_t* entry, unsigned mbc,
	unsigned rom_code, unsigned ram_code, size_t rom_offset, size_t ram_offset)
{
	entry[0] = uint8_t((mbc << 5) | (rom_code << 2) | (ram_code >> 1));
	entry[1] = uint8_t((rom_offset / 0x8000) | ((ram_code & 1) << 7));
	entry[2] = uint8_t(ram_offset / 0x800);
}

static bool gb_memory_generate_map(prepared_cartridge& next, size_t stride)
{
	const auto& rom = next.bytes;
	std::vector<uint8_t> map(macronix_hidden_size, 0xFF);
	map[0x7F] = 0;
	if (!stride)
	{
		unsigned mbc, rom_code, ram_code;
		if (!gb_memory_game_fields(rom.data(), mbc, rom_code, ram_code)) return false;
		const size_t declared = size_t(0x8000) << rom_code;
		// Accept a complete game image or its erased, full-chip padding.
		// Never silently reinterpret additional game data as padding.
		if (rom.size() < declared || (rom.size() != declared && rom.size() != macronix_flash_size))
			return false;
		for (size_t i = declared; i < rom.size(); ++i)
			if (rom[i] != 0xFF) return false;
		gb_memory_encode_entry(map.data(), mbc, rom_code, ram_code, 0, 0);
	}
	else
	{
		// Menu record layout: slot, flash offset (128 KiB blocks), backup
		// offset (8 KiB blocks), flash blocks LE16, backup capacity LE16
		// (kilobits). Use the actual offsets, not a sequential packing guess.
		// See FlashGBX GBMemory.py and iceboy's NP cartridge documentation.
		constexpr size_t block = 0x20000, backup_block = 0x2000;
		constexpr unsigned ram_bytes[] = {0, 0x800, 0x2000, 0x8000, 0x10000, 0x20000};
		if (rom.size() != macronix_flash_size || !cartridge_header_fields_valid(rom.data()))
			return false;
		unsigned used_flash = 1, used_backup = 0;
		gb_memory_encode_entry(map.data(), 5, 2, 0, 0, 0);
		for (unsigned slot = 0; slot < 8; ++slot)
		{
			const auto* record = rom.data() + 0x1C000 + slot * stride;
			if (record[0] == 0xFF)
			{
				if (!slot) return false;
				continue;
			}
			const unsigned offset = record[1], backup = record[2];
			const unsigned blocks = unsigned(record[3]) | (unsigned(record[4]) << 8);
			const unsigned capacity = unsigned(record[5]) | (unsigned(record[6]) << 8);
			if (record[0] != slot) return false;
			if (!slot)
			{
				if (offset || blocks != 1 || capacity) return false;
				continue;
			}
			if (!offset || offset >= 8 || (blocks != 1 && blocks != 2 && blocks != 4) ||
				blocks > 8 - offset) return false;
			const unsigned flash_mask = ((1u << blocks) - 1) << offset;
			if (used_flash & flash_mask) return false;
			used_flash |= flash_mask;
			unsigned mbc, rom_code, ram_code;
			if (!gb_memory_game_fields(rom.data() + offset * block, mbc, rom_code, ram_code) ||
				(size_t(0x8000) << rom_code) > blocks * block) return false;
			unsigned backup_blocks;
			switch (capacity)
			{
			case 0: backup_blocks = 0; break;
			case 1: case 64: backup_blocks = 1; break;
			case 256: backup_blocks = 4; break;
			case 512: backup_blocks = 8; break;
			case 1024: backup_blocks = 16; break;
			default: return false;
			}
			const unsigned required = (ram_bytes[ram_code] + backup_block - 1) / backup_block;
			if (required > backup_blocks || (backup_blocks && (backup >= 16 || backup_blocks > 16 - backup)))
				return false;
			if (backup_blocks)
			{
				const unsigned mask = ((1u << backup_blocks) - 1) << backup;
				if (used_backup & mask) return false;
				used_backup |= mask;
			}
			gb_memory_encode_entry(map.data() + 3 * slot, mbc, blocks == 1 ? 2 : blocks == 2 ? 3 : 4,
				ram_code, offset * block, ram_code ? backup * backup_block : 0);
		}
	}
	next.gb_memory_map = std::move(map);
	next.gb_memory_map_inferred = true;
	next.bytes.resize(macronix_flash_size, 0xFF);
	return true;
}

static bool mmm01_type(uint8_t type)
{
	return cart_type_data[type].type == CART_TYPE::MMM01;
}

static bool mmm01_rom_size_valid(size_t size)
{
	return size >= 0x8000 && (size & (size - 1)) == 0;
}

// A physical MMM01 dump has its boot menu/header at the tail. Require a
// valid header checksum and fields there before overriding a front header
// (which may identify one of the contained games instead of the mapper).
static size_t mmm01_menu_base(const std::vector<uint8_t>& bytes)
{
	if (!mmm01_rom_size_valid(bytes.size())) return 0;
	const size_t tail = bytes.size() - 0x8000;
	const uint8_t* candidate = bytes.data() + tail;
	return mmm01_type(candidate[0x147]) && cartridge_header_fields_valid(candidate) ? tail : 0;
}

// Only the lifecycle wrapper reads current_rom and diagnostic options; the
// catalog caller passes an empty path and strict validation. No guest state
// is consulted by the shared preparation body.
static bool cart_prepare_file(const char* filename, hardware_request request, compatibility_request compatibility,
	const std::filesystem::path& active_rom, bool allow_invalid_header, prepared_cartridge* result,
	cart_file_info* info, std::stop_token stop, std::string* errors,
	const char* patch_filename = nullptr, std::filesystem::path* inspected_storage = nullptr)
{
	if (!valid_hardware_request(request, compatibility))
	{
		report_file_error(errors, "Compatibility override requires CGB hardware; omit the explicit DMG or SGB2 model.");
		return false;
	}
	if (filename == nullptr || !*filename)
	{
		report_file_error(errors, "No ROM path was supplied.");
		return false;
	}

	// SDL passes UTF-8 paths, including on Windows. Do not truncate paths.
	std::filesystem::path rom_path;
	try
	{
		rom_path = host_path_from_utf8(filename);
	}
	catch (const std::filesystem::filesystem_error& error)
	{
		report_file_error(errors, std::string("Invalid ROM path: ") + filename + " (" + error.what() + ")");
		return false;
	}
	std::error_code ec;
	rom_path = std::filesystem::absolute(rom_path, ec);
	if (ec) { report_file_error(errors, std::string("Invalid ROM path: ") + filename + " (" + ec.message() + ")"); return false; }
	// Check the selected name and its resolved target, but keep the original
	// path for the normal save-file naming convention.
	const auto resolved = std::filesystem::canonical(rom_path, ec);
	if (cartridge_save_filename(rom_path) || (!ec && cartridge_save_filename(resolved)))
	{
		report_file_error(errors, std::string("This is a save file, not a Game Boy ROM: ") + filename +
			". Select the game's ROM instead.");
		return false;
	}
	if (!std::filesystem::is_regular_file(rom_path, ec))
	{
		report_file_error(errors, std::string("Could not open ROM: ") + filename +
			" (not a regular file or inaccessible)");
		return false;
	}
	if (cartridge_sidecar_alias(rom_path, rom_path) ||
		cartridge_sidecar_alias(rom_path, active_rom))
	{
		report_file_error(errors, std::string("ROM path aliases a battery save or RTC file: ") + filename);
		return false;
	}
	std::filesystem::path patch_path;
	if (patch_filename && *patch_filename)
	{
		try { patch_path = std::filesystem::absolute(host_path_from_utf8(patch_filename), ec); }
		catch (const std::filesystem::filesystem_error&) { report_file_error(errors, "Invalid patch path."); return false; }
		if (ec || host_paths_alias(rom_path, patch_path) ||
			cartridge_sidecar_alias(patch_path, rom_path) || cartridge_sidecar_alias(patch_path, active_rom) ||
			host_paths_alias(patch_path, cart_sidecar_path(rom_path, cart_sidecar::state)) ||
			host_paths_alias(patch_path, cart_sidecar_path(rom_path, cart_sidecar::cheats)) ||
			(!active_rom.empty() && (host_paths_alias(patch_path, cart_sidecar_path(active_rom, cart_sidecar::state)) ||
				host_paths_alias(patch_path, cart_sidecar_path(active_rom, cart_sidecar::cheats)))))
		{
			report_file_error(errors, "Patch path aliases a ROM or cartridge sidecar.");
			return false;
		}
	}
	// The reserved virtual ROM must not be opened as an ordinary ROM.
	const auto parent = rom_path.parent_path();
	if (rom_path.filename() == "game.gb" && parent.parent_path().extension() == ".patches" &&
		host_rom_identity::valid_key(host_path_to_utf8(parent.filename())))
	{
		report_file_error(errors, "Select the original ROM and its patch, not a reserved variant pathname.");
		return false;
	}
	std::ifstream file(
		rom_path,
		std::ios::binary | std::ios::ate);

	if (!file.is_open())
	{
		report_file_error(errors, std::string("Could not open ROM: ") + filename);
		return false;
	}

	const std::streampos file_size = file.tellg();

	if (file_size < 0)
	{
		report_file_error(errors, std::string("Could not determine ROM size: ") + filename);
		return false;
	}

	if (file_size > std::streamoff(tpp1_max_rom_size))
	{
		report_file_error(errors, "ROM exceeds maximum supported size: " + std::string(filename));
		return false;
	}
	size_t size = static_cast<size_t>(file_size);

	// Minimum size required to contain the cartridge header.
	if (size < 0x150 && patch_path.empty())
	{
		report_file_error(errors, std::string("Invalid ROM (file is too small): ") + filename);
		return false;
	}

	// Check the extended header before allocating a potentially large ROM.
	// Ordinary cartridges retain the original limit; a diagnostic override
	// cannot turn a malformed or unknown TPP1 header into hardware.
	uint8_t prefix[0x154]{};
	file.seekg(0, std::ios::beg);
	const auto prefix_size = (std::min)(size, sizeof prefix);
	if (!file.read(reinterpret_cast<char*>(prefix), std::streamsize(prefix_size)))
	{
		report_file_error(errors, "Could not read ROM header: " + std::string(filename));
		return false;
	}
	bool is_tpp1 = patch_path.empty() && tpp1_signature(prefix);
	if (is_tpp1 && !tpp1_header_valid(prefix, size))
	{
		report_file_error(errors, "Invalid or unsupported TPP1 1.0 header/ROM size: " + std::string(filename));
		return false;
	}
	if ((patch_path.empty() && !is_tpp1 && size > MAX_CART_SIZE) ||
		(!patch_path.empty() && size > rom_patch::image_limit))
	{
		report_file_error(errors, std::string("ROM exceeds maximum supported size: ") + filename);
		return false;
	}

	// The old session is still intact, including battery-backed data.
	prepared_cartridge next;
	// Only TPP1 can exceed MAX_CART_SIZE. Its effective header is at zero
	// and it has no GB Memory map. For catalog inspection, stream the rest
	// through the same identity hash instead of allocating up to 1 GiB.
	const bool streaming = info && is_tpp1 && size > MAX_CART_SIZE;
	const size_t read_size = streaming ? sizeof prefix : size;
	try { next.bytes.resize(read_size); }
	catch (const std::exception&)
	{
		report_file_error(errors, "Insufficient memory for ROM: " + std::string(filename));
		return false;
	}
	file.seekg(0, std::ios::beg);
	file.read(reinterpret_cast<char*>(next.bytes.data()), static_cast<std::streamsize>(read_size));
	if (!file || static_cast<size_t>(file.gcount()) != read_size)
	{
		report_file_error(errors, std::string("Could not read complete ROM: ") + filename);
		return false;
	}
	if (!patch_path.empty())
	{
		std::string error;
		if (!rom_patch::load(patch_path, next.bytes, error))
		{
			report_file_error(errors, error + " " + host_path_to_utf8(patch_path));
			return false;
		}
		size = next.bytes.size();
		if (size < 0x150) { report_file_error(errors, "Patched ROM is too small."); return false; }
		is_tpp1 = tpp1_signature(next.bytes.data());
		if ((!is_tpp1 && size > MAX_CART_SIZE) || (is_tpp1 && !tpp1_header_valid(next.bytes.data(), size)))
		{
			report_file_error(errors, "Invalid patched ROM size or TPP1 header.");
			return false;
		}
	}
	if (tpp1_signature(next.bytes.data()) != is_tpp1 ||
		(is_tpp1 && !tpp1_header_valid(next.bytes.data(), size)))
	{
		report_file_error(errors, "ROM header changed while reading: " + std::string(filename));
		return false;
	}
	if (std::memcmp(next.bytes.data(), "GBSA", 4) == 0 ||
		std::memcmp(next.bytes.data(), "GBST", 4) == 0)
	{
		report_file_error(errors, std::string("This is a GoodBoy save state, not a Game Boy ROM: ") + filename);
		return false;
	}
	uint64_t content_hash = 0;
	if (streaming)
	{
		content_hash = state_storage::hash(next.bytes.data(), next.bytes.size());
		std::array<uint8_t, 64 * 1024> buffer{};
		size_t remaining = size - read_size;
		while (remaining)
		{
			if (stop.stop_requested()) return false;
			const size_t count = (std::min)(remaining, buffer.size());
			if (!file.read(reinterpret_cast<char*>(buffer.data()), std::streamsize(count)))
			{
				report_file_error(errors, "Could not read complete ROM: " + std::string(filename));
				return false;
			}
			content_hash = state_storage::hash_continue(content_hash, buffer.data(), count);
			remaining -= count;
		}
	}
	// Real hidden-sector dumps always take precedence over inference.
	// TPP1 explicitly identifies its mapper, never infer a GB Memory map.
	const auto stride = is_tpp1 ? 0 : gb_memory_menu_stride(next.bytes.data());
	const bool np_hint = !is_tpp1 && (gb_memory_filename_hint(rom_path) || stride != 0);
	if (!is_tpp1 && (size == macronix_flash_size || np_hint))
	{
		auto map_path = rom_path;
		map_path.replace_extension(".map");
		std::error_code map_error;
		const auto status = std::filesystem::symlink_status(map_path, map_error);
		if (status.type() != std::filesystem::file_type::not_found ||
			(map_error && map_error != std::errc::no_such_file_or_directory))
		{
			if (size != macronix_flash_size)
			{
				report_file_error(errors, "A genuine GB Memory map requires a complete 1 MiB flash dump.");
				return false;
			}
			auto save = rom_path; save.replace_extension(".sav");
			auto flash = rom_path; flash += ".flash";
			auto inferred = rom_path; inferred += ".flash.inferred";
			auto rtc = rom_path; rtc += ".rtc";
			auto states = rom_path; states += ".state";
			if (host_paths_alias(map_path, rom_path) || host_paths_alias(map_path, save) ||
				host_paths_alias(map_path, flash) || host_paths_alias(map_path, inferred) || host_paths_alias(map_path, rtc) || host_paths_alias(map_path, states))
			{
				report_file_error(errors, "GB Memory map aliases another cartridge file.");
				return false;
			}
			std::ifstream map(map_path, std::ios::binary | std::ios::ate);
			const auto length = map ? map.tellg() : std::streampos(-1);
			if (length != 128 && length != macronix_hidden_size)
			{
				report_file_error(errors, "GB Memory map must contain 128 or 256 bytes: " + host_path_to_utf8(map_path));
				return false;
			}
			next.gb_memory_map.assign(macronix_hidden_size, 0xFF);
			map.seekg(0);
			if (!map.read(reinterpret_cast<char*>(next.gb_memory_map.data()), std::streamsize(length)))
			{
				report_file_error(errors, "Could not read GB Memory map: " + host_path_to_utf8(map_path));
				return false;
			}
		}
	}
	if (next.gb_memory_map.empty() && np_hint)
	{
		if (!gb_memory_generate_map(next, stride))
		{
			report_file_error(errors, std::string("Cannot infer GB Memory mapping (unsupported header or inconsistent layout): ") +
				filename + ". Supply a complete flash dump and its genuine .map file.");
			return false;
		}
		if (!info) dbgprintf("GB Memory mapping generated from %s.\n", stride ? "menu table" : "game header");
	}
	const size_t menu_base = is_tpp1 ? 0 : next.gb_memory_map.empty() ? mmm01_menu_base(next.bytes) : gb_memory_boot_offset(next.gb_memory_map.data());
	// A genuine GB Memory map or a validated MMM01 menu must not be
	// mistaken for an extended header merely because bank zero contains BC.
	if (!is_tpp1 && next.gb_memory_map.empty() && next.bytes[menu_base + 0x147] == tpp1_type)
	{
		report_file_error(errors, "Invalid TPP1 identification bytes: " + std::string(filename));
		return false;
	}
	if (next.gb_memory_map.empty() && mmm01_type(next.bytes[menu_base + 0x147]) && !mmm01_rom_size_valid(size))
	{
		report_file_error(errors, std::string("Invalid MMM01 ROM size: ") + filename +
			" (expected a power of two, at least 32 KiB).");
		return false;
	}
	uint8_t tpp1_checksum = 0;
	if (is_tpp1)
		for (size_t i = 0x134; i <= 0x14C; ++i) tpp1_checksum = uint8_t(tpp1_checksum - next.bytes[i] - 1);
	if ((is_tpp1 ? tpp1_checksum != next.bytes[0x14D] :
		!cartridge_header_plausible(next.bytes.data() + menu_base)) && !allow_invalid_header)
	{
		report_file_error(errors, std::string("Invalid Game Boy cartridge header: ") + filename);
		return false;
	}
	next.path = std::move(rom_path);
	next.patch_path = std::move(patch_path);
	if (!next.patch_path.empty())
	{
		next.persistence_path = rom_patch::storage_path(next.path,
			host_rom_identity::rom_key(next.bytes.data(), next.bytes.size(), next.gb_memory_map));
		if (!rom_patch::storage_safe(next.persistence_path, next.path, next.patch_path, !info))
		{
			report_file_error(errors, "Cannot use isolated patched-ROM persistence directory: " +
				host_path_to_utf8(next.persistence_path.parent_path()));
			return false;
		}
		if (inspected_storage) *inspected_storage = next.persistence_path;
	}
	next.filename = filename;
	next.model = request;
	next.compatibility = compatibility;
	if (info)
	{
		if (stop.stop_requested()) return false;
		const auto* header = next.bytes.data() + menu_base;
		cart_file_info metadata;
		metadata.size = streaming ? size : next.bytes.size();
		metadata.content_hash = streaming ? content_hash : state_storage::hash(next.bytes.data(), next.bytes.size());
		if (!next.gb_memory_map.empty())
			metadata.map_hash = state_storage::hash(next.gb_memory_map.data(), next.gb_memory_map.size());
		const bool gb_memory = !next.gb_memory_map.empty();
		const uint8_t type = header[0x147], ram_code = header[0x149];
		const uint8_t features = is_tpp1 ? header[0x153] : 0;
		metadata.persistence.mapper = type;
		metadata.persistence.gb_memory = gb_memory;
		metadata.persistence.rtc = rtc_for(type, gb_memory, is_tpp1, features);
		if (battery_for(type, gb_memory, is_tpp1, features))
		{
			metadata.persistence.sram_size = ram_size_for(type, ram_code, gb_memory, is_tpp1,
				ram_banks_for(type, ram_code, gb_memory, is_tpp1, is_tpp1 ? header[0x152] : 0));
			if (gb_memory || type == 0x20)
				metadata.persistence.flash = next.gb_memory_map_inferred ?
					cart_flash_kind::inferred : cart_flash_kind::normal;
		}
		metadata.cgb_flag = header[0x143];
		metadata.sgb_enhanced = header[0x146] == 3 && header[0x14B] == 0x33;
		const size_t length = cartridge_supports_cgb(metadata.cgb_flag) ? 15 : 16;
		for (size_t i = 0; i < length && header[0x134 + i]; ++i)
		{
			const auto ch = header[0x134 + i];
			metadata.title += ch >= 32 && ch <= 126 ? char(ch) : '?';
		}
		while (!metadata.title.empty() && metadata.title.back() == ' ') metadata.title.pop_back();
		*info = std::move(metadata);
	}
	else *result = std::move(next);
	return true;
}

bool cart_prepare(const char* filename, hardware_request request, compatibility_request compatibility,
	prepared_cartridge& result, std::string* errors)
{
	return cart_prepare_file(filename, request, compatibility, current_rom,
		options::get("allow-invalid-header") != nullptr, &result, nullptr, {}, errors);
}

bool cart_prepare_patched(const char* filename, const char* patch, hardware_request request,
	compatibility_request compatibility, prepared_cartridge& result, std::string* errors)
{
	if (!patch || !*patch) { report_file_error(errors, "Select an IPS or BPS patch."); return false; }
	return cart_prepare_file(filename, request, compatibility, current_rom, false, &result, nullptr, {}, errors, patch);
}
bool cart_inspect_patched(const char* filename, const char* patch, cart_file_info& info,
	std::filesystem::path& persistence_path, std::string& error)
{
	if (!patch || !*patch) { error = "Select an IPS or BPS patch."; return false; }
	return cart_prepare_file(filename, hardware_request::automatic, compatibility_request::automatic,
		{}, false, nullptr, &info, {}, &error, patch, &persistence_path);
}
bool cart_inspect(const char* filename, cart_file_info& info, std::stop_token stop)
{
	// Collect errors locally rather than sending them to the emulation error
	// queue or console. The library summarizes skipped files per scan.
	std::string ignored;
	return !stop.stop_requested() && cart_prepare_file(filename, hardware_request::automatic,
		compatibility_request::automatic, {}, false, nullptr, &info, stop, &ignored);
}

bool cart_load(const char* filename, hardware_request request, compatibility_request compatibility)
{
	prepared_cartridge next;
	return cart_prepare(filename, request, compatibility, next) && cart_commit(std::move(next));
}

// The caller has stopped the previous session and saved it. Reset only
// cartridge power-on state here; SRAM is loaded by the normal core startup.
bool cart_commit(prepared_cartridge&& next, std::string* errors)
{
	const size_t size = next.bytes.size();
	if (size < 0x150 || size > tpp1_max_rom_size ||
		!valid_hardware_request(next.model, next.compatibility))
	{
		report_file_error(errors, "Invalid prepared ROM: " + next.filename);
		return false;
	}
	const bool is_gb_memory = !next.gb_memory_map.empty();
	const bool is_tpp1 = !is_gb_memory && tpp1_signature(next.bytes.data());
	if ((is_tpp1 && !tpp1_header_valid(next.bytes.data(), size)) ||
		(!is_tpp1 && size > MAX_CART_SIZE))
	{
		report_file_error(errors, "Invalid prepared TPP1/ROM size: " + next.filename);
		return false;
	}
	std::vector<uint8_t> new_tpp1_sram;
	if (is_tpp1)
	{
		try { new_tpp1_sram.resize(size_t(tpp1_ram_banks(next.bytes[0x152])) * 0x2000); }
		catch (const std::exception&)
		{
			report_file_error(errors, "Insufficient memory for TPP1 SRAM.");
			return false;
		}
	}
	if (is_gb_memory && (size != macronix_flash_size || next.gb_memory_map.size() != macronix_hidden_size))
	{
		report_file_error(errors, "Invalid prepared GB Memory cartridge.");
		return false;
	}
	const size_t menu_base = is_tpp1 ? 0 : is_gb_memory ? gb_memory_boot_offset(next.gb_memory_map.data()) : mmm01_menu_base(next.bytes);
	if (!is_tpp1 && !is_gb_memory && next.bytes[menu_base + 0x147] == tpp1_type)
	{
		report_file_error(errors, "Invalid prepared TPP1 identification bytes: " + next.filename);
		return false;
	}
	const bool is_mmm01 = !is_gb_memory && mmm01_type(next.bytes[menu_base + 0x147]);
	if (is_mmm01 && !mmm01_rom_size_valid(size))
	{
		report_file_error(errors, "Invalid MMM01 ROM size: " + next.filename);
		return false;
	}
	const auto request = next.model;
	const auto compatibility = next.compatibility;
	const char* filename = next.filename.c_str();
	cartridge_ir_detach();
	huc1_reset();
	memory_bus_reset_rumble();
	cartridge_mbc1_multicart = false;
	cartridge_mbc30 = false;
	cartridge_gb_memory = is_gb_memory;
	cartridge_tpp1 = is_tpp1;
	mbc7_detach();
	mbc6_detach();
	gb_camera_detach();
	memset(cartridge_data, 0, MAX_CART_SIZE);
	tpp1 = {};
	// Move the exact TPP1 image rather than copying up to 1 GiB. Keep
	// the legacy cartridge buffer and all other mapper paths unchanged.
	if (is_tpp1)
	{
		tpp1_rom = std::move(next.bytes);
		tpp1_sram = std::move(new_tpp1_sram);
	}
	else
	{
		std::vector<uint8_t>().swap(tpp1_rom);
		std::vector<uint8_t>().swap(tpp1_sram);
	}
	// Normalize old menu-first dumps to physical bank order. The source
	// file remains untouched and both layouts have the same state identity.
	if (is_tpp1) { /* Already moved, its exact size was validated. */ }
	else if (is_mmm01 && !menu_base && size > 0x8000)
	{
		memcpy(cartridge_data, next.bytes.data() + 0x8000, size - 0x8000);
		memcpy(cartridge_data + size - 0x8000, next.bytes.data(), 0x8000);
	}
	else
		memcpy(cartridge_data, next.bytes.data(), size);
	cartridge_header = reinterpret_cast<cart_header_struct*>(
		(is_tpp1 ? tpp1_rom.data() : cartridge_data) +
		(is_mmm01 ? size - 0x8000 : is_gb_memory ? menu_base : 0) + 0x100);
	if (is_gb_memory)
		memcpy(cartridge_data + size, next.gb_memory_map.data(), macronix_hidden_size);
	mmm01 = {};
	memset(eram, 0, ERAM_SIZE);
	rom_bank_number = 1;
	mbc1_bank_high = 0;
	ram_bank_number = 0;
	ram_enabled = false;
	rom_ram_mode_select = false;

	cartridge_rom_size = size;

	cartridge_loaded = true;

	// Use the file's actual bank count. The buffer is already zero-filled,
	// so an incomplete final 16 KiB bank is safely padded.
	cartridge_rom_bank_count = static_cast<uint32_t>((size + 0x3FFF) / 0x4000);

	const uint32_t declared_banks = is_tpp1 ? (2u << cartridge_header->rom_size) : rom_banks_from_size_code(cartridge_header->rom_size);
	const size_t declared_size = static_cast<size_t>(declared_banks) * 0x4000;

	if (!is_gb_memory && declared_size != cartridge_rom_size)
	{
		if (declared_banks == 0)
			dbgprintf("Warning: unknown ROM size header %.2X; file has %zu bytes. Using %u banks.\n",
				cartridge_header->rom_size, cartridge_rom_size,
				static_cast<unsigned>(cartridge_rom_bank_count));
		else
			dbgprintf("Warning: ROM size header %.2X declares %zu bytes; file has %zu bytes. Using %u banks.\n",
				cartridge_header->rom_size, declared_size, cartridge_rom_size,
				static_cast<unsigned>(cartridge_rom_bank_count));

		// Infer the effective standard size code for diagnostics only.
		// Do not modify the ROM's original header or checksum.
		for (uint8_t code = 0; code <= 0x54; ++code)
		{
			if (rom_banks_from_size_code(code) == cartridge_rom_bank_count)
			{
				dbgprintf("Effective ROM size code: %.2X\n", code);
				break;
			}
		}
	}

	cartridge_ram_bank_count = cart_get_ram_bank_count();

	const cart_type_info& cart_info =
		cart_type_data[cartridge_header->cartridge_type];

	cartridge_ram_size = ram_size_for(cartridge_header->cartridge_type, cartridge_header->ram_size,
		is_gb_memory, is_tpp1, cartridge_ram_bank_count);

	if (cartridge_ram_size > cart_sram_capacity())
	{
		report_file_error(errors, "Cartridge RAM exceeds maximum supported size: " + next.filename);

		cartridge_loaded = false;
		cartridge_rom_size = 0;
		cartridge_rom_bank_count = 0;
		cartridge_ram_size = 0;
		cartridge_ram_bank_count = 0;
		memory_bus_refresh_cartridge_mapping();

		return false;
	}

	current_source = std::move(next.path);
	current_patch = std::move(next.patch_path);
	current_rom = current_patch.empty() ? current_source : std::move(next.persistence_path);

	// Resolve only after the ROM has been successfully read and validated.
	current_hardware_model = resolve_hardware(request, cartridge_header->cgb_flag, compatibility);
	current_compatibility_request = compatibility;
	cgb_clock.reset(hardware_native_cgb(cartridge_header->cgb_flag));

	// MBC30 shares MBC3 header types but exposes an eighth ROM-bank bit
	// and a third RAM-bank bit. Infer its wiring once from the capacity.
	cartridge_mbc30 = !is_gb_memory && cart_info.type == CART_TYPE::MBC3 &&
		(cartridge_rom_bank_count > 128 || cartridge_ram_bank_count > 4);

	if (is_gb_memory)
	{
		gb_memory_reset(cartridge_data, next.gb_memory_map.data());
		macronix_set_inferred_map(next.gb_memory_map_inferred);
	}
	else
	{
		if (cart_info.type == CART_TYPE::MBC7) mbc7_reset(eram);
		if (cart_info.type == CART_TYPE::MBC6) mbc6_reset();
		if (cart_info.type == CART_TYPE::BANDAI_TAMA5) tama5_reset();
		if (cart_info.type == CART_TYPE::POCKET_CAMERA) gb_camera_reset(eram);
		if (cart_info.type == CART_TYPE::HUC1 || cart_info.type == CART_TYPE::HUC3) cartridge_ir_attach();
		if (cart_info.type == CART_TYPE::HUC3) huc3_reset();

		// Detect MBC1M multicart ROM layout.
		if (cart_info.type == CART_TYPE::MBC1 &&
			cartridge_rom_size >= 0x44000)
		{
			cartridge_mbc1_multicart =
				memcmp(cartridge_data + 0x0104,
					cartridge_data + 0x40104,
					0x30) == 0;
		}
	}
	memory_bus_refresh_cartridge_mapping();

	dbgprintf(
		"ROM %s loaded, size: %zu bytes\n",
		filename,
		cartridge_rom_size);

	return true;
}

void cart_close()
{
	cartridge_ir_detach();
	huc1_reset();
	memory_bus_reset_rumble();
	current_rom.clear();
	current_source.clear();
	current_patch.clear();
	cartridge_loaded = false;
	cartridge_gb_memory = false;
	cartridge_tpp1 = false;
	cartridge_header = reinterpret_cast<cart_header_struct*>(cartridge_data + 0x100);
	tpp1 = {};
	std::vector<uint8_t>().swap(tpp1_rom);
	std::vector<uint8_t>().swap(tpp1_sram);
	mmm01 = {};
	cartridge_rom_size = cartridge_ram_size = 0;
	cartridge_rom_bank_count = cartridge_ram_bank_count = 0;
	current_hardware_model = default_dmg_model;
	current_compatibility_request = compatibility_request::automatic;
	cgb_clock.reset(false);
	cartridge_mbc1_multicart = false;
	cartridge_mbc30 = false;
	mbc7_detach();
	mbc6_detach();
	gb_camera_detach();
	memory_bus_refresh_cartridge_mapping();
}
