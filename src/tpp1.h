#pragma once
#include "cart.h"
#include "save_state.h"
#include "rtc.h"

// TPP1 1.0 software interface:
// https://github.com/aaaaaa123456789/tpp1/blob/master/specification.md
// Only TPP1 uses the extended header and these private mapper latches.
inline constexpr uint8_t tpp1_type = 0xBC;
inline constexpr size_t tpp1_max_rom_size = size_t(1) << 30;
inline constexpr size_t tpp1_max_ram_size = size_t(1) << 21;
inline constexpr uint8_t tpp1_register_window = 0xF8;

inline bool tpp1_signature(const uint8_t* bytes)
{
	return bytes[0x147] == tpp1_type && bytes[0x149] == 0xC1 && bytes[0x14A] == 0x65;
}
inline bool tpp1_header_valid(const uint8_t* bytes, size_t size)
{
	return size >= 0x154 && tpp1_signature(bytes) &&
		bytes[0x148] <= 15 && size == (size_t(0x8000) << bytes[0x148]) &&
		bytes[0x150] == 1 && bytes[0x151] == 0 &&
		bytes[0x152] <= 9 && !(bytes[0x153] & 0xF0);
}
inline uint16_t tpp1_ram_banks(uint8_t code)
{
	return code && code <= 9 ? uint16_t(1u << (code - 1)) : 0;
}
inline uint8_t tpp1_features()
{
	return cartridge_tpp1 ? cart_rom_data()[0x153] : 0;
}
inline unsigned tpp1_max_rumble()
{
	const auto flags = tpp1_features();
	return !(flags & 1) ? 0u : (flags & 2) ? 3u : 1u;
}
struct tpp1_mapper
{
	uint16_t rom_bank = 1;
	uint8_t ram_bank = 0;
	uint8_t mapping = 0;
	uint8_t rumble = 0;
	void state_fields(state_archive& ar)
	{
		ar(rom_bank, ram_bank);
		ar.checked(mapping, [](uint8_t v) { return v == 0 || v == 2 || v == 3 || v == 5; });
		ar.bounded(rumble, uint8_t(tpp1_max_rumble()));
	}
};
inline tpp1_mapper tpp1;


// TPP1 exposes a different encoding of the existing day-based RTC.
// Weeks/weekday are a view of its day count; MR4 is a view of its flags.
// No RTC counters, phase, timestamp or live/latch storage in the mapper.
inline uint16_t tpp1_latched_days()
{
	return uint16_t(rtc_read(0x0B) | ((rtc_read(0x0C) & 7) << 8));
}
inline void tpp1_set_latched_days(uint16_t days)
{
	rtc_write_latched(0x0B, uint8_t(days));
	rtc_write_latched(0x0C, uint8_t((rtc_read(0x0C) & 0xC0) | (days >> 8)));
}
inline uint8_t tpp1_rtc_read(unsigned reg)
{
	const uint16_t days = tpp1_latched_days();
	switch (reg & 3)
	{
	case 0: return uint8_t(days / 7);
	case 1: return uint8_t(((days % 7) << 5) | rtc_read(0x0A));
	case 2: return rtc_read(0x09);
	default: return rtc_read(0x08);
	}
}
inline void tpp1_rtc_write(unsigned reg, uint8_t value)
{
	const uint16_t days = tpp1_latched_days();
	// Out-of-range fields are unspecified. Normalize them on latch write.
	switch (reg & 3)
	{
	case 0: tpp1_set_latched_days(uint16_t(value * 7 + days % 7)); break;
	case 1:
		tpp1_set_latched_days(uint16_t((days / 7) * 7 + (value >> 5) % 7));
		rtc_write_latched(0x0A, uint8_t((value & 31) % 24)); break;
	case 2: rtc_write_latched(0x09, uint8_t(value % 60)); break;
	case 3: rtc_write_latched(0x08, uint8_t(value % 60)); break;
	}
}
inline uint8_t tpp1_rtc_status(bool observe)
{
	const uint8_t flags = rtc_live_flags(observe);
	return uint8_t((flags & 0x40 ? 0 : 4) | (flags & 0x80 ? 8 : 0));
}
inline void tpp1_rtc_control(uint8_t command)
{
	switch (command)
	{
	case 0x10: rtc_latch(0); rtc_latch(1); break;
	case 0x11: rtc_apply_latched_time(); break;
	case 0x14: rtc_update_live_flags(0x80, 0); break;
	case 0x18: rtc_update_live_flags(0, 0x40); break;
	case 0x19: rtc_update_live_flags(0x40, 0); break;
	}
}
