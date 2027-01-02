#include "save_state.h"
#include "huc3.h"
#include "cartridge_infrared.h"
#include "hardware_model.h"
#include <array>
#include <algorithm>
#include <cstring>

namespace
{
	struct huc3_state
	{
		std::array<uint8_t, 256> io{};
		uint8_t rom_bank = 1, ram_bank = 0, mode = 0;
		uint8_t index = 0, send = 0x7F, response = 0, pending_command = 0;
		bool busy = false, finishing_tone = false;
		uint64_t tone_end = 0;
		uint64_t deadline = 0;
	} state;

	constexpr uint64_t ms_ticks(unsigned ms)
	{
		return uint64_t(ms) * huc3_master_frequency / 1000;
	}
	// The programmable area holds at most 112 packed bytes. The GBKiss.org
	// alarm pattern investigation describes a partial command set, but not
	// the exact tempo encoding. Use a nominal 300 ms quarter note; the
	// existing crystal/master-tick coordinate still owns all deadlines.
	constexpr unsigned max_pattern_bytes = (0x100 - 0x20) / 2;
	constexpr uint64_t sixteenth_ticks = ms_ticks(75);
	constexpr unsigned note_units[] = {1, 2, 3, 4, 6, 8, 12, 16};
	struct tone_note { uint16_t end = 0; uint8_t pitch = 0; }; // pitch 0 = rest; otherwise MIDI
	struct custom_tone
	{
		std::array<uint8_t, max_pattern_bytes> bytes{};
		std::array<tone_note, max_pattern_bytes> notes{};
		uint8_t size = 0, count = 0;
		uint64_t duration() const { return count ? notes[count - 1].end * sixteenth_ticks : 0; }
	};
	// Cartridge speaker, not the console APU. Keep a small history for
	// audio blocks that straddle a command or minute boundary. Snapshot
	// the decoded stream: later guest writes must not revoice old PCM.
	struct tone_event { uint64_t start = 0, end = 0; uint8_t selection = 0; custom_tone custom{}; };
	std::array<tone_event, 16> tone_events{};
	unsigned next_tone = 0;

	// Only accept the documented/hypothesized pattern subset with an
	// explicit terminator. Unknown commands or a truncated stream retain
	// the previous generic alert, rather than inventing instructions.
	bool decode_custom(custom_tone& out, unsigned available)
	{
		out.size = out.count = 0;
		if (available < 4 || available > max_pattern_bytes || out.bytes[0] != 0x40 ||
			(out.bytes[1] >> 4 != 0xC && out.bytes[1] >> 4 != 0xF) || out.bytes[2] >> 4 != 0xA)
			return false;
		unsigned transpose = out.bytes[2] & 15, units = 0;
		for (unsigned i = 3; i < available; ++i)
		{
			const unsigned op = out.bytes[i] >> 4, arg = out.bytes[i] & 15;
			if (op == 0xB && arg == 0 && out.count)
			{
				out.size = uint8_t(i + 1);
				return true;
			}
			if (op == 0xA) { transpose = arg; continue; }
			if (op < 8 || (op == 8 && arg < 8))
			{
				units += note_units[op == 8 ? arg : op];
				// Use the reported pitch anchor A7 + 1 = C4 (MIDI 60).
				// A2 (MIDI 45) is the corresponding zero offset.
				out.notes[out.count++] = {uint16_t(units), uint8_t(op == 8 ? 0 : 45 + 2 * transpose + arg)};
				continue;
			}
			break;
		}
		out.count = 0;
		return false;
	}

	bool read_custom(uint8_t selection, custom_tone& out)
	{
		// Nibble-addressed MCU memory; even and odd pointers are valid.
		// Do not guess firmware wrap behaviour at the end of RAM.
		const unsigned available = (0x100 - unsigned(selection)) / 2;
		for (unsigned i = 0; i < available; ++i)
		{
			const unsigned a = unsigned(selection) + 2 * i;
			out.bytes[i] = uint8_t(state.io[a] | (state.io[a + 1] << 4));
		}
		return decode_custom(out, available);
	}

	uint32_t pitch_millihz(uint8_t pitch)
	{
		// Equal-tempered approximation anchored to A2 = 110 Hz.
		constexpr uint32_t octave[] = {110000,116541,123471,130813,138591,146832,
			155563,164814,174614,184997,195998,207652};
		const unsigned offset = pitch - 45;
		return octave[offset % 12] << (offset / 12);
	}
	// Acoustic timing has not been measured. These are bounded generic
	// alert sounds, not reconstructed firmware tones or custom melodies.
	constexpr unsigned tone_duration(uint8_t selection)
	{
		if (selection >= 0x20) return 600;
		constexpr unsigned lengths[] = {900, 600, 1200, 480};
		return lengths[selection & 3] * (1 + ((selection >> 2) & 3));
	}

	// The HuC3 crystal and speaker are independent of the SGB1's
	// faster console oscillator. Keep the existing nominal periods in
	// canonical ticks, projecting only deadlines onto the shared guest
	// master coordinate. No oscillator state or scheduler is added.
	uint64_t guest_duration(uint64_t canonical)
	{
		const uint64_t rate = hardware_clock_hz(current_hardware_model);
		if (rate == standard_clock_hz) return canonical;
		// All callers use bounded tone durations. Round up to a completed
		// guest dot, the granularity at which the RTC services the MCU.
		return 2 * ((canonical * rate + huc3_master_frequency - 1) / huc3_master_frequency);
	}

	uint64_t tone_age(const tone_event& event, uint64_t at)
	{
		const uint64_t age = at - event.start;
		const uint64_t rate = hardware_clock_hz(current_hardware_model);
		if (rate == standard_clock_hz) return age;
		const uint64_t duration = event.custom.size ? event.custom.duration() : ms_ticks(tone_duration(event.selection));
		// A pre-correction SGB1 state stores the original nominal endpoint.
		// Finish that existing speaker event on its saved timeline; newly
		// triggered events use the correct physical time/pitch.
		if (event.end - event.start == duration) return age;
		return age / rate * standard_clock_hz + age % rate * standard_clock_hz / rate;
	}

	uint64_t command_deadline(uint64_t at)
	{
		const uint64_t rate = hardware_clock_hz(current_hardware_model);
		if (rate == standard_clock_hz)
			return at - at % huc3_crystal_period + huc3_crystal_period +
				huc3_command_service_ticks;
		constexpr uint64_t crystal_hz = huc3_master_frequency / huc3_crystal_period;
		const uint64_t dot = at / 2, within = dot % rate;
		// Find the next crystal edge and the same nominal four-period
		// service interval, without accumulating a rounded period or
		// multiplying the unbounded master timestamp by the clock rate.
		const uint64_t edge = within * crystal_hz / rate + 1 +
			huc3_command_service_ticks / huc3_crystal_period;
		return 2 * (dot - within + (edge * rate + crystal_hz - 1) / crystal_hz);
	}

	uint16_t get12(unsigned addr)
	{
		return uint16_t(state.io[addr] | (state.io[addr + 1] << 4) |
						(state.io[addr + 2] << 8));
	}
	void put12(unsigned addr, uint16_t value)
	{
		for (unsigned i = 0; i < 3; ++i)
			state.io[addr + i] = uint8_t((value >> (4 * i)) & 15);
	}
	void put8(unsigned addr, uint8_t value)
	{
		state.io[addr] = value & 15;
		state.io[addr + 1] = value >> 4;
	}

	uint8_t get8(unsigned addr)
	{
		return uint8_t(state.io[addr] | (state.io[addr + 1] << 4));
	}

	struct alarm_entry
	{
		unsigned addr;
		unsigned minute;
		unsigned day;
		unsigned period; // 0 for ordinary alarm; 1..7 days for repeat
		uint8_t selection;
		bool extended;
		bool terminator;
	};

	// The 0x8xx "extended" repeat takes another entry's worth of
	// memory. Its calendar rules are not sufficiently known to fire it.
	alarm_entry read_alarm(unsigned addr)
	{
		const unsigned m = get12(addr), d = get12(addr + 3);
		const uint8_t selection = get8(addr + 6);
		const bool extended = (d & 0xF00) == 0x800;
		return {addr, m & 0x7FF, d, (d & 0x800) ? ((d >> 8) & 7) : 0,
			selection, extended, (m & 0x800) && selection >= 0x10};
	}

	// Includes the terminal entry. A disabled entry cannot terminate.
	// Later cartridge tests confirmed that an unterminated list can fire.
	unsigned scan_alarms(std::array<alarm_entry, 28>& list, uint8_t& end)
	{
		unsigned count = 0;
		end = 7;
		for (unsigned a = 0x20; a < 0x100;)
		{
			auto entry = read_alarm(a);
			list[count++] = entry;
			const unsigned next = a + (entry.extended ? 16 : 8);
			if (entry.terminator && next <= 0x100)
			{
				end = uint8_t(next - 1);
				break;
			}
			a = next;
		}
		return count;
	}

	uint8_t alarm_end()
	{
		std::array<alarm_entry, 28> list;
		uint8_t end;
		scan_alarms(list, end);
		return end;
	}

	// Hardware measurements show that setting the RTC moves programmed
	// alarms by the same amount, preserving their remaining delay. Do this
	// only as part of the accepted MCU calendar write, not ordinary carries.
	void shift_alarms(const rtc_calendar& current, const rtc_calendar& write)
	{
		if (current.minutes >= 1440 || write.minutes >= 1440) return;
		const int delta = (int(write.days) - int(current.days)) * 1440 +
			int(write.minutes) - int(current.minutes);
		if (!delta) return;
		std::array<alarm_entry, 28> list;
		uint8_t end;
		const unsigned count = scan_alarms(list, end);
		// Without a terminator the boundary between alarms and arbitrary
		// programmable tone data is unknown. Do not rewrite that memory.
		if (end == 7) return;
		for (unsigned i = 0; i < count; ++i)
		{
			const auto& a = list[i];
			if (a.extended || a.selection < 0x10 || a.minute >= 1440) continue;
			const unsigned mask = a.period ? 0xFF : 0xFFF;
			const int cycle = int(mask + 1) * 1440;
			int shifted = (int(a.day & mask) * 1440 + int(a.minute) + delta) % cycle;
			if (shifted < 0) shifted += cycle;
			// The high day bit selects repeat/extended formats. A shifted
			// ordinary date outside its encoding must not become a repeat.
			if (!a.period && shifted / 1440 >= 0x800) continue;
			// Preserve list terminator and repeat flags; only move the time.
			put12(a.addr, uint16_t((get12(a.addr) & 0x800) | (shifted % 1440)));
			put12(a.addr + 3, uint16_t((a.day & ~mask) | (shifted / 1440)));
		}
	}

	void fire_alarm(unsigned addr, uint8_t end, uint64_t at, bool powered,
					bool manual)
	{
		std::memset(state.io.data(), 0, 7);
		put8(0x0E, end);
		const uint8_t selection = get8(addr + 6);
		if (selection < 0x10) return;

		if (selection >= 0x20)
		{
			// Preserve the observable four-nibble custom tone header,
			// including the historical bounded handling of short pointers.
			if (selection <= 0xFC)
				for (unsigned i = 0; i < 4; ++i)
					state.io[0x1A + i] = state.io[selection + i];
			else
				for (unsigned i = 0; i < 4; ++i) state.io[0x1A + i] = 0;
		}
		if (!powered) return; // reconstruct MCU state, never replay stale audio
		if (at < state.tone_end) return; // collision priority unmeasured
		// Both manual preview and automatic alarms already arrive here
		// from the shared RTC's command/alarm dispatcher. A decoded
		// pattern changes only the length and PCM of this speaker event.
		auto& event = tone_events[next_tone];
		event = {at, 0, selection};
		const bool decoded = selection >= 0x20 && read_custom(selection, event.custom);
		state.tone_end = at + guest_duration(decoded ? event.custom.duration() : ms_ticks(tone_duration(selection)));
		event.end = state.tone_end;
		next_tone = (next_tone + 1) % tone_events.size();
		if (manual)
		{
			// The second 6E remains busy throughout the tone, whereas
			// an automatic alarm leaves an idle semaphore ready.
			state.busy = state.finishing_tone = true;
			state.deadline = state.tone_end;
		}
		else if (state.busy && !state.finishing_tone && state.deadline >= at)
			state.deadline = command_deadline(state.tone_end);
	}

	// Minutes to the next matching entry, strictly after the old RTC
	// time. Repeating alarms compare only the low eight day bits.
	uint64_t alarm_distance(const alarm_entry& a, const rtc_calendar& current)
	{
		constexpr uint64_t never = UINT64_MAX;
		if (a.extended || a.selection < 0x10 || a.minute >= 1440)
			return never;
		const unsigned mask = a.period ? 0xFF : 0xFFF;
		const int day_delta = int((a.day - current.days) & mask);
		int delta = day_delta * 1440 + int(a.minute) - int(current.minutes);
		if (delta <= 0) delta += (int(mask) + 1) * 1440;
		return delta > 0 ? uint64_t(delta) : never;
	}

	uint8_t read_io(uint8_t addr, const rtc_calendar& current)
	{
		// Observed aliases to the live mailbox and address counter.
		if (addr == 0x08) return state.send & 15;
		if (addr == 0x09) return state.send >> 4;
		// Calendar cells are outputs of the RTC, never a live MCU mirror.
		if (addr >= 0x10 && addr <= 0x12)
			return uint8_t((current.minutes >> (4 * (addr - 0x10))) & 15);
		if (addr >= 0x13 && addr <= 0x15)
			return uint8_t((current.days >> (4 * (addr - 0x13))) & 15);
		if (addr == 0x1E) return state.index & 15;
		if (addr == 0x1F) return state.index >> 4;
		return state.io[addr];
	}

	void write_io(uint8_t addr, uint8_t value)
	{
		// 08-1F are MCU-owned, even after extended command 62.
		if (addr < 7 || addr >= 0x20) state.io[addr] = value & 15;
		else if (addr == 7) state.io[7] = uint8_t((state.io[7] & 2) | (value & 1));
	}

	bool execute(uint8_t command, uint64_t at, const rtc_calendar& current, rtc_calendar& write)
	{
		bool set_calendar = false;
		const uint8_t op = command >> 4;
		const uint8_t value = command & 15;
		const bool armed = (state.io[7] & 2) != 0;
		// The arm bit is visible to a read of register 7, then cleared by
		// completion of any command except the first extended E command.
		bool arm_after = false;
		switch (op)
		{
		case 0:
		case 1:
			state.response = read_io(state.index, current);
			if (op == 1) ++state.index;
			break;
		case 2:
		case 3:
			write_io(state.index, value);
			if (op == 3) ++state.index;
			break;
		case 4:
			state.index = uint8_t((state.index & 0xF0) | value);
			break;
		case 5:
			state.index = uint8_t((state.index & 0x0F) | (value << 4));
			break;
		case 6:
			switch (value)
			{
			case 0: // RTC to scratch; preserve 06/07.
				put12(0, current.minutes);
				put12(3, current.days);
				state.response = 1;
				break;
			case 1:
				// Later direct tests require 06=1 and 07 bit 0=0.
				if (state.io[6] == 1 && !(state.io[7] & 1))
				{
					write = {get12(0), get12(3)};
					shift_alarms(current, write);
					state.io[6] = 0;
					set_calendar = true;
				}
				state.response = 1;
				break;
			case 2: // startup status, does not alter memory write permission
				state.response = 1;
				break;
			case 0xE: // double command starts the manual preview slot
				if (armed)
				{
					fire_alarm(0x20, alarm_end(), at, true, true);
				}
				else arm_after = true;
				state.response = 1;
				break;
			default: break; // undocumented extended commands
			}
			break;
		default: break; // command 7: no response or memory change
		}
		state.io[7] = uint8_t((state.io[7] & 1) | (arm_after ? 2 : 0));
		return set_calendar;
	}


}

void huc3_reset()
{
	state = {};
	tone_events = {};
	next_tone = 0;
	state.io[0x0A] = 7;
}

uint8_t huc3_rom_bank() { return state.rom_bank; }
uint8_t huc3_ram_bank() { return state.ram_bank; }
uint8_t huc3_mode() { return state.mode; }

huc3_mapping_change huc3_write_control(uint16_t addr, uint8_t value)
{
	if (addr <= 0x1FFF)
	{
		value &= 15;
		if (state.mode == value) return huc3_mapping_change::none;
		state.mode = value;
		cartridge_ir_select(value == 0x0E);
		return huc3_mapping_change::external;
	}
	if (addr <= 0x3FFF)
	{
		value &= 0x7F;
		if (state.rom_bank == value) return huc3_mapping_change::none;
		state.rom_bank = value;
		return huc3_mapping_change::rom;
	}
	if (addr <= 0x5FFF)
	{
		value &= 15;
		if (state.ram_bank == value) return huc3_mapping_change::none;
		state.ram_bank = value;
		return huc3_mapping_change::external;
	}
	return huc3_mapping_change::none;
}

uint8_t huc3_read_register()
{
	// D7 is undriven. As for the existing cart decoder, use a nominal
	// pulled-high bit rather than inventing a new global open-bus circuit.
	switch (state.mode)
	{
	case 0xB: return uint8_t(0x80 | state.send);
	case 0xC: return uint8_t(0x80 | (state.send & 0x70) | state.response);
	case 0xD: return uint8_t(0x82 | (state.send & 0x7C) | (state.busy ? 0 : 1));
	case 0xE: return uint8_t(0x80 | (state.send & 0x70) |
					  (state.response & 0x0C) | (cartridge_ir_input() ? 1 : 0));
	default: return 0xFF;
	}
}

void huc3_write_register(uint8_t value)
{
	const uint64_t now = cartridge_clock_master_ticks();
	switch (state.mode)
	{
	case 0xB: state.send = value & 0x7F; break;
	case 0xD:
		if (!(value & 1) && !state.busy)
		{
			state.pending_command = state.send;
			// Phase-aligned nominal service time. Repeated semaphore
			// clears while busy do not queue or restart the transaction.
			state.deadline = command_deadline(std::max(now, state.tone_end));
			state.busy = true;
			state.finishing_tone = false;
		}
		break;
	case 0xE: cartridge_ir_write_led((value & 1) != 0); break;
	default: break;
	}
}

bool huc3_next_command_deadline(uint64_t& deadline)
{
	if (!state.busy) return false;
	deadline = state.deadline;
	return true;
}

bool huc3_service_command(uint64_t at, const rtc_calendar& current, rtc_calendar& write)
{
	// An automatic alarm can extend a pending deadline during advancement.
	if (!state.busy || state.deadline > at) return false;
	state.busy = false;
	if (state.finishing_tone)
	{
		state.finishing_tone = false;
		return false;
	}
	return execute(state.pending_command, at, current, write);
}

void huc3_cancel_pending_command()
{
	state.busy = state.finishing_tone = false;
	state.tone_end = 0;
	tone_events = {};
	next_tone = 0;
}

huc3_alarm_event huc3_next_alarm(bool powered, const rtc_calendar& current)
{
	std::array<alarm_entry, 28> list;
	uint8_t end;
	const unsigned count = scan_alarms(list, end);
	put8(0x0A, end);
	huc3_alarm_event nearest{UINT64_MAX, 0};
	if (powered && !(state.io[7] & 1)) return nearest;
	for (unsigned i = 0; i < count; ++i)
	{
		const uint64_t distance = alarm_distance(list[i], current);
		if (distance < nearest.minutes_until) nearest = {distance, uint8_t(list[i].addr)};
	}
	return nearest;
}

void huc3_trigger_alarm(uint8_t address, uint64_t at, bool powered, const rtc_calendar& current)
{
	std::array<alarm_entry, 28> list;
	uint8_t end;
	const unsigned count = scan_alarms(list, end);
	// For simultaneous matches, retain the previous lowest-address
	// priority and advance all matching repetitions.
	for (unsigned i = 0; i < count; ++i)
	{
		const auto& e = list[i];
		const unsigned mask = e.period ? 0xFF : 0xFFF;
		if (!e.extended && e.selection >= 0x10 && e.minute == current.minutes &&
			((e.day ^ current.days) & mask) == 0 && e.period)
			put12(e.addr + 3, uint16_t((e.day & 0xF00) | ((e.day + e.period) & 0xFF)));
	}
	fire_alarm(address, uint8_t(address + 7), at, powered, false);
}

rtc_calendar huc3_read_clock_latch()
{
	return {get12(0), get12(3)};
}

void huc3_write_clock_latch(const rtc_calendar& latch)
{
	put12(0, latch.minutes);
	put12(3, latch.days);
}

// Persist the actual RTC controller registers only. The alarm table is
// independent battery-backed RTC memory, not external cartridge SRAM.
// No readout aliases, MCU address/response, busy state, deadlines,
// cached scan result or duplicate time counters are saved.
void huc3_read_rtc_registers(uint8_t* data)
{
	data[0] = uint8_t(state.io[6] | ((state.io[7] & 1) << 4));
	data[1] = get8(0x0E); // latched last alarm result
	data[2] = get8(0x1A); // latched tone header, not a live tone
	data[3] = get8(0x1C);
	for (unsigned a = 0x20; a < 0x100; a += 2)
		data[4 + (a - 0x20) / 2] = get8(a);
}

bool huc3_write_rtc_registers(const uint8_t* data)
{
	if (!huc3_validate_rtc_registers(data)) return false;
	state.io[6] = data[0] & 15;
	state.io[7] = (data[0] >> 4) & 1;
	put8(0x0E, data[1]);
	put8(0x1A, data[2]);
	put8(0x1C, data[3]);
	for (unsigned a = 0x20; a < 0x100; a += 2)
		put8(a, data[4 + (a - 0x20) / 2]);

	// Reconstruct rather than save calculated state.
	put8(0x0A, alarm_end());
	state.index = 0;
	state.response = 0;
	state.send = 0x7F;
	huc3_cancel_pending_command();
	return true;
}

// Host PCM overlay. APU PCM, HPF/LPF state and digital channel taps are
// untouched. Only the cartridge path invokes this once per output block.
bool huc3_mix_audio(const float* pcm, float* mixed, unsigned frames, unsigned rate)
{
	if (!frames || !rate) return false;
	const uint64_t now = cartridge_clock_master_ticks();
	const uint64_t span = (uint64_t(frames) * huc3_master_frequency + rate - 1) / rate;
	bool intersects = false;
	for (const auto& event : tone_events)
		if (event.end > event.start && event.start < now && event.end > (now > span ? now - span : 0))
			intersects = true;
	if (!intersects) return false;
	for (unsigned i = 0; i < frames; ++i)
	{
		const uint64_t back = ((uint64_t(frames - i) * 2 - 1) * huc3_master_frequency) / (uint64_t(rate) * 2);
		float tone = 0;
		if (back <= now)
		{
			const uint64_t t = now - back;
			for (const auto& e : tone_events)
			{
				if (t < e.start || t >= e.end) continue;
				// PCM samples remain on the nominal guest-dot grid. Only
				// the cartridge speaker's physical phase uses canonical ticks.
				const uint64_t age = tone_age(e, t);
				unsigned phase;
				uint64_t edge;
				if (e.custom.size)
				{
					const auto begin = e.custom.notes.begin();
					const auto end = begin + e.custom.count;
					const auto note = std::upper_bound(begin, end, age / sixteenth_ticks,
						[](uint64_t unit, const tone_note& n) { return unit < n.end; });
					if (note == end || !note->pitch) break;
					const uint64_t within = age - (note == begin ? 0 : (note - 1)->end * sixteenth_ticks);
					edge = std::min(within, note->end * sixteenth_ticks - age);
					phase = unsigned(within * pitch_millihz(note->pitch) * 8 /
						(uint64_t(huc3_master_frequency) * 1000)) & 7;
				}
				else
				{
					// Preserve the original built-in and unknown-format
					// approximations, including their envelope/phase.
					const unsigned kind = e.selection >= 0x20 ? 1 : e.selection & 3;
					constexpr unsigned hz[] = {1100, 460, 1520, 820};
					constexpr unsigned cadence[] = {150, 300, 100, 240};
					if ((age / ms_ticks(cadence[kind])) & 1) break;
					phase = unsigned(age * hz[kind] * 8 / huc3_master_frequency) & 7;
					const uint64_t within = age % ms_ticks(cadence[kind]);
					edge = std::min(within, ms_ticks(cadence[kind]) - within);
				}
				// Same quantized cartridge-speaker output and host mixer.
				constexpr float wave[8] = {0, 0.5f, 1, 0.5f, 0, -0.5f, -1, -0.5f};
				const float envelope = float(std::min(edge, ms_ticks(3))) / float(ms_ticks(3));
				tone = wave[phase] * 0.12f * envelope;
				break;
			}
		}
		mixed[2*i] = std::clamp(pcm[2*i] + tone, -1.0f, 1.0f);
		mixed[2*i+1] = std::clamp(pcm[2*i+1] + tone, -1.0f, 1.0f);
	}
	return true;
}



// Obtain a scalar's wire value in all three archive modes, including
// the non-mutating validation pass. Only the local decoded value is used
// to decide whether the optional speaker snapshot is present.
namespace
{
	template<class T> T tone_wire(state_archive& ar, T& value)
	{
		T decoded{};
		ar.checked(value, [&](T v) { decoded = v; return true; });
		return decoded;
	}
}

void huc3_state_fields(state_archive& ar)
{
	ar(state.io, state.rom_bank, state.ram_bank, state.mode, state.index);
	ar(state.send, state.response, state.pending_command, state.busy, state.finishing_tone);
	const uint64_t tone_end = tone_wire(ar, state.tone_end);
	ar(state.deadline);
	// Retain the currently sounding transducer's phase/selection, not
	// the host PCM history ring. Earlier completed tones are not hardware.
	tone_event sounding{};
	bool active = false;
	if (ar.saving())
	{
		const auto now = cartridge_clock_master_ticks();
		for (const auto& event : tone_events)
			if (event.end == state.tone_end && event.end > now && event.end > event.start)
			{
				sounding = event;
				active = true;
				break;
			}
	}
	// UINT64_MAX cannot be the start of a valid active event (end > start).
	// Use it as a tag for the bounded extension, preserving old archives
	// and the exact inactive/built-in schema. Old readers reject the extra
	// payload rather than silently restore a different stream.
	constexpr uint64_t custom_tag = UINT64_MAX;
	uint64_t wire_start = sounding.custom.size ? custom_tag : sounding.start;
	const bool wire_active = tone_wire(ar, active);
	const uint64_t start_tag = tone_wire(ar, wire_start);
	const uint8_t selection = tone_wire(ar, sounding.selection);
	if (wire_active && start_tag == custom_tag)
	{
		const uint64_t start = tone_wire(ar, sounding.start);
		const unsigned size = tone_wire(ar, sounding.custom.size);
		ar.require(selection >= 0x20 && size >= 4 && size <= max_pattern_bytes &&
			unsigned(selection) + 2 * size <= 0x100 && start < tone_end);
		if (!ar.good()) return;
		for (unsigned i = 0; i < size; ++i)
			sounding.custom.bytes[i] = tone_wire(ar, sounding.custom.bytes[i]);
		ar.require(ar.good() && decode_custom(sounding.custom, size) &&
			sounding.custom.size == size &&
			(sounding.custom.duration() == tone_end - start ||
				guest_duration(sounding.custom.duration()) == tone_end - start));
	}
	else if (ar.loading()) sounding.start = start_tag;
	if (ar.loading() && ar.good())
	{
		tone_events = {};
		next_tone = 0;
		if (active)
		{
			sounding.end = state.tone_end;
			tone_events[next_tone++] = sounding;
		}
	}
}
