#pragma once
#ifdef GOODBOY_EXPERIMENTAL_SDL_GPU
#include <imgui.h>
#include <cstdio>
#include <string>
#include <cstring>
#include <SDL3/SDL.h>

namespace debug_imgui
{
	// Let native tables and controls pack more tightly without changing the
	// font or widget heights. Restore the shared style after each viewer.
	struct compact_layout
	{
		compact_layout()
		{
			ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(6, 2));
			ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, ImVec2(3, 1));
		}
		~compact_layout() { ImGui::PopStyleVar(2); }
		compact_layout(const compact_layout&) = delete;
		compact_layout& operator=(const compact_layout&) = delete;
	};
	inline ImVec4 color(SDL_Color c) { return ImVec4(c.r / 255.f, c.g / 255.f, c.b / 255.f, c.a / 255.f); }
	template<typename... Args>
	void text(SDL_Color c, const char* format, Args... args)
	{
		char buffer[512];
		if constexpr (sizeof...(Args) == 0) std::snprintf(buffer, sizeof(buffer), "%s", format);
		else std::snprintf(buffer, sizeof(buffer), format, args...);
		ImGui::PushStyleColor(ImGuiCol_Text, color(c));
		ImGui::TextUnformatted(buffer);
		ImGui::PopStyleColor();
	}
	inline bool button(const char* label, bool enabled, ImVec2 size = {})
	{
		ImGui::BeginDisabled(!enabled);
		const bool hit = ImGui::Button(label, size);
		ImGui::EndDisabled();
		return hit && enabled;
	}
	// Retain the existing $/0x/plain hex syntax. The existing strict parser
	// still decides whether an address, bank or value is actionable.
	inline bool hex_input(const char* label, std::string& value, float width, bool enabled)
	{
		char buffer[64];
		std::snprintf(buffer, sizeof(buffer), "%s", value.c_str());
		ImGui::BeginDisabled(!enabled);
		ImGui::SetNextItemWidth(width);
		const bool enter = ImGui::InputText(label, buffer, sizeof(buffer), ImGuiInputTextFlags_EnterReturnsTrue);
		if (enabled) value = buffer;
		ImGui::EndDisabled();
		return enter && enabled;
	}
	inline float wheel_over(ImVec2 start, ImVec2 end)
	{
		return ImGui::IsWindowHovered() && ImGui::IsMouseHoveringRect(start, end) ? ImGui::GetIO().MouseWheel : 0.f;
	}
	// A selectable cell may also represent a highlighted PC or watchpoint.
	inline bool selectable(const char* label, SDL_Color c, bool selected, bool enabled,
		ImGuiSelectableFlags flags = 0, ImVec2 size = {})
	{
		ImGui::BeginDisabled(!enabled);
		ImGui::PushStyleColor(ImGuiCol_Text, color(c));
		const bool hit = ImGui::Selectable(label, selected, flags, size);
		ImGui::PopStyleColor();
		ImGui::EndDisabled();
		return hit && enabled;
	}
}
#endif
