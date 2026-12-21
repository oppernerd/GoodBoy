#pragma once
#include "apu.h"
#include "clock_phase.h"
#include "timer.h"
#include "timing_debug.h"

// Internal APU/scheduler clock interface. The retained state lives once
// in apu.cpp; all register writes/reset paths still drive it there.
extern audio_register_set* audio_registers;
extern uint16_t wave_freq_counter;

// DIV12 changes the input to BARA, not its sampling clock. The timer
// revokes the quiet certificate; the next APU phase resolves the input.
void apu_on_div12_transition();

namespace apu_clock_detail
{
	using apu_counter3 = clock_ripple_counter<3>;

	// In this certified nonterminal interval, only JESO's falling edge
	// clocks a TFF. KYKU's level is derived from the retained APU phase.
	static constexpr uint8_t NOISE_COUNT_PHASES = 0x80;

	// CH4: JYCO/JYRE/JYFU feed GARY, which reloads the prescaler and
	// clocks a separate 14-stage ripple divider. GONE resets the LFSR,
	// not that divider. JERY gates the prescaler through KYKU.
	struct noise_clock_pipeline
	{
		uint16_t ripple = 0;
		uint8_t prescaler = 0;
		bool gary = false;
		bool gora = false;
		bool gaty = false;
		bool frequency_enabled = false;
		bool prescaler_clock = true; // KYKU/KANU: JERY OR JESO
		bool lfsr_clock = false;
		bool feedback = false; // JOTO, clocked on the falling selected tap
	};
	extern noise_clock_pipeline noise_clock;

	extern uint8_t apu_sample_clock;
	extern uint8_t apu_phase;
	extern clock_quiet_input<uint16_t> apu_control_quiet;
	extern uint8_t noise_live_phases;
	extern bool wave_clock_pending;
	extern bool wave_counter_quiet;

	void apu_tick_control_transition(uint16_t divider_key);
	void apu_tick_raw_sample();
	void apu_tick_wave_ram();
	void apu_wave_frequency_edge();
	void apu_tick_noise_live(bool old_restart);

	inline void apu_tick_noise(bool old_restart)
	{
		const uint8_t live = noise_live_phases;
		if (!(live & (1u << apu_phase)))
			return;

		if (live == NOISE_COUNT_PHASES)
		{
			// The phase-7 edge follows the implicit high KYKU level.
			// GARY is low, so only the prescaler count changes.
			noise_clock.prescaler = apu_counter3::next(noise_clock.prescaler);
			if (apu_counter3::terminal(noise_clock.prescaler))
			{
				noise_clock.prescaler_clock = false;
				noise_live_phases = 0xaa;
			}
		}
		else
			apu_tick_noise_live(old_restart);
	}

	inline void apu_tick_channels(bool old_noise_restart)
	{
		if (wave_counter_quiet)
		{
			if (clock_period_edge(wave_freq_counter))
			{
				wave_counter_quiet = false;
				apu_wave_frequency_edge();
			}
		}
		else if (wave_clock_pending)
			apu_tick_wave_ram();

		apu_tick_noise(old_noise_restart);
	}
}

inline void apu_clock_tick()
{
	using namespace apu_clock_detail;
#if CORE_TIMING_DEBUG
	timing_debug.apu_clocks++;
#endif

	if (APU_POWER_STATUS)
	{
		// The trigger, envelope and sweep blocks retain their sampled
		// state while their common inputs remain quiet. Keep the local
		// oscillator advancing, including in HALT.
		// The timer invalidates on either DIV12 transition, including
		// DIV reset. Only the cold control path needs the actual level.
		if (apu_control_quiet.armed())
		{
			apu_phase = apu_counter3::next(apu_phase);
			// All restart FFs are low while the certificate holds.
			apu_tick_channels(false);
		}
		else
			apu_tick_control_transition(uint16_t((timer_internal_sysclk & 0x1000) | 1));
	}

	if (++apu_sample_clock == 4)
		apu_tick_raw_sample();
}

// A prefix of a timer/LCD-quiet window may omit APU calls only if
// no local control, wave, noise or raw-sample boundary is reached.
// Return zero without modifying state if fewer than two T-clocks
// can be coalesced. The caller retains its accounting at each T.
inline uint8_t apu_try_advance_quiet_clocks(uint8_t clocks)
{
	using namespace apu_clock_detail;
	// Stop before, not on, the next four-clock raw sample.
	unsigned span = 3 - apu_sample_clock;
	if (span > clocks) span = clocks;
	if (span < 2) return 0;

	if (APU_POWER_STATUS)
	{
		if (!apu_control_quiet.armed()) return 0;
		// Duplicate the eight-bit mask to include a wrapped phase.
		const unsigned live = (unsigned(noise_live_phases) |
			(unsigned(noise_live_phases) << 8)) >> (apu_phase + 1);
		if (live & 3) return 0;
		if (live & 4) span = 2;

		if (wave_counter_quiet)
		{
			if (wave_freq_counter <= 2) return 0;
			if (wave_freq_counter <= span) span = wave_freq_counter - 1;
			wave_freq_counter -= span;
		}
		else if (wave_clock_pending)
			return 0;

		apu_phase = (apu_phase + span) & 7;
	}

	apu_sample_clock += span;
#if CORE_TIMING_DEBUG
	timing_debug.apu_clocks += span;
#endif
	return uint8_t(span);
}
