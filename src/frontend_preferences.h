#pragma once

#include "host_config.h"
#include "host_display.h"
#include "host_debug_positions.h"
#include "host_input.h"
#include "host_hotkeys.h"
#include "host_motion.h"
#include "host_pacing.h"
#include "rewind_history.h"
#include "host_battery_checkpoint.h"
#include "host_path.h"
#include "hardware_model.h"
#include "state_storage.h"
#include "host_rom_library.h"
#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <thread>
#include <vector>

// Host-only configuration and writeback. All calls are on the UI thread.
namespace frontend_preferences
{
	inline constexpr int min_width = 480, min_height = 360, max_size = 8192;
	inline constexpr size_t recent_limit = 8;
	inline constexpr std::array<const char*, core_input_action_count> actions{
		"A", "B", "Select", "Start", "Right", "Left", "Up", "Down",
		"SGBX", "SGBY", "SGBL", "SGBR"
	};

	struct window_settings
	{
		int width = 960, height = 912, scale = 6;
		bool fullscreen = false;
		bool operator==(const window_settings&) const = default;
	};

	struct output_settings
	{
		int volume = 100;
		bool muted = false;
		host_display::palette_id palette = host_display::palette_id::original;
		bool operator==(const output_settings&) const = default;
	};

	struct input_settings
	{
		std::array<std::vector<std::string>, actions.size()> keyboard, gamepad;
		int rumble = 50;
		std::string motion_x, motion_y;
		bool sgb_extended = false;
		bool operator==(const input_settings&) const = default;
	};

	inline std::vector<std::string> input_lines(const input_settings& input, bool pad)
	{
		std::vector<std::string> result;
		const auto& bindings = pad ? input.gamepad : input.keyboard;
		for (size_t i = 0; i < bindings.size(); ++i)
			for (const auto& name : bindings[i])
				result.push_back(std::string(actions[i]) + " = " + name);
		if (pad)
		{
			result.push_back("Rumble = " + std::to_string(input.rumble));
			result.push_back(input.sgb_extended ? "SGBExtendedControls = 1" : "SGBExtendedControls = 0");
			if (!input.motion_x.empty() || !input.motion_y.empty())
			{
				result.push_back("MotionX = " + input.motion_x);
				result.push_back("MotionY = " + input.motion_y);
			}
		}
		return result;
	}

	inline window_settings scaled_window(int scale, int chrome = 48)
	{
		return {(std::max)(min_width, 160 * scale), (std::max)(min_height, 144 * scale + chrome), scale};
	}

	inline bool valid_window(const window_settings& window)
	{
		return window.scale >= 2 && window.scale <= 6 &&
			window.width >= min_width && window.width <= max_size &&
			window.height >= min_height && window.height <= max_size;
	}

	inline std::optional<int> integer(const std::string& value, int lo, int hi)
	{
		int result = 0;
		const auto parsed = std::from_chars(value.data(), value.data() + value.size(), result);
		if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size() ||
			result < lo || result > hi) return {};
		return result;
	}

	// Profiles are host policy, identified by the original prepared ROM bytes
	// (and the normalized GB Memory map if present), never by a mutable
	// flash image, title, save filename or emulated hardware revision.
	using host_rom_identity::rom_key;

	struct hardware_settings
	{
		hardware_request model = hardware_request::automatic;
		compatibility_request compatibility = compatibility_request::automatic;
		bool operator==(const hardware_settings&) const = default;
	};

	struct rom_profile
	{
		std::optional<window_settings> window;
		std::optional<host_display::palette_id> palette;
		std::optional<input_settings> input;
		std::optional<hardware_settings> hardware;
		bool operator==(const rom_profile&) const = default;
	};

	// Capture only inherited presentation fields when leaving a ROM or
	// writing global defaults. Temporary tweaks to an overridden field
	// belong to the current session, not to the next ROM's defaults.
	inline void capture_global_presentation(const rom_profile& profile, const window_settings& window,
		host_display::palette_id palette, window_settings& global_window, host_display::palette_id& global_palette)
	{
		if (!profile.window) global_window = window;
		if (!profile.palette) global_palette = palette;
	}

	inline std::string rom_section(const std::string& key) { return "rom." + key; }

	inline const char* model_key(hardware_request model)
	{
		switch (model)
		{
		case hardware_request::dmg_0: return "dmg-0";
		case hardware_request::dmg_a: return "dmg-a";
		case hardware_request::dmg_b: return "dmg-b";
		case hardware_request::dmg_c: return "dmg-c";
		case hardware_request::cgb_0: return "cgb-0";
		case hardware_request::cgb_a: return "cgb-a";
		case hardware_request::cgb_b: return "cgb-b";
		case hardware_request::cgb_c: return "cgb-c";
		case hardware_request::cgb_d: return "cgb-d";
		case hardware_request::cgb_e: return "cgb-e";
		case hardware_request::sgb1: return "sgb1";
		case hardware_request::sgb2: return "sgb2";
		case hardware_request::mgb: return "mgb";
		default: return "auto";
		}
	}

	inline rom_profile read_rom(const host_config::document& doc, const std::string& key,
		std::string& error)
	{
		rom_profile result;
		error.clear();
		if (key.empty()) return result;
		const auto section = rom_section(key);
		const auto* entries = doc.find(section.c_str());
		if (!entries) return result;
		auto warn = [&](const char* group) {
			if (!error.empty()) error += "\n";
			error += std::string("Invalid ROM ") + group + " preferences; using global defaults.";
		};
		std::optional<int> width, height, scale, fullscreen;
		bool window_seen = false, hardware_seen = false, hardware_valid = true, controls = false;
		hardware_settings hardware;
		for (const auto& line : *entries)
		{
			std::string name, value;
			if (!host_config::assignment(line.text, name, value)) continue;
			name = host_config::section_name(name);
			value = host_config::section_name(value);
			if (name == "windowwidth") { window_seen = true; width = integer(value, min_width, max_size); }
			else if (name == "windowheight") { window_seen = true; height = integer(value, min_height, max_size); }
			else if (name == "windowscale") { window_seen = true; scale = integer(value, 2, 6); }
			else if (name == "fullscreen") { window_seen = true; fullscreen = integer(value, 0, 1); }
			else if (name == "dmgpalette")
			{
				result.palette.reset();
				for (const auto& palette : host_display::palettes)
					if (value == palette.key) result.palette = palette.id;
				if (!result.palette) warn("palette");
			}
			else if (name == "model")
			{
				hardware_seen = true;
				hardware_valid &= parse_hardware_request(value, hardware.model);
			}
			else if (name == "compatibility")
			{
				hardware_seen = true;
				hardware_valid &= parse_compatibility_request(value, hardware.compatibility);
			}
			else if (name == "controls")
			{
				controls = value == "1";
				if (!controls && value != "0") warn("control");
			}
		}
		if (window_seen)
		{
			if (width && height && scale && fullscreen)
				result.window = window_settings{*width, *height, *scale, *fullscreen != 0};
			else warn("window");
		}
		if (hardware_seen)
		{
			if (hardware_valid && valid_hardware_request(hardware.model, hardware.compatibility))
				result.hardware = hardware;
			else warn("hardware");
		}
		if (controls)
		{
			input_settings input;
			bool valid = true;
			for (bool pad : {false, true})
			{
				const auto* bindings = doc.find((section + (pad ? ".joypad" : ".keyboard")).c_str());
				if (!bindings) { valid = false; continue; }
				for (const auto& line : *bindings)
				{
					std::string name, value;
					if (!host_config::assignment(line.text, name, value)) { valid = false; continue; }
					name = host_config::section_name(name);
					if (pad && name == "rumble")
					{
						const auto strength = integer(value, 0, 100);
						if (strength) input.rumble = *strength; else valid = false;
					}
					else if (pad && name == "sgbextendedcontrols")
					{
						const auto extended = integer(value, 0, 1);
						if (extended) input.sgb_extended = *extended != 0; else valid = false;
					}
					else if (pad && name == "motionx") input.motion_x = value;
					else if (pad && name == "motiony") input.motion_y = value;
					else
					{
						size_t i = 0;
						while (i < actions.size() && name != host_config::section_name(actions[i])) ++i;
						if (i == actions.size() || value.empty()) { valid = false; continue; }
						(pad ? input.gamepad : input.keyboard)[i].push_back(value);
					}
				}
			}
			for (size_t i = 0; i < core_gb_action_count; ++i)
				if (input.keyboard[i].empty() || input.gamepad[i].empty()) valid = false;
			if (valid) result.input = std::move(input);
			else warn("control");
		}
		return result;
	}

	inline hardware_settings choose_hardware(const rom_profile& profile, hardware_settings defaults,
		bool explicit_launch)
	{
		return !explicit_launch && profile.hardware ? *profile.hardware : defaults;
	}

	struct rom_change
	{
		std::string key;
		rom_profile profile;
	};

	// Quote MRU values so Windows backslashes, Unicode, spaces, equals
	// signs, and unusual POSIX filenames survive a round trip. Plain paths
	// are accepted for hand-edited configurations.
	inline std::string encode_path(const std::string& path)
	{
		std::string result = "\"";
		for (char ch : path)
		{
			switch (ch)
			{
			case '\\': result += "\\\\"; break;
			case '"': result += "\\\""; break;
			case '\n': result += "\\n"; break;
			case '\r': result += "\\r"; break;
			case '\t': result += "\\t"; break;
			default: result += ch; break;
			}
		}
		return result + '"';
	}

	inline std::optional<std::string> decode_path(const std::string& value)
	{
		if (value.empty()) return {};
		if (value.front() != '"') return value;
		std::string result;
		for (size_t i = 1; i < value.size(); ++i)
		{
			char ch = value[i];
			if (ch == '"')
				return i + 1 == value.size() && !result.empty() ?
					std::optional<std::string>(std::move(result)) : std::nullopt;
			if (ch == '\\')
			{
				if (++i == value.size()) return {};
				switch (value[i])
				{
				case '\\': ch = '\\'; break;
				case '"': ch = '"'; break;
				case 'n': ch = '\n'; break;
				case 'r': ch = '\r'; break;
				case 't': ch = '\t'; break;
				default: return {};
				}
			}
			result += ch;
		}
		return {};
	}

	inline void touch(std::vector<std::string>& recent, const std::string& path)
	{
		if (path.empty()) return;
		recent.erase(std::remove(recent.begin(), recent.end(), path), recent.end());
		recent.insert(recent.begin(), path);
		if (recent.size() > recent_limit) recent.resize(recent_limit);
	}

	struct settings
	{
		window_settings window;
		std::optional<host_window_position> main_position;
		bool main_maximized = false;
		output_settings output;
		bool auto_hide_bars = false;
		bool toast_notifications = true;
		bool rtc_while_paused = false;
		bool rtc_state_restore = false;
		uint64_t recovery_overspeed = host_frame_pacer::default_recovery_overspeed;
		int fast_forward_speed = host_fast_forward_pacer::default_speed;
		bool fast_forward_toggle = false, fast_forward_rtc = true;
		int rewind_seconds = rewind_history::default_seconds;
		int battery_checkpoint_seconds = 0;
		std::vector<std::string> recent;
		host_rom_library::preferences library;
		debug_window_positions debug_positions;
	};

	inline settings read(const host_config::document& doc)
	{
		settings result;
		std::optional<int> width, height, window_x, window_y;
		int scale = 6;
		bool fullscreen = false;
		if (const auto* entries = doc.find("options"))
			for (const auto& line : *entries)
			{
				std::string key, value;
				if (!host_config::assignment(line.text, key, value)) continue;
				key = host_config::section_name(key);
				if (key == "windowwidth") width = integer(value, min_width, max_size);
				else if (key == "windowheight") height = integer(value, min_height, max_size);
				else if (key == "windowx") window_x = integer(value, -window_position_limit, window_position_limit);
				else if (key == "windowy") window_y = integer(value, -window_position_limit, window_position_limit);
				else if (key == "windowmaximized") result.main_maximized = integer(value, 0, 1).value_or(0) != 0;
				else if (key == "windowscale") scale = integer(value, 2, 6).value_or(6);
				else if (key == "fullscreen") fullscreen = integer(value, 0, 1).value_or(0) != 0;
				else if (key == "volume") result.output.volume = integer(value, 0, 100).value_or(100);
				else if (key == "mute") result.output.muted = integer(value, 0, 1).value_or(0) != 0;
				else if (key == "dmgpalette") result.output.palette = host_display::palette_from_key(host_config::section_name(value));
				else if (key == "autohidebars") result.auto_hide_bars = integer(value, 0, 1).value_or(0) != 0;
				else if (key == "toastnotifications") result.toast_notifications = integer(value, 0, 1).value_or(1) != 0;
				else if (key == "rtcstaterestore") result.rtc_state_restore = integer(value, 0, 1).value_or(0) != 0;
				else if (key == "rtcwhilepaused") result.rtc_while_paused = integer(value, 0, 1).value_or(0) != 0;
				else if (key == "fastforwardspeed") result.fast_forward_speed = integer(value,
					host_fast_forward_pacer::min_speed, host_fast_forward_pacer::max_speed).value_or(host_fast_forward_pacer::default_speed);
				else if (key == "fastforwardtoggle") result.fast_forward_toggle = integer(value, 0, 1).value_or(0) != 0;
				else if (key == "fastforwardrtc") result.fast_forward_rtc = integer(value, 0, 1).value_or(1) != 0;
				else if (key == "rewindseconds") result.rewind_seconds = integer(value, 0,
					rewind_history::max_seconds).value_or(rewind_history::default_seconds);
				else if (key == "batterycheckpointseconds") result.battery_checkpoint_seconds = integer(value, 0,
					host_battery_checkpoint::max_seconds).value_or(0);
				else if (key == "maxrecoveryoverspeed")
					result.recovery_overspeed = host_frame_pacer::parse_recovery_overspeed(value).
						value_or(host_frame_pacer::default_recovery_overspeed);
				else if (key == "recentrom")
				{
					const auto path = decode_path(value);
					if (path && result.recent.size() < recent_limit &&
						std::find(result.recent.begin(), result.recent.end(), *path) == result.recent.end())
						result.recent.push_back(*path);
				}
			}
		if (const auto* entries = doc.find("rom_library"))
		{
			// Limit untrusted hand-edited history independently of library size.
			for (const auto& line : *entries)
			{
				std::string key, value;
				if (!host_config::assignment(line.text, key, value)) continue;
				key = host_config::section_name(key);
				if (key == "folder")
				{
					const auto path = decode_path(value);
					auto& folders = result.library.folders;
					if (path && host_rom_library::valid_folder(*path) &&
						folders.size() < host_rom_library::folder_limit &&
						std::find(folders.begin(), folders.end(), *path) == folders.end())
						folders.push_back(*path);
				}
				else if (key == "played" && result.library.history.size() < host_rom_library::history_limit)
				{
					const auto separator = value.find(' ');
					if (separator == std::string::npos) continue;
					const auto identity = value.substr(0, separator);
					const auto time = host_config::trim(value.substr(separator + 1));
					int64_t timestamp = 0;
					const auto parsed = std::from_chars(time.data(), time.data() + time.size(), timestamp);
					if (parsed.ec == std::errc{} && parsed.ptr == time.data() + time.size() &&
						timestamp > 0 && timestamp <= 253402300799LL &&
						host_rom_identity::valid_key(identity) &&
						!host_rom_library::last_played(result.library, identity))
						result.library.history.push_back({identity, timestamp});
				}
			}
		}
		if (const auto* entries = doc.find("debug_windows"))
			for (const auto& line : *entries)
			{
				std::string key, value;
				if (!host_config::assignment(line.text, key, value)) continue;
				key = host_config::section_name(key);
				const auto comma = value.find(',');
				if (comma == std::string::npos) continue;
				const auto x = integer(host_config::trim(value.substr(0, comma)),
					-window_position_limit, window_position_limit);
				const auto y = integer(host_config::trim(value.substr(comma + 1)),
					-window_position_limit, window_position_limit);
				if (!x || !y) continue;
				for (size_t i = 0; i < debug_window_keys.size(); ++i)
					if (key == host_config::section_name(debug_window_keys[i]))
						result.debug_positions[i] = debug_window_position{*x, *y};
			}
		result.window = scaled_window(scale);
		result.window.fullscreen = fullscreen;
		if (width && height) { result.window.width = *width; result.window.height = *height; }
		if (window_x && window_y) result.main_position = host_window_position{*window_x, *window_y};
		return result;
	}

	// Insert into the first matching section and remove managed entries
	// from later duplicate sections, leaving all other original bytes
	// (including comments, BOM, line endings and unknown settings) alone.
	inline void replace(std::string& text, const std::string& section,
		const std::vector<std::string>& keys, const std::vector<std::string>& entries,
		bool all_entries = false)
	{
		const std::string eol = text.find("\r\n") != std::string::npos ? "\r\n" : "\n";
		std::string out;
		size_t pos = 0;
		if (text.compare(0, 3, "\xEF\xBB\xBF") == 0) { out = text.substr(0, 3); pos = 3; }
		bool inside = false, found = false, inserted = false;
		auto append_entries = [&] {
			if (inserted) return;
			if (!out.empty() && out.back() != '\n' && out != "\xEF\xBB\xBF") out += eol;
			for (const auto& entry : entries) out += entry + eol;
			inserted = true;
		};
		while (pos < text.size())
		{
			auto end = text.find('\n', pos);
			end = end == std::string::npos ? text.size() : end + 1;
			const auto raw = text.substr(pos, end - pos);
			const auto line = host_config::trim(raw);
			if (!line.empty() && line.front() == '[')
			{
				if (inside) append_entries();
				inside = host_config::section_name(host_config::trim(line.substr(1, line.size() - 2))) == section;
				found |= inside;
			}
			else if (inside && !line.empty() && line.front() != '#' && line.front() != ';')
			{
				std::string key, value;
				if (all_entries || (host_config::assignment(line, key, value) &&
					std::find(keys.begin(), keys.end(), host_config::section_name(key)) != keys.end()))
				{
					pos = end;
					continue;
				}
			}
			out += raw;
			pos = end;
		}
		if (inside) append_entries();
		if (!found)
		{
			if (out.size() && out != "\xEF\xBB\xBF")
			{
				if (out.back() != '\n') out += eol;
				out += eol;
			}
			out += "[" + section + "]" + eol;
			append_entries();
		}
		text = std::move(out);
	}

	inline bool replace_rom(std::string& text, const rom_change& change, std::string& error)
	{
		if (change.key.empty() || change.key.size() > 64 ||
			change.key.find_first_not_of("0123456789abcdef-") != std::string::npos)
		{ error = "Invalid ROM identity."; return false; }
		const auto& profile = change.profile;
		std::vector<std::string> entries;
		if (profile.window)
		{
			const auto& w = *profile.window;
			if (!valid_window(w)) { error = "Invalid ROM window size or scale."; return false; }
			entries = {"WindowWidth = " + std::to_string(w.width),
				"WindowHeight = " + std::to_string(w.height),
				"WindowScale = " + std::to_string(w.scale),
				"Fullscreen = " + std::to_string(w.fullscreen)};
		}
		if (profile.palette)
		{
			if (host_display::palette(*profile.palette).id != *profile.palette)
			{ error = "Invalid ROM palette."; return false; }
			entries.push_back(std::string("DMGPalette = ") + host_display::palette(*profile.palette).key);
		}
		if (profile.hardware)
		{
			if (!valid_hardware_request(profile.hardware->model, profile.hardware->compatibility))
			{ error = "Compatibility override requires CGB hardware."; return false; }
			entries.push_back(std::string("Model = ") + model_key(profile.hardware->model));
			entries.push_back(std::string("Compatibility = ") + compatibility_request_name(profile.hardware->compatibility));
		}
		if (profile.input) entries.push_back("Controls = 1");
		const auto section = rom_section(change.key);
		replace(text, section, {"windowwidth", "windowheight", "windowscale", "fullscreen",
			"dmgpalette", "model", "compatibility", "controls"}, entries);
		for (bool pad : {false, true})
		{
			const auto name = section + (pad ? ".joypad" : ".keyboard");
			// A reset removes all owned settings but keeps section comments.
			replace(text, name, {}, profile.input ? input_lines(*profile.input, pad) :
				std::vector<std::string>{}, true);
		}
		return true;
	}

	// Creating the unified file must not disable the old input mappings.
	// Import their exact text (except a per-file BOM) and keep originals.
	inline bool migrate(const std::filesystem::path& directory, std::string& text, std::string& error)
	{
		for (const auto& item : {std::pair{"goodboy.keys", "keyboard"}, std::pair{"goodboy.pad", "joypad"}})
		{
			const auto path = host_path_to_utf8(directory / item.first);
			std::string legacy;
			const auto status = host_config::read_text(path, legacy);
			if (status == host_config::load_result::missing)
			{
				std::error_code ec;
				if (!std::filesystem::exists(directory / item.first, ec) && !ec) continue;
				error = "Cannot safely read legacy configuration: " + path;
				return false;
			}
			if (status != host_config::load_result::loaded)
			{
				error = "Cannot safely read legacy configuration: " + path;
				return false;
			}
			host_config::section parsed;
			if (host_config::parse_lines(path, legacy, parsed) != host_config::load_result::loaded ||
				std::any_of(parsed.begin(), parsed.end(), [](const auto& line) { return line.text.front() == '['; }))
			{
				error = "Cannot safely migrate legacy configuration: " + path;
				return false;
			}
			if (legacy.compare(0, 3, "\xEF\xBB\xBF") == 0) legacy.erase(0, 3);
			text += "[" + std::string(item.second) + "]\n" + legacy;
			if (text.back() != '\n') text += '\n';
			text += '\n';
		}
		std::error_code ec;
		const auto database = directory / "gamecontrollerdb.txt";
		if (std::filesystem::exists(database, ec))
		{
			if (!std::filesystem::is_regular_file(database, ec) || ec)
			{
				error = "Cannot safely migrate controller database reference.";
				return false;
			}
			text += "[gamecontrollerdb]\nFile = gamecontrollerdb.txt\n\n";
		}
		else if (ec)
		{
			error = "Cannot inspect legacy controller database.";
			return false;
		}
		return true;
	}

	// Same-directory replacement: never truncate the live file, or
	// remove it as a fallback if the filesystem cannot replace it.
	inline bool write_atomic(const std::filesystem::path& path, const std::string& text, std::string& error)
	{
		std::error_code ec;
		std::filesystem::path temporary;
		for (unsigned i = 0; i < 16; ++i)
		{
			temporary = path;
			temporary += ".tmp-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) +
				"-" + std::to_string(i);
			if (std::filesystem::create_directory(temporary, ec)) break;
			if (ec || i == 15)
			{
				error = "Cannot create a temporary configuration file.";
				return false;
			}
		}
		const auto file = temporary / "config";
		{
			std::ofstream out(file, std::ios::binary | std::ios::trunc);
			out.write(text.data(), static_cast<std::streamsize>(text.size()));
			out.close();
			if (!out)
			{
				std::filesystem::remove_all(temporary, ec);
				error = "Cannot write configuration.";
				return false;
			}
		}
		// Preserve existing file permissions on platforms that support it.
		const auto existing = std::filesystem::status(path, ec);
		if (!ec && std::filesystem::exists(existing))
		{
			std::filesystem::permissions(file, existing.permissions(), ec);
			if (ec)
			{
				std::filesystem::remove_all(temporary, ec);
				error = "Cannot preserve configuration permissions.";
				return false;
			}
		}
		ec.clear();
		std::filesystem::rename(file, path, ec);
		const bool ok = !ec;
		std::filesystem::remove_all(temporary, ec);
		if (!ok) error = "Cannot replace configuration; the original was not removed.";
		return ok;
	}

	struct changes
	{
		std::optional<window_settings> window;
		std::optional<host_window_position> main_position;
		std::optional<bool> main_maximized;
		debug_window_positions debug_positions;
		std::optional<output_settings> output;
		std::optional<bool> auto_hide_bars;
		std::optional<bool> toast_notifications;
		std::optional<bool> rtc_while_paused;
		std::optional<bool> rtc_state_restore;
		std::optional<uint64_t> recovery_overspeed;
		std::optional<int> fast_forward_speed, rewind_seconds, battery_checkpoint_seconds;
		std::optional<bool> fast_forward_toggle, fast_forward_rtc;
		std::optional<std::string> recent_rom;
		bool clear_recent = false;
		std::optional<std::string> library_add_folder, library_remove_folder;
		std::optional<host_rom_library::played> library_played;
		std::optional<rom_change> rom;
		std::optional<std::vector<std::string>> keyboard, joypad, hotkey_keyboard, hotkey_gamepad;
	};

	// An exclusive directory serializes the small read/modify/replace
	// transaction across emulator instances. Never remove another process's
	// lock. A crash during a write can leave this directory behind; report
	// the location rather than stealing it and risking configuration loss.
	class save_lock
	{
		std::filesystem::path directory;
		bool owned = false;
	public:
		explicit save_lock(const std::filesystem::path& path) : directory(path)
		{
			directory += ".lock";
			for (unsigned i = 0; i < 10; ++i)
			{
				std::error_code ec;
				if (std::filesystem::create_directory(directory, ec)) { owned = true; break; }
				if (ec) break;
				std::this_thread::sleep_for(std::chrono::milliseconds(10));
			}
		}
		~save_lock()
		{
			if (owned)
			{
				std::error_code ec;
				std::filesystem::remove(directory, ec);
			}
		}
		save_lock(const save_lock&) = delete;
		save_lock& operator=(const save_lock&) = delete;
		bool acquired() const { return owned; }
		std::string name() const { return host_path_to_utf8(directory); }
	};

	// Read the latest file while locked so two emulator instances retain
	// one another's MRU entries and unrelated settings.
	// Reject malformed or unreadable files rather than overwriting them.
	inline bool save(const std::string& config_path, const changes& change,
		settings& saved, std::string& error, host_config::document* saved_document = nullptr)
	{
		if (config_path.empty()) { error = "No writable configuration location."; return false; }
		try
		{
			auto path = host_path_from_utf8(config_path);
			std::error_code ec;
			// If the configuration is symlinked, update its target rather
			// than replacing the symlink with an ordinary file.
			if (std::filesystem::is_symlink(std::filesystem::symlink_status(path, ec)))
				path = std::filesystem::canonical(path);
			save_lock lock(path);
			if (!lock.acquired())
			{
				error = "Configuration is locked or unwritable: " + lock.name();
				return false;
			}
			const auto resolved_path = host_path_to_utf8(path);
			std::string text;
			const auto status = host_config::read_text(resolved_path, text);
			if (status == host_config::load_result::error)
			{
				error = "Cannot read existing configuration; it was not changed.";
				return false;
			}
			const auto original = text;
			if (status == host_config::load_result::missing)
			{
				std::error_code ec;
				if (std::filesystem::exists(path, ec) || ec)
				{
					error = "Cannot safely read existing configuration.";
					return false;
				}
				if (!migrate(path.parent_path(), text, error)) return false;
			}
			host_config::document doc;
			if (doc.parse(config_path, text) != host_config::load_result::loaded)
			{
				error = "The configuration is malformed; it was not changed.";
				return false;
			}
			saved = read(doc);
			// A newly created unified file also records the initial/default
			// window preferences, even if it was created by the MRU.
			if (change.window || status == host_config::load_result::missing)
			{
				const auto window = change.window.value_or(saved.window);
				if (!valid_window(window)) { error = "Invalid window size or scale."; return false; }
				saved.window = window;
				replace(text, "options", {"windowwidth", "windowheight", "windowscale", "fullscreen"}, {
					"WindowWidth = " + std::to_string(saved.window.width),
					"WindowHeight = " + std::to_string(saved.window.height),
					"WindowScale = " + std::to_string(saved.window.scale),
					"Fullscreen = " + std::to_string(saved.window.fullscreen)});
			}
			// Geometry and maximized state are independent of the display
			// presets. Only update them if this instance actually changed them.
			if (change.main_position)
			{
				const auto position = *change.main_position;
				if (position.x < -window_position_limit || position.x > window_position_limit ||
					position.y < -window_position_limit || position.y > window_position_limit)
				{ error = "Invalid window position."; return false; }
				saved.main_position = position;
				replace(text, "options", {"windowx", "windowy"}, {
					"WindowX = " + std::to_string(position.x), "WindowY = " + std::to_string(position.y)});
			}
			if (change.main_maximized.has_value())
			{
				saved.main_maximized = *change.main_maximized;
				replace(text, "options", {"windowmaximized"},
					{"WindowMaximized = " + std::to_string(saved.main_maximized)});
			}
			if (change.output || status == host_config::load_result::missing)
			{
				const auto output = change.output.value_or(saved.output);
				if (output.volume < 0 || output.volume > 100) { error = "Invalid volume."; return false; }
				if (host_display::palette(output.palette).id != output.palette) { error = "Invalid DMG palette."; return false; }
				saved.output = output;
				replace(text, "options", {"volume", "mute", "dmgpalette"}, {
					"Volume = " + std::to_string(output.volume),
					"Mute = " + std::to_string(output.muted),
					std::string("DMGPalette = ") + host_display::palette(output.palette).key});
			}
			if (change.auto_hide_bars.has_value() || status == host_config::load_result::missing)
			{
				saved.auto_hide_bars = change.auto_hide_bars.value_or(saved.auto_hide_bars);
				replace(text, "options", {"autohidebars"},
					{"AutoHideBars = " + std::to_string(saved.auto_hide_bars)});
			}
			if (change.toast_notifications.has_value() || status == host_config::load_result::missing)
			{
				saved.toast_notifications = change.toast_notifications.value_or(saved.toast_notifications);
				replace(text, "options", {"toastnotifications"},
					{"ToastNotifications = " + std::to_string(saved.toast_notifications)});
			}
			if (change.rtc_state_restore.has_value() || status == host_config::load_result::missing)
			{
				saved.rtc_state_restore = change.rtc_state_restore.value_or(saved.rtc_state_restore);
				replace(text, "options", {"rtcstaterestore"},
					{"RTCStateRestore = " + std::to_string(saved.rtc_state_restore)});
			}
			if (change.rtc_while_paused.has_value() || status == host_config::load_result::missing)
			{
				saved.rtc_while_paused = change.rtc_while_paused.value_or(saved.rtc_while_paused);
				replace(text, "options", {"rtcwhilepaused"},
					{"RTCWhilePaused = " + std::to_string(saved.rtc_while_paused)});
			}
			if (change.recovery_overspeed.has_value() || status == host_config::load_result::missing)
			{
				saved.recovery_overspeed = change.recovery_overspeed.value_or(saved.recovery_overspeed);
				replace(text, "options", {"maxrecoveryoverspeed"},
					{"MaxRecoveryOverspeed = " + std::to_string(saved.recovery_overspeed)});
			}
			if (change.fast_forward_speed.has_value() || status == host_config::load_result::missing)
			{
				const int speed = change.fast_forward_speed.value_or(saved.fast_forward_speed);
				if (speed < host_fast_forward_pacer::min_speed || speed > host_fast_forward_pacer::max_speed)
				{ error = "Invalid fast-forward speed."; return false; }
				saved.fast_forward_speed = speed;
				replace(text, "options", {"fastforwardspeed"}, {"FastForwardSpeed = " + std::to_string(speed)});
			}
			if (change.fast_forward_toggle.has_value() || status == host_config::load_result::missing)
			{
				saved.fast_forward_toggle = change.fast_forward_toggle.value_or(saved.fast_forward_toggle);
				replace(text, "options", {"fastforwardtoggle"}, {"FastForwardToggle = " + std::to_string(saved.fast_forward_toggle)});
			}
			if (change.fast_forward_rtc.has_value() || status == host_config::load_result::missing)
			{
				saved.fast_forward_rtc = change.fast_forward_rtc.value_or(saved.fast_forward_rtc);
				replace(text, "options", {"fastforwardrtc"}, {"FastForwardRTC = " + std::to_string(saved.fast_forward_rtc)});
			}
			if (change.rewind_seconds.has_value() || status == host_config::load_result::missing)
			{
				const int seconds = change.rewind_seconds.value_or(saved.rewind_seconds);
				if (seconds < 0 || seconds > rewind_history::max_seconds)
				{ error = "Invalid rewind history duration."; return false; }
				saved.rewind_seconds = seconds;
				replace(text, "options", {"rewindseconds"}, {"RewindSeconds = " + std::to_string(seconds)});
			}
			if (change.battery_checkpoint_seconds.has_value() || status == host_config::load_result::missing)
			{
				const int seconds = change.battery_checkpoint_seconds.value_or(saved.battery_checkpoint_seconds);
				if (seconds < 0 || seconds > host_battery_checkpoint::max_seconds)
				{ error = "Invalid battery checkpoint interval."; return false; }
				saved.battery_checkpoint_seconds = seconds;
				replace(text, "options", {"batterycheckpointseconds"},
					{"BatteryCheckpointSeconds = " + std::to_string(seconds)});
			}
			// Update only windows that this instance has repositioned. Leave
			// the other positions, including concurrent edits, untouched.
			for (size_t i = 0; i < debug_window_keys.size(); ++i)
				if (const auto position = change.debug_positions[i])
				{
					saved.debug_positions[i] = position;
					const std::string key = debug_window_keys[i];
					replace(text, "debug_windows", {host_config::section_name(key)},
						{key + " = " + std::to_string(position->x) + "," + std::to_string(position->y)});
				}
			if (change.clear_recent || change.recent_rom)
			{
				if (change.clear_recent) saved.recent.clear();
				if (change.recent_rom) touch(saved.recent, *change.recent_rom);
				std::vector<std::string> entries;
				for (const auto& rom : saved.recent) entries.push_back("RecentROM = " + encode_path(rom));
				replace(text, "options", {"recentrom"}, entries);
			}
			if (change.library_add_folder || change.library_remove_folder)
			{
				auto& folders = saved.library.folders;
				if (change.library_remove_folder) std::erase(folders, *change.library_remove_folder);
				if (change.library_add_folder)
				{
					const auto& folder = *change.library_add_folder;
					if (!host_rom_library::valid_folder(folder))
					{ error = "Invalid ROM library folder."; return false; }
					if (std::find(folders.begin(), folders.end(), folder) == folders.end())
					{
						if (folders.size() >= host_rom_library::folder_limit)
						{ error = "ROM library folder limit reached."; return false; }
						folders.push_back(folder);
					}
				}
				std::vector<std::string> entries;
				for (const auto& folder : folders) entries.push_back("Folder = " + encode_path(folder));
				replace(text, "rom_library", {"folder"}, entries);
			}
			if (change.library_played && !saved.library.folders.empty())
			{
				auto& history = saved.library.history;
				host_rom_library::touch(history, *change.library_played);
				std::vector<std::string> entries;
				for (const auto& item : history)
					entries.push_back("Played = " + item.key + " " + std::to_string(item.time));
				replace(text, "rom_library", {"played"}, entries);
			}
			if (change.rom && !replace_rom(text, *change.rom, error)) return false;
			if (change.keyboard) replace(text, "keyboard", {}, *change.keyboard, true);
			if (change.joypad) replace(text, "joypad", {}, *change.joypad, true);
			if (change.hotkey_keyboard) replace(text, host_hotkeys::section(false), host_hotkeys::keys(), *change.hotkey_keyboard);
			if (change.hotkey_gamepad) replace(text, host_hotkeys::section(true), host_hotkeys::keys(), *change.hotkey_gamepad);
			if (doc.parse(config_path, text) != host_config::load_result::loaded)
			{
				error = "Cannot generate a valid configuration.";
				return false;
			}
			std::string current;
			if (host_config::read_text(resolved_path, current) != status || current != original)
			{
				error = "Configuration changed during the update; it was not overwritten.";
				return false;
			}
			if (!(status == host_config::load_result::loaded && text == original) &&
				!write_atomic(path, text, error)) return false;
			if (saved_document) *saved_document = std::move(doc);
			return true;
		}
		catch (const std::exception& e)
		{
			error = std::string("Cannot save configuration: ") + e.what();
			return false;
		}
	}
}

// Main-thread access to the effective startup bindings and the same
// resolver/validator used by the configuration loader. Resolve once before
// persisting, then publish the validated host-only settings.
std::string core_config_file();
frontend_preferences::input_settings core_get_input_settings(bool defaults = false);
struct prepared_input_settings
{
	host_input_maps maps{};
	unsigned rumble = 50;
	host_motion_axes motion{};
};
bool core_prepare_input_settings(const frontend_preferences::input_settings& input,
	prepared_input_settings& prepared, std::string& error);
void core_apply_input_settings(const prepared_input_settings& prepared);
bool core_validate_input_settings(const frontend_preferences::input_settings& input, std::string& error);
std::string core_keyboard_name(SDL_Scancode key);
std::string core_gamepad_name(unsigned control);
std::string core_gamepad_axis_name(SDL_GamepadAxis axis, bool positive);
