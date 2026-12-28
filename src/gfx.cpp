#include "host_console.h"
#include "debug_log.h"
#include "gfx.h"
#include "host_window_icon_data.h"
#include "presentation.h"
#include "apu.h"
#include <cstring>
#include <initializer_list>
#include <stdlib.h>
#include <stdio.h>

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

static void gfx_set_window_icon(SDL_Window* window)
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

gfx_context* gfx_init(unsigned int width, unsigned int height, const char* windowTitle)
{
	return gfx_init(width, height, windowTitle, width, height, false);
}

gfx_context* gfx_init(unsigned int width, unsigned int height, const char* windowTitle,
	unsigned int texture_width, unsigned int texture_height, bool opaque, bool fixed_size)
{
	gfx_context* ctx = (gfx_context*)calloc(1, sizeof(gfx_context));

	if (!ctx)
	{
		errorprintf("GFX Unable to allocate renderer context.\n");
		return NULL;
	}

	//SDL_SetHint(SDL_HINT_RENDER_DRIVER, "software");
	if (!SDL_CreateWindowAndRenderer(windowTitle, width, height, 0, &ctx->window, &ctx->renderer))
	{
		errorprintf("GFX Unable to initialize Window or Renderer: %s\n", SDL_GetError());
		gfx_destroy(ctx);
		return NULL;
	}

	if (fixed_size)
	{
		// Some Linux window managers allow resizing even without
		// SDL_WINDOW_RESIZABLE. Advertise the same minimum and maximum
		// client size as well as a non-resizable window.
		if (!SDL_SetWindowResizable(ctx->window, false))
			dbgprintf("GFX Could not disable window resizing: %s\n", SDL_GetError());
		if (!SDL_SetWindowMinimumSize(ctx->window, width, height))
			dbgprintf("GFX Could not set fixed minimum window size: %s\n", SDL_GetError());
		if (!SDL_SetWindowMaximumSize(ctx->window, width, height))
			dbgprintf("GFX Could not set fixed maximum window size: %s\n", SDL_GetError());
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

	return ctx;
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
	SDL_RenderPresent(ctx->renderer);
}

void gfx_destroy(gfx_context* ctx)
{
	if (!ctx) return;
	SDL_DestroyTexture(ctx->texture);
	SDL_DestroyRenderer(ctx->renderer);
	SDL_DestroyWindow(ctx->window);
	free(ctx);
}



// The bank buttons share the same logical coordinates as the atlas and
// the label beneath it. Input is converted to these render coordinates.
static constexpr SDL_FRect gfx_ppu_bank_buttons[2] = {
	{344, 256, 34, 14}, {384, 256, 34, 14}
};

int gfx_ppu_debug_bank_at(gfx_context* ctx, float window_x, float window_y)
{
	float x, y;
	if (!ctx || !SDL_RenderCoordinatesFromWindow(ctx->renderer, window_x, window_y, &x, &y))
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
		SDL_SetRenderDrawColor(ctx->renderer, bg.r, bg.g, bg.b, bg.a);
		SDL_RenderFillRect(ctx->renderer, &rect);
		SDL_SetRenderDrawColor(ctx->renderer, 255, 255, 255, 255);
		SDL_RenderDebugTextFormat(ctx->renderer, rect.x + 13, rect.y + 3, "%u", bank);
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
	if (!ctx || !SDL_RenderCoordinatesFromWindow(ctx->renderer, window_x, window_y, &x, &y))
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
	SDL_SetRenderDrawColor(ctx->renderer, 220, 220, 220, 255);
	SDL_RenderDebugTextFormat(ctx->renderer, 8, APU_DEBUG_HEIGHT - 38, "Monitor mix (click to toggle)");
	for (unsigned channel = 0; channel < 4; ++channel)
	{
		const auto& rect = gfx_apu_mute_buttons[channel];
		const bool is_muted = muted & (1u << channel);
		const SDL_Color bg = is_muted ? SDL_Color{132, 52, 52, 255} :
			SDL_Color{54, 54, 60, 255};
		SDL_SetRenderDrawColor(ctx->renderer, bg.r, bg.g, bg.b, bg.a);
		SDL_RenderFillRect(ctx->renderer, &rect);
		SDL_SetRenderDrawColor(ctx->renderer, 255, 255, 255, 255);
		const char* state = is_muted ? "muted" : "audible";
		const float text_width = 8.f * (strlen(names[channel]) + 2 + strlen(state));
		SDL_RenderDebugTextFormat(ctx->renderer, rect.x + (rect.w - text_width) / 2, rect.y + 6,
			"%s: %s", names[channel], state);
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
	if (!frame || !frame->width || !frame->height)
	{
		gfx_clear(ctx, {16, 16, 16, 255});
		SDL_SetRenderDrawColor(ctx->renderer, 255, 255, 255, 255);
		SDL_RenderDebugTextFormat(ctx->renderer, 8, 8, "%s", waiting);
		if (apu_mutes >= 0) gfx_draw_apu_mute_buttons(ctx, uint8_t(apu_mutes));
		gfx_update(ctx);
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
