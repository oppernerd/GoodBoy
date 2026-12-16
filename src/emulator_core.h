#pragma once
#include "gfx.h"
#include <stdint.h>

#define CORE_RENDER_PPU_DEBUG 1
#define CORE_RENDER_APU_DEBUG 0
#define CORE_PPU_PIXEL_TRACE 0

extern gfx_context* gfx_debug_ctx;
extern gfx_context* gfx_render_ctx;

int core_init();
void core_run();
void core_shutdown();
void core_on_frame();

void core_advance_cpu_clocks(uint8_t clocks);