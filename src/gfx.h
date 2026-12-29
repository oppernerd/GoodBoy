#pragma once

#include <SDL3/SDL.h>

struct gfx_context
{
	SDL_Window* window;
	SDL_Renderer* renderer;
	SDL_Event event;
	SDL_Texture* texture;
	// Zero dimensions identify an ordinary resizable application window.
	int fixed_width, fixed_height;
	int last_wrong_width, last_wrong_height;
	SDL_WindowFlags last_wrong_state;
	unsigned size_correction_attempts;
	Uint64 next_size_correction;
};

gfx_context* gfx_init(unsigned int width, unsigned int height, const char* windowTitle);
gfx_context* gfx_init(unsigned int width, unsigned int height, const char* windowTitle,
	unsigned int texture_width, unsigned int texture_height, bool opaque, bool fixed_size = false);
#ifdef GOODBOY_EXPERIMENTAL_SDL_GPU
// A hidden window for a transactional GPU initialization attempt.
gfx_context* gfx_init_gpu_window(int width, int height, const char* title);
void gfx_set_window_icon(SDL_Window* window);
#endif
// Main thread only: correct a rejected fixed-size hint without blocking.
bool gfx_enforce_fixed_size(gfx_context* context);
bool gfx_covers_output(const gfx_context* context, int width, int height);
void gfx_clear(gfx_context* context, SDL_Color color);
void gfx_putpixel(gfx_context* context, unsigned int x, unsigned int y, SDL_Color color);
void gfx_update(gfx_context* context);
void gfx_destroy(gfx_context* context);

struct debug_presentation_frame;
void gfx_present_apu_debug_frame(gfx_context* context, const debug_presentation_frame* frame, uint8_t muted);
// Return the channel index for a monitor button, or -1.
int gfx_apu_debug_channel_at(gfx_context* context, float window_x, float window_y);

struct ppu_debug_presentation_frame;
void gfx_present_ppu_debug_frame(gfx_context* context, const ppu_debug_presentation_frame* frame, unsigned bank);
// Return 0/1 when a window-coordinate click hits a bank button, or -1.
int gfx_ppu_debug_bank_at(gfx_context* context, float window_x, float window_y);
