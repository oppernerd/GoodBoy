#pragma once

#include "input_movie.h"
#include "hardware_model.h"
#include "host_path.h"
#include <imgui.h>
#include <algorithm>
#include <chrono>
#include <future>
#include <optional>
#include <string>
#include <utility>

// Host-only read-only archive browser. Never submit guest commands, acquire
// a live mapper/camera source, or call the movie playback/recording path.
class frontend_movie_inspector
{
public:
	bool visible = false;

	void select(std::string path)
	{
		if (read_.valid()) return;
		path_ = std::move(path);
		report_.reset();
		error_.clear();
		frame_ = 1;
		try
		{
			read_ = std::async(std::launch::async, [path = path_] {
				result out;
				input_movie::inspection report;
				if (input_movie::inspect(host_path_from_utf8(path), report, out.error))
					out.report = std::move(report);
				return out;
			});
		}
		catch (const std::exception& e) { error_ = e.what(); }
	}

	void tick(bool wait = false)
	{
		if (!read_.valid() || (!wait && read_.wait_for(std::chrono::seconds(0)) != std::future_status::ready))
			return;
		try
		{
			auto out = read_.get();
			report_ = std::move(out.report);
			error_ = std::move(out.error);
		}
		catch (const std::exception& e) { error_ = e.what(); }
	}

	bool draw(bool controls, bool recording)
	{
		if (!visible) return false;
		bool choose = false;
		ImGui::SetNextWindowSize(ImVec2(600, 580), ImGuiCond_FirstUseEver);
		if (ImGui::Begin("Input movie inspector", &visible, ImGuiWindowFlags_NoSavedSettings))
		{
			// A native file picker may release host input on focus loss;
			// don't open one while those transitions are being recorded.
			ImGui::BeginDisabled(!controls || read_.valid() || recording);
			choose = ImGui::Button("Open movie...");
			ImGui::EndDisabled();
			if (recording) ImGui::TextWrapped("Stop recording before opening another movie.");
			if (!path_.empty()) ImGui::TextWrapped("%s", path_.c_str());
			if (read_.valid()) ImGui::TextUnformatted("Checking movie file...");
			else if (!error_.empty()) ImGui::TextWrapped("%s", error_.c_str());
			else if (!report_) ImGui::TextWrapped("Open a GBMOVIE v1, v2 or v3 file. No ROM or playback is required.");
			else draw_report(*report_, controls);
		}
		ImGui::End();
		return choose;
	}

private:
	struct result
	{
		std::optional<input_movie::inspection> report;
		std::string error;
	};
	std::future<result> read_;
	std::optional<input_movie::inspection> report_;
	std::string path_, error_;
	int frame_ = 1;

	static constexpr const char* buttons[] = {"A", "B", "Select", "Start", "Right", "Left", "Up", "Down"};

	static const char* compatibility_name(uint8_t value)
	{
		switch (static_cast<compatibility_request>(value))
		{
		case compatibility_request::automatic: return "Automatic";
		case compatibility_request::force: return "Force compatibility";
		case compatibility_request::dmg: return "DMG compatibility";
		}
		return "Unknown";
	}

	static void draw_camera(const gb_camera_image& image)
	{
		const auto pos = ImGui::GetCursorScreenPos();
		const float scale = (std::min)(2.f, ImGui::GetContentRegionAvail().x / gb_camera_width);
		if (scale <= 0) return;
		auto* draw = ImGui::GetWindowDrawList();
		for (unsigned y = 0; y < gb_camera_height; ++y)
			for (unsigned x = 0; x < gb_camera_width;)
			{
				const auto v = image[y * gb_camera_width + x];
				unsigned end = x + 1;
				while (end < gb_camera_width && image[y * gb_camera_width + end] == v) ++end;
				draw->AddRectFilled(ImVec2(pos.x + x * scale, pos.y + y * scale),
					ImVec2(pos.x + end * scale, pos.y + (y + 1) * scale), IM_COL32(v, v, v, 255));
				x = end;
			}
		ImGui::Dummy(ImVec2(gb_camera_width * scale, gb_camera_height * scale));
	}

	void draw_report(const input_movie::inspection& report, bool controls)
	{
		const auto& m = report.movie;
		const auto model = static_cast<hardware_model>(m.model);
		const auto count = int(m.frames.size()); // parser bounds frames to one million
		const auto dots = m.frames.back().dots;
		ImGui::Separator();
		ImGui::Text("GBMOVIE v%u | Structure and file checksum valid", report.version);
		ImGui::Text("ROM: %u bytes, hash %016llX", unsigned(m.rom.size), static_cast<unsigned long long>(m.rom.hash));
		ImGui::Text("Model: %s (%u) | %s (%u)", hardware_model_name(model), unsigned(m.model),
			compatibility_name(m.compatibility), unsigned(m.compatibility));
		ImGui::Text("Mapper: %02X | State schema: %u | Entry phase: %u", unsigned(m.mapper), unsigned(m.schema), unsigned(m.phase));
		ImGui::Text("Initial guest payload: %llu bytes", static_cast<unsigned long long>(m.initial.size()));
		ImGui::Text("Duration: %d guest frames / %llu dots", count, static_cast<unsigned long long>(dots));
		if (m.model <= uint8_t(hardware_model::sgb1))
			ImGui::Text("Guest oscillator time: %.3f s", double(dots) / hardware_clock_hz(model));
		ImGui::Text("Final guest hash: %016llX", static_cast<unsigned long long>(m.final_hash));
		ImGui::TextWrapped("Initial guest state and final-state hash are not verified here. Verification requires playback with a matching ROM and configuration.");
		if (m.sgb)
			ImGui::Text("SGB controller records: %u frames", unsigned(report.input_frames.size()));
		else ImGui::Text("Digital transitions: %llu across %u frames",
			static_cast<unsigned long long>(report.digital_transitions), unsigned(report.input_frames.size()));
		if (m.has_motion()) ImGui::Text("MBC7 raw samples: %u", unsigned(report.motion_samples));
		if (m.camera_image && ImGui::CollapsingHeader("Embedded static Camera source"))
		{
			ImGui::Text("%u x %u luminance | Hash %016llX", gb_camera_width, gb_camera_height,
				static_cast<unsigned long long>(*report.camera_hash));
			draw_camera(*m.camera_image);
		}

		ImGui::Separator();
		ImGui::BeginDisabled(!controls);
		ImGui::SetNextItemWidth(125.f);
		ImGui::InputInt("Frame", &frame_);
		frame_ = (std::clamp)(frame_, 1, count);
		ImGui::SameLine();
		ImGui::Text("of %d", count);
		ImGui::BeginDisabled(frame_ == 1);
		if (ImGui::Button("Previous")) --frame_;
		ImGui::EndDisabled();
		ImGui::SameLine();
		ImGui::BeginDisabled(frame_ == count);
		if (ImGui::Button("Next")) ++frame_;
		ImGui::EndDisabled();
		const auto index = size_t(frame_ - 1);
		const auto prev = std::lower_bound(report.input_frames.begin(), report.input_frames.end(), index);
		const auto next = std::upper_bound(report.input_frames.begin(), report.input_frames.end(), index);
		ImGui::BeginDisabled(prev == report.input_frames.begin());
		if (ImGui::Button("Previous button record") && prev != report.input_frames.begin())
			frame_ = int(*(prev - 1)) + 1;
		ImGui::EndDisabled();
		ImGui::SameLine();
		ImGui::BeginDisabled(next == report.input_frames.end());
		if (ImGui::Button("Next button record") && next != report.input_frames.end())
			frame_ = int(*next) + 1;
		ImGui::EndDisabled();
		ImGui::EndDisabled();

		const auto& f = m.frames[size_t(frame_ - 1)];
		ImGui::Text("Boundary: %llu guest dots", static_cast<unsigned long long>(f.dots));
		if (f.motion) ImGui::Text("MBC7: X=%04X (%u), Y=%04X (%u)", unsigned(f.motion->x),
			unsigned(f.motion->x), unsigned(f.motion->y), unsigned(f.motion->y));
		if (f.changes.empty())
			ImGui::TextUnformatted(m.sgb ? "No controller record; previous masks retained." : "No recorded digital transitions.");
		else if (m.sgb)
		{
			for (size_t p = 0; p < f.changes.size(); ++p)
			{
				std::string held;
				for (unsigned b = 0; b < 8; ++b)
					if (f.changes[p] & (1u << b))
					{
						if (!held.empty()) held += ", ";
						held += buttons[b];
					}
				ImGui::Text("P%u: %02X | %s", unsigned(p + 1), unsigned(f.changes[p]),
					held.empty() ? "None" : held.c_str());
			}
		}
		else
		{
			ImGui::Text("%u ordered transitions", unsigned(f.changes.size()));
			if (ImGui::BeginChild("##movie-transitions", ImVec2(0, 130), ImGuiChildFlags_Borders))
			{
				ImGuiListClipper clipper;
				clipper.Begin(int(f.changes.size()));
				while (clipper.Step())
					for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i)
					{
						const auto change = f.changes[size_t(i)];
						ImGui::Text("%4d  %s %s", i + 1, buttons[change & 7], change & 8 ? "pressed" : "released");
					}
			}
			ImGui::EndChild();
		}
	}
};
