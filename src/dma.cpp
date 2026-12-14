#include "dma.h"
#include "memory_bus.h"
#include <stdio.h>
bool dma_active = false;

static uint16_t dma_source_addr = 0;
static uint16_t dma_transfer_index = 0;
static uint8_t dma_clock_counter = 0;

static uint16_t dma_pending_source = 0;
static uint8_t dma_startup_delay = 0;
static uint8_t dma_release_delay = 0;

void dma_init()
{
    dma_active = false;

    dma_source_addr = 0;
    dma_transfer_index = 0;
    dma_clock_counter = 0;

    dma_pending_source = 0;
    dma_startup_delay = 0;
    dma_release_delay = 0;
}

void dma_start(uint8_t value)
{
    dma_pending_source = (uint16_t)value << 8;
    dma_startup_delay = 4;
}

void dma_advance_clocks()
{
    if (dma_release_delay > 0)
    {
        if (--dma_release_delay == 0)
        {
            dma_active = false;
        }
    }
    else if (dma_active)
    {
        if (++dma_clock_counter == 4)
        {
            dma_clock_counter = 0;

            uint16_t source =
                dma_source_addr + dma_transfer_index;

            if (source >= 0xE000)
                source -= 0x2000;

            memory[0xFE00 + dma_transfer_index] =
                memory_bus_read(source, true);

            if (++dma_transfer_index == 160)
                dma_release_delay = 4;
        }
    }

    if (dma_startup_delay > 0)
    {
        if (--dma_startup_delay == 0)
        {
            dma_source_addr = dma_pending_source;
            dma_transfer_index = 0;
            dma_clock_counter = 0;
            dma_release_delay = 0;
            dma_active = true;
        }
    }
}

bool dma_cpu_bus_blocked(uint16_t addr)
{
    if (!dma_active)
        return false;

    // OAM is inaccessible during any DMA transfer.
    if (addr >= 0xFE00 && addr <= 0xFE9F)
        return true;

    // Internal I/O, HRAM and IE.
    if (addr >= 0xFF00)
        return false;

    const bool source_vram =
        dma_source_addr >= 0x8000 &&
        dma_source_addr <= 0x9FFF;

    const bool address_vram =
        addr >= 0x8000 &&
        addr <= 0x9FFF;

    const bool address_external =
        addr <= 0x7FFF ||
        (addr >= 0xA000 && addr <= 0xFDFF);

    if (source_vram)
        return address_vram;

    return address_external;
}