#include <stdio.h>
#include "interrupts.h"
#include "memory_bus.h"
#include "emulator_core.h"
#include "cpu.h"
#include "ppu.h"

extern uint16_t timer_internal_sysclk;
extern uint8_t cpu_halt_count;
extern void ppu_trace_cpu_event(const char* event);

bool interrupt_master_enable = false;
uint8_t interrupt_enable_ime_delay = 0;
bool interrupt_stat_signal = false;

void interrupt_enable_write(uint8_t value)
{
	memory[ADDR_IO_IE] = value;
}

void interrupt_flag_write(uint8_t value)
{
	memory[ADDR_IO_IF] = value;
}

void interrupt_raise_flag(uint8_t flag)
{
	memory[ADDR_IO_IF] |= flag;
}

void interrupt_jump_to(uint8_t fetch_clocks_elapsed)
{
    interrupt_master_enable = false;

    const uint8_t pchi = (cpu_registers.pc >> 8) & 0xFF;
    const uint8_t pclo = cpu_registers.pc & 0xFF;

    ppu_trace_cpu_event("IRQ_START");

    // M1: discarded instruction fetch. If acceptance occurred
    // during the fetch, its first two clocks and bus activity
    // have already been accounted for.
    if (fetch_clocks_elapsed == 0)
    {
        ppu_oam_bus_conflict(
            cpu_registers.pc,
            ppu_oam_access::read_idu);
    }

    core_advance_cpu_clocks(4 - fetch_clocks_elapsed);

    // M2: internal address activity, including stack preparation.
    ppu_oam_bus_conflict(
        cpu_registers.pc + 1,
        ppu_oam_access::write);

    ppu_oam_bus_conflict(
        cpu_registers.sp,
        ppu_oam_access::write);

    core_advance_cpu_clocks(4);

    // M3: push PC high.
    cpu_registers.sp--;

    ppu_oam_bus_conflict(
        cpu_registers.sp,
        ppu_oam_access::write);

    core_advance_cpu_clocks(4);

    memory_bus_write(cpu_registers.sp, pchi);

    // Reevaluate pending interrupts after pushing PC high.
    // The stack write may have modified IE at 0xFFFF.
    const uint8_t pending =
        memory[ADDR_IO_IE] & memory[ADDR_IO_IF] & 0x1F;

    // If no interrupt remains pending, dispatch to 0x0000
    // without acknowledging any interrupt flag.
    uint16_t addr = 0x0000;

    if (CHECK_BIT(pending, 0))
    {
        CLEAR_BIT(memory[ADDR_IO_IF], 0);
        addr = INTERRUPT_HANDLER_V_BLANK;
    }
    else if (CHECK_BIT(pending, 1))
    {
        CLEAR_BIT(memory[ADDR_IO_IF], 1);
        addr = INTERRUPT_HANDLER_LCD_STATUS;
    }
    else if (CHECK_BIT(pending, 2))
    {
        CLEAR_BIT(memory[ADDR_IO_IF], 2);
        addr = INTERRUPT_HANDLER_TIMER;
    }
    else if (CHECK_BIT(pending, 3))
    {
        CLEAR_BIT(memory[ADDR_IO_IF], 3);
        addr = INTERRUPT_HANDLER_SERIAL;
    }
    else if (CHECK_BIT(pending, 4))
    {
        CLEAR_BIT(memory[ADDR_IO_IF], 4);
        addr = INTERRUPT_HANDLER_JOYPAD;
    }

    ppu_trace_cpu_event("IRQ_ACK");

    // M4: push PC low.
    cpu_registers.sp--;

    ppu_oam_bus_conflict(
        cpu_registers.sp,
        ppu_oam_access::write);

    core_advance_cpu_clocks(4);

    memory_bus_write(cpu_registers.sp, pclo);

    // M5: complete interrupt dispatch.
    core_advance_cpu_clocks(4);

    cpu_registers.pc = addr;

    ppu_trace_cpu_event("IRQ_END");
}

void interrupt_service_routine()
{
    if (cpu_halt_count == 2)
        return;

    const uint8_t pending =
        memory[ADDR_IO_IE] & memory[ADDR_IO_IF] & 0x1F;

    if (pending == 0)
    {
        return;
    }

    // A pending interrupt wakes the CPU regardless of IME.
    if (cpu_halt_count == 1)
    {
        cpu_halt_count = 0;
    }

    if (!interrupt_master_enable)
    {
        return;
    }

    // Accept interrupt dispatch, but defer vector selection
    // and interrupt acknowledgement until M3.
    interrupt_jump_to(0);
}
