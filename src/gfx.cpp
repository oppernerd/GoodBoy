#include "host_console.h"
#include "debug_log.h"
#include "gfx.h"
#include "host_window_icon_data.h"
#include "presentation.h"
#include "apu.h"
#include <cstring>
#include <array>
#include <initializer_list>
#include <stdlib.h>
#include <stdio.h>

// Only the four explicitly identified diagnostic windows participate.
static debug_window_positions debug_positions;
static std::array<gfx_context*, debug_window_keys.size()> positioned_viewers{};

static size_t debug_index(debug_window_kind kind) { return size_t(kind) - 1; }

static bool desktop_positions_supported()
{
	// Wayland deliberately has no application-controlled global placement.
	const char* driver = SDL_GetCurrentVideoDriver();
	return driver && std::strcmp(driver, "wayland") != 0;
}

static bool visible_window_position(host_window_position position)
{
	if (position.x < -window_position_limit || position.x > window_position_limit ||
		position.y < -window_position_limit || position.y > window_position_limit) return false;
	int count = 0;
	auto* displays = SDL_GetDisplays(&count);
	bool visible = false;
	for (int i = 0; displays && i < count; ++i)
	{
		SDL_Rect bounds{};
		if (!SDL_GetDisplayUsableBounds(displays[i], &bounds)) continue;
		// The left part of the title bar must remain reachable. Negative
		// desktop coordinates are valid on monitors left/above the primary.
		if (position.x >= bounds.x && position.y >= bounds.y &&
			int64_t(position.x) + 64 <= int64_t(bounds.x) + bounds.w &&
			int64_t(position.y) + 24 <= int64_t(bounds.y) + bounds.h)
		{ visible = true; break; }
	}
	SDL_free(displays);
	return visible;
}

static std::optional<debug_window_position> restored_debug_position(debug_window_kind kind)
{
	if (kind == debug_window_kind::none || !desktop_positions_supported()) return {};
	const auto position = debug_positions[debug_index(kind)];
	return position && visible_window_position(*position) ? position : std::nullopt;
}

std::optional<host_window_position> gfx_get_window_position(SDL_Window* window)
{
	if (!window || !desktop_positions_supported() || (SDL_GetWindowFlags(window) &
		(SDL_WINDOW_HIDDEN | SDL_WINDOW_MINIMIZED | SDL_WINDOW_MAXIMIZED | SDL_WINDOW_FULLSCREEN))) return {};
	host_window_position position{};
	if (SDL_GetWindowPosition(window, &position.x, &position.y) && visible_window_position(position))
		return position;
	return {};
}

bool gfx_restore_window_position(SDL_Window* window, host_window_position position)
{
	return window && desktop_positions_supported() && visible_window_position(position) &&
		SDL_SetWindowPosition(window, position.x, position.y);
}

static void record_debug_position(gfx_context* ctx)
{
	if (!ctx || ctx->debug_kind == debug_window_kind::none) return;
	if (const auto position = gfx_get_window_position(gfx_viewer_window(ctx)))
		debug_positions[debug_index(ctx->debug_kind)] = position;
}

void gfx_set_debug_positions(const debug_window_positions& positions) { debug_positions = positions; }

debug_window_positions gfx_get_debug_positions()
{
	for (auto* ctx : positioned_viewers) record_debug_position(ctx);
	return debug_positions;
}

void gfx_debug_window_moved(SDL_WindowID id)
{
	if (!id) return;
	for (auto* ctx : positioned_viewers)
		if (ctx && gfx_window_id(ctx) == id) { record_debug_position(ctx); break; }
}

#include "gfx_gpu_viewers.h"

// Keep the opaque texture's four-byte, eight-bit RGB representation. In
// particular, do not choose a 565, indexed, YUV or HDR texture format.
static SDL_PixelFormat gfx_opaque_texture_format(SDL_Renderer* renderer, SDL_Window* window)
{
	const auto* formats = static_cast<const SDL_PixelFormat*>(SDL_GetPointerProperty(
		SDL_GetRendererProperties(renderer), SDL_PROP_RENDERER_TEXTURE_FORMATS_POINTER, nullptr));
	if (!formats) return SDL_PIXELFORMAT_RGBA8888;

	const SDL_PixelFormat window_format = SDL_GetWindowPixelFormat(window);
	SDL_PixelFormat first = SDL_PIXELFORMAT_UNKNOWN;
	for (; *formats != SDL_PIXELFORMAT_UNKNOWN; ++formats)
	{
		switch (*formats)
		{
		case SDL_PIXELFORMAT_XRGB8888:
		case SDL_PIXELFORMAT_RGBX8888:
		case SDL_PIXELFORMAT_XBGR8888:
		case SDL_PIXELFORMAT_BGRX8888:
		case SDL_PIXELFORMAT_ARGB8888:
		case SDL_PIXELFORMAT_RGBA8888:
		case SDL_PIXELFORMAT_ABGR8888:
		case SDL_PIXELFORMAT_BGRA8888:
			if (*formats == window_format) return *formats;
			if (first == SDL_PIXELFORMAT_UNKNOWN) first = *formats;
			break;
		default:
			break;
		}
	}
	return first == SDL_PIXELFORMAT_UNKNOWN ? SDL_PIXELFORMAT_RGBA8888 : first;
}

// Use the original artwork for every SDL window, independently of platform
// packaging. RGBA32 specifies byte order in memory, even on big-endian hosts.
static SDL_Surface* gfx_icon_surface(int size)
{
	auto* surface = SDL_CreateSurface(size, size, SDL_PIXELFORMAT_RGBA32);
	if (!surface) return nullptr;

	const int source_size = size == 16 ? 16 : 32;
	const char* pixels = size == 16 ? host_window_icon_data::pixels16 : host_window_icon_data::pixels32;
	for (int y = 0; y < size; ++y)
	{
		auto* row = static_cast<unsigned char*>(surface->pixels) + y * surface->pitch;
		for (int x = 0; x < size; ++x)
		{
			const char p = pixels[(y * source_size / size) * source_size + x * source_size / size];
			const unsigned index = p <= '9' ? p - '0' : p - 'A' + 10;
			std::memcpy(row + x * 4, host_window_icon_data::palette[index], 4);
		}
	}
	return surface;
}

void gfx_set_window_icon(SDL_Window* window)
{
	auto* icon = gfx_icon_surface(32);
	if (!icon) return;
	// Provide crisp alternate images for small captions and high-DPI displays.
	for (int size : {16, 64, 128})
	{
		if (auto* alternative = gfx_icon_surface(size))
		{
			SDL_AddSurfaceAlternateImage(icon, alternative);
			SDL_DestroySurface(alternative);
		}
	}
	// A window icon is cosmetic; failure must not prevent emulation.
	SDL_SetWindowIcon(window, icon);
	SDL_DestroySurface(icon);
}

gfx_context* gfx_init_gpu_window(int width, int height, const char* title)
{
	auto* ctx = static_cast<gfx_context*>(calloc(1, sizeof(gfx_context)));
	if (!ctx) return nullptr;
	ctx->window = SDL_CreateWindow(title, width, height,
		SDL_WINDOW_HIDDEN | SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY);
	if (!ctx->window)
	{
		free(ctx);
		return nullptr;
	}
	gfx_set_window_icon(ctx->window);
	return ctx;
}

static gfx_context* gfx_init_impl(unsigned int width, unsigned int height, const char* windowTitle,
	unsigned int texture_width, unsigned int texture_height, bool opaque, bool fixed_size, debug_window_kind kind);

gfx_context* gfx_init(unsigned int width, unsigned int height, const char* windowTitle)
{
	return gfx_init(width, height, windowTitle, width, height, false);
}

gfx_context* gfx_init(unsigned int width, unsigned int height, const char* windowTitle,
	unsigned int texture_width, unsigned int texture_height, bool opaque, bool fixed_size)
{
	return gfx_init_impl(width, height, windowTitle, texture_width, texture_height, opaque, fixed_size,
		debug_window_kind::none);
}

static gfx_context* gfx_init_impl(unsigned int width, unsigned int height, const char* windowTitle,
	unsigned int texture_width, unsigned int texture_height, bool opaque, bool fixed_size, debug_window_kind kind)
{
	gfx_context* ctx = (gfx_context*)calloc(1, sizeof(gfx_context));

	if (!ctx)
	{
		errorprintf("GFX Unable to allocate renderer context.\n");
		return NULL;
	}

	// Set the fixed-size hints before the window is mapped. Start the
	// hidden diagnostic window as resizable so disabling resizing also
	// invokes the backend (rather than being an SDL no-op).
	const SDL_WindowFlags flags = fixed_size ? SDL_WINDOW_HIDDEN | SDL_WINDOW_RESIZABLE : 0;
	if (!SDL_CreateWindowAndRenderer(windowTitle, width, height, flags, &ctx->window, &ctx->renderer))
	{
		errorprintf("GFX Unable to initialize Window or Renderer: %s\n", SDL_GetError());
		gfx_destroy(ctx);
		return NULL;
	}

	if (fixed_size)
	{
		ctx->fixed_width = int(width);
		ctx->fixed_height = int(height);
		// Advertise both minimum and maximum size while still hidden
		// and resizable, then explicitly remove the resizable flag.
		if (!SDL_SetWindowMinimumSize(ctx->window, width, height))
			dbgprintf("GFX Could not set fixed minimum window size: %s\n", SDL_GetError());
		if (!SDL_SetWindowMaximumSize(ctx->window, width, height))
			dbgprintf("GFX Could not set fixed maximum window size: %s\n", SDL_GetError());
		if (!SDL_SetWindowResizable(ctx->window, false))
			dbgprintf("GFX Could not disable window resizing: %s\n", SDL_GetError());
	}

	gfx_set_window_icon(ctx->window);

	// Alpha-blended debug textures keep their original RGBA8888 packing.
	const SDL_PixelFormat format = opaque ?
		gfx_opaque_texture_format(ctx->renderer, ctx->window) : SDL_PIXELFORMAT_RGBA8888;
	ctx->texture = SDL_CreateTexture(ctx->renderer, format, SDL_TEXTUREACCESS_STREAMING, texture_width, texture_height);
	if (!ctx->texture && format != SDL_PIXELFORMAT_RGBA8888)
		ctx->texture = SDL_CreateTexture(ctx->renderer, SDL_PIXELFORMAT_RGBA8888, SDL_TEXTUREACCESS_STREAMING, texture_width, texture_height);
	if (!ctx->texture)
	{
		errorprintf("GFX Unable to initialize Texture: %s\n", SDL_GetError());
		gfx_destroy(ctx);
		return NULL;
	}
	SDL_SetTextureScaleMode(ctx->texture, SDL_SCALEMODE_NEAREST);
	// Fully opaque framebuffers opt out of alpha blending.
	if (opaque && !SDL_SetTextureBlendMode(ctx->texture, SDL_BLENDMODE_NONE))
		errorprintf("GFX Unable to disable texture blending: %s\n", SDL_GetError());
	//SDL_SetRenderVSync(ctx->renderer, 1);

	if (const auto position = restored_debug_position(kind))
		SDL_SetWindowPosition(ctx->window, position->x, position->y);
	if (fixed_size && !SDL_ShowWindow(ctx->window))
	{
		errorprintf("GFX Unable to show diagnostic window: %s\n", SDL_GetError());
		gfx_destroy(ctx);
		return nullptr;
	}
	return ctx;
}

// Viewer creation is explicit: gfx_init() always retains its SDL_Renderer
// contract, so other fixed-size windows cannot accidentally get a GPU canvas.
gfx_context* gfx_init_viewer(unsigned width, unsigned height, const char* title,
	unsigned texture_width, unsigned texture_height, debug_window_kind kind)
{
	gfx_context* ctx = nullptr;
	if (viewer_device)
	{
		ctx = static_cast<gfx_context*>(calloc(1, sizeof(gfx_context)));
		if (!ctx) return nullptr;
		ctx->fixed_width = int(width);
		ctx->fixed_height = int(height);
		// Compact native diagnostic layouts. ImGui still scrolls the
		// content if the user selects full-height PPU timing graphs.
		if (texture_width == VRAM_DEBUG_WIDTH && texture_height == PPU_DEBUG_HEIGHT)
		{ ctx->fixed_width = 560; ctx->fixed_height = 810; }
		else if (texture_width == APU_DEBUG_WIDTH && texture_height == APU_DEBUG_HEIGHT)
		{ ctx->fixed_width = 560; ctx->fixed_height = 620; }
		ctx->imgui_viewer = create_gpu_viewer(title, texture_width, texture_height);
		if (!ctx->imgui_viewer)
		{
			free(ctx);
			return nullptr;
		}
		gpu_viewers.push_back(ctx);
	}
	else if (compat_viewers_enabled && ImGui::GetCurrentContext())
	{
		compat_context_scope scope;
		unsigned client_width = width, client_height = height;
		switch (kind)
		{
		case debug_window_kind::ppu: client_width = 560; client_height = 810; break;
		case debug_window_kind::apu: client_width = 560; client_height = 620; break;
		case debug_window_kind::cpu: client_width = 1080; client_height = 640; break;
		case debug_window_kind::memory: client_width = 740; client_height = 610; break;
		default: break;
		}
		ctx = gfx_init_impl(client_width, client_height, title, texture_width, texture_height, true, true, kind);
		if (ctx)
		{
			ctx->imgui_viewer = create_compat_viewer(ctx, title, texture_width, texture_height);
			if (ctx->imgui_viewer) compat_viewers.push_back(ctx);
			else
			{
				dbgprintf("GFX Could not initialize diagnostic ImGui backend; using raw SDL viewer.\n");
				gfx_destroy(ctx);
				ctx = nullptr;
			}
		}
		if (!ctx) ctx = gfx_init_impl(width, height, title, texture_width, texture_height, true, true, kind);
	}
	else
		ctx = gfx_init_impl(width, height, title, texture_width, texture_height, true, true, kind);
	if (ctx && kind != debug_window_kind::none)
	{
		ctx->debug_kind = kind;
		positioned_viewers[debug_index(kind)] = ctx;
		record_debug_position(ctx);
	}
	return ctx;
}

// X11/Wayland window managers can ignore fixed-size hints (especially
// horizontal/vertical maximize). Check the actual client geometry on the
// host presentation thread, including while paused. Never busy-wait on a
// compositor or keep issuing requests for an unchanged rejected geometry.
bool gfx_enforce_fixed_size(gfx_context* ctx)
{
	if (!ctx || !ctx->fixed_width || !ctx->fixed_height) return false;
	// ImGui owns this client's size and reapplies the fixed-size hints.
	if (gfx_is_gpu_viewer(ctx)) return false;

	const auto flags = SDL_GetWindowFlags(ctx->window);
	if (flags & (SDL_WINDOW_HIDDEN | SDL_WINDOW_MINIMIZED)) return false;
	const auto state = flags & (SDL_WINDOW_MAXIMIZED | SDL_WINDOW_FULLSCREEN);
	int width, height;
	if (!SDL_GetWindowSize(ctx->window, &width, &height)) return false;

	if (!state && width == ctx->fixed_width && height == ctx->fixed_height)
	{
		ctx->size_correction_attempts = 0;
		ctx->next_size_correction = 0;
		return false;
	}

	const auto now = SDL_GetTicks();
	if (now < ctx->next_size_correction) return false;
	if (width != ctx->last_wrong_width || height != ctx->last_wrong_height ||
		state != ctx->last_wrong_state)
	{
		ctx->last_wrong_width = width;
		ctx->last_wrong_height = height;
		ctx->last_wrong_state = state;
		ctx->size_correction_attempts = 0;
	}
	if (ctx->size_correction_attempts >= 3) return false;
	++ctx->size_correction_attempts;
	ctx->next_size_correction = now + 250;

	// SDL_SetWindowSize cannot change a fullscreen/maximized window.
	// Leave that state first and let a later iteration handle its
	// asynchronously restored geometry. A horizontal-only maximize may
	// not be represented by SDL_WINDOW_MAXIMIZED, so also try restoring
	// the normal window before requesting an off-size correction.
	if (state & SDL_WINDOW_FULLSCREEN)
		SDL_SetWindowFullscreen(ctx->window, false);
	else
	{
		SDL_RestoreWindow(ctx->window);
		if (!(SDL_GetWindowFlags(ctx->window) & SDL_WINDOW_MAXIMIZED))
			SDL_SetWindowSize(ctx->window, ctx->fixed_width, ctx->fixed_height);
	}
	return true;
}

// The backbuffer is undefined after presentation. Skip initialization
// only when the opaque draw will overwrite every output pixel.
bool gfx_covers_output(const gfx_context* ctx, int width, int height)
{
	SDL_Renderer* renderer = ctx->renderer;
	if (!renderer || !ctx->texture) return false;

	SDL_BlendMode blend;
	if (!SDL_GetTextureBlendMode(ctx->texture, &blend) || blend != SDL_BLENDMODE_NONE)
		return false;

	int output_width, output_height;
	if (!SDL_GetRenderOutputSize(renderer, &output_width, &output_height) ||
		output_width != width || output_height != height)
		return false;

	// A target, logical scaling, viewport or clip can leave pixels untouched.
	SDL_RendererLogicalPresentation logical;
	int logical_width, logical_height;
	float scale_x, scale_y;
	return !SDL_GetRenderTarget(renderer) &&
		SDL_GetRenderLogicalPresentation(renderer, &logical_width, &logical_height, &logical) &&
		logical == SDL_LOGICAL_PRESENTATION_DISABLED &&
		!SDL_RenderViewportSet(renderer) && !SDL_RenderClipEnabled(renderer) &&
		SDL_GetRenderScale(renderer, &scale_x, &scale_y) && scale_x == 1.0f && scale_y == 1.0f;
}

void gfx_clear(gfx_context* ctx, SDL_Color color)
{
	if (ctx->imgui_viewer) return;
	SDL_SetRenderDrawColor(ctx->renderer, color.r, color.g, color.b, color.a);
	SDL_RenderClear(ctx->renderer);
}

void gfx_putpixel(gfx_context* ctx, unsigned int x, unsigned int y, SDL_Color color)
{
	SDL_SetRenderDrawColor(ctx->renderer, color.r, color.g, color.b, color.a);
	SDL_RenderPoint(ctx->renderer, (float)x, (float)y);
}

void gfx_update(gfx_context* ctx)
{
	if (ctx->imgui_viewer) return; // presented by the common ImGui frame
	SDL_RenderPresent(ctx->renderer);
}

void gfx_destroy(gfx_context* ctx)
{
	if (!ctx) return;
	// Native window destruction can pump SDL events as well as ImGui shutdown.
	compat_context_scope scope;
	if (ctx->debug_kind != debug_window_kind::none)
	{
		record_debug_position(ctx);
		positioned_viewers[debug_index(ctx->debug_kind)] = nullptr;
	}
	if (auto* viewer = ctx->imgui_viewer)
	{
		if (viewer->compat_context)
		{
			destroy_compat_viewer(*viewer);
			compat_viewers.erase(std::remove(compat_viewers.begin(), compat_viewers.end(), ctx), compat_viewers.end());
			delete viewer;
			ctx->imgui_viewer = nullptr;
		}
		else
		{
			// SDL defers GPU texture destruction until submitted draws retire.
			release_viewer_texture(*viewer);
			gpu_viewers.erase(std::remove(gpu_viewers.begin(), gpu_viewers.end(), ctx), gpu_viewers.end());
			delete viewer;
			free(ctx);
			return;
		}
	}
	if (ctx->texture) SDL_DestroyTexture(ctx->texture);
	if (ctx->renderer) SDL_DestroyRenderer(ctx->renderer);
	if (ctx->window) SDL_DestroyWindow(ctx->window);
	free(ctx);
}



SDL_Window* gfx_viewer_window(const gfx_context* ctx)
{
	if (!ctx) return nullptr;
	if (gfx_is_gpu_viewer(ctx)) return ctx->imgui_viewer->window_id ? SDL_GetWindowFromID(ctx->imgui_viewer->window_id) : nullptr;
	return ctx->window;
}

SDL_WindowID gfx_window_id(const gfx_context* ctx)
{
	auto* window = gfx_viewer_window(ctx);
	return window ? SDL_GetWindowID(window) : 0;
}

bool gfx_set_logical_presentation(gfx_context* ctx, int width, int height)
{
	if (ctx->imgui_viewer) return true; // Native ImGui widgets need no logical transform.
	return SDL_SetRenderLogicalPresentation(ctx->renderer, width, height, SDL_LOGICAL_PRESENTATION_LETTERBOX);
}

bool gfx_viewer_coordinates(gfx_context* ctx, float x, float y, float* logical_x, float* logical_y)
{
	if (!ctx) return false;
	if (ctx->imgui_viewer) return false; // ImGui handles GPU window input.
	return SDL_RenderCoordinatesFromWindow(ctx->renderer, x, y, logical_x, logical_y);
}

bool gfx_start_text_input(gfx_context* ctx)
{
	auto* window = gfx_viewer_window(ctx);
	return window && SDL_StartTextInput(window);
}

void gfx_stop_text_input(gfx_context* ctx)
{
	if (auto* window = gfx_viewer_window(ctx)) SDL_StopTextInput(window);
}

void gfx_fill_rect(gfx_context* ctx, const SDL_FRect& rect, SDL_Color color)
{
	if (ctx->imgui_viewer) return;
	SDL_SetRenderDrawColor(ctx->renderer, color.r, color.g, color.b, color.a);
	SDL_RenderFillRect(ctx->renderer, &rect);
}

void gfx_text(gfx_context* ctx, float x, float y, SDL_Color color, const char* text)
{
	if (ctx->imgui_viewer) return;
	SDL_SetRenderDrawColor(ctx->renderer, color.r, color.g, color.b, color.a);
	SDL_RenderDebugTextFormat(ctx->renderer, x, y, "%s", text);
}

void gfx_enable_gpu_viewers(SDL_GPUDevice* device, SDL_GPUSampler* sampler)
{
	viewer_device = device;
	viewer_sampler = sampler;
}

void gfx_disable_gpu_viewers()
{
	// The normal shutdown closes every viewer first. Also allow cleanup
	// of any remaining canvas before releasing the borrowed device.
	for (auto* ctx : gpu_viewers) release_viewer_texture(*ctx->imgui_viewer);
	viewer_device = nullptr;
	viewer_sampler = nullptr;
}

bool gfx_is_imgui_viewer(const gfx_context* ctx) { return ctx && ctx->imgui_viewer; }

bool gfx_is_gpu_viewer(const gfx_context* ctx)
{
	return gfx_is_imgui_viewer(ctx) && !ctx->imgui_viewer->compat_context;
}

void gfx_enable_compat_viewers(bool enable) { compat_viewers_enabled = enable; }
bool gfx_compat_viewer_busy() { return compat_context_depth != 0; }

bool gfx_process_compat_viewer_event(SDL_WindowID id, const SDL_Event& event)
{
	if (!id) return false;
	for (auto* ctx : compat_viewers)
	{
		if (gfx_window_id(ctx) != id) continue;
		compat_context_scope scope;
		ImGui::SetCurrentContext(ctx->imgui_viewer->compat_context);
		ImGui_ImplSDL3_ProcessEvent(&event);
		return true;
	}
	return false;
}

void gfx_draw_compat_viewers(bool controls_allowed)
{
	for (auto* ctx : compat_viewers) draw_compat_viewer(ctx, controls_allowed);
}

bool gfx_is_gpu_viewer_window(SDL_WindowID id)
{
	return id && std::any_of(gpu_viewers.begin(), gpu_viewers.end(),
		[id](const gfx_context* ctx) { return gfx_window_id(ctx) == id; });
}

bool gfx_upload_viewer(gfx_context* ctx, const uint8_t* rgba, unsigned width, unsigned height)
{
	return gfx_is_imgui_viewer(ctx) && upload_viewer_pixels(*ctx->imgui_viewer, rgba, width, height);
}

void gfx_set_imgui_viewer_draw(gfx_context* ctx, std::function<void()> draw)
{
	if (gfx_is_imgui_viewer(ctx)) ctx->imgui_viewer->draw = std::move(draw);
}

void gfx_draw_viewer_image(gfx_context* ctx, const SDL_FRect& src, float width, float height)
{
	if (gfx_is_imgui_viewer(ctx)) draw_viewer_image(*ctx->imgui_viewer, src, width, height);
}

int gfx_take_viewer_action(gfx_context* ctx)
{
	if (!gfx_is_imgui_viewer(ctx)) return -1;
	const int action = ctx->imgui_viewer->action;
	ctx->imgui_viewer->action = -1;
	return action;
}

std::vector<SDL_WindowID> gfx_draw_gpu_viewers(bool controls_allowed)
{
	std::vector<SDL_WindowID> closed;
	for (auto* ctx : gpu_viewers)
	{
		draw_gpu_viewer(ctx, controls_allowed);
		if (ctx->imgui_viewer->close_requested)
			if (const auto id = gfx_window_id(ctx)) closed.push_back(id);
	}
	return closed;
}

void gfx_sync_gpu_viewers()
{
	// Only after UpdatePlatformWindows: SDL windows are created by ImGui.
	for (auto* ctx : gpu_viewers)
	{
		auto& viewer = *ctx->imgui_viewer;
		const auto* viewport = ImGui::FindViewportByID(viewer.viewport_id);
		const auto id = viewport && viewport != ImGui::GetMainViewport() ?
			static_cast<SDL_WindowID>(reinterpret_cast<uintptr_t>(viewport->PlatformHandle)) : 0;
		if (id == viewer.window_id) continue;
		viewer.window_id = id;
		if (auto* window = gfx_viewer_window(ctx))
		{
			// The borderless native viewport contains ImGui's chrome as
			// well as the fixed-size canvas.
			const int width = int(viewport->Size.x + .5f), height = int(viewport->Size.y + .5f);
			SDL_SetWindowMinimumSize(window, width, height);
			SDL_SetWindowMaximumSize(window, width, height);
			SDL_SetWindowResizable(window, false);
			record_debug_position(ctx);
			// Do not add a separate vblank wait per diagnostic when the
			// driver supports immediate presentation on that swapchain.
			if (SDL_WindowSupportsGPUPresentMode(viewer_device, window, SDL_GPU_PRESENTMODE_IMMEDIATE))
				SDL_SetGPUSwapchainParameters(viewer_device, window, SDL_GPU_SWAPCHAINCOMPOSITION_SDR,
					SDL_GPU_PRESENTMODE_IMMEDIATE);
		}
	}
}

// The bank buttons share the same logical coordinates as the atlas and
// the label beneath it. Input is converted to these render coordinates.
static constexpr SDL_FRect gfx_ppu_bank_buttons[2] = {
	{344, 256, 34, 14}, {384, 256, 34, 14}
};

int gfx_ppu_debug_bank_at(gfx_context* ctx, float window_x, float window_y)
{
	float x, y;
	if (!ctx || !gfx_viewer_coordinates(ctx, window_x, window_y, &x, &y))
		return -1;
	for (int bank = 0; bank < 2; ++bank)
	{
		const auto& rect = gfx_ppu_bank_buttons[bank];
		if (x >= rect.x && x < rect.x + rect.w && y >= rect.y && y < rect.y + rect.h)
			return bank;
	}
	return -1;
}

static void gfx_draw_ppu_bank_buttons(gfx_context* ctx, unsigned selected)
{
	for (unsigned bank = 0; bank < 2; ++bank)
	{
		const auto& rect = gfx_ppu_bank_buttons[bank];
		const SDL_Color bg = bank == selected ? SDL_Color{51, 102, 160, 255} :
			SDL_Color{54, 54, 60, 255};
		gfx_fill_rect(ctx, rect, bg);
		gfx_text_format(ctx, rect.x + 13, rect.y + 3, {255,255,255,255}, "%u", bank);
	}
}

// A separate footer leaves each digital waveform and PCM plot unchanged.
// Use identical render-space rectangles for drawing and hit testing.
static constexpr SDL_FRect gfx_apu_mute_buttons[4] = {
	{8, APU_DEBUG_HEIGHT - 24, 118, 20},
	{134, APU_DEBUG_HEIGHT - 24, 118, 20},
	{260, APU_DEBUG_HEIGHT - 24, 118, 20},
	{386, APU_DEBUG_HEIGHT - 24, 118, 20}
};

int gfx_apu_debug_channel_at(gfx_context* ctx, float window_x, float window_y)
{
	float x, y;
	if (!ctx || !gfx_viewer_coordinates(ctx, window_x, window_y, &x, &y))
		return -1;
	for (int channel = 0; channel < 4; ++channel)
	{
		const auto& rect = gfx_apu_mute_buttons[channel];
		if (x >= rect.x && x < rect.x + rect.w && y >= rect.y && y < rect.y + rect.h)
			return channel;
	}
	return -1;
}

static void gfx_draw_apu_mute_buttons(gfx_context* ctx, uint8_t muted)
{
	constexpr const char* names[] = {"SQ1", "SQ2", "Wave", "Noise"};
	gfx_text(ctx, 8, APU_DEBUG_HEIGHT - 38, {220,220,220,255}, "Monitor mix (click to toggle)");
	for (unsigned channel = 0; channel < 4; ++channel)
	{
		const auto& rect = gfx_apu_mute_buttons[channel];
		const bool is_muted = muted & (1u << channel);
		const SDL_Color bg = is_muted ? SDL_Color{132, 52, 52, 255} :
			SDL_Color{54, 54, 60, 255};
		gfx_fill_rect(ctx, rect, bg);
		const char* state = is_muted ? "muted" : "audible";
		const float text_width = 8.f * (strlen(names[channel]) + 2 + strlen(state));
		gfx_text_format(ctx, rect.x + (rect.w - text_width) / 2, rect.y + 6,
			{255,255,255,255}, "%s: %s", names[channel], state);
	}
}

static bool gfx_upload_debug_pixels(SDL_PixelFormat format, const uint8_t* src,
	unsigned width, unsigned height, uint8_t* dst, int pitch)
{
	const unsigned row_bytes = width * 4;
	if (format == SDL_PIXELFORMAT_RGBA8888)
	{
		for (unsigned y = 0; y < height; ++y)
			memcpy(dst + y * pitch, src + y * row_bytes, row_bytes);
		return true;
	}
	return SDL_ConvertPixels(width, height, SDL_PIXELFORMAT_RGBA8888,
		src, row_bytes, format, dst, pitch);
}

static void gfx_present_debug_frame_impl(gfx_context* ctx, const debug_presentation_frame* frame,
	const ppu_debug_presentation_frame* ppu, unsigned bank, const char* waiting, int apu_mutes = -1)
{
	if (!ctx) return;
	if (auto* viewer = ctx->imgui_viewer)
	{
		viewer->diagnostic_type = apu_mutes >= 0 ? gfx_imgui_viewer::diagnostic::apu : gfx_imgui_viewer::diagnostic::ppu;
		viewer->mutes = uint8_t(apu_mutes < 0 ? 0 : apu_mutes);
		viewer->bank = bank;
		viewer->bank1 = ppu && ppu->has_bank1();
		if (!frame || !frame->width || !frame->height)
		{
			viewer->texture_valid = false;
			viewer->labels.clear();
			return;
		}
	}
	if (!frame || !frame->width || !frame->height)
	{
		gfx_clear(ctx, {16, 16, 16, 255});
		gfx_text(ctx, 8, 8, {255,255,255,255}, waiting);
		if (apu_mutes >= 0) gfx_draw_apu_mute_buttons(ctx, uint8_t(apu_mutes));
		gfx_update(ctx);
		return;
	}
	if (gfx_is_imgui_viewer(ctx))
	{
		if (frame->width != ctx->imgui_viewer->texture_width ||
			frame->height != ctx->imgui_viewer->texture_height ||
			frame->pixels.size() != size_t(frame->width) * frame->height * 4) return;
		// RGBA8888 is a packed native-endian word. Convert to byte-ordered
		// RGBA32, not a reinterpret_cast (important for x86 and x64).
		auto& rgba = ctx->imgui_viewer->upload_rgba;
		rgba.resize(frame->pixels.size());
		const unsigned pitch = frame->width * 4;
		bool converted = SDL_ConvertPixels(frame->width, frame->height, SDL_PIXELFORMAT_RGBA8888,
			frame->pixels.data(), pitch, SDL_PIXELFORMAT_RGBA32, rgba.data(), pitch);
		const bool has_bank1 = ppu && ppu->has_bank1();
		if (converted && has_bank1 && bank == 1)
		{
			using atlas = ppu_debug_presentation_frame;
			converted = SDL_ConvertPixels(atlas::atlas_width, atlas::atlas_height, SDL_PIXELFORMAT_RGBA8888,
				ppu->bank1_tiles.data(), atlas::atlas_width * 4, SDL_PIXELFORMAT_RGBA32,
				rgba.data() + atlas::atlas_y * pitch + atlas::atlas_x * 4, pitch);
		}
		if (!converted) return;
		// The original diagnostic texture is opaque. Ignore its stored
		// alpha just as SDL_BLENDMODE_NONE did.
		for (size_t i = 3; i < rgba.size(); i += 4) rgba[i] = 255;
		if (!gfx_upload_viewer(ctx, rgba.data(), frame->width, frame->height)) return;
		ctx->imgui_viewer->labels = frame->labels;
		return;
	}
	if (frame->width > (unsigned)ctx->texture->w || frame->height > (unsigned)ctx->texture->h ||
		frame->pixels.size() != size_t(frame->width) * frame->height * 4)
		return;
	const SDL_Rect region{0, 0, (int)frame->width, (int)frame->height};
	void* pixels = nullptr;
	int pitch = 0;
	if (!SDL_LockTexture(ctx->texture, &region, &pixels, &pitch)) return;
	const unsigned row_bytes = frame->width * 4;
	if (!pixels || pitch < (int)row_bytes)
	{
		SDL_UnlockTexture(ctx->texture);
		return;
	}
	auto* dst = static_cast<uint8_t*>(pixels);
	const auto format = ctx->texture->format;
	bool uploaded = gfx_upload_debug_pixels(format, frame->pixels.data(),
		frame->width, frame->height, dst, pitch);
	const bool has_bank1 = ppu && ppu->has_bank1();
	if (uploaded && has_bank1 && bank == 1)
	{
		// Replace only the atlas while the texture is locked. All other
		// panels use the exact same immutable snapshot, including on pause.
		using atlas = ppu_debug_presentation_frame;
		uploaded = gfx_upload_debug_pixels(format, ppu->bank1_tiles.data(),
			atlas::atlas_width, atlas::atlas_height,
			dst + atlas::atlas_y * pitch + atlas::atlas_x * 4, pitch);
	}
	SDL_UnlockTexture(ctx->texture);
	if (!uploaded) return;

	if (!gfx_covers_output(ctx, frame->width, frame->height))
	{
		const auto& bg = frame->background;
		SDL_SetRenderDrawColor(ctx->renderer, bg.r, bg.g, bg.b, bg.a);
		if (!SDL_RenderClear(ctx->renderer)) return;
	}
	const SDL_FRect rect{0, 0, (float)frame->width, (float)frame->height};
	if (!SDL_RenderTexture(ctx->renderer, ctx->texture, &rect, &rect)) return;
	for (const auto& label : frame->labels)
	{
		const auto& color = label.color;
		SDL_SetRenderDrawColor(ctx->renderer, color.r, color.g, color.b, color.a);
		SDL_RenderDebugTextFormat(ctx->renderer, label.x, label.y, "%s", label.text);
	}
	if (has_bank1) gfx_draw_ppu_bank_buttons(ctx, bank == 1 ? 1 : 0);
	if (apu_mutes >= 0) gfx_draw_apu_mute_buttons(ctx, uint8_t(apu_mutes));
	SDL_RenderPresent(ctx->renderer);
}

void gfx_present_apu_debug_frame(gfx_context* ctx, const debug_presentation_frame* frame, uint8_t muted)
{
	gfx_present_debug_frame_impl(ctx, frame, nullptr, 0, "Waiting for APU capture", muted);
}

void gfx_present_ppu_debug_frame(gfx_context* ctx, const ppu_debug_presentation_frame* frame, unsigned bank)
{
	gfx_present_debug_frame_impl(ctx, frame, frame, bank, "Waiting for PPU capture");
}
