#define SDL_MAIN_USE_CALLBACKS 1
#include "debug_log.h"
#include "host_console.h"
#include "host_file_error.h"
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#include <imgui.h>
#include <imgui_impl_sdl3.h>
#include <imgui_impl_sdlrenderer3.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <future>
#include <chrono>
#include <exception>
#include <optional>
#include <string>
#include <vector>

#include "emulator_core.h"
#include "timing_debug.h"
#include "frontend_session.h"
#include "movie_verification.h"
#include "frontend_chrome.h"
#include "frontend_settings_ui.h"
#include "frontend_sdl_gpu.h"
#include "frontend_about_ui.h"
#include "frontend_cpu_debug_window.h"
#include "frontend_memory_debug_window.h"
#include "frontend_serial_monitor.h"
#include "frontend_link_diagnostics.h"
#include "frontend_state_slot_manager.h"
#include "frontend_printer_window.h"
#include "frontend_camera_ui.h"
#include "frontend_camera_album_ui.h"
#include "frontend_cheats_ui.h"
#include "frontend_rom_library.h"
#include "frontend_battery_backup.h"
#include "frontend_movie_inspector.h"
#ifdef GOODBOY_LINUX_APP_ID
#include "goodboy_version.h"
#endif
#include "options.h"
#include "ppu.h"
#include "apu.h"
#include "host_path.h"
#include "host_screenshot.h"
#include "sgb.h"
#include "frontend_toasts.h"

namespace
{
	frontend_session session;
	bool host_started = false, imgui_platform = false, imgui_renderer = false;
	frontend_sdl_gpu gpu;
	bool viewport_update = false;
	bool gpu_shutdown_started = false;
	bool gpu_lcd_upload(const uint8_t* pixels, size_t bytes) { return gpu.upload(pixels, bytes); }
	bool detached_preferences()
	{
		return gpu.active() && gpu.preferences_window_id() != 0;
	}
	// SDL can invoke SDL_AppIterate recursively during native window moves,
	// resizing or creation. Never run two ImGui frames at once.
	struct frame_guard
	{
		bool& active;
		explicit frame_guard(bool& flag) : active(flag) { active = true; }
		~frame_guard() { active = false; }
	};
	hardware_request selected_model = hardware_request::automatic;
	compatibility_request selected_compat = compatibility_request::automatic;
	bool explicit_launch_hardware = false;
	std::shared_ptr<const host_config::document> rom_configuration;
	frontend_preferences::rom_profile active_rom_profile;
	std::string active_rom_key;
	frontend_preferences::window_settings global_window;
	bool global_window_restore_failed = false;
	host_display::palette_id global_palette = host_display::palette_id::original;
	frontend_preferences::input_settings global_input;
	frontend_status latest;
	uint64_t presented_generation = UINT64_MAX;
	bool lcd_ready = false, previous_paused = false, keyboard_captured = false;
	frontend_preferences::window_settings window_settings, saved_window, fullscreen_entry_window;
	std::optional<host_window_position> main_window_position, saved_main_position;
	bool main_window_maximized = false, saved_main_maximized = false;
	bool window_mode_changing = false;
	frontend_preferences::output_settings output_settings, saved_output;
	bool redraw_lcd = false;
	bool auto_hide_bars = false, saved_auto_hide_bars = false;
	bool rtc_while_paused = false, rtc_state_restore = false;
	int fast_forward_speed = host_fast_forward_pacer::default_speed;
	bool fast_forward_toggle = false, fast_forward_rtc = true;
	int rewind_seconds = rewind_history::default_seconds;
	int battery_checkpoint_seconds = 0;
	using hotkey = host_hotkeys::action;
	host_hotkeys::settings configured_hotkeys = host_hotkeys::defaults();
	host_hotkeys::router hotkey_router;
	unsigned state_slot = 1;
	uint64_t recovery_overspeed = host_frame_pacer::default_recovery_overspeed;
	frontend_chrome chrome;
	frontend_cursor cursor;
	bool cursor_hidden = false, cursor_activity = true;
	bool cursor_owns_imgui_flag = false;
	frontend_preferences::input_settings configured_input;
	frontend_settings_ui settings_ui;
	frontend_about_ui about_ui;
	frontend_cpu_debug_window cpu_debugger;
	frontend_memory_debug_window memory_viewer;
	frontend_serial_monitor serial_monitor;
	frontend_link_diagnostics link_diagnostics_window;
	frontend_state_slot_manager state_slot_manager;
	frontend_printer_window printer_window;
	frontend_camera_ui camera_ui;
	frontend_camera_album_ui camera_album_ui;
	frontend_cheats_ui cheat_ui;
	std::string camera_rom;
	std::vector<std::string> recent_roms;
	frontend_rom_library rom_library;
	frontend_battery_backup battery_ui;
	frontend_movie_inspector movie_inspector;
	std::string config_path;
	debug_window_positions saved_debug_positions;
	bool settings_ready = false;
	std::string ui_error, ui_file_errors;
	std::string shown_worker_error;
	std::future<host_screenshot::result> screenshot_write, printer_write;
	frontend_toasts toasts;
	frontend_toast_observer toast_observer;
	// SDL_AppEvent can be invoked by a non-main thread that pushes an
	// event. Only the main thread may touch ImGui or window state.
	struct queued_event { SDL_Event event; std::string text; };
	std::mutex event_mutex;
	std::vector<queued_event> deferred_events;
	// SDL delivers a drop as a group. Keep only the first path and
	// saturate the count at two so a multi-file drop is never ambiguous.
	struct rom_drop
	{
		bool active = false, blocked = false;
		unsigned files = 0;
		std::string path;
	};
	rom_drop pending_drop;
	std::mutex dialog_mutex;
	enum class selection { pending, selected, cancelled, failed };
	selection dialog_result = selection::pending;
	bool dialog_open = false, camera_dialog = false, camera_save_dialog = false, library_folder_dialog = false;
	std::optional<frontend_action> movie_dialog;
	std::optional<frontend_command> state_transfer_dialog;
	bool patch_rom_dialog = false;
	std::string pending_patch_rom;
	constexpr SDL_DialogFileFilter patch_filters[] = {{"IPS / BPS patches", "ips;bps"}};
	constexpr SDL_DialogFileFilter state_transfer_filters[] = {{"GoodBoy portable save states", "gbstate"}};
	bool movie_inspect_dialog = false;
	frontend_battery_backup::choice battery_dialog = frontend_battery_backup::choice::none;
	constexpr SDL_DialogFileFilter battery_filters[] = {{"GoodBoy battery backups", "gbbackup"}, {"All files", "*"}};
	constexpr SDL_DialogFileFilter movie_filters[] = {{"GoodBoy input movies", "gbmovie"}};
	std::string dialog_path, dialog_error;
	constexpr SDL_DialogFileFilter camera_filters[] = {
#if SDL_VERSION_ATLEAST(3, 4, 0)
		{"Images", "bmp;png"},
#else
		{"Bitmap images", "bmp"},
#endif
	};
	constexpr SDL_DialogFileFilter camera_save_filters[] = {{"Camera saves", "sav;ram;srm"}, {"All files", "*"}};
	constexpr SDL_DialogFileFilter filters[] = {
		{"Game Boy ROMs", "gb;gbc"}, {"All files", "*"}
	};
	char endpoint[264] = "127.0.0.1:8765";
	char ir_endpoint[264] = "127.0.0.1:8766";
	char mobile_endpoint[264] = "127.0.0.1";
	bool mobile_direct = false, mobile_peer = false, mobile_peer_only = false;
	gb_mobile_profile mobile_draft;
	bool mobile_restore_defaults = false;
	frontend_action endpoint_action = frontend_action::connect;
	bool request_endpoint = false;

	void SDLCALL rom_selected(void*, const char* const* files, int)
	{
		std::lock_guard<std::mutex> lock(dialog_mutex);
		if (!files)
		{
			dialog_error = SDL_GetError();
			dialog_result = selection::failed;
		}
		else if (!files[0] || !files[0][0]) dialog_result = selection::cancelled;
		else
		{
			dialog_path = files[0];
			dialog_result = selection::selected;
		}
	}

	// SDL cursor visibility is application-wide. Suppress ImGui's
	// automatic cursor updates only while we own a hidden cursor,
	// otherwise its SDL backend would show it again every frame.
	void set_cursor_hidden(bool hide)
	{
		if (hide == cursor_hidden) return;
		if (hide)
		{
			if (!SDL_HideCursor()) return;
			cursor_hidden = true;
			auto& io = ImGui::GetIO();
			cursor_owns_imgui_flag = !(io.ConfigFlags & ImGuiConfigFlags_NoMouseCursorChange);
			if (cursor_owns_imgui_flag) io.ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange;
		}
		else
		{
			// Hand cursor shape/visibility back to ImGui on the next frame.
			if (cursor_owns_imgui_flag && ImGui::GetCurrentContext())
				ImGui::GetIO().ConfigFlags &= ~ImGuiConfigFlags_NoMouseCursorChange;
			cursor_owns_imgui_flag = false;
			SDL_ShowCursor();
			cursor_hidden = false;
		}
	}

	void note_cursor_activity()
	{
		cursor_activity = true;
		set_cursor_hidden(false);
	}

	bool fast_forward_engaged()
	{
		return latest.fast_forward_requested || latest.fast_forward_speed > 1;
	}

	bool request_fast_forward(bool enable)
	{
		if (enable && (latest.busy || dialog_open || settings_ui.active() || about_ui.active() || request_endpoint ||
			!frontend_can_fast_forward(latest) || latest.rewind_requested || latest.rewinding)) return false;
		if (!session.set_fast_forward(enable ? unsigned(fast_forward_speed) : 1, fast_forward_rtc))
			return false;
		latest.fast_forward_requested = enable;
		return true;
	}

	void stop_fast_forward()
	{
		if (fast_forward_engaged()) request_fast_forward(false);
	}

	bool rewind_engaged()
	{
		return latest.rewind_requested || latest.rewinding;
	}

	bool request_rewind(bool enable)
	{
		if (enable && (latest.busy || dialog_open || settings_ui.active() || about_ui.active() || request_endpoint ||
			!frontend_can_rewind(latest))) return false;
		if (!session.set_rewind(enable, rtc_state_restore, unsigned(fast_forward_speed))) return false;
		latest.rewind_requested = enable;
		return true;
	}

	void stop_rewind()
	{
		if (rewind_engaged()) request_rewind(false);
	}

	bool can_replace_rom()
	{
		return !latest.movie.active() && !dialog_open && !latest.busy && !settings_ui.active() && !about_ui.active() &&
			latest.ir.state == link_ir_state::disconnected &&
			(!latest.paused || latest.link.state == link_bgb_state::disconnected);
	}

	void open_rom(bool with_patch = false)
	{
		if (!can_replace_rom()) return;
		note_cursor_activity();
		stop_fast_forward();
		stop_rewind();
		dialog_open = true;
		patch_rom_dialog = with_patch;
		pending_patch_rom.clear();
		core_frontend_input_release();
		SDL_ShowOpenFileDialog(rom_selected, nullptr, gfx_render_ctx->window,
			filters, int(sizeof(filters)/sizeof(filters[0])), nullptr, false);
	}

	bool send(frontend_action action, std::string value = {},
		std::optional<gb_mobile_profile> profile = {}, bool restore_defaults = false, std::string patch = {})
	{
		frontend_command command{action, std::move(value), selected_model, selected_compat, rtc_state_restore};
		if (action == frontend_action::load || action == frontend_action::reset)
		{
			command.patch_path = std::move(patch);
			command.rom_configuration = rom_configuration;
			command.explicit_hardware = explicit_launch_hardware;
		}
		command.mobile_profile = std::move(profile);
		command.mobile_restore_defaults = restore_defaults;
		if (session.submit(std::move(command)))
		{
			latest.busy = true;
			latest.fast_forward_requested = false;
			latest.rewind_requested = false;
			shown_worker_error.clear();
			if (!frontend_is_state_action(action) && action != frontend_action::mobile_configure &&
				!frontend_is_movie_start(action) && action != frontend_action::movie_stop &&
				action != frontend_action::battery_checkpoint) core_frontend_input_release();
			return true;
		}
		return false;
	}

	bool link_idle() { return latest.link.state == link_bgb_state::disconnected; }

	void toggle_pause()
	{
		if (latest.loaded && !latest.busy && !settings_ui.active() &&
			frontend_movie_allows(latest, latest.manual_paused ? frontend_action::resume : frontend_action::pause))
			send(latest.manual_paused ? frontend_action::resume : frontend_action::pause);
	}

	void advance_frame()
	{
		if (!latest.busy && !dialog_open && !settings_ui.active() &&
			frontend_can_frame_advance(latest))
			send(frontend_action::frame_advance);
	}

	void select_state_slot(unsigned slot)
	{
		// Selection is host-only, including while linked. It does not
		// send a worker command or change the current pause state.
		if (latest.loaded && !latest.busy && !dialog_open && !settings_ui.active() &&
			slot >= 1 && slot <= host_hotkeys::slot_count && slot != state_slot)
		{
			state_slot = slot;
			toasts.post(SDL_GetTicks(), toast_kind::slot, "Save state slot " + std::to_string(slot));
		}
	}

	void request_state(bool load)
	{
		if (!latest.loaded || latest.busy || dialog_open || settings_ui.active()) return;
		if (!frontend_can_save_state(latest))
		{
			ui_error = latest.movie.active() ? "Stop the input movie to use save states." : "Disconnect the link device to use save states.";
			return;
		}
		send(load ? frontend_action::load_state : frontend_action::save_state, std::to_string(state_slot));
	}

	void request_state_transfer(bool importing, frontend_state_transfer transfer)
	{
		if (dialog_open || latest.busy || settings_ui.active() || about_ui.active() ||
			!frontend_can_read_state_slots(latest)) return;
		frontend_command command{importing ? frontend_action::state_slot_import : frontend_action::state_slot_export};
		command.state_transfer = transfer;
		state_transfer_dialog = std::move(command);
		note_cursor_activity();
		dialog_open = true;
		core_frontend_input_release(); // ordinary native dialog input policy
		if (importing)
			SDL_ShowOpenFileDialog(rom_selected, nullptr, gfx_render_ctx->window, state_transfer_filters, 1, nullptr, false);
		else
			SDL_ShowSaveFileDialog(rom_selected, nullptr, gfx_render_ctx->window, state_transfer_filters, 1, nullptr);
	}

	bool show_sgb_border = true;

	// Use one fit calculation for the rendered LCD and screenshot
	// dimensions. Auto-hidden bars overlay it, even when revealed.
	host_display::lcd_rect lcd_render_rect()
	{
		const auto* viewport = ImGui::GetMainViewport();
		const auto dpi = ImGui::GetIO().DisplayFramebufferScale;
		const bool overlay = frontend_chrome::overlay(auto_hide_bars, latest.loaded);
		const float menu = ImGui::GetFrameHeight();
		return host_display::fit_lcd(viewport->Size.x, viewport->Size.y,
			overlay ? 0.f : menu, overlay ? 0.f : menu + 4.f, dpi.x, dpi.y,
			show_sgb_border && ppu_presented_is_sgb() ? sgb::width : LCD_PIXELS_WIDTH,
			show_sgb_border && ppu_presented_is_sgb() ? sgb::height : LCD_PIXELS_HEIGHT);
	}

	bool can_screenshot()
	{
		return latest.loaded && lcd_ready && latest.generation == presented_generation &&
			!latest.busy && !dialog_open && !settings_ui.active() && !screenshot_write.valid();
	}

	void save_screenshot()
	{
		if (!can_screenshot()) return;
		try
		{
			const auto dpi = ImGui::GetIO().DisplayFramebufferScale;
			const auto size = host_display::lcd_pixel_extent(lcd_render_rect(), dpi.x, dpi.y);
			if (!size.width || !size.height)
			{
				append_file_error(ui_file_errors, "No drawable LCD area is available for a screenshot.");
				return;
			}
			std::vector<uint8_t> rgb;
			if (!ppu_capture_presented_rgb(rgb, show_sgb_border))
			{
				append_file_error(ui_file_errors, "No LCD frame is available for a screenshot.");
				return;
			}
			// The separate writer owns the copy and path. Do not send a
			// guest command, pause, or hold the presentation mutex for I/O.
			screenshot_write = std::async(std::launch::async,
				[path = latest.persistence_path.empty() ? latest.path : latest.persistence_path, rgb = std::move(rgb), size]
				{ return host_screenshot::save(path, rgb, size.width, size.height); });
		}
		catch (const std::exception& error)
		{
			append_file_error(ui_file_errors, std::string("Could not capture screenshot: ") + error.what());
		}
	}

	void finish_screenshot(bool wait = false)
	{
		if (!screenshot_write.valid() || (!wait &&
			screenshot_write.wait_for(std::chrono::seconds(0)) != std::future_status::ready)) return;
		try
		{
			const auto result = screenshot_write.get();
			if (!result.error.empty()) append_file_error(ui_file_errors, result.error);
			else
			{
				toasts.post(SDL_GetTicks(), toast_kind::screenshot, "Screenshot saved:",
					host_path_to_utf8(host_path_from_utf8(result.path).filename()), result.path);
			}
		}
		catch (const std::exception& error)
		{
			append_file_error(ui_file_errors, std::string("Could not save screenshot: ") + error.what());
		}
	}

	void request_print_export(std::shared_ptr<const gb_printer_page> page)
	{
		if (!page || printer_write.valid()) return;
		try
		{
			printer_write = std::async(std::launch::async, [page = std::move(page)] {
				return host_screenshot::save_print(page->rom_path, page->pixels);
			});
		}
		catch (const std::exception& error)
		{
			append_file_error(ui_file_errors, std::string("Could not export printer paper: ") + error.what());
		}
	}

	void finish_print_export(bool wait = false)
	{
		if (!printer_write.valid() || (!wait &&
			printer_write.wait_for(std::chrono::seconds(0)) != std::future_status::ready)) return;
		try
		{
			const auto result = printer_write.get();
			if (!result.error.empty()) append_file_error(ui_file_errors, result.error);
			else toasts.post(SDL_GetTicks(), toast_kind::screenshot, "Printer image saved:",
				host_path_to_utf8(host_path_from_utf8(result.path).filename()), result.path);
		}
		catch (const std::exception& error)
		{
			append_file_error(ui_file_errors, std::string("Could not export printer paper: ") + error.what());
		}
	}

	bool persist(const frontend_preferences::changes& change, std::string& error);

	void check_dialog()
	{
		selection result;
		std::string path, error;
		{
			std::lock_guard<std::mutex> lock(dialog_mutex);
			result = dialog_result;
			if (result == selection::pending) return;
			path = std::move(dialog_path);
			error = std::move(dialog_error);
			dialog_result = selection::pending;
		}
		dialog_open = false;
		if (patch_rom_dialog)
		{
			if (result == selection::selected && pending_patch_rom.empty())
			{
				pending_patch_rom = std::move(path);
				dialog_open = true;
				SDL_ShowOpenFileDialog(rom_selected, nullptr, gfx_render_ctx->window, patch_filters, 1, nullptr, false);
				return;
			}
			patch_rom_dialog = false;
			auto rom = std::move(pending_patch_rom);
			pending_patch_rom.clear();
			if (result == selection::selected && !rom.empty())
				send(frontend_action::load, std::move(rom), {}, false, std::move(path));
			else if (result == selection::failed) ui_error = "ROM / patch selection failed: " + error;
			return;
		}
		if (state_transfer_dialog)
		{
			auto command = std::move(*state_transfer_dialog);
			state_transfer_dialog.reset();
			if (result == selection::selected)
			{
				try
				{
					if (command.action == frontend_action::state_slot_export)
					{
						auto output = host_path_from_utf8(path);
						if (output.extension().empty()) output += ".gbstate";
						path = host_path_to_utf8(output);
					}
					command.value = std::move(path);
					if (session.submit(std::move(command))) { latest.busy = true; shown_worker_error.clear(); }
					else ui_error = "Portable save state request is no longer valid. Refresh the slot manager.";
				}
				catch (const std::exception& e) { ui_error = e.what(); }
			}
			else if (result == selection::failed) ui_error = "Portable save state selection failed: " + error;
			return;
		}
		if (battery_dialog != frontend_battery_backup::choice::none)
		{
			const auto choice = battery_dialog;
			battery_dialog = frontend_battery_backup::choice::none;
			if (result == selection::selected && battery_ui.visible)
			{
				if (choice == frontend_battery_backup::choice::rom) battery_ui.select_rom(std::move(path));
				else if (choice == frontend_battery_backup::choice::patch) battery_ui.select_patch(std::move(path));
				else battery_ui.select_archive(std::move(path));
			}
			else if (result == selection::failed) ui_error = "Battery backup selection failed: " + error;
			return;
		}
		if (library_folder_dialog)
		{
			library_folder_dialog = false;
			if (result == selection::selected)
			{
				try
				{
					frontend_preferences::changes change;
					change.library_add_folder = host_rom_library::absolute_folder(path);
					if (!persist(change, error)) ui_error = std::move(error);
				}
				catch (const std::exception& e) { ui_error = e.what(); }
			}
			else if (result == selection::failed) ui_error = "ROM library folder selection failed: " + error;
			return;
		}
		if (movie_inspect_dialog)
		{
			movie_inspect_dialog = false;
			if (result == selection::selected && movie_inspector.visible)
				movie_inspector.select(std::move(path));
			else if (result == selection::failed) ui_error = "Input movie selection failed: " + error;
			return;
		}
		if (movie_dialog)
		{
			const auto action = *movie_dialog;
			movie_dialog.reset();
			if (result == selection::selected)
			{
				if (action == frontend_action::movie_record)
				{
					auto output = host_path_from_utf8(path);
					if (output.extension().empty()) output += ".gbmovie";
					path = host_path_to_utf8(output);
				}
				if (!send(action, std::move(path))) ui_error = "Input movie is not available in the current session.";
			}
			else if (result == selection::failed) ui_error = "Input movie selection failed: " + error;
			return;
		}
		if (camera_save_dialog)
		{
			camera_save_dialog = false;
			if (result == selection::selected && camera_album_ui.visible) camera_album_ui.open_file(path);
			else if (result == selection::failed) ui_error = "Camera save selection failed: " + error;
			return;
		}
		if (camera_dialog)
		{
			camera_dialog = false;
			if (result == selection::selected && latest.loaded && latest.camera &&
				camera_ui.visible && !camera_ui.load(path, error))
				ui_error = "Camera image could not be loaded: " + error;
			else if (result == selection::failed) ui_error = "Camera image selection failed: " + error;
			return;
		}
		if (result == selection::selected) send(frontend_action::load, std::move(path));
		if (result == selection::failed) ui_error = "ROM selection failed: " + error;
	}

	const char* link_label()
	{
		if (latest.printer_connected) return "Printer";
		if (latest.mobile.attached)
		{
			if (latest.mobile.resolving) return "Mobile resolving";
			if (latest.mobile.listening) return "Mobile P2P listening";
			switch (latest.mobile.failure)
			{
			case gb_mobile_failure::dns: return "Mobile DNS failed";
			case gb_mobile_failure::connection: return "Mobile connection failed";
			case gb_mobile_failure::transfer: return "Mobile transfer error";
			default: break;
			}
			return latest.mobile.peer ? "Mobile P2P call" : latest.mobile.online ? "Mobile online" : "Mobile Adapter";
		}
		switch (latest.ir.state)
		{
		case link_ir_state::listening: return "IR listening";
		case link_ir_state::connecting: return "IR connecting";
		case link_ir_state::handshaking: return "IR handshake";
		case link_ir_state::connected: return latest.ir.peer_paused ? "IR peer paused" : "IR connected";
		default: break;
		}
		switch (latest.link.state)
		{
		case link_bgb_state::listening: return "Listening";
		case link_bgb_state::connecting: return latest.link.reconnecting ? "Reconnecting" : "Connecting";
		case link_bgb_state::handshaking: return "Handshaking";
		case link_bgb_state::connected: return latest.link.peer_paused ? "Peer paused" : "Connected";
		default: return "Offline";
		}
	}

	int window_chrome()
	{
		return int(std::ceil(2 * ImGui::GetFrameHeight() + 4));
	}

	void read_main_window_placement()
	{
		if (!gfx_render_ctx || window_mode_changing) return;
		auto* window = gfx_render_ctx->window;
		const auto flags = SDL_GetWindowFlags(window);
		// Minimized and fullscreen windows do not have meaningful normal
		// placement. Keep both the last normal position and maximized state.
		if (flags & (SDL_WINDOW_HIDDEN | SDL_WINDOW_MINIMIZED | SDL_WINDOW_FULLSCREEN)) return;
		main_window_maximized = (flags & SDL_WINDOW_MAXIMIZED) != 0;
		if (const auto position = gfx_get_window_position(window))
			main_window_position = position;
	}

	void read_window_size()
	{
		if (!settings_ready || window_mode_changing) return;
		auto* window = gfx_render_ctx->window;
		// Record normal size, not zero/minimized or temporary fullscreen
		// dimensions. Manual resizing preserves the last chosen preset.
		const auto flags = SDL_GetWindowFlags(window);
		const bool fullscreen = (flags & SDL_WINDOW_FULLSCREEN) != 0;
		if (fullscreen != window_settings.fullscreen)
		{
			// Also handle a window-manager initiated mode change.
			if (fullscreen) fullscreen_entry_window = window_settings;
			window_settings.fullscreen = fullscreen;
			return;
		}
		if (fullscreen || (flags & (SDL_WINDOW_HIDDEN | SDL_WINDOW_MINIMIZED))) return;
		main_window_maximized = (flags & SDL_WINDOW_MAXIMIZED) != 0;
		if (main_window_maximized) return;
		auto next = window_settings;
		if (SDL_GetWindowSize(window, &next.width, &next.height) && frontend_preferences::valid_window(next))
			window_settings = next;
	}

	// Only the remembered windowed dimensions change when a preset is
	// chosen in fullscreen. SDL's desktop fullscreen uses the display's
	// current mode, never an exclusive resolution change.
	bool apply_window_mode(const frontend_preferences::window_settings& next)
	{
		auto* window = gfx_render_ctx->window;
		bool fullscreen = (SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN) != 0;
		const bool was_fullscreen = fullscreen;
		if (fullscreen && !next.fullscreen)
		{
			if (!SDL_SetWindowFullscreen(window, false) || !SDL_SyncWindow(window) ||
				(SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN)) return false;
			fullscreen = false;
		}
		if (!fullscreen)
		{
			// Preserve a maximized state on a mode-only toggle. If the
			// user selected different normal dimensions, restore first.
			const auto& prior = was_fullscreen ? fullscreen_entry_window : window_settings;
			const bool size_changed = next.width != prior.width || next.height != prior.height;
			if ((SDL_GetWindowFlags(window) & SDL_WINDOW_MAXIMIZED) && size_changed)
				if (!SDL_RestoreWindow(window) || !SDL_SyncWindow(window)) return false;
			if (!(SDL_GetWindowFlags(window) & SDL_WINDOW_MAXIMIZED))
			{
				int width = 0, height = 0;
				if (!SDL_GetWindowSize(window, &width, &height)) return false;
				if (width != next.width || height != next.height)
				{
					if (!SDL_SetWindowSize(window, next.width, next.height) || !SDL_SyncWindow(window))
						return false;
				}
			}
			// Some window managers restore a normal window after desktop
			// fullscreen even if it was maximized before entering. Preserve
			// the maximized mode unless a preset changed the normal size.
			if (was_fullscreen && !size_changed && main_window_maximized &&
				!(SDL_GetWindowFlags(window) & SDL_WINDOW_MAXIMIZED))
				if (SDL_MaximizeWindow(window)) SDL_SyncWindow(window);
			if (next.fullscreen)
			{
				if (!SDL_SetWindowFullscreen(window, true) || !SDL_SyncWindow(window) ||
					!(SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN)) return false;
				fullscreen_entry_window = next;
			}
		}
		return true;
	}

	bool resize_window(const frontend_preferences::window_settings& next)
	{
		if (!frontend_preferences::valid_window(next)) return false;
		if (settings_ready) read_main_window_placement();
		const auto previous = window_settings;
		{
			// SDL may deliver movement/restoration callbacks during a
			// fullscreen transition. Do not capture intermediate geometry.
			frame_guard changing(window_mode_changing);
			if (!apply_window_mode(next))
			{
				// A transition may have partially succeeded; restore the
				// previous mode and desired window size where possible.
				apply_window_mode(previous);
				return false;
			}
			window_settings = next;
		}
		if (settings_ready) read_main_window_placement();
		return true;
	}

	void toggle_fullscreen()
	{
		note_cursor_activity();
		read_window_size();
		auto next = window_settings;
		next.fullscreen = !next.fullscreen;
		if (!resize_window(next)) ui_error = "Could not change fullscreen mode.";
		else toasts.post(SDL_GetTicks(), toast_kind::display, window_settings.fullscreen ? "Fullscreen" : "Windowed mode");
	}

	void apply_output(const frontend_preferences::output_settings& next)
	{
		if (next.palette != output_settings.palette) redraw_lcd = true;
		if (settings_ready)
		{
			if (next.muted != output_settings.muted)
				toasts.post(SDL_GetTicks(), toast_kind::audio, next.muted ? "Audio muted" : "Audio unmuted");
			else if (next.volume != output_settings.volume)
				toasts.post(SDL_GetTicks(), toast_kind::audio, "Volume " + std::to_string(next.volume) + "%");
		}
		ppu_host_set_dmg_palette(next.palette);
		apu_host_set_volume(next.volume, next.muted);
		output_settings = next;
	}

	bool persist(const frontend_preferences::changes& change, std::string& error)
	{
		frontend_preferences::settings saved;
		auto document = std::make_shared<host_config::document>();
		if (!frontend_preferences::save(config_path, change, saved, error, document.get())) return false;
		rom_configuration = std::move(document);
		if (change.window) saved_window = saved.window;
		if (change.main_position) saved_main_position = saved.main_position;
		if (change.main_maximized.has_value()) saved_main_maximized = saved.main_maximized;
		if (change.output) saved_output = saved.output;
		if (change.auto_hide_bars.has_value()) saved_auto_hide_bars = saved.auto_hide_bars;
		// Only replace our list when it was updated, incorporating recent
		// entries another instance may have written since startup.
		if (change.clear_recent || change.recent_rom) recent_roms = std::move(saved.recent);
		if (change.library_add_folder || change.library_remove_folder || change.library_played)
			rom_library.set_preferences(std::move(saved.library));
		return true;
	}

	// Menu/window changes remain global unless the active ROM overrides that
	// group. Profile-specific live changes are never written to [options].
	void capture_global_presentation()
	{
		// A refused host window transition must not promote the previous
		// cartridge's dimensions to global defaults.
		frontend_preferences::capture_global_presentation(active_rom_profile,
			global_window_restore_failed ? global_window : window_settings, output_settings.palette,
			global_window, global_palette);
	}

	frontend_preferences::output_settings global_output()
	{
		auto output = output_settings;
		output.palette = global_palette;
		return output;
	}

	bool prepare_rom_input(const frontend_preferences::input_settings& input,
		prepared_input_settings& prepared, host_hotkeys::compiled& hotkeys, std::string& error)
	{
		return core_prepare_input_settings(input, prepared, error) &&
			host_hotkeys::compile_keyboard(configured_hotkeys.keyboard, hotkeys, error) &&
			host_hotkeys::compile_pad(configured_hotkeys.gamepad, input.gamepad, hotkeys, error);
	}

	void apply_rom_input(const frontend_preferences::input_settings& input,
		const prepared_input_settings& prepared, host_hotkeys::compiled hotkeys)
	{
		core_frontend_input_release();
		core_apply_input_settings(prepared);
		configured_input = input;
		hotkey_router.replace(std::move(hotkeys));
	}

	// Run only on a successful cartridge identity change, before processing
	// queued host events. Neither this nor a preference edit submits a guest
	// reset, state operation, RTC change, or new scheduler path.
	void sync_rom_preferences()
	{
		const auto key = latest.loaded ? latest.rom_key : std::string{};
		if (key == active_rom_key) return;
		capture_global_presentation();
		std::string error;
		auto next = rom_configuration ? frontend_preferences::read_rom(*rom_configuration, key, error) :
			frontend_preferences::rom_profile{};
		if (!error.empty()) ui_error = error;
		auto input = next.input.value_or(global_input);
		if (input != configured_input)
		{
			prepared_input_settings prepared;
			host_hotkeys::compiled hotkeys;
			if (!prepare_rom_input(input, prepared, hotkeys, error))
			{
				ui_error = "Invalid ROM controls; using global defaults: " + error;
				next.input.reset();
				input = global_input;
				if (input != configured_input && prepare_rom_input(input, prepared, hotkeys, error))
					apply_rom_input(input, prepared, std::move(hotkeys));
			}
			else apply_rom_input(input, prepared, std::move(hotkeys));
		}
		const auto window = next.window.value_or(global_window);
		const bool window_ok = window == window_settings || resize_window(window);
		global_window_restore_failed = !next.window && !window_ok;
		if (!window_ok) ui_error = "Could not apply ROM window preferences.";
		auto output = output_settings;
		output.palette = next.palette.value_or(global_palette);
		if (output != output_settings) apply_output(output);
		active_rom_profile = std::move(next);
		active_rom_key = key;
	}

	bool input_editable();

	std::string apply_rom_settings(const frontend_preferences::rom_profile& profile)
	{
		if (!input_editable() || active_rom_key.empty() || latest.rom_key != active_rom_key ||
			!frontend_link_offline(latest) || latest.movie.active())
			return "Wait for the current offline ROM to pause.";
		const auto window = profile.window.value_or(global_window);
		if (!frontend_preferences::valid_window(window)) return "Invalid ROM window size.";
		const auto input = profile.input.value_or(global_input);
		prepared_input_settings prepared;
		host_hotkeys::compiled hotkeys;
		std::string error;
		if (!prepare_rom_input(input, prepared, hotkeys, error)) return error;
		const auto previous_window = window_settings;
		if (window != previous_window && !resize_window(window)) return "Could not change the window size or mode.";
		frontend_preferences::changes change;
		change.rom = frontend_preferences::rom_change{active_rom_key, profile};
		if (!persist(change, error))
		{
			if (window != previous_window) resize_window(previous_window);
			return error;
		}
		auto output = output_settings;
		output.palette = profile.palette.value_or(global_palette);
		if (output != output_settings) apply_output(output);
		if (input != configured_input) apply_rom_input(input, prepared, std::move(hotkeys));
		active_rom_profile = profile;
		global_window_restore_failed = false;
		return {};
	}

	void remember_rom(std::string path)
	{
		// CLI launches may use relative paths. Store a path independent of
		// the next launch's working directory; do not resolve symlinks or
		// otherwise change the cartridge's actual save location.
		try
		{
			std::error_code ec;
			auto absolute = std::filesystem::absolute(host_path_from_utf8(path), ec);
			if (!ec)
			{
				// Removing "." is safe, but collapsing ".." across a
				// symlink could change the cartridge's meaning.
				if (std::none_of(absolute.begin(), absolute.end(), [](const auto& part) { return part == ".."; }))
					absolute = absolute.lexically_normal();
				path = host_path_to_utf8(absolute);
			}
		}
		catch (const std::filesystem::filesystem_error&) {}
		if (path.empty()) return;
		frontend_preferences::touch(recent_roms, path);
		frontend_preferences::changes change;
		change.recent_rom = path;
		if (!rom_library.preferences().folders.empty() && !latest.rom_key.empty())
		{
			const auto now = std::chrono::duration_cast<std::chrono::seconds>(
				std::chrono::system_clock::now().time_since_epoch()).count();
			change.library_played = host_rom_library::played{latest.rom_key, now};
		}
		capture_global_presentation();
		if (global_window != saved_window) change.window = global_window;
		if (global_output() != saved_output) change.output = global_output();
		if (auto_hide_bars != saved_auto_hide_bars) change.auto_hide_bars = auto_hide_bars;
		std::string error;
		if (!persist(change, error)) ui_error = std::move(error);
	}

	bool input_editable() { return latest.preferences_open && !latest.busy && (!latest.loaded || latest.paused); }

	std::string apply_settings(const frontend_preferences::window_settings& window,
		const frontend_preferences::input_settings& input,
		const frontend_preferences::output_settings& output, bool hide_bars, uint64_t overspeed, bool rtc_pause, bool rtc_restore,
		int ff_speed, bool ff_toggle, bool ff_rtc, const host_hotkeys::settings& hotkeys, bool toast_notifications, int rewind_duration, int battery_checkpoint_interval)
	{
		if (!frontend_preferences::valid_window(window))
			return "Window width must be 480-8192 and height 360-8192 pixels.";
		std::string error;
		frontend_preferences::changes change;
		const bool keyboard_changed = input.keyboard != global_input.keyboard;
		const bool pad_changed = input.gamepad != global_input.gamepad ||
			input.rumble != global_input.rumble || input.motion_x != global_input.motion_x ||
			input.motion_y != global_input.motion_y || input.sgb_extended != global_input.sgb_extended;
		std::optional<prepared_input_settings> prepared_input;
		if (keyboard_changed || pad_changed)
		{
			if (!input_editable()) return "Wait for emulation to pause before changing input settings.";
			prepared_input.emplace();
			if (!core_prepare_input_settings(input, *prepared_input, error)) return error;
			if (keyboard_changed) change.keyboard = frontend_preferences::input_lines(input, false);
			if (pad_changed) change.joypad = frontend_preferences::input_lines(input, true);
		}
		const auto effective_input = active_rom_profile.input.value_or(input);
		const bool hotkey_keyboard_changed = hotkeys.keyboard != configured_hotkeys.keyboard;
		const bool hotkey_pad_changed = hotkeys.gamepad != configured_hotkeys.gamepad;
		std::optional<host_hotkeys::compiled> prepared_hotkeys;
		if (hotkey_keyboard_changed || hotkey_pad_changed || pad_changed)
		{
			if (!input_editable()) return "Wait for emulation to pause before changing hotkeys.";
			prepared_hotkeys.emplace();
			if (!host_hotkeys::compile_keyboard(hotkeys.keyboard, *prepared_hotkeys, error) ||
				!host_hotkeys::compile_pad(hotkeys.gamepad, input.gamepad, *prepared_hotkeys, error) ||
				!host_hotkeys::compile_pad(hotkeys.gamepad, effective_input.gamepad, *prepared_hotkeys, error)) return error;
			if (hotkey_keyboard_changed) change.hotkey_keyboard = host_hotkeys::lines(hotkeys.keyboard);
			if (hotkey_pad_changed) change.hotkey_gamepad = host_hotkeys::lines(hotkeys.gamepad);
		}
		// An explicit Save creates the unified file even with the default
		// display settings; legacy bindings are migrated before writing.
		change.window = window;
		if (output != saved_output) change.output = output;
		if (hide_bars != saved_auto_hide_bars) change.auto_hide_bars = hide_bars;
		if (toast_notifications != toasts.enabled()) change.toast_notifications = toast_notifications;
		if (rtc_pause != rtc_while_paused) change.rtc_while_paused = rtc_pause;
		if (rtc_restore != rtc_state_restore) change.rtc_state_restore = rtc_restore;
		if (ff_speed != fast_forward_speed) change.fast_forward_speed = ff_speed;
		if (ff_toggle != fast_forward_toggle) change.fast_forward_toggle = ff_toggle;
		if (ff_rtc != fast_forward_rtc) change.fast_forward_rtc = ff_rtc;
		if (rewind_duration != rewind_seconds) change.rewind_seconds = rewind_duration;
		if (battery_checkpoint_interval != battery_checkpoint_seconds) change.battery_checkpoint_seconds = battery_checkpoint_interval;
		// Compare with the effective runtime value so an unrelated Save
		// never writes a one-launch command-line override into the file.
		if (overspeed != recovery_overspeed) change.recovery_overspeed = overspeed;
		const auto previous_window = window_settings;
		const auto effective_window = active_rom_profile.window ? window_settings : window;
		if (effective_window != previous_window && !resize_window(effective_window)) return "Could not change the window size or mode.";
		if (!persist(change, error))
		{
			if (effective_window != previous_window) resize_window(previous_window);
			return error;
		}
		global_window = window;
		if (!active_rom_profile.window) global_window_restore_failed = false;
		global_palette = output.palette;
		global_input = input;
		toasts.set_enabled(toast_notifications);
		auto effective_output = output;
		if (active_rom_profile.palette) effective_output.palette = output_settings.palette;
		apply_output(effective_output);
		auto_hide_bars = hide_bars;
		recovery_overspeed = overspeed;
		core_host_set_recovery_overspeed(recovery_overspeed);
		rtc_while_paused = rtc_pause;
		rtc_state_restore = rtc_restore;
		fast_forward_speed = ff_speed;
		fast_forward_toggle = ff_toggle;
		fast_forward_rtc = ff_rtc;
		rewind_seconds = rewind_duration;
		battery_checkpoint_seconds = battery_checkpoint_interval;
		session.set_battery_checkpoint_seconds(battery_checkpoint_seconds);
		session.set_rewind_seconds(rewind_seconds);
		session.set_rtc_while_paused(rtc_while_paused);
		if (prepared_input && !active_rom_profile.input) core_apply_input_settings(*prepared_input);
		configured_input = effective_input;
		if (prepared_hotkeys)
		{
			stop_fast_forward();
			stop_rewind();
			hotkey_router.replace(std::move(*prepared_hotkeys));
			configured_hotkeys = hotkeys;
		}
		return {};
	}

	std::string hotkey_hint(hotkey command)
	{
		const auto i = host_hotkeys::index(command);
		std::string hint;
		if (!configured_hotkeys.keyboard[i].empty()) hint = configured_hotkeys.keyboard[i].front();
		if (!configured_hotkeys.gamepad[i].empty())
		{
			if (!hint.empty()) hint += " / ";
			hint += "Pad: " + configured_hotkeys.gamepad[i].front();
		}
		if ((command == hotkey::rewind || (command == hotkey::fast_forward && !fast_forward_toggle)) && !hint.empty()) hint = "Hold " + hint;
		return hint;
	}

	bool eligible_hotkey(hotkey command)
	{
		if (command == hotkey::rewind) return !latest.busy && (rewind_engaged() || frontend_can_rewind(latest));
		if (command == hotkey::fast_forward) return !latest.busy && !rewind_engaged() && frontend_can_fast_forward(latest);
		// Retain the former F6/Tab gameplay fall-through when unavailable.
		if (command == hotkey::frame_advance) return latest.paused;
		return true;
	}

	void dispatch_hotkey(hotkey command, bool down)
	{
		if (!down)
		{
			if (command == hotkey::fast_forward && !fast_forward_toggle) stop_fast_forward();
			if (command == hotkey::rewind) stop_rewind();
			return;
		}
		if (command >= hotkey::slot1 && command <= hotkey::slot9)
		{
			select_state_slot(unsigned(host_hotkeys::index(command) - host_hotkeys::index(hotkey::slot1) + 1));
			return;
		}
		switch (command)
		{
		case hotkey::open_rom: open_rom(); break;
		case hotkey::pause: toggle_pause(); break;
		case hotkey::frame_advance: advance_frame(); break;
		case hotkey::reset:
			if (latest.loaded && !latest.busy && !latest.movie.active() && latest.ir.state == link_ir_state::disconnected &&
				(!latest.paused || link_idle())) send(frontend_action::reset);
			break;
		case hotkey::fullscreen: toggle_fullscreen(); break;
		case hotkey::screenshot: save_screenshot(); break;
		case hotkey::save_state: request_state(false); break;
		case hotkey::load_state: request_state(true); break;
		case hotkey::fast_forward: request_fast_forward(!fast_forward_toggle || !latest.fast_forward_requested); break;
		case hotkey::rewind: request_rewind(true); break;
		case hotkey::next_slot: select_state_slot(state_slot % host_hotkeys::slot_count + 1); break;
		case hotkey::previous_slot: select_state_slot((state_slot + host_hotkeys::slot_count - 2) % host_hotkeys::slot_count + 1); break;
		case hotkey::mute:
		{
			auto next = output_settings;
			next.muted = !next.muted;
			apply_output(next);
			break;
		}
		default: break;
		}
	}

	void menu()
	{
		const bool free = !latest.busy && !dialog_open && !settings_ui.active() && !about_ui.active();
		const bool replace_rom = can_replace_rom();
		if (!ImGui::BeginMainMenuBar()) return;
		// Preferences remains modal even if its ImGui window detaches.
		const bool settings_lock = settings_ui.active();
		ImGui::BeginDisabled(settings_lock);
		if (ImGui::BeginMenu("File"))
		{
			if (ImGui::MenuItem("Open ROM...", hotkey_hint(hotkey::open_rom).c_str(), false, replace_rom)) open_rom();
			if (ImGui::MenuItem("Open ROM with patch...", nullptr, false, replace_rom)) open_rom(true);
			if (ImGui::MenuItem("ROM library...", nullptr, rom_library.visible,
				!dialog_open && !settings_ui.active() && !about_ui.active()))
				rom_library.open();
			if (ImGui::MenuItem("Save battery data now", nullptr, false, free && frontend_can_checkpoint_battery(latest)))
				send(frontend_action::battery_checkpoint);
			if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled) && !frontend_can_checkpoint_battery(latest))
				ImGui::SetTooltip("Requires an offline battery-backed ROM at a complete forward frame boundary.");
			if (ImGui::MenuItem("Battery-save backups...", nullptr, battery_ui.visible, free))
				battery_ui.open(latest.loaded ? latest.path : recent_roms.empty() ? std::string{} : recent_roms.front(), latest.patch_path);
			if (ImGui::BeginMenu("Recent ROMs", replace_rom && !recent_roms.empty()))
			{
				for (const auto& path : recent_roms)
					if (ImGui::MenuItem(path.c_str())) send(frontend_action::load, path);
				ImGui::Separator();
				if (ImGui::MenuItem("Clear recent ROMs"))
				{
					frontend_preferences::changes change;
					change.clear_recent = true;
					std::string error;
					if (!persist(change, error)) ui_error = std::move(error);
				}
				ImGui::EndMenu();
			}
			if (ImGui::MenuItem("Save screenshot", hotkey_hint(hotkey::screenshot).c_str(), false, can_screenshot())) save_screenshot();
			if (ImGui::MenuItem("Close ROM", nullptr, false, free && latest.loaded && !latest.movie.active())) send(frontend_action::close);
			ImGui::Separator();
			if (ImGui::MenuItem("Exit")) core_request_quit();
			ImGui::EndMenu();
		}
		if (ImGui::BeginMenu("Emulation"))
		{
			if (latest.printer_connected) ImGui::TextUnformatted("Disconnect the printer for offline playback tools.");
			if (latest.mobile.attached) ImGui::TextUnformatted("Disconnect Mobile Adapter for offline playback tools.");
			if (latest.ir.state != link_ir_state::disconnected) ImGui::TextUnformatted("Disconnect infrared for offline playback tools.");
			if (ImGui::MenuItem(latest.manual_paused ? "Resume" : "Pause", hotkey_hint(hotkey::pause).c_str(), false,
				free && latest.loaded && frontend_movie_allows(latest, latest.manual_paused ? frontend_action::resume : frontend_action::pause))) toggle_pause();
			const bool can_fast = free && !rewind_engaged() && frontend_can_fast_forward(latest);
			if (ImGui::MenuItem("Fast-forward", hotkey_hint(hotkey::fast_forward).c_str(),
				fast_forward_engaged(), can_fast))
				request_fast_forward(!latest.fast_forward_requested);
			if (!can_fast && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
				ImGui::SetTooltip("Fast-forward requires a running ROM and a fully disconnected link.");
			const bool can_rewind = free && (rewind_engaged() || frontend_can_rewind(latest));
			if (ImGui::MenuItem("Rewind", hotkey_hint(hotkey::rewind).c_str(), rewind_engaged(), can_rewind))
				request_rewind(!rewind_engaged());
			if (!can_rewind && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
				ImGui::SetTooltip("Enable rewind history in Preferences and play a few frames with the link disconnected.");
			const bool can_step = free && !rewind_engaged() && frontend_can_frame_advance(latest);
			if (ImGui::MenuItem("Frame advance", hotkey_hint(hotkey::frame_advance).c_str(), false, can_step))
				advance_frame();
			if (!can_step && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
				ImGui::SetTooltip("Pause the ROM and disconnect the link before advancing a frame.");
			if (ImGui::BeginMenu("Save states", free && latest.loaded))
			{
				const bool ready = frontend_can_save_state(latest);
				if (!ready) ImGui::TextUnformatted(latest.movie.active() ? "Stop the input movie to use save states." : "Disconnect the link to use save states.");
				if (ImGui::MenuItem("Save state", hotkey_hint(hotkey::save_state).c_str(), false, ready)) request_state(false);
				if (ImGui::MenuItem("Load state", hotkey_hint(hotkey::load_state).c_str(), false, ready)) request_state(true);
				if (ImGui::MenuItem("Manage slots...", nullptr, state_slot_manager.visible())) state_slot_manager.toggle();
				ImGui::Separator();
				for (unsigned slot = 1; slot <= host_hotkeys::slot_count; ++slot)
				{
					const auto digit = std::to_string(slot);
					const auto label = "Slot " + digit;
					const auto shortcut = hotkey_hint(static_cast<hotkey>(host_hotkeys::index(hotkey::slot1) + slot - 1));
					if (ImGui::MenuItem(label.c_str(), shortcut.c_str(), slot == state_slot))
						select_state_slot(slot);
				}
				if (ImGui::MenuItem("Next slot", hotkey_hint(hotkey::next_slot).c_str())) dispatch_hotkey(hotkey::next_slot, true);
				if (ImGui::MenuItem("Previous slot", hotkey_hint(hotkey::previous_slot).c_str())) dispatch_hotkey(hotkey::previous_slot, true);
				ImGui::EndMenu();
			}
			if (ImGui::BeginMenu("Input movie", free))
			{
				const bool live_camera = latest.camera && gb_camera_source_is_live();
				const bool ready = latest.loaded && frontend_can_start_movie(latest) && !rtc_while_paused && !live_camera;
				if (ImGui::MenuItem("Inspect movie...", nullptr, movie_inspector.visible))
					movie_inspector.visible = true;
				ImGui::Separator();
				if (ImGui::MenuItem("Start recording...", nullptr, false, ready))
				{
					movie_dialog = frontend_action::movie_record;
					note_cursor_activity();
					dialog_open = true;
					core_frontend_input_release();
					SDL_ShowSaveFileDialog(rom_selected, nullptr, gfx_render_ctx->window, movie_filters, 1, nullptr);
				}
				if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled) && ready)
					ImGui::SetTooltip("Choose a new .gbmovie file; recording is saved when stopped.");
				if (ImGui::MenuItem("Play recording...", nullptr, false, ready))
				{
					movie_dialog = frontend_action::movie_play;
					note_cursor_activity();
					dialog_open = true;
					core_frontend_input_release();
					SDL_ShowOpenFileDialog(rom_selected, nullptr, gfx_render_ctx->window, movie_filters, 1, nullptr, false);
				}
				const auto mode = latest.movie.state;
				if (ImGui::MenuItem(mode == input_movie::mode::recording ? "Stop and save recording" :
					latest.movie.playback ? "Stop playback / return" : "Discard failed recording",
					nullptr, false, latest.movie.active()))
					send(frontend_action::movie_stop);
				if (latest.movie.active())
				{
					if (mode == input_movie::mode::recording)
						ImGui::Text("Recorded: %llu frames", static_cast<unsigned long long>(latest.movie.frames));
					else ImGui::Text("Frame %llu / %llu", static_cast<unsigned long long>(latest.movie.frames),
						static_cast<unsigned long long>(latest.movie.total));
					if (mode == input_movie::mode::finished) ImGui::TextUnformatted("Verified; stop to return to original session.");
				}
				else if (live_camera) ImGui::TextUnformatted("Select a static Camera image or test card first.");
				else if (!ready) ImGui::TextUnformatted("Requires a supported offline ROM, normal speed, cheats off and pause RTC disabled.");
				ImGui::EndMenu();
			}
			if (ImGui::MenuItem("Cheats...", nullptr, cheat_ui.visible, free && latest.loaded && !latest.movie.active())) cheat_ui.visible = !cheat_ui.visible;
			if (ImGui::MenuItem("Reset / power cycle", hotkey_hint(hotkey::reset).c_str(), false, replace_rom && latest.loaded))
				send(frontend_action::reset);
			ImGui::Separator();
			if (active_rom_profile.hardware && !explicit_launch_hardware)
				ImGui::TextDisabled("ROM hardware override: %s", frontend_preferences::model_key(active_rom_profile.hardware->model));
			if (ImGui::BeginMenu("Default hardware for next load/reset", free))
			{
				constexpr hardware_request models[] = {
					hardware_request::automatic, hardware_request::dmg_0, hardware_request::dmg_a,
					hardware_request::dmg_b, hardware_request::dmg_c, hardware_request::cgb_0,
					hardware_request::cgb_a, hardware_request::cgb_b, hardware_request::cgb_c,
					hardware_request::cgb_d, hardware_request::cgb_e, hardware_request::sgb1, hardware_request::sgb2, hardware_request::mgb
				};
				const char* names[] = {"Automatic", "DMG-0", "DMG-A", "DMG-B", "DMG-C",
					"CGB-0", "CGB-A", "CGB-B", "CGB-C", "CGB-D", "CGB-E", "SGB1", "SGB2", "MGB (Game Boy Pocket)"};
				for (unsigned i = 0; i < sizeof(models)/sizeof(models[0]); ++i)
					if (ImGui::MenuItem(names[i], nullptr, selected_model == models[i]))
					{
						selected_model = models[i];
						explicit_launch_hardware = false;
						if (!valid_hardware_request(selected_model, selected_compat))
							selected_compat = compatibility_request::automatic;
					}
				ImGui::EndMenu();
			}
			if (ImGui::BeginMenu("Default compatibility for next load/reset", free))
			{
				constexpr compatibility_request values[] = { compatibility_request::automatic,
					compatibility_request::force, compatibility_request::dmg };
				const char* names[] = {"Automatic", "Force CGB compatibility", "Force DMG identity"};
				for (unsigned i = 0; i < 3; ++i)
					if (ImGui::MenuItem(names[i], nullptr, selected_compat == values[i],
						valid_hardware_request(selected_model, values[i])))
					{
						selected_compat = values[i];
						explicit_launch_hardware = false;
					}
				ImGui::EndMenu();
			}
			ImGui::EndMenu();
		}
		if (ImGui::BeginMenu("Link", !latest.movie.active()))
		{
			const bool serial_port = !latest.loaded || hardware_has_link_port(latest.model);
			const bool ready = free && !frontend_cheats_active(latest) && !latest.paused && !fast_forward_engaged() && !rewind_engaged() &&
				!latest.printer_connected && !latest.mobile.attached && latest.ir.state == link_ir_state::disconnected;
			if (frontend_cheats_active(latest)) ImGui::TextUnformatted("Disable cheats before attaching a link device.");
			if (latest.printer_connected) ImGui::TextUnformatted("Disconnect the printer to use BGB.");
			if (latest.mobile.attached) ImGui::TextUnformatted("Disconnect Mobile Adapter to use BGB.");
			if (fast_forward_engaged()) ImGui::TextUnformatted("Stop fast-forward to use the link.");
			if (rewind_engaged()) ImGui::TextUnformatted("Stop rewind to use the link.");
			if (!serial_port) ImGui::TextUnformatted("SGB1 has no external link port.");
			if (ImGui::MenuItem("Listen...", nullptr, false, serial_port && ready && link_idle()))
			{
				endpoint_action = frontend_action::listen;
				request_endpoint = true;
			}
			if (ImGui::MenuItem("Connect...", nullptr, false, serial_port && ready && link_idle()))
			{
				endpoint_action = frontend_action::connect;
				request_endpoint = true;
			}
			if (ImGui::MenuItem("Disconnect", nullptr, false, free && !link_idle()))
				send(frontend_action::disconnect);
			if (ImGui::MenuItem("Cancel listen", nullptr, false, ready && latest.link.listener))
				send(frontend_action::cancel_listen);
			if (ImGui::MenuItem("Cancel reconnect", nullptr, false, free && latest.link.reconnecting))
				send(frontend_action::disconnect);
			ImGui::Separator();
			if (ImGui::MenuItem("Connect Game Boy Printer", nullptr, false, serial_port && free && !frontend_cheats_active(latest) &&
				frontend_link_offline(latest) && !fast_forward_engaged() && !rewind_engaged()))
			{
				send(frontend_action::printer_connect);
				if (!printer_window.set_visible(true)) ui_error = "Could not open printer preview.";
			}
			if (ImGui::MenuItem("Disconnect printer", nullptr, false, free && latest.printer_connected))
				send(frontend_action::printer_disconnect);
			if (ImGui::MenuItem("Printer preview", nullptr, printer_window.visible()))
				if (!printer_window.set_visible(!printer_window.visible())) ui_error = "Could not open printer preview.";
			ImGui::Separator();
			if (ImGui::BeginMenu("Mobile Adapter GB"))
			{
				if (!frontend_mobile_supported(latest))
					ImGui::TextUnformatted("Mobile Adapter requires native Game Boy Color mode.");
				if (ImGui::MenuItem("Configure...", nullptr, false, free &&
					frontend_link_offline(latest) && !fast_forward_engaged() && !rewind_engaged()))
				{
					endpoint_action = frontend_action::mobile_configure;
					request_endpoint = true;
				}
				if (ImGui::MenuItem("Connect...", nullptr, false, free && !frontend_cheats_active(latest) && frontend_mobile_supported(latest) &&
					frontend_link_offline(latest) && !fast_forward_engaged() && !rewind_engaged()))
				{
					endpoint_action = frontend_action::mobile_connect;
					request_endpoint = true;
				}
				if (ImGui::MenuItem("Disconnect", nullptr, false, free && latest.mobile.attached))
					send(frontend_action::mobile_disconnect);
				if (latest.mobile.attached)
				{
					ImGui::TextUnformatted(latest.mobile.listening ? "Waiting for P2P call" :
						latest.mobile.peer ? "P2P call active" : latest.mobile.online ? "Virtual ISP online" :
						latest.mobile.dialed ? "Dialed" : latest.mobile.session ? "Session active" :
						latest.loaded ? "Attached" : "Attached; waiting for a native CGB ROM");
					ImGui::Text("Open sockets: %u", latest.mobile.sockets);
				}
				ImGui::EndMenu();
			}
			ImGui::Separator();
			if (ImGui::BeginMenu("Infrared"))
			{
				const bool ir_ready = ready && latest.loaded && latest.ir_supported && frontend_link_offline(latest);
				if (!latest.loaded || !latest.ir_supported)
					ImGui::TextUnformatted("Load a native CGB or Hudson IR cartridge.");
				if (ImGui::MenuItem("Listen...", nullptr, false, ir_ready))
				{
					endpoint_action = frontend_action::ir_listen;
					request_endpoint = true;
				}
				if (ImGui::MenuItem("Connect...", nullptr, false, ir_ready))
				{
					endpoint_action = frontend_action::ir_connect;
					request_endpoint = true;
				}
				if (ImGui::MenuItem("Disconnect / cancel", nullptr, false,
					free && latest.ir.state != link_ir_state::disconnected))
					send(frontend_action::ir_disconnect);
				ImGui::EndMenu();
			}
			ImGui::EndMenu();
		}
		if (ImGui::BeginMenu("View"))
		{
			if (ImGui::MenuItem("Fullscreen", hotkey_hint(hotkey::fullscreen).c_str(), window_settings.fullscreen, !dialog_open))
				toggle_fullscreen();
			if (ImGui::MenuItem("Auto-hide menu and status bars", nullptr, auto_hide_bars))
				auto_hide_bars = !auto_hide_bars;
			if (ImGui::MenuItem("Game Boy Camera input", nullptr, camera_ui.visible, latest.loaded && latest.camera && !dialog_open && !latest.busy))
			{
				if (camera_ui.visible) camera_ui.close();
				else camera_ui.visible = true;
			}
			if (ImGui::MenuItem("Game Boy Camera album", nullptr, camera_album_ui.visible, !dialog_open))
				camera_album_ui.visible = !camera_album_ui.visible;
			if (ImGui::MenuItem("CPU debugger", nullptr, cpu_debugger.visible()))
			{
				if (!cpu_debugger.set_visible(!cpu_debugger.visible(), session) && host_console::stderr_available())
					ui_error = "Could not open CPU debugger.";
			}
			if (ImGui::MenuItem("Memory viewer", nullptr, memory_viewer.visible()))
			{
				if (!memory_viewer.set_visible(!memory_viewer.visible(), session) && host_console::stderr_available())
					ui_error = "Could not open memory viewer.";
			}
			if (ImGui::MenuItem("Serial monitor", nullptr, serial_monitor.visible()))
				serial_monitor.set_visible(!serial_monitor.visible());
			if (ImGui::MenuItem("Link diagnostics", nullptr, link_diagnostics_window.visible()))
				link_diagnostics_window.set_visible(!link_diagnostics_window.visible());
			if (ImGui::MenuItem("PPU diagnostics", nullptr, core_ppu_debug_visible()))
			{
				if (!core_set_ppu_debug_visible(!core_ppu_debug_visible()))
				{
					if (host_console::stderr_available()) ui_error = "Could not open PPU diagnostics.";
				}
				else
					session.notify_host_change();
			}
			if (ImGui::MenuItem("APU diagnostics", nullptr, core_apu_debug_visible()))
			{
				if (!core_set_apu_debug_visible(!core_apu_debug_visible()))
				{
					if (host_console::stderr_available()) ui_error = "Could not open APU diagnostics.";
				}
				else
					session.notify_host_change();
			}
			ImGui::Separator();
			for (int scale = 2; scale <= 6; ++scale)
			{
				char label[24];
				std::snprintf(label, sizeof(label), "%dx window preset", scale);
				if (ImGui::MenuItem(label, nullptr, window_settings.scale == scale))
				{
					auto next = frontend_preferences::scaled_window(scale, window_chrome());
				if (show_sgb_border && latest.loaded && hardware_is_sgb(latest.model))
				{
					next.width = int(sgb::width) * scale;
					next.height = int(sgb::height) * scale + window_chrome();
				}
					next.fullscreen = window_settings.fullscreen;
					if (!resize_window(next)) ui_error = "Could not resize the window.";
				}
			}
			if (latest.loaded && hardware_is_sgb(latest.model) &&
				ImGui::MenuItem("Super Game Boy border", nullptr, show_sgb_border)) show_sgb_border = !show_sgb_border;
			if (ImGui::BeginMenu("DMG palette", !latest.loaded || !hardware_is_sgb(latest.model)))
			{
				for (const auto& palette : host_display::palettes)
					if (ImGui::MenuItem(palette.name, nullptr, output_settings.palette == palette.id))
					{
						auto next = output_settings;
						next.palette = palette.id;
						apply_output(next);
					}
				ImGui::EndMenu();
			}
			ImGui::EndMenu();
		}
		if (ImGui::BeginMenu("Audio"))
		{
			auto next = output_settings;
			ImGui::SetNextItemWidth(150);
			ImGui::SliderInt("Volume", &next.volume, 0, 100, "%d%%");
			if (ImGui::MenuItem("Mute", hotkey_hint(hotkey::mute).c_str(), next.muted)) next.muted = !next.muted;
			if (next != output_settings) apply_output(next);
			ImGui::EndMenu();
		}
		if (ImGui::BeginMenu("Settings", free))
		{
			if (ImGui::MenuItem("Preferences...", nullptr, false, !latest.movie.active()))
			{
				read_window_size();
				core_frontend_input_release();
				stop_fast_forward();
				stop_rewind();
				capture_global_presentation();
				settings_ui.open(global_window, global_input, global_output(), auto_hide_bars, recovery_overspeed,
					rtc_while_paused, rtc_state_restore, fast_forward_speed, fast_forward_toggle, fast_forward_rtc, configured_hotkeys, toasts.enabled(), rewind_seconds, battery_checkpoint_seconds);
				latest.preferences_open = false;
				session.set_preferences_open(true);
			}
			if (ImGui::MenuItem("Per-ROM preferences...", nullptr, false, latest.loaded &&
				!active_rom_key.empty() && !latest.movie.active() && frontend_link_offline(latest) &&
				!config_path.empty()))
			{
				read_window_size();
				capture_global_presentation();
				core_frontend_input_release();
				stop_fast_forward();
				stop_rewind();
				settings_ui.open_rom(window_settings, configured_input, output_settings, active_rom_profile,
					{selected_model, selected_compat}, explicit_launch_hardware);
				latest.preferences_open = false;
				session.set_preferences_open(true);
			}
			ImGui::EndMenu();
		}
		if (ImGui::BeginMenu("Help", free))
		{
			if (ImGui::MenuItem("About GoodBoy..."))
			{
				core_frontend_input_release();
				stop_rewind();
				about_ui.open();
			}
			ImGui::EndMenu();
		}
		ImGui::EndDisabled();
		ImGui::EndMainMenuBar();
	}

	// The separate SDL viewer cannot bypass frontend modal operations.
	bool debug_controls_allowed()
	{
		return !dialog_open && !settings_ui.active() && !about_ui.active() && !request_endpoint &&
			ui_error.empty() && ui_file_errors.empty();
	}

	// Common close path for a native SDL close request or the ImGui X.
	bool close_auxiliary_window(SDL_WindowID id)
	{
		if (cpu_debugger.owns(id)) cpu_debugger.set_visible(false, session);
		else if (memory_viewer.owns(id)) memory_viewer.set_visible(false, session);
		else if (printer_window.owns(id)) printer_window.set_visible(false);
		else if (serial_monitor.owns(id)) serial_monitor.set_visible(false);
		else if (link_diagnostics_window.owns(id)) link_diagnostics_window.set_visible(false);
		else if (core_close_debug_window(id)) session.notify_host_change();
		else return false;
		return true;
	}

	void dialogs()
	{
		const bool infrared = endpoint_action == frontend_action::ir_listen || endpoint_action == frontend_action::ir_connect;
		const bool listening = endpoint_action == frontend_action::listen || endpoint_action == frontend_action::ir_listen;
		const bool configuring_mobile = endpoint_action == frontend_action::mobile_configure;
		const bool mobile = configuring_mobile || endpoint_action == frontend_action::mobile_connect;
		const char* popup = mobile ? "Mobile Adapter GB" : infrared ? "Infrared link" : "BGB link";
		char* address = mobile ? mobile_endpoint : infrared ? ir_endpoint : endpoint;
		if (request_endpoint)
		{
			if (mobile)
			{
				mobile_draft = latest.mobile_profile;
				mobile_restore_defaults = false;
				mobile_direct = mobile_peer = mobile_peer_only = false;
			}
			ImGui::OpenPopup(popup);
			request_endpoint = false;
		}
		if (ImGui::BeginPopupModal(popup, nullptr, ImGuiWindowFlags_AlwaysAutoResize))
		{
			if (!configuring_mobile)
			{
				if (mobile)
				{
					ImGui::Checkbox("Allow direct P2P phone calls", &mobile_peer);
					if (!mobile_peer) mobile_peer_only = false;
					if (mobile_peer)
					{
						ImGui::Checkbox("P2P only (no ISP or replacement server)", &mobile_peer_only);
						ImGui::TextWrapped("Dial a 12-digit IPv4 number to call a peer. Waiting for calls listens on TCP port 1027 on this computer. Use only trusted ROMs and peers.");
					}
					if (!mobile_peer_only)
					{
						ImGui::Checkbox("Use guest DNS and destinations (direct mode)", &mobile_direct);
						if (mobile_direct) ImGui::TextWrapped("The game can contact its requested hosts, including the original service. Use only a trusted ROM and DNS configuration; ISP login is still virtual.");
						else ImGui::TextUnformatted("ISP connections use the selected replacement server.");
					}
				}
				if (!mobile || (!mobile_direct && !mobile_peer_only))
				{
					ImGui::TextUnformatted(mobile ? "Replacement server hostname or IPv4 (optional :port)" :
						listening ? "Listen on IP:port or [IPv6]:port" : "Connect to host:port or [IPv6]:port");
					ImGui::SetNextItemWidth(320);
					ImGui::InputText("##endpoint", address, sizeof(endpoint));
				}
			}
			if (mobile)
			{
				ImGui::Separator();
				ImGui::TextUnformatted("Adapter configuration (EEPROM)");
				auto field = [](const char* label, auto& buffer)
				{
					ImGui::SetNextItemWidth(280);
					ImGui::InputText(label, buffer.data(), buffer.size());
				};
				field("DION login ID", mobile_draft.login);
				field("Email address", mobile_draft.email);
				field("SMTP server", mobile_draft.smtp);
				field("POP3 server", mobile_draft.pop);
				ImGui::TextUnformatted("Enter passwords in the game. ISP login remains virtual.");
				if (config_path.empty()) ImGui::TextUnformatted("Configuration directory unavailable: session only.");
				else ImGui::TextUnformatted("EEPROM is retained between sessions.");
				if (ImGui::Button("Restore defaults"))
				{
					mobile_draft = gb_mobile_profile{};
					mobile_restore_defaults = true;
				}
				if (mobile_restore_defaults) ImGui::TextUnformatted("Saving will reset all adapter EEPROM bytes.");
			}
			const bool profile_changed = mobile && (configuring_mobile || mobile_restore_defaults || mobile_draft != latest.mobile_profile);
			const bool submit = ImGui::Button(configuring_mobile ? "Save" : profile_changed ? "Save & Connect" :
				listening ? "Listen" : "Connect", ImVec2(profile_changed && !configuring_mobile ? 140 : 110, 0));
			ImGui::SameLine();
			const bool cancel = ImGui::Button("Cancel", ImVec2(90, 0));
			if (submit)
			{
				options::endpoint parsed;
				gb_mobile_server mobile_server;
				const std::string mobile_target = mobile_peer_only ? "p2p://" :
					mobile_direct ? (mobile_peer ? "p2p+direct://" : "direct://") :
					mobile_peer ? "p2p://" + std::string(address) : std::string(address);
				// An empty replacement server is not implicit consent to P2P-only mode.
				if (profile_changed && !gb_mobile_eeprom::valid(mobile_draft))
					ui_error = "Adapter fields must be nonempty ASCII without spaces.";
				else if (configuring_mobile || (mobile ? ((mobile_direct || mobile_peer_only || *address) && gb_mobile_parse_server(mobile_target, mobile_server) &&
						mobile_server.p2p == mobile_peer && mobile_server.p2p_only == mobile_peer_only &&
						(mobile_peer_only || mobile_server.direct == mobile_direct)) : options::parse_endpoint(address, parsed, listening)))
				{
					if (send(endpoint_action, configuring_mobile ? std::string{} : mobile ? mobile_target : std::string(address),
						profile_changed ? std::optional<gb_mobile_profile>{mobile_draft} : std::nullopt, mobile_restore_defaults))
						ImGui::CloseCurrentPopup();
					else ui_error = "The emulator is busy or a link device is attached.";
				}
				else ui_error = mobile ? "Use an IPv4 address or hostname, optionally with :port, e.g. localhost:8080." :
					"Use host:port or [IPv6]:port (numeric IP only when listening).";
			}
			if (cancel) ImGui::CloseCurrentPopup();
			ImGui::EndPopup();
		}
		const bool was_open = settings_ui.active();
		settings_ui.draw(input_editable(), window_chrome(), apply_settings, apply_rom_settings);
		if (was_open && !settings_ui.active()) session.set_preferences_open(false);
		// Report the actual backend, including the SDL_Renderer driver
		// used on compatibility systems (e.g. OpenGL in a VM).
		const char* renderer_driver = gpu.active() ? gpu.driver() :
			SDL_GetRendererName(gfx_render_ctx->renderer);
		const std::string renderer_name = std::string(gpu.active() ? "SDL_GPU / " : "SDL_Renderer / ") +
			(renderer_driver ? renderer_driver : "unknown");
		about_ui.draw(renderer_name.c_str());
		if ((!ui_error.empty() || !ui_file_errors.empty()) && !settings_ui.active() && !about_ui.active())
			ImGui::OpenPopup("GoodBoy message");
		if (ImGui::BeginPopupModal("GoodBoy message", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
		{
			ImGui::PushTextWrapPos(420);
			if (!ui_error.empty()) ImGui::TextUnformatted(ui_error.c_str());
			if (!ui_file_errors.empty()) ImGui::TextUnformatted(ui_file_errors.c_str());
			ImGui::PopTextWrapPos();
			if ((ui_error.empty() && ui_file_errors.empty()) || ImGui::Button("OK", ImVec2(90,0)))
			{
				ui_error.clear();
				ui_file_errors.clear();
				ImGui::CloseCurrentPopup();
			}
			ImGui::EndPopup();
		}
	}

	// Modal dialogs and inactive cartridges always expose both bars.
	bool keep_chrome_visible()
	{
		return !latest.loaded || latest.paused || latest.busy ||
			dialog_open || settings_ui.active() || about_ui.active() || request_endpoint || !ui_error.empty() || !ui_file_errors.empty() ||
			ImGui::IsPopupOpen("BGB link") || ImGui::IsPopupOpen("Infrared link");
	}

	bool chrome_popup_open()
	{
		return ImGui::IsPopupOpen(nullptr,
			ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
	}

	bool drop_blocked()
	{
		// Drag-and-drop is another Open ROM entry point, not a way to
		// bypass the native picker, Preferences, or another modal dialog.
		return latest.busy || dialog_open || settings_ui.active() || about_ui.active() || request_endpoint ||
			!ui_error.empty() || !ui_file_errors.empty() ||
			(ImGui::GetCurrentContext() && chrome_popup_open()) || core_quitting();
	}

	void open_dropped_rom(std::string path, unsigned files)
	{
		if (drop_blocked()) return;
		if (!can_replace_rom())
		{
			ui_error = "Resume or disconnect the link before replacing the ROM.";
			return;
		}
		if (files != 1)
		{
			ui_error = "Drop only one ROM file at a time.";
			return;
		}
		if (path.empty())
		{
			ui_error = "No ROM path was supplied.";
			return;
		}
		note_cursor_activity();
		// Do not open or validate on the UI thread. The very same
		// worker command as File -> Open ROM validates the new cartridge
		// before closing the current one and handles battery/link state.
		send(frontend_action::load, std::move(path));
	}

	bool handle_rom_drop(const SDL_Event& event, SDL_WindowID main_id)
	{
		switch (event.type)
		{
		case SDL_EVENT_DROP_BEGIN:
		case SDL_EVENT_DROP_FILE:
		case SDL_EVENT_DROP_COMPLETE:
		case SDL_EVENT_DROP_POSITION:
		case SDL_EVENT_DROP_TEXT:
			break;
		default:
			return false;
		}
		// A zero window ID also represents a system file-open request.
		// Explicit drops on either diagnostic window are ignored.
		if (!main_id || (event.drop.windowID && event.drop.windowID != main_id)) return true;
		switch (event.type)
		{
		case SDL_EVENT_DROP_BEGIN:
			pending_drop = {};
			pending_drop.active = true;
			break;
		case SDL_EVENT_DROP_FILE:
			if (!pending_drop.active)
			{
				// Also accept a standalone system file-open event.
				open_dropped_rom(event.drop.data ? event.drop.data : "", 1);
				break;
			}
			pending_drop.blocked |= drop_blocked();
			if (!pending_drop.files)
			{
				pending_drop.path = event.drop.data ? event.drop.data : "";
				pending_drop.files = 1;
			}
			else pending_drop.files = 2;
			break;
		case SDL_EVENT_DROP_COMPLETE:
		{
			auto drop = std::move(pending_drop);
			pending_drop = {};
			if (drop.active && drop.files && !drop.blocked)
				open_dropped_rom(std::move(drop.path), drop.files);
			break;
		}
		default: break; // text/position events are not ROM paths
		}
		return true;
	}

	frontend_chrome::visibility chrome_visibility()
	{
		const auto* viewport = ImGui::GetMainViewport();
		const auto mouse = ImGui::GetIO().MousePos;
		const float menu_height = ImGui::GetFrameHeight();
		// Include nested menu popups, even when the pointer leaves the top
		// edge. Skipping BeginMainMenuBar while a submenu is open would
		// otherwise discard its interaction state.
		const bool menu_open = chrome_popup_open();
		return chrome.update(ImGui::GetTime(), auto_hide_bars, keep_chrome_visible(), menu_open,
			mouse.x - viewport->Pos.x, mouse.y - viewport->Pos.y,
			viewport->Size.x, viewport->Size.y, menu_height, menu_height + 4.0f);
	}

	// Called after drawing the menus and dialogs so opening one in this
	// frame immediately restores the pointer. Neither the edge-hover nor
	// cursor-idle timers depend on the emulation clock.
	void update_cursor_visibility()
	{
		const auto* viewport = ImGui::GetMainViewport();
		const auto mouse = ImGui::GetIO().MousePos;
		const float x = mouse.x - viewport->Pos.x, y = mouse.y - viewport->Pos.y;
		const float menu_height = ImGui::GetFrameHeight();
		const auto pointer = frontend_chrome::hit_test(x, y, viewport->Size.x, viewport->Size.y,
			menu_height, menu_height + 4.0f);
		auto* window = gfx_render_ctx->window;
		// Independent of the bar setting: only active UI interaction or
		// inactive gameplay should keep an idle pointer visible.
		const bool eligible = !keep_chrome_visible() && !chrome_popup_open() &&
			!ImGui::IsAnyMouseDown() &&
			SDL_GetMouseFocus() == window && SDL_GetKeyboardFocus() == window &&
			pointer.inside && !pointer.menu && !pointer.status;
		set_cursor_hidden(cursor.should_hide(ImGui::GetTime(), eligible, x, y, cursor_activity));
		cursor_activity = false;
	}

	void draw_lcd_and_status(bool status_visible)
	{
		const ImGuiViewport* viewport = ImGui::GetMainViewport();
		const float bar = ImGui::GetFrameHeight() + 4.0f;
		const float top = viewport->Pos.y + ImGui::GetFrameHeight();
		const float bottom = viewport->Pos.y + viewport->Size.y - bar;
		const float avail_h = (std::max)(0.0f, bottom-top);
		const auto rect = lcd_render_rect();
		const ImVec2 pos(viewport->Pos.x + rect.x, viewport->Pos.y + rect.y);
		if (latest.loaded && lcd_ready && rect.width > 0 && rect.height > 0)
		{
			const ImVec2 end(pos.x+rect.width, pos.y+rect.height);
			// Both backends allocate enough space for the SGB raster;
			// handheld frames still upload only the 160 x 144 rectangle.
			ImVec2 uv0(0, 0), uv1(float(LCD_PIXELS_WIDTH) / sgb::width,
				float(LCD_PIXELS_HEIGHT) / sgb::height);
			if (ppu_presented_is_sgb())
			{
				if (show_sgb_border) uv1 = ImVec2(1, 1);
				else
				{
					uv0 = ImVec2(float(sgb::lcd_x) / sgb::width, float(sgb::lcd_y) / sgb::height);
					uv1 = ImVec2(float(sgb::lcd_x + LCD_PIXELS_WIDTH) / sgb::width,
						float(sgb::lcd_y + LCD_PIXELS_HEIGHT) / sgb::height);
				}
			}
			if (gpu.active()) gpu.draw_lcd(ImGui::GetBackgroundDrawList(), pos, end, uv0, uv1);
			else
				ImGui::GetBackgroundDrawList()->AddImage((ImTextureID)(intptr_t)gfx_render_ctx->texture, pos, end, uv0, uv1);
		}
		else if (!latest.loaded)
		{
			ImGui::SetNextWindowPos(ImVec2(viewport->Pos.x + viewport->Size.x*0.5f, top+avail_h*0.5f),
				ImGuiCond_Always, ImVec2(0.5f, 0.5f));
			ImGui::SetNextWindowSize(ImVec2(240, 82));
			if (gpu.active()) ImGui::SetNextWindowViewport(viewport->ID);
			ImGui::Begin("##empty", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
				ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBackground);
			ImGui::SetCursorPosX((240-ImGui::CalcTextSize("Drop a ROM here").x)*0.5f);
			ImGui::TextUnformatted("Drop a ROM here");
			ImGui::SetCursorPosX(37);
			ImGui::BeginDisabled(latest.busy || dialog_open || settings_ui.active());
			if (ImGui::Button("Open ROM...", ImVec2(166, 30))) open_rom();
			ImGui::EndDisabled();
			ImGui::End();
		}

		if (!status_visible) return;

		// Status bar is a host snapshot, not an unsynchronized guest read.
		ImGui::SetNextWindowPos(ImVec2(viewport->Pos.x, bottom));
		ImGui::SetNextWindowSize(ImVec2(viewport->Size.x, bar));
		if (gpu.active()) ImGui::SetNextWindowViewport(viewport->ID);
		ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(9,4));
		ImGui::Begin("##status", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
			ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing |
			ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoBringToFrontOnFocus);
		char state[128];
		if (!latest.loaded) std::snprintf(state, sizeof(state), "No cartridge");
		else if (latest.movie.active())
			std::snprintf(state, sizeof(state), "%s | %s%s | Frame %llu",
				hardware_model_name(latest.model),
				latest.movie.state == input_movie::mode::recording ? "Recording" :
				latest.movie.state == input_movie::mode::playing ? "Playback" :
				latest.movie.state == input_movie::mode::finished ? "Playback verified" : "Movie failed",
				latest.paused ? " (paused)" : "",
				static_cast<unsigned long long>(latest.movie.frames));
		else if (latest.rewinding)
			std::snprintf(state, sizeof(state), "%s%s | Rewinding %ux (%.1fs history) | Slot %u",
				hardware_model_name(latest.model), hardware_is_cgb(latest.model) ?
					(latest.native_cgb ? " native" : " compat") : "",
				latest.rewind_speed, latest.rewind_available * (70224.0 / hardware_clock_hz(latest.model)), state_slot);
		else if (latest.fast_forward_speed > 1)
			std::snprintf(state, sizeof(state), "%s%s | Fast-forward %ux%s | Slot %u",
				hardware_model_name(latest.model), hardware_is_cgb(latest.model) ?
					(latest.native_cgb ? " native" : " compat") : "", latest.fast_forward_speed,
				latest.native_cgb ? (latest.double_speed ? " (CPU 2x)" : " (CPU 1x)") : "", state_slot);
		else std::snprintf(state, sizeof(state), "%s%s | %s%s | Slot %u",
			hardware_model_name(latest.model), hardware_is_cgb(latest.model) ?
				(latest.native_cgb ? " native" : " compat") : "",
			latest.paused ? "Paused" : latest.busy ? "Working..." : "Running",
			latest.native_cgb ? (latest.double_speed ? " (2x)" : " (1x)") : "", state_slot);

		char network[160], compact_network[64];
		std::snprintf(compact_network, sizeof(compact_network), "Link: %s", link_label());
		if (latest.link.have_reply_latency)
			std::snprintf(network, sizeof(network), "%s  |  Reply %.1f ms", compact_network, latest.link.reply_latency_ms);
		else std::snprintf(network, sizeof(network), latest.link.state == link_bgb_state::connected ? "%s  |  Reply --" : "%s", compact_network);
		const auto network_x = [](const char* text) {
			return ImGui::GetWindowWidth() - ImGui::CalcTextSize(text).x - 9;
		};
		const auto fits = [&](const char* left, const char* right) {
			return network_x(right) > ImGui::GetCursorStartPos().x + ImGui::CalcTextSize(left).x + 14;
		};
		// Keep the selected slot and link state visible on smaller windows.
		// Shorten latency first (the full reading stays in its tooltip).
		const char* network_text = fits(state, network) ? network : compact_network;

		const auto* active_notice = toasts.status_notice();
		const char* notice = active_notice ?
			(active_notice->kind == toast_kind::screenshot ? "Screenshot saved" : active_notice->title.c_str()) : nullptr;
		char with_notice[256];
		if (notice) std::snprintf(with_notice, sizeof(with_notice), "%s  |  %s", state, notice);
		const bool show_notice = notice && fits(with_notice, network_text);
		const char* left = show_notice ? with_notice : state;
		ImGui::TextUnformatted(left);
		if (active_notice && ImGui::IsItemHovered())
		{
			if (!active_notice->tooltip.empty()) ImGui::SetTooltip("%s", active_notice->tooltip.c_str());
			else if (!show_notice) ImGui::SetTooltip("%s", notice);
		}
		if (fits(left, network_text))
		{
			ImGui::SameLine(network_x(network_text));
			ImGui::TextUnformatted(network_text);
			if (ImGui::IsItemHovered())
			{
				if (network_text == compact_network)
					ImGui::SetTooltip("%s", network);
				else if (latest.link.have_reply_latency)
					ImGui::SetTooltip("Last serial master request to reply; includes peer processing and transport.");
			}
		}
		ImGui::End();
		ImGui::PopStyleVar();
	}

	// One passive overlay for all notifications, independent of automatic
	// menu/status hiding, focus, guest pacing and the screenshot pixels.
	void draw_toasts()
	{
		if (!toasts.has_visible_items()) return;
		const auto* viewport = ImGui::GetMainViewport();
		float desired_width = 180.f;
		for (const auto& t : toasts.items())
		{
			if (!t.overlay) continue;
			desired_width = (std::max)(desired_width, ImGui::CalcTextSize(t.title.c_str()).x + 24.f);
			if (!t.detail.empty())
				desired_width = (std::max)(desired_width, ImGui::CalcTextSize(t.detail.c_str()).x + 24.f);
		}
		const float width = (std::min)({460.f, desired_width, viewport->Size.x - 24.f});
		if (width <= 0.f) return;
		ImGui::SetNextWindowPos(ImVec2(viewport->Pos.x + viewport->Size.x - 12.f,
			viewport->Pos.y + ImGui::GetFrameHeight() + 8.f), ImGuiCond_Always, ImVec2(1.f, 0.f));
		ImGui::SetNextWindowSize(ImVec2(width, 0.f), ImGuiCond_Always);
		if (gpu.active()) ImGui::SetNextWindowViewport(viewport->ID);
		if (ImGui::Begin("##toasts", nullptr, ImGuiWindowFlags_NoDecoration |
			ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoInputs |
			ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoBringToFrontOnFocus |
			ImGuiWindowFlags_NoNav | ImGuiWindowFlags_AlwaysAutoResize))
		{
			bool first = true;
			for (const auto& t : toasts.items())
			{
				if (!t.overlay) continue;
				if (!first) ImGui::Separator();
				first = false;
				ImGui::TextWrapped("%s", t.title.c_str());
				if (!t.detail.empty()) ImGui::TextWrapped("%s", t.detail.c_str());
			}
		}
		ImGui::End();
	}

	bool init_imgui()
	{
		IMGUI_CHECKVERSION();
		ImGui::CreateContext();
		ImGuiIO& io = ImGui::GetIO();
		io.IniFilename = nullptr; // GoodBoy's configuration remains the single user config.
		// Do not map the gamepad or gameplay arrow keys into ImGui navigation.
		ImGui::StyleColorsDark();
		auto& style = ImGui::GetStyle();
		style.WindowRounding = 0;
		style.FrameRounding = 3;
		style.PopupRounding = 4;
		style.Colors[ImGuiCol_WindowBg] = ImVec4(.095f,.105f,.12f,1);
		style.Colors[ImGuiCol_MenuBarBg] = ImVec4(.12f,.135f,.16f,1);
		if (!options::get("sdl-renderer"))
		{
			// The original window/renderer stay valid until the replacement
			// and both ImGui backends are initialized. No worker runs yet.
			int width = LCD_PIXELS_WIDTH * PPU_RENDER_SCALE;
			int height = LCD_PIXELS_HEIGHT * PPU_RENDER_SCALE;
			SDL_GetWindowSize(gfx_render_ctx->window, &width, &height);
			auto* candidate = gfx_init_gpu_window(width, height, "GoodBoy");
			if (candidate && gpu.init(candidate->window) && SDL_ShowWindow(candidate->window))
			{
				auto* original = gfx_render_ctx;
				gfx_render_ctx = candidate;
				gfx_destroy(original);
				ppu_set_host_upload(gpu_lcd_upload);
				// Canvas hit testing remains with the debugger controllers;
				// only the ImGui title bars should initiate window drags.
				io.ConfigWindowsMoveFromTitleBarOnly = true;
				imgui_platform = imgui_renderer = true;
				return true;
			}
			// Take the error before cleanup can replace SDL_GetError().
			std::string reason = gpu.error().empty() ? SDL_GetError() : gpu.error();
			gpu.shutdown();
			gfx_destroy(candidate);
			// Compatibility mode is a supported launch path, not a fatal
			// error. About reports the selected backend; debug builds log why.
			dbgprintf("SDL_GPU unavailable; using SDL_Renderer: %s\n", reason.c_str());
		}
		imgui_platform = ImGui_ImplSDL3_InitForSDLRenderer(gfx_render_ctx->window, gfx_render_ctx->renderer);
		if (!imgui_platform) return false;
		imgui_renderer = ImGui_ImplSDLRenderer3_Init(gfx_render_ctx->renderer);
		gfx_enable_compat_viewers(imgui_renderer);
		return imgui_renderer;
	}
}

static bool verification_launch = false;

SDL_AppResult SDLCALL SDL_AppInit(void**, int argc, char** argv)
{
#ifdef GOODBOY_LINUX_APP_ID
	// Set before SDL_Init so X11/Wayland can associate every window with
	// the installed desktop entry and application icon. Cosmetic only.
	SDL_SetAppMetadata("GoodBoy", GOODBOY_VERSION_STRING, GOODBOY_LINUX_APP_ID);
#endif
	host_console::initialize();
	verification_launch = options::movie_verification_requested(argc, argv);
	if (verification_launch)
	{
		debug_log_stderr = true;
		if (!host_console::stdout_available()) return SDL_APP_FAILURE;
		if (!SDL_Init(0))
		{
			input_movie::verification_result result;
			result.error = SDL_GetError();
			movie_verification::write_result(stdout, result);
			return SDL_APP_FAILURE;
		}
		const auto result = movie_verification::from_arguments(argc, argv);
		return movie_verification::write_result(stdout, result) == 0 ? SDL_APP_SUCCESS : SDL_APP_FAILURE;
	}
	std::string error;
	if (!options::parse(argc, argv, error))
	{
		errorprintf("%s\n", error.c_str());
		options::print_help(false);
		return SDL_APP_FAILURE;
	}
	if (options::help_requested())
	{
		options::print_help();
		return SDL_APP_SUCCESS;
	}
	// Trace configurations explicitly request console output, but an
	// ordinary ROM launch or serial byte must never allocate a console.
#if CORE_PPU_PIXEL_TRACE || CORE_TIMING_DEBUG || (defined(CORE_AUDIO_QUEUE_LOG) && CORE_AUDIO_QUEUE_LOG)
	host_console::request_output(true, false);
#endif
	explicit_launch_hardware = options::get("model") || options::get("compat");
	if (const char* model = options::get("model")) parse_hardware_request(model, selected_model);
	if (const char* compat = options::get("compat")) parse_compatibility_request(compat, selected_compat);
	std::optional<prepared_cartridge> initial;
	if (const char* rom = options::get("rom"))
	{
		initial.emplace();
		if (!cart_prepare(rom, selected_model, selected_compat, *initial)) return SDL_APP_FAILURE;
	}

	SDL_SetHintWithPriority(SDL_HINT_MAIN_CALLBACK_RATE, "120", SDL_HINT_OVERRIDE);
	if (core_init() != 0) return SDL_APP_FAILURE;
	host_started = true;
	SDL_SetEventEnabled(SDL_EVENT_DROP_BEGIN, true);
	SDL_SetEventEnabled(SDL_EVENT_DROP_FILE, true);
	SDL_SetEventEnabled(SDL_EVENT_DROP_COMPLETE, true);
	config_path = core_config_file();
	host_config::document config;
	if (!config_path.empty() && config.load(config_path) == host_config::load_result::loaded)
	{
		const auto settings = frontend_preferences::read(config);
		window_settings = settings.window;
		main_window_position = saved_main_position = settings.main_position;
		main_window_maximized = saved_main_maximized = settings.main_maximized;
		output_settings = settings.output;
		auto_hide_bars = settings.auto_hide_bars;
		toasts.set_enabled(settings.toast_notifications);
		recovery_overspeed = settings.recovery_overspeed;
		rtc_while_paused = settings.rtc_while_paused;
		rtc_state_restore = settings.rtc_state_restore;
		fast_forward_speed = settings.fast_forward_speed;
		fast_forward_toggle = settings.fast_forward_toggle;
		fast_forward_rtc = settings.fast_forward_rtc;
		rewind_seconds = settings.rewind_seconds;
		battery_checkpoint_seconds = settings.battery_checkpoint_seconds;
		recent_roms = settings.recent;
		rom_library.set_preferences(settings.library);
		saved_debug_positions = settings.debug_positions;
		gfx_set_debug_positions(saved_debug_positions);
	}
	// CLI takes precedence for this launch only; a preference edit can
	// still replace it live and persist the new value.
	if (const char* override_value = options::get("max-recovery-overspeed"))
		recovery_overspeed = host_frame_pacer::parse_recovery_overspeed(override_value).
			value_or(host_frame_pacer::default_recovery_overspeed);
	core_host_set_recovery_overspeed(recovery_overspeed);
	session.set_rtc_while_paused(rtc_while_paused);
	session.set_rewind_seconds(rewind_seconds);
	session.set_battery_checkpoint_seconds(battery_checkpoint_seconds);
	saved_window = window_settings;
	saved_output = output_settings;
	saved_auto_hide_bars = auto_hide_bars;
	apply_output(output_settings);
	configured_input = core_get_input_settings();
	global_input = configured_input;
	global_window = window_settings;
	global_palette = output_settings.palette;
	rom_configuration = std::make_shared<const host_config::document>(config);
	host_hotkeys::compiled startup_hotkeys;
	ui_error = host_hotkeys::load(config, configured_input.gamepad, configured_hotkeys, startup_hotkeys);
	hotkey_router.replace(std::move(startup_hotkeys));
	if (!init_imgui())
	{
		errorprintf("Could not initialize Dear ImGui: %s\n", SDL_GetError());
		return SDL_APP_FAILURE;
	}
	SDL_SetWindowResizable(gfx_render_ctx->window, true);
	SDL_SetWindowMinimumSize(gfx_render_ctx->window, frontend_preferences::min_width, frontend_preferences::min_height);
	// The renderer has selected the final main window. Restore its normal
	// position and dimensions before maximizing or entering fullscreen,
	// so SDL remembers the correct rectangle and chooses the right monitor.
	const auto restored_window = window_settings;
	const bool restore_maximized = main_window_maximized;
	auto normal_window = restored_window;
	normal_window.fullscreen = false;
	window_settings.fullscreen = false;
	if (main_window_position && gfx_restore_window_position(gfx_render_ctx->window, *main_window_position))
		SDL_SyncWindow(gfx_render_ctx->window);
	if (!resize_window(normal_window))
		errorprintf("[Config] Could not restore window size: %s\n", SDL_GetError());
	read_main_window_placement();
	if (restore_maximized)
	{
		if (SDL_MaximizeWindow(gfx_render_ctx->window)) SDL_SyncWindow(gfx_render_ctx->window);
		read_main_window_placement();
	}
	if (restored_window.fullscreen && !resize_window(restored_window))
		errorprintf("[Config] Could not restore fullscreen mode: %s\n", SDL_GetError());
	const auto mobile_profile_file = config_path.empty() ? std::filesystem::path{} :
		host_path_from_utf8(config_path).parent_path() / "mobile-adapter.eeprom";
	if (!session.start(std::move(initial), mobile_profile_file, rom_configuration)) return SDL_APP_FAILURE;
	settings_ready = true;
	return SDL_APP_CONTINUE;
}

SDL_AppResult SDLCALL SDL_AppIterate(void*)
{
	static bool iterating = false;
	if (iterating) return SDL_APP_CONTINUE;
	if (viewport_update || gpu_shutdown_started) return SDL_APP_CONTINUE;
	frame_guard iteration(iterating);
	if (core_quitting()) return SDL_APP_SUCCESS;
	// Worker failures that have no terminal are native Windows dialogs.
	// Do not block the worker with a message box or allocate a console.
	const auto console_errors = host_console::take_errors();
	if (!console_errors.empty())
	{
		set_cursor_hidden(false);
		if (!SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "GoodBoy", console_errors.c_str(),
			gfx_render_ctx ? gfx_render_ctx->window : nullptr))
			host_console::show_error_dialog(console_errors.c_str());
		cursor_activity = true;
		if (core_quitting()) return SDL_APP_SUCCESS;
	}
	latest = session.status();
	sync_rom_preferences();
	const auto desired_camera_rom = latest.loaded && latest.camera ? latest.persistence_path : std::string{};
	if (camera_rom != desired_camera_rom)
	{
		camera_ui.reset();
		camera_rom = desired_camera_rom;
	}
	camera_ui.tick();
	camera_album_ui.observe(latest);
	if (const auto error = camera_album_ui.finish_export(); !error.empty()) append_file_error(ui_file_errors, error);
	toasts.expire(SDL_GetTicks());
	toast_observer.update(latest, toasts, SDL_GetTicks());
	finish_screenshot();
	finish_print_export();
	std::vector<queued_event> queued;
	{
		std::lock_guard<std::mutex> lock(event_mutex);
		queued.swap(deferred_events);
	}
	for (auto& item : queued)
	{
		if (item.event.type == SDL_EVENT_TEXT_INPUT) item.event.text.text = item.text.c_str();
		if (item.event.type == SDL_EVENT_TEXT_EDITING) item.event.edit.text = item.text.c_str();
		if (item.event.type == SDL_EVENT_DROP_FILE) item.event.drop.data = item.text.c_str();
		SDL_AppEvent(nullptr, &item.event);
	}
	const bool new_generation = latest.generation != presented_generation;
	if (new_generation)
	{
		presented_generation = latest.generation;
		lcd_ready = false;
		core_prepare_cartridge_input(latest.loaded && latest.mbc7);
		if (latest.loaded)
		{
			// Do not make a recent-ROM click silently launch the unpatched game.
			if (latest.patch_path.empty()) remember_rom(latest.path);
			std::string title = "GoodBoy - " + host_path_to_utf8(host_path_from_utf8(latest.path).filename());
			if (!latest.patch_path.empty()) title += " [" + host_path_to_utf8(host_path_from_utf8(latest.patch_path).filename()) + "]";
			SDL_SetWindowTitle(gfx_render_ctx->window, title.c_str());
		}
		else SDL_SetWindowTitle(gfx_render_ctx->window, "GoodBoy");
	}
	if (previous_paused && !latest.paused && latest.loaded)
		core_prepare_cartridge_input(latest.mbc7); // resnapshot held gamepad controls
	previous_paused = latest.paused;
	if (!latest.busy)
	{
		if (!latest.error.empty() && latest.error != shown_worker_error) ui_error = latest.error;
		shown_worker_error = latest.error;
	}
	check_dialog();
	rom_library.tick();
	movie_inspector.tick();
	const auto file_errors = session.take_file_errors();
	if (!file_errors.empty()) append_file_error(ui_file_errors, file_errors);
	read_window_size();
	const bool updated = core_frontend_present(new_generation || redraw_lcd);
	lcd_ready |= updated;
	if (updated) redraw_lcd = false;

	if (gpu.active()) ImGui_ImplSDLGPU3_NewFrame();
	else
		ImGui_ImplSDLRenderer3_NewFrame();
	ImGui_ImplSDL3_NewFrame();
	ImGui::NewFrame();
	const auto visible = chrome_visibility();
	if (visible.menu) menu();
	// A menu action can open a modal during this very frame.
	draw_lcd_and_status(visible.status || !auto_hide_bars || keep_chrome_visible());
	draw_toasts();
	dialogs();
	const bool controls = debug_controls_allowed();
	state_slot_manager.draw(latest, controls, state_slot, session, output_settings.palette, select_state_slot, request_state, request_state_transfer);
	const bool library_editable = !dialog_open && !settings_ui.active() && !about_ui.active() &&
		!request_endpoint && ui_error.empty() && ui_file_errors.empty();
	const auto library_action = rom_library.draw(library_editable, library_editable && can_replace_rom());
	if (library_action.choose_folder && library_editable)
	{
		note_cursor_activity();
		library_folder_dialog = dialog_open = true;
		core_frontend_input_release();
		SDL_ShowOpenFolderDialog(rom_selected, nullptr, gfx_render_ctx->window, nullptr, false);
	}
	if (library_action.remove_folder && library_editable)
	{
		frontend_preferences::changes change;
		change.library_remove_folder = library_action.remove_folder;
		std::string error;
		if (!persist(change, error)) ui_error = std::move(error);
	}
	if (library_action.load_path && library_editable && can_replace_rom())
	{
		if (send(frontend_action::load, *library_action.load_path)) rom_library.close();
		else ui_error = "ROM loading is not available in the current session.";
	}

	if (library_action.backup_path && library_editable && !latest.busy)
	{
		battery_ui.open(*library_action.backup_path);
		rom_library.close();
	}
	const bool battery_controls = !dialog_open && !settings_ui.active() && !about_ui.active() &&
		!request_endpoint && ui_error.empty() && ui_file_errors.empty();
	const auto battery_choice = battery_ui.draw(latest, session, battery_controls, recent_roms);
	if (battery_choice != frontend_battery_backup::choice::none && battery_controls &&
		!latest.busy && frontend_can_manage_battery(latest))
	{
		note_cursor_activity();
		battery_dialog = battery_choice;
		dialog_open = true;
		core_frontend_input_release();
		const bool rom = battery_choice == frontend_battery_backup::choice::rom;
		SDL_ShowOpenFileDialog(rom_selected, nullptr, gfx_render_ctx->window, rom ? filters : battery_choice == frontend_battery_backup::choice::patch ? patch_filters : battery_filters,
			rom ? int(sizeof(filters)/sizeof(filters[0])) : battery_choice == frontend_battery_backup::choice::patch ? 1 : int(sizeof(battery_filters)/sizeof(battery_filters[0])),
			nullptr, false);
	}

	const bool movie_recording = latest.movie.state == input_movie::mode::recording;
	if (movie_inspector.draw(battery_controls, movie_recording) && battery_controls && !dialog_open && !movie_recording)
	{
		note_cursor_activity();
		movie_inspect_dialog = dialog_open = true;
		SDL_ShowOpenFileDialog(rom_selected, nullptr, gfx_render_ctx->window, movie_filters, 1, nullptr, false);
	}

	bool choose_camera_file = false;
	camera_ui.draw(controls, latest.loaded && latest.camera && !latest.busy, choose_camera_file);
	bool choose_camera_save = false, read_camera_album = false;
	camera_album_ui.draw(latest, controls && !choose_camera_file, choose_camera_save, read_camera_album);
	if (read_camera_album && session.submit({frontend_action::camera_album_snapshot}))
		latest.busy = true; // do not release guest input or change playback
	if (choose_camera_save && !dialog_open && !choose_camera_file)
	{
		camera_save_dialog = dialog_open = true;
		SDL_ShowOpenFileDialog(rom_selected, nullptr, gfx_render_ctx->window,
			camera_save_filters, int(sizeof(camera_save_filters) / sizeof(camera_save_filters[0])), nullptr, false);
	}
	cheat_ui.draw(latest, controls && !dialog_open, session);
	if (choose_camera_file && !dialog_open)
	{
		camera_dialog = dialog_open = true;
		core_frontend_input_release();
		SDL_ShowOpenFileDialog(rom_selected, nullptr, gfx_render_ctx->window,
			camera_filters, int(sizeof(camera_filters) / sizeof(camera_filters[0])), nullptr, false);
	}
	cpu_debugger.prepare_imgui(latest, controls, session);
	memory_viewer.prepare_imgui(latest, controls, session);
	serial_monitor.prepare_imgui(session, controls);
	link_diagnostics_window.prepare_imgui(latest);
	printer_window.prepare_imgui(latest, printer_write.valid(), controls, session,
		[](std::shared_ptr<const gb_printer_page> page) { request_print_export(std::move(page)); });
	if (gpu.active())
	{
		// Execute native widgets in the shared ImGui context. Closed viewers
		// omit their image from the draw list before releasing its texture.
		for (const auto id : gfx_draw_gpu_viewers(controls)) close_auxiliary_window(id);
		if (core_handle_imgui_debug_actions()) session.notify_host_change();
	}
	update_cursor_visibility();
	ImGui::Render();
	const ImGuiIO& io = ImGui::GetIO();
	if (gpu.active())
	{
		if (!gpu.present(ImGui::GetDrawData()))
		{
			errorprintf("SDL_GPU presentation failed: %s\nRestart with --sdl-renderer to use the compatibility renderer.", gpu.error().c_str());
			return SDL_APP_FAILURE;
		}
		// SDL may pump events while creating/destroying windows. Defer those
		// events until the complete platform-window update has returned.
		frame_guard updating(viewport_update);
		// The modal may be dragged in or out of the main viewport.
		// Release the old native child relationship before ImGui merges it.
		gpu.prepare_preferences_modal(settings_ui.viewport_id());
		ImGui::UpdatePlatformWindows();
		gfx_sync_gpu_viewers();
		gpu.set_viewport_icons();
		gpu.sync_preferences_modal(settings_ui.viewport_id());
		ImGui::RenderPlatformWindowsDefault();
	}
	else
	{
		SDL_Renderer* renderer = gfx_render_ctx->renderer;
		SDL_SetRenderScale(renderer, io.DisplayFramebufferScale.x, io.DisplayFramebufferScale.y);
		SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
		SDL_RenderClear(renderer);
		ImGui_ImplSDLRenderer3_RenderDrawData(ImGui::GetDrawData(), renderer);
		SDL_RenderPresent(renderer);
		gfx_draw_compat_viewers(controls);
		if (core_handle_imgui_debug_actions()) session.notify_host_change();
		// Raw SDL drawing is retained only if a local ImGui backend failed.
		cpu_debugger.present(latest, debug_controls_allowed());
		memory_viewer.present(latest, debug_controls_allowed());
		printer_window.present(latest, printer_write.valid());
	}
	if (io.WantCaptureKeyboard && !keyboard_captured) core_frontend_input_release();
	keyboard_captured = io.WantCaptureKeyboard;
	return core_quitting() ? SDL_APP_SUCCESS : SDL_APP_CONTINUE;
}

SDL_AppResult SDLCALL SDL_AppEvent(void*, SDL_Event* event)
{
	if (event->type == SDL_EVENT_QUIT)
	{
		core_request_quit();
		return SDL_APP_CONTINUE;
	}
	if (verification_launch) return SDL_APP_CONTINUE;
	if (!SDL_IsMainThread()
		|| viewport_update || gfx_compat_viewer_busy()
	)
	{
		queued_event copy{*event, {}};
		if (event->type == SDL_EVENT_TEXT_INPUT && event->text.text)
			copy.text = event->text.text;
		else if (event->type == SDL_EVENT_TEXT_EDITING && event->edit.text)
			copy.text = event->edit.text;
		else if (event->type == SDL_EVENT_DROP_FILE)
		{
			// SDL3 owns drop data. Copy it before the callback returns;
			// the replayed event points into the queue's owned string.
			if (event->drop.data) copy.text = event->drop.data;
			copy.event.drop.data = nullptr;
			copy.event.drop.source = nullptr;
		}
		std::lock_guard<std::mutex> lock(event_mutex);
		deferred_events.push_back(std::move(copy));
		return SDL_APP_CONTINUE;
	}
	if (event->type == SDL_EVENT_CAMERA_DEVICE_REMOVED)
	{
		camera_ui.device_removed(event->cdevice.which);
		return SDL_APP_CONTINUE;
	}
	// A diagnostic window is not the application window. Its close button
	// only stops that viewer. Guest input is confined to the main window;
	// global events (such as gamepads) retain their normal routing.
	const SDL_WindowID main_id = gfx_render_ctx ? SDL_GetWindowID(gfx_render_ctx->window) : 0;
	if (event->type == SDL_EVENT_WINDOW_MOVED) gfx_debug_window_moved(event->window.windowID);
	if (settings_ready && main_id && event->type >= SDL_EVENT_WINDOW_FIRST &&
		event->type <= SDL_EVENT_WINDOW_LAST && event->window.windowID == main_id)
	{
		switch (event->type)
		{
		case SDL_EVENT_WINDOW_MOVED:
		case SDL_EVENT_WINDOW_RESIZED:
		case SDL_EVENT_WINDOW_MAXIMIZED:
		case SDL_EVENT_WINDOW_RESTORED:
		case SDL_EVENT_WINDOW_ENTER_FULLSCREEN:
		case SDL_EVENT_WINDOW_LEAVE_FULLSCREEN:
			read_window_size();
			read_main_window_placement();
			break;
		default:
			break;
		}
	}
	if (handle_rom_drop(*event, main_id)) return SDL_APP_CONTINUE;
	if (event->type == SDL_EVENT_WINDOW_CLOSE_REQUESTED)
	{
		const auto id = event->window.windowID;
		if (gpu.active() && settings_ui.active() && id != gpu.preferences_window_id() &&
			(id == main_id || gfx_is_gpu_viewer_window(id)))
		{
			gpu.refocus_preferences(id);
			return SDL_APP_CONTINUE;
		}
		if (main_id && id == main_id)
			core_request_quit();
		else if (!close_auxiliary_window(id))
		{
			if (gpu.owns(id)) ImGui_ImplSDL3_ProcessEvent(event);
		}
		return SDL_APP_CONTINUE;
	}
	SDL_WindowID event_id = 0;
	if (event->type >= SDL_EVENT_WINDOW_FIRST && event->type <= SDL_EVENT_WINDOW_LAST)
		event_id = event->window.windowID;
	else
	{
		switch (event->type)
		{
		case SDL_EVENT_KEY_DOWN:
		case SDL_EVENT_KEY_UP: event_id = event->key.windowID; break;
		case SDL_EVENT_TEXT_INPUT: event_id = event->text.windowID; break;
		case SDL_EVENT_TEXT_EDITING: event_id = event->edit.windowID; break;
		case SDL_EVENT_MOUSE_MOTION: event_id = event->motion.windowID; break;
		case SDL_EVENT_MOUSE_BUTTON_DOWN:
		case SDL_EVENT_MOUSE_BUTTON_UP: event_id = event->button.windowID; break;
		case SDL_EVENT_MOUSE_WHEEL: event_id = event->wheel.windowID; break;
		default: break;
		}
	}
	const bool gpu_diagnostic = gfx_is_gpu_viewer_window(event_id);
	if (gpu.active() && settings_ui.active() && event_id && event_id != gpu.preferences_window_id() &&
		((event_id == main_id && detached_preferences()) || gpu_diagnostic))
	{
		if ((event->type == SDL_EVENT_WINDOW_FOCUS_GAINED || event->type == SDL_EVENT_MOUSE_BUTTON_DOWN) &&
			!ImGui::IsAnyMouseDown())
			gpu.refocus_preferences(event_id);
		// Still process native window bookkeeping and release text input
		// on focus loss; never allow a viewer action under Preferences.
		if (event->type >= SDL_EVENT_WINDOW_FIRST && event->type <= SDL_EVENT_WINDOW_LAST)
		{
			if (event_id != main_id) ImGui_ImplSDL3_ProcessEvent(event);
			if (event->type == SDL_EVENT_WINDOW_FOCUS_LOST && gpu_diagnostic)
			{
				if (cpu_debugger.owns(event_id)) cpu_debugger.event(*event, latest, false, session);
				else if (memory_viewer.owns(event_id)) memory_viewer.event(*event, latest, false, session);
			}
			if (event_id != main_id) return SDL_APP_CONTINUE;
		}
		else
		{
			// Keep ImGui's drag tracking and releases alive when a modal
			// crosses a viewport boundary. No guest/viewer actions here.
			if (event->type == SDL_EVENT_MOUSE_MOTION || event->type == SDL_EVENT_KEY_UP ||
				event->type == SDL_EVENT_MOUSE_BUTTON_UP)
				ImGui_ImplSDL3_ProcessEvent(event);
			if (event->type == SDL_EVENT_KEY_UP) hotkey_router.cancel(true);
			return SDL_APP_CONTINUE;
		}
	}
	if (event_id && event_id != main_id)
	{
		if (gpu_diagnostic)
		{
			// All controls and text entry now belong to ImGui. Never also
			// send these events to the old SDL hit-testing controllers.
			if (event->type == SDL_EVENT_MOUSE_MOTION || event->type == SDL_EVENT_MOUSE_BUTTON_DOWN ||
				event->type == SDL_EVENT_MOUSE_WHEEL || event->type == SDL_EVENT_WINDOW_MOUSE_ENTER ||
				event->type == SDL_EVENT_WINDOW_FOCUS_GAINED) note_cursor_activity();
			ImGui_ImplSDL3_ProcessEvent(event);
			return SDL_APP_CONTINUE;
		}
		else if (gpu.owns(event_id))
		{
			if (event->type == SDL_EVENT_MOUSE_MOTION || event->type == SDL_EVENT_MOUSE_BUTTON_DOWN ||
				event->type == SDL_EVENT_WINDOW_MOUSE_ENTER || event->type == SDL_EVENT_WINDOW_FOCUS_GAINED)
				note_cursor_activity();
			if (settings_ui.active() && settings_ui.event(*event, input_editable())) return SDL_APP_CONTINUE;
			ImGui_ImplSDL3_ProcessEvent(event);
			return SDL_APP_CONTINUE;
		}
		if (gfx_process_compat_viewer_event(event_id, *event))
		{
			if (event->type == SDL_EVENT_MOUSE_MOTION || event->type == SDL_EVENT_MOUSE_BUTTON_DOWN ||
				event->type == SDL_EVENT_MOUSE_WHEEL || event->type == SDL_EVENT_WINDOW_MOUSE_ENTER ||
				event->type == SDL_EVENT_WINDOW_FOCUS_GAINED) note_cursor_activity();
			return SDL_APP_CONTINUE;
		}
		if (printer_window.owns(event_id))
		{
			if (event->type == SDL_EVENT_MOUSE_MOTION || event->type == SDL_EVENT_MOUSE_BUTTON_DOWN ||
				event->type == SDL_EVENT_WINDOW_MOUSE_ENTER || event->type == SDL_EVENT_WINDOW_FOCUS_GAINED)
				note_cursor_activity();
			request_print_export(printer_window.event(*event, latest, printer_write.valid(), session));
			return SDL_APP_CONTINUE;
		}
		if (cpu_debugger.owns(event_id) || memory_viewer.owns(event_id))
		{
			if (event->type == SDL_EVENT_MOUSE_MOTION || event->type == SDL_EVENT_MOUSE_BUTTON_DOWN ||
				event->type == SDL_EVENT_WINDOW_MOUSE_ENTER || event->type == SDL_EVENT_WINDOW_FOCUS_GAINED)
				note_cursor_activity();
			if (cpu_debugger.owns(event_id))
				cpu_debugger.event(*event, latest, debug_controls_allowed(), session);
			else
				memory_viewer.event(*event, latest, debug_controls_allowed(), session);
			return SDL_APP_CONTINUE;
		}
		if (event->type == SDL_EVENT_WINDOW_EXPOSED)
			core_handle_event(*event);
		else if (core_handle_debug_window_event(*event))
			session.notify_host_change();
		return SDL_APP_CONTINUE;
	}
	// Restore immediately on the main thread, including mouse button/
	// wheel activity and loss of focus even when no motion was reported.
	switch (event->type)
	{
	case SDL_EVENT_MOUSE_MOTION:
	case SDL_EVENT_MOUSE_BUTTON_DOWN:
	case SDL_EVENT_MOUSE_BUTTON_UP:
	case SDL_EVENT_MOUSE_WHEEL:
	case SDL_EVENT_WINDOW_MOUSE_ENTER:
	case SDL_EVENT_WINDOW_MOUSE_LEAVE:
	case SDL_EVENT_WINDOW_FOCUS_GAINED:
	case SDL_EVENT_WINDOW_FOCUS_LOST:
	case SDL_EVENT_WINDOW_ENTER_FULLSCREEN:
	case SDL_EVENT_WINDOW_LEAVE_FULLSCREEN:
		note_cursor_activity();
		break;
	default:
		break;
	}
	if (event->type == SDL_EVENT_WINDOW_FOCUS_LOST)
	{
		stop_fast_forward();
		stop_rewind();
		hotkey_router.cancel(true);
		core_frontend_input_release();
	}
	const bool has_context = ImGui::GetCurrentContext() != nullptr;
	const bool shortcuts = !dialog_open && !settings_ui.active() && !about_ui.active() && !request_endpoint &&
		ui_error.empty() && ui_file_errors.empty() &&
		!(has_context && (ImGui::GetIO().WantTextInput || chrome_popup_open()));
	const bool keyboard_shortcuts = shortcuts && !(has_context && ImGui::GetIO().WantCaptureKeyboard);
	const bool pad_shortcuts = shortcuts && (!gfx_render_ctx || SDL_GetKeyboardFocus() == gfx_render_ctx->window);
	// Observe releases even during modal capture, focus loss and remaps.
	const bool consumed = hotkey_router.event(*event, keyboard_shortcuts, pad_shortcuts, eligible_hotkey, dispatch_hotkey);
	// Gamepad captures remain global. Keyboard captures use the primary
	// window for an in-window modal, or its detached viewport otherwise.
	if (settings_ui.active() && (!detached_preferences() || !event_id) &&
		settings_ui.event(*event, input_editable())) return SDL_APP_CONTINUE;
	if (imgui_platform) ImGui_ImplSDL3_ProcessEvent(event);
	if (consumed) return SDL_APP_CONTINUE;
	const bool gameplay = latest.loaded && !latest.paused && !latest.busy && !dialog_open && !settings_ui.active();
	switch (event->type)
	{
	case SDL_EVENT_KEY_DOWN:
		if (gameplay && !about_ui.active() && !(ImGui::GetCurrentContext() && ImGui::GetIO().WantCaptureKeyboard))
			core_handle_event(*event);
		break;
	case SDL_EVENT_KEY_UP:
		if (latest.loaded && !settings_ui.active()) core_handle_event(*event);
		break;
	case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
	case SDL_EVENT_GAMEPAD_BUTTON_UP:
	case SDL_EVENT_GAMEPAD_AXIS_MOTION:
		if (gameplay) core_handle_event(*event);
		break;
	default:
		core_handle_event(*event);
		break;
	}
	return SDL_APP_CONTINUE;
}

void SDLCALL SDL_AppQuit(void*, SDL_AppResult result)
{
	if (verification_launch) { SDL_Quit(); return; }
	gpu_shutdown_started = true;
	set_cursor_hidden(false);
	{
		frame_guard updating(viewport_update);
		if (gpu.active()) gpu.clear_preferences_modal();
		core_set_ppu_debug_visible(false);
		core_set_apu_debug_visible(false);
	}
	gfx_enable_compat_viewers(false);
	cpu_debugger.set_visible(false, session);
	memory_viewer.set_visible(false, session);
	printer_window.set_visible(false);
	serial_monitor.set_visible(false);
	link_diagnostics_window.set_visible(false);
	camera_ui.reset();
	rom_library.close();
	session.stop();
	rom_library.shutdown();
	movie_inspector.tick(true);
	finish_screenshot(true); // complete a pending host write before exit
	finish_print_export(true);
	if (const auto error = camera_album_ui.finish_export(true); !error.empty()) append_file_error(ui_file_errors, error);
	const auto file_errors = session.take_file_errors();
	if (!file_errors.empty()) append_file_error(ui_file_errors, file_errors);
	if (settings_ready)
	{
		read_window_size();
		read_main_window_placement();
		frontend_preferences::changes change;
		if (main_window_position != saved_main_position) change.main_position = main_window_position;
		if (main_window_maximized != saved_main_maximized) change.main_maximized = main_window_maximized;
		const auto positions = gfx_get_debug_positions();
		for (size_t i = 0; i < positions.size(); ++i)
			if (positions[i] != saved_debug_positions[i]) change.debug_positions[i] = positions[i];
		const bool positions_changed = std::any_of(change.debug_positions.begin(), change.debug_positions.end(),
			[](const auto& position) { return position.has_value(); });
		capture_global_presentation();
		if (global_window != saved_window || global_output() != saved_output ||
			auto_hide_bars != saved_auto_hide_bars || positions_changed ||
			change.main_position.has_value() || change.main_maximized.has_value())
		{
			if (global_window != saved_window) change.window = global_window;
			if (global_output() != saved_output) change.output = global_output();
			if (auto_hide_bars != saved_auto_hide_bars) change.auto_hide_bars = auto_hide_bars;
			std::string error;
			if (!persist(change, error)) append_file_error(ui_file_errors, error);
		}
	}
	const auto console_errors = host_console::take_errors();
	if (!console_errors.empty()) append_file_error(ui_file_errors, console_errors);
	// The worker has joined, so final SRAM/RTC errors are now available.
	// The frame loop is over: show a native modal before destroying SDL.
	if (!ui_file_errors.empty())
	{
		if (!SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "GoodBoy", ui_file_errors.c_str(),
			gfx_render_ctx ? gfx_render_ctx->window : nullptr))
			host_console::show_error_dialog(ui_file_errors.c_str());
		ui_file_errors.clear();
	}
	if (gpu.active())
	{
		ppu_set_host_upload(nullptr);
		frame_guard updating(viewport_update);
		gpu.shutdown(); // destroy viewport windows before the main SDL window
		imgui_renderer = imgui_platform = false;
	}
	if (imgui_renderer) ImGui_ImplSDLRenderer3_Shutdown();
	if (imgui_platform) ImGui_ImplSDL3_Shutdown();
	if (ImGui::GetCurrentContext()) ImGui::DestroyContext();
	if (host_started) core_release_host();
	host_console::finish(result == SDL_APP_FAILURE, options::help_requested());
}
