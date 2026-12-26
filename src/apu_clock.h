#pragma once
#include "apu.h"
#include "cgb_clock.h"
#include "clock_phase.h"
#include "timer.h"
#include "timing_debug.h"
#include <bit>

// Native guest PCM rate, shared by the resampler and quiet scheduler.
inline constexpr uint32_t APU_SAMPLE_RATE = 48000;

// Internal APU/scheduler clock interface. The retained state lives once
// in apu.cpp; all register writes/reset paths still drive it there.
extern audio_register_set* audio_registers;
extern uint16_t wave_freq_counter;

// DIV12 changes the input to BARA, not its sampling clock. The timer
// revokes the quiet certificate; the next APU phase resolves the input.
void apu_on_div12_transition(bool falling = false);
// Ordinary DIV write on CGB-D/E; speed-switch resets are separate.
void apu_on_cgb_div_write();
// Natural divider advancement can share a sampling edge with BARA.
void apu_on_div12_transition(bool falling, bool natural);
// The selector retains a pulse from the old tap across its reset.
void apu_on_cgb_speed_switch_div_reset(bool falling);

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
	// Complete future four-T samples known to retain the previous
	// digital mixer input. The PCM boundary is always excluded.
	extern uint8_t apu_raw_quiet_samples;
	extern uint32_t apu_out_accumulator;
	extern uint8_t apu_phase;
	extern clock_quiet_input<uint16_t> apu_control_quiet;
	extern uint8_t noise_live_phases;
	extern bool wave_clock_pending;
	extern bool wave_counter_quiet;

	void apu_tick_control_transition(uint16_t divider_key);
	void apu_tick_cgb_control_transition(uint16_t divider_key);
	void apu_tick_cgb_noise();
	extern uint8_t cgb_noise_countdown;
	void apu_tick_raw_sample();
    void apu_tick_cgb_raw_sample();
	inline void apu_advance_raw_quiet(unsigned samples)
	{
		apu_raw_quiet_samples -= uint8_t(samples);
		apu_out_accumulator += samples * APU_SAMPLE_RATE;
#if CORE_TIMING_DEBUG
		timing_debug.apu_raw_samples += samples;
#endif
	}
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

	template<bool Cgb = false>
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

		if constexpr (Cgb)
		{
			if (APU_STATUS_NOISE && cgb_noise_countdown && !--cgb_noise_countdown)
				apu_tick_cgb_noise();
		}
		else apu_tick_noise(old_noise_restart);
	}
}

template<bool Cgb>
inline void apu_clock_tick_model()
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
			apu_tick_channels<Cgb>(false);
		}
		else if constexpr (Cgb)
            apu_tick_cgb_control_transition(uint16_t((timer_internal_sysclk & cgb_clock.apu_div_mask() ? 0x1000 : 0) | 1));
		else
            apu_tick_control_transition(uint16_t((timer_internal_sysclk & cgb_clock.apu_div_mask() ? 0x1000 : 0) | 1));
	}

	if (++apu_sample_clock == 4)
	{
		if (apu_raw_quiet_samples)
		{
			apu_sample_clock = 0;
			apu_advance_raw_quiet(1);
		}
		else if constexpr (Cgb)
            apu_tick_cgb_raw_sample();
        else
            apu_tick_raw_sample();
	}
}

inline void apu_clock_tick() { apu_clock_tick_model<false>(); }
inline void apu_cgb_clock_tick() { apu_clock_tick_model<true>(); }

namespace apu_clock_detail
{
    // At double speed the CPU normally offers only one or two APU dots.
    // Retain a local certificate across CPU windows instead of advancing
    // every oscillator coordinate separately at each visit. The low byte
    // is the remaining certified dots, the high byte is consumed dots
    // not yet materialized. Their sum never exceeds 255.
    extern uint16_t cgb_quiet_credit;
    void apu_cgb_double_clock_live();

    // Called before any input edge or external APU observation. This
    // coordinate counts completed APU dots, not CPU or master edges:
    // a DIV notification can arrive before the current dot's APU phase.
    void apu_cgb_materialize_quiet();
    inline void apu_cgb_flush_quiet()
    {
        if (cgb_quiet_credit) apu_cgb_materialize_quiet();
    }
}

inline void apu_cgb_double_clock_tick()
{
    using namespace apu_clock_detail;
#if CORE_TIMING_DEBUG
    apu_cgb_clock_tick();
#else
    if (uint8_t(cgb_quiet_credit))
        cgb_quiet_credit += 0xff; // one dot: remaining--, consumed++
    else
        apu_cgb_double_clock_live();
#endif
}

// Return a certified prefix without touching the oscillator state.
// Once the prefix is exhausted, the ordinary dot path handles the
// next terminal edge using its original absolute clock coordinates.
inline uint8_t apu_cgb_double_quiet_prefix(uint8_t dots)
{
    using namespace apu_clock_detail;
#if CORE_TIMING_DEBUG
    return 0;
#else
    const uint8_t credit = uint8_t(cgb_quiet_credit);
    const uint8_t span = credit < dots ? credit : dots;
    cgb_quiet_credit += uint16_t(span) * 0xff;
    return span;
#endif
}


// A prefix of a timer/LCD-quiet window may omit APU calls only if
// no local control, wave, noise or uncertified raw-sample boundary is
// reached. A certified constant raw sample is just a resampler-coordinate
// increment. Return zero without modifying state for spans under two local ticks.
template<bool Cgb = false>
inline uint8_t apu_try_advance_quiet_clocks(uint8_t clocks)
{
	using namespace apu_clock_detail;
	// Stop before the first raw sample not covered by the certificate.
	unsigned span = 3 - apu_sample_clock + 4 * unsigned(apu_raw_quiet_samples);
	if (span > clocks) span = clocks;
	if (span < 2) return 0;

	if (APU_POWER_STATUS)
	{
		if (!apu_control_quiet.armed()) return 0;
        if constexpr (Cgb)
        {
            // The CGB prescaler counts dots, not CPU edges. Its terminal
            // reload observes the absolute dot coordinate and may change LFSR.
            if (APU_STATUS_NOISE && cgb_noise_countdown)
            {
                if (cgb_noise_countdown <= 2) return 0;
                if (span >= cgb_noise_countdown) span = cgb_noise_countdown - 1;
            }
        }
        else
        {
		// Duplicate the eight-bit mask to include a wrapped phase.
		const unsigned live = (unsigned(noise_live_phases) |
			(unsigned(noise_live_phases) << 8)) >> (apu_phase + 1);
		if (live & 3) return 0;
		if (live)
		{
			const unsigned quiet = std::countr_zero(live);
			if (span > quiet) span = quiet;
		}

        }
		if (wave_counter_quiet)
		{
			if (wave_freq_counter <= 2) return 0;
			if (wave_freq_counter <= span) span = wave_freq_counter - 1;
			wave_freq_counter -= span;
		}
		else if (wave_clock_pending)
			return 0;

        if constexpr (Cgb)
            if (APU_STATUS_NOISE && cgb_noise_countdown)
                cgb_noise_countdown -= span;
		apu_phase = (apu_phase + span) & 7;
	}

	const unsigned elapsed = apu_sample_clock + span;
	apu_sample_clock = elapsed & 3;
	const unsigned samples = elapsed >> 2;
	if (samples)
		apu_advance_raw_quiet(samples);
#if CORE_TIMING_DEBUG
	timing_debug.apu_clocks += span;
#endif
	return uint8_t(span);
}
