#pragma once

#include "camera_album.h"
#include "frontend_session.h"
#include "host_screenshot.h"
#include <imgui.h>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <future>
#include <memory>
#include <string>

// This viewer uses immutable host copies only, shared by both renderers.
// No texture, webcam handle, persistence operation or guest memory pointer.
class frontend_camera_album_ui
{
public:
	bool visible = false;

	void observe(const frontend_status& status)
	{
		if (observed_ == status.camera_snapshot) return;
		observed_ = status.camera_snapshot;
		if (observed_)
		{
			try { set_album(camera_album::decode(observed_->bytes, observed_->path), true); }
			catch (const std::exception& error) { album_.reset(); message_ = error.what(); }
		}
		else if (live_)
		{
			album_.reset();
			message_ = "Current cartridge changed. Read the album again.";
		}
	}

	void open_file(const std::string& path)
	{
		try { set_album(camera_album::read(path), false); }
		catch (const std::exception& error) { message_ = error.what(); }
	}

	std::string finish_export(bool wait = false)
	{
		if (!write_.valid() || (!wait &&
			write_.wait_for(std::chrono::seconds(0)) != std::future_status::ready)) return {};
		try
		{
			const auto result = write_.get();
			message_ = result.error.empty() ? "Saved: " + result.path : result.error;
			return result.error;
		}
		catch (const std::exception& error) { message_ = error.what(); return message_; }
	}

	void draw(const frontend_status& status, bool controls, bool& choose_save, bool& read_current)
	{
		if (!visible) return;
		ImGui::SetNextWindowSize(ImVec2(430, 488), ImGuiCond_FirstUseEver);
		if (ImGui::Begin("Game Boy Camera album", &visible, ImGuiWindowFlags_NoSavedSettings))
		{
			ImGui::BeginDisabled(!controls || status.busy || !frontend_can_read_camera_album(status));
			if (ImGui::Button("Read current album")) read_current = true;
			ImGui::EndDisabled();
			ImGui::SameLine();
			ImGui::BeginDisabled(!controls || status.busy);
			if (ImGui::Button("Open save...")) choose_save = true;
			ImGui::EndDisabled();
			if (!album_)
				ImGui::TextWrapped("Read the loaded Camera cartridge or open a 128 KiB Camera save.");
			else
			{
				ImGui::TextUnformatted(live_ ? "Current cartridge (snapshot)" : "Save file (read-only)");
				ImGui::TextWrapped("%s", album_->path.c_str());
				if (!album_->error.empty()) ImGui::TextWrapped("%s", album_->error.c_str());
				else
				{
					if (!album_->warning.empty()) ImGui::TextWrapped("%s", album_->warning.c_str());
					ImGui::Text("%u / 30 saved photos", unsigned(album_->photos.size()));
					if (!album_->photos.empty())
					{
						char label[48];
						const auto photo_label = [&](size_t i) {
							std::snprintf(label, sizeof(label), "Photo %02u (slot %02u)",
								unsigned(i + 1), album_->photos[i].slot + 1);
						};
						photo_label(selected_);
						ImGui::BeginDisabled(!controls);
						if (ImGui::BeginCombo("##album-photo", label))
						{
							for (size_t i = 0; i < album_->photos.size(); ++i)
							{
								photo_label(i);
								if (ImGui::Selectable(label, selected_ == i)) selected_ = i;
							}
							ImGui::EndCombo();
						}
						ImGui::EndDisabled();
						draw_photo(album_->photos[selected_]);
						ImGui::BeginDisabled(!controls || write_.valid());
						if (ImGui::Button("Export selected PNG")) start_export(false);
						ImGui::SameLine();
						if (ImGui::Button("Export contact sheet")) start_export(true);
						ImGui::EndDisabled();
						ImGui::TextWrapped("PNG files are saved beside the source save.");
					}
				}
			}
			if (write_.valid()) ImGui::TextUnformatted("Exporting...");
			if (!message_.empty()) ImGui::TextWrapped("%s", message_.c_str());
		}
		ImGui::End();
	}

private:
	std::shared_ptr<const camera_album::snapshot> observed_;
	std::shared_ptr<const camera_album::album> album_;
	std::future<host_screenshot::result> write_;
	std::string message_;
	size_t selected_ = 0;
	bool live_ = false;

	void set_album(camera_album::album album, bool live)
	{
		album_ = std::make_shared<const camera_album::album>(std::move(album));
		live_ = live;
		selected_ = 0;
		message_.clear();
	}

	void start_export(bool sheet)
	{
		try
		{
			write_ = std::async(std::launch::async, [album = album_, index = selected_, sheet] {
				return sheet ? host_screenshot::save_camera_sheet(*album) :
					host_screenshot::save_camera_photo(*album, index);
			});
			message_.clear();
		}
		catch (const std::exception& error) { message_ = error.what(); }
	}

	static void draw_photo(const camera_album::photo& photo)
	{
		// Draw exact 2bpp shades; coalesce equal horizontal pixels to limit
		// geometry. Unlike the input preview, no averaging or recoloring.
		const auto pos = ImGui::GetCursorScreenPos();
		const float scale = (std::min)(2.f, ImGui::GetContentRegionAvail().x / gb_camera_width);
		if (scale <= 0) return;
		auto* draw = ImGui::GetWindowDrawList();
		for (unsigned y = 0; y < gb_camera_height; ++y)
			for (unsigned x = 0; x < gb_camera_width;)
			{
				const auto shade = photo.pixels[y * gb_camera_width + x];
				unsigned end = x + 1;
				while (end < gb_camera_width && photo.pixels[y * gb_camera_width + end] == shade) ++end;
				draw->AddRectFilled(ImVec2(pos.x + x * scale, pos.y + y * scale),
					ImVec2(pos.x + end * scale, pos.y + (y + 1) * scale), IM_COL32(shade, shade, shade, 255));
				x = end;
			}
		ImGui::Dummy(ImVec2(gb_camera_width * scale, gb_camera_height * scale));
	}
};
