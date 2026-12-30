#pragma once

#include <SDL3/SDL.h>
#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>
#include <string>

// Host-only physical controls. The worker exclusively owns the pressed
// state and the active map; SDL/UI events cross the existing input queue.
inline constexpr unsigned core_gb_action_count = 8;
inline constexpr unsigned core_input_action_count = 12;
inline constexpr unsigned core_pad_button_count = SDL_GAMEPAD_BUTTON_COUNT;
inline constexpr unsigned core_pad_control_count = core_pad_button_count + 2 * SDL_GAMEPAD_AXIS_COUNT;
inline constexpr unsigned core_pad_axis_control(unsigned axis, bool positive)
{
	return core_pad_button_count + axis * 2 + positive;
}

inline int core_resolve_key(const std::string& name)
{
	const auto key = SDL_GetScancodeFromName(name.c_str());
	return key > SDL_SCANCODE_UNKNOWN && key < SDL_SCANCODE_COUNT ? key : -1;
}

inline int core_resolve_pad(const std::string& name)
{
	if (name.empty()) return -1;
	if (name.back() == '+' || name.back() == '-')
	{
		const auto axis = SDL_GetGamepadAxisFromString(name.substr(0, name.size() - 1).c_str());
		if (axis < 0 || axis >= SDL_GAMEPAD_AXIS_COUNT) return -1;
		// Triggers have a nonnegative range.
		if (name.back() == '-' &&
			(axis == SDL_GAMEPAD_AXIS_LEFT_TRIGGER || axis == SDL_GAMEPAD_AXIS_RIGHT_TRIGGER))
			return -1;
		return core_pad_axis_control(axis, name.back() == '+');
	}
	// SDL mapping names a/b/x/y refer to positions, regardless of labels.
	if (!SDL_strcasecmp(name.c_str(), "south")) return SDL_GAMEPAD_BUTTON_SOUTH;
	if (!SDL_strcasecmp(name.c_str(), "east")) return SDL_GAMEPAD_BUTTON_EAST;
	if (!SDL_strcasecmp(name.c_str(), "west")) return SDL_GAMEPAD_BUTTON_WEST;
	if (!SDL_strcasecmp(name.c_str(), "north")) return SDL_GAMEPAD_BUTTON_NORTH;
	const auto button = SDL_GetGamepadButtonFromString(name.c_str());
	return button >= 0 && button < SDL_GAMEPAD_BUTTON_COUNT ? button : -1;
}

struct host_input_maps
{
	std::array<uint8_t, SDL_SCANCODE_COUNT> keys{};
	std::array<uint8_t, core_pad_control_count> pad{};
	bool sgb_extended = false;
	bool operator==(const host_input_maps&) const = default;
};

enum class core_input_kind { key, pad_button, pad_axis, pad_connected, pad_removed, bindings };
struct core_input_event
{
	core_input_kind kind;
	unsigned control;
	int value;
	SDL_JoystickID device = 0;
};

class host_input_state
{
	struct pad_input
	{
		SDL_JoystickID id;
		std::array<bool, core_pad_control_count> held{};
	};
	host_input_maps maps_;
	std::array<bool, SDL_SCANCODE_COUNT> keys_{};
	std::array<unsigned, core_input_action_count> counts_{};
	std::vector<pad_input> pads_;

	template<typename Notify>
	void set_source(unsigned action, bool& held, bool down, Notify& notify)
	{
		if (!action || held == down) return;
		held = down;
		auto& count = counts_[action - 1];
		if (down)
		{
			if (count++ == 0) notify(action, true);
		}
		else if (--count == 0) notify(action, false);
	}

public:
	explicit host_input_state(const host_input_maps& maps) : maps_(maps) {}
	bool pressed(unsigned action) const { return counts_[action - 1] != 0; }

	// SGB controller order follows attachment order. The keyboard and
	// first gamepad share player 1; each later gamepad gets its own port.
	// An opt-in extended controller routes X/Y/L/R to player 2's
	// A/B/Left/Right lines. A real second pad always takes priority.
	std::array<uint8_t, 4> sgb_players() const
	{
		std::array<uint8_t, 4> result{};
		const bool extended = maps_.sgb_extended && pads_.size() <= 1;
		constexpr uint8_t extra_bits[] = {1, 2, 32, 16};
		auto append = [&](std::size_t port, unsigned action) {
			if (!action) return;
			if (action <= core_gb_action_count)
				result[port] |= uint8_t(1u << (action - 1));
			else if (extended && port == 0)
				result[1] |= extra_bits[action - core_gb_action_count - 1];
		};
		for (std::size_t i = 0; i < keys_.size(); ++i)
			if (keys_[i]) append(0, maps_.keys[i]);
		for (std::size_t p = 0; p < pads_.size() && p < result.size(); ++p)
			for (std::size_t i = 0; i < pads_[p].held.size(); ++i)
				if (pads_[p].held[i]) append(p, maps_.pad[i]);
		return result;
	}

	// New cartridge: the guest joypad is separately initialized as before.
	void reset(const host_input_maps& maps)
	{
		maps_ = maps;
		keys_ = {};
		counts_ = {};
		pads_.clear();
	}

	template<typename Notify>
	void replace(const host_input_maps& maps, Notify& notify)
	{
		if (maps_ == maps) return;
		// Capture is not guest input. Release changed physical bindings
		// without reinterpreting a stale held key/button as a new press.
		// On resume the existing gamepad snapshot supplies actual state.
		for (std::size_t i = 0; i < keys_.size(); ++i)
			if (maps_.keys[i] != maps.keys[i] ||
				(maps_.sgb_extended != maps.sgb_extended && maps_.keys[i] > core_gb_action_count))
				keys_[i] = false;
		for (auto& pad : pads_)
			for (std::size_t i = 0; i < pad.held.size(); ++i)
				if (maps_.pad[i] != maps.pad[i] ||
					(maps_.sgb_extended != maps.sgb_extended && maps_.pad[i] > core_gb_action_count))
					pad.held[i] = false;
		maps_ = maps;

		std::array<unsigned, core_input_action_count> next{};
		for (std::size_t i = 0; i < keys_.size(); ++i)
			if (keys_[i] && maps_.keys[i]) ++next[maps_.keys[i] - 1];
		for (const auto& pad : pads_)
			for (std::size_t i = 0; i < pad.held.size(); ++i)
				if (pad.held[i] && maps_.pad[i]) ++next[maps_.pad[i] - 1];

		// A held alias on another key/device must not pulse the guest
		// joypad. Only real changes to the aggregate logical state notify.
		for (unsigned i = 0; i < next.size(); ++i)
			if (counts_[i] && !next[i]) notify(i + 1, false);
		for (unsigned i = 0; i < next.size(); ++i)
			if (!counts_[i] && next[i]) notify(i + 1, true);
		counts_ = next;
	}

	template<typename Notify>
	void apply(const core_input_event& event, Notify& notify)
	{
		if (event.kind == core_input_kind::key)
		{
			if (event.control > SDL_SCANCODE_UNKNOWN && event.control < keys_.size())
				set_source(maps_.keys[event.control], keys_[event.control], event.value != 0, notify);
			return;
		}
		auto it = pads_.begin();
		while (it != pads_.end() && it->id != event.device) ++it;
		if (event.kind == core_input_kind::pad_connected)
		{
			if (it == pads_.end()) pads_.push_back({event.device});
			return;
		}
		if (it == pads_.end()) return;
		auto& held = it->held;
		auto set = [&](unsigned control, bool down) {
			set_source(maps_.pad[control], held[control], down, notify);
		};
		if (event.kind == core_input_kind::pad_removed)
		{
			for (unsigned i = 0; i < core_pad_control_count; ++i) set(i, false);
			pads_.erase(it);
		}
		else if (event.kind == core_input_kind::pad_button)
		{
			if (event.control < core_pad_button_count) set(event.control, event.value != 0);
		}
		else if (event.kind == core_input_kind::pad_axis && event.control < SDL_GAMEPAD_AXIS_COUNT)
		{
			const unsigned negative = core_pad_axis_control(event.control, false);
			const unsigned positive = negative + 1;
			const bool neg = -event.value >= (held[negative] ? 11000 : 16000);
			const bool pos = event.value >= (held[positive] ? 11000 : 16000);
			if (maps_.pad[negative] == maps_.pad[positive])
			{
				// Alias handoff must not release the logical button.
				if (neg) set(negative, true);
				if (pos) set(positive, true);
			}
			if (!neg) set(negative, false);
			if (!pos) set(positive, false);
			if (neg) set(negative, true);
			if (pos) set(positive, true);
		}
	}
};

// Binding changes are ordered alongside physical events, not applied
// retroactively to a batch that was already queued under the old map.
// Only rare remaps store a full map; ordinary events remain small.
struct host_input_batch
{
	std::vector<core_input_event> events;
	std::vector<host_input_maps> changes;

	void remap(const host_input_maps& maps)
	{
		events.push_back({core_input_kind::bindings, static_cast<unsigned>(changes.size()), 0});
		changes.push_back(maps);
	}

	void swap(host_input_batch& other)
	{
		events.swap(other.events);
		changes.swap(other.changes);
	}

	void clear()
	{
		events.clear();
		changes.clear();
	}

	template<typename Notify>
	void apply(host_input_state& state, Notify notify) const
	{
		for (const auto& event : events)
		{
			if (event.kind == core_input_kind::bindings)
				state.replace(changes[event.control], notify);
			else state.apply(event, notify);
		}
	}
};
