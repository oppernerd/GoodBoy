#pragma once
#include "ppu.h"
#include <stdint.h>
#include "cpu.h"
#include "emulator_core.h"
#include "memory_bus.h"
#include "hardware_model.h"

// CPU machine-cycle timing. An ordinary M-cycle is four T-cycles.
// cpu_fetch() charges the opcode fetch cycle (two for CB-prefixed opcodes).
// Its final two clocks may be pending until the next CPU operation.
// Complete those clocks before advancing ordinary execution cycles.
// A count of zero still drains the pending fetch tail before a bus sample.
static constexpr uint8_t cpu_machine_cycle_clocks = 4;
void cpu_flush_pending_clocks();
void cpu_wait_vram_dma();
void cpu_wait_vram_dma_mid_instruction();
uint8_t cpu_read_pc_mcycle(const uint8_t mcycles = 1);
void cpu_idu_mcycle(const uint16_t addr);

static inline void cpu_advance_mcycles(const uint8_t mcycles = 1)
{
    cpu_flush_pending_clocks();

    // Only multi-cycle idle operations need an intervening DMA grant.
    if (mcycles > 1 && hardware_is_cgb()) [[unlikely]]
    {
        for (uint8_t i = 0; i < mcycles; ++i)
        {
            if (i && cgb_vram_dma_request) cpu_wait_vram_dma_mid_instruction();
            core_advance_cpu_clocks(cpu_machine_cycle_clocks);
        }
    }
    else if (mcycles != 0)
        core_advance_cpu_clocks(mcycles * cpu_machine_cycle_clocks);
}

// CPU-side read scheduling is shared with PC operand reads.
uint8_t cpu_read_mcycle(const uint16_t addr,
    const uint8_t mcycles = 1, const bool idu = false);

static inline uint8_t cpu_read_sp_mcycle(
    const bool idu = false)
{
    const uint8_t value =
        cpu_read_mcycle(cpu_registers.sp, 1, idu);

    cpu_registers.sp++;

    return value;
}

// One write M-cycle. The implementation chooses the bus write phase.
void cpu_write_mcycle(const uint16_t addr, const uint8_t value);

// CPU-internal events alongside the memory bus write. Clock is relative
// to the start of the M-cycle, after any retained fetch clocks.
// Supply events in increasing clock/phase order (0 through 4).
struct cpu_cycle_event
{
    uint8_t clock;
    void (*action)(void*);
    clock_phase phase = clock_phase::after_tick;
};

void cpu_idle_mcycle_with_events(const cpu_cycle_event* events,
    uint8_t count, void* context);

void cpu_write_mcycle_with_events(uint16_t addr, uint8_t value,
    const cpu_cycle_event* events, uint8_t count, void* context);


#define cpu_routine_ld_8(reg8)                                                   \
{                                                                                \
    reg8 = cpu_read_pc_mcycle();                                                 \
}

#define cpu_routine_ld_16(reg_hi, reg_low)                                       \
{                                                                                \
    reg_low = cpu_read_pc_mcycle();                                              \
    reg_hi = cpu_read_pc_mcycle();                                               \
}

#define cpu_routine_ld_ptr8(reg16, reg8)                                         \
{                                                                                \
    cpu_write_mcycle(reg16, reg8);                                               \
}

#define cpu_routine_ld_ptr_16(reg8, reg16)                                       \
{                                                                                \
    reg8 = cpu_read_mcycle(reg16);                                               \
}

#define cpu_routine_inc_16(reg16)            \
{                                           \
    cpu_idu_mcycle(reg16);                   \
    reg16 = (reg16 + 1);                     \
}

#define cpu_routine_dec_16(reg16)            \
{                                           \
    cpu_idu_mcycle(reg16);                   \
    reg16 = (reg16 - 1);                     \
}
#define cpu_routine_inc_8(reg8)                                                  \
{                                                                                \
    SET_FLAG_SUBTRACT(0);                                                        \
    SET_FLAG_HALF_CARRY((reg8 & 0xF) == 0xF);                                    \
    reg8++;                                                                      \
    SET_FLAG_ZERO(reg8 == 0);                                                    \
}

#define cpu_routine_dec_8(reg8)                                                  \
{                                                                                \
                                                                                 \
    SET_FLAG_SUBTRACT(1);                                                        \
    SET_FLAG_HALF_CARRY((reg8 & 0xF) == 0x0);                                    \
    reg8--;                                                                      \
    SET_FLAG_ZERO(reg8 == 0);                                                    \
}

#define cpu_routine_add_hl_16(reg16)                                             \
{                                                                                \
    cpu_advance_mcycles();                                                       \
    SET_FLAG_SUBTRACT(0);                                                        \
    uint32_t temp = cpu_registers.hl + reg16;                                    \
    SET_FLAG_CARRY(temp > 0xFFFF);                                               \
    bool hc = ((cpu_registers.hl & 0x0FFF) + (reg16 & 0x0FFF)) > 0x0FFF;         \
    SET_FLAG_HALF_CARRY(hc);                                                     \
    cpu_registers.hl = temp & 0xFFFF;                                            \
}

#define cpu_routine_add_a_8(reg8)                                                \
{                                                                                \
    SET_FLAG_SUBTRACT(0);                                                        \
    uint32_t temp = cpu_registers.a;                                             \
    SET_FLAG_HALF_CARRY(((temp & 0xF) + ((uint32_t)reg8 & 0xF)) > 0xF);          \
    cpu_registers.a += reg8;                                                     \
    SET_FLAG_ZERO(cpu_registers.a == 0);                                         \
    SET_FLAG_CARRY(temp > cpu_registers.a);                                      \
}

#define cpu_routine_adc_a_8(reg8)                                                \
{                                                                                \
    SET_FLAG_SUBTRACT(0);                                                        \
    uint8_t carry = GET_FLAG_CARRY;                                              \
    uint32_t temp = cpu_registers.a + reg8 + carry;                              \
    bool hc = (((cpu_registers.a & 0xF) + (reg8 & 0xF)) + carry) > 0xF;          \
    SET_FLAG_HALF_CARRY(hc);                                                     \
    SET_FLAG_CARRY(temp > 0xFF);                                                 \
    temp &= 0xFF;                                                                \
    cpu_registers.a = temp;                                                      \
    SET_FLAG_ZERO(temp == 0);                                                    \
}

#define cpu_routine_sub_a_8(reg8)                                                \
{                                                                                \
    SET_FLAG_SUBTRACT(1);                                                        \
    SET_FLAG_HALF_CARRY((cpu_registers.a & 0xF) < (reg8 & 0xF));                 \
    SET_FLAG_CARRY((uint32_t)cpu_registers.a < (uint32_t)reg8);                  \
    cpu_registers.a -= reg8;                                                     \
    SET_FLAG_ZERO(cpu_registers.a == 0);                                         \
}

#define cpu_routine_sbc_a_8(reg8)                                                \
{                                                                                \
    uint16_t temp = (cpu_registers.a - (reg8 + GET_FLAG_CARRY));                 \
    SET_FLAG_SUBTRACT(1);                                                        \
    SET_FLAG_CARRY((temp & ~0xFF) ? 1 : 0);                                      \
    SET_FLAG_ZERO((temp & 0xFF) ? 0 : 1);                                        \
    SET_FLAG_HALF_CARRY(((cpu_registers.a ^ reg8 ^ temp) & 0x10) != 0);          \
    cpu_registers.a = temp;                                                      \
}

#define cpu_routine_and_a_8(reg8)                                                \
{                                                                                \
    SET_FLAG_HALF_CARRY(1);                                                      \
    SET_FLAG_SUBTRACT(0);                                                        \
    SET_FLAG_CARRY(0);                                                           \
    cpu_registers.a &= reg8;                                                     \
    SET_FLAG_ZERO(cpu_registers.a == 0);                                         \
}

#define cpu_routine_xor_a_8(reg8)                                                \
{                                                                                \
    SET_FLAG_SUBTRACT(0);                                                        \
    SET_FLAG_CARRY(0);                                                           \
    SET_FLAG_HALF_CARRY(0);                                                      \
    cpu_registers.a ^= reg8;                                                     \
    SET_FLAG_ZERO(cpu_registers.a == 0);                                         \
}

#define cpu_routine_or_a_8(reg8)                                                 \
{                                                                                \
    SET_FLAG_SUBTRACT(0);                                                        \
    SET_FLAG_CARRY(0);                                                           \
    SET_FLAG_HALF_CARRY(0);                                                      \
    cpu_registers.a |= reg8;                                                     \
    SET_FLAG_ZERO(cpu_registers.a == 0);                                         \
}

#define cpu_routine_cp_a_8(reg8)                                                 \
{                                                                                \
    SET_FLAG_SUBTRACT(1);                                                        \
    SET_FLAG_HALF_CARRY((cpu_registers.a & 0xF) < (reg8 & 0xF));                 \
    SET_FLAG_CARRY((uint32_t)cpu_registers.a < (uint32_t)reg8);                  \
    SET_FLAG_ZERO(cpu_registers.a == reg8);                                      \
}

#define cpu_routine_rst_nnnn(addr)           \
{                                           \
    cpu_idu_mcycle(cpu_registers.sp);        \
                                            \
    cpu_registers.sp--;                     \
    cpu_registers.sp &= 0xFFFF;              \
                                            \
    const uint8_t pchi =                     \
        (cpu_registers.pc & 0xFF00) >> 8;    \
                                            \
    cpu_write_mcycle(cpu_registers.sp,      \
        pchi);                              \
                                            \
    cpu_registers.sp--;                     \
    cpu_registers.sp &= 0xFFFF;              \
                                            \
    const uint8_t pclo =                     \
        cpu_registers.pc & 0xFF;             \
                                            \
    cpu_write_mcycle(cpu_registers.sp,      \
        pclo);                              \
                                            \
    cpu_registers.pc = addr;                \
}

#define cpu_routine_push_16(reg_hi, reg_lo)  \
{                                           \
    cpu_idu_mcycle(cpu_registers.sp);        \
                                            \
    cpu_registers.sp--;                     \
    cpu_registers.sp &= 0xFFFF;              \
    cpu_write_mcycle(cpu_registers.sp,      \
        reg_hi);                            \
                                            \
    cpu_registers.sp--;                     \
    cpu_registers.sp &= 0xFFFF;              \
    cpu_write_mcycle(cpu_registers.sp,      \
        reg_lo);                            \
}


#define cpu_routine_pop_16(reg_hi, reg_low)  \
{                                           \
    reg_low = cpu_read_sp_mcycle(true);      \
    cpu_registers.sp &= 0xFFFF;              \
                                            \
    reg_hi = cpu_read_sp_mcycle();           \
    cpu_registers.sp &= 0xFFFF;              \
}

#define cpu_routine_call_conditional_nnnn(cond)      \
{                                                   \
    uint32_t temp = cpu_read_pc_mcycle();            \
    cpu_registers.pc &= 0xFFFF;                      \
                                                    \
    temp |= ((uint32_t)cpu_read_pc_mcycle()) << 8;   \
    cpu_registers.pc &= 0xFFFF;                      \
                                                    \
    if (cond)                                       \
    {                                               \
        cpu_idu_mcycle(cpu_registers.sp);            \
                                                    \
        cpu_registers.sp--;                         \
        cpu_registers.sp &= 0xFFFF;                  \
                                                    \
        const uint8_t pchi =                         \
            (cpu_registers.pc >> 8) & 0xFF;          \
                                                    \
        cpu_write_mcycle(cpu_registers.sp, pchi);    \
                                                    \
        cpu_registers.sp--;                         \
        cpu_registers.sp &= 0xFFFF;                  \
                                                    \
        const uint8_t pclo =                         \
            cpu_registers.pc & 0xFF;                 \
                                                    \
        cpu_write_mcycle(cpu_registers.sp, pclo);    \
                                                    \
        cpu_registers.pc = temp;                    \
    }                                               \
}


#define cpu_routine_ret_conditional(cond)            \
{                                                   \
    cpu_advance_mcycles();                          \
                                                    \
    if (cond)                                       \
    {                                               \
        uint32_t temp = cpu_read_sp_mcycle(true);    \
        cpu_registers.sp &= 0xFFFF;                  \
                                                    \
        temp |= ((uint32_t)cpu_read_sp_mcycle())     \
                << 8;                               \
                                                    \
        cpu_registers.sp &= 0xFFFF;                  \
                                                    \
        cpu_advance_mcycles();                      \
                                                    \
        cpu_registers.pc = temp;                    \
    }                                               \
}

#define cpu_routine_jp_conditional_nnnn(cond)                                    \
{                                                                                \
    uint32_t temp = cpu_read_pc_mcycle();                                        \
    cpu_registers.pc &= 0xFFFF;                                                  \
    temp |= ((uint32_t)cpu_read_pc_mcycle()) << 8;                               \
    cpu_registers.pc &= 0xFFFF;                                                  \
    if (cond)                                                                    \
    {                                                                            \
        cpu_advance_mcycles();                                                   \
        cpu_registers.pc = temp;                                                 \
    }                                                                            \
}

#define cpu_routine_jr_conditional_n(cond)           \
{                                                   \
    const uint8_t temp = cpu_read_pc_mcycle();       \
    cpu_registers.pc &= 0xFFFF;                      \
                                                    \
    if (cond)                                       \
    {                                               \
        cpu_idu_mcycle(cpu_registers.pc);            \
                                                    \
        cpu_registers.pc =                           \
            (cpu_registers.pc + (int8_t)temp)        \
            & 0xFFFF;                               \
    }                                               \
}

#define cpu_routine_rlc_8(reg8)                                                  \
{                                                                                \
    SET_FLAG_SUBTRACT(0);                                                        \
    SET_FLAG_HALF_CARRY(0);                                                      \
    SET_FLAG_CARRY(((reg8 & 0x80) != 0));                                        \
    reg8 = (reg8 << 1) | GET_FLAG_CARRY;                                         \
    SET_FLAG_ZERO(reg8 == 0);                                                    \
}

#define cpu_routine_rrc_8(reg8)                                                  \
{                                                                                \
    SET_FLAG_SUBTRACT(0);                                                        \
    SET_FLAG_HALF_CARRY(0);                                                      \
    SET_FLAG_CARRY((reg8 & 0x01) != 0);                                          \
    reg8 = (reg8 >> 1) | (GET_FLAG_CARRY << 7);                                  \
    SET_FLAG_ZERO(reg8 == 0);                                                    \
}

#define cpu_routine_rl_8(reg8)                                                   \
{                                                                                \
    SET_FLAG_SUBTRACT(0);                                                        \
    SET_FLAG_HALF_CARRY(0);                                                      \
    uint32_t temp = GET_FLAG_CARRY;                                              \
    SET_FLAG_CARRY((reg8 & 0x80) != 0);                                          \
    reg8 = (reg8 << 1) | temp;                                                   \
    SET_FLAG_ZERO(reg8 == 0);                                                    \
}

#define cpu_routine_rr_8(reg8)                                                   \
{                                                                                \
    SET_FLAG_SUBTRACT(0);                                                        \
    SET_FLAG_HALF_CARRY(0);                                                      \
    uint32_t temp = GET_FLAG_CARRY;                                              \
    SET_FLAG_CARRY((reg8 & 0x01) != 0);                                          \
    reg8 = (reg8 >> 1) | (temp << 7);                                            \
    SET_FLAG_ZERO(reg8 == 0);                                                    \
}

#define cpu_routine_sla_8(reg8)                                                  \
{                                                                                \
    SET_FLAG_SUBTRACT(0);                                                        \
    SET_FLAG_HALF_CARRY(0);                                                      \
    SET_FLAG_CARRY((reg8 & 0x80) != 0);                                          \
    reg8 = reg8 << 1;                                                            \
    SET_FLAG_ZERO(reg8 == 0);                                                    \
}

#define cpu_routine_sra_8(reg8)                                                  \
{                                                                                \
    SET_FLAG_SUBTRACT(0);                                                        \
    SET_FLAG_HALF_CARRY(0);                                                      \
    SET_FLAG_CARRY((reg8 & 0x01) != 0);                                          \
    reg8 = (reg8 & 0x80) | (reg8 >> 1);                                          \
    SET_FLAG_ZERO(reg8 == 0);                                                    \
}

#define cpu_routine_swap_8(reg8)                                                 \
{                                                                                \
    SET_FLAG_SUBTRACT(0);                                                        \
    SET_FLAG_HALF_CARRY(0);                                                      \
    SET_FLAG_CARRY(0);                                                           \
    reg8 = ((reg8 >> 4) | (reg8 << 4));                                          \
    SET_FLAG_ZERO(reg8 == 0);                                                    \
}

#define cpu_routine_srl_8(reg8)                                                  \
{                                                                                \
    SET_FLAG_SUBTRACT(0);                                                        \
    SET_FLAG_HALF_CARRY(0);                                                      \
    SET_FLAG_CARRY((reg8 & 0x01) != 0);                                          \
    reg8 = reg8 >> 1;                                                            \
    SET_FLAG_ZERO(reg8 == 0);                                                    \
}

#define cpu_routine_bit_n_8(bitn, reg8)                                          \
{                                                                                \
    SET_FLAG_SUBTRACT(0);                                                        \
    SET_FLAG_HALF_CARRY(1);                                                      \
    SET_FLAG_ZERO((reg8 & (1 << bitn)) == 0);                                    \
}

#define cpu_routine_bit_n_ptr_hl(bitn)                                           \
{                                                                                \
    const uint8_t temp = cpu_read_mcycle(cpu_registers.hl);                      \
    SET_FLAG_SUBTRACT(0);                                                        \
    SET_FLAG_HALF_CARRY(1);                                                      \
    SET_FLAG_ZERO((temp & (1 << bitn)) == 0);                                    \
}

#define cpu_routine_res_n_8(bitn, reg8)                                          \
{                                                                                \
    reg8 &= ~(1 << bitn);                                                        \
}

#define cpu_routine_res_n_ptr_hl(bitn)                                           \
{                                                                                \
    uint8_t temp = cpu_read_mcycle(cpu_registers.hl);                            \
    cpu_write_mcycle(cpu_registers.hl, temp &(~(1 << bitn)));                    \
}

#define cpu_routine_set_n_8(bitn, reg8)                                          \
{                                                                                \
    reg8 |= (1 << bitn);                                                         \
}

#define cpu_routine_set_n_ptr_hl(bitn)                                           \
{                                                                                \
    uint32_t temp = cpu_read_mcycle(cpu_registers.hl);                           \
    cpu_write_mcycle(cpu_registers.hl, temp | (1 << bitn));                      \
}
