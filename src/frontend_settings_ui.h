#pragma once

#include <imgui.h>
#include "frontend_preferences.h"
#include "host_file_associations.h"
#include <cmath>
#include <cstdio>

// The dialog edits a draft. Bindings are validated by the existing
// configuration parser and published on Save at the worker's input boundary.
class frontend_settings_ui
{
	using input_settings = frontend_preferences::input_settings;
	using window_settings = frontend_preferences::window_settings;
	using output_settings = frontend_preferences::output_settings;

	struct binding_capture { bool pad, alias; size_t action; bool hotkey = false; };
	std::optional<binding_capture> capture;
	bool request = false, opened = false;
	bool rom_mode = false, override_window = false, override_palette = false;
	bool override_input = false, override_hardware = false, explicit_launch = false;
	frontend_preferences::hardware_settings draft_hardware;
	std::string error;
#ifdef _WIN32
	std::string association_message;
#endif
	window_settings draft_window;
	input_settings draft_input;
	host_hotkeys::settings draft_hotkeys;
	output_settings draft_output;
	bool draft_auto_hide_bars = false;
	bool draft_toast_notifications = true;
	bool draft_rtc_while_paused = false;
	bool draft_rtc_state_restore = false;
	int draft_fast_forward_speed = host_fast_forward_pacer::default_speed;
	bool draft_fast_forward_toggle = false, draft_fast_forward_rtc = true;
	int draft_rewind_seconds = rewind_history::default_seconds;
	int draft_battery_checkpoint_seconds = 0;
	// Enough for every uint64_t decimal, including pasted larger values.
	char draft_recovery_overspeed[64]{};

	void set_recovery_draft(uint64_t percent)
	{
		std::snprintf(draft_recovery_overspeed, sizeof(draft_recovery_overspeed),
			"%llu", static_cast<unsigned long long>(percent));
	}

	void receive_binding(std::string name)
	{
		if (name.empty()) return;
		auto& row = capture->hotkey ?
			(capture->pad ? draft_hotkeys.gamepad : draft_hotkeys.keyboard)[capture->action] :
			(capture->pad ? draft_input.gamepad : draft_input.keyboard)[capture->action];
		if (!capture->alias) row.clear();
		if (std::find(row.begin(), row.end(), name) == row.end()) row.push_back(std::move(name));
		capture.reset();
		error.clear();
	}

	void bindings_table(bool pad, bool can_capture)
	{
		auto& bindings = pad ? draft_input.gamepad : draft_input.keyboard;
		ImGui::Checkbox("Extended SGB controller", &draft_input.sgb_extended);
		ImGui::TextWrapped("SGBX/Y/L/R use player 2 in SGB2 mode. A connected second gamepad takes priority.");
		if (ImGui::BeginTable(pad ? "##pad" : "##keys", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH))
		{
			ImGui::TableSetupColumn("Action", ImGuiTableColumnFlags_WidthFixed, 64);
			ImGui::TableSetupColumn("Bindings", ImGuiTableColumnFlags_WidthStretch);
			ImGui::TableSetupColumn("Edit", ImGuiTableColumnFlags_WidthFixed, 118);
			ImGui::TableHeadersRow();
			for (size_t i = 0; i < bindings.size(); ++i)
			{
				ImGui::PushID(static_cast<int>(i));
				ImGui::TableNextRow();
				ImGui::TableSetColumnIndex(0);
				ImGui::TextUnformatted(frontend_preferences::actions[i]);
				ImGui::TableSetColumnIndex(1);
				auto& row = bindings[i];
				if (row.empty()) ImGui::TextDisabled("Unbound");
				for (size_t j = 0; j < row.size();)
				{
					ImGui::PushID(static_cast<int>(j));
					ImGui::TextUnformatted(row[j].c_str());
					bool remove = false;
					if (row.size() > 1 || i >= core_gb_action_count)
					{
						ImGui::SameLine();
						remove = ImGui::SmallButton("Remove");
					}
					ImGui::PopID();
					if (remove) row.erase(row.begin() + j);
					else ++j;
				}
				ImGui::TableSetColumnIndex(2);
				ImGui::BeginDisabled(!can_capture || capture.has_value());
				if (ImGui::SmallButton("Set")) capture = binding_capture{pad, false, i};
				ImGui::SameLine();
				if (ImGui::SmallButton("Add")) capture = binding_capture{pad, true, i};
				ImGui::EndDisabled();
				ImGui::PopID();
			}
			ImGui::EndTable();
		}
		ImGui::BeginDisabled(!can_capture || capture.has_value());
		if (ImGui::Button(pad ? "Assign SNES extra buttons" : "Assign SGB extra keys"))
		{
			const char* pad_names[] = {"north", "west", "leftshoulder", "rightshoulder"};
			const char* key_names[] = {"Q", "W", "E", "R"};
			for (unsigned i = core_gb_action_count; i < bindings.size(); ++i)
				bindings[i] = {pad ? pad_names[i - core_gb_action_count] : key_names[i - core_gb_action_count]};
			draft_input.sgb_extended = true;
			error.clear();
		}
		ImGui::EndDisabled();
		if (can_capture) ImGui::TextWrapped("Set replaces an action's bindings; Add keeps the existing ones.");
		if (ImGui::Button(pad ? "Default gamepad bindings" : "Default keyboard bindings"))
		{
			const auto defaults = core_get_input_settings(true);
			if (pad)
			{
				draft_input.gamepad = defaults.gamepad;
				draft_input.rumble = defaults.rumble;
				draft_input.motion_x.clear();
				draft_input.motion_y.clear();
			}
			else draft_input.keyboard = defaults.keyboard;
			capture.reset();
			error.clear();
		}
	}

	void hotkey_bindings(bool pad)
	{
		auto& bindings = pad ? draft_hotkeys.gamepad : draft_hotkeys.keyboard;
		ImGui::TextWrapped(pad ? "Use gamepad buttons or axis directions not assigned to a Game Boy button." :
			"Press a key with optional Ctrl, Shift, Alt or GUI modifiers. Hotkeys take priority over Game Boy keys when available.");
		ImGui::BeginDisabled(capture.has_value());
		if (ImGui::BeginTable(pad ? "##hotkey-pad" : "##hotkey-keyboard", 3,
			ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH))
		{
			ImGui::TableSetupColumn("Command", ImGuiTableColumnFlags_WidthFixed, 150);
			ImGui::TableSetupColumn("Bindings", ImGuiTableColumnFlags_WidthStretch);
			ImGui::TableSetupColumn("Edit", ImGuiTableColumnFlags_WidthFixed, 94);
			ImGui::TableHeadersRow();
			for (size_t i = 1; i < bindings.size(); ++i)
			{
				ImGui::PushID(static_cast<int>(i));
				ImGui::TableNextRow();
				ImGui::TableSetColumnIndex(0);
				ImGui::TextUnformatted(host_hotkeys::actions[i].label);
				ImGui::TableSetColumnIndex(1);
				auto& row = bindings[i];
				if (row.empty()) ImGui::TextUnformatted("None");
				for (size_t j = 0; j < row.size();)
				{
					ImGui::PushID(static_cast<int>(j));
					ImGui::TextUnformatted(row[j].c_str());
					ImGui::SameLine();
					const bool remove = ImGui::SmallButton("Remove");
					ImGui::PopID();
					if (remove) row.erase(row.begin() + j);
					else ++j;
				}
				ImGui::TableSetColumnIndex(2);
				if (ImGui::SmallButton("Set")) capture = binding_capture{pad, false, i, true};
				ImGui::SameLine();
				if (ImGui::SmallButton("Add")) capture = binding_capture{pad, true, i, true};
				ImGui::PopID();
			}
			ImGui::EndTable();
		}
		if (ImGui::Button(pad ? "Clear gamepad hotkeys" : "Default keyboard hotkeys"))
		{
			bindings = pad ? host_hotkeys::rows{} : host_hotkeys::defaults().keyboard;
			error.clear();
		}
		ImGui::EndDisabled();
	}

	void axis_combo(const char* label, std::string& value)
	{
		static constexpr const char* names[] = {"", "leftx+", "leftx-", "lefty+", "lefty-",
			"rightx+", "rightx-", "righty+", "righty-"};
		if (ImGui::BeginCombo(label, value.empty() ? "Automatic" : value.c_str()))
		{
			for (const auto* name : names)
				if (ImGui::Selectable(*name ? name : "Automatic", value == name)) value = name;
			ImGui::EndCombo();
		}
	}

	ImGuiID preferences_viewport = 0;

public:
	ImGuiID viewport_id() const { return active() ? preferences_viewport : 0; }
	bool active() const { return opened || request; }

	void open(const window_settings& window, const input_settings& input, const output_settings& output, bool auto_hide_bars, uint64_t recovery_overspeed, bool rtc_while_paused, bool rtc_state_restore,
		int fast_forward_speed = host_fast_forward_pacer::default_speed, bool fast_forward_toggle = false, bool fast_forward_rtc = true,
		const host_hotkeys::settings& hotkeys = host_hotkeys::defaults(), bool toast_notifications = true,
		int rewind_seconds = rewind_history::default_seconds, int battery_checkpoint_seconds = 0)
	{
		rom_mode = false;
		draft_window = window;
		draft_input = input;
		draft_hotkeys = hotkeys;
		draft_output = output;
		draft_auto_hide_bars = auto_hide_bars;
		draft_toast_notifications = toast_notifications;
		draft_rtc_while_paused = rtc_while_paused;
		draft_rtc_state_restore = rtc_state_restore;
		draft_fast_forward_speed = fast_forward_speed;
		draft_fast_forward_toggle = fast_forward_toggle;
		draft_fast_forward_rtc = fast_forward_rtc;
		draft_rewind_seconds = rewind_seconds;
		draft_battery_checkpoint_seconds = battery_checkpoint_seconds;
		set_recovery_draft(recovery_overspeed);
		capture.reset();
		error.clear();
#ifdef _WIN32
		association_message.clear();
#endif
		request = opened = true;
	}

	void open_rom(const window_settings& window, const input_settings& input, const output_settings& output,
		const frontend_preferences::rom_profile& profile, frontend_preferences::hardware_settings defaults,
		bool explicit_hardware)
	{
		open(window, input, output, false, host_frame_pacer::default_recovery_overspeed, false, false);
		rom_mode = true;
		override_window = profile.window.has_value();
		override_palette = profile.palette.has_value();
		override_input = profile.input.has_value();
		override_hardware = profile.hardware.has_value();
		draft_hardware = profile.hardware.value_or(defaults);
		explicit_launch = explicit_hardware;
	}

	// Capture is enabled only once the worker acknowledges the pause.
	bool event(const SDL_Event& event, bool can_capture)
	{
		if (!active() || !capture) return false;
		if (!can_capture)
		{
			capture.reset();
			return false;
		}
		if (event.type == SDL_EVENT_KEY_DOWN)
		{
			if (event.key.repeat) return true;
			if (event.key.scancode == SDL_SCANCODE_ESCAPE &&
				(!capture->hotkey || capture->pad || !host_hotkeys::modifiers(event.key.mod)))
			{
				capture.reset();
				return true;
			}
			if (!capture->pad)
			{
				receive_binding(capture->hotkey ? host_hotkeys::keyboard_name(event.key.scancode, event.key.mod) :
					core_keyboard_name(event.key.scancode));
				return true;
			}
		}
		if (capture->pad)
		{
			if (event.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN)
			{
				receive_binding(core_gamepad_name(event.gbutton.button));
				return true;
			}
			if (event.type == SDL_EVENT_GAMEPAD_AXIS_MOTION &&
				std::abs(static_cast<int>(event.gaxis.value)) >= 20000)
			{
				receive_binding(core_gamepad_axis_name(static_cast<SDL_GamepadAxis>(event.gaxis.axis),
					event.gaxis.value > 0));
				return true;
			}
		}
		return false;
	}

	// apply() returns an error string on failure, so an unsuccessful save
	// leaves the draft open rather than silently discarding it.
	template<typename Apply, typename ApplyRom>
	void draw(bool can_capture, int chrome, Apply apply, ApplyRom apply_rom)
	{
		if (request)
		{
			preferences_viewport = 0;
			ImGui::OpenPopup(rom_mode ? "Per-ROM preferences" : "Settings");
			request = false;
		}
		if (!opened) return;
		if (!can_capture) capture.reset();
		const auto viewport = ImGui::GetMainViewport();
		ImGui::SetNextWindowSize(ImVec2((std::min)(680.f, viewport->Size.x - 16.f),
			(std::min)(610.f, viewport->Size.y - 16.f)), ImGuiCond_Appearing);
		// Let ImGui host this modal in the main window or a borderless
		// platform viewport, just like About. No forced native window.
		if (!ImGui::BeginPopupModal(rom_mode ? "Per-ROM preferences" : "Settings", &opened))
		{
			if (!opened) capture.reset();
			return;
		}
		preferences_viewport = ImGui::GetWindowViewport()->ID;
		const auto end = []() { ImGui::EndPopup(); };
		const auto close = [this]() {
			opened = false;
			capture.reset();
			ImGui::CloseCurrentPopup();
		};
		if (!opened) { capture.reset(); end(); return; }
		if (!can_capture)
		{
			ImGui::TextWrapped("Waiting for emulation to pause...");
			if (ImGui::Button("Cancel")) close();
			end();
			return;
		}
		ImGui::TextWrapped(rom_mode ?
			"Overrides apply to this ROM only. Unchecked groups inherit global defaults. Hardware changes apply on the next load or reset." :
			"Global preferences apply to ROMs without overrides. Changes apply on Save; emulation stays paused until Preferences closes.");
		if (rom_mode)
		{
			ImGui::BeginDisabled(capture.has_value());
			if (ImGui::Button("Reset to global defaults"))
				override_window = override_palette = override_input = override_hardware = false;
			ImGui::EndDisabled();
		}
		if (capture)
		{
			ImGui::TextWrapped("Press a %s for %s (Esc cancels).",
				capture->pad ? "gamepad button or move an axis" : "key",
				capture->hotkey ? host_hotkeys::actions[capture->action].label : frontend_preferences::actions[capture->action]);
			if (ImGui::Button("Cancel capture")) capture.reset();
		}
		if (!error.empty()) ImGui::TextWrapped("%s", error.c_str());
		if (ImGui::BeginChild("##settings-body", ImVec2(0, -ImGui::GetFrameHeightWithSpacing() * 2)))
		{
			if (ImGui::BeginTabBar("##settings-tabs"))
			{
				if (ImGui::BeginTabItem("Display"))
				{
					if (rom_mode) ImGui::Checkbox("Override window size and mode", &override_window);
					ImGui::BeginDisabled(rom_mode && !override_window);
					int scale = draft_window.scale - 2;
					const char* scales[] = {"2x", "3x", "4x", "5x", "6x"};
					if (ImGui::Combo("Window size preset", &scale, scales, 5))
					{
						const bool fullscreen = draft_window.fullscreen;
						draft_window = frontend_preferences::scaled_window(scale + 2, chrome);
						draft_window.fullscreen = fullscreen;
					}
					ImGui::Checkbox("Fullscreen", &draft_window.fullscreen);
					if (!rom_mode)
					{
						ImGui::Checkbox("Auto-hide menu and status bars", &draft_auto_hide_bars);
						ImGui::TextWrapped("Move the mouse near either edge to reveal its bar while playing.");
						ImGui::Checkbox("Show toast notifications", &draft_toast_notifications);
					}
					ImGui::InputInt("Windowed width", &draft_window.width);
					ImGui::InputInt("Windowed height", &draft_window.height);
					ImGui::TextWrapped("The LCD fills the available area while preserving its aspect ratio.");
					ImGui::EndDisabled();
					if (rom_mode) ImGui::Checkbox("Override DMG palette", &override_palette);
					ImGui::BeginDisabled(rom_mode && !override_palette);
					if (ImGui::BeginCombo("DMG palette", host_display::palette(draft_output.palette).name))
					{
						for (const auto& palette : host_display::palettes)
							if (ImGui::Selectable(palette.name, draft_output.palette == palette.id))
								draft_output.palette = palette.id;
						ImGui::EndCombo();
					}
					ImGui::TextWrapped("Applies to DMG hardware modes only; CGB colors are unchanged.");
					ImGui::EndDisabled();
					ImGui::EndTabItem();
				}
				if (!rom_mode && ImGui::BeginTabItem("Audio"))
				{
					ImGui::SliderInt("Volume", &draft_output.volume, 0, 100, "%d%%");
					ImGui::Checkbox("Mute", &draft_output.muted);
					ImGui::EndTabItem();
				}
				if (!rom_mode && ImGui::BeginTabItem("Emulation"))
				{
					ImGui::TextUnformatted("Maximum host catch-up overspeed");
					const auto percent = host_frame_pacer::parse_recovery_overspeed(draft_recovery_overspeed);
					int quick = static_cast<int>((std::min)(percent.value_or(0), uint64_t{100}));
					if (ImGui::SliderInt("Quick range", &quick, 0, 100, "+%d%%", ImGuiSliderFlags_NoInput))
						set_recovery_draft(static_cast<uint64_t>(std::clamp(quick, 0, 100)));
					ImGui::InputText("Overspeed (%)", draft_recovery_overspeed, sizeof(draft_recovery_overspeed));
					ImGui::TextWrapped("0 disables overspeed; 15 allows up to 115%% of normal speed. "
						"Enter a larger nonnegative integer for values above the slider range. "
						"Audio and link limits still apply.");
					ImGui::Separator();
					ImGui::Checkbox("Keep RTC running while paused", &draft_rtc_while_paused);
					ImGui::TextWrapped("Apply normal offline clock catch-up to paused time. "
						"Leave disabled to freeze the RTC for deterministic debugging.");
					ImGui::Checkbox("Restore RTC when loading or rewinding", &draft_rtc_state_restore);
					ImGui::TextWrapped("Leave disabled to retain the live battery clock and its divider phase on state load or rewind.");
					ImGui::Separator();
					ImGui::SliderInt("Fast-forward / rewind speed", &draft_fast_forward_speed,
						host_fast_forward_pacer::min_speed, host_fast_forward_pacer::max_speed, "%dx", ImGuiSliderFlags_NoInput);
					ImGui::Checkbox("Toggle fast-forward instead of holding", &draft_fast_forward_toggle);
					ImGui::Checkbox("RTC follows fast-forward speed", &draft_fast_forward_rtc);
					ImGui::TextWrapped("Leave enabled to advance the RTC with the guest. Disable to keep normal real-time RTC progression. Fast-forward mutes audio and requires a disconnected link.");
					ImGui::Separator();
					ImGui::SliderInt("Rewind history (seconds)", &draft_rewind_seconds, 0,
						rewind_history::max_seconds, "%d s", ImGuiSliderFlags_NoInput);
					ImGui::TextWrapped("0 disables history capture. Hold the Rewind hotkey to go back through recorded frames at the selected speed. "
						"History is limited to 128 MiB of snapshot buffers and may be shorter on large cartridges. "
						"Rewind mutes audio and is unavailable while linked.");
					ImGui::Separator();
					ImGui::SliderInt("Battery checkpoint interval (seconds)", &draft_battery_checkpoint_seconds,
						0, host_battery_checkpoint::max_seconds, "%d s", ImGuiSliderFlags_NoInput);
					ImGui::TextWrapped("0 disables automatic checkpoints. At normal speed with no linked device, "
						"save battery data periodically without closing the ROM. No checkpoints during movies, pause or rewind.");
					ImGui::EndTabItem();
				}
				if (ImGui::BeginTabItem("Keyboard"))
				{
					if (rom_mode) ImGui::Checkbox("Override keyboard and gamepad controls", &override_input);
					if (!override_input && rom_mode) capture.reset();
					ImGui::BeginDisabled(!can_capture || (rom_mode && !override_input));
					bindings_table(false, can_capture);
					ImGui::EndDisabled();
					ImGui::EndTabItem();
				}
				if (ImGui::BeginTabItem("Gamepad"))
				{
					if (rom_mode) ImGui::Checkbox("Override keyboard and gamepad controls", &override_input);
					if (!override_input && rom_mode) capture.reset();
					ImGui::BeginDisabled(!can_capture || (rom_mode && !override_input));
					bindings_table(true, can_capture);
					ImGui::Separator();
					ImGui::SliderInt("Rumble strength", &draft_input.rumble, 0, 100, "%d%%");
					axis_combo("MBC7 motion X", draft_input.motion_x);
					axis_combo("MBC7 motion Y", draft_input.motion_y);
					ImGui::TextWrapped("Use Automatic for both axes, or select two distinct stick axes.");
					ImGui::EndDisabled();
					ImGui::EndTabItem();
				}
				if (rom_mode && ImGui::BeginTabItem("Hardware"))
				{
					ImGui::Checkbox("Override hardware and compatibility", &override_hardware);
					if (explicit_launch)
						ImGui::TextWrapped("Command-line hardware selection takes precedence for this launch. Choose default hardware in Emulation or restart without -model/-compat to use the saved override.");
					ImGui::BeginDisabled(!override_hardware);
					if (ImGui::BeginCombo("Hardware model", frontend_preferences::model_key(draft_hardware.model)))
					{
						constexpr hardware_request models[] = {
							hardware_request::automatic, hardware_request::dmg_0, hardware_request::dmg_a,
							hardware_request::dmg_b, hardware_request::dmg_c, hardware_request::cgb_0,
							hardware_request::cgb_a, hardware_request::cgb_b, hardware_request::cgb_c,
							hardware_request::cgb_d, hardware_request::cgb_e, hardware_request::sgb1,
							hardware_request::sgb2, hardware_request::mgb
						};
						for (auto model : models)
							if (ImGui::Selectable(frontend_preferences::model_key(model), draft_hardware.model == model))
							{
								draft_hardware.model = model;
								if (!valid_hardware_request(model, draft_hardware.compatibility))
									draft_hardware.compatibility = compatibility_request::automatic;
							}
						ImGui::EndCombo();
					}
					if (ImGui::BeginCombo("Compatibility", compatibility_request_name(draft_hardware.compatibility)))
					{
						for (auto compatibility : {compatibility_request::automatic, compatibility_request::force,
							compatibility_request::dmg})
						{
							ImGui::BeginDisabled(!valid_hardware_request(draft_hardware.model, compatibility));
							if (ImGui::Selectable(compatibility_request_name(compatibility), draft_hardware.compatibility == compatibility))
								draft_hardware.compatibility = compatibility;
							ImGui::EndDisabled();
						}
						ImGui::EndCombo();
					}
					ImGui::EndDisabled();
					ImGui::EndTabItem();
				}
				if (!rom_mode && ImGui::BeginTabItem("Hotkeys"))
				{
					if (ImGui::BeginTabBar("##hotkey-device"))
					{
						if (ImGui::BeginTabItem("Keyboard"))
						{
							hotkey_bindings(false);
							ImGui::EndTabItem();
						}
						if (ImGui::BeginTabItem("Gamepad"))
						{
							hotkey_bindings(true);
							ImGui::EndTabItem();
						}
						ImGui::EndTabBar();
					}
					ImGui::EndTabItem();
				}
#ifdef _WIN32
				if (!rom_mode && ImGui::BeginTabItem("File associations"))
				{
					ImGui::TextWrapped("Register GoodBoy as a handler for .gb and .gbc files for the current Windows user. No administrator rights are needed.");
					ImGui::TextWrapped("Choose your default emulator in Windows. These actions take effect immediately, independently of Save or Cancel.");
					ImGui::BeginDisabled(capture.has_value());
					if (ImGui::Button("Register GoodBoy"))
						association_message = host_file_associations::register_roms();
					if (ImGui::Button("Open Windows default apps"))
						association_message = host_file_associations::open_default_apps();
					if (ImGui::Button("Remove GoodBoy registration"))
						association_message = host_file_associations::unregister_roms();
					ImGui::EndDisabled();
					if (!association_message.empty())
						ImGui::TextWrapped("%s", association_message.c_str());
					ImGui::EndTabItem();
				}
#endif
				ImGui::EndTabBar();
			}
		}
		ImGui::EndChild();
		ImGui::BeginDisabled(capture.has_value());
		if (ImGui::Button("Save", ImVec2(90, 0)))
		{
			if (rom_mode)
			{
				frontend_preferences::rom_profile profile;
				if (override_window) profile.window = draft_window;
				if (override_palette) profile.palette = draft_output.palette;
				if (override_input) profile.input = draft_input;
				if (override_hardware) profile.hardware = draft_hardware;
				error = apply_rom(profile);
				if (error.empty()) close();
			}
			else
			{
				const auto percent = host_frame_pacer::parse_recovery_overspeed(draft_recovery_overspeed);
				if (!percent)
					error = "Maximum recovery overspeed must be a nonnegative whole number.";
				else
					error = apply(draft_window, draft_input, draft_output, draft_auto_hide_bars, *percent, draft_rtc_while_paused, draft_rtc_state_restore,
						draft_fast_forward_speed, draft_fast_forward_toggle, draft_fast_forward_rtc, draft_hotkeys, draft_toast_notifications, draft_rewind_seconds, draft_battery_checkpoint_seconds);
				if (error.empty()) close();
			}
		}
		ImGui::EndDisabled();
		ImGui::SameLine();
		if (ImGui::Button("Cancel", ImVec2(90, 0))) close();
		end();
	}
};
