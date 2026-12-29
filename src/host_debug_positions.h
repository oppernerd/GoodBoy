#pragma once

#include <array>
#include <optional>

// Host desktop coordinates only. These are unrelated to guest debugger
// state and must never be serialized into cartridge or save-state data.
enum class debug_window_kind { none, ppu, apu, cpu, memory };

struct host_window_position
{
	int x, y;
	bool operator==(const host_window_position&) const = default;
};

using debug_window_position = host_window_position;

inline constexpr std::array<const char*, 4> debug_window_keys{"PPU", "APU", "CPU", "Memory"};
using debug_window_positions = std::array<std::optional<debug_window_position>, debug_window_keys.size()>;
inline constexpr int window_position_limit = 1000000;
