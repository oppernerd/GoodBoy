#include "gfx.h"
#include <stdlib.h>
#include <stdio.h>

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


