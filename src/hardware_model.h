#pragma once
#include <stdint.h>
#include <string_view>

// Physical model/revision is fixed for the lifetime of a loaded ROM.
// CGB compatibility (monochrome) mode is separate from the physical model.
// Keep each physical family contiguous and its revisions ordered.
// SGB2, MGB and SGB1 are appended so existing model IDs remain stable.
// Do not extend the contiguous DMG/CGB revision ranges.
// dmg/cgb aliases preserve the original source-level defaults.
enum class hardware_model : uint8_t
{
	dmg_0, dmg_a, dmg_b, dmg_c,
	cgb_0, cgb_a, cgb_b, cgb_c, cgb_d, cgb_e, sgb2, mgb, sgb1,
	dmg = dmg_b
};
enum class hardware_request : uint8_t
{
	automatic,
	dmg_0, dmg_a, dmg_b, dmg_c,
	cgb_0, cgb_a, cgb_b, cgb_c, cgb_d, cgb_e, sgb2, mgb, sgb1,
	dmg = dmg_b, cgb = cgb_c
};

// Forced compatibility changes the operating mode, not the physical
// revision. dmg additionally overrides only A at cartridge entry.
enum class compatibility_request : uint8_t { automatic, force, dmg };

inline constexpr hardware_model default_dmg_model = hardware_model::dmg_b;
inline constexpr hardware_model default_cgb_model = hardware_model::cgb_c;
inline hardware_model current_hardware_model = default_dmg_model;
inline compatibility_request current_compatibility_request = compatibility_request::automatic;

inline constexpr bool cartridge_supports_cgb(uint8_t flag)
{
	return (flag & 0x80) != 0;
}
inline constexpr hardware_model resolve_hardware(hardware_request request, uint8_t flag,
												 compatibility_request compatibility = compatibility_request::automatic)
{
	switch (request)
	{
		case hardware_request::sgb1: return hardware_model::sgb1;
		case hardware_request::sgb2: return hardware_model::sgb2;
		case hardware_request::mgb: return hardware_model::mgb;
		case hardware_request::dmg_0: return hardware_model::dmg_0;
		case hardware_request::dmg_a: return hardware_model::dmg_a;
		case hardware_request::dmg_b: return hardware_model::dmg_b;
		case hardware_request::dmg_c: return hardware_model::dmg_c;
		case hardware_request::cgb_0: return hardware_model::cgb_0;
		case hardware_request::cgb_a: return hardware_model::cgb_a;
		case hardware_request::cgb_b: return hardware_model::cgb_b;
		case hardware_request::cgb_c: return hardware_model::cgb_c;
		case hardware_request::cgb_d: return hardware_model::cgb_d;
		case hardware_request::cgb_e: return hardware_model::cgb_e;
		default: return (compatibility != compatibility_request::automatic || cartridge_supports_cgb(flag))
			? default_cgb_model : default_dmg_model;
	}
}
inline constexpr bool valid_hardware_request(hardware_request model, compatibility_request compatibility)
{
	// An override requires physical CGB hardware. Automatic model
	// selection chooses the default CGB revision when forced.
	return compatibility == compatibility_request::automatic ||
		   model == hardware_request::automatic || (model >= hardware_request::cgb_0 && model <= hardware_request::cgb_e);
}
inline constexpr bool hardware_is_cgb(hardware_model model)
{
	return model >= hardware_model::cgb_0 && model <= hardware_model::cgb_e;
}
inline constexpr bool resolve_native_cgb_mode(hardware_model model, uint8_t flag,
											   compatibility_request compatibility)
{
	return hardware_is_cgb(model) && compatibility == compatibility_request::automatic &&
		   cartridge_supports_cgb(flag);
}
inline bool hardware_native_cgb(uint8_t flag)
{
	return resolve_native_cgb_mode(current_hardware_model, flag, current_compatibility_request);
}
inline constexpr bool parse_compatibility_request(std::string_view value, compatibility_request& result)
{
	if (value == "auto") result = compatibility_request::automatic;
	else if (value == "force") result = compatibility_request::force;
	else if (value == "dmg") result = compatibility_request::dmg;
	else return false;
	return true;
}
inline constexpr const char* compatibility_request_name(compatibility_request request)
{
	switch (request)
	{
		case compatibility_request::force: return "force";
		case compatibility_request::dmg: return "dmg";
		default: return "auto";
	}
}
inline constexpr bool parse_hardware_request(std::string_view value, hardware_request& result)
{
	if (value == "auto") result = hardware_request::automatic;
	else if (value == "sgb2" || value == "sgb") result = hardware_request::sgb2;
	else if (value == "sgb1") result = hardware_request::sgb1;
	else if (value == "mgb") result = hardware_request::mgb;
	else if (value == "dmg-0") result = hardware_request::dmg_0;
	else if (value == "dmg-a") result = hardware_request::dmg_a;
	else if (value == "dmg" || value == "dmg-b") result = hardware_request::dmg_b;
	else if (value == "dmg-c") result = hardware_request::dmg_c;
	else if (value == "cgb-0") result = hardware_request::cgb_0;
	else if (value == "cgb-a") result = hardware_request::cgb_a;
	else if (value == "cgb-b") result = hardware_request::cgb_b;
	else if (value == "cgb" || value == "cgb-c") result = hardware_request::cgb_c;
	else if (value == "cgb-d") result = hardware_request::cgb_d;
	else if (value == "cgb-e") result = hardware_request::cgb_e;
	else return false;
	return true;
}
inline constexpr const char* hardware_model_name(hardware_model model)
{
	switch (model)
	{
		case hardware_model::sgb1: return "SGB1";
		case hardware_model::sgb2: return "SGB2";
		case hardware_model::mgb: return "MGB";
		case hardware_model::dmg_0: return "DMG-0";
		case hardware_model::dmg_a: return "DMG-A";
		case hardware_model::dmg_b: return "DMG-B";
		case hardware_model::dmg_c: return "DMG-C";
		case hardware_model::cgb_0: return "CGB-0";
		case hardware_model::cgb_a: return "CGB-A";
		case hardware_model::cgb_b: return "CGB-B";
		case hardware_model::cgb_c: return "CGB-C";
		case hardware_model::cgb_d: return "CGB-D";
		case hardware_model::cgb_e: return "CGB-E";
	}
	return "Unknown";
}
inline bool hardware_is_cgb() { return hardware_is_cgb(current_hardware_model); }
inline constexpr bool hardware_is_sgb(hardware_model model)
{
	return model == hardware_model::sgb1 || model == hardware_model::sgb2;
}
inline bool hardware_is_sgb() { return hardware_is_sgb(current_hardware_model); }

// Original NTSC Super Game Boy uses the SNES master oscillator / 5.
// Keep integer-Hz rates at the host/RTC boundary; guest clocks are unscaled.
inline constexpr uint32_t standard_clock_hz = 4194304;
inline constexpr uint32_t hardware_clock_hz(hardware_model model)
{
	return model == hardware_model::sgb1 ? 4295454u : standard_clock_hz;
}
inline constexpr unsigned hardware_audio_rate(hardware_model model, unsigned nominal_rate)
{
	return unsigned((uint64_t(nominal_rate) * hardware_clock_hz(model) +
		standard_clock_hz / 2) / standard_clock_hz);
}
// Only the second Super Game Boy has a physical external serial port.
inline constexpr bool hardware_has_link_port(hardware_model model)
{
	return model != hardware_model::sgb1;
}
inline bool hardware_is_dmg() { return !hardware_is_cgb(); }

// Only revision differences actually modeled by the core belong here.
inline bool hardware_cgb_late_square_reload()
{
	return current_hardware_model == hardware_model::cgb_d ||
		   current_hardware_model == hardware_model::cgb_e;
}
inline bool hardware_cgb_square_pcm_mask()
{
	// SameSuite's frequency-change captures distinguish A from 0/B/C;
	// A retains the early reload behavior but exposes the PCM rise.
	return current_hardware_model == hardware_model::cgb_0 ||
		   current_hardware_model == hardware_model::cgb_b ||
		   current_hardware_model == hardware_model::cgb_c;
}
inline bool hardware_cgb_early_length_write()
{
	return current_hardware_model == hardware_model::cgb_0 ||
		   current_hardware_model == hardware_model::cgb_a ||
		   current_hardware_model == hardware_model::cgb_b;
}
