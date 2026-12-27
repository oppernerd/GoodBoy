#define SDL_MAIN_USE_CALLBACKS 1
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#include <imgui.h>
#include <imgui_impl_sdl3.h>
#include <imgui_impl_sdlrenderer3.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "emulator_core.h"
#include "frontend_session.h"
#include "options.h"
#include "ppu.h"
#include "host_path.h"

namespace
{
	frontend_session session;
	bool host_started = false, imgui_platform = false, imgui_renderer = false;
	hardware_request selected_model = hardware_request::automatic;
	compatibility_request selected_compat = compatibility_request::automatic;
	frontend_status latest;
	uint64_t presented_generation = UINT64_MAX;
	bool lcd_ready = false, previous_paused = false, keyboard_captured = false;
	std::vector<std::string> recent_roms;
	std::string ui_error;
	std::string shown_worker_error;
	// SDL_AppEvent can be invoked by a non-main thread that pushes an
	// event. Only the main thread may touch ImGui or window state.
	struct queued_event { SDL_Event event; std::string text; };
	std::mutex event_mutex;
	std::vector<queued_event> deferred_events;
	std::mutex dialog_mutex;
	enum class selection { pending, selected, cancelled, failed };
	selection dialog_result = selection::pending;
	bool dialog_open = false;
	std::string dialog_path, dialog_error;
	constexpr SDL_DialogFileFilter filters[] = {
		{"Game Boy ROMs", "gb;gbc"}, {"All files", "*"}
	};
	char endpoint[96] = "127.0.0.1:8765";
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

	void open_rom()
	{
		if (dialog_open || latest.busy) return;
		dialog_open = true;
		core_frontend_input_release();
		SDL_ShowOpenFileDialog(rom_selected, nullptr, gfx_render_ctx->window,
			filters, int(sizeof(filters)/sizeof(filters[0])), nullptr, false);
	}

	void send(frontend_action action, std::string value = {})
	{
		if (session.submit({action, std::move(value), selected_model, selected_compat}))
		{
			latest.busy = true;
			shown_worker_error.clear();
			core_frontend_input_release();
		}
	}

	bool link_idle() { return latest.link.state == link_bgb_state::disconnected; }

	void toggle_pause()
	{
		if (latest.loaded && !latest.busy && link_idle())
			send(latest.paused ? frontend_action::resume : frontend_action::pause);
	}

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
		if (result == selection::selected) send(frontend_action::load, std::move(path));
		if (result == selection::failed) ui_error = "ROM selection failed: " + error;
	}

	const char* link_label()
	{
		switch (latest.link.state)
		{
		case link_bgb_state::listening: return "Listening";
		case link_bgb_state::connecting: return latest.link.reconnecting ? "Reconnecting" : "Connecting";
		case link_bgb_state::handshaking: return "Handshaking";
		case link_bgb_state::connected: return latest.link.peer_paused ? "Peer paused" : "Connected";
		default: return "Offline";
		}
	}

	void menu()
	{
		const bool free = !latest.busy && !dialog_open;
		if (!ImGui::BeginMainMenuBar()) return;
		if (ImGui::BeginMenu("File"))
		{
			if (ImGui::MenuItem("Open ROM...", "Ctrl+O", false, free)) open_rom();
			if (ImGui::BeginMenu("Recent ROMs", free && !recent_roms.empty()))
			{
				for (const auto& path : recent_roms)
					if (ImGui::MenuItem(path.c_str())) send(frontend_action::load, path);
				ImGui::EndMenu();
			}
			if (ImGui::MenuItem("Close ROM", nullptr, false, free && latest.loaded)) send(frontend_action::close);
			ImGui::Separator();
			if (ImGui::MenuItem("Exit")) core_request_quit();
			ImGui::EndMenu();
		}
		if (ImGui::BeginMenu("Emulation"))
		{
			if (ImGui::MenuItem(latest.paused ? "Resume" : "Pause", "F5", false,
				free && latest.loaded && link_idle())) toggle_pause();
			if (ImGui::MenuItem("Reset / power cycle", "F8", false, free && latest.loaded))
				send(frontend_action::reset);
			ImGui::Separator();
			if (ImGui::BeginMenu("Hardware for next load/reset", free))
			{
				constexpr hardware_request models[] = {
					hardware_request::automatic, hardware_request::dmg_0, hardware_request::dmg_a,
					hardware_request::dmg_b, hardware_request::dmg_c, hardware_request::cgb_0,
					hardware_request::cgb_a, hardware_request::cgb_b, hardware_request::cgb_c,
					hardware_request::cgb_d, hardware_request::cgb_e
				};
				const char* names[] = {"Automatic", "DMG-0", "DMG-A", "DMG-B", "DMG-C",
					"CGB-0", "CGB-A", "CGB-B", "CGB-C", "CGB-D", "CGB-E"};
				for (unsigned i = 0; i < sizeof(models)/sizeof(models[0]); ++i)
					if (ImGui::MenuItem(names[i], nullptr, selected_model == models[i]))
					{
						selected_model = models[i];
						if (!valid_hardware_request(selected_model, selected_compat))
							selected_compat = compatibility_request::automatic;
					}
				ImGui::EndMenu();
			}
			if (ImGui::BeginMenu("Compatibility for next load/reset", free))
			{
				constexpr compatibility_request values[] = { compatibility_request::automatic,
					compatibility_request::force, compatibility_request::dmg };
				const char* names[] = {"Automatic", "Force CGB compatibility", "Force DMG identity"};
				for (unsigned i = 0; i < 3; ++i)
					if (ImGui::MenuItem(names[i], nullptr, selected_compat == values[i],
						valid_hardware_request(selected_model, values[i]))) selected_compat = values[i];
				ImGui::EndMenu();
			}
			ImGui::EndMenu();
		}
		if (ImGui::BeginMenu("Link"))
		{
			const bool ready = free && latest.loaded && !latest.paused;
			if (ImGui::MenuItem("Listen...", nullptr, false, ready && link_idle()))
			{
				endpoint_action = frontend_action::listen;
				request_endpoint = true;
			}
			if (ImGui::MenuItem("Connect...", nullptr, false, ready && link_idle()))
			{
				endpoint_action = frontend_action::connect;
				request_endpoint = true;
			}
			if (ImGui::MenuItem("Disconnect", nullptr, false, ready && !link_idle()))
				send(frontend_action::disconnect);
			if (ImGui::MenuItem("Cancel listen", nullptr, false, ready && latest.link.listener))
				send(frontend_action::cancel_listen);
			if (ImGui::MenuItem("Cancel reconnect", nullptr, false, ready && latest.link.reconnecting))
				send(frontend_action::disconnect);
			ImGui::EndMenu();
		}
		if (ImGui::BeginMenu("View"))
		{
			for (int scale = 2; scale <= 6; ++scale)
			{
				char label[20];
				std::snprintf(label, sizeof(label), "%dx LCD size", scale);
				if (ImGui::MenuItem(label))
					SDL_SetWindowSize(gfx_render_ctx->window,
						(std::max)(480, int(LCD_PIXELS_WIDTH)*scale),
						int(LCD_PIXELS_HEIGHT)*scale + int(2*ImGui::GetFrameHeight()+8));
			}
			ImGui::EndMenu();
		}
		ImGui::EndMainMenuBar();
	}

	void dialogs()
	{
		if (request_endpoint)
		{
			ImGui::OpenPopup("BGB link");
			request_endpoint = false;
		}
		if (ImGui::BeginPopupModal("BGB link", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
		{
			ImGui::TextUnformatted(endpoint_action == frontend_action::listen ? "Listen on IPv4 address and port" : "Connect to IPv4 address and port");
			ImGui::SetNextItemWidth(280);
			ImGui::InputText("##endpoint", endpoint, sizeof(endpoint));
			const bool submit = ImGui::Button(endpoint_action == frontend_action::listen ? "Listen" : "Connect", ImVec2(110, 0));
			ImGui::SameLine();
			const bool cancel = ImGui::Button("Cancel", ImVec2(90, 0));
			if (submit)
			{
				options::endpoint parsed;
				if (options::parse_endpoint(endpoint, parsed))
				{
					send(endpoint_action, endpoint);
					ImGui::CloseCurrentPopup();
				}
				else ui_error = "Use a numeric IPv4 address and port, e.g. 127.0.0.1:8765.";
			}
			if (cancel) ImGui::CloseCurrentPopup();
			ImGui::EndPopup();
		}
		if (!ui_error.empty()) ImGui::OpenPopup("GoodBoy message");
		if (ImGui::BeginPopupModal("GoodBoy message", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
		{
			ImGui::PushTextWrapPos(420);
			ImGui::TextUnformatted(ui_error.c_str());
			ImGui::PopTextWrapPos();
			if (ui_error.empty() || ImGui::Button("OK", ImVec2(90,0)))
			{
				ui_error.clear();
				ImGui::CloseCurrentPopup();
			}
			ImGui::EndPopup();
		}
	}

	void draw_lcd_and_status()
	{
		const ImGuiViewport* viewport = ImGui::GetMainViewport();
		const float bar = ImGui::GetFrameHeight() + 4.0f;
		const float top = viewport->Pos.y + ImGui::GetFrameHeight();
		const float bottom = viewport->Pos.y + viewport->Size.y - bar;
		const float avail_h = (std::max)(1.0f, bottom-top);
		const float fit = (std::min)(viewport->Size.x/LCD_PIXELS_WIDTH, avail_h/LCD_PIXELS_HEIGHT);
		const float scale = fit >= 1.0f ? std::floor(fit) : fit;
		const ImVec2 size(LCD_PIXELS_WIDTH*scale, LCD_PIXELS_HEIGHT*scale);
		const ImVec2 pos(std::floor(viewport->Pos.x + (viewport->Size.x-size.x)*0.5f),
			std::floor(top + (avail_h-size.y)*0.5f));
		if (latest.loaded && lcd_ready)
			ImGui::GetBackgroundDrawList()->AddImage((ImTextureID)(intptr_t)gfx_render_ctx->texture,
				pos, ImVec2(pos.x+size.x, pos.y+size.y));
		else if (!latest.loaded)
		{
			ImGui::SetNextWindowPos(ImVec2(viewport->Pos.x + viewport->Size.x*0.5f, top+avail_h*0.5f),
				ImGuiCond_Always, ImVec2(0.5f, 0.5f));
			ImGui::SetNextWindowSize(ImVec2(240, 82));
			ImGui::Begin("##empty", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
				ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBackground);
			ImGui::SetCursorPosX((240-ImGui::CalcTextSize("No ROM loaded").x)*0.5f);
			ImGui::TextUnformatted("No ROM loaded");
			ImGui::SetCursorPosX(37);
			ImGui::BeginDisabled(latest.busy || dialog_open);
			if (ImGui::Button("Open ROM...", ImVec2(166, 30))) open_rom();
			ImGui::EndDisabled();
			ImGui::End();
		}

		// Status bar is a host snapshot, not an unsynchronized guest read.
		ImGui::SetNextWindowPos(ImVec2(viewport->Pos.x, bottom));
		ImGui::SetNextWindowSize(ImVec2(viewport->Size.x, bar));
		ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(9,4));
		ImGui::Begin("##status", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
			ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing |
			ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoBringToFrontOnFocus);
		char state[128];
		if (!latest.loaded) std::snprintf(state, sizeof(state), "No cartridge");
		else std::snprintf(state, sizeof(state), "%s%s  |  %s%s",
			hardware_model_name(latest.model), hardware_is_cgb(latest.model) ?
				(latest.native_cgb ? " native" : " compat") : "",
			latest.paused ? "Paused" : latest.busy ? "Working..." : "Running",
			latest.native_cgb ? (latest.double_speed ? " (2x)" : " (1x)") : "");
		ImGui::TextUnformatted(state);
		char network[160];
		if (latest.link.have_reply_latency)
			std::snprintf(network, sizeof(network), "Link: %s  |  Reply %.1f ms", link_label(), latest.link.reply_latency_ms);
		else std::snprintf(network, sizeof(network), latest.link.state == link_bgb_state::connected ? "Link: %s  |  Reply --" : "Link: %s", link_label());
		const float right = ImGui::GetWindowWidth() - ImGui::CalcTextSize(network).x - 9;
		if (right > ImGui::GetCursorStartPos().x + ImGui::CalcTextSize(state).x + 14)
		{
			ImGui::SameLine(right);
			ImGui::TextUnformatted(network);
			if (latest.link.have_reply_latency && ImGui::IsItemHovered())
				ImGui::SetTooltip("Last serial master request to reply; includes peer processing and transport.");
		}
		ImGui::End();
		ImGui::PopStyleVar();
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
		imgui_platform = ImGui_ImplSDL3_InitForSDLRenderer(gfx_render_ctx->window, gfx_render_ctx->renderer);
		if (!imgui_platform) return false;
		imgui_renderer = ImGui_ImplSDLRenderer3_Init(gfx_render_ctx->renderer);
		return imgui_renderer;
	}
}

SDL_AppResult SDLCALL SDL_AppInit(void**, int argc, char** argv)
{
	std::string error;
	if (!options::parse(argc, argv, error))
	{
		std::fprintf(stderr, "%s\n", error.c_str());
		options::print_help();
		return SDL_APP_FAILURE;
	}
	if (options::help_requested())
	{
		options::print_help();
		return SDL_APP_SUCCESS;
	}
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
	SDL_SetWindowResizable(gfx_render_ctx->window, true);
	SDL_SetWindowMinimumSize(gfx_render_ctx->window, 480, 360);
	SDL_SetWindowSize(gfx_render_ctx->window, LCD_PIXELS_WIDTH*PPU_RENDER_SCALE,
		LCD_PIXELS_HEIGHT*PPU_RENDER_SCALE + 48);
	if (!init_imgui())
	{
		std::fprintf(stderr, "Could not initialize Dear ImGui: %s\n", SDL_GetError());
		return SDL_APP_FAILURE;
	}
	if (!session.start(std::move(initial))) return SDL_APP_FAILURE;
	return SDL_APP_CONTINUE;
}

SDL_AppResult SDLCALL SDL_AppIterate(void*)
{
	if (core_quitting()) return SDL_APP_SUCCESS;
	latest = session.status();
	std::vector<queued_event> queued;
	{
		std::lock_guard<std::mutex> lock(event_mutex);
		queued.swap(deferred_events);
	}
	for (auto& item : queued)
	{
		if (item.event.type == SDL_EVENT_TEXT_INPUT) item.event.text.text = item.text.c_str();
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
			recent_roms.erase(std::remove(recent_roms.begin(), recent_roms.end(), latest.path), recent_roms.end());
			recent_roms.insert(recent_roms.begin(), latest.path);
			if (recent_roms.size() > 8) recent_roms.resize(8);
			const std::string title = "GoodBoy - " + host_path_to_utf8(host_path_from_utf8(latest.path).filename());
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
	lcd_ready |= core_frontend_present(new_generation);

	ImGui_ImplSDLRenderer3_NewFrame();
	ImGui_ImplSDL3_NewFrame();
	ImGui::NewFrame();
	menu();
	draw_lcd_and_status();
	dialogs();
	ImGui::Render();
	SDL_Renderer* renderer = gfx_render_ctx->renderer;
	const ImGuiIO& io = ImGui::GetIO();
	SDL_SetRenderScale(renderer, io.DisplayFramebufferScale.x, io.DisplayFramebufferScale.y);
	SDL_SetRenderDrawColor(renderer, 19, 21, 25, 255);
	SDL_RenderClear(renderer);
	ImGui_ImplSDLRenderer3_RenderDrawData(ImGui::GetDrawData(), renderer);
	SDL_RenderPresent(renderer);
	if (io.WantCaptureKeyboard && !keyboard_captured) core_frontend_input_release();
	keyboard_captured = io.WantCaptureKeyboard;
	return core_quitting() ? SDL_APP_SUCCESS : SDL_APP_CONTINUE;
}

SDL_AppResult SDLCALL SDL_AppEvent(void*, SDL_Event* event)
{
	if (event->type == SDL_EVENT_QUIT || event->type == SDL_EVENT_WINDOW_CLOSE_REQUESTED)
	{
		core_request_quit();
		return SDL_APP_CONTINUE;
	}
	if (!SDL_IsMainThread())
	{
		queued_event copy{*event, {}};
		if (event->type == SDL_EVENT_TEXT_INPUT && event->text.text)
			copy.text = event->text.text;
		std::lock_guard<std::mutex> lock(event_mutex);
		deferred_events.push_back(std::move(copy));
		return SDL_APP_CONTINUE;
	}
	if (imgui_platform) ImGui_ImplSDL3_ProcessEvent(event);
	if (event->type == SDL_EVENT_WINDOW_FOCUS_LOST)
		core_frontend_input_release();

	if (event->type == SDL_EVENT_KEY_DOWN && !event->key.repeat && !dialog_open &&
		!(ImGui::GetCurrentContext() && ImGui::GetIO().WantTextInput))
	{
		if (event->key.scancode == SDL_SCANCODE_O && (event->key.mod & SDL_KMOD_CTRL))
		{
			open_rom();
			return SDL_APP_CONTINUE;
		}
		if (event->key.scancode == SDL_SCANCODE_F5)
		{
			toggle_pause();
			return SDL_APP_CONTINUE;
		}
		if (event->key.scancode == SDL_SCANCODE_F8)
		{
			if (latest.loaded && !latest.busy) send(frontend_action::reset);
			return SDL_APP_CONTINUE;
		}
	}
	const bool gameplay = latest.loaded && !latest.paused && !latest.busy && !dialog_open;
	switch (event->type)
	{
	case SDL_EVENT_KEY_DOWN:
		if (gameplay && !(ImGui::GetCurrentContext() && ImGui::GetIO().WantCaptureKeyboard))
			core_handle_event(*event);
		break;
	case SDL_EVENT_KEY_UP:
		if (latest.loaded) core_handle_event(*event);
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

void SDLCALL SDL_AppQuit(void*, SDL_AppResult)
{
	session.stop();
	if (imgui_renderer) ImGui_ImplSDLRenderer3_Shutdown();
	if (imgui_platform) ImGui_ImplSDL3_Shutdown();
	if (ImGui::GetCurrentContext()) ImGui::DestroyContext();
	if (host_started) core_release_host();
}
