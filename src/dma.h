#pragma once

#include <stdint.h>

extern bool dma_active;

void dma_init();
void dma_start(uint8_t value);
void dma_advance_clocks();
bool dma_cpu_bus_blocked(uint16_t addr);