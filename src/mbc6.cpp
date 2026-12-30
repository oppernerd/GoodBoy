#include "mbc6.h"
#include "cgb_clock.h"
#include "hardware_model.h"
#include "save_state.h"
#include "host_path.h"
#include "host_file_error.h"
#include <algorithm>
#include <array>
#include <fstream>

namespace
{
	// Macronix page-program and erase timings are nominal, independent
	// of CGB CPU double speed. Master oscillator ticks are twice LCD dots.
	constexpr uint32_t program_ticks = 8389;
	constexpr uint32_t erase_ticks = 50332;
	constexpr uint32_t sector_size = 128 * 1024;
	constexpr uint32_t page_size = 128;
	enum class flash_mode : uint8_t { array, id, hidden, buffer, hidden_buffer, status };
	enum class command_stage : uint8_t { first, second, command, extended_first, extended_second, extended_command };
	enum class operation : uint8_t { none, program, program_hidden, erase_sector, erase_chip, erase_hidden, protect, unprotect };

	struct hardware_state
	{
		uint8_t rom[2] = {2, 3};
		uint8_t ram[2] = {0, 1};
		bool select[2] = {};
		bool ram_enabled = false, flash_enabled = false, write_enabled = false;
		bool protected_zero = false;
		flash_mode mode = flash_mode::array;
		command_stage stage = command_stage::first;
		uint8_t extended = 0;
		uint8_t previous = 0x80; // no byte loaded into the page buffer yet
		std::array<uint8_t, page_size> page{};
		operation pending = operation::none;
		uint32_t address = 0, remaining = 0;
		bool include_zero = false;
	} state;

	std::array<uint8_t, mbc6_flash_size> flash;
	std::array<uint8_t, mbc6_hidden_size> hidden;
	const uint32_t* frame_clock = nullptr;
	uint64_t frame_base = 0, last_clock = 0;
	bool persistence_blocked = false;

	uint64_t now()
	{
		return hardware_is_cgb() ? cgb_clock.master_ticks :
			2 * (frame_base + (frame_clock ? *frame_clock : 0));
	}

	bool can_write_zero() { return state.write_enabled && !state.protected_zero; }
	uint32_t physical(unsigned window, uint16_t addr)
	{
		return uint32_t(state.rom[window] & 0x7F) * 0x2000u + (addr & 0x1FFF);
	}

	void complete()
	{
		switch (state.pending)
		{
		case operation::program:
			for (unsigned i = 0; i < page_size; ++i) flash[state.address + i] &= state.page[i];
			break;
		case operation::program_hidden:
			for (unsigned i = 0; i < page_size; ++i) hidden[state.address + i] &= state.page[i];
			break;
		case operation::erase_sector:
			std::fill_n(flash.begin() + state.address, sector_size, uint8_t(0xFF));
			break;
		case operation::erase_chip:
			std::fill(flash.begin() + (state.include_zero ? 0 : sector_size), flash.end(), uint8_t(0xFF));
			break;
		case operation::erase_hidden: hidden.fill(0xFF); break;
		case operation::protect: state.protected_zero = true; break;
		case operation::unprotect: state.protected_zero = false; break;
		default: break;
		}
		state.pending = operation::none;
		state.remaining = 0;
		state.address = 0;
		state.include_zero = false;
	}

	void schedule(operation op, uint32_t address, uint32_t ticks, bool include_zero = false)
	{
		state.mode = flash_mode::status;
		state.pending = op;
		state.address = address;
		state.remaining = ticks;
		state.include_zero = include_zero;
		last_clock = now();
	}

	void reset_command()
	{
		state.mode = flash_mode::array;
		state.stage = command_stage::first;
		state.extended = 0;
		state.previous = 0x80;
		state.page.fill(0xFF);
	}

	void begin_buffer(bool is_hidden)
	{
		state.mode = is_hidden ? flash_mode::hidden_buffer : flash_mode::buffer;
		state.previous = 0x80;
		state.page.fill(0xFF);
	}

	void write_buffer(uint32_t addr, uint8_t value)
	{
		const auto index = uint8_t(addr & (page_size - 1));
		if (index != state.previous)
		{
			state.page[index] = value;
			state.previous = index;
			return;
		}
		if (value == 0xF0) { reset_command(); return; }
		if (state.mode == flash_mode::hidden_buffer)
		{
			if (state.write_enabled)
				schedule(operation::program_hidden, addr & 0x80u, program_ticks);
			else reset_command();
		}
		else if (addr >= sector_size || can_write_zero())
			schedule(operation::program, addr & ~(page_size - 1), program_ticks);
		else state.mode = flash_mode::status;
		state.previous = 0x80;
	}

	void final_extended(uint32_t addr, uint8_t value)
	{
		const bool command_address = (addr & 0x7FFF) == 0x5555;
		switch (state.extended)
		{
		case 0x80:
			if (value == 0x10 && command_address)
				schedule(operation::erase_chip, 0, erase_ticks, can_write_zero());
			else if (value == 0x30)
			{
				if (addr >= sector_size || can_write_zero())
					schedule(operation::erase_sector, addr & ~(sector_size - 1), erase_ticks);
				else state.mode = flash_mode::status;
			}
			break;
		case 0x60:
			if (!state.write_enabled) break;
			if (value == 0x04 && command_address)
				schedule(operation::erase_hidden, 0, erase_ticks);
			else if (value == 0xE0 && command_address) begin_buffer(true);
			else if (addr < sector_size && (value == 0x20 || value == 0x40))
				schedule(value == 0x20 ? operation::protect : operation::unprotect, 0, program_ticks);
			break;
		case 0x77:
			if (value == 0x77 && command_address) state.mode = flash_mode::hidden;
			break;
		default: break;
		}
		state.extended = 0;
	}

	void decode_command(uint32_t addr, uint8_t value)
	{
		if (state.mode == flash_mode::buffer || state.mode == flash_mode::hidden_buffer)
		{
			write_buffer(addr, value);
			return;
		}
		if (value == 0xF0) { reset_command(); return; }
		// Unlock cycles use A0-A14 only; either mapped flash window
		// can supply each access, including the final sector address.
		const uint16_t key = uint16_t(addr & 0x7FFF);
		const bool first = key == 0x5555 && value == 0xAA;
		const bool second = key == 0x2AAA && value == 0x55;
		switch (state.stage)
		{
		case command_stage::first:
			if (first) state.stage = command_stage::second;
			return;
		case command_stage::second:
			state.stage = second ? command_stage::command : first ? command_stage::second : command_stage::first;
			return;
		case command_stage::command:
			state.stage = command_stage::first;
			if (key != 0x5555) return;
			if (value == 0x90) state.mode = flash_mode::id;
			else if (value == 0xA0) begin_buffer(false);
			else if (value == 0x80 || value == 0x60 || value == 0x77)
			{
				state.extended = value;
				state.stage = command_stage::extended_first;
			}
			return;
		case command_stage::extended_first:
			if (first) { state.stage = command_stage::extended_second; return; }
			break;
		case command_stage::extended_second:
			if (second) { state.stage = command_stage::extended_command; return; }
			break;
		case command_stage::extended_command:
			final_extended(addr, value);
			state.stage = command_stage::first;
			return;
		}
		state.extended = 0;
		state.stage = first ? command_stage::second : command_stage::first;
	}

	uint8_t read_value(uint32_t addr)
	{
		switch (state.mode)
		{
		case flash_mode::array: return flash[addr];
		case flash_mode::hidden: return hidden[addr & 0xFF];
		case flash_mode::id:
			switch (addr & 3)
			{
			case 0: return 0xC2;
			case 1: return 0x81;
			case 2: return addr < sector_size ? 0xC2 : 0;
			default: return 0xFF;
			}
		default:
		{
			const bool busy = state.remaining && now() - last_clock < state.remaining;
			const bool protected_zero = !busy && state.pending == operation::protect ? true :
				!busy && state.pending == operation::unprotect ? false : state.protected_zero;
			return uint8_t((busy ? 0 : 0x80) | (protected_zero ? 2 : 0));
		}
		}
	}

	std::filesystem::path flash_path(const std::filesystem::path& rom)
	{
		auto path = rom;
		path += ".flash";
		return path;
	}

	// Flash file is the main array, hidden array and persistent protection
	// byte, all independent of the ROM and of the 32 KiB SRAM sidecar.
	constexpr size_t flash_file_size = mbc6_flash_size + mbc6_hidden_size + 1;
}

void mbc6_reset()
{
	state = {};
	flash.fill(0xFF);
	hidden.fill(0xFF);
	state.page.fill(0xFF);
	frame_clock = nullptr;
	frame_base = last_clock = 0;
	persistence_blocked = false;
}

void mbc6_detach() { frame_clock = nullptr; }
void mbc6_bind_frame_clock(const uint32_t& clock)
{
	frame_clock = &clock;
	frame_base = 0;
	last_clock = now();
}

void mbc6_frame_boundary(uint32_t clocks)
{
	mbc6_synchronize();
	frame_base += clocks;
}

void mbc6_synchronize()
{
	if (!state.remaining) return;
	const auto current = now();
	const auto elapsed = current - last_clock;
	last_clock = current;
	state.remaining -= uint32_t((std::min)(elapsed, uint64_t(state.remaining)));
	if (!state.remaining) complete();
}

mbc6_mapping_change mbc6_write_control(uint16_t addr, uint8_t value)
{
	switch (addr >> 10)
	{
	case 0:
		state.ram_enabled = (value & 15) == 10;
		return mbc6_mapping_change::ram;
	case 1: case 2:
		state.ram[(addr >> 10) - 1] = uint8_t(value & 7);
		return mbc6_mapping_change::ram;
	case 3:
		state.flash_enabled = (value & 1) != 0;
		return mbc6_mapping_change::rom;
	case 4:
		if (addr == 0x1000) state.write_enabled = (value & 1) != 0;
		break;
	case 8: case 9: case 12: case 13:
		state.rom[(addr >> 12) & 1] = value;
		return mbc6_mapping_change::rom;
	case 10: case 11: case 14: case 15:
		state.select[(addr >> 12) & 1] = (value & 8) != 0;
		return mbc6_mapping_change::rom;
	default: break;
	}
	return mbc6_mapping_change::none;
}
uint8_t mbc6_rom_bank(unsigned window) { return state.rom[window]; }
bool mbc6_flash_selected(unsigned window) { return state.select[window]; }
bool mbc6_flash_mapped(unsigned window)
{
	return state.select[window] && state.flash_enabled && !(state.rom[window] & 0x80);
}
bool mbc6_ram_enabled() { return state.ram_enabled; }
uint8_t mbc6_ram_bank(unsigned window) { return state.ram[window]; }
uint8_t mbc6_read_flash(unsigned window, uint16_t addr)
{
	mbc6_synchronize();
	return read_value(physical(window, addr));
}
uint8_t mbc6_peek_flash(unsigned window, uint16_t addr) { return read_value(physical(window, addr)); }
uint8_t mbc6_peek_physical_flash(uint32_t addr) { return flash[addr]; }
void mbc6_write_flash(unsigned window, uint16_t addr, uint8_t value)
{
	if (!mbc6_flash_mapped(window)) return;
	mbc6_synchronize();
	if (!state.remaining) decode_command(physical(window, addr), value);
}

bool mbc6_flash_alias(const std::filesystem::path& rom)
{
	const auto path = flash_path(rom);
	auto sram = rom; sram.replace_extension(".sav");
	auto rtc = rom; rtc += ".rtc";
	auto states = rom; states += ".state";
	return host_paths_alias(path, rom) || host_paths_alias(path, sram) ||
		host_paths_alias(path, rtc) || host_paths_alias(path, states);
}

void mbc6_load_flash(const std::filesystem::path& rom, std::string* errors)
{
	const auto path = flash_path(rom);
	if (mbc6_flash_alias(rom))
	{
		persistence_blocked = true;
		report_file_error(errors, "Flash path aliases the ROM or another save file: " + host_path_to_utf8(path));
		return;
	}
	std::ifstream in(path, std::ios::binary | std::ios::ate);
	if (!in)
	{
		std::error_code ec;
		const auto status = std::filesystem::symlink_status(path, ec);
		if (status.type() == std::filesystem::file_type::not_found &&
			(!ec || ec == std::errc::no_such_file_or_directory)) return;
	}
	else if (in.tellg() == std::streamoff(flash_file_size))
	{
		in.seekg(std::streamoff(flash_file_size - 1));
		char protect = 0;
		if (in.get(protect) && (protect == 0 || protect == 1))
		{
			in.seekg(0);
			if (in.read(reinterpret_cast<char*>(flash.data()), std::streamsize(flash.size())) &&
				in.read(reinterpret_cast<char*>(hidden.data()), std::streamsize(hidden.size())))
			{
				state.protected_zero = protect == 1;
				return;
			}
		}
	}
	flash.fill(0xFF);
	hidden.fill(0xFF);
	persistence_blocked = true;
	report_file_error(errors, "Invalid or unreadable MBC6 flash file (will not overwrite): " + host_path_to_utf8(path));
}

void mbc6_save_flash(const std::filesystem::path& rom, std::string* errors)
{
	mbc6_synchronize();
	const auto path = flash_path(rom);
	if (persistence_blocked) return;
	if (mbc6_flash_alias(rom))
	{
		report_file_error(errors, "Flash path aliases the ROM or another save file: " + host_path_to_utf8(path));
		return;
	}
	auto temporary = path; temporary += ".tmp";
	std::error_code ec;
	if (!std::filesystem::create_directory(temporary, ec))
	{
		report_file_error(errors, "Cannot start MBC6 flash save: " + host_path_to_utf8(temporary));
		return;
	}
	const auto file = temporary / "flash";
	{
		std::ofstream out(file, std::ios::binary);
		out.write(reinterpret_cast<const char*>(flash.data()), std::streamsize(flash.size()));
		out.write(reinterpret_cast<const char*>(hidden.data()), std::streamsize(hidden.size()));
		out.put(state.protected_zero ? char(1) : char(0));
		out.close();
		if (out) std::filesystem::rename(file, path, ec);
		else ec = std::make_error_code(std::errc::io_error);
	}
	if (ec) report_file_error(errors, "Could not replace MBC6 flash file: " + host_path_to_utf8(path));
	std::error_code cleanup;
	std::filesystem::remove(file, cleanup);
	std::filesystem::remove(temporary, cleanup);
}

void mbc6_state_fields(state_archive& ar)
{
	if (ar.saving()) mbc6_synchronize();
	ar(state.rom, state.select, state.ram_enabled, state.flash_enabled, state.write_enabled, state.protected_zero);
	for (auto& bank : state.ram) ar.bounded(bank, uint8_t(7));
	flash_mode mode = state.mode;
	ar.checked(state.mode, [&](flash_mode v) { mode = v; return v <= flash_mode::status; });
	ar.bounded(state.stage, command_stage::extended_command);
	ar.checked(state.extended, [](uint8_t v) { return v == 0 || v == 0x60 || v == 0x77 || v == 0x80; });
	ar.bounded(state.previous, uint8_t(0x80));
	ar.ram(state.page.data(), state.page.size());
	// Cross-validate operation and address before committing any payload.
	operation pending = state.pending;
	uint32_t addr = state.address, remaining = state.remaining;
	ar.checked(state.pending, [&](operation op) { pending = op; return op <= operation::unprotect; });
	ar.checked(state.address, [&](uint32_t a) { addr = a; return a < mbc6_flash_size; });
	ar.checked(state.remaining, [&](uint32_t n) { remaining = n; return n <= erase_ticks; });
	ar.require((pending == operation::none) == (remaining == 0));
	if (remaining) ar.require(mode == flash_mode::status);
	if (pending == operation::program) ar.require((addr & (page_size - 1)) == 0);
	if (pending == operation::program_hidden) ar.require(addr == 0 || addr == 0x80);
	if (pending == operation::erase_sector) ar.require((addr & (sector_size - 1)) == 0);
	if (ar.loading() && ar.good())
	{
		state.pending = pending;
		state.address = addr;
		state.remaining = remaining;
		last_clock = now();
	}
	ar(state.include_zero);
	ar.ram(flash.data(), flash.size());
	ar.ram(hidden.data(), hidden.size());
}
