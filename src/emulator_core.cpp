#include "host_console.h"
#include "host_file_error.h"
#include "debug_log.h"
#include "save_state.h"
#include "cheats.h"
#include "state_storage.h"
#include "rewind_history.h"
#include <fstream>
#include "timing_debug.h"
#include "emulator_core.h"
#include "debugger_tools.h"
#include "peripheral_clock.h"
#include "cgb_peripheral_clock.h"
#include "host_pacing.h"
#include "host_wait.h"
#include "rtc.h"
#include "mbc7.h"
#include "tama5.h"
#include "mbc6.h"
#include "gb_memory.h"
#include "gb_mobile.h"
#include "macronix_flash.h"
#include "gb_camera.h"
#include "cartridge_infrared.h"
#include "host_motion.h"
#include "host_config.h"
#include "frontend_preferences.h"
#include "host_path.h"
#include "cart.h"
#include "cpu.h"
#include "timer.h"
#include "interrupts.h"
#include "ppu.h"
#include "memory_bus.h"
#include "joypad.h"
#include "sgb.h"
#include "apu.h"
#include "dma.h"
#include "serial.h"
#include "link_bgb.h"
#include "link_ir.h"
#include <chrono>
#include <thread>
#include <cstdlib>
#include <cstring>
#include <atomic>
#include <mutex>
#include <vector>
#include <array>
#include <cstdio>
#include <sstream>
#include <string>
#include "options.h"
#include "presentation.h"
#include "host_display.h"
#include <exception>

uint16_t host_sync_dots;
static gfx_context* gfx_apu_debug_ctx = nullptr;
static gfx_context* gfx_ppu_debug_ctx = nullptr;
// SDL main-thread state only. The bank selection is not the guest VBK register.
static unsigned core_ppu_debug_bank = 0;
static bool core_ppu_debug_has_bank1 = false;
static bool core_ppu_debug_redraw = false;
static bool core_apu_debug_redraw = false;
gfx_context* gfx_render_ctx = nullptr;
extern uint8_t cpu_halt_count;
extern bool cpu_crashed;
extern uint32_t cpu_instruction_counter;

// Only callbacks publish host events. The emulation thread consumes
// them at the same frame boundary as the old event loop.
static std::atomic<bool> core_quit_requested{false};
static std::atomic<bool> core_redraw_requested{false};
struct core_pad_device_event
{
	Uint32 type;
	SDL_JoystickID device;
};
static std::mutex core_input_mutex;
// Configured on the main thread for each cartridge session. Motion samples
// use the same mailbox lock and frame boundary as the existing input.
static std::atomic<bool> core_motion_enabled{false};
static host_motion_mode core_motion_mode = host_motion_mode::automatic;
static host_motion_axes core_motion_axes{}; // main-thread configuration
static host_motion_sample core_pending_motion{};
static host_motion_sample core_host_motion{}; // main-thread copy
static host_input_batch core_pending_input, core_frame_input;
// Device handles belong exclusively to the presentation thread.
static std::vector<core_pad_device_event> core_pending_devices;
static std::vector<core_pad_device_event> core_frame_devices;

// Host configuration only. The UI owns the configured map, while the
// worker consumes ordered snapshots at its existing input boundary.
struct core_key_binding
{
	const char* name;
	SDL_Scancode scancode;
	void (*set_pressed)(bool);
};

static constexpr std::array<core_key_binding, core_gb_action_count> core_default_keys = {{
	{"A",      SDL_SCANCODE_A,      on_joypad_button_a},
	{"B",      SDL_SCANCODE_S,      on_joypad_button_b},
	{"Select", SDL_SCANCODE_SPACE,  on_joypad_button_select},
	{"Start",  SDL_SCANCODE_RETURN, on_joypad_button_start},
	{"Right",  SDL_SCANCODE_RIGHT,  on_joypad_dpad_right},
	{"Left",   SDL_SCANCODE_LEFT,   on_joypad_dpad_left},
	{"Up",     SDL_SCANCODE_UP,     on_joypad_dpad_up},
	{"Down",   SDL_SCANCODE_DOWN,   on_joypad_dpad_down}
}};
// A scancode is either unbound (zero) or points at one joypad button
// (index + 1). The worker tracks physical keys separately from the OR of
// all keys assigned to a button; repeated key-down events do not count twice.
static const auto core_default_key_bindings = [] {
	std::array<uint8_t, SDL_SCANCODE_COUNT> keys{};
	for (size_t i = 0; i < core_default_keys.size(); ++i)
		keys[core_default_keys[i].scancode] = static_cast<uint8_t>(i + 1);
	return keys;
}();

// Buttons and the two directions of each analog axis share one physical
// control index space. Each device owns its held bits, just like the keyboard.
static const auto core_default_pad_bindings = [] {
	std::array<uint8_t, core_pad_control_count> bindings{};
	bindings[SDL_GAMEPAD_BUTTON_SOUTH] = 1;
	bindings[SDL_GAMEPAD_BUTTON_EAST] = 2;
	bindings[SDL_GAMEPAD_BUTTON_BACK] = 3;
	bindings[SDL_GAMEPAD_BUTTON_START] = 4;
	bindings[SDL_GAMEPAD_BUTTON_DPAD_RIGHT] = 5;
	bindings[SDL_GAMEPAD_BUTTON_DPAD_LEFT] = 6;
	bindings[SDL_GAMEPAD_BUTTON_DPAD_UP] = 7;
	bindings[SDL_GAMEPAD_BUTTON_DPAD_DOWN] = 8;
	bindings[core_pad_axis_control(SDL_GAMEPAD_AXIS_LEFTX, true)] = 5;
	bindings[core_pad_axis_control(SDL_GAMEPAD_AXIS_LEFTX, false)] = 6;
	bindings[core_pad_axis_control(SDL_GAMEPAD_AXIS_LEFTY, false)] = 7;
	bindings[core_pad_axis_control(SDL_GAMEPAD_AXIS_LEFTY, true)] = 8;
	return bindings;
}();
static const host_input_maps core_default_input_maps{core_default_key_bindings, core_default_pad_bindings};
// UI reads/writes; the worker reads the latest map only under the
// input mutex when preparing a brand-new cartridge.
static host_input_maps core_configured_maps = core_default_input_maps;
static host_input_state core_active_input(core_default_input_maps);
static unsigned core_rumble_percent = 50;
static std::string core_config_path;

// Motion settings select full bipolar axes, not digital half-axis
// bindings. A trailing minus reverses the corresponding tilt direction.
static bool core_resolve_motion_axis(std::string name, SDL_GamepadAxis& axis, bool& invert)
{
	if (name.empty() || name.front() == '+' || name.front() == '-') return false;
	const bool reversed = name.back() == '-';
	if (reversed || name.back() == '+') name.pop_back();
	auto resolved = SDL_GetGamepadAxisFromString(name.c_str());
	if (resolved != SDL_GAMEPAD_AXIS_LEFTX && resolved != SDL_GAMEPAD_AXIS_LEFTY &&
		resolved != SDL_GAMEPAD_AXIS_RIGHTX && resolved != SDL_GAMEPAD_AXIS_RIGHTY)
		return false;
	axis = resolved;
	invert = reversed;
	return true;
}

// Linux uses the XDG configuration directory, not SDL_GetPrefPath()'s
// XDG data directory. On other platforms preserve the portable layout.
static std::string core_binding_directory()
{
#if defined(__linux__)
	std::string directory;
	const char* config_home = SDL_getenv("XDG_CONFIG_HOME");
	// XDG base directories must be absolute. An empty or relative setting
	// is equivalent to leaving it unset.
	if (config_home && config_home[0] == '/')
		directory = config_home;
	else
	{
		const char* home = SDL_GetUserFolder(SDL_FOLDER_HOME);
		if (!home || home[0] != '/')
		{
			std::fprintf(stderr, "[Input] No user configuration directory; using default bindings.\n");
			return {};
		}
		directory = std::string(home) + ".config";
	}
	if (directory.back() != '/') directory += '/';
	directory += "goodboy";
	if (!SDL_CreateDirectory(directory.c_str()))
	{
		errorprintf("[Input] Cannot create configuration directory %s: %s; using default bindings.\n",
			directory.c_str(), SDL_GetError());
		return {};
	}
	return directory + '/';
#else
	const char* base = SDL_GetBasePath();
	return base ? std::string(base) : std::string{};
#endif
}

// Optional SDL-standard mapping database in the existing configuration
// directory. Let SDL interpret GUIDs, controls and platform selectors.
static void core_load_gamepad_mapping_file(const std::string& path, bool optional)
{
	SDL_PathInfo info{};
	if (!SDL_GetPathInfo(path.c_str(), &info))
	{
		if (!optional)
			errorprintf("[Input] Cannot find SDL mapping database %s: %s\n",
				path.c_str(), SDL_GetError());
		return;
	}
	if (info.type != SDL_PATHTYPE_FILE)
	{
		errorprintf("[Input] %s is not a regular file; keeping SDL gamepad mappings.\n", path.c_str());
		return;
	}
	SDL_IOStream* file = SDL_IOFromFile(path.c_str(), "rb");
	if (!file)
	{
		errorprintf("[Input] Cannot open %s: %s\n", path.c_str(), SDL_GetError());
		return;
	}
	// A UTF-8 BOM would otherwise become part of the first GUID on some
	// SDL releases. Consume it if present, or rewind to the original byte.
	uint8_t prefix[3]{};
	const size_t read = SDL_ReadIO(file, prefix, sizeof(prefix));
	const bool bom = read == sizeof(prefix) &&
		prefix[0] == 0xEF && prefix[1] == 0xBB && prefix[2] == 0xBF;
	if (SDL_GetIOStatus(file) == SDL_IO_STATUS_ERROR ||
		(!bom && SDL_SeekIO(file, 0, SDL_IO_SEEK_SET) < 0))
	{
		errorprintf("[Input] Cannot read %s: %s\n", path.c_str(), SDL_GetError());
		SDL_CloseIO(file);
		return;
	}
	// SDL owns the stream from here. A new mapping for an already
	// connected joystick generates the existing GAMEPAD_ADDED event.
	const int added = SDL_AddGamepadMappingsFromIO(file, true);
	if (added < 0)
		errorprintf("[Input] Cannot load SDL gamepad mappings from %s: %s\n",
			path.c_str(), SDL_GetError());
	else
		dbgprintf("[Input] Loaded %s (%d new SDL gamepad mapping%s).\n",
			path.c_str(), added, added == 1 ? "" : "s");
}

// Legacy installations keep working until a unified configuration exists.
static void core_load_gamepad_mappings(const std::string& directory)
{
	if (!directory.empty())
		core_load_gamepad_mapping_file(directory + "gamecontrollerdb.txt", true);
}

// Load optional full SDL databases, then inline records, so local
// mappings override community entries. SDL handles platform filtering
// and device remapping exactly as it does for the standalone database.
static void core_load_config_mappings(const std::string& directory,
	const std::string& path, const host_config::section& entries)
{
	std::string mappings;
	for (const auto& entry : entries)
	{
		std::string key, value;
		const auto equal = entry.text.find('=');
		const auto comma = entry.text.find(',');
		if (equal != std::string::npos && (comma == std::string::npos || equal < comma))
		{
			if (!host_config::assignment(entry.text, key, value) || value.empty())
			{
				errorprintf("[Input] %s:%u: expected File = path or an SDL mapping.\n",
					path.c_str(), entry.number);
				continue;
			}
			if (!SDL_strcasecmp(key.c_str(), "File"))
			{
				auto file = host_path_from_utf8(value);
				if (!file.is_absolute()) file = host_path_from_utf8(directory) / file;
				core_load_gamepad_mapping_file(host_path_to_utf8(file), false);
				continue;
			}
			if (SDL_strcasecmp(key.c_str(), "Mapping"))
			{
				errorprintf("[Input] %s:%u: unknown gamecontrollerdb setting.\n",
					path.c_str(), entry.number);
				continue;
			}
		}
		else
			value = entry.text;

		// A raw mapping is CSV, not a key/value action binding.
		// Leave validation of GUIDs, controls and platform selectors to SDL.
		if (value.find(',') == std::string::npos)
		{
			errorprintf("[Input] %s:%u: expected an SDL mapping record.\n",
				path.c_str(), entry.number);
			continue;
		}
		mappings += value;
		mappings += '\n';
	}
	if (mappings.empty()) return;
	SDL_IOStream* file = SDL_IOFromConstMem(mappings.data(), mappings.size());
	if (!file)
	{
		errorprintf("[Input] Cannot open inline SDL mappings from %s: %s\n",
			path.c_str(), SDL_GetError());
		return;
	}
	const int added = SDL_AddGamepadMappingsFromIO(file, true);
	if (added < 0)
		errorprintf("[Input] Cannot load inline SDL mappings from %s: %s\n",
			path.c_str(), SDL_GetError());
	else
		dbgprintf("[Input] Loaded %s [gamecontrollerdb] (%d new SDL gamepad mapping%s).\n",
			path.c_str(), added, added == 1 ? "" : "s");
}

// Same alias/partial-override format for both input devices. Parse into
// temporary storage, including optional rumble and motion settings,
// before committing.
template<size_t N, typename Resolver>
static bool core_apply_bindings(const std::string& path, const char* kind,
	const host_config::section& entries, std::array<uint8_t, N>& bindings,
	Resolver resolve, unsigned* rumble = nullptr, host_motion_axes* motion = nullptr,
	std::string* validation_error = nullptr, bool* sgb_extended = nullptr)
{
	std::array<uint8_t, N> explicit_bindings{};
	unsigned seen = 0, line_number = 0;
	unsigned strength = rumble ? *rumble : 0;
	host_motion_axes axes{};
	unsigned motion_seen = 0;
	bool extended = sgb_extended && *sgb_extended, extended_seen = false;
	auto invalid = [&](const char* reason) {
		if (validation_error) *validation_error = std::string(kind) + ": " + reason;
		else errorprintf("[Input] %s:%u: %s; using default %s.\n",
			path.c_str(), line_number, reason, kind);
		return false;
	};
	for (const auto& entry : entries)
	{
		line_number = entry.number;
		std::string action, name;
		if (!host_config::assignment(entry.text, action, name))
		{
			return invalid("expected Action = input name");
		}
		if (sgb_extended && !SDL_strcasecmp(action.c_str(), "SGBExtendedControls"))
		{
			if (extended_seen || (name != "0" && name != "1"))
				return invalid("SGBExtendedControls must be 0 or 1 and occur only once");
			extended = name == "1";
			extended_seen = true;
			continue;
		}
		if (rumble && !SDL_strcasecmp(action.c_str(), "Rumble"))
		{
			if (name.empty() || name.size() > 3 || name.find_first_not_of("0123456789") != std::string::npos)
			{
				return invalid("rumble must be an integer from 0 to 100");
			}
			strength = static_cast<unsigned>(std::atoi(name.c_str()));
			if (strength > 100) { return invalid("rumble must be from 0 to 100"); }
			continue;
		}
		if (motion)
		{
			const bool x = !SDL_strcasecmp(action.c_str(), "MotionX");
			const bool y = !SDL_strcasecmp(action.c_str(), "MotionY");
			if (x || y)
			{
				const unsigned bit = x ? 1 : 2;
				if (motion_seen & bit) { return invalid("duplicate motion axis"); }
				if (!core_resolve_motion_axis(name, x ? axes.x : axes.y,
											  x ? axes.invert_x : axes.invert_y))
				{
					return invalid("motion axis must be leftx, lefty, rightx or righty (optional +/- suffix)");
				}
				motion_seen |= bit;
				continue;
			}
		}
		size_t i = 0;
		while (i < frontend_preferences::actions.size() &&
			SDL_strcasecmp(frontend_preferences::actions[i], action.c_str()) != 0) ++i;
		if (i == frontend_preferences::actions.size()) { return invalid("unknown joypad button"); }
		const int control = resolve(name);
		if (control < 0 || static_cast<size_t>(control) >= N)
		{
			return invalid("unknown input name");
		}
		if (explicit_bindings[control]) { return invalid("input already assigned"); }
		explicit_bindings[control] = static_cast<uint8_t>(i + 1);
		seen |= 1u << i;
	}
	if (motion_seen && (motion_seen != 3 || axes.x == axes.y))
	{
		return invalid("MotionX and MotionY must specify two distinct axes");
	}
	for (size_t control = 0; control < N; ++control)
	{
		const unsigned action = bindings[control];
		if (!action || (seen & (1u << (action - 1)))) continue;
		if (explicit_bindings[control]) { return invalid("input conflicts with a default"); }
		explicit_bindings[control] = static_cast<uint8_t>(action);
	}
	bindings = explicit_bindings;
	if (rumble) *rumble = strength;
	if (motion) *motion = axes;
	if (sgb_extended) *sgb_extended = extended;
	if (!validation_error) dbgprintf("[Input] Loaded %s [%s]\n", path.c_str(), kind);
	return true;
}

template<size_t N, typename Resolver>
static void core_load_bindings(const std::string& directory, const char* filename, const char* kind,
	std::array<uint8_t, N>& bindings, Resolver resolve, unsigned* rumble = nullptr,
	host_motion_axes* motion = nullptr)
{
	if (directory.empty()) return;
	const auto path = directory + filename;
	host_config::section entries;
	if (host_config::read_lines(path, entries) == host_config::load_result::loaded)
		core_apply_bindings(path, kind, entries, bindings, resolve, rumble, motion);
}

// Presentation-only settings editor. Resolve and validate the draft
// before writing configuration or publishing a worker update.
std::string core_config_file()
{
	return core_config_path;
}

std::string core_keyboard_name(SDL_Scancode key)
{
	const char* name = SDL_GetScancodeName(key);
	return name ? name : "";
}

std::string core_gamepad_name(unsigned control)
{
	if (control < core_pad_button_count)
	{
		const char* name = SDL_GetGamepadStringForButton(static_cast<SDL_GamepadButton>(control));
		return name ? name : "";
	}
	if (control >= core_pad_control_count) return {};
	const auto half = control - core_pad_button_count;
	const char* name = SDL_GetGamepadStringForAxis(static_cast<SDL_GamepadAxis>(half / 2));
	return name && *name ? std::string(name) + (half & 1 ? "+" : "-") : "";
}

std::string core_gamepad_axis_name(SDL_GamepadAxis axis, bool positive)
{
	if (axis < 0 || axis >= SDL_GAMEPAD_AXIS_COUNT) return {};
	if (!positive && (axis == SDL_GAMEPAD_AXIS_LEFT_TRIGGER || axis == SDL_GAMEPAD_AXIS_RIGHT_TRIGGER))
		return {};
	return core_gamepad_name(core_pad_axis_control(axis, positive));
}

frontend_preferences::input_settings core_get_input_settings(bool defaults)
{
	frontend_preferences::input_settings result;
	const auto& keys = defaults ? core_default_key_bindings : core_configured_maps.keys;
	const auto& pad = defaults ? core_default_pad_bindings : core_configured_maps.pad;
	for (unsigned i = 1; i < keys.size(); ++i)
		if (keys[i]) result.keyboard[keys[i] - 1].push_back(core_keyboard_name(static_cast<SDL_Scancode>(i)));
	for (unsigned i = 0; i < pad.size(); ++i)
		if (pad[i]) result.gamepad[pad[i] - 1].push_back(core_gamepad_name(i));
	result.rumble = defaults ? 50 : static_cast<int>(core_rumble_percent);
	result.sgb_extended = !defaults && core_configured_maps.sgb_extended;
	if (!defaults && core_motion_axes.configured())
	{
		result.motion_x = core_gamepad_axis_name(core_motion_axes.x, !core_motion_axes.invert_x);
		result.motion_y = core_gamepad_axis_name(core_motion_axes.y, !core_motion_axes.invert_y);
	}
	return result;
}

bool core_prepare_input_settings(const frontend_preferences::input_settings& input,
	prepared_input_settings& prepared, std::string& error)
{
	error.clear();
	auto section = [&](bool pad) {
		host_config::section entries;
		for (auto& line : frontend_preferences::input_lines(input, pad))
			entries.push_back({static_cast<unsigned>(entries.size() + 1), std::move(line)});
		return entries;
	};
	for (size_t i = 0; i < core_gb_action_count; ++i)
		if (input.keyboard[i].empty() || input.gamepad[i].empty())
		{
			error = "Each standard Game Boy action needs at least one keyboard and one gamepad binding.";
			return false;
		}
	prepared_input_settings next{core_default_input_maps, 50, {}};
	if (!core_apply_bindings("", "Keyboard", section(false), next.maps.keys, core_resolve_key, nullptr, nullptr, &error) ||
		!core_apply_bindings("", "Gamepad", section(true), next.maps.pad, core_resolve_pad, &next.rumble, &next.motion, &error, &next.maps.sgb_extended))
		return false;
	prepared = next;
	return true;
}

bool core_validate_input_settings(const frontend_preferences::input_settings& input, std::string& error)
{
	prepared_input_settings prepared;
	return core_prepare_input_settings(input, prepared, error);
}

struct core_host_pad
{
	SDL_JoystickID id;
	SDL_Gamepad* handle;
	bool can_rumble;
	Uint16 rumble_strength = 0;
	Uint64 next_refresh = 0;
	host_motion_pad motion{};
};
static std::vector<core_host_pad> core_host_pads;
static bool core_gamepads_available = false;

// Take a coherent host snapshot during attach/remap/focus regain. Locking
// SDL's joystick list also prevents new gamepad events overtaking it.
static void core_snapshot_pad(const core_host_pad& pad)
{
	std::array<core_input_event, 1 + SDL_GAMEPAD_BUTTON_COUNT + SDL_GAMEPAD_AXIS_COUNT> snapshot{};
	unsigned index = 0;
	snapshot[index++] = {core_input_kind::pad_connected, 0, 0, pad.id};
	for (unsigned b = 0; b < core_pad_button_count; ++b)
		snapshot[index++] = {core_input_kind::pad_button, b,
			SDL_GetGamepadButton(pad.handle, static_cast<SDL_GamepadButton>(b)), pad.id};
	for (unsigned a = 0; a < SDL_GAMEPAD_AXIS_COUNT; ++a)
		snapshot[index++] = {core_input_kind::pad_axis, a,
			SDL_GetGamepadAxis(pad.handle, static_cast<SDL_GamepadAxis>(a)), pad.id};
	std::lock_guard<std::mutex> lock(core_input_mutex);
	core_pending_input.events.insert(core_pending_input.events.end(), snapshot.begin(), snapshot.end());
}

static void core_close_pad(core_host_pad& pad)
{
	if (core_motion_enabled) pad.motion.close(pad.handle);
	if (pad.rumble_strength) SDL_RumbleGamepad(pad.handle, 0, 0, 0);
	SDL_CloseGamepad(pad.handle);
}

// Presentation-side integration. A frame's motor duty is represented by
// one amplitude, not a series of host motor commands. Cumulative snapshots
// retain all the on-time when the UI skips one or more guest frames.
static memory_bus_rumble_sample core_rumble_previous{};
static Uint16 core_rumble_strength = 0;
static Uint64 core_rumble_last_frame = 0;
static bool core_rumble_observing = false;
static std::atomic<bool> core_rumble_state_loaded{false};

static Uint16 core_sample_rumble(Uint64 now)
{
	const auto sample = memory_bus_rumble_snapshot();
	if (core_rumble_state_loaded.exchange(false) || !core_rumble_observing)
	{
		// Do not play historical pulses on a newly attached controller.
		core_rumble_previous = sample;
		core_rumble_observing = true;
		core_rumble_strength = 0;
		core_rumble_last_frame = now;
		return 0;
	}

	const uint32_t frames = sample.frames - core_rumble_previous.frames;
	if (frames)
	{
		const uint64_t clocks = uint64_t(frames) * host_frame_pacer::clocks_per_frame;
		const uint32_t on_clocks = sample.on_clocks - core_rumble_previous.on_clocks;
		core_rumble_previous = sample;
		core_rumble_last_frame = now;
		// The on-time counter wraps modulo 2^32. A gap of >= 2^32 T-clocks
		// or a cartridge reset cannot represent a current duty interval.
		if (clocks > UINT32_MAX || on_clocks > clocks)
			core_rumble_strength = 0;
		else
		{
			const unsigned maximum = 65535u * core_rumble_percent / 100u;
			const uint64_t scaled = uint64_t(on_clocks) * maximum;
			core_rumble_strength = static_cast<Uint16>((scaled + clocks / 2) / clocks);
		}
	}
	else if (now - core_rumble_last_frame >= 100)
	{
		// No new emulated time: stop stale output rather than refreshing
		// the last amplitude forever during a host/peer stall.
		core_rumble_strength = 0;
	}
	return core_rumble_strength;
}

// Publish only the latest complete sample, not the high-rate sensor
// event stream. Prefer any working motion sensor; otherwise use the first
// connected stick in attachment order. With no source the sample is neutral.
static void core_service_motion()
{
	host_motion_sample sample{};
	bool found = false;
	for (const auto& pad : core_host_pads)
		if (pad.motion.read_sensor(pad.handle, sample)) { found = true; break; }
	if (!found)
		for (const auto& pad : core_host_pads)
			if (pad.motion.read_stick(pad.handle, sample)) { found = true; break; }
	if (!found) sample = {};
	if (sample == core_host_motion) return;
	core_host_motion = sample;
	std::lock_guard<std::mutex> lock(core_input_mutex);
	core_pending_motion = sample;
}

// SDL handles and rumble calls are presentation-thread-only. No host call
// is made under core_input_mutex, or in the emulated cartridge bus path.
static void core_service_gamepads()
{
	if (!core_gamepads_available) return;
	{
		std::lock_guard<std::mutex> lock(core_input_mutex);
		core_frame_devices.swap(core_pending_devices);
	}
	for (const auto& event : core_frame_devices)
	{
		SDL_LockJoysticks();
		if (event.type == SDL_EVENT_WINDOW_FOCUS_GAINED)
		{
			for (const auto& pad : core_host_pads)
				if (SDL_GamepadConnected(pad.handle)) core_snapshot_pad(pad);
		}
		else
		{
			auto it = core_host_pads.begin();
			while (it != core_host_pads.end() && it->id != event.device) ++it;
			if (event.type == SDL_EVENT_GAMEPAD_REMOVED)
			{
				if (it != core_host_pads.end())
				{
					core_close_pad(*it);
					core_host_pads.erase(it);
				}
			}
			else
			{
				if (it == core_host_pads.end())
				{
					if (auto* handle = SDL_OpenGamepad(event.device))
					{
						const bool capable = SDL_GetBooleanProperty(SDL_GetGamepadProperties(handle),
							SDL_PROP_GAMEPAD_CAP_RUMBLE_BOOLEAN, false);
						core_host_pads.push_back({event.device, handle, capable});
						it = core_host_pads.end() - 1;
					}
				}
				if (it != core_host_pads.end() && SDL_GamepadConnected(it->handle))
				{
					if (core_motion_enabled) it->motion.configure(it->handle, core_motion_mode, core_motion_axes);
					core_snapshot_pad(*it);
				}
			}
		}
		SDL_UnlockJoysticks();
	}
	core_frame_devices.clear();
	if (core_motion_enabled) core_service_motion();
	bool capable = false;
	if (core_rumble_percent)
		for (const auto& pad : core_host_pads)
			if (pad.can_rumble) { capable = true; break; }
	if (!capable)
	{
		core_rumble_observing = false;
		return;
	}

	// Only meaningful amplitude changes or finite-request refreshes go
	// to SDL. The guest duty is exact; a tiny frame-alignment variation
	// (up to 16 of 65535 amplitude units and at most 1/256 of the smaller
	// nonzero amplitude) need not churn USB/Bluetooth motor commands.
	// Zero crossings and the periodic refresh always use the new level.
	const Uint64 now = SDL_GetTicks();
	const Uint16 strength = core_sample_rumble(now);
	for (auto& pad : core_host_pads)
	{
		if (!pad.can_rumble) continue;
		const unsigned smaller = strength < pad.rumble_strength ? strength : pad.rumble_strength;
		const unsigned difference = strength < pad.rumble_strength ?
			pad.rumble_strength - strength : strength - pad.rumble_strength;
		const bool unchanged = difference <= 16 && difference <= (smaller >> 8);
		if (unchanged && (!strength || now < pad.next_refresh)) continue;
		const bool ok = SDL_RumbleGamepad(pad.handle, strength, strength, strength ? 250 : 0);
		pad.rumble_strength = ok ? strength : 0;
		pad.next_refresh = now + 100;
		// A failed command need not be retried on every presentation.
		if (!ok) pad.can_rumble = false;
	}
}

// Frame boundary and all guest state are owned by the worker.
static bool core_frame_completed = false;
static bool core_state_input_resync = false;
static bool core_frame_stepping = false;
static bool core_guest_paused = false;
static bool core_verification_session = false; // worker-owned host lifetime, never serialized
static rewind_history core_rewind;
static bool core_rewinding = false, core_rewind_restore_rtc = false;
// Host-only guard; a restored rewind sample is not a checkpoint until a
// subsequent ordinary forward frame retires. Never serialized.
static bool core_checkpoint_needs_forward = false;
static bool core_rtc_while_paused = false;
static host_frame_pacer core_frame_pacer;
static host_fast_forward_pacer core_fast_forward_pacer;
static unsigned core_fast_forward_speed = 1;
static bool core_fast_forward_rtc = true;
static host_recovery_setting core_recovery_setting;

void core_host_set_recovery_overspeed(uint64_t percent)
{
	core_recovery_setting.publish(percent);
}
static bool core_previous_linked = false;
// Cartridge hardware is fixed for the duration of a run.
static bool core_cartridge_has_rtc = false;
static bool core_cartridge_has_mbc7 = false;
static bool core_cartridge_has_mbc6 = false;
static bool core_cartridge_has_flash = false;
static bool core_cartridge_has_camera = false;
static bool core_cartridge_has_ir = false;
static bool core_cartridge_has_rumble = false;
// Already counts the cartridge oscillator's T-clocks, independent of CPU
// HALT/STOP. RTC and rumble sample it on demand, not on each scheduling window.
static uint32_t frame_clock_counter = 0;
// Worker-owned host stream; never part of a save-state/rewind payload.
static input_movie::recording core_movie;
static input_movie::mode core_movie_mode = input_movie::mode::idle;
static std::filesystem::path core_movie_path;
static std::vector<uint8_t> core_movie_return_state;
static size_t core_movie_cursor = 0, core_movie_bytes = 0;
static std::string core_movie_error;
static std::optional<uint64_t> core_movie_actual_hash;
static bool core_movie_active() { return core_movie_mode != input_movie::mode::idle; }
static bool core_movie_terminal()
{
	return core_movie_mode == input_movie::mode::finished || core_movie_mode == input_movie::mode::failed;
}
static void core_movie_finish_boundary();
static void core_movie_fail(const char* error)
{
	core_movie_error = error;
	core_movie_mode = input_movie::mode::failed;
}
input_movie::status core_movie_status()
{
	const bool playback = !core_movie_return_state.empty();
	return {core_movie_mode, core_movie_cursor, core_movie.frames.size(), playback, core_movie_error,
		playback ? std::optional<uint64_t>(core_movie.final_hash) : std::nullopt, core_movie_actual_hash};
}

// Persistence only: wall-time coordinate of the last guest frame boundary.
// The RTC already receives every completed T-clock directly.  This anchor
// never feeds its divider, the scheduler, or the host frame pacer.
static host_frame_pacer::time_point core_rtc_frame_anchor{};
// Actual frame release, expressed at the same guest frame coordinate.
// Separate wake jitter from the time spent executing the remaining clocks.
static host_frame_pacer::time_point core_rtc_execution_anchor{};

static std::chrono::nanoseconds core_rtc_frame_phase()
{
	return std::chrono::nanoseconds(
		uint64_t(frame_clock_counter) * 1000000000ULL / hardware_clock_hz(current_hardware_model));
}


bool core_init_gfx_contexts();
void core_sleep_until(host_frame_pacer::clock::time_point targetTime);

// Main thread only: SDL video, input and renderer creation.
// The frontend may start without a cartridge; the worker owns cartridge load.
int core_init()
{
	if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO))
	{
		errorprintf("Could not initialize SDL: %s\n", SDL_GetError());
		return -1;
	}

	const std::string binding_dir = core_binding_directory();
	core_config_path = binding_dir.empty() ? std::string{} : binding_dir + host_config::filename;
	const auto& config_path = core_config_path;
	host_config::document config;
	const auto status = binding_dir.empty() ? host_config::load_result::missing : config.load(config_path);
	if (status == host_config::load_result::loaded)
	{
		if (const auto* keys = config.find("keyboard"))
			core_apply_bindings(config_path, "keyboard", *keys, core_configured_maps.keys, core_resolve_key);
		if (const auto* pad = config.find("joypad"))
			core_apply_bindings(config_path, "joypad", *pad, core_configured_maps.pad,
				core_resolve_pad, &core_rumble_percent, &core_motion_axes, nullptr, &core_configured_maps.sgb_extended);
	}
	else if (status == host_config::load_result::missing)
	{
		// Read old configurations only when the unified file is absent.
		core_load_bindings(binding_dir, "goodboy.keys", "keys", core_configured_maps.keys, core_resolve_key);
		core_load_bindings(binding_dir, "goodboy.pad", "controller bindings", core_configured_maps.pad,
			core_resolve_pad, &core_rumble_percent, &core_motion_axes);
	}
	core_active_input.reset(core_configured_maps);
	// A malformed unified file is not an invitation to load stale settings.
	core_gamepads_available = SDL_InitSubSystem(SDL_INIT_GAMEPAD);
	if (!core_gamepads_available)
		errorprintf("[Input] Gamepad initialization failed; keyboard remains available.\n");
	else if (status == host_config::load_result::loaded)
	{
		if (const auto* mappings = config.find("gamecontrollerdb"))
			core_load_config_mappings(binding_dir, config_path, *mappings);
	}
	else if (status == host_config::load_result::missing)
		core_load_gamepad_mappings(binding_dir);

	if (!core_init_gfx_contexts())
	{
		core_release_host();
		return -1;
	}
	return 0;
}

void core_apply_input_settings(const prepared_input_settings& next)
{
	// Main thread only. Publish the binding change in event order, even
	// if the worker is paused, idle or stalled in a serial wait.
	{
		std::lock_guard<std::mutex> lock(core_input_mutex);
		if (core_configured_maps != next.maps)
		{
			core_pending_input.remap(next.maps);
			core_configured_maps = next.maps;
		}
	}
	if (core_rumble_percent != next.rumble)
	{
		core_rumble_percent = next.rumble;
		core_rumble_observing = false;
		for (auto& pad : core_host_pads)
			if (pad.rumble_strength)
			{
				if (!SDL_RumbleGamepad(pad.handle, 0, 0, 0)) pad.can_rumble = false;
				pad.rumble_strength = 0;
				pad.next_refresh = 0;
			}
	}
	if (core_motion_axes != next.motion)
	{
		core_motion_axes = next.motion;
		if (core_motion_enabled)
		{
			for (auto& pad : core_host_pads)
				if (SDL_GamepadConnected(pad.handle))
					pad.motion.configure(pad.handle, core_motion_mode, core_motion_axes);
			core_service_motion();
		}
	}
}

void core_prepare_cartridge_input(bool mbc7)
{
	// Main thread only: existing controllers may need to change sensor mode
	// when a different cartridge is loaded.
	const char* mode = options::get("motion");
	core_motion_mode = host_motion_mode::automatic;
	if (mode && !std::strcmp(mode, "sensor")) core_motion_mode = host_motion_mode::sensor;
	else if (mode && !std::strcmp(mode, "stick")) core_motion_mode = host_motion_mode::stick;
	else if (mode && !std::strcmp(mode, "off")) core_motion_mode = host_motion_mode::off;
	if (core_motion_enabled)
		for (auto& pad : core_host_pads) pad.motion.close(pad.handle);
	core_motion_enabled = mbc7 && core_motion_mode != host_motion_mode::off;
	core_host_motion = {};
	{
		std::lock_guard<std::mutex> lock(core_input_mutex);
		core_pending_motion = {};
	}
	for (auto& pad : core_host_pads)
	{
		if (core_motion_enabled) pad.motion.configure(pad.handle, core_motion_mode, core_motion_axes);
		core_snapshot_pad(pad);
	}
	core_rumble_observing = false;
}

void core_prepare_cartridge_input()
{
	core_prepare_cartridge_input(!cartridge_gb_memory && cartridge_header->cartridge_type == 0x22);
}

void core_frontend_input_release()
{
	// Release keyboard sources even when ImGui consumes subsequent key-downs.
	std::lock_guard<std::mutex> lock(core_input_mutex);
	for (unsigned i = 1; i < core_configured_maps.keys.size(); ++i)
		if (core_configured_maps.keys[i]) core_pending_input.events.push_back({core_input_kind::key, i, 0});
}

void core_request_quit()
{
	core_quit_requested.store(true, std::memory_order_relaxed);
}

bool core_quitting()
{
	return core_quit_requested.load(std::memory_order_relaxed);
}

static void core_present_apu_debug(bool redraw)
{
	if (!gfx_apu_debug_ctx) return;
	const bool correcting_size = gfx_enforce_fixed_size(gfx_apu_debug_ctx);
	// Buttons must update even when the worker is paused or has no ROM.
	redraw = redraw || core_apu_debug_redraw || correcting_size;
	core_apu_debug_redraw = false;
	const auto* frame = apu_debug_presentation().consume(redraw);
	if (frame || redraw)
		gfx_present_apu_debug_frame(gfx_apu_debug_ctx, frame, apu_debug_channel_mutes());
}

static void core_present_ppu_debug(bool redraw)
{
	if (!gfx_ppu_debug_ctx) return;
	const bool correcting_size = gfx_enforce_fixed_size(gfx_ppu_debug_ctx);
	redraw = redraw || core_ppu_debug_redraw || correcting_size;
	const auto* frame = ppu_debug_presentation().consume(redraw);
	core_ppu_debug_redraw = false;
	if (!frame) return;
	core_ppu_debug_has_bank1 = frame->has_bank1();
	if (!core_ppu_debug_has_bank1) core_ppu_debug_bank = 0;
	gfx_present_ppu_debug_frame(gfx_ppu_debug_ctx, frame, core_ppu_debug_bank);
}

// Main thread only. Expose may be nested inside a native render/message
// call, so do not acquire a second consumer slot in a reentrant callback.
void core_present()
{
	static bool presenting = false;
	if (presenting || core_quitting()) return;
	presenting = true;
	core_service_gamepads();
	const bool redraw = core_redraw_requested.exchange(false, std::memory_order_relaxed);
	ppu_present_frame(redraw);
	core_present_ppu_debug(redraw);
	core_present_apu_debug(redraw);
	presenting = false;
}

// Main thread: upload only newly published LCD frames; ImGui owns drawing.
bool core_frontend_present(bool force_redraw)
{
	core_service_gamepads();
	const bool redraw = core_redraw_requested.exchange(false, std::memory_order_relaxed) || force_redraw;
	const bool updated = ppu_upload_frame(redraw);
	core_present_ppu_debug(redraw);
	core_present_apu_debug(redraw);
	return updated;
}

// These functions only run on the SDL main thread.
bool core_ppu_debug_visible()
{
	return gfx_ppu_debug_ctx != nullptr;
}

bool core_set_ppu_debug_visible(bool visible)
{
	if (visible == core_ppu_debug_visible()) return true;
	if (visible)
	{
		gfx_ppu_debug_ctx = gfx_init_viewer(VRAM_DEBUG_WIDTH, PPU_DEBUG_HEIGHT,
			"GoodBoy - PPU diagnostics", VRAM_DEBUG_WIDTH, PPU_DEBUG_HEIGHT, debug_window_kind::ppu);
		if (!gfx_ppu_debug_ctx) return false;
		gfx_present_ppu_debug_frame(gfx_ppu_debug_ctx, nullptr, 0);
		core_ppu_debug_redraw = true;
	}
	else
	{
		gfx_destroy(gfx_ppu_debug_ctx);
		gfx_ppu_debug_ctx = nullptr;
		core_ppu_debug_redraw = false;
	}
	core_ppu_debug_bank = 0;
	core_ppu_debug_has_bank1 = false;
	ppu_debug_request(visible);
	return true;
}

bool core_apu_debug_visible()
{
	return gfx_apu_debug_ctx != nullptr;
}

bool core_set_apu_debug_visible(bool visible)
{
	if (visible == core_apu_debug_visible()) return true;
	if (visible)
	{
		gfx_apu_debug_ctx = gfx_init_viewer(APU_DEBUG_WIDTH, APU_DEBUG_HEIGHT,
			"GoodBoy - APU diagnostics", APU_DEBUG_WIDTH, APU_DEBUG_HEIGHT, debug_window_kind::apu);
		if (!gfx_apu_debug_ctx) return false;
		gfx_present_apu_debug_frame(gfx_apu_debug_ctx, nullptr, apu_debug_channel_mutes());
		core_apu_debug_redraw = true;
	}
	else
	{
		gfx_destroy(gfx_apu_debug_ctx);
		gfx_apu_debug_ctx = nullptr;
		core_apu_debug_redraw = false;
		// Do not leave an inaudible channel hidden behind a closed viewer.
		apu_debug_set_channel_mutes(0);
	}
	apu_debug_request(visible);
	return true;
}

// Only host presentation actions, with the same mute/redraw behaviour as
// the legacy SDL buttons. No guest clocks or register writes here.
bool core_handle_imgui_debug_actions()
{
	const int bank = gfx_take_viewer_action(gfx_ppu_debug_ctx);
	if (core_ppu_debug_has_bank1 && bank >= 0 && bank <= 1 && unsigned(bank) != core_ppu_debug_bank)
	{
		core_ppu_debug_bank = unsigned(bank);
		core_ppu_debug_redraw = true;
	}
	const int channel = gfx_take_viewer_action(gfx_apu_debug_ctx);
	if (channel < 0 || channel >= 4) return false;
	apu_debug_set_channel_mutes(apu_debug_channel_mutes() ^ (1u << channel));
	core_apu_debug_redraw = true;
	return true;
}

bool core_handle_debug_window_event(const SDL_Event& event)
{
	if (event.type != SDL_EVENT_MOUSE_BUTTON_DOWN || event.button.button != SDL_BUTTON_LEFT || !event.button.windowID)
		return false;
	if (gfx_apu_debug_ctx && event.button.windowID == gfx_window_id(gfx_apu_debug_ctx))
	{
		const int channel = gfx_apu_debug_channel_at(gfx_apu_debug_ctx, event.button.x, event.button.y);
		if (channel < 0) return false;
		apu_debug_set_channel_mutes(apu_debug_channel_mutes() ^ (1u << channel));
		core_apu_debug_redraw = true;
		return true; // Wake the worker, including when paused or empty.
	}
	if (!gfx_ppu_debug_ctx || !core_ppu_debug_has_bank1 ||
		event.button.windowID != gfx_window_id(gfx_ppu_debug_ctx))
		return false;
	const int bank = gfx_ppu_debug_bank_at(gfx_ppu_debug_ctx, event.button.x, event.button.y);
	if (bank >= 0 && unsigned(bank) != core_ppu_debug_bank)
	{
		core_ppu_debug_bank = unsigned(bank);
		core_ppu_debug_redraw = true;
	}
	return false; // Bank selection is exclusively a presentation operation.
}

bool core_close_debug_window(SDL_WindowID id)
{
	if (!id) return false;
	if (gfx_ppu_debug_ctx && gfx_window_id(gfx_ppu_debug_ctx) == id)
		return core_set_ppu_debug_visible(false);
	if (gfx_apu_debug_ctx && gfx_window_id(gfx_apu_debug_ctx) == id)
		return core_set_apu_debug_visible(false);
	return false;
}

// After the worker has joined, or after partial host initialization.
void core_release_host()
{
	for (auto& pad : core_host_pads) core_close_pad(pad);
	core_host_pads.clear();
	gfx_destroy(gfx_render_ctx);
	gfx_render_ctx = nullptr;
	core_set_ppu_debug_visible(false);
	core_set_apu_debug_visible(false);
	SDL_Quit();
}

void core_handle_event(const SDL_Event& event)
{
	switch (event.type)
	{
	case SDL_EVENT_KEY_DOWN:
	case SDL_EVENT_KEY_UP:
	{
		// Auto-repeat is not a new physical press after focus release/remap.
		if (event.type == SDL_EVENT_KEY_DOWN && event.key.repeat) break;
		std::lock_guard<std::mutex> lock(core_input_mutex);
		core_pending_input.events.push_back({core_input_kind::key, static_cast<unsigned>(event.key.scancode), event.type == SDL_EVENT_KEY_DOWN});
		break;
	}
	case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
	case SDL_EVENT_GAMEPAD_BUTTON_UP:
	{
		std::lock_guard<std::mutex> lock(core_input_mutex);
		core_pending_input.events.push_back({core_input_kind::pad_button, event.gbutton.button,
			event.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN, event.gbutton.which});
		break;
	}
	case SDL_EVENT_GAMEPAD_AXIS_MOTION:
	{
		std::lock_guard<std::mutex> lock(core_input_mutex);
		core_pending_input.events.push_back({core_input_kind::pad_axis, event.gaxis.axis,
			event.gaxis.value, event.gaxis.which});
		break;
	}
	case SDL_EVENT_GAMEPAD_ADDED:
	case SDL_EVENT_GAMEPAD_REMOVED:
	case SDL_EVENT_GAMEPAD_REMAPPED:
	{
		std::lock_guard<std::mutex> lock(core_input_mutex);
		core_pending_devices.push_back({event.type, event.gdevice.which});
		if (event.type == SDL_EVENT_GAMEPAD_REMOVED)
			core_pending_input.events.push_back({core_input_kind::pad_removed, 0, 0, event.gdevice.which});
		break;
	}
	case SDL_EVENT_WINDOW_FOCUS_GAINED:
	{
		std::lock_guard<std::mutex> lock(core_input_mutex);
		core_pending_devices.push_back({event.type, 0});
		break;
	}
	case SDL_EVENT_WINDOW_EXPOSED:
		core_redraw_requested.store(true, std::memory_order_relaxed);
		break;
	case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
	case SDL_EVENT_QUIT:
		core_request_quit();
		break;
	default:
		break;
	}
}

static void core_apply_input(bool movie_boundary = false)
{
	// Playback owns the encoded motion source until the pre-playback
	// state is restored, even if a physical controller is still active.
	const bool motion_enabled = core_movie_return_state.empty() &&
		core_motion_enabled.load(std::memory_order_relaxed) && core_cartridge_has_mbc7;
	host_motion_sample motion{};
	{
		std::lock_guard<std::mutex> lock(core_input_mutex);
		core_frame_input.swap(core_pending_input);
		if (motion_enabled) motion = core_pending_motion;
	}
	if (motion_enabled) mbc7_set_acceleration(motion.x, motion.y);

	// Timestamp the existing guest oscillator boundary, including the
	// saved instruction phase. This ordinal is an input-stream index,
	// not a timebase: no movie code advances or dispatches clocks.
	const bool recording = movie_boundary && core_movie_mode == input_movie::mode::recording;
	const bool playing = movie_boundary && core_movie_mode == input_movie::mode::playing;
	input_movie::frame captured;
	if (recording && core_cartridge_has_mbc7) captured.motion = mbc7_get_motion_sample();
	if (recording || playing)
		captured.dots = (core_movie_cursor + uint64_t(1)) * host_frame_pacer::clocks_per_frame +
			frame_clock_counter - core_movie.phase;
	const auto remember = [&](uint8_t change) {
		if (!recording || core_movie_mode != input_movie::mode::recording) return;
		if (captured.changes.size() >= input_movie::max_changes)
		{
			core_movie_fail("Too many input changes at one movie boundary.");
			return;
		}
		try { captured.changes.push_back(change); }
		catch (const std::exception&) { core_movie_fail("Could not buffer input movie."); }
	};
	// Both sources deliver logical transitions through the same guest
	// joypad calls, preserving short press/release pairs and JOYP edges.
	const auto deliver = [&](unsigned action, bool down) {
		if (action <= core_gb_action_count)
		{
			core_default_keys[action - 1].set_pressed(down);
			remember(uint8_t((action - 1) | (down ? 8 : 0)));
		}
	};
	const auto deliver_sgb = [&](const std::array<uint8_t, 4>& players) {
		joypad_sgb_inputs(players);
		if (recording) for (auto mask : players) remember(mask);
	};

	if (playing)
	{
		// Track physical held state without letting it reach the guest.
		// On Stop, the ordinary state-restore resync reconciles it.
		core_frame_input.apply(core_active_input, [](unsigned, bool) {});
		const auto& frame = core_movie.frames[core_movie_cursor];
		if (frame.dots != captured.dots)
			core_movie_fail("Input movie guest-clock boundary mismatch.");
		else if (frame.motion.has_value() != core_cartridge_has_mbc7)
			core_movie_fail("Input movie motion format mismatch.");
		else
		{
			if (frame.motion) mbc7_set_motion_sample(*frame.motion);
			if (hardware_is_sgb())
			{
				if (!frame.changes.empty())
					deliver_sgb({frame.changes[0], frame.changes[1], frame.changes[2], frame.changes[3]});
			}
			else for (uint8_t change : frame.changes) deliver((change & 7) + 1, (change & 8) != 0);
			++core_movie_cursor;
		}
		core_state_input_resync = false;
	}
	else if (hardware_is_sgb())
	{
		const bool changed = !core_frame_input.events.empty() || core_state_input_resync;
		core_frame_input.apply(core_active_input, [](unsigned, bool) {});
		if (changed) deliver_sgb(core_active_input.sgb_players());
		core_state_input_resync = false;
	}
	else
	{
		core_frame_input.apply(core_active_input, deliver);
		if (core_state_input_resync)
		{
			for (unsigned action = 1; action <= core_gb_action_count; ++action)
				deliver(action, core_active_input.pressed(action));
			core_state_input_resync = false;
		}
	}
	core_frame_input.clear();
	if (recording && core_movie_mode == input_movie::mode::recording)
	{
		const size_t bytes = input_movie::frame_wire_size(captured);
		if (core_movie.frames.size() >= input_movie::max_frames ||
			core_movie_bytes + bytes > input_movie::max_file_size - 128)
			core_movie_fail("Input movie reached its size or duration limit.");
		else
		{
			try
			{
				core_movie.frames.push_back(std::move(captured));
				core_movie_bytes += bytes;
				++core_movie_cursor;
			}
			catch (const std::exception&) { core_movie_fail("Could not buffer input movie."); }
		}
	}
}

static bool core_link_wait_events(void*)
{
	// The exact-edge fallback must retain its CPU call stack. Do not
	// pump SDL here: SDL owns event delivery and a modal pump could
	// suspend the socket wait indefinitely. A delivered quit cancels it.
	if (core_quit_requested.load(std::memory_order_relaxed)) return false;
	return true;
}

// Worker thread: all device initialization, guest clocks and persistence.
void core_prepare_new_session(bool retain_idle_mobile)
{
	cheats::clear();
	// Only an attachment from the empty frontend may survive this boundary.
	// It has no guest protocol session or sockets to carry into the ROM.
	if (!retain_idle_mobile) gb_mobile_detach();
	ppu_debug_clear_presentation();
	apu_debug_clear_presentation();
	{
		std::lock_guard<std::mutex> lock(core_input_mutex);
		core_active_input.reset(core_configured_maps);
		core_pending_input.clear();
		core_pending_motion = {};
	}
	core_frame_input.clear();
	// Replace any older session's queued framebuffer, never its reader slot.
	auto& lcd = lcd_presentation();
	lcd.write() = {};
	lcd.write().cgb_color = hardware_is_cgb();
	if (hardware_is_sgb()) lcd.write().sgb_colors.assign(sgb::width * sgb::height, uint16_t(0));
	lcd.publish();
}

// Boot from the selected game's physical header without changing the
// immutable cartridge identity. Restore the original pointer on unwind.
class core_gb_memory_boot_scope
{
	cart_header_struct* original = cartridge_header;
	cart_header_struct header{};
public:
	core_gb_memory_boot_scope()
	{
		if (!cartridge_gb_memory) return;
		auto* bytes = reinterpret_cast<uint8_t*>(&header);
		for (unsigned i = 0; i < sizeof(header); ++i)
			bytes[i] = macronix_physical(gb_memory_rom_address(uint16_t(0x100 + i)));
		cartridge_header = &header;
	}
	~core_gb_memory_boot_scope() { restore(); }
	void restore() { if (original) { cartridge_header = original; original = nullptr; } }
};

void core_start(bool startup_link, std::string* errors, bool verification)
{
	core_verification_session = verification;
	if (verification) startup_link = false;
	frame_clock_counter = 0;
	core_rewind.clear();
	core_rewinding = false;
	core_checkpoint_needs_forward = false;
	core_frame_completed = false;
	core_state_input_resync = false;
	core_frame_stepping = false;
	core_guest_paused = false;
	core_fast_forward_speed = 1;
	core_fast_forward_rtc = true;
	// Host-only configuration survives cartridge and link epoch resets.
	core_frame_pacer.set_clock_rate(hardware_clock_hz(current_hardware_model));
	core_recovery_setting.apply(core_frame_pacer);
	if (options::get("max-recovery-overspeed"))
		std::fprintf(stderr, "[Host pacing] max recovery overspeed +%llu%%\n",
			static_cast<unsigned long long>(core_frame_pacer.recovery_overspeed()));
	else
		dbgfprintf(stderr, "[Host pacing] max recovery overspeed +%llu%%\n",
			static_cast<unsigned long long>(core_frame_pacer.recovery_overspeed()));
	// The movie contains the entire initial guest state. Verification must
	// neither read nor write unrelated battery sidecars.
	if (!core_verification_session && cart_has_battery()) cart_load_sram(errors);
	cart_print_info();
	core_gb_memory_boot_scope boot;
	memset(memory, 0, MEMORY_SIZE);
	memory_bus_init_wram();
	// Track host motor duty even at 0% so enabling rumble later does
	// not require a cartridge restart. The UI alone controls amplitude.
	core_cartridge_has_rumble = memory_bus_bind_rumble_clock(frame_clock_counter);
	memory[ADDR_IO_IF] = 0x01;
	cgb_clock.reset(hardware_native_cgb(cartridge_header->cgb_flag));
	// Resolve against the actual boot header and selected operating mode,
	// before serial_init can bind an adapter to incompatible hardware.
	if (gb_mobile_attached() && !cgb_clock.native_mode) gb_mobile_detach();
	joypad_init();
	serial_init();
	dma_init();
	ppu_init();
	timer_init();
	apu_init(!core_verification_session);

	cpu_reset();
	ppu_reset();
	ppu_debug_session_started();
	apu_reset();
	apu_debug_session_started();
	boot.restore();
	link_bgb_set_host_frame_pacing(true);
	if (!hardware_has_link_port(current_hardware_model))
	{
		const auto link = link_bgb_get_info();
		if (startup_link || link.state != link_bgb_state::disconnected || link.listener || link.reconnecting)
			report_file_error(errors, "SGB1 has no external link port; BGB link not opened.");
		link_bgb_close();
	}
	link_bgb_set_local_running(true);
	if (hardware_has_link_port(current_hardware_model) && startup_link) link_bgb_open_from_options();
	link_bgb_set_wait_callback(core_link_wait_events);
	core_previous_linked = link_bgb_connected;
	link_bgb_take_host_wait();
	link_ir_take_host_wait();
	// Load the RTC at the emulation boundary, after host initialization.
	core_cartridge_has_rtc = cart_has_rtc();
	core_cartridge_has_mbc7 = !cartridge_gb_memory && cartridge_header->cartridge_type == 0x22;
	if (core_cartridge_has_mbc7) mbc7_bind_frame_clock(frame_clock_counter);
	core_cartridge_has_mbc6 = !cartridge_gb_memory && cartridge_header->cartridge_type == 0x20;
	core_cartridge_has_flash = cartridge_gb_memory || core_cartridge_has_mbc6;
	if (core_cartridge_has_flash) macronix_bind_frame_clock(frame_clock_counter);
	core_cartridge_has_camera = !cartridge_gb_memory && cartridge_header->cartridge_type == 0xFC;
	if (core_cartridge_has_camera) gb_camera_bind_frame_clock(frame_clock_counter);
	core_cartridge_has_ir = cartridge_ir_attached();
	if (core_cartridge_has_ir) cartridge_ir_bind_frame_clock(frame_clock_counter);
	if (core_cartridge_has_rtc)
	{
		rtc_init();
		if (!core_verification_session) rtc_load(errors);
	}
	const auto now = host_frame_pacer::clock::now();
	core_frame_pacer.reset(now);
	if (core_cartridge_has_rtc) core_rtc_frame_anchor = core_rtc_execution_anchor = now;
}

// No guest CPU/peripheral clocks are dispatched by an idle pause.
// If requested, settle just the battery RTC using its existing saved
// timestamp and offline catch-up, without opening a second timebase.
static void core_catch_up_paused_rtc()
{
	if (core_guest_paused && core_cartridge_has_rtc && core_rtc_while_paused)
		rtc_catch_up_paused();
}

void core_set_rtc_while_paused(bool enabled)
{
	if (enabled == core_rtc_while_paused || (enabled && core_movie_active())) return;
	core_catch_up_paused_rtc(); // settle the old policy before switching
	core_rtc_while_paused = enabled;
	if (enabled && core_guest_paused && core_cartridge_has_rtc)
		rtc_pacing_complete(host_frame_pacer::clock::now());
}

// Worker only. Switch at a completed scheduler slice, preserving every
// guest clock and invalidating neither PPU nor APU quiet certificates.
bool core_set_fast_forward(unsigned speed, bool rtc_follows_speed)
{
	if (speed != 1 && (speed < unsigned(host_fast_forward_pacer::min_speed) ||
		speed > unsigned(host_fast_forward_pacer::max_speed) || core_guest_paused || core_rewinding || core_movie_active() ||
		link_bgb_get_state() != link_bgb_state::disconnected ||
		link_ir_get_info().state != link_ir_state::disconnected || gb_mobile_attached() || core_quitting()))
		return false;
	if (speed == core_fast_forward_speed && (speed == 1 || rtc_follows_speed == core_fast_forward_rtc))
		return true;
	if (core_cartridge_has_rtc)
	{
		rtc_set_fast_forward_realtime(speed > 1 && !rtc_follows_speed);
		rtc_checkpoint();
	}
	const auto now = host_frame_pacer::clock::now();
	const auto anchor = now - core_rtc_frame_phase();
	if (core_cartridge_has_rtc)
	{
		rtc_pacing_complete(now);
		core_rtc_frame_anchor = core_rtc_execution_anchor = anchor;
	}
	apu_host_set_fast_forward(speed > 1);
	apu_host_finish_catchup();
	core_fast_forward_speed = speed;
	core_fast_forward_rtc = rtc_follows_speed;
	if (speed == 1) core_frame_pacer.reset(anchor);
	else core_fast_forward_pacer.reset(now - core_rtc_frame_phase() / speed, speed, hardware_clock_hz(current_hardware_model));
	return true;
}

// Pause stops guest clocks and sound. Resume starts a fresh delivery
// epoch; no intentional-pause or frame-step debt enters the pacer.
void core_set_paused(bool paused)
{
	core_rewind_end();
	if (paused)
	{
		core_set_fast_forward(1, true);
		core_guest_paused = true;
		if (core_cartridge_has_rtc)
		{
			rtc_checkpoint();
			if (core_rtc_while_paused)
				rtc_pacing_complete(host_frame_pacer::clock::now());
		}
		apu_host_set_paused(true);
		return;
	}
	core_catch_up_paused_rtc();
	core_guest_paused = false;
	const auto now = host_frame_pacer::clock::now();
	const auto anchor = now - core_rtc_frame_phase();
	core_frame_pacer.reset(anchor);
	apu_host_finish_catchup();
	if (core_cartridge_has_rtc)
	{
		rtc_pacing_complete(now);
		core_rtc_frame_anchor = core_rtc_execution_anchor = anchor;
	}
	apu_host_set_paused(false);
}

// Only G-MMC1's reset-select command requests a guest reboot. Keep the
// cartridge, flash work and host frame phase. Do not run a second clock
// scheduler, re-open audio, or reload a battery file from inside a write.
static void core_gb_memory_reset_if_requested()
{
	if (!cartridge_gb_memory || !gb_memory_take_reset()) return;
	macronix_synchronize();
	// A real reset interrupts serial/IR traffic. Close a live network
	// epoch rather than retain stale protocol timestamps or partial bytes.
	if (link_bgb_get_state() != link_bgb_state::disconnected) link_bgb_close();
	if (link_ir_get_info().state != link_ir_state::disconnected) link_ir_close();
	gb_mobile_detach(); // an explicit guest reset ends the mobile epoch
	core_gb_memory_boot_scope boot;
	memset(memory, 0, MEMORY_SIZE);
	memory_bus_init_wram();
	memory[ADDR_IO_IF] = 0x01;
	cgb_clock.reset(hardware_native_cgb(cartridge_header->cgb_flag));
	joypad_init();
	serial_reset_guest();
	dma_init();
	ppu_init();
	timer_init();
	cpu_reset();
	ppu_reset();
	apu_reset();
	boot.restore();
	macronix_rebase_clock();
	core_apply_input();
}

// One frame or one bounded serial-reply service slice. The worker is
// independent of SDL's iteration cadence. Keep the existing precise
// instruction boundary and mandatory BGB waits.
// Only reached at the existing armed instruction-dispatch boundary,
// after the breakpoint address and bank have matched.
static bool core_breakpoint_condition(const breakpoint_condition& condition)
{
	uint16_t value = 0;
	switch (condition.operand)
	{
	case breakpoint_operand::af: value = cpu_registers.af; break;
	case breakpoint_operand::bc: value = cpu_registers.bc; break;
	case breakpoint_operand::de: value = cpu_registers.de; break;
	case breakpoint_operand::hl: value = cpu_registers.hl; break;
	case breakpoint_operand::sp: value = cpu_registers.sp; break;
	case breakpoint_operand::a: value = cpu_registers.af >> 8; break;
	case breakpoint_operand::f: value = cpu_registers.af & 0xFF; break;
	case breakpoint_operand::b: value = cpu_registers.bc >> 8; break;
	case breakpoint_operand::c: value = cpu_registers.bc & 0xFF; break;
	case breakpoint_operand::d: value = cpu_registers.de >> 8; break;
	case breakpoint_operand::e: value = cpu_registers.de & 0xFF; break;
	case breakpoint_operand::h: value = cpu_registers.hl >> 8; break;
	case breakpoint_operand::l: value = cpu_registers.hl & 0xFF; break;
	case breakpoint_operand::memory:
	{
		uint8_t byte = 0;
		if (!memory_bus_debug_peek_bank(condition.address, condition.bank, byte)) return false;
		value = byte;
		break;
	}
	default: return false;
	}
	return condition.matches(value);
}

template<bool Debug, bool Watch>
static bool core_iterate_impl(cpu_debug_breakpoints* debugger, memory_watchpoints* watches)
{
	if (core_rewinding) return false;
	const bool was_completed = core_frame_completed;
	bool dispatched = false;
	core_frame_completed = false;
	while (!core_frame_completed && !core_quitting())
	{
		if (link_bgb_connected && link_bgb_pause_pending()) break;
		if (link_bgb_connected && link_bgb_resume_turnaround() && core_quitting())
			break;
		if (link_bgb_connected && link_bgb_poll_reply())
		{
			if (core_cartridge_has_rtc) rtc_checkpoint();
			if (!core_link_wait_events(nullptr))
			{
				link_bgb_close();
				break;
			}
			if (link_bgb_poll_reply(1))
				break;
			continue;
		}
		if (link_bgb_connected && link_bgb_pause_pending()) break;
		if constexpr (Debug)
		{
			// Include HALT's first overlapping opcode prefetch, but not
			// subsequent idle M-cycles. Never split the physical bus cycle.
			if (!cpu_crashed && cpu_data_clock_running() &&
				debugger->stop_before(cpu_registers.pc, debugger->candidate(cpu_registers.pc) ?
					memory_bus_debug_banks(cpu_registers.pc).mapped : memory_debug_mapped_bank, core_breakpoint_condition, cpu_registers.sp))
			{
				if (!dispatched) core_frame_completed = was_completed;
				// Rewind stores only whole frames. Do not retain a partial
				// debugging timeline as if it ended at a frame boundary.
				if (!core_frame_completed && frame_clock_counter != 0)
					core_rewind_clear();
				return true;
			}
			dispatched = true;
		}
		if constexpr (Watch) watches->dispatch_pc = cpu_registers.pc;
		cpu_tick(uint32_t(host_frame_pacer::clocks_per_frame - frame_clock_counter));
		core_gb_memory_reset_if_requested();
		if constexpr (Watch)
		{
			// A watchpoint never interrupts a bus cycle or instruction.
			// The first matching sample/issued write survives until here.
			if (watches->hit)
			{
				if constexpr (Debug) debugger->cancel_temporary();
				if (!core_frame_completed && frame_clock_counter != 0)
					core_rewind_clear();
				return !core_quitting();
			}
		}
	}
	return !core_quitting();
}

uint32_t core_printer_clock_position()
{
	return frame_clock_counter + (core_frame_completed ? uint32_t(host_frame_pacer::clocks_per_frame) : 0);
}

bool core_iterate()
{
	// EOF/failure pauses at the completed CPU dispatch, never from a
	// peripheral callback inside it. The frontend owns manual pause.
	if (core_movie_terminal()) return !core_quitting();
	const bool ok = core_iterate_impl<false, false>(nullptr, nullptr);
	if (core_movie_mode == input_movie::mode::playing && core_movie_cursor == core_movie.frames.size())
		core_movie_finish_boundary();
	return ok;
}

static bool core_rewind_offline();

namespace
{
	struct instruction_trace_scope
	{
		explicit instruction_trace_scope(debugger_trace* trace) { cpu_set_instruction_trace(trace); }
		~instruction_trace_scope() { cpu_set_instruction_trace(nullptr); }
	};
}

bool core_iterate_debug(cpu_debug_breakpoints* debugger, memory_watchpoints* watches, debugger_trace* trace)
{
	if (debugger) debugger->begin_slice();
	if (watches) watches->reset_stop();
	if (core_movie_active() || !core_rewind_offline() || core_fast_forward_speed != 1)
	{
		if (debugger) debugger->cancel_temporary();
		return core_iterate();
	}
	instruction_trace_scope trace_scope(trace);
	const bool execute = debugger && debugger->armed();
	const bool memory = watches && watches->armed();
	if (!memory)
		return execute ? core_iterate_impl<true, false>(debugger, nullptr) : core_iterate();
	// The observer is installed only for this worker-owned normal-speed
	// offline slice, and removed on every exit (including a hit or quit).
	struct watch_scope
	{
		explicit watch_scope(memory_watchpoints* table) { cpu_set_memory_watchpoints(table); }
		~watch_scope() { cpu_set_memory_watchpoints(nullptr); }
	} scope(watches);
	return execute ? core_iterate_impl<true, true>(debugger, watches) :
		core_iterate_impl<false, true>(nullptr, watches);
}

bool core_iterate_debug(cpu_debug_breakpoints& debugger)
{
	return core_iterate_debug(&debugger, nullptr);
}

std::optional<cpu_debug_run_target> core_cpu_debug_step_over_target()
{
	if (!cpu_debug_stable_fetch() || cheats::active) return {};
	const unsigned pc = cpu_registers.pc;
	// Reject dynamic/device-backed opcodes and crossing storage apertures.
	const unsigned end = pc < 0x8000 && !core_cartridge_has_flash ? 0x7FFF :
		pc >= 0xC000 && pc < 0xFE00 ? 0xFDFF :
		pc >= 0xFF80 && pc < 0xFFFF ? 0xFFFE : 0;
	if (!end) return {};
	uint8_t opcode = 0, operand = 0;
	if (!memory_bus_debug_peek(uint16_t(pc), opcode)) return {};
	const bool call = opcode == 0xCD || opcode == 0xC4 || opcode == 0xCC || opcode == 0xD4 || opcode == 0xDC;
	const bool rst = (opcode & 0xC7) == 0xC7;
	if (!call && !rst) return {};
	const unsigned next = pc + (call ? 3u : 1u);
	if (next > end) return {};
	if (call && (!memory_bus_debug_peek(uint16_t(pc + 1), operand) ||
		!memory_bus_debug_peek(uint16_t(pc + 2), operand))) return {};
	const auto address = uint16_t(next);
	return cpu_debug_run_target{address, memory_bus_debug_banks(address).mapped, cpu_registers.sp};
}

void core_cpu_debug_snapshot(cpu_debug_snapshot& out)
{
	out.pc = cpu_registers.pc;
	out.pc_bank = memory_bus_debug_banks(out.pc).mapped;
	out.sp = cpu_registers.sp;
	out.af = cpu_registers.af;
	out.bc = cpu_registers.bc;
	out.de = cpu_registers.de;
	out.hl = cpu_registers.hl;
	out.halt = cpu_halt_count;
	out.crashed = cpu_crashed;
	out.ime = interrupt_master_enable;
	// Read the backing latches, never issue a guest memory bus access.
	out.interrupt_flags = memory[ADDR_IO_IF] & INTERRUPT_REQUEST_MASK;
	out.interrupt_enable = memory[ADDR_IO_IE] & INTERRUPT_REQUEST_MASK;
	out.step_over_target = core_guest_paused ? core_cpu_debug_step_over_target() : std::nullopt;
	out.rom_bank_count = memory_bus_debug_banks(0x4000).count;
	uint16_t address = out.disassembly_address.value_or(out.pc);
	const bool physical = out.disassembly_address && out.disassembly_bank != memory_debug_mapped_bank;
	const auto span = physical && address < 0x8000 ? memory_bus_debug_bank_span(address, out.disassembly_bank) : std::nullopt;
	out.disassembly_count = 0;
	out.disassembly_has_next = !physical || span.has_value();
	for (unsigned i = 0; i < out.disassembly.size(); ++i)
	{
		auto& line = out.disassembly[i];
		if (!out.disassembly_has_next)
		{
			line = {};
			out.disassembly_banks[i] = memory_debug_mapped_bank;
			continue;
		}
		out.disassembly_banks[i] = physical ? out.disassembly_bank : memory_bus_debug_banks(address).mapped;
		line = physical ? cpu_disassemble(address, [&](uint16_t a, uint8_t& value) {
			return a >= span->first && a <= span->last && memory_bus_debug_peek_bank(a, out.disassembly_bank, value);
		}) : cpu_disassemble(address, memory_bus_debug_peek);
		++out.disassembly_count;
		if (physical && unsigned(address) + line.length > span->last) out.disassembly_has_next = false;
		address = uint16_t(address + line.length);
	}
	out.disassembly_next = address;
}

static bool core_can_debug_memory()
{
	return cartridge_loaded && core_guest_paused && !core_rewinding &&
		core_fast_forward_speed == 1 && !core_quitting() && core_rewind_offline();
}

bool core_memory_debug_snapshot(memory_debug_snapshot& out)
{
	if (!core_can_debug_memory()) return false;
	out.pc = cpu_registers.pc;
	out.banks = memory_bus_debug_banks(out.base);
	for (unsigned i = 0; i < out.page_size; ++i)
	{
		const auto addr = uint16_t(out.base + i);
		out.bytes[i] = 0;
		out.permissions[i] = !memory_bus_debug_peek_bank(addr, out.bank, out.bytes[i]) ? memory_debug_snapshot::unavailable :
			memory_bus_debug_writable(addr, out.bank) ? memory_debug_snapshot::writable : memory_debug_snapshot::read_only;
	}
	return true;
}

std::shared_ptr<const debugger_memory_capture> core_memory_debug_capture(const debugger_memory_request& request,
	const std::string& rom_key, const std::string& rom, std::string& error)
{
	error.clear();
	if (!core_can_debug_memory() || core_movie_active())
	{
		error = "Pause emulation and disconnect links before capturing memory.";
		return {};
	}
	if (!request.valid() || rom_key.empty() || rom.empty())
	{
		error = "Invalid memory snapshot range or ROM identity.";
		return {};
	}
	uint16_t first = request.first, last = request.last;
	if (request.bank != memory_debug_mapped_bank)
	{
		// Full captures of WRAM echoes use the canonical complete
		// bank, rather than truncating at the end of the echo aperture.
		const auto anchor = request.whole_bank && first >= 0xE000 && first < 0xFE00 ? uint16_t(first - 0x2000) : first;
		const auto span = memory_bus_debug_bank_span(anchor, request.bank);
		if (!span || (!request.whole_bank && last > span->last))
		{
			error = "Physical range must stay within one available backing-bank window.";
			return {};
		}
		if (request.whole_bank) { first = span->first; last = span->last; }
	}
	try
	{
		auto capture = std::make_shared<debugger_memory_capture>();
		capture->rom = rom;
		capture->rom_key = rom_key;
		capture->model = current_hardware_model;
		capture->compatibility = current_compatibility_request;
		capture->native_cgb = cgb_clock.native_mode;
		capture->first = first;
		capture->last = last;
		capture->bank = request.bank;
		capture->pc = cpu_registers.pc;
		capture->cells.reserve(unsigned(last) - first + 1);
		for (unsigned address = first; address <= last; ++address)
		{
			const auto addr = uint16_t(address);
			debugger_memory_cell cell;
			cell.bank = request.bank == memory_debug_mapped_bank ? memory_bus_debug_banks(addr).mapped : request.bank;
			uint8_t value = 0;
			if (memory_bus_debug_peek_bank(addr, request.bank, value)) cell.value = value;
			capture->cells.push_back(cell);
		}
		return capture;
	}
	catch (const std::exception& e) { error = e.what(); return {}; }
}

memory_debug_write_result core_memory_debug_write(uint16_t addr, uint8_t value, uint16_t bank)
{
	if (core_movie_active() || !core_can_debug_memory()) return memory_debug_write_result::rejected;
	const auto result = memory_bus_debug_write(addr, value, bank);
	if (result == memory_debug_write_result::changed) core_rewind_clear();
	return result;
}

static void core_finish_paused_step()
{
	core_frame_stepping = false;
	apu_host_set_frame_step(false);
	// Preserve the normal instruction-boundary overshoot. No guest
	// clock, DMA or peripheral latch is reset for a paused delivery.
	const auto now = host_frame_pacer::clock::now();
	const auto anchor = now - core_rtc_frame_phase();
	core_frame_pacer.reset(anchor);
	if (core_cartridge_has_rtc)
	{
		rtc_checkpoint(); // also cover any clocks after the frame boundary
		if (core_rtc_while_paused)
			rtc_pacing_complete(now); // new offline anchor, step ticks already counted
		core_rtc_frame_anchor = core_rtc_execution_anchor = anchor;
	}
}

bool core_cpu_debug_step(bool& retired, debugger_trace* trace)
{
	retired = false;
	if (!cartridge_loaded || !core_guest_paused || core_rewinding || core_movie_active() ||
		core_fast_forward_speed != 1 || core_quitting() || !core_rewind_offline())
		return false;
	core_catch_up_paused_rtc();
	// The next complete frame begins a new rewind history. No partial
	// instruction/frame snapshots are added to the existing ring.
	core_rewind_clear();
	apu_host_set_frame_step(true);
	core_frame_stepping = true;
	core_frame_completed = false;
	const auto before = cpu_instruction_counter;
	// No HALT batching past the single requested hardware dispatch.
	// PPU/APU/timer quiet paths still use their ordinary clock scheduler.
	{
		instruction_trace_scope scope(trace);
		cpu_tick(0);
	}
	retired = cpu_instruction_counter != before;
	core_gb_memory_reset_if_requested();
	core_finish_paused_step();
	return !core_quitting();
}

bool core_advance_frame()
{
	// A listener, handshake or automatic reconnect is as ineligible as
	// an established link. Do not disturb transport or its pause state.
	if (!core_guest_paused || core_rewinding || core_movie_active() || core_quitting() || link_bgb_get_state() != link_bgb_state::disconnected ||
		link_ir_get_info().state != link_ir_state::disconnected || gb_mobile_attached())
		return false;
	core_catch_up_paused_rtc(); // idle time before, not during, this step
	apu_host_set_frame_step(true);
	core_frame_stepping = true;
	const bool ok = core_iterate();
	core_finish_paused_step();
	return ok && core_frame_completed;
}

// Align already-accounted RTC ticks to their ordinary persistence
// boundary. Only shutdown consumes the transport's final wait flags.
// Checkpoints are offline and never stop or reanchor a running pacer.
static host_frame_pacer::time_point core_battery_rtc_deadline(bool closing)
{
	if (!closing && core_guest_paused)
	{
		core_catch_up_paused_rtc();
		if (core_cartridge_has_rtc && !core_rtc_while_paused)
			rtc_pacing_complete(host_frame_pacer::clock::now());
		return {};
	}
	// Finish the same RTC/serial boundary work formerly done by core_run.
	// A partially executed frame may be ahead of its wall-clock delivery.
	// Pair its already-counted ticks with their projected delivery time,
	// rather than sampling the CPU's much earlier execution time.
	auto rtc_deadline = host_frame_pacer::time_point{};
	if (core_cartridge_has_rtc)
	{
		const auto now = host_frame_pacer::clock::now();
		const auto phase = core_rtc_frame_phase();
		const auto projected = core_rtc_frame_anchor + phase;
		// Distinguish frame-wakeup jitter from late execution of this
		// partial frame. Preserve the existing checkpoint for the latter,
		// and for genuine peer holds; do not repay outstanding clock debt.
		const bool ir_waited = closing && link_ir_take_host_wait();
		const bool peer_waited = (closing && link_bgb_take_host_wait()) || ir_waited;
		if (!peer_waited && now <= core_rtc_execution_anchor + phase &&
			rtc_pacing_complete(projected))
			rtc_deadline = projected;
		else
			rtc_checkpoint();
	}
	return rtc_deadline;
}

// The one cartridge persistence path for closing and explicit checkpoints.
// Do not change mapper layouts, RTC serialization, or settle guest clocks twice.
static bool core_persist_battery(host_frame_pacer::time_point rtc_deadline, std::string* errors)
{
	bool ok = true;
	if (cart_has_battery()) ok = cart_save_sram(errors);
	if (core_cartridge_has_rtc)
	{
		if (rtc_deadline > host_frame_pacer::clock::now())
			host_wait::sleep_until(rtc_deadline);
		if (!rtc_save(errors)) ok = false;
	}
	return ok;
}

bool core_battery_checkpoint_ready()
{
	return !core_verification_session && cartridge_loaded && (cart_has_battery() || core_cartridge_has_rtc) && !core_quitting() &&
		!core_movie_active() && !core_rewinding && !core_checkpoint_needs_forward &&
		!core_frame_stepping && core_fast_forward_speed == 1 &&
		(core_frame_completed || frame_clock_counter == 0);
}

bool core_checkpoint_battery(std::string& error)
{
	error.clear();
	// The frontend also excludes its printer, pending rewind/fast-forward
	// requests and preference modal. Revalidate physical transport here.
	if (!core_battery_checkpoint_ready() || !core_rewind_offline())
	{
		error = "Battery checkpoint requires an offline battery-backed ROM at a complete forward frame boundary, with no active movie.";
		return false;
	}
	try
	{
		if (core_persist_battery(core_battery_rtc_deadline(false), &error)) return true;
		if (error.empty()) error = "Battery checkpoint failed; an existing battery file may be protected from overwrite.";
	}
	catch (const std::exception& e) { error = std::string("Battery checkpoint: ") + e.what(); }
	return false;
}

void core_shutdown(std::string* errors)
{
	// Recording finalizes on shutdown. Playback is a temporary view;
	// return to the original session before the ordinary battery save.
	bool persist = !core_verification_session;
	if (core_movie_active())
	{
		std::string movie_error;
		if (!core_movie_stop(movie_error))
		{
			persist = persist && core_movie_return_state.empty();
			report_file_error(errors, "Input movie: " + movie_error);
		}
	}
	cheats::clear();
	core_rewind_end();
	core_rewind.clear();
	core_set_fast_forward(1, true);
	core_catch_up_paused_rtc();
	const auto rtc_exit_deadline = core_battery_rtc_deadline(true);
	gb_mobile_detach();
	link_ir_close();
	link_bgb_set_wait_callback(nullptr);
	link_bgb_set_host_frame_pacing(false);
	link_bgb_close();
	link_bgb_set_local_running(false);
	apu_shutdown();

	if (persist) core_persist_battery(rtc_exit_deadline, errors);
	ppu_debug_clear_presentation();
	apu_debug_clear_presentation();
	cart_close(); // zeroes current_rom
	if (core_cartridge_has_camera) gb_camera_unlock_movie_source();
	core_movie = {};
	core_movie_return_state = {};
	core_movie_mode = input_movie::mode::idle;
	core_movie_path.clear();
	core_movie_cursor = core_movie_bytes = 0;
	core_movie_error.clear();
	core_movie_actual_hash.reset();
	core_verification_session = false;
	core_cartridge_has_rtc = false;
	core_cartridge_has_mbc7 = false;
	core_cartridge_has_mbc6 = core_cartridge_has_flash = false;
	core_cartridge_has_camera = false;
	core_cartridge_has_ir = false;
	core_cartridge_has_rumble = false;
}

void core_on_frame()
{
	// Host cheat policy: one unclocked RAM application per existing
	// guest frame, also during frame step and fast-forward. Never during
	// pause, state restoration, rewind or idle transport servicing.
	if (cheats::ram_enabled) cheats::apply_frame();
	core_recovery_setting.apply(core_frame_pacer);
	if (core_cartridge_has_rumble)
		memory_bus_rumble_frame_boundary(host_frame_pacer::clocks_per_frame);
	if (core_cartridge_has_rtc) rtc_checkpoint();
	core_apply_input(true);
	// MASK_EN and palette commands still affect the SGB display when
	// the GB LCD is disabled. Publish the retained image, not new clocks.
	if (hardware_is_sgb() && !LCDC_ENABLE_LCD) render_frame();
	// Mobile transport is bounded/nonblocking and only serviced once per
	// completed frame, never from a CPU or serial clock callback.
	if (gb_mobile_attached()) gb_mobile_frame();
	// A playback frame belongs to the temporary movie timeline, not to
	// the live session restored when playback stops.
	if (core_checkpoint_needs_forward && core_movie_return_state.empty())
		core_checkpoint_needs_forward = false;
	core_frame_completed = true;
	// Stepping runs all normal guest frame work above. It deliberately
	// does not enter the real-time/audio recovery or BGB delivery gates.
	if (core_frame_stepping) return;
	link_ir_frame();
	// Every guest event, RTC checkpoint and input boundary above is
	// unchanged. A one-shot offline verification has no host delivery
	// deadline; only omit sleeping/host audio and transport pacing.
	if (core_verification_session) return;
	if (core_fast_forward_speed > 1)
	{
		// No listener, reconnect, handshake or peer can coexist with
		// fast-forward. Defensive fallback for non-frontend callers.
		if (link_bgb_get_state() == link_bgb_state::disconnected &&
			link_ir_get_info().state == link_ir_state::disconnected && !gb_mobile_attached())
		{
			const auto now = host_frame_pacer::clock::now();
			const auto target = core_fast_forward_pacer.target(now);
			if (target > now) core_sleep_until(target);
			if (core_cartridge_has_rtc)
			{
				// All guest ticks (or real elapsed time in the optional
				// policy) are now accounted for. No future disk timestamp.
				rtc_checkpoint();
				const auto release = host_frame_pacer::clock::now();
				rtc_pacing_complete(release);
				core_rtc_frame_anchor = core_rtc_execution_anchor = release - core_rtc_frame_phase();
			}
			return;
		}
		core_set_fast_forward(1, true);
	}
	const bool linked_before_poll = link_bgb_connected;
	if (!core_quit_requested.load(std::memory_order_relaxed))
		link_bgb_poll_listener();
	// A link transition starts a new host epoch at this completed guest
	// frame. Subsequent frames use the exact same modern pacer as offline.
	// Time spent with a peer must not become debt in a different session.
	const bool linked = link_bgb_connected;
	const auto now = host_frame_pacer::clock::now();
	// If this frame needs no sleep, its completed clocks already correspond
	// to the current host instant.  A scheduled delivery below replaces it.
	if (core_cartridge_has_rtc) core_rtc_frame_anchor = now - core_rtc_frame_phase();
	if (linked_before_poll != core_previous_linked || linked != linked_before_poll)
	{
		core_frame_pacer.reset(now);
		apu_host_finish_catchup();
	}
	else
	{
		auto target = core_frame_pacer.target(now);
		if (target < now)
		{
			const auto recovery_threshold = std::chrono::nanoseconds(
				2 * host_frame_pacer::frame_numerator / hardware_clock_hz(current_hardware_model));
			// Peer permission is a host-only bound on additional recovery,
			// not a replacement frame deadline or an APU timing change.
			const unsigned peer_budget = linked ? link_bgb_catchup_budget_ms() : UINT32_MAX;
			unsigned budget = 0;
			if (peer_budget)
			{
				budget = apu_host_catchup_budget_ms(now - target >= recovery_threshold);
				if (budget > peer_budget) budget = peer_budget;
			}
			else
				apu_host_finish_catchup();
			target = core_frame_pacer.limit_recovery(now,
				std::chrono::milliseconds(budget));
		}
		else
		{
			apu_host_finish_catchup();
			target = core_frame_pacer.limit_delivery(target);
		}
		if (target > now)
		{
			core_sleep_until(target);
			if (core_cartridge_has_rtc)
			{
				core_rtc_frame_anchor = target;
				// The admitted clock window may straddle a nominal frame
				// boundary.  Include its already-executed overshoot.
				rtc_pacing_complete(target + core_rtc_frame_phase());
			}
		}
	}
	// Enforce the separate six-frame peer gate after the ordinary host
	// deadline. Normally the guest is frozen until peer progress permits
	// release; only a deferred slave byte may borrow a bounded turnaround.
	// The modern wall-clock target and recovery allowance remain intact.
	// Audio observes local PCM production independently of this gate.
	if (!core_quit_requested.load(std::memory_order_relaxed) && link_bgb_connected)
		link_bgb_pace_peer_at_frame();
	const bool ir_waited = link_ir_take_host_wait();
	const bool rtc_peer_waited = link_bgb_take_host_wait() || ir_waited;
	// A transport failure can also occur during packet service or a hold.
	if (linked != link_bgb_connected)
	{
		core_frame_pacer.reset(host_frame_pacer::clock::now());
		apu_host_finish_catchup();
	}
	core_previous_linked = link_bgb_connected;
	const auto release = host_frame_pacer::clock::now();
	core_frame_pacer.frame_released(release);
	if (core_cartridge_has_rtc)
	{
		core_rtc_execution_anchor = release - core_rtc_frame_phase();
		// An actual peer hold has no guest clocks. Do not project later
		// clocks from a delivery time preceding that hold.
		if (rtc_peer_waited) core_rtc_frame_anchor = core_rtc_execution_anchor;
	}
}

static GOODBOY_NOINLINE void core_account_frame_boundary()
{
	if (core_cartridge_has_mbc7) mbc7_frame_boundary(host_frame_pacer::clocks_per_frame);
	if (core_cartridge_has_flash) macronix_frame_boundary(host_frame_pacer::clocks_per_frame);
	if (core_cartridge_has_camera) gb_camera_frame_boundary(host_frame_pacer::clocks_per_frame);
	if (core_cartridge_has_ir) cartridge_ir_frame_boundary(host_frame_pacer::clocks_per_frame);
	frame_clock_counter -= host_frame_pacer::clocks_per_frame;
	core_on_frame();
}

static inline void core_account_clocks(const uint8_t clocks, bool active)
{
#if CORE_TIMING_DEBUG
	if (active)
	{
		timing_debug.master_clocks += clocks;
		static uint32_t debug_clock_counter = 0;
		debug_clock_counter += clocks;
		const auto rate = hardware_clock_hz(current_hardware_model);
		if (debug_clock_counter >= rate)
		{
			debug_clock_counter -= rate;
			timing_debug_report();
		}
	}
#endif
	frame_clock_counter += clocks;
	// Explicit, completed cartridge clocks, including HALT/STOP.
	// The frame coordinate labels HuC3 events only; the RTC does not
	// derive its elapsed time from it. Count before the frame wrap.
	if (core_cartridge_has_rtc) rtc_advance_clocks(clocks, true);
	if (frame_clock_counter >= host_frame_pacer::clocks_per_frame) [[unlikely]]
		core_account_frame_boundary();
}

static GOODBOY_NOINLINE void core_advance_dmg_clocks(uint8_t clocks)
{
	const bool active = cpu_halt_count != 2;
	clock_peripheral_window(active, clocks, ppu_advance_clocks, [](){});
	core_account_clocks(clocks, active);
}

void core_advance_cpu_clocks(const uint8_t clocks)
{
	if (hardware_is_cgb()) [[unlikely]]
		return cgb_peripheral_window_accounted(cpu_halt_count != 2, clocks,
			ppu_advance_clocks, [](uint8_t dots, bool active) { core_account_clocks(dots, active); },
			ppu_advance_compat_clocks);
	return core_advance_dmg_clocks(clocks);
}

static GOODBOY_NOINLINE void core_advance_dmg_clock_phased(clock_phase_action action, void* context)
{
	const bool active = cpu_halt_count != 2;
	clock_peripheral_tick(active, timer_advance_clocks, ppu_advance_clocks, apu_clock_tick,
		dma_advance_clocks, serial_advance_clocks,
		[](){ if (link_bgb_connected) link_bgb_tick(); },
		[=](clock_phase phase) { action(context, phase); });
	core_account_clocks(1, active);
}

void core_advance_cpu_clock_phased(clock_phase_action action, void* context)
{
	if (hardware_is_cgb()) [[unlikely]]
		return cgb_peripheral_tick_accounted(cpu_halt_count != 2, ppu_advance_clocks,
			[=](clock_phase phase) { action(context, phase); },
			[](uint8_t dots, bool active) { core_account_clocks(dots, active); },
			ppu_advance_compat_clocks);
	return core_advance_dmg_clock_phased(action, context);
}

bool core_init_gfx_contexts()
{
	const SDL_Color COLOR_BLACK = { 0, 0, 0, 0 };

	gfx_render_ctx = gfx_init(
		LCD_PIXELS_WIDTH * PPU_RENDER_SCALE,
		LCD_PIXELS_HEIGHT * PPU_RENDER_SCALE,
		"GoodBoy",
		sgb::width,
		sgb::height,
		true
	);

	if (!gfx_render_ctx) return false;
	gfx_clear(gfx_render_ctx, COLOR_BLACK);
	gfx_update(gfx_render_ctx);
	return true;
}	

void core_sleep_until(host_frame_pacer::clock::time_point targetTime)
{
	// The presentation thread no longer depends on this wait. Sleep
	// directly to the deadline when a precise timer is available, but
	// preserve the established packet servicing and pacing when linked.
	if (!link_bgb_connected && host_wait::shared_backend().allows_short_margin())
	{
		host_wait::sleep_until(targetTime);
		return;
	}

	static host_wait::adaptive_margin margin;
	host_wait::wait_until(targetTime, margin, [](host_wait::time_point wake) {
		// Keep servicing the peer during the blocking portion of a host wait.
		if (link_bgb_connected) link_bgb_service_until(wake);
	});
}

// Save states are taken only between scheduler slices, never from a
// serial callback, peripheral observation or partially executed opcode.


static void core_state_fields(state_archive& ar, bool restore_rtc, lcd_presentation_frame* preview = nullptr)
{
	ar.bounded(frame_clock_counter, uint32_t(host_frame_pacer::clocks_per_frame - 1));
	ar(cgb_clock.master_ticks, cgb_clock.cpu_edges, cgb_clock.dot_edges,
		cgb_clock.native_mode, cgb_clock.double_speed, cgb_clock.armed);
	ar.bounded(cgb_clock.dot_phase, uint8_t(1));
	ar.bounded(cgb_clock.stage, cgb_speed_stage::cpu_hold);
	ar.bounded(cgb_clock.remaining_cpu_clocks, cgb_clock_domains::hold_cpu_clocks);
	cpu_state(ar);
	interrupts_state(ar);
	dma_state(ar);
	if (core_cartridge_has_mbc7) mbc7_state_fields(ar);
	if (core_cartridge_has_camera) gb_camera_state_fields(ar);
	if (!cartridge_gb_memory && cartridge_header->cartridge_type == 0xFE) huc3_state_fields(ar);
	if (core_cartridge_has_ir) cartridge_ir_state(ar);
	memory_bus_state(ar);
	timer_state(ar);
	joypad_state(ar);
	if (hardware_is_sgb()) sgb::state(ar, preview ? &preview->sgb_colors : nullptr);
	serial_state(ar);
	if (core_cartridge_has_rtc) rtc_state(ar, restore_rtc);
	ppu_state(ar, preview);
	apu_state(ar);
	if (!cartridge_gb_memory && cartridge_header->cartridge_type == 0xFD)
		tama5_rtc_cache_state(ar, restore_rtc);
	if (ar.loading()) memory_bus_state_rebind();
}

namespace
{
	// Guest payload schema, distinct from the host archive version.
	constexpr uint32_t state_version = 1;
}

// Same checked hardware schema for disk and in-memory states. Restore
// never performs a CPU tick, or imports a host optimization certificate.
static bool core_restore_payload(std::vector<uint8_t>& payload, bool restore_rtc)
{
	state_archive validate(state_archive::mode::validate, payload);
	core_state_fields(validate, restore_rtc);
	if (!validate.complete()) return false;

	if (!core_rewinding) core_catch_up_paused_rtc();
	state_archive restore(state_archive::mode::read, payload);
	if (!core_rewinding) apu_host_set_frame_step(true);
	core_state_fields(restore, restore_rtc);
	core_rumble_state_loaded.store(true);
	core_frame_completed = true;
	core_state_input_resync = true;
	if (!core_rewinding)
	{
		apu_host_set_frame_step(false);
		apu_host_set_paused(core_guest_paused);
	}
	const auto now = host_frame_pacer::clock::now();
	const auto anchor = now - core_rtc_frame_phase();
	core_frame_pacer.reset(anchor);
	core_rtc_frame_anchor = core_rtc_execution_anchor = anchor;
	if (core_cartridge_has_rtc && (!core_rewinding || restore_rtc)) rtc_state_reanchor();
	try { ppu_state_refresh_debug(); apu_state_refresh_debug(); }
	catch (const std::exception& e) { errorprintf("Could not refresh state diagnostics: %s\n", e.what()); }
	return true;
}

static bool core_rewind_offline()
{
	const auto link = link_bgb_get_info();
	return !gb_mobile_attached() && link_ir_get_info().state == link_ir_state::disconnected &&
		link.state == link_bgb_state::disconnected && !link.listener &&
		!link.reconnecting && !link.peer_paused;
}

bool core_mobile_connect(const std::string& server, std::string& error)
{
	error.clear();
	if ((cartridge_loaded && !cgb_clock.native_mode) || core_quitting() || cheats::active || core_movie_active() ||
		core_fast_forward_speed != 1 || core_rewinding || !core_rewind_offline())
	{
		error = "Mobile Adapter requires native CGB mode if a ROM is loaded, disconnected links, normal speed and disabled cheats.";
		return false;
	}
	gb_mobile_server target;
	if (!gb_mobile_parse_server(server, target))
	{
		error = "Use an IPv4 address or server hostname, optionally followed by :port, or explicit direct mode.";
		return false;
	}
	if (!gb_mobile_attach(target))
	{
		error = "Could not initialize Mobile Adapter networking.";
		return false;
	}
	core_rewind_clear();
	return true;
}

void core_rewind_configure(unsigned seconds) { core_rewind.configure(seconds, (hardware_clock_hz(current_hardware_model) +
		host_frame_pacer::clocks_per_frame - 1) / host_frame_pacer::clocks_per_frame); }
void core_rewind_clear() { core_rewind.clear(); }
unsigned core_rewind_available() { return core_rewind.available(); }

bool core_rewind_record()
{
	if (core_movie_active() || !core_rewind.enabled() || core_rewinding || !core_frame_completed || core_quitting()) return true;
	if (!cartridge_loaded || !core_rewind_offline()) { core_rewind.clear(); return true; }
	try
	{
		rewind_history::payload payload;
		// Unlike a disk save, do not reserve the maximum for every frame.
		payload.reserve(core_rewind.payload_size());
		state_archive capture(state_archive::mode::write, payload);
		core_state_fields(capture, false);
		if (capture.complete() && payload.size() <= state_storage::max_payload_size &&
			core_rewind.push(std::move(payload))) return true;
	}
	catch (const std::exception&) {}
	// Failure disables capture for this session; it must not terminate
	// emulation, retry allocation on every frame, or leave a history gap.
	core_rewind.configure(0);
	return false;
}

static void core_rewind_catch_up_rtc()
{
	// Rewind never dispatches cartridge ticks. Retain the live calendar
	// using the existing offline catch-up, including the wall interval
	// between restores. A manually paused guest keeps its pause policy.
	if (core_cartridge_has_rtc && !core_rewind_restore_rtc &&
		(!core_guest_paused || core_rtc_while_paused))
		rtc_catch_up_paused();
}

bool core_rewind_begin(bool restore_rtc)
{
	if (core_movie_active() || core_rewinding || !cartridge_loaded || core_quitting() || !core_rewind_offline() ||
		core_fast_forward_speed != 1 || !core_rewind.available()) return false;
	core_catch_up_paused_rtc();
	core_rewind_restore_rtc = restore_rtc;
	core_rewinding = true;
	if (core_cartridge_has_rtc)
	{
		rtc_checkpoint();
		rtc_state_reanchor();
	}
	apu_host_set_frame_step(true);
	return true;
}

bool core_rewind_step(unsigned frames)
{
	if (!core_rewinding || core_quitting() || !core_rewind_offline()) return false;
	auto* payload = core_rewind.previous(frames);
	if (!payload) return true; // hold at oldest frame, without forward execution
	// The live battery clock is not restored or reanchored between
	// samples. Settle the entire wall interval once at rewind exit.
	if (!core_restore_payload(*payload, core_rewind_restore_rtc))
	{
		core_rewind.clear();
		return false;
	}
	core_rewind.commit_step(frames);
	core_checkpoint_needs_forward = true;
	return true;
}

void core_rewind_end()
{
	if (!core_rewinding) return;
	core_rewind_catch_up_rtc();
	core_rewinding = false;
	apu_host_set_frame_step(false);
	apu_host_set_paused(core_guest_paused);
	apu_host_finish_catchup();
	const auto now = host_frame_pacer::clock::now();
	const auto anchor = now - core_rtc_frame_phase();
	core_frame_pacer.reset(anchor);
	core_rtc_frame_anchor = core_rtc_execution_anchor = anchor;
	if (core_cartridge_has_rtc) rtc_state_reanchor();
}

// Keep ROM identity identical for both the existing save/load path and
// the read-only slot catalog, including GB Memory's hidden immutable bytes.
static state_storage::rom_identity core_state_rom_identity()
{
	return {uint32_t(cartridge_rom_size),
		state_storage::hash(cart_rom_data(), cartridge_rom_size + (cartridge_gb_memory ? macronix_hidden_size : 0))};
}

static bool core_read_slot_preview(state_storage::slot_record& record, state_storage::slot_info& slot)
{
	lcd_presentation_frame frame;
	// The ordinary validation traversal visits the same model-tagged
	// fields, without restoring guest memory, RTC, PPU or APU. Only the
	// detached LCD and SGB compositor inputs are decoded into locals.
	state_archive validate(state_archive::mode::validate, record.payload);
	core_state_fields(validate, false, &frame);
	if (!validate.complete()) return false;

	const bool sgb_frame = frame.sgb_colors.size() == sgb::width * sgb::height;
	slot.preview_monochrome = !sgb_frame && !frame.cgb_color;
	auto& rgb = slot.preview_rgb;
	rgb.resize(state_storage::preview_bytes);
	const auto& palette = host_display::palette(host_display::palette_id::grayscale);
	for (unsigned y = 0; y < state_storage::preview_height; ++y)
		for (unsigned x = 0; x < state_storage::preview_width; ++x)
		{
			const auto pixel = (y * 2) * LCD_PIXELS_WIDTH + x * 2;
			const auto c = sgb_frame ?
				host_display::rgb555(frame.sgb_colors[(y * 2 + sgb::lcd_y) * sgb::width + x * 2 + sgb::lcd_x]) :
				frame.blank ? (frame.cgb_color ? host_display::rgb{255,255,255} : palette.blank) :
				frame.cgb_color ? host_display::rgb555(frame.colors[pixel]) : palette.shades[frame.pixels[pixel] & 3];
			const auto offset = (y * state_storage::preview_width + x) * 3;
			rgb[offset] = c.r;
			rgb[offset + 1] = c.g;
			rgb[offset + 2] = c.b;
		}
	return true;
}

state_storage::slot_catalog core_inspect_state_slots()
{
	if (!cartridge_loaded) return {{}, "No ROM loaded."};
	if (!cart_persistence_safe()) return {{}, "Unsafe patched-ROM persistence directory."};
	return state_storage::inspect(cart_rom_path(), core_state_rom_identity(),
		[](state_storage::slot_record& record, state_storage::slot_info& slot) {
			// The existing serializer is configured for the current model
			// and cartridge. Do not reinterpret a different schema/model.
			slot.compatible = slot.schema_version == state_version &&
				slot.model == uint8_t(current_hardware_model) &&
				slot.compatibility == uint8_t(current_compatibility_request);
			if (!slot.compatible) return;
			try
			{
				if (!core_read_slot_preview(record, slot))
				{
					slot.health = state_storage::slot_health::damaged;
					slot.compatible = false;
					slot.preview_rgb.clear();
				}
			}
			catch (const std::exception&) { slot.preview_rgb.clear(); }
		});
}

bool core_transfer_state(unsigned slot, bool importing, const std::filesystem::path& path,
	const state_storage::slot_key& expected, bool replace_confirmed, std::string& error)
{
	error.clear();
	if (!cartridge_loaded || core_quitting() || core_frame_stepping || core_rewinding ||
		core_movie_active() || core_fast_forward_speed != 1 || !core_rewind_offline() || serial_host_device_attached())
	{
		error = "Portable save states require a loaded offline ROM at normal speed, with no active movie or rewind.";
		return false;
	}
	if (slot < 1 || slot > state_storage::slot_count || (importing && expected.length && !replace_confirmed))
	{
		error = "Invalid slot or replacement not confirmed.";
		return false;
	}
	try
	{
		if (path.empty()) { error = "Choose a portable save state file."; return false; }
		auto active_archive = cart_rom_path(); active_archive += ".state";
		if (!cart_persistence_safe() || host_paths_alias(path, active_archive) || cart_protected_input(path))
		{
			error = "Choose a separate portable save state file, not the ROM or active state archive.";
			return false;
		}
		// Export is always a new named portable file. Import recognizes
		// the bytes (not only the filename) and rejects multi-slot files.
		if (!importing && path.extension() != ".gbstate")
		{
			error = "Choose a new filename ending in .gbstate.";
			return false;
		}
		const auto identity = core_state_rom_identity();
		state_storage::slot_record record;
		int64_t saved_at = 0;
		if (importing ? !state_storage::read_portable(path, identity, record, saved_at, error) :
			!state_storage::load(cart_rom_path(), identity, slot, record, error, &saved_at, &expected)) return false;
		if (record.schema_version != state_version)
		{ error = "Unsupported save state payload version."; return false; }
		if (record.model != uint8_t(current_hardware_model) ||
			record.compatibility != uint8_t(current_compatibility_request))
		{ error = "Save state belongs to a different hardware configuration."; return false; }
		// Reuse the ordinary guest validation traversal (as in preview and
		// restore), never read mode. No live RTC catch-up, clock dispatch,
		// guest writes, rewind clear or host pacer reset.
		state_archive validate(state_archive::mode::validate, record.payload);
		core_state_fields(validate, false);
		if (!validate.complete()) { error = "Invalid save state payload."; return false; }
		if (importing)
			return state_storage::save(cart_rom_path(), identity, slot, std::move(record), error, saved_at, &expected);
		return state_storage::write_portable(path, identity, std::move(record), saved_at, error);
	}
	catch (const std::exception& e) { error = std::string("Portable save state: ") + e.what(); return false; }
}

static int64_t core_save_slot_timestamp()
{
	// Host wall time labels the slot only, never the RTC or scheduler.
	const auto saved_at = std::chrono::duration_cast<std::chrono::seconds>(
		std::chrono::system_clock::now().time_since_epoch()).count();
	return saved_at >= 0 && saved_at <= 253402300799LL ? saved_at : 0;
}

bool core_save_state(unsigned slot, bool load, bool restore_rtc, std::string& error)
{
	error.clear();
	if (core_movie_active()) { error = "Stop the input movie before using save states."; return false; }
	const auto link = link_bgb_get_info();
	if (!cartridge_loaded || core_quitting() || core_frame_stepping || core_rewinding ||
		gb_mobile_attached() || link_ir_get_info().state != link_ir_state::disconnected ||
		link.state != link_bgb_state::disconnected || link.listener || link.reconnecting || link.peer_paused)
	{
		error = "Save states require a loaded ROM and a disconnected link.";
		return false;
	}
	if (slot < 1 || slot > state_storage::slot_count) { error = "Invalid save state slot."; return false; }
	if (!cart_persistence_safe()) { error = "Unsafe patched-ROM persistence directory."; return false; }
	core_set_fast_forward(1, true);
	// core_iterate returns after a normal host-frame boundary (including
	// the final instruction's usual overshoot), or early for a link hold.
	// Only the former and the initial frame-zero boundary may be saved.
	if (!load && !core_frame_completed && frame_clock_counter != 0)
	{
		error = "Advance one frame or resume before saving a state.";
		return false;
	}

	try
	{
		const auto identity = core_state_rom_identity();
		state_storage::slot_record record;
		if (!load)
		{
			core_catch_up_paused_rtc();
			record.schema_version = state_version;
			record.model = uint8_t(current_hardware_model);
			record.compatibility = uint8_t(current_compatibility_request);
			record.payload.reserve(cartridge_tpp1 ? size_t(cart_get_ram_bank_count()) * 0x2000 + state_storage::legacy_max_payload_size :
				core_cartridge_has_flash ? state_storage::flash_max_payload_size : state_storage::legacy_max_payload_size);
			state_archive capture(state_archive::mode::write, record.payload);
			core_state_fields(capture, false);
			if (!capture.complete() || record.payload.size() > state_storage::max_payload_size)
			{ error = "Could not capture save state."; return false; }
			return state_storage::save(cart_rom_path(), identity, slot, std::move(record), error, core_save_slot_timestamp());
		}
		if (!state_storage::load(cart_rom_path(), identity, slot, record, error)) return false;
		if (record.schema_version != state_version)
		{ error = "Unsupported save state payload version."; return false; }
		if (record.model != uint8_t(current_hardware_model) ||
			record.compatibility != uint8_t(current_compatibility_request))
		{ error = "Save state belongs to a different hardware configuration."; return false; }
		if (!core_restore_payload(record.payload, restore_rtc))
		{ error = "Invalid save state payload."; return false; }
		core_rewind.clear(); // the loaded state establishes a new timeline
		return true;
	}
	catch (const std::exception& e)
	{
		error = std::string("Save state I/O failed: ") + e.what();
		return false;
	}
}

// The initial/final payload and the temporary return snapshot use exactly
// the existing save-state serializer. Only playback requests live RTC
// restoration; no offline catch-up or extra guest clock is introduced.
static bool core_movie_capture(std::vector<uint8_t>& payload)
{
	payload.clear();
	state_archive capture(state_archive::mode::write, payload);
	core_state_fields(capture, false);
	return capture.complete() && payload.size() <= state_storage::max_payload_size;
}

static void core_movie_finish_boundary()
{
	try
	{
		std::vector<uint8_t> final_state;
		if (!core_movie_capture(final_state))
			core_movie_fail("Could not capture final input movie state.");
		else
		{
			core_movie_actual_hash = state_storage::hash(final_state.data(), final_state.size());
			if (*core_movie_actual_hash != core_movie.final_hash)
				core_movie_fail("Input movie final guest state differs from recording.");
			else core_movie_mode = input_movie::mode::finished;
		}
	}
	catch (const std::exception&) { core_movie_fail("Could not verify final input movie state."); }
}

static bool core_movie_start_impl(const std::filesystem::path& path, bool playback, std::string& error,
	input_movie::recording* preloaded, input_movie::verification_code* failure)
{
	using input_movie::verification_code;
	const auto reject = [&](verification_code code, const char* message) {
		if (failure) *failure = code;
		error = message;
		return false;
	};
	if (failure) *failure = verification_code::start_failed;
	error.clear();
	if (core_movie_active() || !cartridge_loaded || core_quitting() || core_frame_stepping ||
		core_rewinding || core_fast_forward_speed != 1 || core_rtc_while_paused || cheats::active ||
		!core_rewind_offline() || serial_host_device_attached() || core_cartridge_has_flash)
	{
		error = "Input movies require normal speed, frozen pause RTC, disabled cheats, no link or writable-flash cartridge.";
		return false;
	}
	if (!core_frame_completed && frame_clock_counter != 0)
	{
		error = "Advance to a complete frame before starting an input movie.";
		return false;
	}
	if (core_cartridge_has_camera && gb_camera_source_is_live())
	{
		error = "Select a static Camera image or test card before starting an input movie.";
		return false;
	}
	bool camera_locked = false;
	try
	{
		input_movie::recording next;
		const state_storage::rom_identity identity = {uint32_t(cartridge_rom_size),
			state_storage::hash(cart_rom_data(), cartridge_rom_size)};
		std::vector<uint8_t> prior;
		if (playback)
		{
			if (preloaded) next = std::move(*preloaded);
			else if (!input_movie::load(path, next, error)) return false;
			const bool wrong_rom = next.rom.size != identity.size || next.rom.hash != identity.hash;
			const bool wrong_model = next.model != uint8_t(current_hardware_model) ||
				next.compatibility != uint8_t(current_compatibility_request) || next.sgb != hardware_is_sgb();
			if (wrong_rom || wrong_model || next.schema != state_version || next.mapper != cartridge_header->cartridge_type)
			{
				// Keep the existing desktop error; provide precise status for scripts.
				if (failure && wrong_rom) return reject(verification_code::rom_mismatch, "ROM identity differs from the recording.");
				if (failure && wrong_model) return reject(verification_code::model_mismatch, "Hardware configuration differs from the recording.");
				return reject(verification_code::incompatible_movie,
					"Input movie belongs to a different ROM, hardware configuration or state version.");
			}
			// The phase is duplicated only to validate input timestamps.
			// Reject disagreement with the actual serialized frame phase.
			if (next.initial.size() < 4 ||
				(uint32_t(next.initial[0]) | uint32_t(next.initial[1]) << 8 |
				 uint32_t(next.initial[2]) << 16 | uint32_t(next.initial[3]) << 24) != next.phase)
			{
				return reject(verification_code::invalid_initial_state, "Invalid input movie initial clock phase.");
			}
			if (!core_movie_capture(prior)) { error = "Could not capture current session."; return false; }
			// Preflight allocations and validation before changing the guest.
			state_archive validate(state_archive::mode::validate, next.initial);
			core_state_fields(validate, true);
			if (!validate.complete()) return reject(verification_code::invalid_initial_state, "Invalid input movie guest state.");
		}
		else
		{
			if (path.extension() != ".gbmovie" || std::filesystem::exists(path))
			{
				error = "Choose a new filename ending in .gbmovie.";
				return false;
			}
			next.rom = identity;
			next.schema = state_version;
			next.model = uint8_t(current_hardware_model);
			next.compatibility = uint8_t(current_compatibility_request);
			next.mapper = cartridge_header->cartridge_type;
			next.sgb = hardware_is_sgb();
			next.phase = frame_clock_counter;
			if (!core_movie_capture(next.initial)) { error = "Could not capture initial guest state."; return false; }
		}
		// Freeze the host source only after archive and guest-state
		// preflight. Existing pending exposures are part of the guest
		// payload and keep their original processed tiles.
		if (core_cartridge_has_camera)
		{
			if (!gb_camera_lock_movie_source(next.camera_image))
			{
				error = "Select a static Camera image or test card before starting an input movie.";
				return false;
			}
			camera_locked = true;
		}
		core_movie_path = path;
		core_movie = std::move(next);
		core_movie_return_state = std::move(prior);
		core_movie_cursor = 0;
		core_movie_bytes = core_movie.initial.size() + (core_movie.camera_image ? input_movie::camera_size : 0);
		core_movie_error.clear();
		core_movie_actual_hash.reset();
		// Start both modes from precisely the same restored boundary.
		// The ordinary state restore clears host PCM integration and
		// invalidates quiet certificates. If recording instead retained
		// the old audio epoch, analog-run rounding could differ on replay.
		// Restore the shared live RTC, including its fractional phase,
		// without advancing a clock or changing the normal RTC policy.
		const bool resync = core_state_input_resync;
		core_movie_mode = playback ? input_movie::mode::playing : input_movie::mode::recording;
		if (!core_restore_payload(core_movie.initial, true))
		{
			core_movie_fail("Could not restore initial input movie state.");
			if (failure) *failure = verification_code::invalid_initial_state;
			error = core_movie_error;
			return false;
		}
		// Live recording preserves a pending physical-input resync;
		// playback keeps the serialized guest latch until its first event.
		core_state_input_resync = !playback && resync;
		core_rewind_clear();
		return true;
	}
	catch (const std::exception& e)
	{
		if (core_movie_active()) core_movie_fail("Could not initialize input movie.");
		else if (camera_locked) gb_camera_unlock_movie_source();
		error = e.what();
		return false;
	}
}

bool core_movie_start(const std::filesystem::path& path, bool playback, std::string& error)
{
	return core_movie_start_impl(path, playback, error, nullptr, nullptr);
}

bool core_movie_start(input_movie::recording&& movie, std::string& error, input_movie::verification_code& failure)
{
	return core_movie_start_impl({}, true, error, &movie, &failure);
}

bool core_movie_stop(std::string& error)
{
	error.clear();
	if (!core_movie_active()) { error = "No input movie is active."; return false; }
	bool ok = true;
	try
	{
		if (!core_movie_return_state.empty())
		{
			if (!core_restore_payload(core_movie_return_state, true))
			{
				core_movie_fail("Could not restore pre-playback session; battery saves are protected.");
				error = core_movie_error;
				return false;
			}
		}
		else if (core_movie_mode == input_movie::mode::recording)
		{
			std::vector<uint8_t> final_state;
			if (!core_frame_completed || core_movie.frames.empty() || !core_movie_capture(final_state))
			{
				error = "Input movie needs at least one complete frame.";
				ok = false;
			}
			else
			{
				core_movie.final_hash = state_storage::hash(final_state.data(), final_state.size());
				// Exclusive output; report failure without altering existing files.
				if (!input_movie::save(core_movie_path, core_movie, error)) ok = false;
			}
		}
		else { error = core_movie_error; ok = false; }
	}
	catch (const std::exception& e)
	{
		error = e.what();
		if (!core_movie_return_state.empty()) { core_movie_fail("Could not restore pre-playback session."); return false; }
		ok = false;
	}
	// Keep the embedded source in place until the prior guest state
	// has been restored (or the recording has been finalized).
	if (core_cartridge_has_camera) gb_camera_unlock_movie_source();
	core_movie = {};
	core_movie_return_state = {};
	core_movie_path.clear();
	core_movie_error.clear();
	core_movie_actual_hash.reset();
	core_movie_cursor = core_movie_bytes = 0;
	core_movie_mode = input_movie::mode::idle;
	core_rewind_clear();
	return ok;
}
