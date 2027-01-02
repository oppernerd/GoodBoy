#pragma once

#include <stdint.h>
#include "dma.h"
#include "clock_phase.h"
#include "host_codegen.h"
#include "memory_debugger.h"
#include "apu.h"
#include "cgb_clock.h"

#define CLEAR_BIT(number, bit)		number &= ~(1UL << bit)
#define CHECK_BIT(number, bit)		((number >> bit) & 1U)
#define CHANGE_BIT(number, value, bit) number ^= (-value ^ number) & (1UL << bit)
#define BIT(n) (1 << (n))

const uint16_t ADDR_IO_IF = 0xFF0F; // Interrupt flag
const uint16_t ADDR_IO_IE = 0xFFFF; // Interrupt enable

constexpr uint32_t MEMORY_SIZE = 64 * 1024;
constexpr uint32_t ERAM_SIZE = 128 * 1024;;

extern uint8_t memory[MEMORY_SIZE];
extern uint8_t cgb_vram_bank1[0x2000];
void memory_bus_init_vram();
void memory_bus_write_vram_dma(uint16_t addr, uint8_t value);
void memory_bus_write_cgb_oam(uint16_t addr, uint8_t value);

// Call on cold power-up, not a CPU-only reset or state load.
void memory_bus_init_wram();
// The boot firmware-expanded OBJ0, OBJ1, BG0 triplet (24 bytes).
const uint8_t* memory_bus_boot_compat_palettes();
// Native CGB optical port. Call input/callback functions on the emulation
// worker at the guest event boundary, not from an unsynchronized host thread.
// Output callbacks report actual LED transitions in CGB master periods.
using memory_bus_ir_output_callback = void (*)(bool light, uint64_t master_ticks);
void memory_bus_reset_infrared();
void memory_bus_set_infrared_input(bool light);
void memory_bus_set_infrared_input_at(uint64_t master_ticks, bool light);
void memory_bus_set_infrared_sync_callback(void (*callback)());
bool memory_bus_infrared_led();
void memory_bus_set_infrared_output_callback(memory_bus_ir_output_callback callback);


// MBC5 motor duty cycle, using the core's existing frame clock.
// The worker binds the counter and publishes once per completed frame.
// The presentation thread reads a coherent pair of cumulative counters.
struct memory_bus_rumble_sample
{
	uint32_t frames;
	uint32_t on_clocks;
};
bool memory_bus_bind_rumble_clock(const uint32_t& counter);
void memory_bus_rumble_frame_boundary(uint32_t frame_clocks);
memory_bus_rumble_sample memory_bus_rumble_snapshot();
void memory_bus_reset_rumble();

// Refresh both derived cartridge address decoders after load/close or
// direct restoration of cartridge/MBC state. Not a clocked event.
void memory_bus_refresh_cartridge_mapping();

// Worker-only inspection of decoded backing storage. No CPU bus
// arbitration, device reads, register side effects or clock dispatch.
// Returns false for unmapped and dynamic/device-only locations.
bool memory_bus_debug_peek(uint16_t addr, uint8_t& value);
// Worker-only direct RAM edits, never a clocked bus write.
memory_debug_banks memory_bus_debug_banks(uint16_t addr);
std::optional<memory_debug_span> memory_bus_debug_bank_span(uint16_t addr, uint16_t bank);
bool memory_bus_debug_peek_bank(uint16_t addr, uint16_t bank, uint8_t& value);
bool memory_bus_debug_writable(uint16_t addr, uint16_t bank = memory_debug_mapped_bank);
memory_debug_write_result memory_bus_debug_write(uint16_t addr, uint8_t value, uint16_t bank = memory_debug_mapped_bank);

// Unclocked GameShark writes, restricted to ordinary byte-addressed RAM.
// This path never switches mapper/WRAM banks or accesses device registers.
enum class cheat_ram_target : uint8_t { mapped, sram_bank, wram_bank };
bool memory_bus_cheat_write(uint16_t addr, uint8_t value, cheat_ram_target target, uint8_t bank);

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
	bool envelope_aperture = false;
};

void memory_bus_open_cpu_read(uint16_t addr);
void memory_bus_close_cpu_read(uint16_t addr);
bool memory_bus_oam_read_needs_aperture(uint16_t addr);

static inline bool memory_bus_cpu_read_has_strobe(uint16_t addr)
{
	return (addr >= 0xFE00 && addr <= 0xFEFF && memory_bus_oam_read_needs_aperture(addr)) ||
		(addr >= 0xFF30 && addr <= 0xFF3F);
}

static inline bool memory_bus_cpu_read_pcm_aperture(uint16_t addr)
{
	return (addr == 0xFF76 || addr == 0xFF77) &&
		cgb_clock.native_mode && cgb_clock.double_speed;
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
	if (memory_bus_cpu_read_pcm_aperture(addr))
		return { { 4 }, false, 0, { 2 }, false, true };

	// ASAM and BENA/CAZU select OAM and wave RAM during CPU read apertures.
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

// A CPU bus read has the same retained pin observations regardless of
// which decoder will consume the byte. The owning read window advances
// the common clock; the observer only holds pin values within that M-cycle.
struct cpu_bus_read_observation
{
	clock_precharged_bus<uint8_t> data;
	apu_pcm_envelope_pins envelope;

	void observe(uint16_t addr, const cpu_bus_read_plan& plan)
	{
		if (plan.envelope_aperture)
			envelope = apu_pcm_envelope_sample(addr);
		else if (plan.discharge_mask)
			data.observe(memory_bus_read(addr), plan.discharge_mask);
	}

	uint8_t resolve(uint16_t addr, uint8_t value) const
	{
		value = data.resolve(value);
		return envelope.ticking ? apu_pcm_envelope_resolve(addr, envelope, value) : value;
	}
};

// A driven strobe or repeated precharge observations are uncommon.
// Keep their scheduler out of the usual single-sample read path.
// The caller supplies the final sample so PC/IDU side effects stay
// with the CPU. Debug/DMA peeks bypass this CPU-only aperture entirely.
template<typename Sample>
GOODBOY_NOINLINE
uint8_t memory_bus_execute_read_aperture(uint16_t addr,
	const cpu_bus_read_plan& plan, uint8_t prefix, Sample sample_data)
{
	const clock_position sample = plan.sample.offset(prefix);
	uint8_t value = 0;
	cpu_bus_read_observation pins;
	clock_position event = plan.aperture.offset(prefix);
	clock_execute_events(sample.clock, [&]() { return event; },
		[&](clock_position p) {
			if (p == sample)
			{
				value = pins.resolve(addr, sample_data());
				// Operand/data reads sample while the strobe is held.
				// Opcode fetch has its own close-before-sample path.
				if (plan.drive_aperture)
					memory_bus_close_cpu_read(addr);
				event = clock_position::end();
			}
			else if (plan.envelope_aperture)
			{
				pins.observe(addr, plan);
				event = sample;
			}
			else if (plan.drive_aperture)
			{
				memory_bus_open_cpu_read(addr);
				event = sample;
			}
			else
			{
				pins.observe(addr, plan);
				++event.clock;
				if (event.key() >= sample.key())
					event = sample;
			}
		});
	return value;
}

// CPU write timing is described by bus events, not by CPU instructions.
// Each event commits a bus value or observes it at a destination pin,
// at an explicit clock/phase boundary. Observations do not repeat I/O writes.
// A plan can begin at the retained fetch tail or at the normal M-cycle start.
struct cpu_bus_write_data
{
	uint8_t value;
	void (*observe)(uint8_t);
	constexpr cpu_bus_write_data(uint8_t value = 0,
		void (*observe)(uint8_t) = nullptr)
		: value(value), observe(observe) {}
};
using cpu_bus_write_event = clock_value_event<cpu_bus_write_data>;

struct cpu_bus_write_plan
{
	bool overlap_fetch_tail;
	uint8_t count;
	cpu_bus_write_event events[2];

	// Captured values, not live references to CPU registers. Each
	// destination samples at its own phase; no global write delay.
	static constexpr cpu_bus_write_plan empty()
	{
		return { false, 0, {} };
	}
	static constexpr cpu_bus_write_plan commit(clock_position pos, uint8_t value,
		bool overlap = false)
	{
		return { overlap, 1, { cpu_bus_write_event::at(pos, value), {} } };
	}
	static constexpr cpu_bus_write_plan transition(cpu_bus_write_event first,
		cpu_bus_write_event second, bool overlap = false)
	{
		return { overlap, 2, { first, second } };
	}
};

bool memory_bus_plan_io_write(const uint16_t addr, const uint8_t value,
	cpu_bus_write_plan& plan);

// Coarse address decode for the ordinary write fast path. Individual
// APU/PPU latch phase policies belong only to their owning subsystem.
static inline bool memory_bus_cpu_write_may_be_phased(const uint16_t addr)
{
	return addr == ADDR_IO_IF || addr == 0xFF04 || addr == 0xFF55 ||
		(addr >= 0xFF10 && addr <= 0xFF4B);
}

extern uint8_t memory[MEMORY_SIZE];
extern uint8_t eram[ERAM_SIZE];
