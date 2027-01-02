#include "host_console.h"
#include "save_state.h"
#include "cgb_clock.h"
#include "timing_debug.h"
#include "clock_phase.h"
#include "apu.h"
#include "cart.h"
#include "huc3.h"
#include "apu_clock.h"
#include "timer.h"
#include "cpu.h"
#include "host_audio_pacing.h"
#include "host_audio_stretch.h"
#include "host_audio_output.h"
#include "host_codegen.h"
#include "memory_bus.h"
#include "debug_log.h"
#include "emulator_core.h"
#include "presentation.h"
#include <SDL3/SDL.h>
#include <stdio.h>
#include <algorithm>
#include <cmath>
#include <chrono>
#include <cstdlib>
#include <atomic>

// Keep uncommon or lower-frequency work out of the per-T dispatcher.
// This boundary affects host code generation, not the emulated clocks.


using namespace apu_clock_detail;

const uint32_t APU_SAMPLES_PER_FRAME = 17556;
const uint32_t APU_OUT_SAMPLES_PER_FRAME = (APU_SAMPLE_RATE / 60);
const uint32_t APU_INTERNAL_SAMPLE_RATE = 4194304 / 4;
uint8_t apu_clock_detail::apu_sample_clock = 0;
uint16_t apu_clock_detail::cgb_quiet_credit = 0;
uint8_t apu_clock_detail::apu_raw_quiet_samples = 0;
// The last materialized square-clock position in this four-T raw sample.
static uint8_t square_clock_checkpoint = 0;
// The resampler coordinate advances for every raw interval, including
// omitted visits. Materialize square clocks before a write/control edge
// or a full raw sample. No quiet run crosses an output-bin boundary.
static uint32_t square_clock_raw_checkpoint = 0;
// Four copies of the DMG trigger path:
// D7 write latch -> DOVA/APU_PHI start FF -> SR latch -> channel restart FF.
// Bit 6 is sampled by ANUJ (clk_t4 & apu_wr), one T before APU_PHI.
// Channel-local phase counters continue in HALT and reset with NR52 power.
// Phase 0 is the completed CPU M-cycle, as measured in the DMG-CPU B netlist.
uint8_t apu_clock_detail::apu_phase = 0;
clock_quiet_input<uint16_t> apu_clock_detail::apu_control_quiet;
static clock_pulse_bank apu_trigger_write;
static uint8_t apu_trigger_start = 0;
static clock_pulse_bank apu_trigger_sr;
static uint8_t apu_restart_high = 0;
// BARA samples inverted DIV12. CARU, BYLU and the envelope clock FFs
// constitute the three-bit low-frequency ripple clock.
static bool apu_div_latched = false;
// On a coincident CGB double-speed divider/BARA edge, the newly
// falling input settles after BARA has sampled the old high level.
static bool cgb_apu_div_sample_hold = false;
static uint8_t apu_frame_ripple = 0;
struct apu_envelope_latch
{
	bool tick = false;
	bool stopped = false;
};
static apu_envelope_latch env1_latch, env2_latch, env4_latch;
static bool sweep_tick_latch = false;
// The two eleven-bit adder operands are latched by BYTE. ARYL is
// different: its carry-in and overflow mask remain combinational.
static uint16_t sweep_adder_a = 0, sweep_adder_b = 0;
// KALA loads the serial shifter and BYRA/CAJA/COPA complemented count.
// FARE/FYTE start the FEMU gate on restart; BEXA starts that same gate.
static uint16_t sweep_shift_operand = 0;
static uint8_t sweep_shift_count = 0;
static bool sweep_fare = false, sweep_fyte = false;
static bool sweep_previous_restart = false;
static bool sweep_femu = false, sweep_byte = false, sweep_shift_clock = true;
// Cache the existing settled-clock predicate. Only FEKU, NR10, a frame
// ripple or reset can wake a settled sweep circuit; keep processing until
// the existing latch/clock levels have settled again.
static bool sweep_clock_pending = true;
// CGB's sweep load extends beyond the shared FEKU restart pulse.
// Only a sweep ripple needs to inspect this dot-coordinate deadline.
static uint64_t cgb_sweep_restart_release = 0;
// A double-speed write can open a square period load on the alternate
// local 2 MHz phase, before the primary restart FF samples it.
static bool cgb_sq1_alt_reload = false, cgb_sq2_alt_reload = false;
// Preserve the old NRx4 frequency-bank transition and the cold
// alternate aperture separately from the visible oscillator countdown.
// The latter is a retained phase, not a two-dot advance of the PWM.
static bool cgb_sq1_trigger_bit10_fall = false;
static bool cgb_sq1_cold_alt_aperture = false;
// Retain the CPU clock domain of the primary period load. A running
// normal-speed square observed through the double-speed write receiver
// can expose the pending 2 MHz edge at the alternate aperture.
static bool cgb_sq1_start_double_speed = false;
// Late-CGB restart aperture: sample the live bank at NR14, then
// consume the resulting edge at the first period-load phase.
static bool cgb_sq1_bank_step = false;
static uint8_t cgb_sq1_bank_position = 0;
// A cold-start PWM remains suppressed until a duty edge is acquired.
// Materialize from reload.period only at writes/restarts; no tick check.
static bool cgb_sq1_pwm_suppressed = false;
static bool cgb_sq1_terminal_hold = false;
static uint16_t cgb_sq1_start_period = 0;
// Retain the CPU-write phase until the primary restart FF. In double
// speed the earlier frequency load and duty-latch aperture differ.
static uint8_t cgb_sq1_trigger_write_phase = 0xff, cgb_sq2_trigger_write_phase = 0xff;
// Period actually acquired at the last PWM edge, not the live register
// value. Zero denotes restart latency (no periodic load acquired yet).
struct cgb_square_reload
{
	uint16_t period = 0;
	bool pwm_rise = false;
};
static cgb_square_reload cgb_sq1_reload, cgb_sq2_reload;
// Cache the existing idle SRAM/oscillator predicate, not DAVO's
// channel-active bit. The CPU port and restart propagation can wake it.
bool apu_clock_detail::wave_clock_pending = true;
// Bit n denotes a live CH4 transition on local phase n. Reset and
// control wakeups reopen every phase until GONE/GORA/GATY settle.
uint8_t apu_clock_detail::noise_live_phases = 0xff;
// Retained periodic CH4 checkpoint. No additional per-T clock is needed.
static bool noise_silent_deferred = false;
static uint32_t noise_silent_checkpoint = 0;
static void apu_materialize_silent_noise();
// With the CPU port disconnected and DAVO/GUGU settled, only the
// HEFO counter runs until the next SRAM wordline pulse.
bool apu_clock_detail::wave_counter_quiet = false;
static bool sq1_clock_enabled = false, sq2_clock_enabled = false;
static uint8_t sq1_pwm_latch = 0, sq2_pwm_latch = 0;

static void apu_reset_trigger_latches()
{
	apu_raw_quiet_samples = 0;
	apu_control_quiet.invalidate();
	apu_phase = 0;
	apu_div_latched = false;
	cgb_apu_div_sample_hold = false;
	apu_frame_ripple = 0;
	env1_latch = env2_latch = env4_latch = {};
	sweep_tick_latch = false;
	sweep_adder_a = sweep_adder_b = 0;
	sweep_shift_operand = 0;
	sweep_shift_count = 0;
	sweep_fare = sweep_fyte = sweep_previous_restart = false;
	sweep_femu = sweep_byte = false;
	sweep_shift_clock = true;
	sweep_clock_pending = true;
	cgb_sweep_restart_release = 0;
	cgb_sq1_alt_reload = cgb_sq2_alt_reload = false;
	cgb_sq1_trigger_bit10_fall = false;
	cgb_sq1_cold_alt_aperture = false;
	cgb_sq1_start_double_speed = false;
	cgb_sq1_bank_step = false;
	cgb_sq1_bank_position = 0;
	cgb_sq1_pwm_suppressed = false;
	cgb_sq1_terminal_hold = false;
	cgb_sq1_start_period = 0;
	cgb_sq1_trigger_write_phase = cgb_sq2_trigger_write_phase = 0xff;
	cgb_sq1_reload = cgb_sq2_reload = {};
	wave_clock_pending = true;
	wave_counter_quiet = false;
	sq1_clock_enabled = sq2_clock_enabled = false;
	noise_silent_deferred = false;
	sq1_pwm_latch = sq2_pwm_latch = 0;
	apu_trigger_write = {};
	apu_trigger_sr = {};
	apu_trigger_start = apu_restart_high = 0;
}

template<bool Cgb> static void apu_tick_trigger_latches();
template<bool Cgb> static void apu_tick_period_latches();


static std::atomic<bool> apu_debug_requested{false};
static bool apu_debug_active = false;
// SDL thread publishes the requested monitor mask; the worker owns
// the acknowledged mixer mask. Bits 0-3 are SQ1, SQ2, wave and noise.
static std::atomic<uint8_t> apu_debug_mutes_requested{0};
static uint8_t apu_debug_mutes = 0;
static bool apu_debug_partial = false;
static void apu_render_debug(bool completed_pcm);
static uint8_t sq1_sample_buffer[APU_SAMPLES_PER_FRAME];
static uint8_t sq2_sample_buffer[APU_SAMPLES_PER_FRAME];
static uint8_t wave_sample_buffer[APU_SAMPLES_PER_FRAME];
static uint8_t noise_sample_buffer[APU_SAMPLES_PER_FRAME];
static uint32_t raw_buffer_index = 0;
static uint32_t apu_debug_pcm_start = 0;


uint8_t sq1_sample_latest = 0;
uint8_t sq2_sample_latest = 0;
uint8_t wave_sample_latest = 0;
static uint8_t wave_sample_latch = 0;
// HUNO advances the playback address before BUSA/BANO/AZUS open
// the SRAM. Keep that address and the CPU-visible data aperture separate.
struct wave_fetch_pipeline
{
	uint8_t position = 0;
	uint8_t access_index = 0;
	clock_pulse_latch wordline;
	clock_data_latch<uint8_t> data;
	bool data_latch = false;
	bool access_tail = false;
};
static wave_fetch_pipeline wave_fetch;

// DAVO muxes the CPU/playback addresses at the SRAM. The sample latch
// sees the SRAM's own DOUT pins, not the CPU data-bus read driver.
struct wave_cpu_port
{
	// Inactive address drivers use the existing disconnected index.
	clock_retained_latch<uint8_t> read_index{ 0xff };
	clock_retained_latch<uint8_t> write_index{ 0xff };
};
static wave_cpu_port wave_cpu;

// The wave SRAM's variant-B sense amplifier has cross-coupled NOR
// gates. When both differential bit lines are precharged high, their
// outputs are both low and the inverted DOUT is high. This is separate
// from the AZUS-controlled sample latch, and from CPU bus readback.
static clock_retained_latch<uint8_t> wave_sram_dout{ 0xff };

void apu_open_wave_cpu_read(uint16_t addr)
{
	apu_cgb_flush_quiet();
	wave_clock_pending = true;
	wave_counter_quiet = false;
	wave_cpu.read_index.sample(uint8_t(addr & 15));
}

void apu_close_wave_cpu_read()
{
	apu_cgb_flush_quiet();
	wave_clock_pending = true;
	wave_counter_quiet = false;
	wave_cpu.read_index.sample(0xff);
}

// CH3 has independent activity and frequency-clock paths. FOZU is the
// asynchronous run latch; DAVO samples it on AJER. GUGU gates HEFO and
// is reset by DAC power loss, not by the length timer.
struct wave_clock_pipeline
{
	bool fozu = false;
	bool gyta = false;
	bool gyra = false;
	bool frequency_enabled = false; // inverse of GUGU/ch3_fdis
	bool restart_pending = false;   // projected GARA -> GYRA reload interval
	// CGB-B: a disabled-length NR34 clock reaching zero retains the
	// terminal indication until the next qualifying length clock.
	bool length_terminal_pending = false;
};
static wave_clock_pipeline wave_clock;

static void apu_stop_wave_dac()
{
	wave_clock_pending = true;
	wave_counter_quiet = false;
	wave_clock.fozu = false;
	wave_clock.frequency_enabled = false;
}

uint8_t noise_sample_latest = 0;
uint32_t apu_out_sample_index = 0;
float apu_out_samples[APU_OUT_SAMPLES_PER_FRAME * 2];
uint32_t apu_clock_detail::apu_out_accumulator = 0;
static double apu_mix_sumL = 0.0;
static double apu_mix_sumR = 0.0;
SDL_AudioStream* apu_stream = NULL;

// Host output only. The SDL playback thread owns the tempo controller.
// The emulation worker submits native, filtered PCM to its input FIFO.
// Access to the FIFO/state is serialized with SDL_LockAudioStream.
static host_audio_stretch audio_stretch;
static host_audio_output audio_output;

void apu_host_set_volume(int volume, bool muted)
{
	audio_output.set(volume, muted);
}
static host_pcm_recovery audio_pcm_recovery;
static float audio_splice_buffer[APU_OUT_SAMPLES_PER_FRAME * 2];
static constexpr unsigned audio_splice_frames = APU_SAMPLE_RATE / 500;
static bool audio_playback_started = false;
static bool audio_resume_error_reported = false; // Host-only: one dialog per failed playback epoch.
// Only the worker changes these host-delivery flags. Native mixing,
// filters and the diagnostic capture run regardless of either flag.
static bool audio_frame_stepping = false, audio_fast_forward = false;
static bool audio_discard_step_partial = false;

// SDL invokes this Get callback with the stream lock held, even when
// the emulation worker is suspended. additional_amount is INPUT-format
// bytes. Supply enough model-rate stereo PCM for the current pull.
static void SDLCALL apu_playback_callback(void*, SDL_AudioStream* stream,
	int additional_amount, int)
{
	if (additional_amount <= 0) return;
	constexpr int frame_bytes = 2 * sizeof(float);
	float output[1024 * 2];
	const int gain = audio_output.gain();
	unsigned remaining = (unsigned(additional_amount) + frame_bytes - 1) / frame_bytes;
	while (remaining)
	{
		const unsigned n = std::min(remaining, 1024u);
		audio_stretch.render(output, n);
		host_audio_output::apply(output, n * 2, gain);
		if (!SDL_PutAudioStreamData(stream, output, int(n * frame_bytes)))
			break;
		remaining -= n;
	}
}

unsigned apu_host_catchup_budget_ms(bool substantial)
{
	if (!apu_stream) return UINT32_MAX;
	if (!SDL_LockAudioStream(apu_stream)) return 0;
	const double queued = audio_stretch.queue_seconds();
	const double reserve = audio_stretch.reserve_seconds();
	SDL_UnlockAudioStream(apu_stream);

	// Keep the frame pacer's original selective PCM catch-up.
	// A genuinely slow producer accumulates debt but cannot discard
	// until it has surplus native audio beyond the current reserve.
	audio_pcm_recovery.update(substantial, true);
	if (audio_pcm_recovery.active) return UINT32_MAX;
	const double headroom_ms = (reserve + 0.010 - queued) * 1000.0;
	return headroom_ms > 0.0 ? static_cast<unsigned>(headroom_ms) : 0;
}

void apu_host_finish_catchup()
{
	audio_pcm_recovery.caught_up();
}

static void apu_reset_queue_control()
{
	audio_stretch.reset(hardware_audio_rate(current_hardware_model, APU_SAMPLE_RATE));
	audio_pcm_recovery = {};
	audio_playback_started = false;
	audio_resume_error_reported = false;
}


audio_register_set* audio_registers = (audio_register_set*)(memory + 0xFF10);

// DMG DUNA/EXES decoder truth table in duty-counter order.
// DUWO/DOME capture the decoded bit before the counter advances.
const uint8_t square_duty_cycles[32] = {
	0, 0, 0, 0, 0, 0, 1, 0,
	0, 0, 0, 0, 0, 0, 1, 1,
	0, 0, 0, 0, 1, 1, 1, 1,
	1, 1, 1, 1, 1, 1, 0, 0
};

const uint8_t wave_volume_shifts[4] = { 4, 0, 1, 2 };


const uint8_t read_or_table_nr1[5] = { 0x80, 0x3F, 0x00, 0xFF, 0xBF };
const uint8_t read_or_table_nr2[5] = { 0xFF, 0x3F, 0x00, 0xFF, 0xBF };
const uint8_t read_or_table_nr3[5] = { 0x7F, 0xFF, 0x9F, 0xFF, 0xBF };
const uint8_t read_or_table_nr4[5] = { 0xFF, 0xFF, 0x00, 0x00, 0xBF };
const uint8_t read_or_table_nr5[3] = { 0x00, 0x00, 0x70 };

uint16_t sq1_freq_counter = 0;
uint8_t sq1_length_counter = 0;
uint8_t sq1_phase = 0;
uint8_t sq1_env_volume = 0;
uint8_t sq1_env_counter = 0;
uint8_t sq1_sweep_counter = 0;
uint16_t sq1_sweep_frequency = 0;
bool sq1_sweep_enabled = false;

uint16_t sq2_freq_counter = 0;
uint8_t sq2_length_counter = 0;
uint8_t sq2_phase = 0;
uint8_t sq2_env_volume = 0;
uint8_t sq2_env_counter = 0;

uint16_t wave_freq_counter = 0;
uint16_t wave_length_counter = 0;
uint8_t wave_position = 0;
uint8_t wave_table[16] = {
	0x84, 0x40, 0x43, 0xAA, 0x2D, 0x78, 0x92, 0x3C,
	0x60, 0x59, 0x59, 0xB0, 0x34, 0xB8, 0x2E, 0xDA
};

noise_clock_pipeline apu_clock_detail::noise_clock;
uint8_t noise_length_counter = 0;
uint8_t apu_clock_detail::cgb_noise_countdown = 0;
static uint8_t cgb_noise_reload_extra = 0;
static uint16_t cgb_noise_ripple = 0;
static bool cgb_noise_just_reloaded = false;
static uint64_t cgb_noise_reload_dot = 0;
uint16_t noise_prng = 0; // non-inverted DMG storage (HEZU is bit 0)
uint8_t noise_env_volume = 0;
uint8_t noise_env_counter = 0;

float lpf_alpha = 0.f;
float prev_sampleL = 0.f;
float prev_sampleR = 0.f;

// The analog stage is evaluated at the existing four-clock sample rate,
// before output-rate integration. DAC-off decay is a model approximation:
// about 50 us, rounded up to 53 internal samples.
static constexpr uint32_t DAC_DECAY_US = 50;
static constexpr uint8_t DAC_DECAY_SAMPLES =
(APU_INTERNAL_SAMPLE_RATE * uint64_t(DAC_DECAY_US) + 999999) / 1000000;

struct apu_dac_state
{
	float last_level;
	uint8_t decay_remaining;
};

static apu_dac_state apu_dacs[4] = {};

// Derived mixer result, not a hardware latch. An impossible input key
// marks reset and every interval with an unpowered DAC still decaying.
struct apu_mixer_cache
{
	static constexpr uint64_t invalid_key = UINT64_MAX;
	uint64_t key = invalid_key;
	float left = 0.f, right = 0.f;
	bool connected = false;
};
static apu_mixer_cache mixer_cache;

// Use double for the capacitor, since the four-clock charge increment
// is small. A disconnected capacitor retains its stored charge.
double hpf_charge_factor = 0.0;
double hpf_capacitorL = 0.0;
double hpf_capacitorR = 0.0;

// A run spans only complete four-clock samples within one output
// interval. The leftover part of its last sample is carried separately.
static uint32_t analog_run_start = 0;
static constexpr unsigned max_analog_run =
	(APU_INTERNAL_SAMPLE_RATE + APU_SAMPLE_RATE - 1) / APU_SAMPLE_RATE;
struct analog_run_coefficients
{
	double charge, weighted_sum, last;
};
static analog_run_coefficients analog_runs[max_analog_run + 1];


float lpf_calculate_alpha(float cutoff_freq, float sample_rate);
float lpf_process_sample(float input, float alpha, float prev_output);

void apu_init(bool host_output)
{
	lpf_alpha = lpf_calculate_alpha(20000.f, (float)APU_SAMPLE_RATE);
	// DMG charge factor over one four-clock internal sample.
	hpf_charge_factor = pow(0.999958, 4194304.0 / APU_INTERNAL_SAMPLE_RATE);
	double decay = 1.0, sum = 0.0;
	for (unsigned n = 1; n <= max_analog_run; ++n)
	{
		sum += decay;
		const double last = decay;
		decay *= hpf_charge_factor;
		analog_runs[n] = { sum * (1.0 - hpf_charge_factor),
			sum * APU_SAMPLE_RATE, last };
	}

	SDL_AudioSpec spec = {};
	spec.channels = 2;
	spec.format = SDL_AUDIO_F32;
	spec.freq = int(hardware_audio_rate(current_hardware_model, APU_SAMPLE_RATE));
	apu_reset_queue_control();
	audio_frame_stepping = audio_fast_forward = audio_discard_step_partial = false;
	// Verification still initializes and clocks the native APU and filters.
	if (!host_output) return;
	apu_stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, apu_playback_callback, NULL);
	if (!apu_stream)
	{
		errorprintf("APU failed to create SDL audio stream: %s\n", SDL_GetError());
		return;
	}
}

void apu_reset()
{
	cgb_quiet_credit = 0;
	// CGB-A and later firmware fills wave RAM with alternating $00/$FF.
	// CGB-0 firmware leaves it untouched; use the deterministic zero
	// cold-power seed for that revision, in both native and compat mode.
	// Retain the existing DMG wave RAM across same-process model changes,
	// just as on DMG-only reloads; no extra state on the audio hot path.
	static bool previous_cgb = false;
	static uint8_t retained_dmg_wave[sizeof wave_table];
	if (hardware_is_cgb())
	{
		if (!previous_cgb)
			memcpy(retained_dmg_wave, wave_table, sizeof wave_table);
		if (current_hardware_model == hardware_model::cgb_0)
			memset(wave_table, 0, sizeof wave_table);
		else
			for (unsigned i = 0; i < sizeof wave_table; ++i)
				wave_table[i] = (i & 1) ? 0xFF : 0x00;
		previous_cgb = true;
	}
	else if (previous_cgb)
	{
		memcpy(wave_table, retained_dmg_wave, sizeof wave_table);
		previous_cgb = false;
	}
	apu_reset_trigger_latches();
	const bool dmg0_boot = current_hardware_model == hardware_model::dmg_0;
	// BARA samples inverted DIV12. Replaying the launch firmware
	// through the DMG phase path leaves ripple 101 and local phase 4.
	// Later DMG handoff remains at ripple 010 and local phase 0.
	apu_div_latched = !dmg0_boot;
	apu_frame_ripple = dmg0_boot ? 5 : 2;
	if (dmg0_boot) apu_phase = 4;
	if (cgb_clock.native_mode)
	{
		// CGB firmware hands off in a different divider-sequencer
		// phase. Sample the live DIV tap instead of the DMG snapshot.
		// The native boot projection starts with ripple stage 1 below
		// DIV $2000. Each DIV12 falling edge advances that stage. CGB-0's
		// extra firmware time and some licensed title paths cross the
		// boundary before handoff; preserve the settled sequencer state
		// along with the already-projected divider value.
		apu_frame_ripple = uint8_t((1 + (timer_internal_sysclk >> 13)) & 7);
		apu_div_latched = (timer_internal_sysclk & cgb_clock.apu_div_mask()) == 0;
	}
	env1_latch.stopped = true;

	apu_sample_clock = 0;
	square_clock_checkpoint = 0;
	square_clock_raw_checkpoint = 0;
	apu_out_accumulator = 0;
	analog_run_start = 0;
	apu_mix_sumL = apu_mix_sumR = 0.0;
	apu_out_sample_index = 0;
	sq1_freq_counter = sq2_freq_counter = wave_freq_counter = 0;
	noise_clock = {};
	sq1_length_counter = sq2_length_counter = noise_length_counter = 0;
	wave_length_counter = 0;
	sq1_phase = sq2_phase = wave_position = 0;
	wave_sample_latch = 0;
	wave_fetch = {};
	wave_cpu = {};
	wave_sram_dout.sample(0xff);
	wave_clock = {};
	sq1_env_volume = sq2_env_volume = noise_env_volume = 0;
	sq1_env_counter = sq2_env_counter = noise_env_counter = 0;
	sq1_sweep_counter = 0;
	sq1_sweep_frequency = 0;
	sq1_sweep_enabled = false;
	noise_prng = 0;
	cgb_noise_countdown = cgb_noise_reload_extra = cgb_noise_ripple = 0;
	cgb_noise_just_reloaded = false;
	prev_sampleL = prev_sampleR = 0.f;
	memset(apu_dacs, 0, sizeof(apu_dacs));
	mixer_cache = {};
	raw_buffer_index = 0;
	apu_debug_pcm_start = 0;
	apu_debug_partial = false;

	audio_registers->nr1[0] = 0;
	// The DMG boot ROM writes NR11 = $80; the read mask supplies $3F.
	audio_registers->nr1[1] = 0x80;
	// Channel 1 remains active with its full length, but length is disabled.
	sq1_length_counter = 64;
	sq1_clock_enabled = true;
	audio_registers->nr1[2] = 0xF3;
	audio_registers->nr1[3] = 0xC1;
	audio_registers->nr1[4] = 0x07;
	// Both DMG boot-chime triggers leave the frequency clock running.
	// Replaying their intervals modulo complete eight-position periods
	// gives ESUT/EROS/DAPE = 010 and DUWO = 0 at the cartridge handoff.
	// Raw divider = 2041; the next PWM sampling edge is 27 T-clocks away
	// in the existing T-clock projection (the native edge is ~26.4 T).
	// The launch firmware has a different delay before FF50. Retain
	// its replayed native duty/edge residue rather than rescale the
	// reference emulator's different sample-index representation.
	sq1_phase = dmg0_boot ? 4 : 2;
	sq1_pwm_latch = 0;
	sq1_freq_counter = dmg0_boot ? 67 : 27;
	if (cgb_clock.native_mode)
	{
		// CGB firmware leaves a different CH1 duty phase. The eight
		// CGB04C init-position probes constrain the next PWM sample
		// to 149..152 dots for this native boot projection.
		sq1_phase = 6;
		sq1_pwm_latch = 1;
		sq1_freq_counter = 150;
	}
	// The full boot write timeline (without compressing the low-frequency
	// clocks) leaves the period counters at these complemented-counter
	// residues. The envelope has reached zero and its stop latch is set.
	sq1_env_counter = dmg0_boot ? 5 : 6;
	sq1_sweep_counter = dmg0_boot ? 5 : 2;
	sq1_sweep_frequency = SQ1_FREQUENCY;
	sweep_shift_count = 7;
	sweep_byte = true;
	sweep_shift_operand = SQ1_FREQUENCY;
	audio_registers->nr2[0] = 0;
	audio_registers->nr2[1] = 0;
	audio_registers->nr2[2] = 0;
	audio_registers->nr2[3] = 0;
	audio_registers->nr2[4] = 0;
	audio_registers->nr3[0] = 0;
	audio_registers->nr3[1] = 0;
	audio_registers->nr3[2] = 0;
	audio_registers->nr3[3] = 0;
	audio_registers->nr3[4] = 0;
	audio_registers->nr4[0] = 0;
	audio_registers->nr4[1] = 0;
	audio_registers->nr4[2] = 0;
	audio_registers->nr4[3] = 0;
	audio_registers->nr4[4] = 0;
	audio_registers->nr5[0] = 0x77;
	audio_registers->nr5[1] = 0xF3;
	audio_registers->nr5[2] = 0x81;
	if (hardware_is_sgb())
	{
		// SGB firmware initializes the mixer but does not trigger the DMG
		// chime. Preserve the DAC's enabled digital-zero charge, not the
		// active channel's duty, length or frequency clock residue.
		audio_registers->nr1[3] = 0;
		audio_registers->nr1[4] = 0;
		audio_registers->nr5[2] = 0x80;
		sq1_clock_enabled = false;
		sq1_length_counter = sq1_phase = sq1_freq_counter = 0;
		sq1_env_counter = sq1_sweep_counter = sq1_sweep_frequency = 0;
		sweep_shift_count = sweep_shift_operand = 0;
		sweep_byte = false;
		apu_div_latched = (timer_internal_sysclk & 0x1000) == 0;
		apu_frame_ripple = 0;
		apu_phase = 0;
	}

	// At cartridge entry the boot chime has decayed to digital zero,
	// but CH1's DAC is still powered and routed to both outputs at full
	// volume. The mixer divides by four, and the coupling capacitors
	// have settled to that DC level. Skip the boot audio, not its charge.
	// Keep the mixer key invalid so the first sample handles any writes
	// or host debug mute settings through the ordinary cache-miss path.
	constexpr float boot_dac_level = apu_dac_convert(0, true);
	constexpr float boot_dc = boot_dac_level / 4.f;
	apu_dacs[0] = { boot_dac_level, DAC_DECAY_SAMPLES };
	mixer_cache.left = mixer_cache.right = boot_dc;
	mixer_cache.connected = true;
	hpf_capacitorL = hpf_capacitorR = boot_dc;
}

// The static DAC transfer function depends only on the digital value.
// Evaluate the same float expression at compile time. Cover the entire
// uint8_t input domain, so this is not a clamp or a change to the DAC.
struct apu_dac_levels
{
	float value[256] = {};
	constexpr apu_dac_levels()
	{
		for (unsigned i = 0; i < 256; ++i)
			value[i] = apu_dac_convert(uint8_t(i), true);
	}
};
static constexpr apu_dac_levels dac_levels{};

// A shutdown ramps the last actual analog level towards zero rather
// than treating the now-disabled generator's digital zero as +1.
// Power-on uses the normal transfer function immediately.
static inline float apu_dac_sample(apu_dac_state& dac,
	const uint8_t value, const bool powered)
{
	if (powered)
	{
		dac.last_level = dac_levels.value[value];
		dac.decay_remaining = DAC_DECAY_SAMPLES;
		return dac.last_level;
	}

	if (dac.decay_remaining == 0)
		return 0.f;

	// Linear finite fade, with a precise zero at its end.
	const float gain = --dac.decay_remaining * (1.f / DAC_DECAY_SAMPLES);
	return dac.last_level * gain;
}

// Settle a run of identical analog inputs against the original four-T
// capacitor recurrence, without evaluating it for every sample. Except
// for floating-point rounding this is the same geometric series.
struct analog_run_end { double left = 0.0, right = 0.0; };

template<bool OutputBoundary>
static inline analog_run_end apu_flush_analog_run()
{
	const unsigned n = (apu_out_accumulator - analog_run_start) / APU_SAMPLE_RATE;
	analog_run_start = apu_out_accumulator;
	if (!n || !mixer_cache.connected) return {};

	const auto& k = analog_runs[n];
	const double left = mixer_cache.left - hpf_capacitorL;
	const double right = mixer_cache.right - hpf_capacitorR;
	hpf_capacitorL += left * k.charge;
	hpf_capacitorR += right * k.charge;
	apu_mix_sumL += left * k.weighted_sum;
	apu_mix_sumR += right * k.weighted_sum;
	if constexpr (OutputBoundary)
		return { left * k.last, right * k.last };
	return {};
}

// CGB CH4 separates the base divisor from the selected ripple tap.
// The dot clock, not the CPU clock or the resettable DIV, advances it.
// This is the CGB-E-like digital timing model. The older CGB
// PCM readback and NR43 ripple glitches are separate silicon variations.
static unsigned cgb_noise_period(uint8_t nr43)
{
	const unsigned divisor = nr43 & 7;
	return divisor ? divisor * 8 : 4;
}

static void cgb_noise_shift(uint8_t nr43)
{
	const unsigned feedback = 1 ^ ((noise_prng ^ (noise_prng >> 1)) & 1);
	noise_prng = (noise_prng >> 1) | (feedback << 14);
	if (nr43 & 8)
		noise_prng = (noise_prng & ~(1u << 6)) | (feedback << 6);
	if (APU_STATUS_NOISE && noise_env_volume)
		apu_raw_quiet_samples = 0;
}

void apu_clock_detail::apu_tick_cgb_noise()
{
	const uint8_t nr43 = audio_registers->nr4[3];
	const unsigned old = cgb_noise_ripple;
	cgb_noise_ripple = (old + 1) & 0x3fff;
	cgb_noise_countdown = cgb_noise_period(nr43) + cgb_noise_reload_extra;
	cgb_noise_reload_extra = 0;
	cgb_noise_just_reloaded = true;
	cgb_noise_reload_dot = cgb_clock.dot_edges;
	if (((~old & cgb_noise_ripple) >> (nr43 >> 4)) & 1)
		cgb_noise_shift(nr43);
}

// The prescaler reload aperture repeats every four 2 MHz edges.
static unsigned cgb_noise_alignment()
{
	return ((apu_phase + 1) >> 1) & 3;
}

static void cgb_noise_restart()
{
	const unsigned code = NOISE_DIVISOR_CODE;
	const unsigned align = cgb_noise_alignment();
	// A restart resets the LFSR, not the ripple-divider residue.
	// Wait the trigger propagation interval, then align the initial
	// prescaler load to the local 2 MHz / 1 MHz clock phases.
	unsigned dots = cgb_noise_period(code) + 8;
	cgb_noise_reload_extra = 0;
	if (!code)
		dots += 2 * (align & 1);
	else
	{
		dots += 2 * ((2 - align) & 3);
		if (align == 0 || align == 3)
		{
			// The divisor-one reload spans two half-period apertures.
			dots -= code == 1 ? 4 : 8;
			if (code == 1) cgb_noise_reload_extra = 4;
		}
	}
	// Project the bus-write aperture onto the dot clock. In double
	// speed the NRx4 strobe requires the following 2 MHz edge.
	cgb_noise_countdown = dots - (apu_phase & 1) + (cgb_clock.double_speed ? 2 : 0);
	cgb_noise_just_reloaded = false;
	noise_prng = 0;
}

static void cgb_noise_write_polynomial(uint8_t value)
{
	const unsigned old = audio_registers->nr4[3] >> 4;
	const unsigned next = value >> 4;
	// Later CGB revisions have transient tap coupling at NR43 writes;
	// it does not alter the retained divider bits themselves.
	unsigned tap = cgb_noise_ripple;
	if (tap & (value & 8 ? 0x40 : 0x80))
		tap |= 0xff;
	if (tap & 0x1000) tap |= 0x10;
	audio_registers->nr4[3] = value;
	// A write in the reload aperture still changes the newly loaded
	// prescaler period. Outside it, preserve the outstanding countdown.
	if (cgb_noise_just_reloaded && cgb_clock.dot_edges - cgb_noise_reload_dot < 2)
	{
		cgb_noise_countdown = cgb_noise_period(value);
		if (value & 7)
			cgb_noise_countdown += 2 * ((2 - cgb_noise_alignment()) & 3);
		cgb_noise_reload_extra = 0;
	}
	// Only a rising selected clock changes the LFSR.
	if (((tap >> next) & 1) && !((tap >> old) & 1))
		cgb_noise_shift(value);
}

static void apu_drive_noise_tap(uint8_t nr43, bool reset)
{
	// FEME selects one ripple stage; the two unconnected selections
	// are low. JOTO captures XNOR on the falling edge before the next
	// positive edge shifts the three banks of storage FFs.
	const uint8_t shift = nr43 >> 4;
	const bool clock = shift < 14 && ((noise_clock.ripple >> shift) & 1);
	if (!reset && clock != noise_clock.lfsr_clock)
	{
		if (!clock)
			noise_clock.feedback = !((noise_prng ^ (noise_prng >> 1)) & 1);
		else
		{
			const uint16_t feedback = noise_clock.feedback;
			noise_prng = (noise_prng >> 1) | (feedback << 14);
			if (nr43 & 8)
				noise_prng = (noise_prng & ~(1u << 6)) | (feedback << 6);
			// Only an audible digital code can invalidate the mixer run.
			// A silent LFSR still retains its exact hardware phase.
			if (APU_STATUS_NOISE && noise_env_volume)
				apu_raw_quiet_samples = 0;
		}
	}
	noise_clock.lfsr_clock = clock;
}

static void apu_drive_noise_register(uint8_t value)
{
	// HUCE is a level-sensitive reload while GONE or GARY is high.
	const bool restart = (apu_restart_high & 8) != 0;
	if (restart || noise_clock.gary)
		noise_clock.prescaler = apu_counter3::complemented_load(value);
	apu_drive_noise_tap(value, restart);
}

static inline bool apu_noise_jeso_level()
{
	return apu_phase >= 3 && apu_phase < 7;
}

// KYKU = !JERY | JESO. While JERY is enabled and no reload or
// restart is pending, the rising edge changes only a combinational
// level. Keep the low-to-high transition implicit in the local phase.
static inline uint8_t apu_noise_nonterminal_phases()
{
	// If acquiring the certificate during a control transition with
	// a not-yet-settled clock, retain the original two-edge schedule.
	return noise_clock.prescaler_clock == apu_noise_jeso_level()
		? NOISE_COUNT_PHASES : 0x88;
}

// The resampler has already counted the completed four-T raw intervals.
// A full PCM block is a compulsory checkpoint before its index wraps.
static inline uint32_t apu_noise_clock_position()
{
	static constexpr unsigned unit = 128;
	static_assert(APU_INTERNAL_SAMPLE_RATE % unit == 0 &&
		APU_SAMPLE_RATE % unit == 0, "integer raw-sample coordinate");
	const unsigned raw = ((apu_out_sample_index / 2) *
		(APU_INTERNAL_SAMPLE_RATE / unit) + apu_out_accumulator / unit) /
		(APU_SAMPLE_RATE / unit);
	return 4 * raw + apu_sample_clock;
}

// Shift the stable polynomial in groups of up to 14 (15-bit) or
// 6 (7-bit). Until the first inserted bit reaches either feedback
// input, all XNORs are independent bits of the original word.
static inline void apu_noise_shift_pairs(unsigned pairs, bool narrow)
{
	while (pairs)
	{
		const unsigned limit = narrow ? 6 : 14;
		const unsigned n = pairs < limit ? pairs : limit;
		const unsigned mask = (1u << n) - 1;
		const unsigned feedback = ~(noise_prng ^ (noise_prng >> 1)) & mask;
		unsigned next = (noise_prng >> n) | (feedback << (15 - n));
		if (narrow)
			next = (next & ~(mask << (7 - n))) | (feedback << (7 - n));
		noise_prng = uint16_t(next);
		pairs -= n;
	}
	noise_clock.feedback = (noise_prng >> 14) & 1;
}

static void apu_advance_silent_noise_tap(unsigned edges)
{
	const unsigned shift = NOISE_CLOCK_SHIFT;
	if (shift < 14)
	{
		const unsigned mask = (1u << shift) - 1;
		unsigned toggles = ((noise_clock.ripple & mask) + edges) >> shift;
		if (toggles)
		{
			const bool final_clock = (static_cast<unsigned>(noise_clock.lfsr_clock) ^ (toggles & 1u)) != 0;
			const bool narrow = (audio_registers->nr4[3] & 8) != 0;
			// A leading rising edge consumes the retained JOTO value.
			if (!noise_clock.lfsr_clock)
			{
				const unsigned feedback = noise_clock.feedback;
				noise_prng = (noise_prng >> 1) | (feedback << 14);
				if (narrow)
					noise_prng = (noise_prng & ~(1u << 6)) | (feedback << 6);
				--toggles;
			}
			// The remaining stream alternates falling capture / rising shift.
			if (toggles >= 2)
				apu_noise_shift_pairs(toggles >> 1, narrow);
			if (toggles & 1)
				noise_clock.feedback = !((noise_prng ^ (noise_prng >> 1)) & 1);
			noise_clock.lfsr_clock = final_clock;
		}
	}
	noise_clock.ripple = (noise_clock.ripple + edges) & clock_ripple_counter<14>::mask;
}

static void apu_materialize_silent_noise()
{
	if (!noise_silent_deferred)
		return;

	const unsigned elapsed = apu_noise_clock_position() - noise_silent_checkpoint;
	noise_silent_deferred = false;
	noise_live_phases = 0xff;
	const unsigned divisor = NOISE_DIVISOR_CODE;
	const unsigned period = divisor ? 8 * divisor : 4;
	const unsigned edges = elapsed / period;
	const unsigned tail = elapsed % period;
	if (edges)
		apu_advance_silent_noise_tap(edges);

	// Checkpoint is the settled phase-3 CARY rising edge after HUCE
	// reload. GARY is held through phase 4 and again from phase 1
	// of the next reload. Code zero holds the terminal load continuously.
	const unsigned load = apu_counter3::complemented_load(divisor);
	noise_clock.gary = !divisor || tail < 2 || tail >= period - 2;
	noise_clock.prescaler = noise_clock.gary ? load : load + (tail + 4) / 8;
	noise_clock.prescaler_clock = apu_noise_jeso_level();
}

static inline void apu_try_defer_silent_noise()
{
	// Called after the real phase-3 CARY edge. GARY has loaded HUCE,
	// the restart FFs are settled, and the next output code is zero.
	if (!apu_control_quiet.armed() || !noise_clock.frequency_enabled ||
		noise_clock.gora || noise_clock.gaty || (apu_restart_high & 8) ||
		noise_clock.prescaler != apu_counter3::complemented_load(NOISE_DIVISOR_CODE))
		return;

	noise_silent_checkpoint = apu_noise_clock_position() + 1;
	noise_silent_deferred = true;
	noise_live_phases = 0;
}

static inline void apu_materialize_noise_clock()
{
	if (noise_live_phases == NOISE_COUNT_PHASES)
	{
		// A power reset can have discarded the old clock and stopped
		// JERY. Do not reconstruct a prior enabled oscillator then.
		if (noise_clock.frequency_enabled)
			noise_clock.prescaler_clock = apu_noise_jeso_level();
		noise_live_phases = 0x88;
	}
}

static void apu_drive_noise_prescaler(bool restart)
{
	const bool jeso = apu_noise_jeso_level();
	const bool clock = !noise_clock.frequency_enabled || jeso;
	if (noise_clock.prescaler_clock && !clock && !restart && !noise_clock.gary)
		noise_clock.prescaler = apu_counter3::next(noise_clock.prescaler);
	noise_clock.prescaler_clock = clock;
}

static void apu_drive_noise_dac(bool powered)
{
	// Resolve the old KYKU level before changing its JERY input.
	apu_materialize_noise_clock();
	// JERY is a latch, rather than a trigger-only oscillator enable.
	if (!powered)
		noise_clock.frequency_enabled = false;
	else if (noise_clock.gaty)
		noise_clock.frequency_enabled = true;
	apu_drive_noise_prescaler((apu_restart_high & 8) != 0);
}

static void apu_tick_noise_transition(bool old_restart)
{
	const bool restart = (apu_restart_high & 8) != 0;
	// A stopped JERY still permits a held GARY reload and the
	// GORA/GATY restart propagation. A terminal prescaler can raise
	// GARY even with the DAC off. Only a settled gate is idle.
	if (!noise_clock.frequency_enabled && !restart && !old_restart &&
		!noise_clock.gary && !noise_clock.gora && !noise_clock.gaty &&
		noise_clock.prescaler_clock &&
		!apu_counter3::terminal(noise_clock.prescaler))
		return;
	// BAVU and GARY sample on odd phases. A held reload remains
	// transparent on every phase, including intervening NR43 writes.
	if (!(apu_phase & 1) && !restart && !noise_clock.gary)
		return;
	// Rising BAVU precedes GONE/GORA/GATY. CARY can clock the ripple
	// divider before the restart pulse resets GARY at this boundary.
	if ((apu_phase & 3) == 3)
	{
		if (noise_clock.gary)
		{
			noise_clock.ripple = clock_ripple_counter<14>::next(noise_clock.ripple);
			apu_drive_noise_tap(audio_registers->nr4[3], old_restart);
		}
		if (apu_phase == 3)
		{
			noise_clock.gaty = noise_clock.gora;
			noise_clock.gora = old_restart;
			if (noise_clock.gaty && NOISE_DAC_POWER)
				noise_clock.frequency_enabled = true;
		}
		// JESO falls on the alternate BAVU rising edge. KANU falls
		// only if JERY is enabled; HUCE takes precedence over counting.
		apu_drive_noise_prescaler(old_restart);
	}

	if (restart)
	{
		noise_clock.gary = false;
		noise_prng = 0;
		noise_clock.feedback = false;
	}
	else if ((apu_phase & 3) == 1)
		noise_clock.gary = apu_counter3::terminal(noise_clock.prescaler);

	if (restart || noise_clock.gary)
		noise_clock.prescaler = apu_counter3::complemented_load(NOISE_DIVISOR_CODE);
}

static GOODBOY_NOINLINE void apu_tick_noise_slow(bool old_restart)
{
	apu_tick_noise_transition(old_restart);

	// GONE and the two restart FFs must settle before a phase may
	// be omitted. NR43 reload/tap changes wake the control block.
	if (old_restart || (apu_restart_high & 8) ||
		noise_clock.gora || noise_clock.gaty)
		noise_live_phases = 0xff;
	else if (!noise_clock.frequency_enabled)
		noise_live_phases = !noise_clock.gary && noise_clock.prescaler_clock &&
			!apu_counter3::terminal(noise_clock.prescaler) ? 0 : 0xff;
	else
		// BAVU rises on 3/7. GARY is sampled on 1/5, but only
		// a terminal count or an existing reload can change it.
		// On even phases a held HUCE load is already reflected
		// in the prescaler and cannot alter its retained value.
		noise_live_phases = (noise_clock.gary ||
			apu_counter3::terminal(noise_clock.prescaler)) ? 0xaa : apu_noise_nonterminal_phases();
}

GOODBOY_NOINLINE void apu_clock_detail::apu_tick_noise_live(bool old_restart)
{
	// The phase mask certifies that GONE/GORA/GATY are low and
	// JERY is enabled. CPU writes and control edges revoke it.
	if (noise_live_phases != 0xff)
	{
		if ((apu_phase & 3) == 1)
		{
			noise_clock.gary = apu_counter3::terminal(noise_clock.prescaler);
			if (noise_clock.gary)
				noise_clock.prescaler = apu_counter3::complemented_load(NOISE_DIVISOR_CODE);
			else
				noise_live_phases = apu_noise_nonterminal_phases();
		}
		else
		{
			// A held GARY has already loaded HUCE, including on
			// intervening NR43 writes. CARY precedes the KYKU edge.
			if (noise_clock.gary)
			{
				noise_clock.ripple = clock_ripple_counter<14>::next(noise_clock.ripple);
				apu_drive_noise_tap(audio_registers->nr4[3], false);
			}
			const bool clock = apu_phase == 3;
			if (noise_clock.prescaler_clock && !clock && !noise_clock.gary)
			{
				noise_clock.prescaler = apu_counter3::next(noise_clock.prescaler);
				noise_live_phases = apu_counter3::terminal(noise_clock.prescaler) ? 0xaa : NOISE_COUNT_PHASES;
			}
			noise_clock.prescaler_clock = clock;
			if (clock && noise_clock.gary && (!APU_STATUS_NOISE || !noise_env_volume))
				apu_try_defer_silent_noise();
		}
		return;
	}

	apu_tick_noise_slow(old_restart);
}

float lpf_calculate_alpha(float cutoff_freq, float sample_rate)
{
	const float dt = 1.f / sample_rate;
	const float RC = 1.f / (2.f * 3.14159f * cutoff_freq);
	return dt / (RC + dt);
}

float lpf_process_sample(float input, float alpha, float prev_output)
{
	return prev_output + alpha * (input - prev_output);
}


// A cache miss is uncommon during game audio. Keep its register
// pressure out of the four-clock cache-hit path.
static GOODBOY_NOINLINE void apu_recompute_mixer(const uint64_t key)
{
	float left = 0.f;
	float right = 0.f;
	const bool sq1_powered = SQ1_DAC_POWER;
	const bool sq2_powered = SQ2_DAC_POWER;
	const bool wave_powered = WAVE_DAC_POWER;
	const bool noise_powered = NOISE_DAC_POWER;

	// Losing the last DAC disconnects both coupling capacitors.
	const bool mixer_connected = APU_POWER_STATUS &&
		(sq1_powered || sq2_powered || wave_powered || noise_powered);

	const bool decaying =
		(!sq1_powered && apu_dacs[0].decay_remaining) ||
		(!sq2_powered && apu_dacs[1].decay_remaining) ||
		(!wave_powered && apu_dacs[2].decay_remaining) ||
		(!noise_powered && apu_dacs[3].decay_remaining);
	const float sq1_sample = apu_dac_sample(apu_dacs[0], sq1_sample_latest, sq1_powered);
	const float sq2_sample = apu_dac_sample(apu_dacs[1], sq2_sample_latest, sq2_powered);
	const float wave_sample = apu_dac_sample(apu_dacs[2], wave_sample_latest, wave_powered);
	const float noise_sample = apu_dac_sample(apu_dacs[3], noise_sample_latest, noise_powered);

	// Muting affects only the monitor mix. Always evaluate all four DACs
	// above and retain the actual hardware connection and digital pins.
	if (mixer_connected)
	{
		if (!(apu_debug_mutes & 1))
		{
			if (APU_ENABLE_SQ1_LEFT) left += sq1_sample;
			if (APU_ENABLE_SQ1_RIGHT) right += sq1_sample;
		}

		if (!(apu_debug_mutes & 2))
		{
			if (APU_ENABLE_SQ2_LEFT) left += sq2_sample;
			if (APU_ENABLE_SQ2_RIGHT) right += sq2_sample;
		}

		if (!(apu_debug_mutes & 4))
		{
			if (APU_ENABLE_WAVE_LEFT) left += wave_sample;
			if (APU_ENABLE_WAVE_RIGHT) right += wave_sample;
		}

		if (!(apu_debug_mutes & 8))
		{
			if (APU_ENABLE_NOISE_LEFT) left += noise_sample;
			if (APU_ENABLE_NOISE_RIGHT) right += noise_sample;
		}

		const float volL = (APU_VOLUME_LEFT + 1) / 8.f;
		const float volR = (APU_VOLUME_RIGHT + 1) / 8.f;
		left = left * volL / 4.f;
		right = right * volR / 4.f;
	}

	// Flush using the OLD mixer pins, even if a CPU write invalidated
	// its cache key. Equal analog levels can remain in one run.
	if (mixer_cache.connected != mixer_connected ||
		mixer_cache.left != left || mixer_cache.right != right)
		apu_flush_analog_run<false>();
	mixer_cache.key = decaying ? apu_mixer_cache::invalid_key : key;
	mixer_cache.connected = mixer_connected;
	mixer_cache.left = left;
	mixer_cache.right = right;
}

static inline void apu_update_mixer()
{
	// DAC power and routing change only through apu_write/reset.
	// Include all four digital sample bytes and the debug mute state.
	const uint64_t key = uint64_t(sq1_sample_latest) |
		(uint64_t(sq2_sample_latest) << 8) |
		(uint64_t(wave_sample_latest) << 16) |
		(uint64_t(noise_sample_latest) << 24) |
		(uint64_t(apu_debug_mutes) << 32);

	// A repeated code with unchanged mixer control needs no new DAC or
	// routing evaluation, provided every unpowered DAC has settled.
	if (key != mixer_cache.key)
		apu_recompute_mixer(key);
}


// A square counter reload always spans at least four T-clocks. A
// silent square may cross several edges during a certified mixer run;
// advance its hidden phase exactly when the run is materialized.
// Preserve the zero-count convention of clock_period_edge().
template<bool TrackCgb = false>
static inline void apu_advance_square_clock(uint16_t& counter, uint8_t& phase,
	uint8_t& pwm, const uint8_t* regs, unsigned elapsed, cgb_square_reload* reload = nullptr)
{
	if (counter > elapsed)
		counter -= elapsed;
	else
	{
		const unsigned edge = counter ? counter : 1;
		const unsigned frequency = ((regs[4] & 7) << 8) | regs[3];
		const unsigned period = 4 * (2048 - frequency);
		unsigned tail = elapsed - edge;
		const bool multiple = tail >= period;
		// Usually the next edge is the only one. Only the silent,
		// deferred oscillator can take this division.
		if (multiple)
		{
			phase = (phase + tail / period) & 7;
			tail %= period;
		}
		counter = period - tail;
		const unsigned duty = (regs[1] >> 6) * 8;
		const uint8_t next_pwm = square_duty_cycles[duty + phase];
		if constexpr (TrackCgb)
		{
			// If several deferred edges have elapsed, the immediately
			// preceding duty sample belongs to the preceding position.
			const uint8_t old_pwm = multiple ?
				square_duty_cycles[duty + ((phase - 1) & 7)] : pwm;
			reload->period = uint16_t(period);
			reload->pwm_rise = !old_pwm && next_pwm;
		}
		pwm = next_pwm;
		phase = (phase + 1) & 7;
	}
}

// Both square duty latches are consumed by the four-T raw sample.
// Settle them before a CPU write or control transition can change their
// inputs (including sweep reloads and restart/DAC gating).
template<bool Cgb>
static inline void apu_flush_square_clocks(uint8_t now)
{
	const unsigned raw_elapsed =
		(apu_out_accumulator - square_clock_raw_checkpoint) / APU_SAMPLE_RATE;
	const unsigned elapsed = 4 * raw_elapsed + now - square_clock_checkpoint;
	square_clock_raw_checkpoint = apu_out_accumulator;
	square_clock_checkpoint = now;
	if (!elapsed || !APU_POWER_STATUS)
		return;

	if (sq1_clock_enabled)
		apu_advance_square_clock<Cgb>(sq1_freq_counter, sq1_phase, sq1_pwm_latch,
			audio_registers->nr1, elapsed, &cgb_sq1_reload);
	if (sq2_clock_enabled)
		apu_advance_square_clock<Cgb>(sq2_freq_counter, sq2_phase, sq2_pwm_latch,
			audio_registers->nr2, elapsed, &cgb_sq2_reload);
}

// Closing an output interval runs at only the guest PCM rate. Do
// not let this path force extra register spills in the raw sample path.
static GOODBOY_NOINLINE void apu_complete_analog_interval()
{
	const auto last = apu_flush_analog_run<true>();
	const uint32_t excess = apu_out_accumulator - APU_INTERNAL_SAMPLE_RATE;
	const double carryL = last.left * excess;
	const double carryR = last.right * excess;

	apu_out_samples[apu_out_sample_index++] =
		(float)((apu_mix_sumL - carryL) / APU_INTERNAL_SAMPLE_RATE);
	apu_out_samples[apu_out_sample_index++] =
		(float)((apu_mix_sumR - carryR) / APU_INTERNAL_SAMPLE_RATE);

#if CORE_TIMING_DEBUG
	timing_debug.audio_samples++;
#endif

	apu_out_accumulator = analog_run_start = excess;
	apu_mix_sumL = carryL;
	apu_mix_sumR = carryR;

	if (apu_out_sample_index == APU_OUT_SAMPLES_PER_FRAME * 2)
	{
		apu_materialize_silent_noise();
		apu_on_frame_end();
		apu_out_sample_index = 0;
	}
}

// Certify the following whole raw intervals. The analog cache must be
// settled (no DAC decay), no PCM boundary may be crossed, and a visible
// square PWM edge ends the run. Wave/noise events and all control/write
// paths explicitly revoke the certificate; their hardware clocks still
// advance on the original T phases.
static inline void apu_certify_raw_quiet()
{
	// A diagnostic capture needs every individual four-dot digital
	// sample; leave all other valid clock/analog certificates intact.
	if (apu_debug_active) [[unlikely]]
	{
		apu_raw_quiet_samples = 0;
		return;
	}
	if (mixer_cache.key == apu_mixer_cache::invalid_key ||
		(APU_POWER_STATUS && !apu_control_quiet.armed()))
	{
		apu_raw_quiet_samples = 0;
		return;
	}
	unsigned samples = (APU_INTERNAL_SAMPLE_RATE - 1 - apu_out_accumulator) /
		APU_SAMPLE_RATE;
	if (APU_POWER_STATUS)
	{
		if (sq1_clock_enabled && APU_STATUS_SQ1 && sq1_env_volume)
		{
			const unsigned until_edge = sq1_freq_counter ? sq1_freq_counter - 1 : 0;
			samples = std::min(samples, until_edge / 4);
		}
		if (sq2_clock_enabled && APU_STATUS_SQ2 && sq2_env_volume)
		{
			const unsigned until_edge = sq2_freq_counter ? sq2_freq_counter - 1 : 0;
			samples = std::min(samples, until_edge / 4);
		}
	}
	apu_raw_quiet_samples = uint8_t(samples);
}

// One full raw sample, after channel transitions, whenever the quiet
// certificate expires. The analytical resampler handles the omitted
// constant samples as part of the same weighted geometric run.
template<bool Cgb>
static inline void apu_tick_raw_sample_model()
{
	apu_flush_square_clocks<Cgb>(4);
	square_clock_checkpoint = 0;
	apu_sample_clock = 0;

#if CORE_TIMING_DEBUG
	// Count every internal sample at 1,048,576 Hz.
	timing_debug.apu_raw_samples++;
#endif

	if (APU_STATUS_SQ1)
	{
		sq1_sample_latest =
			sq1_pwm_latch * sq1_env_volume;
	}
	else
	{
		sq1_sample_latest = 0;
	}

	if (APU_STATUS_SQ2)
	{
		sq2_sample_latest =
			sq2_pwm_latch * sq2_env_volume;
	}
	else
	{
		sq2_sample_latest = 0;
	}

	if (APU_STATUS_WAVE && WAVE_DAC_POWER)
	{
		const uint8_t wave_sample = (wave_position & 1)
			? (wave_sample_latch & 0x0F)
			: (wave_sample_latch >> 4);

		const uint8_t vol_shift =
			wave_volume_shifts[WAVE_VOLUME_CODE];

		wave_sample_latest = wave_sample >> vol_shift;
	}
	else
	{
		wave_sample_latest = 0;
	}

	if (APU_STATUS_NOISE)
	{
		const bool value = (noise_prng & 1) != 0;
		noise_sample_latest = value * noise_env_volume;
	}
	else
	{
		noise_sample_latest = 0;
	}

	if (apu_debug_active && raw_buffer_index < APU_SAMPLES_PER_FRAME) [[unlikely]]
	{
		sq1_sample_buffer[raw_buffer_index] = sq1_sample_latest;
		sq2_sample_buffer[raw_buffer_index] = sq2_sample_latest;
		wave_sample_buffer[raw_buffer_index] = wave_sample_latest;
		noise_sample_buffer[raw_buffer_index] = noise_sample_latest;

		raw_buffer_index++;
	}

	apu_update_mixer();

	// Advance the resampler coordinate without filtering or accumulating
	// individual samples. If the output boundary splits this raw sample,
	// settle the full run and carry its last held value into the next bin.
	apu_out_accumulator += APU_SAMPLE_RATE;
	if (apu_out_accumulator >= APU_INTERNAL_SAMPLE_RATE)
		apu_complete_analog_interval();

	square_clock_raw_checkpoint = apu_out_accumulator;
	apu_certify_raw_quiet();
}

GOODBOY_NOINLINE void apu_clock_detail::apu_tick_raw_sample()
{
	apu_tick_raw_sample_model<false>();
}

GOODBOY_NOINLINE void apu_clock_detail::apu_tick_cgb_raw_sample()
{
	apu_tick_raw_sample_model<true>();
}

void apu_on_div12_transition(bool falling, bool natural)
{
	apu_cgb_flush_quiet();
	// At CGB double speed a DIV tap can rise and be reset by a CPU
	// write between two BARA samples. Retain the observed falling
	// edge for the next local frame-sequencer sample, even when the
	// previous sampled level was already low. The DMG path is unchanged.
	if (falling && cgb_clock.double_speed && APU_POWER_STATUS)
	{
		apu_div_latched = false;
		// The timer is evaluated before the APU at a coincident dot.
		// On a natural fall, BARA still observes the old inverted level
		// if that dot closes its sampling aperture. A CPU DIV write can
		// instead retain a pulse between samples; do not defer that path.
		if (natural && !cgb_clock.dot_phase && (apu_phase & 1))
			cgb_apu_div_sample_hold = true;
	}

	// The frame ripple still clocks at its local sampling edge.
	// On DMG, an odd APU phase retains the old divider sample until
	// the following even phase.
	apu_raw_quiet_samples = 0;
	apu_control_quiet.invalidate();
}

void apu_on_div12_transition(bool falling)
{
	apu_on_div12_transition(falling, false);
}

void apu_on_cgb_speed_switch_div_reset(bool falling)
{
	apu_cgb_flush_quiet();
	// Retain the old-speed divider edge until the local sample observes
	// the reset level. The clock selector must not discard this pulse.
	if (falling && APU_POWER_STATUS)
		apu_div_latched = false;
	cgb_apu_div_sample_hold = false;
	apu_raw_quiet_samples = 0;
	apu_control_quiet.invalidate();
}

// Materialize pending channel state before sampling new control inputs.
template<bool Cgb>
static inline void apu_control_transition(uint16_t divider_key)
{
	apu_raw_quiet_samples = 0;
	if constexpr (!Cgb) apu_materialize_silent_noise();
	const bool old_noise_restart = (apu_restart_high & 8) != 0;
	apu_flush_square_clocks<Cgb>(apu_sample_clock);
	apu_control_quiet.invalidate();
	// Materialize against the old phase before the control path advances it.
	if constexpr (!Cgb)
	{
		apu_materialize_noise_clock();
		noise_live_phases = 0xff;
	}
	wave_counter_quiet = false;
	apu_tick_trigger_latches<Cgb>();
	apu_tick_period_latches<Cgb>();
	if (!sweep_clock_pending && !apu_restart_high &&
		!apu_trigger_start && !apu_trigger_write.pending() &&
		!apu_trigger_sr.pending() && !wave_clock.gyta &&
		apu_div_latched == !(divider_key & 0x1000))
		apu_control_quiet.arm(divider_key);
	apu_tick_channels<Cgb>(old_noise_restart);
}

GOODBOY_NOINLINE void apu_clock_detail::apu_tick_control_transition(uint16_t key)
{
	apu_control_transition<false>(key);
}
GOODBOY_NOINLINE void apu_clock_detail::apu_tick_cgb_control_transition(uint16_t key)
{
	apu_control_transition<true>(key);
}

// Materialization is purely arithmetic: no terminal edge is covered by
// the certificate, so neither the original mixer input nor phase order
// can change. Clearing unused credit revokes the certificate before
// any asynchronous register or divider input is allowed to change.
GOODBOY_NOINLINE void apu_clock_detail::apu_cgb_materialize_quiet()
{
	const unsigned span = cgb_quiet_credit >> 8;
	cgb_quiet_credit = 0;
	if (!span) return;
	if (APU_POWER_STATUS)
	{
		if (wave_counter_quiet) wave_freq_counter -= span;
		if (APU_STATUS_NOISE && cgb_noise_countdown)
			cgb_noise_countdown -= span;
		apu_phase = (apu_phase + span) & 7;
	}
	const unsigned elapsed = apu_sample_clock + span;
	apu_sample_clock = elapsed & 3;
	if (const unsigned samples = elapsed >> 2)
		apu_advance_raw_quiet(samples);
}

GOODBOY_NOINLINE void apu_clock_detail::apu_cgb_double_clock_live()
{
	apu_cgb_flush_quiet();
	apu_cgb_clock_tick();

	// The existing raw-sample certificate ends before a PCM bin or
	// mixer transition. Also stop one dot short of every live local
	// channel terminal and never cover pending control/SRAM activity.
	unsigned span = 3 - apu_sample_clock + 4 * unsigned(apu_raw_quiet_samples);
	if (APU_POWER_STATUS)
	{
		if (!apu_control_quiet.armed() || (!wave_counter_quiet && wave_clock_pending))
			return;
		if (wave_counter_quiet)
			span = std::min(span, unsigned(wave_freq_counter ? wave_freq_counter - 1 : 0));
		if (APU_STATUS_NOISE && cgb_noise_countdown)
			span = std::min(span, unsigned(cgb_noise_countdown - 1));
	}
	cgb_quiet_credit = uint16_t(std::min(span, 255u));
}

void apu_tick()
{
	if (hardware_is_cgb())
	{
		if (cgb_clock.double_speed) apu_cgb_double_clock_tick();
		else apu_cgb_clock_tick();
	}
	else apu_clock_tick();
}

void apu_host_set_paused(bool paused)
{
	if (!apu_stream || !audio_playback_started) return;
	if (paused) SDL_PauseAudioStreamDevice(apu_stream);
	else SDL_ResumeAudioStreamDevice(apu_stream);
}

static void apu_host_discard_audio(bool discard)
{
	if (discard)
	{
		// The guest APU keeps running. Start a fresh host playback epoch
		// rather than queueing old audio for release after stepping or fast-forward.
		if (apu_stream) SDL_PauseAudioStreamDevice(apu_stream);
		if (apu_stream && SDL_LockAudioStream(apu_stream))
		{
			SDL_ClearAudioStream(apu_stream);
			apu_reset_queue_control();
			SDL_UnlockAudioStream(apu_stream);
		}
	}
	else
	{
		// The native PCM block need not align with the host frame.
		// Drop a mixed stepped/resumed block on the host side only.
		audio_discard_step_partial = apu_out_sample_index != 0 || apu_out_accumulator != 0;
	}
}

void apu_host_set_frame_step(bool stepping)
{
	audio_frame_stepping = stepping;
	if (!audio_fast_forward) apu_host_discard_audio(stepping);
}

void apu_host_set_fast_forward(bool enabled)
{
	const bool was_discarding = audio_frame_stepping || audio_fast_forward;
	audio_fast_forward = enabled;
	if (was_discarding != (audio_frame_stepping || audio_fast_forward))
		apu_host_discard_audio(audio_frame_stepping || audio_fast_forward);
}

void apu_shutdown()
{
	apu_materialize_silent_noise();
	SDL_DestroyAudioStream(apu_stream);
	apu_stream = NULL;
}

void apu_on_frame_end()
{
	for (uint32_t i = 0; i < apu_out_sample_index / 2; i++)
	{
		const float sampleL = apu_out_samples[i * 2];
		const float sampleR = apu_out_samples[i * 2 + 1];

		// The DMG high-pass stage has been integrated in four-clock runs.
		// Retain the output-rate low-pass stage.
		prev_sampleL = lpf_process_sample(
			sampleL, lpf_alpha, prev_sampleL
		);

		prev_sampleR = lpf_process_sample(
			sampleR, lpf_alpha, prev_sampleR
		);

		apu_out_samples[i * 2] = prev_sampleL;
		apu_out_samples[i * 2 + 1] = prev_sampleR;
	}

	if (apu_debug_active) [[unlikely]]
	{
		// Native filtered stereo, before host volume/tempo/catch-up.
		apu_render_debug(true);
		raw_buffer_index = 0;
		apu_debug_pcm_start = 0;
		apu_debug_partial = false;
	}

	const bool discard_step_audio = audio_frame_stepping || audio_fast_forward || audio_discard_step_partial;
	audio_discard_step_partial = false;
	if (!discard_step_audio && apu_stream && SDL_LockAudioStream(apu_stream))
	{
		const unsigned frames = apu_out_sample_index / 2;
		audio_stretch.produced(frames);
		const double queued = audio_stretch.queue_seconds();
		const double reserve = audio_stretch.reserve_seconds();
		// Keep exactly the old catch-up splice behavior on the HOST
		// copy, but make the discard decision using the native FIFO.
		const bool discarded = !audio_stretch.can_push(frames) ||
			(audio_pcm_recovery.should_discard(audio_playback_started,
				queued, reserve) &&
				(audio_stretch.measured_speed() >= 0.975 || queued > reserve + 0.020));
		bool submitted = false;
		if (discarded)
			audio_pcm_recovery.discarded();
		else
		{
			const float* host_pcm = apu_out_samples;
			if (cartridge_loaded && !cartridge_gb_memory && cartridge_header->cartridge_type == 0xFE)
			{
				static float cartridge_pcm[APU_OUT_SAMPLES_PER_FRAME * 2];
				if (huc3_mix_audio(apu_out_samples, cartridge_pcm, frames, APU_SAMPLE_RATE))
					host_pcm = cartridge_pcm;
			}
			const float* playback = audio_pcm_recovery.prepare(host_pcm,
				frames, audio_splice_buffer, audio_splice_frames);
			submitted = audio_stretch.push(playback, frames);
			if (submitted) audio_pcm_recovery.submitted(playback, frames);
		}

		const double after = audio_stretch.queue_seconds();
		const bool prime = !audio_playback_started &&
			audio_stretch.queued_frames() >= host_audio_stretch::prime_frames;
		SDL_UnlockAudioStream(apu_stream);

		// Never pause/re-prime an already-running device during a
		// slowdown. The independent consumer keeps producing sound.
		if (prime)
		{
			if (SDL_ResumeAudioStreamDevice(apu_stream))
			{
				audio_playback_started = true;
				audio_resume_error_reported = false;
			}
			else if (!audio_resume_error_reported || host_console::stderr_available())
			{
				audio_resume_error_reported = true;
				errorprintf("APU PLAYBACK RESUME FAILED: %s\n", SDL_GetError());
			}
		}

#if CORE_TIMING_DEBUG
		if (submitted)
		{
			timing_debug.audio_submitted_samples += frames;
			timing_debug.audio_submission_count++;
		}
		else if (!discarded) timing_debug.audio_submission_failures++;
		timing_debug.audio_queued_bytes = int(after * audio_stretch.input_rate() * 2.0 * sizeof(float));
		timing_debug.audio_peak_queued_bytes = std::max(
			timing_debug.audio_peak_queued_bytes, timing_debug.audio_queued_bytes);
#endif
#if defined(CORE_AUDIO_QUEUE_LOG) && CORE_AUDIO_QUEUE_LOG
		static unsigned report_counter = 0;
		if (++report_counter == 60)
		{
			report_counter = 0;
			if (SDL_LockAudioStream(apu_stream))
			{
				printf("AUDIO: input %.2f ms | producer %.4fx | tempo %.4fx | pitch 1.0x | held %llu\n",
					audio_stretch.queue_seconds() * 1000.0,
					audio_stretch.measured_speed(), audio_stretch.tempo(),
					(unsigned long long)audio_stretch.held_grains());
				SDL_UnlockAudioStream(apu_stream);
			}
		}
#endif
	}
}

void apu_clock_sq1_length()
{
	if (clock_countdown_edge(sq1_length_counter))
	{
		SET_APU_STATUS_SQ1(0);
	}
}

void apu_clock_sq2_length()
{
	if (clock_countdown_edge(sq2_length_counter))
	{
		SET_APU_STATUS_SQ2(0);
	}
}

static void apu_clock_wave_length(bool defer_terminal = false)
{
	const bool retained_terminal = wave_clock.length_terminal_pending;
	if (retained_terminal || clock_countdown_edge(wave_length_counter))
	{
		if (defer_terminal && !retained_terminal)
		{
			wave_clock.length_terminal_pending = true;
			return;
		}
		wave_clock.length_terminal_pending = false;
		// FEXU/GEDO reset FOZU. The independent GUGU clock keeps running.
		wave_clock_pending = true;
		wave_counter_quiet = false;
		wave_clock.fozu = false;
	}
}

void apu_clock_noise_length()
{
	if (clock_countdown_edge(noise_length_counter))
	{
		SET_APU_STATUS_NOISE(0);
	}
}

// ARYL is a live carry-in; the two operands are independently
// retained by the BYTE-clocked adder input banks.
static uint16_t sweep_adder_sum(bool carry_in)
{
	return sweep_adder_a + sweep_adder_b + carry_in;
}

static void apu_latch_sweep_sum(uint16_t delta)
{
	const bool negate = SQ1_SWEEP_NEGATE;
	sweep_adder_a = sq1_sweep_frequency;
	sweep_adder_b = negate ? (delta ^ 0x7FF) : delta;
	if (!negate && sweep_adder_sum(false) > 0x7FF)
		SET_APU_STATUS_SQ1(0);
}

// BEXA transfers the sum already held by the adder inputs. BYTE
// will subsequently latch the next operands after the shifter runs.
static void apu_apply_sweep()
{
	if (!sq1_sweep_enabled || SQ1_SWEEP_PERIOD == 0)
		return;

	if (SQ1_SWEEP_SHIFT)
	{
		const bool negate = SQ1_SWEEP_NEGATE;
		const uint16_t sum = sweep_adder_sum(negate);
		if (!negate && sum > 0x7FF)
			SET_APU_STATUS_SQ1(0);
		else
		{
			sq1_sweep_frequency = sum & 0x7FF;
			audio_registers->nr1[3] = sq1_sweep_frequency & 0xFF;
			audio_registers->nr1[4] =
				(audio_registers->nr1[4] & 0xF8) | (sq1_sweep_frequency >> 8);
		}
	}
}

// EGYP/EGOR: the shift clock rises when FEMU is set and CH1's
// local 1 MHz clock is low, or when NR10's shift field is zero.
// KALA holds the counter and serial data in parallel load during BEXA
// or FEKU, which dominates any coincident shift-clock edge.
static void apu_drive_sweep_shifter(uint8_t shift)
{
	const bool load = sweep_tick_latch || (apu_restart_high & 1);
	if (load)
	{
		sweep_shift_count = apu_counter3::complemented_load(shift);
		sweep_shift_operand = sq1_sweep_frequency;
	}
	const bool local_low = (apu_phase & 3) == 3 || (apu_phase & 3) == 0;
	const bool clock = !shift || (sweep_femu && local_low);
	if (clock && !sweep_shift_clock && !load)
	{
		sweep_shift_count = apu_counter3::next(sweep_shift_count);
		sweep_shift_operand >>= 1;
	}
	sweep_shift_clock = clock;
}

template<bool Cgb>
static void apu_tick_sweep_shifter(bool sweep_ripple)
{
	const bool restart = (apu_restart_high & 1) != 0;
	const bool old_bexa = sweep_tick_latch;

	// AJER/FARE/FYTE and the local 1 MHz shift-clock transitions
	// are on odd APU phases. During the intervening phase the
	// shifter already sees the same clock level; NR10 writes drive
	// it separately. Only a ripple or transparent reload may change
	// the sweep state here. Retain the previous FEKU sample.
	if (!(apu_phase & 1) && !restart && !old_bexa && !sweep_ripple)
	{
		sweep_previous_restart = false;
		return;
	}

	// With the restart pipeline empty, the period gate not about
	// to assert BEXA, and BYTE/FEMU and the shift clock settled,
	// the shifter has no edge to process. NR10 writes drive it separately.
	if (!restart && !old_bexa && !sweep_ripple && !sweep_previous_restart &&
		!sweep_fare && !sweep_fyte && !sweep_femu &&
		(!apu_counter3::terminal(sq1_sweep_counter) || !SQ1_SWEEP_PERIOD) &&
		sweep_byte == apu_counter3::terminal(sweep_shift_count) &&
		sweep_shift_clock == !SQ1_SWEEP_SHIFT)
	{
		sweep_clock_pending = false;
		return;
	}

	// A frame ripple can wake the circuit even if it was settled.
	// Keep the gate open until the original settled predicate holds.
	sweep_clock_pending = true;

	// FARE samples the preceding FEKU state, FYTE samples FARE.
	if ((apu_phase & 3) == 1)
	{
		sweep_fyte = sweep_fare;
		sweep_fare = sweep_previous_restart;
	}
	sweep_previous_restart = restart;

	// The period counter is loaded by the same BEXA/FEKU signals.
	if (restart || old_bexa)
		sq1_sweep_counter = apu_counter3::complemented_load(SQ1_SWEEP_PERIOD);
	else if (sweep_ripple)
	{
		if constexpr (Cgb)
		{
			// The late load masks an incoming 128 Hz divider edge,
			// rather than postponing the divider or frame sequencer.
			if (cgb_clock.dot_edges >= cgb_sweep_restart_release)
				sq1_sweep_counter = apu_counter3::next(sq1_sweep_counter);
		}
		else
			sq1_sweep_counter = apu_counter3::next(sq1_sweep_counter);
	}

	if (!SQ1_SWEEP_PERIOD)
		sweep_tick_latch = false;
	else if (apu_phase & 1)
	{
		sweep_tick_latch = apu_counter3::terminal(sq1_sweep_counter);
		if (sweep_tick_latch && !old_bexa)
		{
			apu_apply_sweep();
			sq1_sweep_counter = apu_counter3::complemented_load(SQ1_SWEEP_PERIOD);
		}
	}

	// BYTE samples COPY (counter terminal) on AJER. BEXA holds its
	// reset across the edge on which BEXA itself is released.
	if (sweep_tick_latch)
		sweep_byte = false;
	else if (!old_bexa && (apu_phase & 1))
	{
		const bool terminal = apu_counter3::terminal(sweep_shift_count);
		if (terminal && !sweep_byte && !restart)
			apu_latch_sweep_sum(sweep_shift_operand);
		sweep_byte = terminal;
	}

	// FEMU's set is BEXA or FYTE, reset is BYTE or APU power off.
	if (sweep_byte)
		sweep_femu = false;
	else if (sweep_tick_latch || sweep_fyte)
		sweep_femu = true;

	apu_drive_sweep_shifter(SQ1_SWEEP_SHIFT);
}

// HAFO/HEMY/HOKO/HEVO, FENO/FETE/FOMY/FENA and
// FEKO/FATY/FERU/FYRO are four copies of the falling-edge TFF
// cell in each envelope. The first clock is the OR of tick,
// period-disabled and stop. Each higher clock selects Q or ~Q
// from the preceding bit via the direction-controlled AO22.
// The AO22 has two real select inputs, not an ideal direction bit.
// Its same truth table is used for the settled ripple bank and for
// the independent Q/QN pin transitions during restart-load release.
static constexpr uint8_t apu_envelope_direction_mux(uint8_t up, uint8_t down,
	bool select_up, bool select_down)
{
	return uint8_t((select_up ? up : 0) | (select_down ? down : 0));
}

static uint8_t apu_envelope_clocks(uint8_t volume, bool gate,
	bool select_up, bool select_down)
{
	// The first stage sees the same gate on both sides. Higher
	// stages see separate Q/QN outputs of the preceding TFF.
	const uint8_t up = uint8_t(gate) | ((volume & 7) << 1);
	const uint8_t down = uint8_t(gate) | ((~volume & 7) << 1);
	return apu_envelope_direction_mux(up, down, select_up, select_down);
}

template<bool PreserveFirstGate = false>
static void apu_envelope_drive_volume(uint8_t& volume, bool old_gate,
	bool old_add, bool gate, bool add)
{
	uint8_t clocks = apu_envelope_clocks(volume, old_gate, old_add, !old_add);
	uint8_t next = apu_envelope_clocks(volume, gate, add, !add);
	uint8_t falling;
	// Project the true/complement select handoff before the TFF
	// outputs propagate. These are local pin observations within
	// the existing aperture, not elapsed oscillator clocks.
	if (old_add && !add)
	{
		// Break before make: both direction enables are low.
		// A revision-specific held first gate can bypass that gap.
		const uint8_t disconnected = apu_envelope_clocks(volume, gate, false, false);
		const uint8_t observed = disconnected | (PreserveFirstGate ? next & 1 : 0);
		falling = clocks & ~observed;
	}
	else if (!old_add && add)
	{
		// Make before break: the complementary inputs overlap.
		// Any old high that is not retained by the final select
		// falls when the old path releases.
		const uint8_t overlap = apu_envelope_clocks(volume, gate, true, true);
		falling = (clocks | overlap) & ~next;
	}
	else
		falling = clocks & ~next;

	while (falling)
	{
		volume ^= falling;
		clocks = next;
		next = apu_envelope_clocks(volume, gate, add, !add);
		falling = clocks & ~next;
	}
}

static bool apu_envelope_gate(const apu_envelope_latch& latch, uint8_t period)
{
	return latch.tick || latch.stopped || !period;
}

// The restart load may close before the cleared direction's complementary
// select rises. The two storage nodes inside each TFF and the two output
// paths must remain independent until this reset propagation has settled.
// These profiles are derived from the routed DMG-CPU B cell models (ps,
// not emulated clocks). They are pin delays, not register-value outcomes.
// Their events are resolved locally during the existing NR52 write phase;
// no oscillator ticks, peripheral ticks, or host time are consumed.
struct apu_envelope_reset_bit
{
	int mux[2];             // AO22: rise, fall
	int q[3][2];            // TFFNL: data, load, clock
	int q_n[3][2];
};
struct apu_envelope_reset_path
{
	int reg_clear[8], direction_n, restart_close, disable_rise;
	int tick_clear, stop_clear, gate[2];
	apu_envelope_reset_bit bits[4];
};
static constexpr apu_envelope_reset_path apu_envelope_reset_paths[] =
{
	{ // CH1
		{1160, 1142, 1149, 1699, 1264, 1334, 1294, 1248}, 2255, 2744, 2642, 1118, 497, {808, 796},
		{
			{{307, 367}, {{1993, 1930}, {2300, 2011}, {2711, 2660}}, {{2014, 1460}, {2096, 1767}, {933, 1123}}},
			{{554, 498}, {{1705, 1776}, {2013, 1858}, {2423, 2507}}, {{2005, 1455}, {2086, 1762}, {924, 1118}}},
			{{387, 409}, {{1811, 1833}, {2118, 1914}, {2529, 2563}}, {{1998, 1451}, {2079, 1758}, {916, 1114}}},
			{{305, 366}, {{1730, 1789}, {2037, 1871}, {2447, 2520}}, {}},
		}
	},
	{ // CH2
		{1050, 1027, 1035, 1518, 1172, 1113, 1108, 1138}, 1994, 2460, 1788, 1054, 453, {902, 846},
		{
			{{334, 381}, {{1864, 1861}, {2171, 1942}, {2581, 2591}}, {{1991, 1447}, {2072, 1755}, {910, 1111}}},
			{{323, 376}, {{1898, 1879}, {2205, 1961}, {2616, 2609}}, {{2028, 1467}, {2110, 1775}, {947, 1131}}},
			{{326, 377}, {{2042, 1955}, {2349, 2037}, {2759, 2686}}, {{2035, 1471}, {2117, 1778}, {954, 1134}}},
			{{329, 379}, {{1896, 1878}, {2203, 1960}, {2614, 2608}}, {}},
		}
	},
	{ // CH4
		{1448, 1453, 1444, 1997, 1532, 1540, 1585, 1572}, 2506, 2151, 3146, 1135, 498, {413, 586},
		{
			{{355, 393}, {{1522, 1679}, {1829, 1761}, {2240, 2409}}, {{2002, 1453}, {2084, 1760}, {921, 1117}}},
			{{325, 377}, {{1404, 1616}, {1711, 1698}, {2122, 2347}}, {{2010, 1458}, {2092, 1765}, {929, 1121}}},
			{{348, 389}, {{1390, 1609}, {1697, 1690}, {2108, 2339}}, {{1990, 1447}, {2072, 1754}, {909, 1110}}},
			{{331, 380}, {{1266, 1543}, {1573, 1624}, {1983, 2273}}, {}},
		}
	},
};

// Each wire has an ideal value, a pin value and at most one pending
// transition (inertial propagation). Cancel the transition when its
// input returns to the pin's current value before propagation completes.
static uint8_t apu_envelope_close_restart(unsigned channel, uint8_t reg,
	uint8_t volume, const apu_envelope_latch& latch)
{
	const auto& p = apu_envelope_reset_paths[channel];
	enum { D0, D3 = D0 + 3, D4, DN = D0 + 8, LOAD, DISABLE,
		TICK, STOP, GATE, Q0, QN0 = Q0 + 4, C0 = QN0 + 4, N = C0 + 4 };
	enum { DATA, LOAD_EDGE, CLOCK_EDGE };
	struct wire
	{
		bool pin = false, ideal = false;
		int at = -1, order = 0;
	} w[N];
	bool q[4], master[4];
	int now = 0, order = 0;
	auto init = [&](int n, bool v) { w[n].pin = w[n].ideal = v; };
	auto drive = [&](int n, bool v, int delay)
	{
		if (w[n].ideal == v) return;
		w[n].ideal = v;
		w[n].at = w[n].pin == v ? -1 : now + delay;
		w[n].order = ++order;
	};
	for (int i = 0; i < 8; ++i) init(D0 + i, reg & (1 << i));
	init(DN, !(reg & 8));
	init(LOAD, true);
	init(DISABLE, !(reg & 7));
	init(TICK, latch.tick);
	init(STOP, latch.stopped);
	init(GATE, latch.tick || latch.stopped || !(reg & 7));
	for (int i = 0; i < 4; ++i)
	{
		q[i] = master[i] = (volume & (1 << i)) != 0;
		init(Q0 + i, q[i]);
		init(QN0 + i, !q[i]);
		init(C0 + i, i == 0 ? w[GATE].pin :
			((reg & 8) ? q[i - 1] : !q[i - 1]));
	}
	for (int i = 0; i < 8; ++i) drive(D0 + i, false, p.reg_clear[i]);
	drive(DN, true, p.direction_n);
	drive(LOAD, false, p.restart_close);
	drive(TICK, false, p.tick_clear);
	drive(STOP, false, p.stop_clear);

	auto drive_clocks = [&]()
	{
		for (int i = 0; i < 4; ++i)
		{
			const bool a = i == 0 ? w[GATE].pin : w[Q0 + i - 1].pin;
			const bool b = i == 0 ? w[GATE].pin : w[QN0 + i - 1].pin;
			const bool v = apu_envelope_direction_mux(a, b, w[D3].pin, w[DN].pin) != 0;
			drive(C0 + i, v, p.bits[i].mux[!v]);
		}
	};
	auto drive_tff = [&](int i, int source)
	{
		const bool old_q = q[i];
		// TFFNL is a loadable pair of level-sensitive storage nodes,
		// not an edge-only TFF while its asynchronous load is changing.
		if (w[LOAD].pin)
			q[i] = master[i] = w[D4 + i].pin;
		else if (w[C0 + i].pin)
			master[i] = !q[i];
		else
			q[i] = master[i];
		if (old_q == q[i]) return;
		drive(Q0 + i, q[i], p.bits[i].q[source][!q[i]]);
		if (i != 3)
			drive(QN0 + i, !q[i], p.bits[i].q_n[source][q[i]]);
	};
	// Only called on power-off during the existing channel restart
	// aperture. The ripple network is acyclic between storage stages.
	for (;;)
	{
		int n = -1;
		for (int i = 0; i < N; ++i)
			if (w[i].at >= 0 && (n < 0 || w[i].at < w[n].at ||
				(w[i].at == w[n].at && w[i].order < w[n].order)))
				n = i;
		if (n < 0) break;
		now = w[n].at;
		w[n].at = -1;
		w[n].pin = w[n].ideal;
		if (n < D3)
			drive(DISABLE, !(w[D0].pin || w[D0 + 1].pin || w[D0 + 2].pin),
				p.disable_rise);
		else if (n == DISABLE || n == TICK || n == STOP)
		{
			const bool v = w[DISABLE].pin || w[TICK].pin || w[STOP].pin;
			drive(GATE, v, p.gate[!v]);
		}
		else if (n == LOAD)
			for (int i = 0; i < 4; ++i) drive_tff(i, LOAD_EDGE);
		else if (n >= D4 && n < DN)
			drive_tff(n - D4, DATA);
		else if (n >= C0)
			drive_tff(n - C0, CLOCK_EDGE);
		else
			drive_clocks();
	}
	volume = 0;
	for (int i = 0; i < 4; ++i)
		volume |= uint8_t(w[Q0 + i].pin) << i;
	return volume;
}

// NRx2 is cleared by APU_RESET, not by opening the CPU write latch.
// The volume and period TFFs themselves do not have reset inputs.
static void apu_envelope_power_off(const apu_envelope_latch& latch,
	uint8_t reg, uint8_t& volume, uint8_t& count, bool restart, unsigned channel)
{
	if (restart)
		volume = apu_envelope_close_restart(channel, reg, volume, latch);
	else
	{
		// The tick/stop reset arrives ahead of the period-zero decoder.
		// Preserve that falling gate edge independently of the direction edge.
		const bool period_disabled = !(reg & 7);
		apu_envelope_drive_volume(volume,
			apu_envelope_gate(latch, reg & 7), reg & 8,
			period_disabled, reg & 8);
		apu_envelope_drive_volume(volume, period_disabled, reg & 8,
			true, false);
	}

	// KAZA/HYLY/ENEC hold the complemented period load open when
	// restart or EG_TICK is high. The NRx2 reset can reach that load
	// before it closes; the power-off falling frame clock is separate.
	if (restart || latch.tick)
		count = 7;
	else if (apu_frame_ripple & 4)
		count = apu_counter3::next(count);
}

// KERA/KENU/JOVA, JEVY/JONA/JORE and DOGO/COFE/CUNA are
// three-bit incrementing counters with an asynchronous complemented load.
// The terminal state is sampled on HORU; the falling tick drives volume.
static void apu_envelope_period_tick(apu_envelope_latch& latch,
	uint8_t& count, uint8_t& volume, uint8_t period, bool add,
	bool restart, bool ripple, bool horu_rising, bool bure_rising)
{
	if (restart)
	{
		count = apu_counter3::complemented_load(period);
		latch = {};
		return;
	}
	// Clearing the tick only clocks the counter when neither of the
	// other inputs holds the gate high. The common per-T path has no
	// ripple to settle, so do not run the mux network on idle clocks.
	if (latch.tick && (!period || bure_rising))
	{
		latch.tick = false;
		if (period && !latch.stopped)
			apu_envelope_drive_volume(volume, true, add, false, add);
	}
	if (ripple)
		count = apu_counter3::next(count);
	if (horu_rising && period && apu_counter3::terminal(count))
	{
		latch.tick = true;
		// KYNO/HEPO/FYNO sample the terminal volume on the rising tick.
		latch.stopped = (static_cast<unsigned>(latch.stopped) |
			static_cast<unsigned>(add ? volume == 15 : volume == 0)) != 0;
	}
	if (latch.tick)
		count = apu_counter3::complemented_load(period);
}

// CARU's transition from high to low drives all four length gates
// through CULO/BEZE/COFU/BUFY. A new NRx4 length-enable while
// BUFY is low is itself a clock edge.
static bool apu_length_clock_low()
{
	return !(apu_frame_ripple & 1);
}

// Project the shared frame-stage input at the disabled-length write
// receiver. CGB-A retains the outgoing stage across the sampled edge;
// the other revisions using this gate see the incoming divider edge.
// Ordinary length clocks and the frame sequencer remain unchanged.
static bool apu_cgb_extra_clock_low()
{
	const bool div_falling_pending = !apu_div_latched &&
		!(timer_internal_sysclk & cgb_clock.apu_div_mask());
	if (current_hardware_model == hardware_model::cgb_a)
	{
		const uint16_t mask = cgb_clock.apu_div_mask();
		const bool just_sampled_fall = apu_div_latched && !(timer_internal_sysclk & mask)
			&& (timer_internal_sysclk & (mask - 1)) < (3u << unsigned(cgb_clock.double_speed));
		return apu_length_clock_low() != just_sampled_fall;
	}
	return apu_length_clock_low() != div_falling_pending;
}

static void apu_clock_lengths()
{
	if (SQ1_LENGTH_ENABLE && sq1_length_counter > 0)
		apu_clock_sq1_length();
	if (SQ2_LENGTH_ENABLE && sq2_length_counter > 0)
		apu_clock_sq2_length();
	if (WAVE_LENGTH_ENABLE && (wave_length_counter > 0 || wave_clock.length_terminal_pending))
		apu_clock_wave_length();
	if (NOISE_LENGTH_ENABLE && noise_length_counter > 0)
		apu_clock_noise_length();
}

template<bool Cgb>
static void apu_tick_period_latches()
{
	bool bure_rising = false, horu_rising = false;
	bool sweep_ripple = false, envelope_ripple = false;
	// BARA and BEXA use opposite phases of the local 2 MHz clock.
	if (!(apu_phase & 1))
	{
		bool div_latched = !(timer_internal_sysclk & cgb_clock.apu_div_mask());
		if constexpr (Cgb)
		{
			if (cgb_apu_div_sample_hold)
			{
				cgb_apu_div_sample_hold = false;
				// Keep the frame stage and its dependent length/sweep/
				// envelope gates together. The next sample sees the reset
				// input; the quiet certificate cannot rearm before then.
				div_latched = apu_div_latched;
			}
		}
		bure_rising = div_latched && !apu_div_latched;
		horu_rising = !div_latched && apu_div_latched;
		apu_div_latched = div_latched;
		if (bure_rising)
		{
			const uint8_t old = apu_frame_ripple;
			apu_frame_ripple = apu_counter3::next(old);
			if (old & 1)
				apu_clock_lengths();
			sweep_ripple = (old & 2) && !(apu_frame_ripple & 2);
			envelope_ripple = (old & 4) && !(apu_frame_ripple & 4);
		}
	}

	// An EG_TICK-held period load already tracks NRx2 through
	// apu_envelope_write(). Between frame edges and restart loads,
	// repeating the held reload cannot change either TFF bank.
	// BURE must still clear the held tick on its falling volume edge.
	if (bure_rising || horu_rising || (apu_restart_high & 0x0B))
	{
		apu_envelope_period_tick(env1_latch, sq1_env_counter, sq1_env_volume,
			SQ1_ENV_PERIOD, SQ1_ENV_ADD, apu_restart_high & 1,
			envelope_ripple, horu_rising, bure_rising);
		apu_envelope_period_tick(env2_latch, sq2_env_counter, sq2_env_volume,
			SQ2_ENV_PERIOD, SQ2_ENV_ADD, apu_restart_high & 2,
			envelope_ripple, horu_rising, bure_rising);
		apu_envelope_period_tick(env4_latch, noise_env_counter, noise_env_volume,
			NOISE_ENV_PERIOD, NOISE_ENV_ADD, apu_restart_high & 8,
			envelope_ripple, horu_rising, bure_rising);
	}

	if (sweep_clock_pending || sweep_ripple)
		apu_tick_sweep_shifter<Cgb>(sweep_ripple);
}

// CGB PCM pins are digital channel levels, before the DAC, NR50/NR51,
// high-pass filter and resampler. Observe the deferred oscillator state
// without moving its checkpoint or invalidating the mixer certificate.
static uint8_t apu_square_pcm(uint16_t counter, uint8_t phase, uint8_t pwm,
	const uint8_t* regs, bool running, bool active, uint8_t volume,
	cgb_square_reload reload, bool mask_rise)
{
	if (!active || !volume) return 0;
	const unsigned raw_elapsed =
		(apu_out_accumulator - square_clock_raw_checkpoint) / APU_SAMPLE_RATE;
	const unsigned elapsed = 4 * raw_elapsed + apu_sample_clock - square_clock_checkpoint;
	if (running)
	{
		if (mask_rise)
		{
			if (elapsed)
				apu_advance_square_clock<true>(counter, phase, pwm, regs, elapsed, &reload);
			// The early PCM driver can retain the old low level during
			// the 2 MHz aperture containing a rising PWM transition.
			// This changes only the CPU-visible PCM pins, not the mixer.
			if (reload.pwm_rise && reload.period >= counter &&
				reload.period - counter < 2)
				return 0;
		}
		else if (elapsed)
			apu_advance_square_clock(counter, phase, pwm, regs, elapsed);
	}
	return pwm * volume;
}

apu_pcm_envelope_pins apu_pcm_envelope_sample(uint16_t addr)
{
	apu_cgb_flush_quiet();
	if (!APU_POWER_STATUS) return {};
	const auto ticking = [](const apu_envelope_latch& l, unsigned period, unsigned restart) {
		return l.tick && !l.stopped && period && !restart;
	};
	if (addr == 0xFF76)
		return { uint8_t(sq1_env_volume | (sq2_env_volume << 4)),
			uint8_t((ticking(env1_latch, SQ1_ENV_PERIOD, apu_restart_high & 1) ? 1:0) |
					(ticking(env2_latch, SQ2_ENV_PERIOD, apu_restart_high & 2) ? 2:0)),
			uint8_t(apu_restart_high & 3), apu_div_latched };
	return { uint8_t(noise_env_volume << 4),
		uint8_t(ticking(env4_latch, NOISE_ENV_PERIOD, apu_restart_high & 8) ? 2:0),
		uint8_t((apu_restart_high & 8) >> 2), apu_div_latched };
}

uint8_t apu_pcm_envelope_resolve(uint16_t addr, apu_pcm_envelope_pins before, uint8_t value)
{
	if (!before.ticking) return value;
	const auto after = apu_pcm_envelope_sample(addr);
	// Observe the shared BARA/BURE edge itself. A trigger restart
	// also clears EG_TICK, but does not produce the envelope ripple.
	if (before.divider_latched || !after.divider_latched) return value;
	const auto closed = before.ticking & ~after.ticking & ~after.restarting;
	if (!closed) return value;
	clock_precharged_bus<uint8_t> bus;
	// The local first ripple stage drives immediately; higher stages
	// retain low lines during the shared CPU data read. PWM is independent.
	if ((closed & 1) && ((before.volume ^ after.volume) & 15))
		bus.observe(before.volume, 0x0e);
	if ((closed & 2) && ((before.volume ^ after.volume) & 0xf0))
	{
		// Documented CGB-0 unit-to-unit behavior is variable. Model the
		// reported nominal extra hold for the CH2 1->2 transition.
		const bool extra_hold = addr == 0xFF76 &&
			current_hardware_model == hardware_model::cgb_0 &&
			(before.volume >> 4) == 1 && (after.volume >> 4) == 2;
		bus.observe(before.volume, addr == 0xFF76 && !extra_hold ? 0xc0 : 0xe0);
	}
	return bus.resolve(value);
}

uint8_t apu_read_pcm(uint16_t addr)
{
	apu_cgb_flush_quiet();
	if (!APU_POWER_STATUS) return 0;
	if (addr == 0xFF76)
	{
		const bool mask_rise = hardware_cgb_square_pcm_mask();
		const uint8_t ch1 = apu_square_pcm(sq1_freq_counter, sq1_phase, sq1_pwm_latch,
			audio_registers->nr1, sq1_clock_enabled, APU_STATUS_SQ1, sq1_env_volume, cgb_sq1_reload, mask_rise);
		const uint8_t ch2 = apu_square_pcm(sq2_freq_counter, sq2_phase, sq2_pwm_latch,
			audio_registers->nr2, sq2_clock_enabled, APU_STATUS_SQ2, sq2_env_volume, cgb_sq2_reload, mask_rise);
		return ch1 | (ch2 << 4);
	}
	const uint8_t ch3 = APU_STATUS_WAVE && WAVE_DAC_POWER
		? ((wave_position & 1 ? wave_sample_latch & 15 : wave_sample_latch >> 4)
			>> wave_volume_shifts[WAVE_VOLUME_CODE]) : 0;
	// The silent-noise certificate can only be armed when this output is zero.
	const uint8_t ch4 = APU_STATUS_NOISE && (noise_prng & 1) ? noise_env_volume : 0;
	return ch3 | (ch4 << 4);
}

uint8_t apu_read(uint16_t addr)
{
	apu_cgb_flush_quiet();
	if (addr >= 0xFF10 && addr <= 0xFF14)
	{
		const uint16_t reg_idx = addr - 0xFF10;
		return audio_registers->nr1[reg_idx] | read_or_table_nr1[reg_idx];
	}
	else if (addr >= 0xFF15 && addr <= 0xFF19)
	{
		const uint16_t reg_idx = addr - 0xFF15;
		return audio_registers->nr2[reg_idx] | read_or_table_nr2[reg_idx];
	}
	else if (addr >= 0xFF1A && addr <= 0xFF1E)
	{
		const uint16_t reg_idx = addr - 0xFF1A;
		return audio_registers->nr3[reg_idx] | read_or_table_nr3[reg_idx];
	}
	else if (addr >= 0xFF1F && addr <= 0xFF23)
	{
		const uint16_t reg_idx = addr - 0xFF1F;
		return audio_registers->nr4[reg_idx] | read_or_table_nr4[reg_idx];
	}
	else if (addr >= 0xFF24 && addr <= 0xFF26)
	{
		const uint16_t reg_idx = addr - 0xFF24;
		return audio_registers->nr5[reg_idx] | read_or_table_nr5[reg_idx];
	}
	else if (addr >= 0xFF30 && addr <= 0xFF3F)
	{
		if (APU_STATUS_WAVE)
		{
			// On physical CGB hardware, playback owns the wave RAM's
			// address port continuously, not just during a DMG fetch pulse.
			// The CPU read aperture sees the completed playback address.
			if (hardware_is_cgb()) return wave_table[wave_position >> 1];
			if (!wave_fetch.data_latch && !wave_fetch.access_tail)
				return 0xFF;

			return wave_table[wave_fetch.access_index];
		}

		return wave_table[addr - 0xFF30];
	}
	return 0xFF;
}

// A new CH3 address is selected at the local timer edge. The RAM
// read pulse follows through BUSA/BANO/AZUS. Project its data and CPU
// access aperture onto consecutive logical T boundaries.
void apu_clock_detail::apu_wave_frequency_edge()
{
	wave_freq_counter = 2 * (2048 - WAVE_FREQUENCY);
	wave_fetch.position = (wave_fetch.position + 1) & 31;
	wave_fetch.wordline.sample();
}

GOODBOY_NOINLINE void apu_clock_detail::apu_tick_wave_ram()
{
	// The pending SRAM pipeline can alter the playback nibble or DAVO.
	// An entirely inactive wave channel retains digital zero.
	if (APU_STATUS_WAVE || wave_clock.fozu)
		apu_raw_quiet_samples = 0;
	// DAVO and GUGU are independent of the pending SRAM strobes.
	// Skip only when the oscillator, ownership handoff, fetch pipeline
	// and CPU/precharge port are all settled.
	if (!wave_clock.frequency_enabled && !wave_clock.gyta &&
		!wave_clock.gyra && !wave_clock.fozu && !APU_STATUS_WAVE &&
		!wave_fetch.wordline.pending() && !wave_fetch.data.pending() &&
		!wave_fetch.data_latch && !wave_fetch.access_tail &&
		wave_cpu.read_index.level() == 0xff &&
		wave_cpu.write_index.level() == 0xff && wave_sram_dout.level() == 0xff)
	{
		// A held GARA can still propagate to GYTA on the next FABO
		// edge even though no SRAM or oscillator state changes now.
		wave_clock_pending = (apu_restart_high & 4) != 0;
		return;
	}

	wave_fetch.access_tail = wave_fetch.data_latch;
	wave_fetch.data_latch = false;

	// AJER and CH3_2MHz are in phase; FABO is their complement.
	// GYTA sees the old GARA level on FABO, before GARA falls.
	// apu_tick_trigger_latches() samples GYTA before updating GARA.
	const bool count = wave_clock.frequency_enabled && !wave_clock.restart_pending;
	if (!(apu_phase & 1))
	{
		const bool gyra_rising = wave_clock.gyta && !wave_clock.gyra;
		wave_clock.gyra = wave_clock.gyta;
		if (gyra_rising)
		{
			// Complete the GARA reload interval on this local clock edge.
			// HEFO's first counting phase follows this edge.
			wave_clock.restart_pending = false;
		}
		if (wave_clock.gyra && WAVE_DAC_POWER)
			wave_clock.frequency_enabled = true;
	}

	// AZUS closes on the APU 4MHz phase preceding AJER's rising
	// edge. Use the old DAVO state for the SRAM sample; the new
	// ownership takes effect after that latch closes.
	if (!APU_STATUS_WAVE)
	{
		// DAVO selects the CPU port. Its read/write strobe releases
		// precharge and enables a word line. With neither asserted,
		// BORY passes the CPU precharge phase (also held in HALT).
		// The charged bit lines retain their state through the short
		// release at the M-cycle boundary until a cell drives them.
		const uint8_t index = wave_cpu.write_index.level() != 0xff
			? wave_cpu.write_index.level() : wave_cpu.read_index.level();
		if (index != 0xff)
			wave_sram_dout.sample(wave_table[index]);
		// Precharging an already-high DOUT is a retained-level no-op.
		else if (wave_sram_dout.level() != 0xff &&
			((apu_phase & 3) || !cpu_data_clock_running()))
			wave_sram_dout.sample(0xff);
	}

	if (wave_fetch.data.take(wave_position))
	{
		wave_fetch.access_index = wave_position >> 1;
		if (APU_STATUS_WAVE)
		{
			wave_sram_dout.sample(wave_table[wave_fetch.access_index]);
			wave_fetch.data_latch = true;
		}

		// AZUS samples DOUT independently of whether DAVO selects
		// playback or CPU ownership.
		wave_sample_latch = wave_sram_dout.level();
	}

	if (!(apu_phase & 1))
		SET_APU_STATUS_WAVE(wave_clock.fozu);

	// BYZA was committed at T3; its driven interval ends after T4.
	wave_cpu.write_index.sample(0xff);
	if (wave_fetch.wordline.take())
		wave_fetch.data.capture(wave_fetch.position);

	if (count && clock_period_edge(wave_freq_counter))
		apu_wave_frequency_edge();

	// A data/access-tail pulse or live CPU port keeps the entire
	// SRAM pipeline open. DAVO and FOZU must agree before it sleeps.
	// If both are low, GUGU can still clock HEFO; a disconnected CPU
	// port and precharged DOUT let that same counter-only path run.
	wave_counter_quiet = wave_clock.frequency_enabled && !wave_clock.restart_pending &&
		!wave_clock.gyta && !wave_clock.gyra &&
		wave_clock.fozu == bool(APU_STATUS_WAVE) &&
		(wave_clock.fozu || wave_sram_dout.level() == 0xff) &&
		!wave_fetch.wordline.pending() && !wave_fetch.data.pending() &&
		!wave_fetch.data_latch && !wave_fetch.access_tail &&
		wave_cpu.read_index.level() == 0xff && wave_cpu.write_index.level() == 0xff;
}

// GARA resets the playback address while the SRAM still has its
// old row/column and bit-line charge. A new row selection before
// word-line precharge copies all four charged columns to row zero;
// a change within row zero couples only the selected byte to col 0.
static void apu_restart_wave_ram()
{
	if (APU_STATUS_WAVE && wave_fetch.wordline.pending() && !hardware_is_cgb())
	{
		const uint8_t selected = wave_fetch.position >> 1;
		if (selected < 4)
			wave_table[0] = wave_table[selected];
		else
		{
			const uint8_t row = selected & 0x0C;
			for (unsigned i = 0; i < 4; ++i)
				wave_table[i] = wave_table[row + i];
		}
		// The data latch remains transparent across the address reset.
		wave_sram_dout.sample(wave_table[0]);
		wave_sample_latch = wave_sram_dout.level();
	}
	// GARA resets the HUNO address counters, not BUSA/BANO/AZUS:
	// their reset is BAMA (APU power reset). Let existing pulses
	// propagate with the newly reset playback address.
	wave_fetch.position = 0;
	// The address reset is visible to an already-open data latch.
	if (wave_fetch.data.pending())
		wave_fetch.data.capture(0);
	wave_fetch.access_index = 0;
}

enum class envelope_write_path : uint8_t { precharged, cgb_early, cgb_late };

// NRx2 uses the common envelope receiver for CH1, CH2 and CH4.
// Keep the receiver's revision selection here, not at each channel port.
static envelope_write_path apu_envelope_write_path()
{
	if (!hardware_is_cgb()) return envelope_write_path::precharged;
	return current_hardware_model == hardware_model::cgb_d ||
		   current_hardware_model == hardware_model::cgb_e
		? envelope_write_path::cgb_late : envelope_write_path::cgb_early;
}

static void apu_envelope_write(apu_envelope_latch& latch,
	uint8_t& reg, uint8_t value, uint8_t& count, uint8_t& volume,
	bool restart)
{
	const auto path = apu_envelope_write_path();
	// The restart FF holds both TFF banks transparent. The period
	// bank also loads while EG_TICK is high, including bus writes.
	if (restart)
	{
		volume = value >> 4;
		count = apu_counter3::complemented_load(value);
		latch = {};
	}
	else if (path == envelope_write_path::cgb_late)
	{
		const bool old_gate = apu_envelope_gate(latch, reg & 7);
		if (latch.tick)
			count = apu_counter3::complemented_load(value);
		if (!(value & 7))
			latch.tick = false;

		const bool final_gate = apu_envelope_gate(latch, value & 7);
		// D/E's NRx2 port drives the settled data directly; the held
		// direction mux can change without clocking the first TFF.
		// On the unblocked period-zero path an add-select write
		// (including repeated $x8) produces a short first-clock pulse.
		const bool pulse = !latch.stopped && !(reg & 7) &&
			(value & 0x0f) == 8;
		apu_envelope_drive_volume<true>(volume, old_gate, reg & 8,
			pulse ? false : final_gate, value & 8);
		if (pulse)
			apu_envelope_drive_volume<true>(volume, false, value & 8,
				final_gate, value & 8);
	}
	else
	{
		// NRx2 opens at APU_WR, first seeing the precharged $FF bus.
		// Resolve its period gate and direction muxes, then drive
		// the actual data. No channel-active bit clocks these banks.
		const bool old_gate = apu_envelope_gate(latch, reg & 7);
		const bool precharge_gate = apu_envelope_gate(latch, 7);
		apu_envelope_drive_volume(volume, old_gate, reg & 8,
			precharge_gate, true);
		if (latch.tick)
			count = apu_counter3::complemented_load(value);
		if (!(value & 7))
			latch.tick = false;
		// The early CGB stop latch can hold the first TFF clock
		// through a direction change even while the other mux clocks
		// fall. Do not clear the stop latch or clock the first bit.
		if (path == envelope_write_path::cgb_early && latch.stopped)
			apu_envelope_drive_volume<true>(volume, precharge_gate, true,
				apu_envelope_gate(latch, value & 7), value & 8);
		else
			apu_envelope_drive_volume(volume, precharge_gate, true,
				apu_envelope_gate(latch, value & 7), value & 8);
	}
	reg = value;
}

// The local PWM sample is taken on the half-cycle preceding the duty
// counter's falling edge. The frequency clock additionally waits one
// complete 1 MHz cycle when FDIS was set (FYTE/CAZA delayed restart).
// Include the current T tick because apu_tick decrements after restart.
static constexpr uint16_t square_restart_offset(bool running)
{
	constexpr uint16_t local_period = 4;
	return local_period / 2 + (running ? 0 : local_period) + 1;
}

template<typename T>
static bool apu_restart_length(T& count, T full_length, bool enabled)
{
	if (count == 0)
	{
		count = full_length;
		if (enabled && apu_length_clock_low())
			--count;
	}
	return !enabled || count > 0;
}

// Resolve a duty step on a late-CGB frequency bank load without
// touching the free-running period clock or envelope.
static inline void apu_cgb_sq1_bank_step()
{
	sq1_pwm_latch = square_duty_cycles[(audio_registers->nr1[1] >> 6) * 8 + sq1_phase];
	sq1_phase = (sq1_phase + 1) & 7;
	cgb_sq1_bank_step = false;
	cgb_sq1_pwm_suppressed = false;
}

// Across a speed-domain change the earlier CPU-side aperture can
// acquire the next duty step before the old dot-domain countdown
// reaches its terminal value. This applies to early CGB parts only;
// D/E already resolve their live bank using the separate load model.
static inline bool apu_cgb_sq1_crossed_speed_domain()
{
	return !hardware_cgb_late_square_reload() &&
		!cgb_sq1_start_double_speed && cgb_sq1_start_period != 0 &&
		cgb_sq1_trigger_bit10_fall;
}

template<bool Cgb>
static void apu_restart_sq1()
{
	sweep_clock_pending = true;
	uint16_t restart_offset = square_restart_offset(sq1_clock_enabled);
	if constexpr (Cgb)
	{
		// A DIV write can shift the live square clock by half a local
		// period on CGB silicon. An unchanged acquired frequency
		// bank retains that alignment at a normal-speed retrigger.
		if (!cgb_clock.double_speed &&
			sq1_clock_enabled && cgb_sq1_reload.period == 4 * (2048 - SQ1_FREQUENCY) &&
			(sq1_freq_counter & 3) == 1)
			restart_offset += 2;
	}

	if constexpr (Cgb)
	{
		// An ordinary edge between the write and load can already
		// have satisfied the bank request. Do not clock it twice.
		bool duty_step = cgb_sq1_bank_step && sq1_phase == cgb_sq1_bank_position;
		if (cgb_clock.double_speed && cgb_sq1_trigger_write_phase < 8)
		{
			const unsigned write_phase = cgb_sq1_trigger_write_phase & 3;
			// The old PWM edge normally completes when it is due on
			// this dot. The retained cold alternate aperture can also
			// acquire the pending edge one local 2 MHz phase early,
			// regardless of the incoming frequency bank. Resolve it
			// before reloading the period, without advancing the
			// free-running PWM clock.
			const bool pending_edge = sq1_freq_counter == 3 &&
				(apu_cgb_sq1_crossed_speed_domain() ||
				 cgb_sq1_cold_alt_aperture);
			duty_step = (static_cast<unsigned>(duty_step) |
				static_cast<unsigned>(write_phase == 3 && (sq1_freq_counter == 1 || pending_edge))) != 0;
		}
		if (sq1_clock_enabled && duty_step)
			apu_cgb_sq1_bank_step();
		// Preserve the alternate cold-load phase through the ensuing
		// run. The ordinary startup delay is common to both apertures;
		// the retained phase is consumed only by a later retrigger.
		cgb_sq1_cold_alt_aperture = !sq1_clock_enabled && cgb_clock.double_speed &&
			cgb_sq1_trigger_write_phase == 5 && SQ1_FREQUENCY != 0x7ff;
		cgb_sq1_start_double_speed = cgb_clock.double_speed;
		cgb_sq1_trigger_write_phase = 0xff;
		cgb_sq1_trigger_bit10_fall = false;
		cgb_sq1_bank_step = false;
		if (!sq1_clock_enabled)
			cgb_sq1_pwm_suppressed = true;
		else if (cgb_sq1_reload.period)
			cgb_sq1_pwm_suppressed = false;
		// A terminal-frequency retrigger before the first sampled
		// duty edge retains one extra 1 MHz cycle on D/E.
		if (cgb_sq1_terminal_hold)
			restart_offset += 4;
		cgb_sq1_terminal_hold = false;
		cgb_sq1_reload = {};
		// FEKU masks the period counter's incoming divider edge. A cold
		// trigger retains three 2 MHz intervals on every CGB revision.
		// Project D's distinct warm-retrigger boundary as a release one
		// local phase earlier when the old channel clock is enabled.
		// This is test-constrained; exact D silicon timing is unmeasured.
		// Sample the old channel clock-enable before the trigger reload
		// below. The shared divider, frame clock and serialized deadline
		// are unchanged.
		cgb_sweep_restart_release = cgb_clock.dot_edges +
			(current_hardware_model == hardware_model::cgb_d && sq1_clock_enabled ? 4 : 6);
		cgb_sq1_alt_reload = false;
	}
	const uint16_t period = 4 * (2048 - SQ1_FREQUENCY);
	if constexpr (Cgb) cgb_sq1_start_period = period;
	sq1_freq_counter = period + restart_offset;
	sq1_clock_enabled = SQ1_DAC_POWER;

	// Envelope initialization
	sq1_env_volume = SQ1_ENV_VOLUME;
	sq1_env_counter = apu_counter3::complemented_load(SQ1_ENV_PERIOD);
	env1_latch = {};

	// KABA/KYNY asynchronously reset the two adder input banks.
	// FEKU loads the common shifter; BEXA/FEMU are separate latches.
	sweep_adder_a = sweep_adder_b = 0;
	sq1_sweep_frequency = SQ1_FREQUENCY;
	sq1_sweep_counter = apu_counter3::complemented_load(SQ1_SWEEP_PERIOD);
	sq1_sweep_enabled = (SQ1_SWEEP_PERIOD != 0 || SQ1_SWEEP_SHIFT != 0);

	const bool sq1_length_enable =
		apu_restart_length(sq1_length_counter, uint8_t(64), SQ1_LENGTH_ENABLE);
	const bool sq1_dac_power = SQ1_DAC_POWER;

	SET_APU_STATUS_SQ1(
		sq1_dac_power && sq1_length_enable
	);
}

template<bool Cgb>
static void apu_restart_sq2()
{
	if constexpr (Cgb)
	{
		// Like CH1, a coincident old PWM edge completes on the
		// primary restart aperture. Only the subsequent period is
		// replaced by the trigger load.
		if (cgb_clock.double_speed && sq2_clock_enabled &&
			cgb_sq2_trigger_write_phase < 8 &&
			(cgb_sq2_trigger_write_phase & 3) == 3 && sq2_freq_counter == 1)
		{
			sq2_pwm_latch = square_duty_cycles[(audio_registers->nr2[1] >> 6) * 8 + sq2_phase];
			sq2_phase = (sq2_phase + 1) & 7;
		}
		cgb_sq2_trigger_write_phase = 0xff;
		cgb_sq2_alt_reload = false;
		cgb_sq2_reload = {};
	}
	sq2_freq_counter = 4 * (2048 - SQ2_FREQUENCY) + square_restart_offset(sq2_clock_enabled);
	sq2_clock_enabled = SQ2_DAC_POWER;
	sq2_env_volume = SQ2_ENV_VOLUME;
	sq2_env_counter = apu_counter3::complemented_load(SQ2_ENV_PERIOD);
	env2_latch = {};
	const bool sq2_length_enable =
		apu_restart_length(sq2_length_counter, uint8_t(64), SQ2_LENGTH_ENABLE);
	const bool sq2_dac_power = SQ2_DAC_POWER;
	SET_APU_STATUS_SQ2(sq2_dac_power && sq2_length_enable);
}

static void apu_restart_wave()
{
	wave_clock_pending = true;
	wave_counter_quiet = false;
	apu_restart_wave_ram();
	wave_clock.length_terminal_pending = false;
	const bool wave_length_enable =
		apu_restart_length(wave_length_counter, uint16_t(256), WAVE_LENGTH_ENABLE);

	wave_clock.fozu = WAVE_DAC_POWER && wave_length_enable;
	wave_clock.restart_pending = true;

	wave_position = 0;

	wave_freq_counter =
		2 * (2048 - WAVE_FREQUENCY);

}

static void apu_restart_noise()
{
	noise_env_volume = NOISE_ENV_VOLUME;
	noise_env_counter = apu_counter3::complemented_load(NOISE_ENV_PERIOD);
	env4_latch = {};
	const bool noise_length_enable =
		apu_restart_length(noise_length_counter, uint8_t(64), NOISE_LENGTH_ENABLE);
	const bool noise_dac_power = NOISE_DAC_POWER;
	SET_APU_STATUS_NOISE(noise_dac_power && noise_length_enable);
}

// PWM is sampled before the CH1 period-load aperture closes. A
// CPU frequency write within that aperture can change the acquired
// period without changing the already sampled PWM pin. A high-bank
// fall from 7 suppresses the intervening duty-position advance on
// the late CGB projection. Keep the two retained quantities separate.
// Called only after materializing the oscillator at the write phase.
static inline void apu_cgb_sq1_frequency_write(uint16_t next, bool high_write)
{
	if (!sq1_clock_enabled || !cgb_sq1_reload.period ||
		next == SQ1_FREQUENCY || sq1_freq_counter > cgb_sq1_reload.period)
		return;

	const unsigned age = cgb_sq1_reload.period - sq1_freq_counter;
	const bool high_bank_fall = high_write &&
		(SQ1_FREQUENCY >> 8) == 7 && (next >> 8) != 7;
	// The second double-speed aperture's high-bank fall only inhibits
	// the duty advance on D/E. The early revisions close that load
	// before this write; the first aperture is common to all revisions.
	const unsigned aperture = cgb_clock.double_speed &&
		(!high_bank_fall || hardware_cgb_late_square_reload()) ? 2 : 0;
	if (age > aperture)
		return;

	const unsigned period = 4 * (2048 - next);
	if (high_bank_fall)
		sq1_phase = (sq1_phase - 1) & 7;
	cgb_sq1_reload.period = uint16_t(period);
	sq1_freq_counter = uint16_t(period - age);
}

static void apu_write_control(unsigned ch, uint8_t value)
{
	uint8_t* const regs[] = { &audio_registers->nr1[4], &audio_registers->nr2[4],
		&audio_registers->nr3[4], &audio_registers->nr4[4] };
	if (ch == 0 && hardware_is_cgb() && !(value & 0x80))
		apu_cgb_sq1_frequency_write(uint16_t(((value & 7) << 8) |
			audio_registers->nr1[3]), true);
	if (ch == 0 && hardware_is_cgb())
	{
		if (cgb_clock.double_speed)
			cgb_sq1_trigger_bit10_fall = (value & 0x80) &&
				(*regs[ch] & 4) && !(value & 4);
		cgb_sq1_bank_step = false;
		cgb_sq1_terminal_hold = false;
		if (cgb_sq1_reload.period)
			cgb_sq1_pwm_suppressed = false;
		if ((value & 0x80) && APU_STATUS_SQ1 && sq1_clock_enabled &&
			hardware_cgb_late_square_reload())
		{
			cgb_sq1_terminal_hold = (value & 7) == 7 &&
				audio_registers->nr1[3] == 0xff &&
				SQ1_FREQUENCY != 0x7ff && cgb_sq1_pwm_suppressed;
			const bool just_loaded = cgb_sq1_reload.period &&
				sq1_freq_counter == cgb_sq1_reload.period;
			if (!(value & 4) && !just_loaded)
			{
				// Inverted live bank in 1 MHz units, excluding the
				// terminal count and the remaining restart delay.
				// Use the actually acquired period during startup,
				// not the possibly changed NR13/NR14 input registers.
				const int period = cgb_sq1_start_period;
				const int rest = !cgb_sq1_reload.period && period && sq1_freq_counter >= period
					? period - 6 : int(sq1_freq_counter) - 4;
				cgb_sq1_bank_step = !((rest / 4) & 0x400);
				cgb_sq1_bank_position = sq1_phase;
			}
		}
	}
	const bool length_enable_prev = (*regs[ch] & 0x40) != 0;
	*regs[ch] = value & 0x7f;
	// Early CGB parts can clock an unenabled length bank on an
	// NRx4 write even when the new length-enable bit is also clear.
	const bool early_cgb = hardware_cgb_early_length_write();
	const bool extra_clock = early_cgb && !(value & 0xc0);
	const bool wave_extra_clock = ch == 2 && extra_clock;
	if (!length_enable_prev && ((value & 0x40) || early_cgb) &&
		(extra_clock ? apu_cgb_extra_clock_low() : apu_length_clock_low()))
	{
		switch (ch)
		{
		case 0: apu_clock_sq1_length(); break;
		case 1: apu_clock_sq2_length(); break;
		case 2:
			apu_clock_wave_length(wave_extra_clock &&
				current_hardware_model == hardware_model::cgb_b);
			break;
		case 3: apu_clock_noise_length(); break;
		}
	}
	if (ch == 3 && hardware_is_cgb())
	{
		if (value & 0x80)
		{
			apu_restart_noise();
			cgb_noise_restart();
		}
		return;
	}
	if (ch == 0 && cgb_clock.double_speed)
	{
		cgb_sq1_trigger_write_phase = (value & 0x80) ? apu_phase : 0xff;
		cgb_sq1_alt_reload = (value & 0x80) && (apu_phase & 3) == 1 && sq1_clock_enabled;
	}
	if (ch == 1 && cgb_clock.double_speed)
	{
		cgb_sq2_trigger_write_phase = (value & 0x80) ? apu_phase : 0xff;
		cgb_sq2_alt_reload = (value & 0x80) && (apu_phase & 3) == 1 && sq2_clock_enabled;
	}
	const uint8_t mask = uint8_t(1u << ch);
	// The D7 latch is transparent during the CPU write and reset by start.
	apu_trigger_write.sample(mask, (value & 0x80) != 0);
}

template<bool Cgb>
static void apu_tick_trigger_latches()
{
	apu_phase = apu_counter3::next(apu_phase);
	// Rising APU_PHI at the end of T4. Only this stage is gated by HALT.
	if (!(apu_phase & 1))
	{
		if (!(apu_phase & 3) && cpu_data_clock_running())
		{
			apu_trigger_start = apu_trigger_write.take();
			apu_trigger_sr.set(apu_trigger_start);
		}
		else if constexpr (Cgb)
		{
			if (cgb_clock.double_speed && cpu_data_clock_running())
			{
				if (cgb_sq1_alt_reload && (apu_trigger_write.pending() & 1))
				{
					// The alternate aperture can capture a duty step
					// independently of FEKU: the late-CGB live-bank
					// request, or the early cross-domain pending edge.
					if ((cgb_sq1_bank_step && sq1_phase == cgb_sq1_bank_position) ||
						(apu_cgb_sq1_crossed_speed_domain() && sq1_freq_counter == 2))
						apu_cgb_sq1_bank_step();
					cgb_sq1_bank_step = false;
					// Otherwise the early reload only replaces the period.
					cgb_sq1_start_period = 4 * (2048 - SQ1_FREQUENCY);
					sq1_freq_counter = cgb_sq1_start_period +
						square_restart_offset(true) + (cgb_sq1_terminal_hold ? 4 : 0);
					if (cgb_sq1_reload.period)
						cgb_sq1_pwm_suppressed = false;
					cgb_sq1_reload = {};
					cgb_sq1_alt_reload = false;
				}
				// CH2 has the same alternate period-load aperture;
				// do not clock its duty counter or envelope here.
				if (cgb_sq2_alt_reload && (apu_trigger_write.pending() & 2))
				{
					sq2_freq_counter = 4 * (2048 - SQ2_FREQUENCY) +
						square_restart_offset(true);
					cgb_sq2_reload = {};
					cgb_sq2_alt_reload = false;
				}
				// The wave trigger receiver already supports either
				// local 2 MHz phase.
				if (apu_trigger_write.pending() & 4)
					apu_trigger_sr.set(apu_trigger_write.take(4));
			}
		}
		// No channel restart FF samples on an even phase. Preserve
		// the SR requests and restart levels until their own edge.
		return;
	}
	// GYTA and GARA share FABO; the FF samples the previous GARA.
	wave_clock.gyta = (apu_restart_high & 4) != 0;
	// No restart FF can change without a held level or an SR request.
	if (!apu_restart_high && !apu_trigger_sr.pending())
		return;
	// Local channel restart FFs sample independently of the CPU clock.
	uint8_t channel_edges = 4;
	if ((apu_phase & 3) == 1) channel_edges |= 3;
	if (apu_phase == 3) channel_edges |= 8;
	const uint8_t rising = apu_trigger_sr.take(channel_edges) & ~apu_restart_high;
	apu_restart_high = (apu_restart_high & ~channel_edges) | rising;
	if (rising & 1) apu_restart_sq1<Cgb>();
	if (rising & 2) apu_restart_sq2<Cgb>();
	if (rising & 4) apu_restart_wave();
	if (rising & 8) apu_restart_noise();
}

// CGB's DAC-disable handoff has two observed sample-retention
// apertures (SameBoy comparison). Before the period reload, the next
// CPU instruction address selects the byte; through CGB-C, an incoming
// fetch can instead retain the NR30 address's byte. Resolve that
// one SRAM data capture here, rather than retiming the oscillator.
static void apu_cgb_wave_dac_release()
{
	if (!APU_STATUS_WAVE || !wave_clock.frequency_enabled ||
		wave_clock.restart_pending)
		return;

	const bool reload_imminent =
		wave_freq_counter <= (cgb_clock.double_speed ? 1 : 2);
	const bool incoming_fetch = cgb_clock.double_speed
		? wave_fetch.data.pending() : wave_fetch.wordline.pending();

	uint8_t index;
	if (reload_imminent)
		index = uint8_t(cpu_registers.pc & 15);
	else if (current_hardware_model <= hardware_model::cgb_c && incoming_fetch)
		index = 0x0a;
	else
		return;

	wave_sram_dout.sample(wave_table[index]);
	wave_sample_latch = wave_sram_dout.level();
	// The handoff has resolved the open data capture. Do not let a
	// pending playback strobe overwrite it after the DAC is stopped.
	// The ordinary FOZU/DAVO ownership and restart stages stay intact.
	wave_fetch.wordline.clear();
	wave_fetch.data = {};
}

bool apu_plan_cpu_write(uint16_t addr, uint8_t value, cpu_bus_write_plan& plan)
{
	// NRx2, GEJO and GETU enable their transparent envelope/DAC/
	// polynomial latches from the end of T2, on the APU_WR aperture.
	if (addr == 0xFF12 || addr == 0xFF17 || addr == 0xFF1A ||
		addr == 0xFF21 || addr == 0xFF22)
	{
		plan = cpu_bus_write_plan::commit({ 2 }, value);
		return true;
	}

	// CENU opens during T3, as do the NRx4 trigger write latches.
	if (!(addr >= 0xFF30 && addr <= 0xFF3F) && addr != 0xFF10 && addr != 0xFF14 &&
		addr != 0xFF19 && addr != 0xFF1D && addr != 0xFF1E && addr != 0xFF23)
		return false;
	plan = cpu_bus_write_plan::commit({ 3 }, value);
	return true;
}

// On CGB the DAC power gate closes one dot after the bus aperture.
// A terminal period edge already in flight can advance the duty
// counter before the oscillator stops. Its PCM/mixer output is then
// suppressed until the next oscillator sample; the duty position is
// retained across the restart, unlike APU power-off.
static void apu_cgb_square_dac_stop(uint16_t& counter, uint8_t& phase,
	uint8_t& pwm, const uint8_t* regs, bool running, cgb_square_reload& reload)
{
	if (running && counter == 1)
		apu_advance_square_clock<true>(counter, phase, pwm, regs, 1, &reload);
	pwm = 0;
}

void apu_write(uint16_t addr, uint8_t value)
{
	apu_cgb_flush_quiet();
	apu_raw_quiet_samples = 0;
	apu_materialize_silent_noise();
	if (hardware_is_cgb())
		apu_flush_square_clocks<true>(apu_sample_clock);
	else
		apu_flush_square_clocks<false>(apu_sample_clock);
	apu_control_quiet.invalidate();
	// All CPU changes of mixer control pass through this aperture.
	// Invalidate conservatively; the next sample sees the final pins.
	mixer_cache.key = apu_mixer_cache::invalid_key;

	if (addr >= 0xFF30 && addr <= 0xFF3F)
	{
		if (APU_STATUS_WAVE)
		{
			// BYZA opens during T3, ahead of the AZUS data latch.
			// Charge the selected column before the next fetch captures it.
			// CGB writes can reach the newly selected word line before
			// the playback data/position latch closes.
			if (hardware_is_cgb())
				wave_table[wave_fetch.position >> 1] = value;
			else if (wave_fetch.data.pending())
				wave_table[wave_fetch.data.peek() >> 1] = value;
		}
		else
		{
			wave_table[addr - 0xFF30] = value;
			if (APU_POWER_STATUS)
			{
				wave_clock_pending = true;
				wave_counter_quiet = false;
				wave_cpu.write_index.sample(uint8_t(addr & 15));
			}
		}

		return;
	}

	if (!APU_POWER_STATUS && addr != 0xFF26)
	{
		// DMG length counters remain writable while powered off; CGB ignores writes.
		if (hardware_is_cgb()) return;
		if (addr == 0xFF11) sq1_length_counter = 64 - (value & 0x3F);
		if (addr == 0xFF16) sq2_length_counter = 64 - (value & 0x3F);
		if (addr == 0xFF1B) wave_length_counter = 256 - value;
		if (addr == 0xFF20) noise_length_counter = 64 - (value & 0x3F);
		return;
	}

	// Square 1
	if (addr == 0xFF10)
	{
		sweep_clock_pending = true;
		// DMG CENU opens NR10 while the bus is precharged high; the
		// held adder operands see a carry-in. The CGB model
		// instead retains the previous negate input during
		// the overflow aperture. A settled positive sum of $7FF does
		// not overflow solely because another positive write occurs.
		// Keep the DMG and the CGB shifter clock transitions intact.
		const bool carry_with_precharge = sweep_adder_sum(!hardware_is_cgb() || SQ1_SWEEP_NEGATE) > 0x7FF;
		apu_drive_sweep_shifter(7);
		audio_registers->nr1[0] = value;
		if (!SQ1_SWEEP_PERIOD)
			sweep_tick_latch = false;
		apu_drive_sweep_shifter(SQ1_SWEEP_SHIFT);
		if (!(value & 8) && carry_with_precharge)
			SET_APU_STATUS_SQ1(0);
	}
	else if (addr == 0xFF11)
	{
		audio_registers->nr1[1] = value;
		sq1_length_counter = 64 - (value & 0x3F);
	}
	else if (addr == 0xFF12)
	{
		apu_envelope_write(env1_latch, audio_registers->nr1[2], value,
			sq1_env_counter, sq1_env_volume, apu_restart_high & 1);

		if (!SQ1_DAC_POWER)
		{
			if (hardware_is_cgb())
				apu_cgb_square_dac_stop(sq1_freq_counter, sq1_phase,
					sq1_pwm_latch, audio_registers->nr1, sq1_clock_enabled, cgb_sq1_reload);
			sq1_clock_enabled = false;
			SET_APU_STATUS_SQ1(0);
		}
	}
	else if (addr == 0xFF13)
	{
		if (hardware_is_cgb())
			apu_cgb_sq1_frequency_write(uint16_t((SQ1_FREQUENCY & 0x700) | value), false);
		audio_registers->nr1[3] = value;
	}
	else if (addr == 0xFF17)
	{
		apu_envelope_write(env2_latch, audio_registers->nr2[2], value,
			sq2_env_counter, sq2_env_volume, apu_restart_high & 2);

		if (!SQ2_DAC_POWER)
		{
			if (hardware_is_cgb())
				apu_cgb_square_dac_stop(sq2_freq_counter, sq2_phase,
					sq2_pwm_latch, audio_registers->nr2, sq2_clock_enabled, cgb_sq2_reload);
			sq2_clock_enabled = false;
			SET_APU_STATUS_SQ2(0);
		}
	}
	else if (addr == 0xFF14)
	{
		apu_write_control(0, value);
	}
	// Square 2
	else if (addr == 0xFF15)
	{
		audio_registers->nr2[0] = value;
	}
	else if (addr == 0xFF16)
	{
		audio_registers->nr2[1] = value;
		sq2_length_counter = 64 - (value & 0x3F);
	}
	else if (addr == 0xFF18)
	{
		audio_registers->nr2[3] = value;
	}
	else if (addr == 0xFF19)
	{
		apu_write_control(1, value);
	}
	// Wave
	else if (addr == 0xFF1A)
	{
		audio_registers->nr3[0] = value;

		if (!WAVE_DAC_POWER)
		{
			if (hardware_is_cgb()) apu_cgb_wave_dac_release();
			apu_stop_wave_dac();
		}
	}
	else if (addr == 0xFF1B)
	{
		audio_registers->nr3[1] = value;
		wave_length_counter = 256 - (value & 0xFF);
		wave_clock.length_terminal_pending = false;
	}
	else if (addr == 0xFF1C)
	{
		audio_registers->nr3[2] = value;
	}
	else if (addr == 0xFF1D)
	{
		audio_registers->nr3[3] = value;
	}
	else if (addr == 0xFF1E)
	{
		apu_write_control(2, value);
	}
	// Noise
	else if (addr == 0xFF1F)
	{
		audio_registers->nr4[0] = value;
	}
	else if (addr == 0xFF20)
	{
		audio_registers->nr4[1] = value;
		noise_length_counter = 64 - (value & 0x3F);
	}
	else if (addr == 0xFF21)
	{
		const bool restart = (apu_restart_high & 8) != 0;
		// GOKO sees the precharged-high CPU bus before the data settles.
		if (!hardware_is_cgb()) apu_drive_noise_dac(true);
		apu_envelope_write(env4_latch, audio_registers->nr4[2], value,
			noise_env_counter, noise_env_volume, restart);
		if (!hardware_is_cgb()) apu_drive_noise_dac(NOISE_DAC_POWER);
		if (!NOISE_DAC_POWER)
			SET_APU_STATUS_NOISE(0);
		else if (restart && (!NOISE_LENGTH_ENABLE || noise_length_counter))
			SET_APU_STATUS_NOISE(1);
	}
	else if (addr == 0xFF22)
	{
		// GETU opens the NR43 latches while the CPU bus is still
		// precharged high. The disconnected tap can lower FEME
		// before the final clock selection becomes visible.
		if (hardware_is_cgb())
			cgb_noise_write_polynomial(value);
		else
		{
			apu_drive_noise_register(0xff);
			audio_registers->nr4[3] = value;
			apu_drive_noise_register(value);
		}
	}
	else if (addr == 0xFF23)
	{
		apu_write_control(3, value);
	}
	else if (addr == 0xFF24)
	{
		audio_registers->nr5[0] = value;
	}
	else if (addr == 0xFF25)
	{
		audio_registers->nr5[1] = value;
	}
	else if (addr == 0xFF26)
	{
		const bool prev_power_status = APU_POWER_STATUS;
		audio_registers->nr5[2] = (audio_registers->nr5[2] & 0x0F) | (value & 0x80);
		const bool new_power_status = APU_POWER_STATUS;
#if CORE_TIMING_DEBUG
		if (prev_power_status != new_power_status)
		{
			if (new_power_status)
				timing_debug.apu_enable_count++;
			else
				timing_debug.apu_disable_count++;
		}
#endif
		if (prev_power_status && !new_power_status)
		{
			apu_envelope_power_off(env1_latch, audio_registers->nr1[2],
				sq1_env_volume, sq1_env_counter, apu_restart_high & 1, 0);
			apu_envelope_power_off(env2_latch, audio_registers->nr2[2],
				sq2_env_volume, sq2_env_counter, apu_restart_high & 2, 1);
			apu_envelope_power_off(env4_latch, audio_registers->nr4[2],
				noise_env_volume, noise_env_counter, apu_restart_high & 8, 2);
			apu_reset_trigger_latches();
			if (hardware_is_cgb())
			{
				sq1_length_counter = sq2_length_counter = noise_length_counter = 0;
				wave_length_counter = 0;
			}
			sq1_phase = sq2_phase = 0;
			sq1_sweep_counter = 0;
			sq1_sweep_enabled = false;
			memset(audio_registers->nr1, 0, sizeof(audio_registers->nr1));
			memset(audio_registers->nr2, 0, sizeof(audio_registers->nr2));
			memset(audio_registers->nr3, 0, sizeof(audio_registers->nr3));
			memset(audio_registers->nr4, 0, sizeof(audio_registers->nr4));
			memset(audio_registers->nr5, 0, sizeof(audio_registers->nr5));
			wave_freq_counter = 0;
			wave_position = 0;
			wave_sample_latch = 0;
			wave_fetch = {};
			wave_cpu = {};
			wave_sram_dout.sample(0xff);
			wave_clock = {};
			// The prescaler TFFs have load inputs, but no APU reset;
			// reset the ripple, gate and storage, not those three bits.
			const uint8_t prescaler = noise_clock.prescaler;
			noise_clock = {};
			noise_clock.prescaler = prescaler;
			noise_prng = 0;
			cgb_noise_countdown = cgb_noise_reload_extra = cgb_noise_ripple = 0;
			cgb_noise_just_reloaded = false;

		}
		else if (!prev_power_status && new_power_status)
		{
			apu_reset_trigger_latches();
			audio_registers->nr5[2] = 0b10000000;
		}
	}
}


// RGBA8888 in native integer byte order, just like the LCD and PPU
// snapshots. The SDL thread converts to its renderer's opaque format.
static inline void apu_debug_pixel(debug_presentation_frame& frame,
	unsigned x, int y, uint32_t rgba)
{
	if (x < frame.width && y >= 0 && unsigned(y) < frame.height)
		std::memcpy(frame.pixels.data() + (size_t(y) * frame.width + x) * 4,
			&rgba, sizeof(rgba));
}

template<typename SampleY>
static void apu_debug_plot(debug_presentation_frame& frame, unsigned count,
	uint32_t color, SampleY sample_y)
{
	if (!count) return;
	int previous = sample_y(0);
	for (unsigned x = 0; x < frame.width; ++x)
	{
		const int y = sample_y(x * count / frame.width);
		for (int pos = std::min(previous, y); pos <= std::max(previous, y); ++pos)
			apu_debug_pixel(frame, x, pos, color);
		previous = y;
	}
}

static void render_debug_output_waves(debug_presentation_frame& frame, bool completed_pcm)
{
	constexpr int centers[] = {320, 468};
	constexpr uint32_t colors[] = {0x69ed81ff, 0xff7171ff};
	constexpr uint32_t axes[] = {0x327140ff, 0x7d3939ff};
	const unsigned pcm_end = completed_pcm ? apu_out_sample_index / 2 : 0;
	const unsigned first = std::min(pcm_end, apu_debug_pcm_start);
	for (unsigned channel = 0; channel < 2; ++channel)
	{
		for (unsigned x = 0; x < frame.width; ++x)
			apu_debug_pixel(frame, x, centers[channel], axes[channel]);
		apu_debug_plot(frame, pcm_end - first, colors[channel], [&](unsigned i) {
			const float pcm = apu_out_samples[(first + i) * 2 + channel];
			const float sample = std::isfinite(pcm) ? std::clamp(pcm, -1.f, 1.f) : 0.f;
			return centers[channel] + std::clamp(int(sample * 64.f), -64, 63);
		});
	}
	frame.set_color(105, 237, 129, 255);
	frame.text(8, 244, "Left - native filtered PCM");
	frame.set_color(255, 113, 113, 255);
	frame.text(8, 392, "Right - native filtered PCM");
}

static void render_debug_channel(debug_presentation_frame& frame,
	const uint8_t* samples, int baseline)
{
	apu_debug_plot(frame, raw_buffer_index, 0xc0c0c0ff, [&](unsigned i) {
		return baseline - int(samples[i]) * 2;
	});
}

static void render_channels_debug_info(debug_presentation_frame& frame)
{
	frame.set_color(255, 255, 255, 255);
	frame.text(8, 4, "SQ1 - Status: %s, %s, Sweep P: %s%i, S: %i, Duty: %i",
		APU_STATUS_SQ1 ? "1" : "0",
		!APU_ENABLE_SQ1_LEFT && !APU_ENABLE_SQ1_RIGHT ? "Disabled" :
		APU_ENABLE_SQ1_LEFT && APU_ENABLE_SQ1_RIGHT ? "Left+Right" :
		APU_ENABLE_SQ1_LEFT ? "Left" :
		APU_ENABLE_SQ1_RIGHT ? "Right" : "",
		SQ1_SWEEP_NEGATE ? "-" : "+",
		SQ1_SWEEP_PERIOD,
		SQ1_SWEEP_SHIFT,
		SQ1_DUTY);
	frame.text(
		8, 14,
		"Len: %u/%u %s, Env: %s%u Actual: %u P: %u C: %u",
		(unsigned)SQ1_LENGTH_LOAD,
		(unsigned)sq1_length_counter,
		SQ1_LENGTH_ENABLE ? "ON" : "OFF",
		SQ1_ENV_ADD ? "+" : "-",
		(unsigned)SQ1_ENV_VOLUME,
		(unsigned)sq1_env_volume,
		(unsigned)SQ1_ENV_PERIOD,
		(unsigned)(7 - sq1_env_counter)
	);
	frame.text(8, 64, "SQ2 - Status: %s, %s, Duty: %i",
		APU_STATUS_SQ2 ? "1" : "0",
		!APU_ENABLE_SQ2_LEFT && !APU_ENABLE_SQ2_RIGHT ? "Disabled" :
		APU_ENABLE_SQ2_LEFT && APU_ENABLE_SQ2_RIGHT ? "Left+Right" :
		APU_ENABLE_SQ2_LEFT ? "Left" :
		APU_ENABLE_SQ2_RIGHT ? "Right" : "",
		SQ2_DUTY);
	frame.text(
		8, 74,
		"Len: %u/%u %s, Env: %s%u Actual: %u P: %u C: %u",
		(unsigned)SQ2_LENGTH_LOAD,
		(unsigned)sq2_length_counter,
		SQ2_LENGTH_ENABLE ? "ON" : "OFF",
		SQ2_ENV_ADD ? "+" : "-",
		(unsigned)SQ2_ENV_VOLUME,
		(unsigned)sq2_env_volume,
		(unsigned)SQ2_ENV_PERIOD,
		(unsigned)(7 - sq2_env_counter)
	);
	frame.text(8, 124, "Wave - Status: %s, %s, DAC: %s",
		APU_STATUS_WAVE ? "1" : "0",
		!APU_ENABLE_WAVE_LEFT && !APU_ENABLE_WAVE_RIGHT ? "Disabled" :
		APU_ENABLE_WAVE_LEFT && APU_ENABLE_WAVE_RIGHT ? "Left+Right" :
		APU_ENABLE_WAVE_LEFT ? "Left" :
		APU_ENABLE_WAVE_RIGHT ? "Right" : "",
		WAVE_DAC_POWER ? "1" : "0");
	frame.text(8, 134, "Length Load: %i %s, Vol Code: %i, Freq: %i",
		WAVE_LENGTH_LOAD,
		WAVE_LENGTH_ENABLE ? "Enabled" : "Disabled",
		WAVE_VOLUME_CODE,
		WAVE_FREQUENCY);
	frame.text(8, 184, "Noise - Status: %s, %s, Divisor: %i, Width Mode: %i",
		APU_STATUS_NOISE ? "1" : "0",
		!APU_ENABLE_NOISE_LEFT && !APU_ENABLE_NOISE_RIGHT ? "Disabled" :
		APU_ENABLE_NOISE_LEFT && APU_ENABLE_NOISE_RIGHT ? "Left+Right" :
		APU_ENABLE_NOISE_LEFT ? "Left" :
		APU_ENABLE_NOISE_RIGHT ? "Right" : "",
		NOISE_DIVISOR_CODE,
		NOISE_WIDTH_MODE);
	frame.text(8, 194, "Length Load: %i %s, Env Vol: %s%i, Period: %i, Clk Shift: %i",
		NOISE_LENGTH_LOAD,
		NOISE_LENGTH_ENABLE ? "Enabled" : "Disabled",
		NOISE_ENV_ADD ? "+" : "-",
		NOISE_ENV_VOLUME,
		NOISE_ENV_PERIOD,
		NOISE_CLOCK_SHIFT);
}

static void apu_render_debug(bool completed_pcm)
{
	auto& mailbox = apu_debug_presentation();
	auto& frame = mailbox.write();
	frame.begin(APU_DEBUG_WIDTH, APU_DEBUG_HEIGHT, {32, 32, 32, 255}, true);
	render_debug_channel(frame, sq1_sample_buffer, 52);
	render_debug_channel(frame, sq2_sample_buffer, 112);
	render_debug_channel(frame, wave_sample_buffer, 172);
	render_debug_channel(frame, noise_sample_buffer, 232);
	render_channels_debug_info(frame);
	render_debug_output_waves(frame, completed_pcm);
	frame.set_color(220, 220, 220, 255);
	if (!completed_pcm)
		frame.text(8, 538, "Waiting for audio samples");
	else if (apu_debug_partial)
		frame.text(8, 538, "Partial capture");
	mailbox.publish();
}

void apu_debug_request(bool enabled)
{
	apu_debug_requested.store(enabled, std::memory_order_relaxed);
}

void apu_debug_set_channel_mutes(uint8_t mask)
{
	apu_debug_mutes_requested.store(mask & 0x0f, std::memory_order_relaxed);
}

uint8_t apu_debug_channel_mutes()
{
	return apu_debug_mutes_requested.load(std::memory_order_relaxed);
}

bool apu_debug_request_pending()
{
	return apu_debug_requested.load(std::memory_order_relaxed) != apu_debug_active ||
		apu_debug_channel_mutes() != apu_debug_mutes;
}

void apu_debug_clear_presentation()
{
	auto& mailbox = apu_debug_presentation();
	mailbox.write().begin(0, 0, {32, 32, 32, 255});
	mailbox.publish();
}

// The worker calls this at scheduler boundaries, including while paused.
// Materialize only elapsed CGB quiet dots before revoking raw-sample
// credit; never add a guest tick or reset a guest latch/mixer.
void apu_debug_sync_request(bool loaded)
{
	const bool next = apu_debug_requested.load(std::memory_order_relaxed);
	const uint8_t mutes = apu_debug_channel_mutes();
	const bool visibility_changed = next != apu_debug_active;
	if (!visibility_changed && mutes == apu_debug_mutes) return;
	if (loaded)
	{
		// Finish any elapsed quiet samples with the previous mixer mask.
		// The next raw sample sees the new mask in its mixer cache key.
		apu_cgb_flush_quiet();
		apu_raw_quiet_samples = 0;
	}
	apu_debug_mutes = mutes;
	if (!visibility_changed) return;
	apu_debug_active = next;
	raw_buffer_index = 0;
	apu_debug_pcm_start = 0;
	apu_debug_partial = false;
	if (next && loaded)
	{
		// Do not plot pre-activation PCM as though it had a matching
		// raw-channel history. The first audio block may be partial.
		apu_debug_pcm_start = apu_out_sample_index / 2 + unsigned(apu_out_accumulator != 0);
		apu_debug_partial = apu_out_sample_index || apu_out_accumulator || apu_sample_clock;
		apu_render_debug(false);
	}
	else
		apu_debug_clear_presentation();
}

void apu_debug_session_started()
{
	if (apu_debug_active)
		apu_render_debug(false);
}


static void state_fields(state_archive& ar, apu_envelope_latch& v) { ar(v.tick, v.stopped); }
static void state_fields(state_archive& ar, cgb_square_reload& v) { ar(v.period, v.pwm_rise); }
static void state_fields(state_archive& ar, wave_fetch_pipeline& v) { ar(v.position, v.access_index, v.wordline, v.data, v.data_latch, v.access_tail); }
static void state_fields(state_archive& ar, wave_cpu_port& v) { ar(v.read_index, v.write_index); }
static void state_fields(state_archive& ar, wave_clock_pipeline& v) { ar(v.fozu, v.gyta, v.gyra, v.frequency_enabled, v.restart_pending, v.length_terminal_pending); }
static void state_fields(state_archive& ar, apu_dac_state& v) { ar(v.last_level, v.decay_remaining); }

void apu_state(state_archive& ar)
{
	// Resolve already elapsed deferred hardware work before capture. This
	// does not execute a guest tick or advance any oscillator.
	if (ar.saving())
	{
		apu_cgb_flush_quiet();
		if (hardware_is_cgb()) apu_flush_square_clocks<true>(apu_sample_clock);
		else
		{
			apu_flush_square_clocks<false>(apu_sample_clock);
			apu_materialize_silent_noise();
			apu_materialize_noise_clock();
		}
		apu_flush_analog_run<false>();
	}
	ar.bounded(apu_sample_clock, uint8_t(3));
	ar.bounded(apu_phase, uint8_t(7));
	ar(apu_trigger_write, apu_trigger_start, apu_trigger_sr);
	ar(apu_restart_high, apu_div_latched, cgb_apu_div_sample_hold, apu_frame_ripple, env1_latch);
	ar(env2_latch, env4_latch, sweep_tick_latch, sweep_adder_a, sweep_adder_b);
	ar(sweep_shift_operand, sweep_shift_count, sweep_fare, sweep_fyte, sweep_previous_restart);
	ar(sweep_femu, sweep_byte, sweep_shift_clock, sweep_clock_pending, cgb_sweep_restart_release);
	ar(cgb_sq1_alt_reload, cgb_sq2_alt_reload, cgb_sq1_trigger_bit10_fall, cgb_sq1_cold_alt_aperture, cgb_sq1_start_double_speed);
	ar(cgb_sq1_bank_step, cgb_sq1_bank_position, cgb_sq1_pwm_suppressed, cgb_sq1_terminal_hold, cgb_sq1_start_period);
	ar(cgb_sq1_trigger_write_phase, cgb_sq2_trigger_write_phase, cgb_sq1_reload, cgb_sq2_reload);
	ar(sq1_clock_enabled);
	ar(sq2_clock_enabled, sq1_pwm_latch, sq2_pwm_latch, sq1_sample_latest, sq2_sample_latest);
	ar(wave_sample_latest, wave_sample_latch, wave_fetch, wave_cpu, wave_sram_dout);
	ar(wave_clock, noise_sample_latest);
	ar(sq1_freq_counter, sq1_length_counter);
	ar.bounded(sq1_phase, uint8_t(7));
	ar(sq1_env_volume, sq1_env_counter, sq1_sweep_counter, sq1_sweep_frequency, sq1_sweep_enabled);
	ar(sq2_freq_counter, sq2_length_counter);
	ar.bounded(sq2_phase, uint8_t(7));
	ar(sq2_env_volume, sq2_env_counter);
	ar(wave_freq_counter, wave_length_counter);
	ar.bounded(wave_position, uint8_t(31));
	ar(wave_table, noise_clock);
	ar(noise_length_counter, cgb_noise_countdown, cgb_noise_reload_extra, cgb_noise_ripple, cgb_noise_just_reloaded);
	ar(cgb_noise_reload_dot, noise_prng, noise_env_volume, noise_env_counter);
	ar(apu_dacs, hpf_capacitorL, hpf_capacitorR);
	if (ar.loading())
	{
		// The cold paths will reacquire these certificates as soon as
		// their ordinary hardware conditions allow. Never restore an
		// optimization's private coordinates or the host monitor mask.
		cgb_quiet_credit = 0;
		apu_raw_quiet_samples = 0;
		apu_control_quiet.invalidate();
		noise_silent_deferred = false;
		noise_silent_checkpoint = 0;
		noise_live_phases = 0xff;
		wave_counter_quiet = false;
		wave_clock_pending = true;
		mixer_cache = {};
		// Output-rate integration and PCM queues are host projections.
		// Keep the hardware sample phase and analog charge, start an
		// entirely fresh output epoch with checkpoints at this boundary.
		apu_out_sample_index = apu_out_accumulator = analog_run_start = 0;
		apu_mix_sumL = apu_mix_sumR = 0.0;
		prev_sampleL = prev_sampleR = 0.f;
		std::fill_n(apu_out_samples, APU_OUT_SAMPLES_PER_FRAME * 2, 0.f);
		square_clock_checkpoint = apu_sample_clock;
		square_clock_raw_checkpoint = 0;
		raw_buffer_index = 0;
		apu_debug_pcm_start = 0;
		apu_debug_partial = true;
	}
}

void apu_state_refresh_debug()
{
	if (apu_debug_active) apu_render_debug(false);
}
