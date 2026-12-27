#pragma once

#include <stdint.h>
#include "clock_phase.h"

extern bool dma_active;

// Separate CGB VRAM DMA controller; never reuses OAM DMA state.
extern bool cgb_vram_dma_request;
extern bool cgb_vram_dma_running;
extern bool cgb_vram_dma_pending_edge;
inline constexpr int cgb_hdma_request_pixel = 159;
bool cgb_vram_dma_speed_select();
void cgb_vram_dma_capture_request();
bool cgb_vram_dma_request_during_fetch_tail(uint8_t clocks);
bool cgb_vram_dma_vram_read_aperture();
uint8_t cgb_vram_dma_prefetch_read(uint16_t addr);
void cgb_vram_dma_reset();
uint8_t cgb_vram_dma_status();
void cgb_vram_dma_write(uint16_t addr, uint8_t value);
void cgb_vram_dma_hblank();
void cgb_vram_dma_lcd_off();
void cgb_vram_dma_begin();
void cgb_vram_dma_cpu_sleep();
void cgb_vram_dma_cpu_wake();
void cgb_vram_dma_dot();

void dma_init();
void dma_start(uint8_t value);
void dma_advance_clocks();
void cgb_oam_dma_begin_stop_tail();
void cgb_oam_dma_advance_stop_tail();
void cgb_vram_dma_finish_oam_overlap();
// Internal event storage used by the hot idle predicate. There is still
// only one event bank; its scheduling and consumption stay in dma.cpp.
namespace dma_clock_detail
{
	enum class dma_event : uint8_t
	{
		startup,
		ppu_release,
		cpu_release,
		count
	};
	extern clock_delayed_events<dma_event> dma_events;
}

// Entire DMA domain is settled, including startup and release events.
inline bool dma_clock_idle()
{
	return !dma_active && !dma_clock_detail::dma_events.any_pending();
}
bool dma_cpu_bus_blocked(uint16_t addr);
uint8_t dma_cpu_conflict_read(uint16_t addr);
bool dma_cpu_fetch_needs_end_sample(uint16_t addr);
bool dma_cpu_conflict_write(uint16_t& addr, uint8_t value);

bool dma_vram_bus_owned();
uint8_t dma_ppu_vram_read(uint16_t addr);
uint16_t dma_ppu_oam_word_address(uint16_t requested);
// MATU is driven only by the DMA phase pipeline, not by CPU bus ownership.
extern clock_level_latch dma_ppu_run;
inline bool dma_ppu_owns_oam_bus()
{
	return dma_ppu_run.level();
}
