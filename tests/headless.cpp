// Test-only executable. Build the production core in this translation unit
// so the test driver can use its existing frame-step delivery gate. No test
// branches, additional counters or hooks are needed in the shipped emulator.
#define SDL_MAIN_HANDLED
#include <SDL3/SDL_main.h>
// Resolved through the separate production checkout's src include directory.
#include "emulator_core.cpp"
#include <algorithm>
#include <array>
#include <cstdlib>
#include <iostream>
#include <iomanip>
#include <limits>
#include <string_view>

extern uint8_t cpu_halt_count;
extern bool cpu_crashed;

int main(int argc, char** argv)
{
	// One ROM in a fresh process, with a scratch working directory.
	if (argc != 5 && argc != 6)
	{
		std::cerr << "Usage: GoodBoyRegression ROM MODEL(0-12) DOTS register|register-serial|micro [wram]\n";
		return 2;
	}
	char* end = nullptr;
	const auto model = std::strtol(argv[2], &end, 10);
	if (*end || model < 0 || model > 12) return 2;
	const auto budget = std::strtoull(argv[3], &end, 10);
	if (*end || !budget || budget > 1000000000ULL) return 2;
	const std::string_view protocol = argv[4];
	const bool serial_terminal = protocol == "register-serial";
	if (protocol != "register" && !serial_terminal && protocol != "micro") return 2;
	const bool readback = argc == 6 && std::string_view(argv[5]) == "wram";
	if (argc == 6 && !readback) return 2;

	SDL_SetMainReady();
	if (!SDL_Init(SDL_INIT_AUDIO))
	{
		std::cerr << "SDL audio initialization failed: " << SDL_GetError() << '\n';
		return 2;
	}
	std::string errors;
	prepared_cartridge cart;
	// Test callers copy the ROM into a temporary directory. Never use a
	// production battery file, a user configuration or a real link peer.
	if (!cart_prepare(argv[1], static_cast<hardware_request>(model + 1),
		compatibility_request::automatic, cart, &errors) ||
		!cart_commit(std::move(cart), &errors))
	{
		std::cerr << errors << '\n';
		SDL_Quit();
		return 2;
	}
	core_prepare_new_session();
	core_start(false, &errors);
	core_frame_completed = false;
	core_frame_stepping = true;
	apu_host_set_frame_step(true);

	constexpr std::array<uint8_t, 6> passed{3, 5, 8, 13, 21, 34};
	constexpr std::array<uint8_t, 6> failed{0x42, 0x42, 0x42, 0x42, 0x42, 0x42};
	std::string_view result = "timeout";
	uint64_t dots = 0;
	uint64_t stagnant = 0;
	while (dots < budget && !cpu_crashed)
	{
		if ((protocol == "register" || serial_terminal) && !cpu_halt_count)
		{
			// A mapped, side-effect-free opcode peek also handles banked
			// ROMs. Do not equate an arbitrary LD B,B with a verdict.
			uint8_t opcode = 0;
			const auto& c = cpu_registers;
			const std::array<uint8_t, 6> registers{c.b, c.c, c.d, c.e, c.h, c.l};
			if (memory_bus_debug_peek(c.pc, opcode) && opcode == 0x40)
			{
				if (registers == passed) { result = "pass"; break; }
				if (registers == failed) { result = "fail"; break; }
				// Old Mooneye's failure routine transmits the six result
				// bytes, then executes LD B,B; NOP; JR back to NOP.
				// The register tuple has been clobbered by serial I/O.
				// Only the explicitly selected legacy protocol may
				// report this terminal marker; Python checks the bytes.
				if (serial_terminal && c.pc <= 0xFFFC)
				{
					uint8_t nop = 0, jr = 0, offset = 0;
					if (memory_bus_debug_peek(c.pc + 1, nop) && nop == 0x00 &&
						memory_bus_debug_peek(c.pc + 2, jr) && jr == 0x18 &&
						memory_bus_debug_peek(c.pc + 3, offset) && offset == 0xFD)
					{
						result = "serial_terminal";
						break;
					}
				}
			}
		}
		else if (protocol == "micro" && dots > 1000)
		{
			if (memory[0xff82] == 1) { result = "pass"; break; }
			if (memory[0xff82] == 0xff) { result = "fail"; break; }
		}

		// HALT batching remains enabled. Bound each dispatch to the
		// remaining frame so the wrapped frame coordinate counts dots.
		const auto before = frame_clock_counter;
		const auto limit = std::min<uint64_t>(budget - dots,
			host_frame_pacer::clocks_per_frame - before);
		cpu_tick(static_cast<uint32_t>(limit));
		const auto after = frame_clock_counter;
		const auto elapsed = (after + host_frame_pacer::clocks_per_frame - before)
			% host_frame_pacer::clocks_per_frame;
		// A HALT dispatch can land exactly one full frame later.
		const auto advanced = elapsed ? elapsed :
			(core_frame_completed ? host_frame_pacer::clocks_per_frame : 0);
		core_frame_completed = false;
		dots += advanced;
		if (advanced) stagnant = 0;
		else if (++stagnant > 100000) { result = "stalled"; break; }
	}
	if (cpu_crashed) result = "crash";
	// Unique prefix on a fresh line even when a test prints serial bytes.
	std::cout << "\nGOODBOY_RESULT " << result << ' ' << dots << ' '
		<< unsigned(memory[0xff80]) << ' ' << unsigned(memory[0xff81]) << '\n';
	if (readback)
	{
		std::cout << "GOODBOY_WRAM " << std::hex << std::setfill('0');
		for (unsigned i = 0; i < 0x200; ++i)
			std::cout << std::setw(2) << unsigned(memory[0xc000 + i]);
		std::cout << std::dec << '\n';
	}
	core_shutdown(&errors);
	SDL_Quit();
	if (!errors.empty())
	{
		std::cerr << errors << '\n';
		return 2;
	}
	return result == "pass" || result == "fail" || result == "serial_terminal" ? 0 : 1;
}
