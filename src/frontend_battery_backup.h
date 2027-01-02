#pragma once
#include "frontend_session.h"
#include "host_rom_library.h"
#include <imgui.h>

// The UI requests only explicit host file work; all validation/writes are
// serialized with cartridge lifecycle commands on the existing worker.
class frontend_battery_backup
{
	std::string rom_, archive_, patch_;
	std::shared_ptr<const battery_backup::catalog> seen_, catalog_;
	bool inspect_ = false, confirming_ = false, pending_ = false;
	uint64_t generation_ = uint64_t(-1);
	std::string error_;

	bool submit(frontend_status& status, frontend_session& session, battery_backup::action op)
	{
		frontend_command cmd{frontend_action::battery_backup};
		cmd.battery_request = battery_backup::request{op, rom_, archive_,
			catalog_ ? catalog_->key : std::string{}, catalog_ ? catalog_->archive_hash : 0, patch_};
		if (!session.submit(std::move(cmd))) { error_ = "Battery backup is not available in the current session."; return false; }
		status.busy = true;
		pending_ = true;
		seen_ = status.battery_catalog;
		confirming_ = false;
		error_.clear();
		return true;
	}

	static void show_files(const std::array<battery_backup::file_info, 3>& files)
	{
		const char* names[] = {"SRAM / EEPROM", "RTC", "Writable flash"};
		for (size_t i = 0; i < files.size(); ++i)
		{
			const auto& info = files[i];
			if (!info.applicable) continue;
			if (!info.present) ImGui::Text("%s: absent", names[i]);
			else ImGui::Text("%s: %zu bytes%s", names[i], info.size, info.valid ? "" : " (invalid)");
			if (!info.error.empty()) ImGui::TextWrapped("%s", info.error.c_str());
		}
	}

public:
	bool visible = false;
	enum class choice { none, rom, archive, patch };
	void open(const std::string& path = {}, const std::string& patch = {})
	{
		visible = true;
		if (!path.empty()) { select_rom(path); if (!patch.empty()) select_patch(patch); }
		else if (!rom_.empty()) inspect_ = true;
		ImGui::SetWindowFocus("Battery-save backups");
	}
	void select_rom(std::string path)
	{
		rom_ = std::move(path);
		patch_.clear();
		archive_.clear();
		catalog_.reset();
		inspect_ = true;
		confirming_ = false;
		error_.clear();
	}
	void select_patch(std::string path)
	{
		patch_ = std::move(path);
		archive_.clear();
		catalog_.reset();
		inspect_ = true;
		confirming_ = false;
		error_.clear();
	}
	void select_archive(std::string path)
	{
		archive_ = std::move(path);
		inspect_ = true;
		confirming_ = false;
		error_.clear();
	}

	choice draw(frontend_status& status, frontend_session& session, bool controls,
		const std::vector<std::string>& recent)
	{
		if (pending_ && !status.busy)
		{
			pending_ = false;
			if (status.battery_catalog != seen_ && status.battery_catalog)
			{
				catalog_ = status.battery_catalog;
				rom_ = catalog_->rom;
				patch_ = catalog_->patch;
				archive_ = catalog_->archive;
			}
			else error_ = status.error.empty() ? "Battery backup operation did not complete." : status.error;
		}
		if (status.generation != generation_)
		{
			generation_ = status.generation;
			if (!rom_.empty()) inspect_ = true;
			confirming_ = false;
		}
		choice choose = choice::none;
		if (!visible) return choose;
		const bool ready = controls && !status.busy && !pending_ && frontend_can_manage_battery(status);
		if (inspect_ && ready && !rom_.empty())
		{
			if (submit(status, session, battery_backup::action::inspect)) inspect_ = false;
		}
		const bool editable = ready && !status.busy && !pending_;
		ImGui::SetNextWindowSize(ImVec2(600, 580), ImGuiCond_FirstUseEver);
		if (ImGui::Begin("Battery-save backups", &visible, ImGuiWindowFlags_NoSavedSettings))
		{
			if (!frontend_can_manage_battery(status))
				ImGui::TextWrapped("Close the ROM and disconnect all link devices to manage battery files.");
			ImGui::TextWrapped("Close other emulator instances using these saves. Backups contain on-disk battery data, not save states.");
			ImGui::BeginDisabled(!editable);
			if (ImGui::Button("Select ROM...")) choose = choice::rom;
			if (!recent.empty())
			{
				ImGui::SameLine();
				ImGui::SetNextItemWidth(200);
				if (ImGui::BeginCombo("##battery-recent", "Recent ROMs"))
				{
					for (size_t i = 0; i < recent.size(); ++i)
					{
						ImGui::PushID(int(i));
						if (ImGui::Selectable(recent[i].c_str(), rom_ == recent[i])) select_rom(recent[i]);
						ImGui::PopID();
					}
					ImGui::EndCombo();
				}
			}
			ImGui::SameLine();
			ImGui::BeginDisabled(rom_.empty());
			if (ImGui::Button("Refresh")) { inspect_ = true; confirming_ = false; }
			if (ImGui::Button("Select IPS / BPS patch...")) choose = choice::patch;
			if (!patch_.empty())
			{
				ImGui::SameLine();
				if (ImGui::Button("Clear patch")) select_patch({});
			}
			ImGui::EndDisabled();
			ImGui::EndDisabled();

			if (!rom_.empty()) ImGui::TextWrapped("%s", rom_.c_str());
			if (!patch_.empty()) ImGui::TextWrapped("Patch: %s", patch_.c_str());
			if (pending_ || status.busy) ImGui::TextUnformatted("Working...");
			if (!error_.empty()) ImGui::TextWrapped("%s", error_.c_str());
			if (catalog_ && catalog_->target_valid && !inspect_)
			{
				const auto& c = *catalog_;
				ImGui::Text("Cartridge: %s", c.title.c_str());
				if (c.current_readable) show_files(c.current);
				if (!c.error.empty()) ImGui::TextWrapped("%s", c.error.c_str());
				if (!c.message.empty()) ImGui::TextWrapped("%s", c.message.c_str());
				const bool available = editable && c.current_readable;
				const bool any = std::any_of(c.current.begin(), c.current.end(),
					[](const battery_backup::file_info& f) { return f.present; });
				ImGui::BeginDisabled(!available || !c.current_valid || !any);
				if (ImGui::Button("Create backup")) submit(status, session, battery_backup::action::create);
				ImGui::EndDisabled();
				ImGui::SameLine();
				ImGui::BeginDisabled(!editable || status.busy);
				if (ImGui::Button("Open backup file...")) choose = choice::archive;
				ImGui::EndDisabled();
				ImGui::TextWrapped("Backup directory: %s", c.directory.c_str());
				ImGui::Separator();
				if (ImGui::BeginChild("##battery-archives", ImVec2(0, 115), ImGuiChildFlags_Borders))
				{
					if (c.archives.empty()) ImGui::TextDisabled("No local backups yet.");
					if (c.truncated) ImGui::TextDisabled("List limited; open other backup files directly.");
					ImGui::BeginDisabled(!editable || status.busy);
					for (size_t i = 0; i < c.archives.size(); ++i)
					{
						ImGui::PushID(int(i));
						if (ImGui::Selectable(c.archives[i].label.c_str(), archive_ == c.archives[i].path))
							select_archive(c.archives[i].path);
						ImGui::PopID();
					}
					ImGui::EndDisabled();
				}
				ImGui::EndChild();
				if (!archive_.empty() && !inspect_ && !pending_)
				{
					ImGui::TextWrapped("Selected: %s", archive_.c_str());
					if (c.saved_at) ImGui::Text("Created (UTC): %s%s", host_rom_library::display_time(c.saved_at).c_str(),
						c.safety ? " (safety backup)" : "");
					if (!c.archive_error.empty()) ImGui::TextWrapped("%s", c.archive_error.c_str());
					if (c.archive_valid) show_files(c.saved);
					ImGui::BeginDisabled(!available || status.busy || !c.archive_valid);
					if (ImGui::Button("Restore selected backup...")) confirming_ = true;
					if (confirming_)
					{
						ImGui::TextWrapped("This replaces the battery files, including removing files that were absent in the backup. A safety backup of the current files is created first.");
						if (ImGui::Button("Restore now")) submit(status, session, battery_backup::action::restore);
						ImGui::SameLine();
						if (ImGui::Button("Cancel")) confirming_ = false;
					}
					ImGui::EndDisabled();
				}
			}
			else if (catalog_ && !catalog_->error.empty()) ImGui::TextWrapped("%s", catalog_->error.c_str());
		}
		ImGui::End();
		if (!visible) confirming_ = false;
		return choose;
	}
};
