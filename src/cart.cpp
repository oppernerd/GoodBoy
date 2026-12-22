
#include "cart.h"
#include "cart_type.h"
#include "memory_bus.h"

#include <iostream>
#include <fstream>
#include <cstdio>
#include <cstring>
#include <Windows.h>
#include <commdlg.h>
#include "rtc.h"
char current_rom[MAX_PATH] = { 0 };

char runtime_path_buffer[MAX_PATH];

uint8_t cartridge_data[MAX_CART_SIZE] = {};
bool cartridge_loaded = false;
bool cartridge_mbc1_multicart = false;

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
	if (!cartridge_loaded)
		return 0;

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

// --------------------------------------------------
// RUNTIME PATH
// --------------------------------------------------

bool get_runtime_path()
{
	if (GetCurrentDirectoryA(MAX_PATH, runtime_path_buffer) == 0)
	{
		return false;
	}

	return true;
}

// Battery-backed cartridge types (MBC1/2/3/5)
bool cart_has_battery()
{
	if (!cartridge_loaded) return false;
	uint8_t t = cartridge_header->cartridge_type;
	return t == 0x03 || t == 0x06 || t == 0x09 || t == 0x0D ||
		t == 0x0F || t == 0x10 || t == 0x13 || t == 0x1B ||
		t == 0x1E || t == 0x1C || t == 0x1D || t == 0x22 ||
		t == 0xFF; // extend as you add more MBC types
}

static void make_sav_path(const char* rom_path, char* out, size_t out_size)
{
	strncpy_s(out, out_size, rom_path, _TRUNCATE);

	char* filename = out;

	for (char* p = out; *p; ++p)
		if (*p == '\\' || *p == '/')
			filename = p + 1;

	char* dot = strrchr(filename, '.');

	if (dot)
		strcpy_s(dot, out_size - (dot - out), ".sav");
	else
		strcat_s(out, out_size, ".sav");
}

void cart_load_sram()
{
	if (cartridge_ram_size == 0 ||
		cartridge_ram_size > ERAM_SIZE  ||
		strlen(current_rom) == 0)
	{
		return;
	}

	char sav_path[MAX_PATH];
	make_sav_path(current_rom, sav_path, sizeof(sav_path));

	printf("Loading persistent SRAM: %s\n", sav_path);

	std::ifstream file(sav_path,
		std::ios::binary | std::ios::ate);

	if (!file.is_open())
	{
		printf("SRAM file could not be opened.\n");
		return;
	}

	const std::streamoff file_size = file.tellg();

	printf("SRAM file size: %lld bytes\n",
		static_cast<long long>(file_size));

	if (file_size != cartridge_ram_size)
	{
		printf("SRAM file size mismatch!\n");
		return;
	}

	file.seekg(0, std::ios::beg);

	if (!file.read(reinterpret_cast<char*>(eram),
		static_cast<std::streamsize>(cartridge_ram_size)))
	{
		printf("SRAM read failed!\n");
	}

	printf("SRAM bytes loaded: %lld / %u\n",
		static_cast<long long>(file.gcount()),
		static_cast<unsigned>(cartridge_ram_size));

}
void cart_save_sram()
{

	if (cartridge_ram_size == 0 ||
		cartridge_ram_size > ERAM_SIZE ||
		strlen(current_rom) == 0)
		return;

	char sav_path[MAX_PATH];
	make_sav_path(current_rom, sav_path, sizeof(sav_path));
	printf("Saving persistent SRAM: %s.\n", sav_path);

	std::ofstream file(sav_path, std::ios::binary);

	if (!file.is_open())
	{
		printf("SRAM file could not be opened.\n");
		return;
	}

	if (!file.write(reinterpret_cast<const char*>(eram),
		static_cast<std::streamsize>(cartridge_ram_size)))
	{
		printf("SRAM write failed!\n");
		return;
	}

	file.close();

	if (!file)
	{
		printf("SRAM file flush or close failed!\n");
		return;
	}

	printf("SRAM bytes saved: %u\n",
		static_cast<unsigned>(cartridge_ram_size));
}

bool cart_has_rtc()
{
	if (!cartridge_loaded)
		return false;

	const uint8_t type = cartridge_header->cartridge_type;

	return type == 0x0F || type == 0x10;
}

// --------------------------------------------------
// OPEN ROM DIALOG
// --------------------------------------------------

bool cart_open_file()
{
	if (!get_runtime_path())
		return false;

	char filename[MAX_PATH] = {};

	OPENFILENAMEA ofn = {};

	ofn.lStructSize = sizeof(ofn);
	ofn.hwndOwner = NULL;
	ofn.lpstrFilter =
		"GB ROM Files\0*.gb;*.gbc\0All Files\0*.*\0";
	ofn.lpstrFile = filename;
	ofn.lpstrInitialDir = runtime_path_buffer;
	ofn.nMaxFile = MAX_PATH;
	ofn.lpstrTitle = "Select a ROM file";
	ofn.Flags = OFN_DONTADDTORECENT |
		OFN_FILEMUSTEXIST |
		OFN_PATHMUSTEXIST;

	if (GetOpenFileNameA(&ofn))
	{
		return cart_load(filename);
	}

	return false;
}

// --------------------------------------------------
// PRINT CARTRIDGE INFO
// --------------------------------------------------

void cart_print_info()
{
	if (!cartridge_loaded)
		return;

	printf("Entry point: %.2X%.2X%.2X%.2X\n",
		cartridge_header->entry_point[0],
		cartridge_header->entry_point[1],
		cartridge_header->entry_point[2],
		cartridge_header->entry_point[3]);

	printf("Title: %.*s\n",
		15,
		reinterpret_cast<const char*>(
			cartridge_header->title));

	printf("CGB Flag: %.2X\n",
		cartridge_header->cgb_flag);

	printf("New Licensee code: %.2X%.2X\n",
		cartridge_header->new_licensee_code[0],
		cartridge_header->new_licensee_code[1]);

	printf("SGB Flag: %.2X\n",
		cartridge_header->sgb_flag);

	printf("Type: %.2X (%s)\n",
		cartridge_header->cartridge_type,
		cart_type_data[
			cartridge_header->cartridge_type
		].readable_name);

	printf("ROM Size: %.2X\n",
		cartridge_header->rom_size);

	printf("RAM Size: %.2X\n",
		cartridge_header->ram_size);

	printf("Actual ROM size: %zu bytes\n",
		cartridge_rom_size);

	printf("Cartridge RAM size: %zu bytes\n",
		cartridge_ram_size);
	printf("ROM banks: %u\n",
		cartridge_rom_bank_count);
	printf("RAM banks: %u\n",
		cartridge_ram_bank_count);

	printf("Destination code: %.2X\n",
		cartridge_header->destination_code);

	printf("Old Licensee code: %.2X\n",
		cartridge_header->old_licensee_code);

	printf("Version: %.2X\n",
		cartridge_header->mask_rom_version_number);

	printf("Header Checksum: %.2X\n",
		cartridge_header->header_checksum);

	printf("Global Checksum: %.2X%.2X\n",
		cartridge_header->global_checksum_hi,
		cartridge_header->global_checksum_lo);
}

// --------------------------------------------------
// LOAD ROM
// --------------------------------------------------

bool cart_load(const char* filename)
{
	if (filename == nullptr)
		return false;

	std::ifstream file(
		filename,
		std::ios::binary | std::ios::ate);

	if (!file.is_open())
	{
		printf("Failed to load file %s\n", filename);
		return false;
	}

	const std::streampos file_size = file.tellg();

	if (file_size < 0)
	{
		printf("Failed to determine ROM size.\n");
		return false;
	}

	const size_t size =
		static_cast<size_t>(file_size);

	// Minimum size required to contain the cartridge header.
	if (size < 0x150)
	{
		printf("Invalid ROM: file is too small.\n");
		return false;
	}

	if (size > MAX_CART_SIZE)
	{
		printf("ROM exceeds maximum supported size.\n");
		return false;
	}

	// Clear previous cartridge data.
	memory_bus_reset_rumble();
	cartridge_mbc1_multicart = false;
	memset(cartridge_data, 0, MAX_CART_SIZE);

	file.seekg(0, std::ios::beg);

	file.read(
		reinterpret_cast<char*>(cartridge_data),
		static_cast<std::streamsize>(size));

	if (!file || static_cast<size_t>(file.gcount()) != size)
	{
		printf("Failed to read complete ROM.\n");

		cartridge_loaded = false;
		cartridge_rom_size = 0;
		cartridge_rom_bank_count = 0;
		memory_bus_refresh_cartridge_mapping();

		return false;
	}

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
			printf("Warning: unknown ROM size header %.2X; file has %zu bytes. Using %u banks.\n",
				cartridge_header->rom_size, cartridge_rom_size,
				static_cast<unsigned>(cartridge_rom_bank_count));
		else
			printf("Warning: ROM size header %.2X declares %zu bytes; file has %zu bytes. Using %u banks.\n",
				cartridge_header->rom_size, declared_size, cartridge_rom_size,
				static_cast<unsigned>(cartridge_rom_bank_count));

		// Infer the effective standard size code for diagnostics only.
		// Do not modify the ROM's original header or checksum.
		for (uint8_t code = 0; code <= 0x54; ++code)
		{
			if (rom_banks_from_size_code(code) == cartridge_rom_bank_count)
			{
				printf("Effective ROM size code: %.2X\n", code);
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
		cartridge_ram_size = 0x0200;
	}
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
		printf("Cartridge RAM exceeds maximum supported size.\n");

		cartridge_loaded = false;
		cartridge_rom_size = 0;
		cartridge_rom_bank_count = 0;
		cartridge_ram_size = 0;
		cartridge_ram_bank_count = 0;
		memory_bus_refresh_cartridge_mapping();

		return false;
	}

	strncpy_s(current_rom, sizeof(current_rom),
		filename, _TRUNCATE);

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

	printf(
		"ROM %s loaded, size: %zu bytes\n",
		filename,
		cartridge_rom_size);

	return true;
}

void cart_close()
{
	memory_bus_reset_rumble();
	strcpy_s(current_rom, "");
	cartridge_mbc1_multicart = false;
	memory_bus_refresh_cartridge_mapping();
}
