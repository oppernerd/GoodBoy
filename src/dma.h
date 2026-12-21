#pragma once

#include <stdint.h>
#include "clock_phase.h"

extern bool dma_active;

void dma_init();
void dma_start(uint8_t value);
void dma_advance_clocks();
// Entire DMA domain is settled, including startup and release events.
bool dma_clock_idle();
bool dma_cpu_bus_blocked(uint16_t addr);
uint8_t dma_cpu_conflict_read(uint16_t addr);
bool dma_cpu_fetch_needs_end_sample(uint16_t addr);
bool dma_cpu_conflict_write(uint16_t& addr, uint8_t value);

bool dma_vram_bus_owned();
uint8_t dma_ppu_vram_read(uint16_t addr);
// MATU is driven only by the DMA phase pipeline, not by CPU bus ownership.
extern clock_level_latch dma_ppu_run;
inline bool dma_ppu_owns_oam_bus()
{
    return dma_ppu_run.level();
}
