#pragma once
#include "frontend_session.h"
#include "gfx.h"
#include <imgui.h>

// Presentation only; both renderers share the native diagnostic-window
// implementation. An in-app window is a fallback if the auxiliary backend fails.
class frontend_serial_monitor
{
public:
	bool visible() const { return context_ || fallback_; }
	bool owns(SDL_WindowID id) const { return context_ && id && gfx_window_id(context_) == id; }

	void set_visible(bool show)
	{
		if (show == visible()) return;
		if (show)
		{
			context_ = gfx_init_viewer(640, 380, "GoodBoy - Serial monitor", 1, 1);
			if (!gfx_is_imgui_viewer(context_))
			{
				if (context_) gfx_destroy(context_);
				context_ = nullptr;
				fallback_ = true;
			}
			follow_pending_ = true;
		}
		else
		{
			fallback_ = false;
			if (auto* context = context_)
			{
				context_ = nullptr;
				gfx_destroy(context);
			}
		}
	}

	void prepare_imgui(frontend_session& session, bool controls)
	{
		if (context_)
			gfx_set_imgui_viewer_draw(context_, [this, &session, controls] { draw(session, controls); });
		else if (fallback_)
		{
			ImGui::SetNextWindowSize(ImVec2(480, 300), ImGuiCond_FirstUseEver);
			if (ImGui::Begin("Serial monitor", &fallback_, ImGuiWindowFlags_NoSavedSettings)) draw(session, controls);
			ImGui::End();
		}
	}

private:
	void draw(frontend_session& session, bool controls)
	{
		bool changed = update(session);
		ImGui::BeginDisabled(!controls);
		if (ImGui::Button("Clear"))
		{
			session.clear_serial_monitor();
			changed = update(session) || changed;
		}
		ImGui::SameLine();
		ImGui::BeginDisabled(text_.empty());
		if (ImGui::Button("Copy")) ImGui::SetClipboardText(text_.c_str());
		ImGui::EndDisabled();
		ImGui::SameLine();
		if (ImGui::Checkbox("Auto-scroll", &follow_) && follow_) follow_pending_ = true;
		ImGui::EndDisabled();
		if (snapshot_.truncated) ImGui::TextUnformatted("Showing the latest 64 KiB of serial output.");
		if (ImGui::BeginChild("##serial-output", ImVec2(0, 0), ImGuiChildFlags_Borders, ImGuiWindowFlags_HorizontalScrollbar))
		{
			ImGui::TextUnformatted(text_.empty() ? "No serial output yet." : text_.c_str());
			if (follow_ && (changed || follow_pending_)) ImGui::SetScrollHereY(1.f);
			follow_pending_ = false;
		}
		else if (changed) follow_pending_ = true;
		ImGui::EndChild();
	}

	bool update(frontend_session& session)
	{
		if (!session.read_serial_monitor(snapshot_)) return false;
		text_ = host_serial_monitor::display_text(snapshot_.bytes);
		return true;
	}

	gfx_context* context_ = nullptr;
	bool fallback_ = false, follow_ = true, follow_pending_ = false;
	host_serial_monitor::snapshot snapshot_;
	std::string text_;
};
