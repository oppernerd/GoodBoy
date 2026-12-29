#pragma once
#ifdef GOODBOY_EXPERIMENTAL_SDL_GPU

#include <imgui.h>
#include <imgui_impl_sdlgpu3.h>
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <new>
#include <string>
#include <vector>
#include <functional>
#include "presentation.h"

// Native diagnostic widgets live on the SDL presentation thread.
// PPU/APU labels and images are retained from an immutable snapshot, so
// paused viewers remain interactive without running guest clocks.
struct gfx_gpu_viewer
{
	std::string title;
	unsigned texture_width = 0, texture_height = 0;
	SDL_GPUTexture* texture = nullptr;
	SDL_GPUTransferBuffer* transfer = nullptr;
	std::vector<uint8_t> upload_rgba;
	ImGuiID viewport_id = 0;
	SDL_WindowID window_id = 0;
	bool texture_valid = false;
	bool close_requested = false;
	bool first_draw = true;
	std::function<void()> draw;
	enum class diagnostic { none, ppu, apu } diagnostic_type = diagnostic::none;
	std::vector<debug_presentation_frame::label> labels;
	bool bank1 = false;
	bool full_scanline_height = false; // Presentation only; never part of a PPU snapshot.
	unsigned bank = 0;
	uint8_t mutes = 0;
	int action = -1;
};

// Only the presentation thread sets these; the GPU and sampler are borrowed
// from the frontend. Neither the worker nor the hardware state owns them.
static SDL_GPUDevice* viewer_device = nullptr;
static SDL_GPUSampler* viewer_sampler = nullptr;
static std::vector<gfx_context*> gpu_viewers;

static void release_viewer_texture(gfx_gpu_viewer& viewer)
{
	if (viewer.transfer) SDL_ReleaseGPUTransferBuffer(viewer_device, viewer.transfer);
	if (viewer.texture) SDL_ReleaseGPUTexture(viewer_device, viewer.texture);
	viewer.transfer = nullptr;
	viewer.texture = nullptr;
	viewer.texture_valid = false;
}

static bool create_viewer_texture(gfx_gpu_viewer& viewer)
{
	// CPU and memory views have no image plane.
	if (viewer.texture_width == 1 && viewer.texture_height == 1) return true;
	SDL_GPUTextureCreateInfo texture{};
	texture.type = SDL_GPU_TEXTURETYPE_2D;
	texture.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
	texture.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER;
	texture.width = viewer.texture_width;
	texture.height = viewer.texture_height;
	texture.layer_count_or_depth = texture.num_levels = 1;
	texture.sample_count = SDL_GPU_SAMPLECOUNT_1;
	viewer.texture = SDL_CreateGPUTexture(viewer_device, &texture);
	if (!viewer.texture) return false;
	SDL_GPUTransferBufferCreateInfo transfer{};
	transfer.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
	transfer.size = Uint32(viewer.texture_width * viewer.texture_height * 4);
	viewer.transfer = SDL_CreateGPUTransferBuffer(viewer_device, &transfer);
	if (viewer.transfer) return true;
	release_viewer_texture(viewer);
	return false;
}

static gfx_gpu_viewer* create_gpu_viewer(const char* title,
	unsigned texture_width, unsigned texture_height)
{
	auto* viewer = new (std::nothrow) gfx_gpu_viewer;
	if (!viewer) return nullptr;
	viewer->title = title;
	viewer->texture_width = texture_width;
	viewer->texture_height = texture_height;
	if (create_viewer_texture(*viewer)) return viewer;
	delete viewer;
	return nullptr;
}

static bool upload_viewer_pixels(gfx_gpu_viewer& viewer, const uint8_t* pixels, unsigned width, unsigned height)
{
	viewer.texture_valid = false;
	if (!viewer.texture || !viewer.transfer || width != viewer.texture_width ||
		!height || height > viewer.texture_height) return false;
	void* mapped = SDL_MapGPUTransferBuffer(viewer_device, viewer.transfer, true);
	if (!mapped) return false;
	std::memcpy(mapped, pixels, size_t(width) * height * 4);
	SDL_UnmapGPUTransferBuffer(viewer_device, viewer.transfer);
	auto* command = SDL_AcquireGPUCommandBuffer(viewer_device);
	if (!command) return false;
	auto* copy = SDL_BeginGPUCopyPass(command);
	if (!copy)
	{
		SDL_CancelGPUCommandBuffer(command);
		return false;
	}
	SDL_GPUTextureTransferInfo source{};
	source.transfer_buffer = viewer.transfer;
	source.pixels_per_row = width;
	source.rows_per_layer = height;
	SDL_GPUTextureRegion destination{};
	destination.texture = viewer.texture;
	destination.w = width;
	destination.h = height;
	destination.d = 1;
	SDL_UploadToGPUTexture(copy, &source, &destination, true);
	SDL_EndGPUCopyPass(copy);
	viewer.texture_valid = SDL_SubmitGPUCommandBuffer(command);
	return viewer.texture_valid;
}

static void viewer_nearest(const ImDrawList*, const ImDrawCmd*)
{
	auto* state = static_cast<ImGui_ImplSDLGPU3_RenderState*>(ImGui::GetPlatformIO().Renderer_RenderState);
	if (state) state->SamplerCurrent = viewer_sampler;
}
static void viewer_restore_sampler(const ImDrawList*, const ImDrawCmd*)
{
	auto* state = static_cast<ImGui_ImplSDLGPU3_RenderState*>(ImGui::GetPlatformIO().Renderer_RenderState);
	if (state) state->SamplerCurrent = state->SamplerDefault;
}

// A region of the existing snapshot, without the old SDL text overlays.
// Nearest sampling is scoped to the image; ImGui keeps its normal font sampler.
static void draw_viewer_image(gfx_gpu_viewer& viewer, const SDL_FRect& src, float width, float height)
{
	if (width <= 0 || height <= 0) return;
	const auto pos = ImGui::GetCursorScreenPos();
	if (viewer.texture_valid)
	{
		auto* list = ImGui::GetWindowDrawList();
		list->AddCallback(viewer_nearest, nullptr);
		list->AddImage(static_cast<ImTextureID>(reinterpret_cast<uintptr_t>(viewer.texture)),
			pos, ImVec2(pos.x + width, pos.y + height),
			ImVec2(src.x / viewer.texture_width, src.y / viewer.texture_height),
			ImVec2((src.x + src.w) / viewer.texture_width, (src.y + src.h) / viewer.texture_height));
		list->AddCallback(viewer_restore_sampler, nullptr);
	}
	ImGui::Dummy(ImVec2(width, height));
}

static void viewer_label(const debug_presentation_frame::label& label)
{
	const auto& c = label.color;
	ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(c.r / 255.f, c.g / 255.f, c.b / 255.f, c.a / 255.f));
	ImGui::TextUnformatted(label.text);
	ImGui::PopStyleColor();
}

// Snapshot labels already carry the worker's formatting and colours. The
// coordinates identify sections of the legacy bitmap, not text placement.
static void viewer_labels(const gfx_gpu_viewer& viewer, float y, float x_min = 0, float x_max = 512,
	bool inline_labels = false)
{
	bool first = true;
	for (const auto& label : viewer.labels)
	{
		if (label.y != y || label.x < x_min || label.x >= x_max) continue;
		if (!first && inline_labels) ImGui::SameLine();
		viewer_label(label);
		first = false;
	}
}

static void draw_ppu_viewer(gfx_gpu_viewer& viewer)
{
	if (!viewer.texture_valid) { ImGui::TextUnformatted("Waiting for PPU capture"); return; }
	if (ImGui::BeginTable("ppu images", 2))
	{
		ImGui::TableNextRow();
		ImGui::TableSetColumnIndex(0);
		ImGui::TextUnformatted("BG map (yellow: viewport)");
		const float map = (std::min)(256.f, ImGui::GetContentRegionAvail().x);
		draw_viewer_image(viewer, {0, 0, 256, 256}, map, map);
		ImGui::TableSetColumnIndex(1);
		ImGui::TextUnformatted("VRAM tiles");
		if (viewer.bank1)
		{
			ImGui::SameLine();
			if (ImGui::RadioButton("0", viewer.bank == 0)) viewer.action = 0;
			ImGui::SameLine();
			if (ImGui::RadioButton("1", viewer.bank == 1)) viewer.action = 1;
		}
		const float tiles = (std::min)(256.f, ImGui::GetContentRegionAvail().x);
		draw_viewer_image(viewer, {256, 0, 256, 96}, tiles, tiles * 96.f / 256.f);
		viewer_labels(viewer, 98);
		const float fifo = (std::min)(160.f, tiles);
		ImGui::BeginGroup();
		draw_viewer_image(viewer, {256, 112, 160, 144}, fifo, fifo * 144.f / 160.f);
		ImGui::EndGroup();
		ImGui::SameLine();
		ImGui::BeginGroup();
		for (float y : {120.f, 134.f, 148.f, 162.f, 180.f}) viewer_labels(viewer, y);
		ImGui::EndGroup();
		ImGui::EndTable();
	}
	ImGui::Separator();
	const float width = ImGui::GetContentRegionAvail().x;
	for (const auto& panel : {std::array<float,3>{430, 444, 272}, {616, 630, 458}, {804, 816, 646}})
	{
		viewer_labels(viewer, panel[0]);
		if (panel[0] == 430)
		{
			ImGui::SameLine();
			ImGui::Checkbox("Full scanline height", &viewer.full_scanline_height);
			if (ImGui::IsItemHovered())
				ImGui::SetTooltip("Show all 154 scanlines at native height. Scroll to see the other graphs.");
		}
		viewer_labels(viewer, panel[1], 0, 512, true);
		// Keep the full source rectangle and the same horizontal scale for
		// all three graphs. The optional native-height view preserves each
		// individual scanline when investigating a one-line timing event.
		draw_viewer_image(viewer, {0, panel[2], 512, 154}, width, viewer.full_scanline_height ? 154.f : 112.f);
	}
	for (float y : {830.f, 842.f, 862.f, 874.f}) viewer_labels(viewer, y);
}

static void draw_apu_viewer(gfx_gpu_viewer& viewer)
{
	constexpr const char* names[] = {"SQ1", "SQ2", "Wave", "Noise"};
	if (!viewer.texture_valid) ImGui::TextUnformatted("Waiting for APU capture");
	for (unsigned channel = 0; channel < 4; ++channel)
	{
		ImGui::PushID(int(channel));
		bool muted = (viewer.mutes & (1u << channel)) != 0;
		if (ImGui::Checkbox("Mute", &muted)) viewer.action = int(channel);
		ImGui::SameLine();
		if (viewer.texture_valid)
		{
			// The status text already names the channel; put the mute
			// control on this line instead of repeating the heading.
			viewer_labels(viewer, 4.f + channel * 60);
			viewer_labels(viewer, 14.f + channel * 60);
			// Crop only unused vertical padding (amplitude 0..15, baseline 52).
			draw_viewer_image(viewer, {0, float(channel * 60 + 20), 512, 36}, ImGui::GetContentRegionAvail().x, 36);
		}
		else ImGui::TextUnformatted(names[channel]);
		ImGui::PopID();
	}
	if (!viewer.texture_valid) return;
	ImGui::Separator();
	viewer_labels(viewer, 244);
	draw_viewer_image(viewer, {0, 256, 512, 128}, ImGui::GetContentRegionAvail().x, 128);
	viewer_labels(viewer, 392);
	draw_viewer_image(viewer, {0, 404, 512, 128}, ImGui::GetContentRegionAvail().x, 128);
	viewer_labels(viewer, 538);
}

static void draw_gpu_viewer(gfx_context* ctx, bool controls_allowed)
{
	auto& viewer = *ctx->gpu_viewer;
	ImGuiWindowClass window_class;
	window_class.ViewportFlagsOverrideSet = ImGuiViewportFlags_NoAutoMerge | ImGuiViewportFlags_NoDecoration;
	ImGui::SetNextWindowClass(&window_class);
	const auto* main = ImGui::GetMainViewport();
	const float cascade = 28.f * float(std::find(gpu_viewers.begin(), gpu_viewers.end(), ctx) - gpu_viewers.begin());
	if (ctx->debug_kind == debug_window_kind::none)
		ImGui::SetNextWindowPos(ImVec2(main->Pos.x + 40.f + cascade, main->Pos.y + 40.f + cascade), ImGuiCond_FirstUseEver);
	else if (viewer.first_draw)
	{
		// Explicitly seed each newly opened diagnostic. ImGui retains
		// its own in-memory window object even after a viewer is closed.
		const auto position = restored_debug_position(ctx->debug_kind);
		ImGui::SetNextWindowPos(position ? ImVec2(float(position->x), float(position->y)) :
			ImVec2(main->Pos.x + 40.f + cascade, main->Pos.y + 40.f + cascade), ImGuiCond_Always);
	}
	viewer.first_draw = false;
	ImGui::SetNextWindowSize(ImVec2(float(ctx->fixed_width), float(ctx->fixed_height) + ImGui::GetFrameHeight()), ImGuiCond_Always);
	ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.f);
	bool open = !viewer.close_requested;
	const bool content = ImGui::Begin(viewer.title.c_str(), &open, ImGuiWindowFlags_NoDocking |
		ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings);
	viewer.close_requested = !open;
	viewer.viewport_id = ImGui::GetWindowViewport()->ID;
	viewer.action = -1;
	if (content && open)
	{
		if (viewer.draw) viewer.draw();
		else
		{
			ImGui::BeginDisabled(!controls_allowed);
			// Compact vertical spacing only in the PPU/APU viewers. Keep
			// the stock font, control heights and normal horizontal gaps.
			ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(ImGui::GetStyle().ItemSpacing.x, 2.f));
			if (viewer.diagnostic_type == gfx_gpu_viewer::diagnostic::ppu) draw_ppu_viewer(viewer);
			else if (viewer.diagnostic_type == gfx_gpu_viewer::diagnostic::apu) draw_apu_viewer(viewer);
			ImGui::PopStyleVar();
			ImGui::EndDisabled();
		}
	}
	viewer.draw = {}; // Never retain references to this frame's frontend status.
	ImGui::End();
	ImGui::PopStyleVar();
}

#endif
