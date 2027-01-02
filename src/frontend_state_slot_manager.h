#pragma once

#include "frontend_session.h"
#include "host_display.h"
#include <imgui.h>
#include <algorithm>
#include <ctime>
#include <string>
#include <optional>

// Host UI only, usable by both ImGui renderers. Only the worker inspects
// the archive; Save and Load go through the ordinary selected-slot command.
class frontend_state_slot_manager
{
public:
	bool visible() const { return visible_; }
	void toggle()
	{
		visible_ = !visible_;
		confirming_.reset();
		if (visible_) refresh_requested_ = true;
	}

	template<class Select, class Request, class Transfer>
	void draw(frontend_status& status, bool controls, const unsigned& selected,
		frontend_session& session, host_display::palette_id palette, Select select, Request request, Transfer transfer)
	{
		if (!visible_) return;
		if (generation_ != status.generation)
		{
			generation_ = status.generation;
			confirming_.reset();
			refresh_requested_ = true;
		}
		if (had_catalog_ && !status.state_slots) { refresh_requested_ = true; confirming_.reset(); }
		if (confirming_ && confirming_->slot != selected) confirming_.reset();
		had_catalog_ = bool(status.state_slots);

		ImGui::SetNextWindowSize(ImVec2(540, 585), ImGuiCond_FirstUseEver);
		if (ImGui::Begin("Save-state slots", &visible_, ImGuiWindowFlags_NoSavedSettings))
		{
			const bool ready = controls && !status.busy && frontend_can_read_state_slots(status);
			if (!status.loaded) ImGui::TextUnformatted("Open a ROM to manage its save states.");
			else if (!frontend_can_read_state_slots(status))
				ImGui::TextWrapped("Return to normal speed, stop input movies and disconnect link devices to manage save states.");
			ImGui::BeginDisabled(!ready);
			if (ImGui::Button("Refresh")) { refresh_requested_ = true; confirming_.reset(); }
			ImGui::EndDisabled();
			if (refresh_requested_ && ready && session.submit({frontend_action::state_slots_snapshot}))
			{
				refresh_requested_ = false;
				status.busy = true;
			}
			const auto catalog = status.state_slots;
			if (!catalog)
			{
				if (status.loaded) ImGui::TextUnformatted(status.busy ? "Reading slots..." : "No slot information. Use Refresh.");
			}
			else if (!catalog->error.empty())
				ImGui::TextWrapped("%s", catalog->error.c_str());
			else
			{
				ImGui::Separator();
				ImGui::BeginDisabled(!controls || status.busy);
				for (unsigned i = 0; i < state_storage::slot_count; ++i)
				{
					const auto& slot = catalog->slots[i];
					std::string label = "Slot " + std::to_string(i + 1) + "   ";
					if (slot.health == state_storage::slot_health::empty) label += "Empty";
					else if (slot.health == state_storage::slot_health::damaged) label += "Damaged";
					else
					{
						label += hardware_model_name(static_cast<hardware_model>(slot.model));
						if (!slot.compatible) label += " (incompatible)";
						const auto date = timestamp(slot.saved_at);
						label += date.empty() ? "   Date unavailable" : "   " + date;
					}
					label += "##state-slot-" + std::to_string(i + 1);
					if (ImGui::Selectable(label.c_str(), selected == i + 1)) { confirming_.reset(); select(i + 1); }
				}
				ImGui::EndDisabled();
				ImGui::Separator();
				if (selected >= 1 && selected <= state_storage::slot_count)
				{
					const auto& slot = catalog->slots[selected - 1];
					const bool occupied = slot.health != state_storage::slot_health::empty;
					ImGui::Text("Selected slot %u", selected);
					if (slot.health == state_storage::slot_health::present)
					{
						ImGui::Text("Model: %s / compatibility: %s",
							hardware_model_name(static_cast<hardware_model>(slot.model)),
							slot.compatibility <= uint8_t(compatibility_request::dmg) ?
								compatibility_request_name(static_cast<compatibility_request>(slot.compatibility)) : "unknown");
						if (!slot.compatible) ImGui::TextWrapped("Different hardware configuration or state version.");
						if (slot.preview_rgb.size() == state_storage::preview_bytes)
							draw_preview(slot, host_display::palette(palette));
						else if (slot.compatible) ImGui::TextUnformatted("Preview unavailable.");
					}
					else if (occupied) ImGui::TextUnformatted("Slot payload checksum or validation failed.");
					const bool can_operate = ready && !status.busy && !refresh_requested_;
					ImGui::BeginDisabled(!can_operate);
					if (ImGui::Button(occupied ? "Overwrite selected slot" : "Save to selected slot")) request(false);
					ImGui::EndDisabled();
					ImGui::SameLine();
					ImGui::BeginDisabled(!can_operate || status.busy || !slot.compatible);
					if (ImGui::Button("Load selected slot")) request(true);
					ImGui::EndDisabled();
					ImGui::Separator();
					const frontend_state_transfer choice{status.generation, selected, slot.key, false};
					ImGui::BeginDisabled(!can_operate || status.busy || !slot.compatible || slot.health != state_storage::slot_health::present);
					if (ImGui::Button("Export slot...")) { confirming_.reset(); transfer(false, choice); }
					ImGui::EndDisabled();
					ImGui::SameLine();
					ImGui::BeginDisabled(!can_operate || status.busy);
					if (ImGui::Button("Import into slot..."))
					{
						if (occupied) confirming_ = choice;
						else { confirming_.reset(); transfer(true, choice); }
					}
					if (confirming_ && confirming_->slot == selected && confirming_->expected == slot.key)
					{
						ImGui::TextWrapped("Replace the existing state in slot %u? Import only writes the slot; it does not load it.", selected);
						if (ImGui::Button("Choose file and replace"))
						{
							auto request = *confirming_;
							request.replace_confirmed = true;
							confirming_.reset();
							transfer(true, request);
						}
						ImGui::SameLine();
						if (ImGui::Button("Cancel import")) confirming_.reset();
					}
					else confirming_.reset();
					ImGui::EndDisabled();
				}
			}
		}
		ImGui::End();
		if (!visible_) confirming_.reset();
	}

private:
	bool visible_ = false, refresh_requested_ = true, had_catalog_ = false;
	uint64_t generation_ = UINT64_MAX;
	std::optional<frontend_state_transfer> confirming_;

	static std::string timestamp(int64_t seconds)
	{
		if (seconds <= 0 || seconds > 253402300799LL) return {};
		const std::time_t time = static_cast<std::time_t>(seconds);
		if (int64_t(time) != seconds) return {};
		std::tm utc{};
#ifdef _WIN32
		if (gmtime_s(&utc, &time)) return {};
#else
		if (!gmtime_r(&time, &utc)) return {};
#endif
		char text[32]{};
		if (!std::strftime(text, sizeof(text), "%Y-%m-%d %H:%M UTC", &utc)) return {};
		return text;
	}

	static void draw_preview(const state_storage::slot_info& slot, const host_display::dmg_palette& palette)
	{
		const auto& rgb = slot.preview_rgb;
		// 80 x 72, nearest-neighbor and coalesced horizontal runs. Both
		// renderers use ordinary ImGui geometry; no extra texture lifetime.
		const auto pos = ImGui::GetCursorScreenPos();
		const float scale = (std::min)(2.f, ImGui::GetContentRegionAvail().x / state_storage::preview_width);
		if (scale <= 0) return;
		auto* draw = ImGui::GetWindowDrawList();
		const auto color = [&](unsigned x, unsigned y) {
			const auto i = (y * state_storage::preview_width + x) * 3;
			const auto c = host_display::slot_preview_color(
				{rgb[i], rgb[i + 1], rgb[i + 2]}, slot.preview_monochrome, palette);
			return IM_COL32(c.r, c.g, c.b, 255);
		};
		for (unsigned y = 0; y < state_storage::preview_height; ++y)
			for (unsigned x = 0; x < state_storage::preview_width;)
			{
				const auto c = color(x, y);
				unsigned end = x + 1;
				while (end < state_storage::preview_width && color(end, y) == c) ++end;
				draw->AddRectFilled(ImVec2(pos.x + x * scale, pos.y + y * scale),
					ImVec2(pos.x + end * scale, pos.y + (y + 1) * scale), c);
				x = end;
			}
		ImGui::Dummy(ImVec2(state_storage::preview_width * scale, state_storage::preview_height * scale));
	}
};
