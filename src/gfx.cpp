#include "gfx.h"
#include <stdlib.h>
#include <stdio.h>

// Keep the LCD texture's four-byte, eight-bit RGB representation. In
// particular, do not choose a 565, indexed, YUV or HDR texture format.
static SDL_PixelFormat gfx_lcd_texture_format(SDL_Renderer* renderer, SDL_Window* window)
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

	// Debug textures still use their original RGBA8888 packing.
	const SDL_PixelFormat format = opaque ?
		gfx_lcd_texture_format(ctx->renderer, ctx->window) : SDL_PIXELFORMAT_RGBA8888;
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
	// Only the fully opaque LCD framebuffer opts out of alpha blending.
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


