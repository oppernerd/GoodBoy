#pragma once

#include <stdint.h>
#include "dma.h"

#define CLEAR_BIT(number, bit)		number &= ~(1UL << bit)
#define CHECK_BIT(number, bit)		((number >> bit) & 1U)
#define CHANGE_BIT(number, value, bit) number ^= (-value ^ number) & (1UL << bit)
#define BIT(n) (1 << (n))

const uint16_t ADDR_IO_IF = 0xFF0F; // Interrupt flag
const uint16_t ADDR_IO_IE = 0xFFFF; // Interrupt enable

constexpr uint32_t MEMORY_SIZE = 64 * 1024;
constexpr uint32_t ERAM_SIZE = 128 * 1024;;

extern uint8_t memory[MEMORY_SIZE];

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

enum class cpu_bus_read_phase : uint8_t
{
	end_of_cycle,
	mid_cycle_complete,
	mid_cycle_retain
};

static inline cpu_bus_read_phase memory_bus_plan_cpu_read(
	const uint16_t addr, const cpu_bus_read_kind kind,
	const bool allow_retained_tail)
{
	if (kind == cpu_bus_read_kind::data)
	{
		// IF data is sampled before the end-of-cycle interrupt poll.
		return addr == ADDR_IO_IF
			? cpu_bus_read_phase::mid_cycle_complete
			: cpu_bus_read_phase::end_of_cycle;
	}

	// Only stable PC operand regions can retain the final two clocks.
	// DMA may change bus visibility during those clocks.
	const bool stable_memory =
		addr < 0x8000 ||
		(addr >= 0xC000 && addr < 0xFE00) ||
		(addr >= 0xFF80 && addr < 0xFFFF);

	return allow_retained_tail && stable_memory && !dma_active
		? cpu_bus_read_phase::mid_cycle_retain
		: cpu_bus_read_phase::end_of_cycle;
}

// CPU write timing is described by bus events, not by CPU instructions.
// Each event is a bus value committed after the indicated number of clocks.
// A plan can begin at the retained fetch tail or at the normal M-cycle start.
struct cpu_bus_write_event
{
	uint8_t clock;
	uint8_t value;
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
	return addr == ADDR_IO_IF || (addr >= 0xFF40 && addr <= 0xFF4B);
}

extern uint8_t memory[MEMORY_SIZE];
extern uint8_t eram[ERAM_SIZE];
