#pragma once

#include "host_config.h"
#include "host_input.h"
#include <algorithm>
#include <array>
#include <optional>
#include <string>
#include <vector>

// Frontend commands only: never serialize these with guest hardware state.
namespace host_hotkeys
{
	enum class action : unsigned
	{
		none, open_rom, pause, frame_advance, reset, fullscreen, screenshot,
		save_state, load_state, fast_forward, slot1, slot2, slot3, slot4,
		slot5, slot6, slot7, slot8, slot9, next_slot, previous_slot, mute, rewind, count
	};
	inline constexpr unsigned slot_count = 9;
	inline constexpr size_t index(action a) { return static_cast<size_t>(a); }
	struct descriptor { const char* key; const char* label; const char* default_key; };
	inline constexpr std::array<descriptor, index(action::count)> actions{{
		{"", "", ""}, {"OpenROM", "Open ROM", "Ctrl+O"},
		{"Pause", "Pause / resume", "F5"}, {"FrameAdvance", "Frame advance", "F6"},
		{"Reset", "Reset / power cycle", "F8"}, {"Fullscreen", "Fullscreen", "F11"},
		{"Screenshot", "Screenshot", "F12"}, {"SaveState", "Save state", "F2"},
		{"LoadState", "Load state", "F3"}, {"FastForward", "Fast-forward", "Tab"},
		{"Slot1", "Select slot 1", "Ctrl+1"}, {"Slot2", "Select slot 2", "Ctrl+2"},
		{"Slot3", "Select slot 3", "Ctrl+3"}, {"Slot4", "Select slot 4", "Ctrl+4"},
		{"Slot5", "Select slot 5", "Ctrl+5"}, {"Slot6", "Select slot 6", "Ctrl+6"},
		{"Slot7", "Select slot 7", "Ctrl+7"}, {"Slot8", "Select slot 8", "Ctrl+8"},
		{"Slot9", "Select slot 9", "Ctrl+9"}, {"NextSlot", "Next state slot", ""},
		{"PreviousSlot", "Previous state slot", ""}, {"Mute", "Mute / unmute", ""},
		{"Rewind", "Rewind (hold)", "F7"}
	}};
	using rows = std::array<std::vector<std::string>, actions.size()>;
	struct settings
	{
		rows keyboard{}, gamepad{};
		bool operator==(const settings&) const = default;
	};
	inline settings defaults()
	{
		settings result;
		for (size_t i = 1; i < actions.size(); ++i)
			if (*actions[i].default_key) result.keyboard[i].push_back(actions[i].default_key);
		return result;
	}
	inline constexpr const char* section(bool pad) { return pad ? "hotkeys.gamepad" : "hotkeys.keyboard"; }
	inline std::vector<std::string> keys()
	{
		std::vector<std::string> result;
		for (size_t i = 1; i < actions.size(); ++i) result.push_back(host_config::section_name(actions[i].key));
		return result;
	}
	inline std::vector<std::string> lines(const rows& bindings)
	{
		std::vector<std::string> result;
		for (size_t i = 1; i < actions.size(); ++i)
		{
			if (bindings[i].empty()) result.push_back(std::string(actions[i].key) + " = None");
			for (const auto& name : bindings[i]) result.push_back(std::string(actions[i].key) + " = " + name);
		}
		return result;
	}

	inline unsigned modifiers(SDL_Keymod mod)
	{
		return (mod & SDL_KMOD_CTRL ? 1u : 0u) | (mod & SDL_KMOD_SHIFT ? 2u : 0u) |
			(mod & SDL_KMOD_ALT ? 4u : 0u) | (mod & SDL_KMOD_GUI ? 8u : 0u);
	}
	inline bool modifier_key(SDL_Scancode key)
	{
		return key == SDL_SCANCODE_LCTRL || key == SDL_SCANCODE_RCTRL ||
			key == SDL_SCANCODE_LSHIFT || key == SDL_SCANCODE_RSHIFT ||
			key == SDL_SCANCODE_LALT || key == SDL_SCANCODE_RALT ||
			key == SDL_SCANCODE_LGUI || key == SDL_SCANCODE_RGUI;
	}
	struct chord
	{
		SDL_Scancode key;
		unsigned mods;
		bool operator==(const chord&) const = default;
	};
	inline std::optional<chord> parse_chord(std::string name)
	{
		static constexpr const char* names[] = {"ctrl", "shift", "alt", "gui"};
		unsigned mods = 0;
		// Try the remaining text as an SDL key name first, allowing SDL
		// names containing '+' without treating them as a modifier.
		for (;;)
		{
			const int key = core_resolve_key(name);
			if (key >= 0 && !modifier_key(static_cast<SDL_Scancode>(key)))
				return chord{static_cast<SDL_Scancode>(key), mods};
			const auto plus = name.find('+');
			if (plus == std::string::npos) return {};
			const auto part = host_config::section_name(host_config::trim(name.substr(0, plus)));
			unsigned bit = 0;
			for (unsigned i = 0; i < 4; ++i) if (part == names[i]) bit = 1u << i;
			if (!bit || (mods & bit)) return {};
			mods |= bit;
			name = host_config::trim(name.substr(plus + 1));
		}
	}
	inline std::string keyboard_name(SDL_Scancode key, SDL_Keymod mod)
	{
		if (modifier_key(key) || key <= SDL_SCANCODE_UNKNOWN || key >= SDL_SCANCODE_COUNT) return {};
		const char* name = SDL_GetScancodeName(key);
		if (!name || !*name) return {};
		std::string result;
		const unsigned mods = modifiers(mod);
		if (mods & 1) result += "Ctrl+";
		if (mods & 2) result += "Shift+";
		if (mods & 4) result += "Alt+";
		if (mods & 8) result += "GUI+";
		return result + name;
	}

	struct compiled
	{
		struct binding { chord key; action command; };
		std::vector<binding> keyboard;
		std::array<action, core_pad_control_count> pad{};
		action lookup(chord key) const
		{
			for (const auto& b : keyboard) if (b.key == key) return b.command;
			return action::none;
		}
	};

	inline bool compile_keyboard(const rows& bindings, compiled& output, std::string& error)
	{
		output.keyboard.clear();
		for (size_t i = 1; i < bindings.size(); ++i)
			for (const auto& name : bindings[i])
			{
				const auto key = parse_chord(name);
				if (!key) { error = "Invalid keyboard hotkey: " + name; return false; }
				if (output.lookup(*key) != action::none)
				{
					error = "Duplicate keyboard hotkey: " + name;
					return false;
				}
				output.keyboard.push_back({*key, static_cast<action>(i)});
			}
		return true;
	}
	template<typename Guest>
	bool compile_pad(const rows& bindings, const Guest& guest, compiled& output, std::string& error)
	{
		output.pad = {};
		std::array<bool, core_pad_control_count> used{};
		for (const auto& row : guest)
			for (const auto& name : row)
				if (const int control = core_resolve_pad(name); control >= 0) used[control] = true;
		for (size_t i = 1; i < bindings.size(); ++i)
			for (const auto& name : bindings[i])
			{
				const int control = core_resolve_pad(name);
				if (control < 0) { error = "Invalid gamepad hotkey: " + name; return false; }
				if (used[control])
				{
					error = "Gamepad hotkey " + name + " is already assigned to a Game Boy control.";
					return false;
				}
				if (output.pad[control] != action::none) { error = "Duplicate gamepad hotkey: " + name; return false; }
				output.pad[control] = static_cast<action>(i);
			}
		return true;
	}
	inline bool read_section(const host_config::document& doc, bool pad, rows& bindings, std::string& error, bool* rewind_configured = nullptr)
	{
		std::array<bool, actions.size()> seen{}, disabled{};
		if (const auto* entries = doc.find(section(pad)))
			for (const auto& line : *entries)
			{
				std::string key, value;
				if (!host_config::assignment(line.text, key, value)) continue;
				key = host_config::section_name(key);
				for (size_t i = 1; i < actions.size(); ++i)
					if (host_config::section_name(actions[i].key) == key)
					{
						if (rewind_configured && i == index(action::rewind)) *rewind_configured = true;
						const bool none = host_config::section_name(value) == "none";
						if (!seen[i]) { bindings[i].clear(); seen[i] = true; }
						if (disabled[i] || (none && !bindings[i].empty()))
						{
							error = "Conflicting None and binding entries for " + std::string(actions[i].label);
							return false;
						}
						if (none) disabled[i] = true;
						else bindings[i].push_back(value);
						break;
					}
			}
		return true;
	}
	template<typename Guest>
	std::string load(const host_config::document& doc, const Guest& guest, settings& result, compiled& output)
	{
		result = defaults();
		output = {};
		std::string errors, error;
		bool rewind_configured = false;
		const bool keyboard_read = read_section(doc, false, result.keyboard, error, &rewind_configured);
		// Old configurations may already use F7 for another command.
		// Do not invalidate an otherwise valid keyboard map when adding
		// the default rewind binding to a pre-1.2 configuration.
		if (keyboard_read && !rewind_configured)
		{
			const auto default_rewind = parse_chord(actions[index(action::rewind)].default_key);
			for (size_t i = 1; i < result.keyboard.size(); ++i)
				if (i != index(action::rewind))
					for (const auto& name : result.keyboard[i])
						if (default_rewind && parse_chord(name) == default_rewind)
							result.keyboard[index(action::rewind)].clear();
		}
		if (!keyboard_read || !compile_keyboard(result.keyboard, output, error))
		{
			errors = "Keyboard hotkeys reset to defaults for this launch: " + error;
			result.keyboard = defaults().keyboard;
			compile_keyboard(result.keyboard, output, error);
		}
		if (!read_section(doc, true, result.gamepad, error) || !compile_pad(result.gamepad, guest, output, error))
		{
			if (!errors.empty()) errors += "\n";
			errors += "Gamepad hotkeys disabled for this launch: " + error;
			result.gamepad = {};
			output.pad = {};
		}
		return errors;
	}

	// Physical sources remember which command captured their press, even
	// if modifiers change before key-up. Aliases/devices share a logical
	// hold, so releasing one does not prematurely stop fast-forward.
	class router
	{
		struct source { bool down = false; action active = action::none; };
		struct device { SDL_JoystickID id; std::array<source, core_pad_control_count> controls{}; };
		compiled bindings_;
		std::array<source, SDL_SCANCODE_COUNT> keys_{};
		std::vector<device> pads_;
		std::array<unsigned, actions.size()> counts_{};
		template<typename Eligible, typename Notify>
		bool set(source& src, bool down, action command, bool allowed, Eligible& eligible, Notify& notify)
		{
			if (src.down == down) return src.active != action::none;
			src.down = down;
			if (down)
			{
				if (!allowed || command == action::none || !eligible(command)) return false;
				src.active = command;
				if (counts_[index(command)]++ == 0) notify(command, true);
				return true;
			}
			const auto active = src.active;
			src.active = action::none;
			if (active != action::none && --counts_[index(active)] == 0) notify(active, false);
			return active != action::none;
		}
	public:
		// The caller stops fast-forward and rewind before cancelling. Keep the
		// physical gamepad state across focus loss and preference edits.
		void cancel(bool forget_keys = false)
		{
			counts_ = {};
			for (auto& key : keys_) { key.active = action::none; if (forget_keys) key.down = false; }
			for (auto& pad : pads_) for (auto& control : pad.controls) control.active = action::none;
		}
		void replace(compiled next) { cancel(); bindings_ = std::move(next); }

		template<typename Eligible, typename Notify>
		bool event(const SDL_Event& ev, bool allow_key, bool allow_pad, Eligible eligible, Notify notify)
		{
			if (ev.type == SDL_EVENT_KEY_DOWN || ev.type == SDL_EVENT_KEY_UP)
			{
				const auto key = ev.key.scancode;
				if (key <= SDL_SCANCODE_UNKNOWN || key >= SDL_SCANCODE_COUNT) return false;
				auto& src = keys_[key];
				if (ev.type == SDL_EVENT_KEY_DOWN && ev.key.repeat) return src.active != action::none;
				return set(src, ev.type == SDL_EVENT_KEY_DOWN, bindings_.lookup({key, modifiers(ev.key.mod)}),
					allow_key, eligible, notify);
			}
			SDL_JoystickID id;
			switch (ev.type)
			{
			case SDL_EVENT_GAMEPAD_BUTTON_DOWN: case SDL_EVENT_GAMEPAD_BUTTON_UP: id = ev.gbutton.which; break;
			case SDL_EVENT_GAMEPAD_AXIS_MOTION: id = ev.gaxis.which; break;
			case SDL_EVENT_GAMEPAD_REMOVED: case SDL_EVENT_GAMEPAD_REMAPPED: id = ev.gdevice.which; break;
			default: return false;
			}
			auto it = std::find_if(pads_.begin(), pads_.end(), [id](const device& pad) { return pad.id == id; });
			if (ev.type == SDL_EVENT_GAMEPAD_REMOVED || ev.type == SDL_EVENT_GAMEPAD_REMAPPED)
			{
				if (it != pads_.end())
				{
					for (auto& src : it->controls) set(src, false, action::none, false, eligible, notify);
					pads_.erase(it);
				}
				return false;
			}
			if (it == pads_.end()) { pads_.push_back({id}); it = pads_.end() - 1; }
			auto press = [&](unsigned control, bool down) {
				set(it->controls[control], down, bindings_.pad[control], allow_pad, eligible, notify);
			};
			if (ev.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN || ev.type == SDL_EVENT_GAMEPAD_BUTTON_UP)
			{
				if (ev.gbutton.button < core_pad_button_count) press(ev.gbutton.button, ev.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN);
			}
			else if (ev.gaxis.axis < SDL_GAMEPAD_AXIS_COUNT)
			{
				const unsigned neg = core_pad_axis_control(ev.gaxis.axis, false), pos = neg + 1;
				const bool n = -int(ev.gaxis.value) >= (it->controls[neg].down ? 11000 : 16000);
				const bool p = int(ev.gaxis.value) >= (it->controls[pos].down ? 11000 : 16000);
				if (bindings_.pad[neg] == bindings_.pad[pos])
				{
					if (n) press(neg, true);
					if (p) press(pos, true);
				}
				if (!n) press(neg, false);
				if (!p) press(pos, false);
				if (n) press(neg, true);
				if (p) press(pos, true);
			}
			// Guest controls use a disjoint pad map. Forward the complete
			// axis event, including the opposite half if bound to a guest key.
			return false;
		}
	};
}
