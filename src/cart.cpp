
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
#include "tama5.h"
#include "mmm01.h"
#include "gb_camera.h"
#include "huc1.h"
#include "huc3.h"

#include <iostream>
#include <fstream>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include "rtc.h"
static std::filesystem::path current_rom;

const std::filesystem::path& cart_rom_path() { return current_rom; }

uint8_t cartridge_data[MAX_CART_SIZE] = {};
bool cartridge_loaded = false;
bool cartridge_mbc1_multicart = false;
bool cartridge_mbc30 = false;

size_t cartridge_rom_size = 0;
uint16_t cartridge_rom_bank_count = 0;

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

uint16_t cart_get_rom_bank_count()
{
	return cartridge_loaded ? cartridge_rom_bank_count : 0;
}

uint16_t cart_get_ram_bank_count()
{
	if (!cartridge_loaded || cartridge_header->cartridge_type == 0x22 || cartridge_header->cartridge_type == 0xFD)
		return 0; // MBC7 EEPROM and TAMA5 mailbox RAM are not banked SRAM.

	if (cartridge_header->cartridge_type == 0xFC) return 16;
	if (cartridge_header->cartridge_type == 0x20) return 4; // 32 KiB, decoded as eight 4 KiB banks
	if (cartridge_header->cartridge_type == 0x0B) return 0;

	switch (cartridge_header->ram_size)
	{
	case 0x01: return 1;  // Legacy 2 KiB
	case 0x02: return 1;  // 8 KiB
	case 0x03: return 4;  // 32 KiB
	case 0x04: return 16; // 128 KiB
	case 0x05: return 8;  // 64 KiB
	default:   return 0;
	}
}

// Battery-backed cartridge types (MBC1/2/3/5)
bool cart_has_battery()
{
	if (!cartridge_loaded) return false;
	uint8_t t = cartridge_header->cartridge_type;
	return t == 0x03 || t == 0x06 || t == 0x09 || t == 0x0D ||
		t == 0x0F || t == 0x10 || t == 0x13 || t == 0x1B ||
		t == 0x1E || t == 0x1C || t == 0x1D || t == 0x22 || t == 0x20 ||
		t == 0xFC || t == 0xFD || t == 0xFE || t == 0xFF;
}

void cart_load_sram(std::string* errors)
{
	if (cartridge_header->cartridge_type == 0x20 && !current_rom.empty())
	{
		mbc6_load_flash(current_rom, errors);
		if (mbc6_flash_alias(current_rom)) return;
	}
	if (cartridge_ram_size == 0 ||
		cartridge_ram_size > ERAM_SIZE  ||
		current_rom.empty())
	{
		return;
	}

	auto sav_path = current_rom;
	sav_path.replace_extension(".sav");
	if (host_paths_alias(current_rom, sav_path))
	{
		report_file_error(errors, "SRAM path points to the ROM file: " + host_path_to_utf8(sav_path));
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

	if (!file.read(reinterpret_cast<char*>(eram),
		static_cast<std::streamsize>(cartridge_ram_size)))
	{
		report_file_error(errors, "Could not read SRAM file: " + host_path_to_utf8(sav_path));
	}

	dbgprintf("SRAM bytes loaded: %lld / %u\n",
		static_cast<long long>(file.gcount()),
		static_cast<unsigned>(cartridge_ram_size));

}
void cart_save_sram(std::string* errors)
{
	// Settle elapsed cartridge work before saving battery-backed storage.
	if (cartridge_header->cartridge_type == 0x22) mbc7_synchronize();
	if (cartridge_header->cartridge_type == 0x20 && !current_rom.empty())
	{
		mbc6_save_flash(current_rom, errors);
		if (mbc6_flash_alias(current_rom)) return;
	}
	if (cartridge_header->cartridge_type == 0xFC) gb_camera_synchronize();

	if (cartridge_ram_size == 0 ||
		cartridge_ram_size > ERAM_SIZE ||
		current_rom.empty())
		return;

	auto sav_path = current_rom;
	sav_path.replace_extension(".sav");
	if (host_paths_alias(current_rom, sav_path))
	{
		report_file_error(errors, "SRAM path points to the ROM file: " + host_path_to_utf8(sav_path));
		return;
	}
	dbgprintf("Saving persistent SRAM: %s.\n", host_path_to_utf8(sav_path).c_str());

	std::ofstream file(sav_path, std::ios::binary);

	if (!file.is_open())
	{
		report_file_error(errors, "Could not open SRAM file for writing: " + host_path_to_utf8(sav_path));
		return;
	}

	if (!file.write(reinterpret_cast<const char*>(eram),
		static_cast<std::streamsize>(cartridge_ram_size)))
	{
		report_file_error(errors, "Could not write SRAM file: " + host_path_to_utf8(sav_path));
		return;
	}

	file.close();

	if (!file)
	{
		report_file_error(errors, "Could not flush or close SRAM file: " + host_path_to_utf8(sav_path));
		return;
	}

	dbgprintf("SRAM bytes saved: %u\n",
		static_cast<unsigned>(cartridge_ram_size));
}

bool cart_has_rtc()
{
	if (!cartridge_loaded)
		return false;

	const uint8_t type = cartridge_header->cartridge_type;

	return type == 0x0F || type == 0x10 || type == 0xFD || type == 0xFE;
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
		].readable_name, cartridge_mbc30 ? "; MBC30" : "");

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
	for (const char* suffix : {".sav", ".srm", ".sram", ".eep", ".eeprom", ".rtc", ".state", ".gbst", ".flash"})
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
	return host_paths_alias(candidate, save) || host_paths_alias(candidate, rtc) || host_paths_alias(candidate, flash);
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

bool cart_prepare(const char* filename, hardware_request request, compatibility_request compatibility, prepared_cartridge& result, std::string* errors)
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
		cartridge_sidecar_alias(rom_path, current_rom))
	{
		report_file_error(errors, std::string("ROM path aliases a battery save or RTC file: ") + filename);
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

	const size_t size =
		static_cast<size_t>(file_size);

	// Minimum size required to contain the cartridge header.
	if (size < 0x150)
	{
		report_file_error(errors, std::string("Invalid ROM (file is too small): ") + filename);
		return false;
	}

	if (size > MAX_CART_SIZE)
	{
		report_file_error(errors, std::string("ROM exceeds maximum supported size: ") + filename);
		return false;
	}

	// The old session is still intact, including battery-backed data.
	prepared_cartridge next;
	next.bytes.resize(size);
	file.seekg(0, std::ios::beg);
	file.read(reinterpret_cast<char*>(next.bytes.data()), static_cast<std::streamsize>(size));
	if (!file || static_cast<size_t>(file.gcount()) != size)
	{
		report_file_error(errors, std::string("Could not read complete ROM: ") + filename);
		return false;
	}
	if (std::memcmp(next.bytes.data(), "GBSA", 4) == 0 ||
		std::memcmp(next.bytes.data(), "GBST", 4) == 0)
	{
		report_file_error(errors, std::string("This is a GoodBoy save state, not a Game Boy ROM: ") + filename);
		return false;
	}
	const size_t menu_base = mmm01_menu_base(next.bytes);
	if (mmm01_type(next.bytes[menu_base + 0x147]) && !mmm01_rom_size_valid(size))
	{
		report_file_error(errors, std::string("Invalid MMM01 ROM size: ") + filename +
			" (expected a power of two, at least 32 KiB).");
		return false;
	}
	if (!cartridge_header_plausible(next.bytes.data() + menu_base) && !options::get("allow-invalid-header"))
	{
		report_file_error(errors, std::string("Invalid Game Boy cartridge header: ") + filename);
		return false;
	}
	next.path = std::move(rom_path);
	next.filename = filename;
	next.model = request;
	next.compatibility = compatibility;
	result = std::move(next);
	return true;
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
	if (size < 0x150 || size > MAX_CART_SIZE ||
		!valid_hardware_request(next.model, next.compatibility))
	{
		report_file_error(errors, "Invalid prepared ROM: " + next.filename);
		return false;
	}
	const size_t menu_base = mmm01_menu_base(next.bytes);
	const bool is_mmm01 = mmm01_type(next.bytes[menu_base + 0x147]);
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
	mbc7_detach();
	mbc6_detach();
	gb_camera_detach();
	memset(cartridge_data, 0, MAX_CART_SIZE);
	// Normalize old menu-first dumps to physical bank order. The source
	// file remains untouched and both layouts have the same state identity.
	if (is_mmm01 && !menu_base && size > 0x8000)
	{
		memcpy(cartridge_data, next.bytes.data() + 0x8000, size - 0x8000);
		memcpy(cartridge_data + size - 0x8000, next.bytes.data(), 0x8000);
	}
	else
		memcpy(cartridge_data, next.bytes.data(), size);
	cartridge_header = reinterpret_cast<cart_header_struct*>(
		cartridge_data + (is_mmm01 ? size - 0x8000 : 0) + 0x100);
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
	cartridge_rom_bank_count = static_cast<uint16_t>((size + 0x3FFF) / 0x4000);

	const uint16_t declared_banks = rom_banks_from_size_code(cartridge_header->rom_size);
	const size_t declared_size = static_cast<size_t>(declared_banks) * 0x4000;

	if (declared_size != cartridge_rom_size)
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

	if (cart_info.type == CART_TYPE::MBC2)
	{
		// 512 individually addressable 4-bit RAM cells.
		cartridge_ram_size = mbc2_ram_size;
	}
	else if (cart_info.type == CART_TYPE::MBC6)
		cartridge_ram_size = mbc6_sram_size;
	else if (cart_info.type == CART_TYPE::BANDAI_TAMA5)
		cartridge_ram_size = tama5_ram_size;
	else if (cart_info.type == CART_TYPE::MBC7)
	{
		// 128 words, independent of the legacy SRAM-size header.
		cartridge_ram_size = mbc7_eeprom_size;
	}
	else if (cart_info.type == CART_TYPE::POCKET_CAMERA)
		cartridge_ram_size = 16 * 0x2000u;
	else if (cartridge_header->cartridge_type == 0x0B)
		cartridge_ram_size = 0;
	else if (cartridge_header->ram_size == 0x01)
	{
		// Legacy 2 KiB SRAM.
		cartridge_ram_size = 0x0800;
	}
	else
	{
		cartridge_ram_size =
			cartridge_ram_bank_count * 0x2000u;
	}

	if (cartridge_ram_size > ERAM_SIZE)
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

	current_rom = std::move(next.path);

	// Resolve only after the ROM has been successfully read and validated.
	current_hardware_model = resolve_hardware(request, cartridge_header->cgb_flag, compatibility);
	current_compatibility_request = compatibility;
	cgb_clock.reset(hardware_native_cgb(cartridge_header->cgb_flag));

	// MBC30 shares MBC3 header types but exposes an eighth ROM-bank bit
	// and a third RAM-bank bit. Infer its wiring once from the capacity.
	cartridge_mbc30 = cart_info.type == CART_TYPE::MBC3 &&
		(cartridge_rom_bank_count > 128 || cartridge_ram_bank_count > 4);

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
	cartridge_loaded = false;
	cartridge_header = reinterpret_cast<cart_header_struct*>(cartridge_data + 0x100);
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
