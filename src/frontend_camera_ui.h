#pragma once

#include "gb_camera.h"
#include <SDL3/SDL.h>
#include <imgui.h>
#include <algorithm>
#include <memory>
#include <string>
#include <vector>

// The SDL camera and decoded host surfaces belong exclusively to the
// frontend. Only an immutable 128x112 luminance frame crosses to the core.
class frontend_camera_ui
{
public:
	bool visible = false;

	void close()
	{
		visible = false;
		if (camera_) use_test_card();
		close_devices();
	}

	void reset()
	{
		close();
		use_test_card();
		error_.clear();
	}

	bool load(const std::string& path, std::string& error)
	{
		auto* surface = SDL_LoadBMP(path.c_str());
#if SDL_VERSION_ATLEAST(3, 4, 0)
		if (!surface) surface = SDL_LoadPNG(path.c_str());
#endif
		if (!surface) { error = SDL_GetError(); return false; }
		auto image = normalize(surface);
		SDL_DestroySurface(surface);
		if (!image) { error = "Could not convert the image to luminance."; return false; }
		if (!gb_camera_set_source(std::move(image)))
		{
			error = "The Camera source is locked by an input movie.";
			return false;
		}
		stop_camera();
		source_name_ = "Image file";
		error_.clear();
		return true;
	}

	void tick()
	{
		if (!camera_) return;
		const auto permission = SDL_GetCameraPermissionState(camera_);
		if (permission == SDL_CAMERA_PERMISSION_STATE_DENIED)
		{
			use_test_card();
			error_ = "Camera permission denied.";
			return;
		}
		if (permission != SDL_CAMERA_PERMISSION_STATE_APPROVED) return;
		// Nonblocking; drain queued frames, with a bound to avoid starving UI.
		for (unsigned i = 0; i < 4; ++i)
		{
			auto* surface = SDL_AcquireCameraFrame(camera_, nullptr);
			if (!surface) break;
			auto image = normalize(surface);
			SDL_ReleaseCameraFrame(camera_, surface);
			if (image)
			{
				if (gb_camera_set_source(std::move(image), true))
				{
					source_name_ = "Camera";
					error_.clear();
				}
			}
			else error_ = "Could not convert camera frame.";
		}
	}

	void device_removed(SDL_CameraID id)
	{
		if (camera_ && device_ == id)
		{
			use_test_card();
			error_ = "Camera disconnected.";
		}
		if (initialized_) refresh_devices();
	}

	void draw(bool controls, bool available, bool& choose_file)
	{
		if (!visible) return;
		ImGui::SetNextWindowSize(ImVec2(355, 362), ImGuiCond_FirstUseEver);
		if (ImGui::Begin("Game Boy Camera input", &visible, ImGuiWindowFlags_NoSavedSettings))
		{
			const bool movie_locked = gb_camera_movie_source_locked();
			ImGui::BeginDisabled(!controls || !available || movie_locked);
			if (ImGui::Button("Test card")) { use_test_card(); error_.clear(); }
			ImGui::SameLine();
			if (ImGui::Button("Load image...")) choose_file = true;
			if (ImGui::Button("Find cameras"))
			{
				if (!initialized_)
				{
					initialized_ = SDL_InitSubSystem(SDL_INIT_CAMERA);
					if (!initialized_) error_ = SDL_GetError();
				}
				if (initialized_) refresh_devices();
			}
			if (initialized_)
			{
				ImGui::SameLine();
				if (ImGui::BeginCombo("##webcam", camera_ ? "Active camera" : "Choose camera"))
				{
					for (const auto& device : devices_)
					{
						ImGui::PushID(int(device.id));
						if (ImGui::Selectable(device.name.c_str(), camera_ && device_ == device.id)) start_camera(device.id);
						ImGui::PopID();
					}
					ImGui::EndCombo();
				}
			}
			ImGui::EndDisabled();
			ImGui::Text("Source: %s", movie_locked ? "Input movie (locked)" : source_name_.c_str());
			if (!error_.empty()) ImGui::TextWrapped("%s", error_.c_str());
			ImGui::TextUnformatted("Preview (before cartridge processing)");
			const auto image = gb_camera_source();
			// A small source preview is shared by the GPU and compatibility
			// renderer. Average 2x2 samples; no additional texture or context.
			const auto pos = ImGui::GetCursorScreenPos();
			const float scale = (std::min)(4.f, ImGui::GetContentRegionAvail().x / 64.f);
			if (scale > 0)
			{
				auto* draw = ImGui::GetWindowDrawList();
				for (unsigned y = 0; y < 56; ++y)
					for (unsigned x = 0; x < 64; ++x)
					{
						const unsigned offset = y * 2 * gb_camera_width + x * 2;
						const unsigned shade = (unsigned((*image)[offset]) + (*image)[offset + 1] +
							(*image)[offset + gb_camera_width] + (*image)[offset + gb_camera_width + 1]) / 4;
						draw->AddRectFilled(ImVec2(pos.x + x * scale, pos.y + y * scale),
							ImVec2(pos.x + (x + 1) * scale, pos.y + (y + 1) * scale),
							IM_COL32(shade, shade, shade, 255));
					}
				ImGui::Dummy(ImVec2(64 * scale, 56 * scale));
			}
			ImGui::TextWrapped("Take and save photos inside the game.");
		}
		ImGui::End();
		if (!visible) close();
	}

private:
	struct camera_device { SDL_CameraID id; std::string name; };
	SDL_Camera* camera_ = nullptr;
	SDL_CameraID device_ = 0;
	bool initialized_ = false;
	std::vector<camera_device> devices_;
	std::string source_name_ = "Test card", error_;

	void stop_camera()
	{
		if (camera_) SDL_CloseCamera(camera_);
		camera_ = nullptr;
		device_ = 0;
	}

	void use_test_card()
	{
		if (!gb_camera_set_source({})) return;
		stop_camera();
		source_name_ = "Test card";
	}

	void close_devices()
	{
		devices_.clear();
		if (initialized_) SDL_QuitSubSystem(SDL_INIT_CAMERA);
		initialized_ = false;
	}

	void refresh_devices()
	{
		devices_.clear();
		int count = 0;
		auto* ids = SDL_GetCameras(&count);
		if (ids)
		{
			for (int i = 0; i < count; ++i)
			{
				const char* name = SDL_GetCameraName(ids[i]);
				devices_.push_back({ids[i], name ? name : "Camera"});
			}
			SDL_free(ids);
		}
		error_ = devices_.empty() ? "No cameras available." : "";
	}

	void start_camera(SDL_CameraID id)
	{
		// Mark the live source before opening the device. Even a device
		// awaiting permission or its first frame is not a static source.
		if (!gb_camera_set_source({}, true))
		{
			error_ = "The Camera source is locked by an input movie.";
			return;
		}
		stop_camera();
		SDL_CameraSpec spec{};
		spec.format = SDL_PIXELFORMAT_RGBA32;
		spec.colorspace = SDL_COLORSPACE_SRGB;
		spec.width = 640;
		spec.height = 480;
		spec.framerate_numerator = 30;
		spec.framerate_denominator = 1;
		camera_ = SDL_OpenCamera(id, &spec);
		if (!camera_) { error_ = SDL_GetError(); use_test_card(); return; }
		device_ = id;
		source_name_ = "Test card (waiting for camera)";
		error_.clear();
	}

	static std::shared_ptr<const gb_camera_image> normalize(SDL_Surface* surface)
	{
		// Center crop to the sensor aspect ratio without distorting faces.
		// SDL requests byte-order-independent RGBA, then sample luminance.
		auto* rgba = SDL_ConvertSurface(surface, SDL_PIXELFORMAT_RGBA32);
		if (!rgba) return {};
		auto result = std::make_shared<gb_camera_image>();
		if (rgba->w <= 0 || rgba->h <= 0 || !SDL_LockSurface(rgba))
		{
			SDL_DestroySurface(rgba);
			return {};
		}
		const int w = rgba->w, h = rgba->h;
		const int crop_w = int((std::min)(int64_t(w), int64_t(h) * gb_camera_width / gb_camera_height));
		const int crop_h = int((std::min)(int64_t(h), int64_t(w) * gb_camera_height / gb_camera_width));
		const int left = (w - crop_w) / 2, top = (h - crop_h) / 2;
		for (unsigned y = 0; y < gb_camera_height; ++y)
			for (unsigned x = 0; x < gb_camera_width; ++x)
			{
				const int sx = left + int(int64_t(x) * crop_w / gb_camera_width);
				const int sy = top + int(int64_t(y) * crop_h / gb_camera_height);
				const auto* p = static_cast<const uint8_t*>(rgba->pixels) + size_t(sy) * rgba->pitch + size_t(sx) * 4;
				(*result)[y * gb_camera_width + x] = uint8_t((77 * p[0] + 150 * p[1] + 29 * p[2]) >> 8);
			}
		SDL_UnlockSurface(rgba);
		SDL_DestroySurface(rgba);
		return result;
	}
};
