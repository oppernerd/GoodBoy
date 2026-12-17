#pragma once

#include <stdint.h>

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
