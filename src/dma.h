#pragma once

#include <stdint.h>

extern bool dma_active;

void dma_init();
void dma_start(uint8_t value);
void dma_advance_clocks();
bool dma_cpu_bus_blocked(uint16_t addr);
uint8_t dma_cpu_conflict_read(uint16_t addr);
bool dma_cpu_fetch_needs_end_sample(uint16_t addr);
bool dma_cpu_conflict_write(uint16_t& addr, uint8_t value);
