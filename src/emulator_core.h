#pragma once
#include "gfx.h"
#include "clock_phase.h"
#include <stdint.h>

#define CORE_RENDER_PPU_DEBUG 0
#define CORE_RENDER_APU_DEBUG 0
#define CORE_PPU_PIXEL_TRACE 0

extern gfx_context* gfx_debug_ctx;
extern gfx_context* gfx_render_ctx;

// Main thread: initialize and release host resources.
int core_init();
void core_prepare_cartridge_input();
void core_release_host();
void core_present();
void core_request_quit();
bool core_quitting();
// Worker thread: hardware lifetime and execution.
void core_start();
bool core_iterate();
void core_handle_event(const SDL_Event& event);
void core_shutdown();
void core_on_frame();
