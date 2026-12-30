#pragma once

#include <SDL3/SDL.h>
#include <imgui.h>
#include <imgui_impl_sdl3.h>
#include <imgui_impl_sdlgpu3.h>
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>
#include "gfx.h"
#include "ppu.h"
#include "sgb.h"

// Main-thread only, primary SDL_GPU frontend. SDL_Renderer remains the fallback.
// A single device backs the emulator and every ImGui-created viewport.
// The emulator's worker never holds a GPU object or calls SDL_GPU.
class frontend_sdl_gpu
{
	SDL_GPUDevice* device = nullptr;
	SDL_Window* window = nullptr;
	SDL_GPUTexture* lcd = nullptr;
	SDL_GPUTransferBuffer* transfer = nullptr;
	SDL_GPUSampler* nearest = nullptr;
	bool claimed = false, platform = false, renderer = false;
	std::vector<SDL_WindowID> decorated_windows;
	SDL_WindowID preferences_window = 0;
	ImGuiID preferences_native_viewport = 0;
	bool preferences_modal = false, preferences_modal_attempted = false;
	std::string failure;
	static constexpr Uint32 lcd_bytes = LCD_PIXELS_WIDTH * LCD_PIXELS_HEIGHT * 4;
	static constexpr Uint32 sgb_bytes = sgb::width * sgb::height * 4;

	bool fail(const char* operation)
	{
		failure = operation;
		const char* error = SDL_GetError();
		if (error && *error) { failure += ": "; failure += error; }
		return false;
	}

	static void set_nearest(const ImDrawList*, const ImDrawCmd* cmd)
	{
		auto* state = static_cast<ImGui_ImplSDLGPU3_RenderState*>(ImGui::GetPlatformIO().Renderer_RenderState);
		if (state) state->SamplerCurrent = static_cast<SDL_GPUSampler*>(cmd->UserCallbackData);
	}

	static void restore_sampler(const ImDrawList*, const ImDrawCmd*)
	{
		auto* state = static_cast<ImGui_ImplSDLGPU3_RenderState*>(ImGui::GetPlatformIO().Renderer_RenderState);
		if (state) state->SamplerCurrent = state->SamplerDefault;
	}

public:
	bool active() const { return renderer; }
	const std::string& error() const { return failure; }
	const char* driver() const
	{
		const char* name = device ? SDL_GetGPUDeviceDriver(device) : nullptr;
		return name ? name : "unknown";
	}

	// Caller retains its existing renderer until this transaction succeeds.
	// The window is borrowed; shutdown releases the claim, not the window.
	bool init(SDL_Window* candidate)
	{
		window = candidate;
		const char* video = SDL_GetCurrentVideoDriver();
		if (!video || std::strcmp(video, "wayland") == 0)
		{
			failure = "Independent ImGui viewports are unavailable on this video backend.";
			return false;
		}
		device = SDL_CreateGPUDevice(SDL_GPU_SHADERFORMAT_SPIRV | SDL_GPU_SHADERFORMAT_DXIL |
			SDL_GPU_SHADERFORMAT_MSL | SDL_GPU_SHADERFORMAT_METALLIB, false, nullptr);
		if (!device) return fail("Could not create an SDL_GPU device");
		claimed = SDL_ClaimWindowForGPUDevice(device, window);
		if (!claimed) return fail("Could not claim the GPU window");

		SDL_GPUTextureCreateInfo texture_info{};
		texture_info.type = SDL_GPU_TEXTURETYPE_2D;
		texture_info.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
		texture_info.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER;
		texture_info.width = sgb::width;
		texture_info.height = sgb::height;
		texture_info.layer_count_or_depth = 1;
		texture_info.num_levels = 1;
		texture_info.sample_count = SDL_GPU_SAMPLECOUNT_1;
		lcd = SDL_CreateGPUTexture(device, &texture_info);
		if (!lcd) return fail("Could not create the GPU LCD texture");
		SDL_GPUTransferBufferCreateInfo transfer_info{};
		transfer_info.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
		transfer_info.size = sgb_bytes;
		transfer = SDL_CreateGPUTransferBuffer(device, &transfer_info);
		if (!transfer) return fail("Could not create the GPU LCD transfer buffer");
		SDL_GPUSamplerCreateInfo sampler_info{};
		sampler_info.min_filter = sampler_info.mag_filter = SDL_GPU_FILTER_NEAREST;
		sampler_info.mipmap_mode = SDL_GPU_SAMPLERMIPMAPMODE_NEAREST;
		sampler_info.address_mode_u = sampler_info.address_mode_v = sampler_info.address_mode_w = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
		nearest = SDL_CreateGPUSampler(device, &sampler_info);
		if (!nearest) return fail("Could not create the nearest-neighbor GPU sampler");

		auto& io = ImGui::GetIO();
		io.ConfigFlags |= ImGuiConfigFlags_ViewportsEnable;
		platform = ImGui_ImplSDL3_InitForSDLGPU(window);
		if (!platform) return fail("Could not initialize the SDL3 ImGui platform backend");
		if (!(io.BackendFlags & ImGuiBackendFlags_PlatformHasViewports))
		{
			failure = "This SDL video backend does not support ImGui platform viewports.";
			return false;
		}
		ImGui_ImplSDLGPU3_InitInfo info{};
		info.Device = device;
		info.ColorTargetFormat = SDL_GetGPUSwapchainTextureFormat(device, window);
		if (info.ColorTargetFormat == SDL_GPU_TEXTUREFORMAT_INVALID) return fail("Could not determine the GPU swapchain format");
		info.MSAASamples = SDL_GPU_SAMPLECOUNT_1;
		info.SwapchainComposition = SDL_GPU_SWAPCHAINCOMPOSITION_SDR;
		info.PresentMode = SDL_GPU_PRESENTMODE_VSYNC;
		// Avoid an additional host-side vsync wait when immediate presentation
		// is available; the worker's existing frame pacing is unchanged.
		if (SDL_WindowSupportsGPUPresentMode(device, window, SDL_GPU_PRESENTMODE_IMMEDIATE))
			SDL_SetGPUSwapchainParameters(device, window, info.SwapchainComposition, SDL_GPU_PRESENTMODE_IMMEDIATE);
		// Use the portable VSYNC mode for secondary windows, which may be on
		// another display with different presentation capabilities.
		renderer = ImGui_ImplSDLGPU3_Init(&info);
		if (!renderer) return fail("Could not initialize the ImGui SDL_GPU backend");
		if (!(io.BackendFlags & ImGuiBackendFlags_RendererHasViewports))
		{
			failure = "The ImGui SDL_GPU renderer does not support viewports.";
			return false;
		}
		failure.clear();
		gfx_enable_gpu_viewers(device, nearest);
		return true;
	}

	// The normal PPU presentation path supplies RGBA8 from its reader slot.
	bool upload(const uint8_t* rgba, size_t bytes)
	{
		if (bytes != lcd_bytes && bytes != sgb_bytes) return fail("Invalid GPU LCD upload size");
		const Uint32 width = bytes == sgb_bytes ? sgb::width : LCD_PIXELS_WIDTH;
		const Uint32 height = bytes == sgb_bytes ? sgb::height : LCD_PIXELS_HEIGHT;
		void* mapped = SDL_MapGPUTransferBuffer(device, transfer, true);
		if (!mapped) return fail("Could not map the GPU LCD transfer buffer");
		std::memcpy(mapped, rgba, bytes);
		SDL_UnmapGPUTransferBuffer(device, transfer);
		auto* command = SDL_AcquireGPUCommandBuffer(device);
		if (!command) return fail("Could not acquire an LCD upload command buffer");
		auto* copy = SDL_BeginGPUCopyPass(command);
		if (!copy)
		{
			SDL_CancelGPUCommandBuffer(command);
			return fail("Could not begin the GPU LCD copy pass");
		}
		SDL_GPUTextureTransferInfo source{};
		source.transfer_buffer = transfer;
		source.pixels_per_row = width;
		source.rows_per_layer = height;
		SDL_GPUTextureRegion destination{};
		destination.texture = lcd;
		destination.w = width;
		destination.h = height;
		destination.d = 1;
		SDL_UploadToGPUTexture(copy, &source, &destination, true);
		SDL_EndGPUCopyPass(copy);
		if (!SDL_SubmitGPUCommandBuffer(command)) return fail("Could not submit the GPU LCD upload");
		return true;
	}

	void draw_lcd(ImDrawList* list, ImVec2 min, ImVec2 max, ImVec2 uv0, ImVec2 uv1) const
	{
		// v1.92.5's backend samples user textures linearly by default. Change
		// only this LCD draw and restore the font/UI sampler immediately.
		list->AddCallback(set_nearest, nearest);
		list->AddImage(static_cast<ImTextureID>(reinterpret_cast<uintptr_t>(lcd)), min, max, uv0, uv1);
		list->AddCallback(restore_sampler, nullptr);
	}

	bool present(ImDrawData* draw)
	{
		if (!failure.empty()) return false;
		if (draw->DisplaySize.x <= 0 || draw->DisplaySize.y <= 0) return true;
		auto* command = SDL_AcquireGPUCommandBuffer(device);
		if (!command) return fail("Could not acquire a GPU render command buffer");
		// Upload ImGui vertices/indices before acquiring the swapchain image.
		ImGui_ImplSDLGPU3_PrepareDrawData(draw, command);
		SDL_GPUTexture* target = nullptr;
		if (!SDL_AcquireGPUSwapchainTexture(command, window, &target, nullptr, nullptr))
		{
			SDL_CancelGPUCommandBuffer(command);
			return fail("Could not acquire the GPU swapchain image");
		}
		// A minimized window or exhausted swapchain can have no image. Still
		// submit the uploads and let the independent Preferences window run.
		if (target)
		{
			SDL_GPUColorTargetInfo color{};
			color.texture = target;
			color.clear_color = {0.f, 0.f, 0.f, 1.f};
			color.load_op = SDL_GPU_LOADOP_CLEAR;
			color.store_op = SDL_GPU_STOREOP_STORE;
			auto* pass = SDL_BeginGPURenderPass(command, &color, 1, nullptr);
			if (!pass)
			{
				SDL_SubmitGPUCommandBuffer(command); // acquired images must be submitted
				return fail("Could not begin the GPU render pass");
			}
			ImGui_ImplSDLGPU3_RenderDrawData(draw, command, pass);
			SDL_EndGPURenderPass(pass);
		}
		if (!SDL_SubmitGPUCommandBuffer(command)) return fail("Could not present the GPU frame");
		return true;
	}

	bool owns(SDL_WindowID id) const
	{
		if (!active() || !id || !ImGui::GetCurrentContext()) return false;
		const auto* viewport = ImGui::FindViewportByPlatformHandle(reinterpret_cast<void*>(static_cast<uintptr_t>(id)));
		return viewport && viewport != ImGui::GetMainViewport();
	}

	void set_viewport_icons()
	{
		std::vector<SDL_WindowID> current;
		for (const auto* viewport : ImGui::GetPlatformIO().Viewports)
		{
			if (viewport == ImGui::GetMainViewport() || !viewport->PlatformHandle) continue;
			const auto id = static_cast<SDL_WindowID>(reinterpret_cast<uintptr_t>(viewport->PlatformHandle));
			if (auto* child = SDL_GetWindowFromID(id))
			{
				if (std::find(decorated_windows.begin(), decorated_windows.end(), id) == decorated_windows.end())
					gfx_set_window_icon(child);
				current.push_back(id);
			}
		}
		decorated_windows.swap(current);
	}

	SDL_WindowID preferences_window_id() const { return preferences_window; }

	// If the ImGui modal merges back into the main viewport (or closes),
	// release the native modal relationship before its old child is gone.
	void prepare_preferences_modal(ImGuiID id)
	{
		if (preferences_window && id != preferences_native_viewport) clear_preferences_modal(id == 0);
	}

	// Set modality only on this child, not SDL_WINDOW_ALWAYS_ON_TOP:
	// other applications must remain focusable. The event router also
	// redirects focus if the desktop declines the native modal hint.
	void sync_preferences_modal(ImGuiID id)
	{
		auto* viewport = id ? ImGui::FindViewportByID(id) : nullptr;
		const SDL_WindowID next = viewport && viewport != ImGui::GetMainViewport() ?
			static_cast<SDL_WindowID>(reinterpret_cast<uintptr_t>(viewport->PlatformHandle)) : 0;
		if (next != preferences_window)
		{
			clear_preferences_modal(false);
			preferences_window = next;
			preferences_native_viewport = id;
		}
		auto* child = next ? SDL_GetWindowFromID(next) : nullptr;
		// ImGui may create the secondary viewport in the middle of a
		// title-bar drag. Changing native ownership/focus at that point
		// may break mouse capture. Defer modality until the button is up.
		if (!child || preferences_modal_attempted || ImGui::IsAnyMouseDown()) return;
		preferences_modal_attempted = true;
		const bool parented = SDL_GetWindowParent(child) == window || SDL_SetWindowParent(child, window);
		preferences_modal = parented && SDL_SetWindowModal(child, true);
		// In case a newly created diagnostic took focus during the same
		// platform update, only redirect focus from this application.
		if (auto* focused = SDL_GetKeyboardFocus())
		{
			const auto focused_id = SDL_GetWindowID(focused);
			if (focused == window || gfx_is_gpu_viewer_window(focused_id))
				SDL_RaiseWindow(child);
		}
	}

	void clear_preferences_modal(bool restore_main_focus = true)
	{
		auto* child = preferences_window ? SDL_GetWindowFromID(preferences_window) : nullptr;
		const bool restore_focus = child && SDL_GetKeyboardFocus() == child;
		if (child && preferences_modal) SDL_SetWindowModal(child, false);
		preferences_window = 0;
		preferences_native_viewport = 0;
		preferences_modal = preferences_modal_attempted = false;
		if (restore_main_focus && restore_focus && window) SDL_RaiseWindow(window);
	}

	void refocus_preferences(SDL_WindowID from) const
	{
		// An in-window ImGui modal lives in the primary SDL window.
		auto* target = preferences_window ? SDL_GetWindowFromID(preferences_window) : window;
		auto* focused = SDL_GetKeyboardFocus();
		// Deferred events can arrive after switching to another app.
		// Never pull focus back from another application's window.
		if (target && focused && SDL_GetWindowID(focused) == from && focused != target)
			SDL_RaiseWindow(target);
	}

	// Must run while the ImGui context and borrowed window still exist.
	// Also handles partial initialization before falling back to SDL_Renderer.
	void shutdown()
	{
		clear_preferences_modal();
		if (device) SDL_WaitForGPUIdle(device);
		if (renderer) gfx_disable_gpu_viewers();
		if (renderer && platform) ImGui::DestroyPlatformWindows();
		if (renderer) ImGui_ImplSDLGPU3_Shutdown();
		if (platform) ImGui_ImplSDL3_Shutdown();
		if (ImGui::GetCurrentContext()) ImGui::GetIO().ConfigFlags &= ~ImGuiConfigFlags_ViewportsEnable;
		if (nearest) SDL_ReleaseGPUSampler(device, nearest);
		if (transfer) SDL_ReleaseGPUTransferBuffer(device, transfer);
		if (lcd) SDL_ReleaseGPUTexture(device, lcd);
		if (claimed) SDL_ReleaseWindowFromGPUDevice(device, window);
		if (device) SDL_DestroyGPUDevice(device);
		device = nullptr; window = nullptr; lcd = nullptr; transfer = nullptr; nearest = nullptr;
		claimed = platform = renderer = false;
		decorated_windows.clear();
	}
};
