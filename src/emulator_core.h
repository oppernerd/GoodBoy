#pragma once
#include "gfx.h"
#include "clock_phase.h"
#include <stdint.h>

// Startup visibility only; the PPU diagnostics are always available.
#define CORE_RENDER_PPU_DEBUG 0
#define CORE_RENDER_APU_DEBUG 0
#define CORE_PPU_PIXEL_TRACE 0

extern gfx_context* gfx_debug_ctx;
extern gfx_context* gfx_render_ctx;

// Main thread: initialize and release host resources.
int core_init();
void core_prepare_cartridge_input();
void core_prepare_cartridge_input(bool mbc7);
void core_frontend_input_release();
void core_host_set_recovery_overspeed(uint64_t percent);
bool core_frontend_present(bool force_redraw = false);
bool core_ppu_debug_visible();
bool core_set_ppu_debug_visible(bool visible);
bool core_close_debug_window(SDL_WindowID id);
void core_handle_debug_window_event(const SDL_Event& event);
void core_release_host();
void core_present();
void core_request_quit();
bool core_quitting();
// Worker thread: hardware lifetime and execution.
void core_prepare_new_session();
void core_start(bool startup_link = true);
void core_set_paused(bool paused);
bool core_iterate();
void core_handle_event(const SDL_Event& event);
void core_shutdown();
void core_on_frame();
