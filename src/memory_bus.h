#pragma once

#include <stdint.h>

#define CLEAR_BIT(number, bit)		number &= ~(1UL << bit)
#define CHECK_BIT(number, bit)		((number >> bit) & 1U)
#define CHANGE_BIT(number, value, bit) number ^= (-value ^ number) & (1UL << bit)
#define BIT(n) (1 << (n))

const uint16_t ADDR_IO_IF = 0xFF0F; // Interrupt flag
const uint16_t ADDR_IO_IE = 0xFFFF; // Interrupt enable

constexpr uint32_t MEMORY_SIZE = 64 * 1024;
constexpr uint32_t ERAM_SIZE = 8 * 4 * 1024;

extern uint8_t memory[MEMORY_SIZE];

uint8_t memory_bus_read(const uint16_t addr,
    const bool dma_access = false);

void memory_bus_write(const uint16_t addr, const uint8_t value);

extern uint8_t memory[MEMORY_SIZE];
extern uint8_t eram[ERAM_SIZE];
