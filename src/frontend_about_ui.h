#pragma once

#include <SDL3/SDL.h>
#include <imgui.h>
#include <algorithm>
#include <string>
#include "goodboy_version.h"
#include "host_window_icon_data.h"

// A read-only host dialog, deliberately independent of the emulation
// worker and Preferences' pause ownership.
class frontend_about_ui
{
	bool request = false, opened = false;
	std::string link_error;

	static void logo()
	{
		// Draw the same 32px pixel artwork used by the application's icon.
		// Merge horizontal runs to avoid one draw call per pixel; there is
		// no texture allocation, renderer lifetime or external file to manage.
		constexpr float scale = 2.f;
		const ImVec2 origin = ImGui::GetCursorScreenPos();
		auto* draw = ImGui::GetWindowDrawList();
		for (int y = 0; y < 32; ++y)
		{
			for (int x = 0; x < 32;)
			{
				const char p = host_window_icon_data::pixels32[y * 32 + x];
				int end = x + 1;
				while (end < 32 && host_window_icon_data::pixels32[y * 32 + end] == p)
					++end;
				const unsigned index = p <= '9' ? p - '0' : p - 'A' + 10;
				const auto& color = host_window_icon_data::palette[index];
				if (color[3])
					draw->AddRectFilled(ImVec2(origin.x + x * scale, origin.y + y * scale),
						ImVec2(origin.x + end * scale, origin.y + (y + 1) * scale),
						IM_COL32(color[0], color[1], color[2], color[3]));
				x = end;
			}
		}
		ImGui::Dummy(ImVec2(32 * scale, 32 * scale));
	}

	void repository_button(const char* label, const char* url)
	{
		if (ImGui::Button(label))
		{
			link_error.clear();
			if (!SDL_OpenURL(url)) link_error = std::string("Could not open the repository: ") + SDL_GetError();
		}
	}

public:
	bool active() const { return request || opened; }

	void open()
	{
		link_error.clear();
		request = opened = true;
	}

	void draw(const char* renderer = nullptr)
	{
		if (request)
		{
			ImGui::OpenPopup("About GoodBoy");
			request = false;
		}
		if (!opened) return;
		const auto* viewport = ImGui::GetMainViewport();
		ImGui::SetNextWindowPos(ImVec2(viewport->Pos.x + viewport->Size.x * .5f,
			viewport->Pos.y + viewport->Size.y * .5f), ImGuiCond_Appearing, ImVec2(.5f, .5f));
		ImGui::SetNextWindowSize(ImVec2((std::min)(460.f, viewport->Size.x - 16.f),
			(std::min)(340.f, viewport->Size.y - 16.f)), ImGuiCond_Appearing);
		if (!ImGui::BeginPopupModal("About GoodBoy", &opened,
			ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoResize)) return;

		// Keep Close visible even at the smallest supported window size.
		if (ImGui::BeginChild("##about-content", ImVec2(0, -ImGui::GetFrameHeightWithSpacing())))
		{
			logo();
			ImGui::SameLine();
			ImGui::BeginGroup();
			ImGui::TextUnformatted("GoodBoy");
			ImGui::TextUnformatted("Version " GOODBOY_VERSION_STRING);
			ImGui::TextWrapped("Game Boy and Game Boy Color emulator");
			if (renderer) ImGui::TextWrapped("%s (%u-bit)", renderer, unsigned(sizeof(void*) * 8));
			ImGui::EndGroup();
			ImGui::Separator();

			ImGui::TextUnformatted("Credits");
			ImGui::TextWrapped("oppernerd - development and maintenance");
			ImGui::TextWrapped("TheDrudgerist - original GoodBoy and tutorial series");
			repository_button("GoodBoy on GitHub", "https://github.com/oppernerd/goodboy");
			ImGui::SameLine();
			repository_button("Original project", "https://github.com/TheDrudgerist/GoodBoy");
			if (!link_error.empty()) ImGui::TextWrapped("%s", link_error.c_str());
			ImGui::Separator();

			const int sdl = SDL_GetVersion();
			ImGui::TextUnformatted("Libraries");
			ImGui::TextWrapped("SDL %d.%d.%d - SDL contributors", SDL_VERSIONNUM_MAJOR(sdl),
				SDL_VERSIONNUM_MINOR(sdl), SDL_VERSIONNUM_MICRO(sdl));
			ImGui::TextWrapped("Dear ImGui %s - Omar Cornut and contributors", ImGui::GetVersion());
			ImGui::TextWrapped("Thanks to the hardware test authors, SameBoy and Gambatte for reference testing, and BGB for link interoperability.");
		}
		ImGui::EndChild();
		if (ImGui::Button("Close", ImVec2(90, 0)) || ImGui::IsKeyPressed(ImGuiKey_Escape))
		{
			opened = false;
			ImGui::CloseCurrentPopup();
		}
		ImGui::EndPopup();
	}
};
