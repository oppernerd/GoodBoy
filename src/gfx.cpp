#include "gfx.h"
#include "presentation.h"
#include <cstring>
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

gfx_context* gfx_init(unsigned int width, unsigned int height, const char* windowTitle)
{
	return gfx_init(width, height, windowTitle, width, height, false);
}

gfx_context* gfx_init(unsigned int width, unsigned int height, const char* windowTitle,
	unsigned int texture_width, unsigned int texture_height, bool opaque)
{
	gfx_context* ctx = (gfx_context*)calloc(1, sizeof(gfx_context));

	if (!ctx)
	{
		return NULL;
	}

	//SDL_SetHint(SDL_HINT_RENDER_DRIVER, "software");
	if (!SDL_CreateWindowAndRenderer(windowTitle, width, height, 0, &ctx->window, &ctx->renderer))
	{
		printf("GFX Unable to initialize Window or Renderer\n");
		gfx_destroy(ctx);
		return NULL;
	}

	// Alpha-blended debug textures keep their original RGBA8888 packing.
	const SDL_PixelFormat format = opaque ?
		gfx_opaque_texture_format(ctx->renderer, ctx->window) : SDL_PIXELFORMAT_RGBA8888;
	ctx->texture = SDL_CreateTexture(ctx->renderer, format, SDL_TEXTUREACCESS_STREAMING, texture_width, texture_height);
	if (!ctx->texture && format != SDL_PIXELFORMAT_RGBA8888)
		ctx->texture = SDL_CreateTexture(ctx->renderer, SDL_PIXELFORMAT_RGBA8888, SDL_TEXTUREACCESS_STREAMING, texture_width, texture_height);
	if (!ctx->texture)
	{
		printf("GFX Unable to initialize Texture\n");
		gfx_destroy(ctx);
		return NULL;
	}
	SDL_SetTextureScaleMode(ctx->texture, SDL_SCALEMODE_NEAREST);
	// Fully opaque framebuffers opt out of alpha blending.
	if (opaque && !SDL_SetTextureBlendMode(ctx->texture, SDL_BLENDMODE_NONE))
		printf("GFX Unable to disable texture blending: %s\n", SDL_GetError());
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



// All SDL work, including debug texture uploads and text, stays on the
// main thread. The published CPU-side snapshot cannot be changed here.
void gfx_present_debug(gfx_context* ctx, bool redraw)
{
	if (const auto* frame = debug_presentation().consume(redraw))
		gfx_present_debug_frame(ctx, frame);
}

void gfx_present_debug_frame(gfx_context* ctx, const debug_presentation_frame* frame)
{
	if (!ctx) return;
	if (!frame || !frame->width || !frame->height)
	{
		gfx_clear(ctx, {16, 16, 16, 255});
		SDL_SetRenderDrawColor(ctx->renderer, 255, 255, 255, 255);
		SDL_RenderDebugTextFormat(ctx->renderer, 8, 8, "%s", "Waiting for PPU capture");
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
	bool uploaded = true;
	if (ctx->texture->format == SDL_PIXELFORMAT_RGBA8888)
	{
		for (unsigned y = 0; y < frame->height; ++y)
			memcpy(static_cast<uint8_t*>(pixels) + y * pitch,
				frame->pixels.data() + y * row_bytes, row_bytes);
	}
	else
		uploaded = SDL_ConvertPixels(frame->width, frame->height, SDL_PIXELFORMAT_RGBA8888,
			frame->pixels.data(), row_bytes, ctx->texture->format, pixels, pitch);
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
	SDL_RenderPresent(ctx->renderer);
}
