#pragma once

#include <SDL3/SDL.h>
#include "host_debug_positions.h"
#include <cstdio>
#include <vector>
#include <functional>

struct gfx_imgui_viewer;

struct gfx_context
{
	gfx_imgui_viewer* imgui_viewer;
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
	debug_window_kind debug_kind;
};

gfx_context* gfx_init(unsigned int width, unsigned int height, const char* windowTitle);
gfx_context* gfx_init(unsigned int width, unsigned int height, const char* windowTitle,
	unsigned int texture_width, unsigned int texture_height, bool opaque, bool fixed_size = false);
// A hidden window for a transactional GPU initialization attempt.
gfx_context* gfx_init_gpu_window(int width, int height, const char* title);
void gfx_set_window_icon(SDL_Window* window);
void gfx_enable_gpu_viewers(SDL_GPUDevice* device, SDL_GPUSampler* sampler);
void gfx_disable_gpu_viewers();
std::vector<SDL_WindowID> gfx_draw_gpu_viewers(bool controls_allowed = true);
// The callback is consumed inside the next ImGui Begin/End on the main thread.
void gfx_set_imgui_viewer_draw(gfx_context* context, std::function<void()> draw);
void gfx_draw_viewer_image(gfx_context* context, const SDL_FRect& src, float width, float height);
int gfx_take_viewer_action(gfx_context* context);
void gfx_sync_gpu_viewers();
bool gfx_is_gpu_viewer_window(SDL_WindowID id);
bool gfx_is_gpu_viewer(const gfx_context* context);
bool gfx_is_imgui_viewer(const gfx_context* context);
// Compatibility windows use separate local ImGui contexts, never GPU viewports.
void gfx_enable_compat_viewers(bool enable);
bool gfx_compat_viewer_busy();
bool gfx_process_compat_viewer_event(SDL_WindowID id, const SDL_Event& event);
void gfx_draw_compat_viewers(bool controls_allowed);
// Upload a snapshot on the presentation thread; the native widget draws it.
bool gfx_upload_viewer(gfx_context* context, const uint8_t* rgba, unsigned width, unsigned height);
// Shared diagnostic operations. The native renderer remains the fallback.
gfx_context* gfx_init_viewer(unsigned width, unsigned height, const char* title,
	unsigned texture_width, unsigned texture_height, debug_window_kind kind = debug_window_kind::none);
// Shared desktop placement checks for the main window and diagnostics.
// A valid position keeps the title area reachable on a current monitor.
std::optional<host_window_position> gfx_get_window_position(SDL_Window* window);
bool gfx_restore_window_position(SDL_Window* window, host_window_position position);
// Presentation-thread only: positions of the four diagnostic windows.
void gfx_set_debug_positions(const debug_window_positions& positions);
debug_window_positions gfx_get_debug_positions();
void gfx_debug_window_moved(SDL_WindowID id);
SDL_Window* gfx_viewer_window(const gfx_context* context);
SDL_WindowID gfx_window_id(const gfx_context* context);
bool gfx_set_logical_presentation(gfx_context* context, int width, int height);
bool gfx_viewer_coordinates(gfx_context* context, float x, float y, float* logical_x, float* logical_y);
bool gfx_start_text_input(gfx_context* context);
void gfx_stop_text_input(gfx_context* context);
void gfx_fill_rect(gfx_context* context, const SDL_FRect& rect, SDL_Color color);
void gfx_text(gfx_context* context, float x, float y, SDL_Color color, const char* text);
template<typename... Args>
void gfx_text_format(gfx_context* context, float x, float y, SDL_Color color, const char* format, Args... args)
{
	if constexpr (sizeof...(Args) == 0)
		gfx_text(context, x, y, color, format);
	else
	{
		char text[512];
		std::snprintf(text, sizeof(text), format, args...);
		gfx_text(context, x, y, color, text);
	}
}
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
