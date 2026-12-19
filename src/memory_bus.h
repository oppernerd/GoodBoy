#pragma once

#include <stdint.h>
#include "dma.h"
#include "clock_phase.h"

#define CLEAR_BIT(number, bit)		number &= ~(1UL << bit)
#define CHECK_BIT(number, bit)		((number >> bit) & 1U)
#define CHANGE_BIT(number, value, bit) number ^= (-value ^ number) & (1UL << bit)
#define BIT(n) (1 << (n))

const uint16_t ADDR_IO_IF = 0xFF0F; // Interrupt flag
const uint16_t ADDR_IO_IE = 0xFFFF; // Interrupt enable

constexpr uint32_t MEMORY_SIZE = 64 * 1024;
constexpr uint32_t ERAM_SIZE = 128 * 1024;;

extern uint8_t memory[MEMORY_SIZE];

// Call on cold power-up, not a CPU-only reset or state load.
void memory_bus_init_wram();

uint8_t memory_bus_read(const uint16_t addr,
	const bool dma_access = false);

void memory_bus_write(const uint16_t addr, const uint8_t value);

// CPU reads share one M-cycle executor. The bus selects the sample
// phase and whether the remaining clocks may be retained by the CPU.
enum class cpu_bus_read_kind : uint8_t
{
	data,
	pc_operand
};

struct cpu_bus_read_plan
{
    clock_position sample;
    bool retain_tail;
    // A changing internal I/O driver may discharge the precharged
    // CPU data bus during the read aperture, before the final sample.
    // Zero disables the additional observation.
    uint8_t discharge_mask = 0;
    clock_position aperture = { 0xFF };
    // A peripheral can observe an asserted read strobe before the
    // CPU samples data. Ordinary debug/bus peeks do not assert it.
    bool drive_aperture = false;
};

void memory_bus_open_cpu_read(uint16_t addr);
void memory_bus_close_cpu_read(uint16_t addr);

static inline bool memory_bus_cpu_read_has_strobe(uint16_t addr)
{
    return addr >= 0xFF30 && addr <= 0xFF3F;
}

static inline cpu_bus_read_plan memory_bus_plan_cpu_read(
    const uint16_t addr, const cpu_bus_read_kind kind,
    const bool allow_retained_tail)
{
    // TOBE enables the independent STAT mode/coincidence drivers
    // (TEBY, WUGA, SEGO). The precharged SM83 bus retains lows
    // throughout the read aperture. Observe T2–T4 on the existing
    // discrete clock pipeline; enable bits are stable during a read.
    if (addr == 0xFF41)
        return { { 4 }, false, 0x07, { 2 } };

    // BENA/CAZU select wave RAM during the CPU read aperture.
    if (memory_bus_cpu_read_has_strobe(addr))
        return { { 4 }, false, 0, { 2 }, true };

    if (kind == cpu_bus_read_kind::data)
        return { { uint8_t(addr == ADDR_IO_IF ? 2 : 4) }, false };

    // DMA can change bus visibility during a retained fetch tail.
    const bool stable_memory =
        addr < 0x8000 ||
        (addr >= 0xC000 && addr < 0xFE00) ||
        (addr >= 0xFF80 && addr < 0xFFFF);
    const bool retain = allow_retained_tail && stable_memory && !dma_active;
    return { { uint8_t(retain ? 2 : 4) }, retain };
}

// CPU write timing is described by bus events, not by CPU instructions.
// Each event is a bus value committed at an explicit clock/phase boundary.
// A plan can begin at the retained fetch tail or at the normal M-cycle start.
struct cpu_bus_write_event
{
	uint8_t clock;
	uint8_t value;
	clock_phase phase = clock_phase::after_tick;
};

struct cpu_bus_write_plan
{
	bool overlap_fetch_tail;
	uint8_t count;
	cpu_bus_write_event events[2];
};

bool memory_bus_plan_io_write(const uint16_t addr, const uint8_t value,
	cpu_bus_write_plan& plan);

// The common RAM/cart/ordinary I/O write needs no event sequence.
static inline bool memory_bus_cpu_write_may_be_phased(const uint16_t addr)
{
	return addr == ADDR_IO_IF || addr == 0xFF04 || (addr >= 0xFF40 && addr <= 0xFF4B) ||
        (addr >= 0xFF30 && addr <= 0xFF3F) ||
        addr == 0xFF10 || addr == 0xFF12 || addr == 0xFF14 || addr == 0xFF17 || addr == 0xFF19 || addr == 0xFF1A || addr == 0xFF1D || addr == 0xFF1E || addr == 0xFF21 || addr == 0xFF22 || addr == 0xFF23;
}

extern uint8_t memory[MEMORY_SIZE];
extern uint8_t eram[ERAM_SIZE];
