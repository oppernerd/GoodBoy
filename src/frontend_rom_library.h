#pragma once

#include "host_rom_library.h"
#include <imgui.h>
#include <array>
#include <chrono>
#include <future>
#include <optional>
#include <stop_token>
#include <unordered_map>

// One host worker at a time; rescan replaces a pending request and asks the
// current scan to stop. Neither the UI nor the guest waits on an active scan.
class frontend_rom_library
{
	host_rom_library::preferences prefs_;
	host_rom_library::scan_result result_;
	std::future<host_rom_library::scan_result> job_;
	std::stop_source stop_;
	bool queued_ = false, dirty_ = true;
	std::array<char, 256> query_{};
	int filter_ = 0, order_ = 0;
	std::string selected_folder_, error_;
	std::vector<size_t> rows_;
	std::unordered_map<std::string, int64_t> played_;

	void refresh_rows()
	{
		rows_.clear();
		played_.clear();
		for (const auto& item : prefs_.history) played_.emplace(item.key, item.time);
		const auto filter = static_cast<host_rom_library::system_filter>(filter_);
		for (size_t i = 0; i < result_.entries.size(); ++i)
			if (host_rom_library::matches(result_.entries[i], filter, query_.data())) rows_.push_back(i);
		if (order_ == 1)
			std::stable_sort(rows_.begin(), rows_.end(), [&](size_t a, size_t b) {
				return played_at(result_.entries[a].key) > played_at(result_.entries[b].key);
			});
		dirty_ = false;
	}

	int64_t played_at(const std::string& key) const
	{
		const auto it = played_.find(key);
		return it == played_.end() ? 0 : it->second;
	}

	void request_scan()
	{
		stop_.request_stop();
		queued_ = visible;
		error_.clear();
		result_ = {};
		dirty_ = true;
	}

public:
	bool visible = false;

	struct interaction
	{
		bool choose_folder = false;
		std::optional<std::string> remove_folder, load_path, backup_path;
	};

	const host_rom_library::preferences& preferences() const { return prefs_; }

	void set_preferences(host_rom_library::preferences prefs)
	{
		const bool folders_changed = prefs.folders != prefs_.folders;
		if (prefs != prefs_) dirty_ = true;
		prefs_ = std::move(prefs);
		if (std::find(prefs_.folders.begin(), prefs_.folders.end(), selected_folder_) == prefs_.folders.end())
			selected_folder_.clear();
		if (folders_changed && visible) request_scan();
	}

	void open()
	{
		if (!visible) { visible = true; request_scan(); }
		else ImGui::SetWindowFocus("ROM library");
	}

	void close()
	{
		visible = false;
		queued_ = false;
		stop_.request_stop();
	}

	void shutdown()
	{
		close();
		if (job_.valid()) { try { job_.get(); } catch (...) {} }
	}

	void tick()
	{
		if (job_.valid() && job_.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
		{
			try
			{
				auto result = job_.get();
				if (visible && !queued_ && !result.cancelled)
				{
					result_ = std::move(result);
					dirty_ = true;
				}
			}
			catch (const std::exception& e) { if (visible && !queued_) error_ = e.what(); }
		}
		if (visible && queued_ && !job_.valid())
		{
			queued_ = false;
			if (prefs_.folders.empty()) return;
			try
			{
				stop_ = std::stop_source{};
				job_ = std::async(std::launch::async, [folders = prefs_.folders, stop = stop_.get_token()] {
					return host_rom_library::scan(folders, stop);
				});
			}
			catch (const std::exception& e) { error_ = e.what(); }
		}
	}

	interaction draw(bool editable, bool can_load)
	{
		interaction action;
		if (!visible) return action;
		ImGui::SetNextWindowSize(ImVec2(780, 510), ImGuiCond_FirstUseEver);
		bool keep = true;
		if (ImGui::Begin("ROM library", &keep))
		{
			ImGui::BeginDisabled(!editable);
			if (ImGui::Button("Add folder...")) action.choose_folder = true;
			ImGui::SameLine();
			ImGui::BeginDisabled(selected_folder_.empty());
			if (ImGui::Button("Remove folder")) action.remove_folder = selected_folder_;
			ImGui::EndDisabled();
			ImGui::SameLine();
			if (ImGui::Button("Refresh")) request_scan();
			ImGui::EndDisabled();
			if (ImGui::BeginChild("##folders", ImVec2(0, 76), ImGuiChildFlags_Borders))
			{
				if (prefs_.folders.empty()) ImGui::TextDisabled("Add a folder containing your .gb and .gbc files.");
				for (size_t i = 0; i < prefs_.folders.size(); ++i)
				{
					const auto& folder = prefs_.folders[i];
					ImGui::PushID(int(i));
					ImGui::BeginDisabled(!editable);
					if (ImGui::Selectable("##folder", selected_folder_ == folder, 0,
						ImVec2(0, ImGui::GetTextLineHeight()))) selected_folder_ = folder;
					ImGui::EndDisabled();
					const bool hovered = ImGui::IsItemHovered();
					const auto pos = ImGui::GetItemRectMin();
					ImGui::GetWindowDrawList()->AddText(pos, ImGui::GetColorU32(ImGuiCol_Text), folder.c_str());
					if (hovered) ImGui::SetTooltip("%s", folder.c_str());
					ImGui::PopID();
				}
			}
			ImGui::EndChild();
			ImGui::SetNextItemWidth(200);
			if (ImGui::InputTextWithHint("##search", "Search title or filename", query_.data(), query_.size())) dirty_ = true;
			ImGui::SameLine();
			ImGui::SetNextItemWidth(150);
			if (ImGui::Combo("##system", &filter_, "All systems\0DMG compatible\0CGB compatible\0CGB only\0SGB enhanced\0"))
				dirty_ = true;
			ImGui::SameLine();
			ImGui::SetNextItemWidth(120);
			if (ImGui::Combo("##order", &order_, "Title\0Last played\0")) dirty_ = true;
			const bool busy = queued_ || job_.valid();
			if (busy) ImGui::TextUnformatted("Scanning folders...");
			else if (!error_.empty()) ImGui::TextWrapped("Scan failed: %s", error_.c_str());
			else
			{
				if (dirty_) refresh_rows();
				ImGui::Text("%zu / %zu ROMs", rows_.size(), result_.entries.size());
				if (result_.skipped || result_.inaccessible || result_.limited)
				{
					ImGui::SameLine();
					ImGui::TextDisabled("%zu invalid, %zu inaccessible%s",
						result_.skipped, result_.inaccessible, result_.limited ? ", scan limit reached" : "");
					if (ImGui::IsItemHovered() && !result_.warnings.empty())
					{
						ImGui::BeginTooltip();
						for (const auto& warning : result_.warnings) ImGui::TextUnformatted(warning.c_str());
						ImGui::EndTooltip();
					}
				}
			}
			if (!busy && !error_.empty()) rows_.clear();
			if (!busy && ImGui::BeginTable("##roms", 5,
				ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_Resizable |
				ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingStretchProp, ImVec2(0, 0)))
			{
				ImGui::TableSetupColumn("Title", ImGuiTableColumnFlags_WidthStretch, 1.4f);
				ImGui::TableSetupColumn("Hardware", ImGuiTableColumnFlags_WidthFixed, 108.f);
				ImGui::TableSetupColumn("Last played (UTC)", ImGuiTableColumnFlags_WidthFixed, 130.f);
				ImGui::TableSetupColumn("File", ImGuiTableColumnFlags_WidthStretch, 1.6f);
				ImGui::TableSetupColumn("##actions", ImGuiTableColumnFlags_WidthFixed, 105.f);
				ImGui::TableSetupScrollFreeze(0, 1);
				ImGui::TableHeadersRow();
				ImGuiListClipper clipper;
				clipper.Begin(int(rows_.size()));
				while (clipper.Step())
					for (int index = clipper.DisplayStart; index < clipper.DisplayEnd; ++index)
					{
						const auto& item = result_.entries[rows_[size_t(index)]];
						ImGui::PushID(index);
						ImGui::TableNextRow();
						ImGui::TableNextColumn();
						ImGui::TextUnformatted(item.title.c_str());
						if (item.copies > 1 && ImGui::IsItemHovered())
							ImGui::SetTooltip("%zu files share this ROM identity; saves remain path-specific.", item.copies);
						ImGui::TableNextColumn();
						ImGui::TextUnformatted(host_rom_library::compatibility_label(item).c_str());
						ImGui::TableNextColumn();
						ImGui::TextUnformatted(host_rom_library::display_time(played_at(item.key)).c_str());
						ImGui::TableNextColumn();
						const auto filename = host_path_to_utf8(host_path_from_utf8(item.path).filename());
						ImGui::TextUnformatted(filename.c_str());
						if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", item.path.c_str());
						ImGui::TableNextColumn();
						ImGui::BeginDisabled(!can_load);
						if (ImGui::SmallButton("Open")) action.load_path = item.path;
						ImGui::EndDisabled();
						ImGui::SameLine();
						ImGui::BeginDisabled(!editable);
						if (ImGui::SmallButton("Backups")) action.backup_path = item.path;
						ImGui::EndDisabled();
						ImGui::PopID();
					}
				ImGui::EndTable();
			}
		}
		ImGui::End();
		if (!keep) close();
		return action;
	}
};
