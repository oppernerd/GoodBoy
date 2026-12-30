#pragma once
#include "frontend_session.h"
#include <imgui.h>
#include <array>
#include <cstdio>
#include <utility>

// The UI edits a copy of the immutable worker snapshot. No guest reads or
// writes (or sidecar I/O) take place on the presentation thread.
class frontend_cheats_ui
{
public:
	bool visible = false;
	void draw(frontend_status& status, bool controls, frontend_session& session)
	{
		if (status.generation != generation_)
		{
			generation_ = status.generation;
			reset_edit();
		}
		if (!visible) return;
		ImGui::SetNextWindowSize(ImVec2(480, 395), ImGuiCond_FirstUseEver);
		if (ImGui::Begin("Cheats", &visible, ImGuiWindowFlags_NoSavedSettings))
		{
			if (!status.loaded || !status.cheat_config)
				ImGui::TextUnformatted("Load a ROM to manage cheats.");
			else
			{
				const auto& config = *status.cheat_config;
				const bool allowed = controls && !status.busy && frontend_can_edit_cheats(status);
				if (!frontend_link_offline(status)) ImGui::TextWrapped("Disconnect link devices to change cheats.");
				else if (status.fast_forward_speed > 1 || status.fast_forward_requested || status.rewinding || status.rewind_requested)
					ImGui::TextWrapped("Stop fast-forward or rewind to change cheats.");
				ImGui::BeginDisabled(!allowed);
				bool active = config.active;
				if (ImGui::Checkbox("Enable cheats for this session", &active))
				{
					auto next = config; next.active = active;
					submit(status, session, std::move(next));
				}
				ImGui::TextWrapped("Disable cheats before attaching a link device. Codes and descriptions are saved per ROM; activation resets on load/reset. Unsupported memory targets are skipped.");
				ImGui::Separator();
				ImGui::InputText("Code", code_.data(), code_.size());
				ImGui::InputText("Description", description_.data(), description_.size());
				if (edit_ && *edit_ >= config.entries.size()) reset_edit();
				ImGui::BeginDisabled(status.busy || (!edit_ && config.entries.size() >= cheats::max_entries));
				if (ImGui::Button(edit_ ? "Save changes" : "Add code"))
				{
					cheats::decoded decoded;
					std::string canonical;
					if (cheats::decode(code_.data(), decoded, canonical, error_))
					{
						auto next = config;
						cheats::entry entry{std::move(canonical), description_.data(), true};
						if (edit_) { entry.enabled = next.entries[*edit_].enabled; next.entries[*edit_] = std::move(entry); }
						else next.entries.push_back(std::move(entry));
						if (cheats::validate(next, error_) && submit(status, session, std::move(next))) reset_edit();
					}
				}
				ImGui::EndDisabled();
				if (edit_)
				{
					ImGui::SameLine();
					if (ImGui::Button("Cancel edit")) reset_edit();
				}
				if (!error_.empty()) ImGui::TextWrapped("%s", error_.c_str());
				ImGui::Separator();
				ImGui::Text("Codes: %u / %u", unsigned(config.entries.size()), cheats::max_entries);
				if (config.entries.empty()) ImGui::TextUnformatted("No codes saved for this ROM.");
				ImGui::BeginDisabled(status.busy);
				for (unsigned i = 0; i < config.entries.size(); ++i)
				{
					const auto& entry = config.entries[i];
					ImGui::PushID(int(i));
					bool enabled = entry.enabled;
					bool submitted = false;
					if (ImGui::Checkbox("##enabled", &enabled))
					{
						auto next = config; next.entries[i].enabled = enabled;
						submitted = submit(status, session, std::move(next));
					}
					ImGui::SameLine();
					ImGui::TextUnformatted(entry.code.c_str());
					ImGui::SameLine();
					if (ImGui::SmallButton("Edit") && !submitted)
					{
						edit_ = i;
						std::snprintf(code_.data(), code_.size(), "%s", entry.code.c_str());
						std::snprintf(description_.data(), description_.size(), "%s", entry.description.c_str());
						error_.clear();
					}
					ImGui::SameLine();
					if (ImGui::SmallButton("Remove") && !submitted)
					{
						auto next = config; next.entries.erase(next.entries.begin() + i);
						submitted = submit(status, session, std::move(next));
						if (submitted) reset_edit();
					}
					if (!entry.description.empty()) ImGui::TextWrapped("%s", entry.description.c_str());
					ImGui::PopID();
					if (submitted) break;
				}
				ImGui::EndDisabled();
				ImGui::EndDisabled();
			}
		}
		ImGui::End();
	}
private:
	std::array<char, 32> code_{};
	std::array<char, cheats::max_description + 1> description_{};
	std::optional<unsigned> edit_;
	uint64_t generation_ = UINT64_MAX;
	std::string error_;
	void reset_edit() { code_.fill(0); description_.fill(0); edit_.reset(); error_.clear(); }
	bool submit(frontend_status& status, frontend_session& session, cheats::configuration next)
	{
		frontend_command command{frontend_action::cheat_update};
		command.cheat_base = status.cheat_config;
		command.cheat_config = std::move(next);
		if (!session.submit(std::move(command))) { error_ = "The cheat list changed or the worker is busy. Try again."; return false; }
		status.busy = true;
		error_.clear();
		return true;
	}
};
