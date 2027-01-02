#include "save_state.h"
#include "cgb_clock.h"
#include "timing_debug.h"
#include <stdio.h>
#include "ppu.h"
#include "host_display.h"
#include "cart.h"
#include "cgb_boot.h"
#include "emulator_core.h"
#include "presentation.h"
#include "sgb.h"
#include "interrupts.h"
#include "memory_bus.h"
#include "debug_log.h"
#include "cpu.h"
#include "dma.h"
#include <stdarg.h>
#include <bit>
#include <algorithm>
#include <array>
#include <atomic>
#include "host_codegen.h"

extern uint16_t timer_internal_sysclk;
uint64_t ppu_total_clocks = 0;
uint8_t ppu_fetcher_sprite_alignment_clocks = 0;
static uint8_t ppu_fetcher_saved_bg_clock = 0;
static uint8_t ppu_fetcher_saved_bg_tile_no = 0;
static uint16_t ppu_fetcher_tile_map_row_address = 0x9800;
static uint8_t ppu_fetcher_bg_y = 0;

// Horizontal pixel-pipe counter and the address-setup observation.
// XEHO/SAVY/XODU/XYDO count CLKPIPE; TOCA clocks the upper nibble.
// The fine-scroll clock gate (ROXY) holds this counter while fine
// pixels are discarded. OBJ stalls and window restarts also hold it.
// Keep the address-phase H sample separate from the tile-data latch.
struct ppu_horizontal_address_phases
{
	uint8_t count = 0;
	uint8_t address_h = 0;
	bool fine_compare_leads_shifter = false;
	clock_pulse_latch terminal_decode_edge;
	// A held ROCO edge can be released at the CPU register-write
	// aperture rather than at the normal renderer step. Retain the
	// quantized H/renderer phase relationship until HRESET.
	bool write_aperture_edge = false;

	// XANO is not a full equality comparator. It observes H0/H1/H2/H5/H7.
	bool terminal_decode() const { return (count & 0xA7) == 0xA7; }


	void reset()
	{
		count = address_h = 0;
		terminal_decode_edge.clear();
		write_aperture_edge = false;
		fine_compare_leads_shifter = false;
	}
	void start_mode3(bool render_already_active)
	{
		reset();
		// XYMU can lead the software renderer's first fetch clock.
		// Preserve that phase relationship for RONE/PUXA sampling.
		fine_compare_leads_shifter = render_already_active;
	}
	void shift(bool write_aperture)
	{
		write_aperture_edge = (static_cast<unsigned>(write_aperture_edge) |
			static_cast<unsigned>(write_aperture)) != 0;
		const bool previous = terminal_decode();
		++count;
		terminal_decode_edge.sample(!previous && terminal_decode());
	}
	bool take_terminal_decode_edge()
	{
		return terminal_decode_edge.take();
	}
	void begin_map_read(bool preceding_edge)
	{
		// CGB ordinary BG address setup sees the preceding H edge.
		// HRESET/initial discard cannot underflow the column, and
		// OBJ alignment observes the held H count instead.
		address_h = count - (preceding_edge && count != 0);
	}

	uint8_t bg_column(uint8_t scx) const
	{
		// ATAD/BEHU/APYH carry into BABE..ACUL: eight-bit sum.
		return uint8_t(address_h + scx) >> 3;
	}
};
static ppu_horizontal_address_phases ppu_horizontal;
static uint8_t ppu_fetcher_saved_bg_tile_data[2] = {};
int16_t ppu_fetcher_last_sprite_x = -32768;
lcd_registers* ppu_lcd_registers = (lcd_registers*)(memory + 0xFF40);
static bool ppu_final_vblank_line = false;
// No visible scanlines have been drawn by GoodBoy in the inherited
// VBlank tail. Do not present an unrendered framebuffer at its end.
static bool ppu_post_boot_vblank_tail = false;

static bool ppu_fetcher_bg_tileset = false;

// These delays share the free-running LCD oscillator, not CLKPIPE.
enum class ppu_mode_event : uint8_t
{
	vclk_end,
	hreset_fall,
	nype_rise,
	mode3_release,
	cgb_mode0_irq,
	count
};

// DMG PPU interrupt-source circuitry (active-high representation).
// XYVO decodes the vertical ripple counter; POPU samples it on NYPE.
// RUTU/VCLK2 and WODU/TARU/TAPA are separate from STAT's mode readout.
struct ppu_dmg_mode_signals
{
	// At boot ROM handoff the vertical counter has wrapped, but
	// POPU still retains the previous VBlank state until NYPE.
	bool vbl = false;
	bool mode1 = true;
	bool vclk = false;
	bool stop_mode3 = true;
	bool oam_parsing = false;  // BESU
	bool mode3 = false;        // XYMU
	clock_delayed_events<ppu_mode_event> events;

	bool mode2_pin() const { return oam_parsing && !dma_ppu_owns_oam_bus(); } // ACYL/BOGE
	uint8_t read_mode() const
	{
		// SADU/XATY encoding, including overlapping physical pins.
		return uint8_t(mode1 || mode3) | (uint8_t(mode2_pin() || mode3) << 1);
	}
	bool mode0_pin() const { return stop_mode3 && !mode1; } // TARU
	bool oam_irq_pin() const { return vclk && !mode1; }     // TAPA
};
static ppu_dmg_mode_signals dmg_modes;

// OAM SRAM ownership handoffs. WOVU and WAHE precharge the bit
// lines and word-line drivers independently. A later selected word
// line observes the retained bits of the first. Resolve the sub-T
// overlap on existing bus/PPU phase events; ordinary byte accesses
// remain on the fast path.
struct ppu_oam_sram_row
{
	uint8_t bytes[8];
};

struct ppu_oam_sram_handoff
{
	clock_retained_latch<uint32_t> selected_rows{ 0 };
	clock_retained_latch<ppu_oam_sram_row> bit_lines{ ppu_oam_sram_row{} };
	clock_pulse_latch bit_lines_live;
	// Only actual read strobes (not debug peeks or IDU-only cycles)
	// arm these opposite ownership handoffs.
	clock_retained_latch<uint16_t> cpu_read_address{ 0xFFFF };
	clock_retained_latch<uint16_t> parser_release_address{ 0xFFFF };

	void select_row(unsigned row)
	{
		const uint32_t mask = uint32_t(1) << row;
		auto* cells = memory + OBJECT_ATTRIBUTE_ADDRESS + row * 8;
		if (!bit_lines_live.pending())
		{
			ppu_oam_sram_row bits;
			memcpy(bits.bytes, cells, sizeof(bits.bytes));
			bit_lines.sample(bits);
			bit_lines_live.sample();
		}
		else if (!(selected_rows.level() & mask))
		{
			const auto bits = bit_lines.level();
			memcpy(cells, bits.bytes, sizeof(bits.bytes));
		}
		selected_rows.sample(selected_rows.level() | mask);
	}

	// The CPU drives one column in every currently enabled word line.
	void write_byte(uint16_t addr, uint8_t value)
	{
		auto bits = bit_lines.level();
		bits.bytes[addr & 7] = value;
		bit_lines.sample(bits);
		// All enabled word lines receive the driven column. Normally
		// just the CPU row is selected; an overlapping decode can
		// leave another row selected until WAHE precharges it.
		const uint32_t rows = selected_rows.level();
		for (unsigned row = 0; row < 20; ++row)
			if (rows & (uint32_t(1) << row))
				memory[OBJECT_ATTRIBUTE_ADDRESS + row * 8 + (addr & 7)] = value;
	}

	void precharge_wordlines() { selected_rows.sample(0); }
	void precharge_bitlines() { bit_lines_live.clear(); }
};

// Samples of the raw PPU ownership pins, not STAT or renderer modes.
// Keep DMA's current ownership in the combinational decoder: retaining
// the DMA flag here would incorrectly extend its CPU bus-release window.
struct ppu_bus_clock_samples
{
	bool render_before_dot = false;
	bool scan_before_dot = false;
	bool scan_two_dots_ago = false;
	ppu_oam_sram_handoff sram;

	// OAM has a two-byte data latch shared by scanning, OBJ fetching
	// and CPU reads. Its render address mux retains the selected pair.
	uint8_t render_pair = 0x9E;
	// Mode 2 position inputs retain their last sampled values when
	// the DMA run pin disables the OAM read strobe. The tile input
	// shares the Y data path during an OBJ fetch.
	uint8_t obj_y_data = 0xFF;
	uint8_t obj_x_data = 0xFF;
	bool release_read_latched = false;
	uint8_t release_data[2] = { 0xFF, 0xFF };

	void sample(const ppu_dmg_mode_signals& pins)
	{
		release_read_latched = false;
		render_before_dot = pins.mode3;
		scan_two_dots_ago = scan_before_dot;
		scan_before_dot = pins.oam_parsing;
	}
};

struct ppu_clock_latches
{
	uint8_t sampled_mode = 0; // debug trace only
	ppu_bus_clock_samples bus;
	// Independently clocked STAT source inputs (active-high representation).
	bool lyc_source = true;
	uint8_t source_pins = 0;
	// Low two bits of the local oscillator at its reset-release edge.
	uint8_t hclk_reset_phase = 0;
	bool lyc_comparator = false;
	bool comparator_valid = false;
	// AROR opens the OBJ X-comparator path asynchronously. Retain the
	// preceding horizontal aperture until the next shifter evaluation.
	clock_pulse_latch obj_enable_rise;
};

static ppu_clock_latches ppu_clocks;
// CGB's comparator, CPU-visible ROPO flag and STAT IRQ input have
// independent apertures. The retained input owns its pending edge;
// a rising write and a falling write cannot have concurrent deadlines.
struct ppu_cgb_lyc_irq_latch
{
	static constexpr uint64_t write_delay_ticks = 10;
	static constexpr unsigned write_lookahead_dots = 5;
	static constexpr unsigned terminal_capture_dots = 1;

	bool source = false;
	bool target = false;
	bool captured_match = false;
	int16_t comparison = 0;
	uint64_t deadline = 0;
	bool pending_rise = false;

	bool retains_high() const { return deadline && !pending_rise; }
	bool awaits_rise() const { return deadline && pending_rise; }
	void cancel() { deadline = 0; pending_rise = false; }
	void schedule(uint64_t at, bool rise) { deadline = at; pending_rise = rise; }
	void reset(bool level, int16_t compare)
	{
		source = target = level;
		captured_match = false;
		comparison = compare;
		cancel();
	}
};
static ppu_cgb_lyc_irq_latch cgb_lyc_irq;

static inline bool ppu_lyc_irq_source()
{
	return hardware_is_cgb() ? cgb_lyc_irq.source : ppu_clocks.lyc_source;
}

// CGB's IRQ enable aperture precedes the visible STAT storage latch.
// The temporary enable bank is valid only between the two T4 events.
static bool cgb_stat_irq_aperture_active = false;
static bool cgb_stat_irq_boundary_pending = false;
static uint8_t cgb_stat_irq_aperture_enables = 0;
static inline uint8_t ppu_stat_irq_enable_pins()
{
	return cgb_stat_irq_aperture_active ? cgb_stat_irq_aperture_enables : ppu_lcd_registers->status;
}

static constexpr uint8_t lcd_hclk_mask = clock_ripple_counter<2>::mask;

// ppu_total_clocks advances only while the LCD oscillator is running.
// Retain the reset phase, not a second counter updated on every dot.
static inline uint8_t ppu_hclk_phase()
{
	return uint8_t(ppu_total_clocks & lcd_hclk_mask);
}
static constexpr bool clock_lyc_source = true;
uint8_t frame_pixels[LCD_PIXELS_WIDTH * LCD_PIXELS_HEIGHT];
// Retain the DMG shade buffer for diagnostics; physical CGB also emits RGB555.
uint16_t cgb_frame_pixels[LCD_PIXELS_WIDTH * LCD_PIXELS_HEIGHT];
struct cgb_palette_ram
{
	uint8_t bytes[64] = {};
	uint8_t index = 0;
	uint16_t color(unsigned palette_color) const
	{
		return uint16_t(bytes[palette_color * 2] | ((bytes[palette_color * 2 + 1] & 0x7F) << 8));
	}
	void initialize()
	{
		index = 0x80;
		// Deterministic white until guest palette setup. OBJ power-up RAM
		// is not guaranteed by hardware; this is not a measured boot dump.
		for (unsigned i = 0; i < 64; i += 2)
		{
			bytes[i] = 0xFF;
			bytes[i + 1] = 0x7F;
		}
	}
	void write(uint8_t value, bool blocked)
	{
		if (!blocked) bytes[index & 63] = value;
		if (index & 0x80) index = uint8_t(0x80 | ((index + 1) & 63));
	}
};
static cgb_palette_ram cgb_bg_palette, cgb_obj_palette;
// In compatibility mode the boot-selected palette RAM is locked. Cache
// the three four-color banks in mixer order (BGP, OBP0, OBP1).
static uint16_t cgb_compat_colors[16] = {};
static uint64_t cgb_palette_release_at = 0;

// The LCD oscillator's reset phase is established by LCDC enable,
// not subsequent KEY1 changes. The CGB double-speed CPU can sample
// the Mode 3 readout on the very dot that releases the render bus.
// When the LCD was started in double speed, retain the CPU-facing
// mode-3/VRAM gate across that coincident master edge. The renderer,
// OAM mux and HDMA request continue to observe their original pins.
// The Mode 0 IRQ source has its own preceding, one-dot handoff.
static bool cgb_lcd_started_double_speed = false;
static uint64_t cgb_render_cpu_hold_until = 0;
static bool cgb_mode0_irq_ready = false;
// CPU STAT readout and IRQ-source decodes are distinct from the
// raster counter, OAM parser and renderer. These phases are relative
// to the oscillator reset on LCDC enable, including across KEY1.
static bool cgb_mode2_irq_lead = false;
static uint8_t cgb_stat_line_tail = 0;
// CGB-D/E normal-speed compatibility-mode STAT.2 read driver.
// Capture the outgoing sampled coincidence before the vertical
// comparison input changes; the IRQ comparator is independent.
static bool cgb_compat_stat_coincidence_tail = false;

static inline bool cgb_late_compat_stat_read()
{
	return hardware_is_cgb() && current_hardware_model >= hardware_model::cgb_d &&
		!cgb_clock.native_mode && !cgb_clock.double_speed;
}
// A short-lived fine-comparator input, independent of SCX storage
// and of the tile-map address input. The first-line retention and
// double-speed write forwarding use the same local-clock aperture.
static uint8_t cgb_fine_scx_value = 0;
static uint64_t cgb_fine_scx_until = 0;

static inline bool cgb_render_cpu_hold()
{
	return cgb_clock.native_mode && cgb_clock.double_speed &&
		cgb_clock.master_ticks < cgb_render_cpu_hold_until &&
		(ppu_lcd_registers->control & 0x80);
}

static inline bool cgb_delays_mode0_irq()
{
	return cgb_lcd_started_double_speed && cgb_clock.double_speed;
}
static uint8_t cgb_opri = 0; // post-boot arbitration is locked to OAM index
static uint8_t cgb_bg_attributes = 0, cgb_saved_bg_attributes = 0;
uint8_t sprite_palette_0[4] = { 0, 1, 2, 3 };
uint8_t sprite_palette_1[4] = { 0, 1, 2, 3 };
uint8_t background_palette[4] = { 0, 1, 2, 3 };
uint16_t ppu_scanline_dot = 0;
// Zero means no certified steady-state interval. Bound the interval
// before any potentially relevant horizontal decode on either line kind.
static clock_quiet_interval<uint16_t> ppu_quiet_span;
// An interval certifies settled control signals, not necessarily
// idle data paths. Mode 2 still samples OAM; Mode 3 still clocks
// the active fetcher, shifter and both pixel latches. Do not infer
// parser ownership from the dot coordinate of a blanking interval.
enum class ppu_quiet_kind : uint8_t { scan, blank, drawing };
static ppu_quiet_kind ppu_quiet_type = ppu_quiet_kind::blank;
// A nested certificate in the actual CLKPIPE H coordinate. Its lifetime
// cannot outlive the outer settled-control interval (writes revoke that
// interval). The probe coordinate avoids retrying on held H clocks.
static clock_quiet_interval<uint16_t> ppu_bg_quiet_span;
static uint16_t ppu_bg_next_probe = 0;
uint8_t ppu_pixel_buffer[8] = { 0,0,0,0,0,0,0,0 };
bool ppu_first_frame_after_lcd_enable = false;
// Conservative X-match prefilter for the ten latched OAM entries.
// Keep a set bit even after an OBJ retires: duplicates, cancelled
// fetches and OAM-index priority are resolved by the original scan.
// The mask cannot introduce a match or hide an unretired candidate.
struct ppu_obj_x_mask
{
	uint64_t words[4] = {};

	void clear()
	{
		words[0] = words[1] = words[2] = words[3] = 0;
	}

	void add(uint8_t x)
	{
		words[x >> 6] |= uint64_t(1) << (x & 63);
	}

	bool contains(uint8_t x) const
	{
		return (words[x >> 6] >> (x & 63)) & 1;
	}

	// Find the next retained X equality from the parser's existing mask.
	// The mask is frozen during drawing, including retired OBJ entries.
	// No new scanline cache or per-dot maintenance is required.
	unsigned next_at_or_after(uint8_t x) const
	{
		unsigned word = x >> 6;
		uint64_t bits = words[word] & (~uint64_t(0) << (x & 63));
		while (!bits)
		{
			if (++word == 4)
				return 256;
			bits = words[word];
		}
		return word * 64 + unsigned(std::countr_zero(bits));
	}

	bool may_match(uint8_t h, bool late) const
	{
		return contains(h) || (late && h != 0 && contains(uint8_t(h - 1)));
	}
};

static ppu_obj_x_mask ppu_obj_x_candidates;
uint8_t ppu_oam_buffer_count = 0;
oam_buffer_data ppu_oam_buffer[10] = {
	{ 0, false }, { 0, false }, { 0, false }, { 0, false }, { 0, false },
	{ 0, false }, { 0, false }, { 0, false }, { 0, false }, { 0, false }
};
uint8_t ppu_fetcher_internal_clock = 0;
bool ppu_fetcher_sprite_active = false;
uint8_t ppu_oam_sprite_fetcher_index = 0;
uint8_t ppu_fetcher_tile_no = 0;
static uint8_t ppu_fetcher_sprite_flags = 0;
// The high-plane address survives a BG fetch suspended at phase five.
static clock_pulse_latch ppu_bg_high_address_held;
bool ppu_fetcher_window_pixels = false;
uint8_t ppu_fetcher_internal_x_pos = 0;
uint8_t ppu_fetcher_window_line_counter = 0xFF;
static bool ppu_window_start_pending = false;
// On CGB, window selection retains the previous BG row until the new
// fetch completes. Cancellation can resume shifting the retained row.
static bool cgb_window_refill = false;

// WY storage is immediately readable by the CPU, but the window
// comparator observes its prior value during the settling aperture.
// Express the delay in master ticks, independent of CPU speed.
static uint64_t cgb_wy_ready_at = 0;
static uint8_t cgb_wy_previous = 0;
static inline uint8_t cgb_wy_readout()
{
	return cgb_clock.master_ticks < cgb_wy_ready_at ? cgb_wy_previous : ppu_lcd_registers->wy;
}
// SCY storage and the video address adder observe different apertures.
// A pending CGB write leaves the previous value visible to VRAM address
// generation, without delaying CPU-visible register storage. Use the
// independent oscillator coordinate, not DIV or a PPU mode counter.
static uint64_t cgb_scy_ready_at = 0;
static uint8_t cgb_scy_previous = 0;
// SCX storage and the fine-scroll comparator keep their own apertures.
// The BG column adder sees SCX at the same settling aperture as SCY
// and LCDC map selection. In particular a CPU write between address
// setup and map capture need not affect the row already in flight.
static uint64_t cgb_scx_map_ready_at = 0;
static uint8_t cgb_scx_map_previous = 0;
static inline uint8_t ppu_scx_map_readout()
{
	return cgb_clock.master_ticks < cgb_scx_map_ready_at ? cgb_scx_map_previous : ppu_lcd_registers->scx;
}
// LCDC storage, the map-address mux and the tile-data mux have separate
// observation phases on CGB. Only the two fetch consumers use these
// retained values; the CPU, LCD power, window and OBJ logic see storage.
struct cgb_lcdc_fetch_select
{
	uint64_t ready_at = 0;
	uint8_t previous = 0;

	uint8_t readout() const
	{
		return cgb_clock.master_ticks < ready_at ? previous : ppu_lcd_registers->control;
	}

	void observe(uint8_t value, uint8_t mask, unsigned delay)
	{
		if (!((value ^ ppu_lcd_registers->control) & mask)) return;
		previous = readout();
		ready_at = cgb_clock.master_ticks + delay;
	}
};
static cgb_lcdc_fetch_select cgb_lcdc_map_select;
static cgb_lcdc_fetch_select cgb_lcdc_data_select;
// The CGB tile-data mux can expose a retained byte instead of VRAM
// during an LCDC.4 transition. It is not part of the FIFO payload:
// OBJ transfers can drive it while a BG row is suspended.
static uint8_t cgb_tile_data_bus = 0;
// Retain the selection transition present at high-plane address setup.
// A rising conflict can retain the previously driven data byte before
// OBJ takes the bus; a falling selection can settle during that hold.
struct cgb_bg_high_select_state
{
	uint64_t ready_at = 0;
	uint8_t residue = 0;
};
static cgb_bg_high_select_state cgb_bg_high_select;

// The sampled match is separate from the window-start fetch reset.
// PYCO -> NUNU -> PYNU/NOPA produces a pulse, not a combinational FIFO clear.
static clock_pulse_latch ppu_window_select_request;
// A delayed observation must use the previous comparison, not live WY.
static bool ppu_window_previous_match = false;
// NUNU is the second sampled WXY stage, distinct from the PYNU select.
static bool ppu_window_nunu_match = false;
// Independent window-select latch retained at the terminal horizontal count.
static bool ppu_window_terminal_latch = false;
// PYCO/NUNU retain the last horizontal match independently of PYNU.
static bool ppu_window_terminal_match = false;
// A selection restored before ATEJ asserts has not yet been counted
// through the WAZY falling-select clock at horizontal reset.
static bool ppu_window_reselected_before_hreset = false;
static bool ppu_window_blank_suppressed = false;
static clock_pulse_latch ppu_window_start_delay;
static uint8_t ppu_previous_wx = 0;
static bool ppu_wx_changed = false;
uint8_t ppu_fetcher_tile_data[2] = { 0,0 };
uint8_t ppu_pixel_fifo_cursor = 0;
pixel_fifo_data ppu_pixel_fifo[16] = {
	{ 0, false }, { 0, false }, { 0, false }, { 0, false },
	{ 0, false }, { 0, false }, { 0, false }, { 0, false },
	{ 0, false }, { 0, false }, { 0, false }, { 0, false },
	{ 0, false }, { 0, false }, { 0, false }, {	0, false },
};
// Independent OBJ storage, aligned with the BG FIFO cursor.
// A raw colour index of zero denotes a transparent OBJ pixel.
struct sprite_fifo_data
{
	uint8_t color;
	uint8_t palette; // DMG 0/1 or native CGB 0..7
	bool bg_priority;
	uint8_t sprite_x;
	uint8_t oam_id;
};

// Arbitration metadata (sprite X and OAM index) belongs to the OBJ FIFO,
// not the LCD output stages. Both stages carry the same compact signals;
// DMG enable pins and the debug source are sampled at the second stage.
// Physical CGB captures both mixer-enable pins at the shifter, including
// compatibility mode; later LCDC writes cannot change in-flight pixels.
struct ppu_output_latch_data
{
	uint16_t screen_index;
	// Explicit signal encoding, independent of host bitfield layout.
	// BG0/1, OBJ0/1, palette, priority, sampled BG/OBJ enables.
	uint8_t signals;
	// BG palette bits 0..2, BG priority bit 3, OBJ palette bits 4..6.
	// The byte was padding in the non-debug DMG latch.
	uint8_t attributes = 0;
};
static_assert(sizeof(ppu_output_latch_data) == 4, "LCD signal payload must fit in four bytes");

// A frame coordinate needs only 15 bits. Retain the ST/CP selection
// alongside it from the actual shifter coordinate, through both stages.
static constexpr uint16_t ppu_first_pixel_bit = 0x8000;
static_assert(LCD_PIXELS_WIDTH * LCD_PIXELS_HEIGHT <= ppu_first_pixel_bit,
	"LCD frame coordinate must fit below the ST flag");
static inline uint16_t ppu_output_screen_index(unsigned y, unsigned x)
{
	return uint16_t(y * LCD_PIXELS_WIDTH + x) |
		(x == 0 ? ppu_first_pixel_bit : 0);
}


static clock_data_latch<ppu_output_latch_data> ppu_output_latch;
// A horizontal edge coincident with an unselected WXY match remains
// provisional until the CPU write / window-select aperture has closed.
static clock_data_latch<bool> ppu_pending_window_shift;
static sprite_fifo_data ppu_sprite_fifo[16] = {};

uint8_t ppu_pixel_fifo_occupancy = 0;
bool ppu_fetcher_first_scanline_steps = false;

// CGB window selection can suspend an unfinished BG row before its
// replacement map capture. Retain the fetch phase, address latches and
// data together; the old pixel FIFO and live H counter are not copied.
// The snapshot is valid only while cgb_window_refill is active.
struct ppu_cgb_bg_fetch_state
{
	uint16_t map_row_address = 0;
	uint8_t phase = 0;
	uint8_t tile_number = 0;
	uint8_t tile_data[2] = {};
	uint8_t bg_y = 0;
	uint8_t column = 0;
	uint8_t address_h = 0;
	uint8_t attributes = 0;
	bool tileset = false;
	bool first_scanline_steps = false;
	bool high_address_held = false;
	cgb_bg_high_select_state high_select;

	void capture()
	{
		map_row_address = ppu_fetcher_tile_map_row_address;
		phase = ppu_fetcher_internal_clock;
		tile_number = ppu_fetcher_tile_no;
		tile_data[0] = ppu_fetcher_tile_data[0];
		tile_data[1] = ppu_fetcher_tile_data[1];
		bg_y = ppu_fetcher_bg_y;
		column = ppu_fetcher_internal_x_pos;
		address_h = ppu_horizontal.address_h;
		attributes = cgb_bg_attributes;
		tileset = ppu_fetcher_bg_tileset;
		first_scanline_steps = ppu_fetcher_first_scanline_steps;
		high_address_held = ppu_bg_high_address_held.pending();
		high_select = cgb_bg_high_select;
	}

	void restore() const
	{
		ppu_fetcher_tile_map_row_address = map_row_address;
		ppu_fetcher_internal_clock = phase;
		ppu_fetcher_tile_no = tile_number;
		ppu_fetcher_tile_data[0] = tile_data[0];
		ppu_fetcher_tile_data[1] = tile_data[1];
		ppu_fetcher_bg_y = bg_y;
		ppu_fetcher_internal_x_pos = column;
		ppu_horizontal.address_h = address_h;
		cgb_bg_attributes = attributes;
		ppu_fetcher_bg_tileset = tileset;
		ppu_fetcher_first_scanline_steps = first_scanline_steps;
		ppu_bg_high_address_held.sample(high_address_held);
		cgb_bg_high_select = high_select;
	}
};
static ppu_cgb_bg_fetch_state cgb_retained_bg_fetch;

int16_t ppu_shifter_pixel_x = -8;
// ROXY holds CLKPIPE high until the live SCX[2:0] comparison
// (RONE/PUXA/NYZE) releases it. RYKU/ROGA/RUBU count the
// fine-scroll pulses separately from the main horizontal counter.
static uint8_t ppu_fine_count = 0;
static bool ppu_scx_discard_pending = false;
bool ppu_window_y_triggered = false;
// SARY samples the WY comparator on HCLK; REJO retains its output.
static bool ppu_wy_sample = false;
// Horizontal comparison observes the pre-HCLK REJO output.
static bool ppu_wy_before_hclk = false;
// LY readout, coincidence comparison and its STAT interrupt source
// are independent during the final VBlank scanline.
static constexpr int16_t ppu_ly_compare_invalid = -1;
static int16_t ppu_ly_compare_input = 0;
// Host thread only; no palette selection is visible to the emulated PPU.
static host_display::palette_id host_dmg_palette = host_display::palette_id::original;
// The presentation consumer owns this slot until its next consume. A
// screenshot reads only a successfully uploaded frame, never a pending
// frame or the worker's mutable LCD buffer. These are host-only values.
static const lcd_presentation_frame* host_uploaded_lcd = nullptr;
static host_display::palette_id host_uploaded_palette = host_display::palette_id::original;

void ppu_host_set_dmg_palette(host_display::palette_id palette)
{
	host_dmg_palette = palette;
}

// The UI only requests a change; the worker owns the active mode.
static std::atomic<bool> ppu_debug_requested{false};
static bool ppu_debug_active = false;
static bool ppu_debug_partial_capture = true;

const SDL_Color ppu_gb_colors_grey[4] = {
	{ 200, 200, 200, 255 },
	{ 145, 145, 145, 255 },
	{ 82, 82, 82, 255 },
	{ 44, 44, 44, 255 },
};
const SDL_Color ppu_gb_colors_red[4] = {
	{ 200, 90, 90, 255 },
	{ 145, 80, 0, 255 },
	{ 82, 40, 0, 255 },
	{ 44, 0, 0, 255 },
};
const SDL_Color ppu_gb_colors_blue[4] = {
	{ 90, 90, 200, 255 },
	{ 0, 80, 145, 255 },
	{ 0, 40, 82, 255 },
	{ 0, 0, 44, 255 },
};
enum class ppu_debug_source : uint8_t
{
	unseen, bg, window, obj, blank
};

struct ppu_debug_pixel
{
	uint8_t shade;
	ppu_debug_source source;
	// The actual final CGB palette sample, independent of later palette
	// writes and the LCD framebuffer's clearing at publication.
	uint16_t rgb555;
};

// Track the source of each BG FIFO slot, independently of emulation.
static ppu_debug_source ppu_debug_fifo_sources[16] = {};
static ppu_debug_source ppu_debug_latch_source = ppu_debug_source::unseen;
static ppu_debug_source ppu_debug_palette_source = ppu_debug_source::unseen;
static ppu_debug_pixel ppu_debug_frame[LCD_PIXELS_WIDTH * LCD_PIXELS_HEIGHT] = {};
// Zero means unobserved, 1..4 correspond to internal modes 0..3.
static uint8_t ppu_debug_modes[154][456] = {};
// Independent STAT line history, including edges between dot samples.
static constexpr uint8_t PPU_DEBUG_STAT_OBSERVED = 0x01;
static constexpr uint8_t PPU_DEBUG_STAT_HIGH = 0x02;
static constexpr uint8_t PPU_DEBUG_STAT_RISE = 0x04;
static constexpr uint8_t PPU_DEBUG_STAT_FALL = 0x08;

static uint8_t ppu_debug_stat[154][456] = {};
static constexpr uint8_t PPU_DEBUG_SCROLL_OBSERVED = 0x01;
static constexpr uint8_t PPU_DEBUG_SCROLL_SCX = 0x02;
static constexpr uint8_t PPU_DEBUG_SCROLL_SCY = 0x04;

struct ppu_debug_scroll_sample
{
	uint8_t scx;
	uint8_t scy;
	uint8_t flags;
};

struct ppu_debug_scroll_write
{
	uint16_t dot;
	uint8_t line;
	uint8_t value;
};

// Register values and actual accepted writes, not fetcher latch values.
static ppu_debug_scroll_sample ppu_debug_scroll[154][456] = {};

static constexpr uint8_t PPU_DEBUG_RECENT_SCROLL_WRITES = 4;

static ppu_debug_scroll_write
ppu_debug_recent_scroll[2][PPU_DEBUG_RECENT_SCROLL_WRITES] = {};

static uint32_t ppu_debug_scroll_write_count[2] = {};

static void ppu_debug_clear_capture()
{
	memset(ppu_debug_frame, 0, sizeof(ppu_debug_frame));
	memset(ppu_debug_modes, 0, sizeof(ppu_debug_modes));
	memset(ppu_debug_stat, 0, sizeof(ppu_debug_stat));

	memset(ppu_debug_scroll, 0, sizeof(ppu_debug_scroll));
	memset(ppu_debug_recent_scroll, 0, sizeof(ppu_debug_recent_scroll));
	memset(ppu_debug_scroll_write_count, 0,
		sizeof(ppu_debug_scroll_write_count));

	memset(ppu_debug_fifo_sources, 0,
		sizeof(ppu_debug_fifo_sources));

	ppu_debug_latch_source = ppu_debug_palette_source = ppu_debug_source::unseen;
}

static uint8_t ppu_debug_physical_line(uint8_t mode)
{
	// LY is zero during most of physical line 153.
	return mode == LCDS_MODE_1_V_BLANK && ppu_final_vblank_line
		? 153 : ppu_lcd_registers->ly;
}

static void ppu_debug_capture_stat(bool previous, bool current)
{
	const uint8_t line = ppu_debug_physical_line(LCDS_PPU_MODE);

	if (line >= 154 || ppu_scanline_dot >= 456)
		return;

	uint8_t& sample = ppu_debug_stat[line][ppu_scanline_dot];

	// Retain both edges if multiple evaluations occur at the same dot.
	sample |= PPU_DEBUG_STAT_OBSERVED;

	if (current)
		sample |= PPU_DEBUG_STAT_HIGH;
	else
		sample &= ~PPU_DEBUG_STAT_HIGH;

	if (!previous && current)
		sample |= PPU_DEBUG_STAT_RISE;
	else if (previous && !current)
		sample |= PPU_DEBUG_STAT_FALL;
}

static void ppu_debug_capture_scroll(uint8_t line, uint8_t write_flags)
{
	if (line >= 154 || ppu_scanline_dot >= 456)
		return;

	ppu_debug_scroll_sample& sample =
		ppu_debug_scroll[line][ppu_scanline_dot];

	sample.scx = ppu_lcd_registers->scx;
	sample.scy = ppu_lcd_registers->scy;

	// Dot sampling must not erase a write already observed at this dot.
	sample.flags |= PPU_DEBUG_SCROLL_OBSERVED | write_flags;
}

static void ppu_debug_capture_dot(uint8_t mode)
{
	const uint8_t line = ppu_debug_physical_line(mode);

	if (line < 154 && ppu_scanline_dot < 456)
	{
		ppu_debug_modes[line][ppu_scanline_dot] = mode + 1;

		// Observe the actual latched signal; do not infer it from STAT/mode.
		ppu_debug_capture_stat(interrupt_stat_signal, interrupt_stat_signal);

		ppu_debug_capture_scroll(line, 0);
	}
}

void ppu_debug_capture_scroll_write(uint16_t addr)
{
	if (!ppu_debug_active || !LCDC_ENABLE_LCD ||
		(addr != 0xFF42 && addr != 0xFF43))
		return;

	const uint8_t line =
		ppu_debug_physical_line(LCDS_PPU_MODE);

	if (line >= 154 || ppu_scanline_dot >= 456)
		return;

	const bool scx = addr == 0xFF43;

	ppu_debug_capture_scroll(
		line,
		scx ? PPU_DEBUG_SCROLL_SCX : PPU_DEBUG_SCROLL_SCY
	);

	// Keep same-value writes too; they are real bus transactions.
	const uint8_t channel = scx ? 0 : 1;

	uint32_t& count = ppu_debug_scroll_write_count[channel];

	ppu_debug_recent_scroll
		[channel][count % PPU_DEBUG_RECENT_SCROLL_WRITES] = {
			ppu_scanline_dot,
			line,
			memory[addr]
	};

	++count;
}

void ppu_debug_request(bool enabled)
{
	ppu_debug_requested.store(enabled, std::memory_order_relaxed);
}

bool ppu_debug_request_pending()
{
	return ppu_debug_requested.load(std::memory_order_relaxed) != ppu_debug_active;
}

void ppu_debug_clear_presentation()
{
	auto& mailbox = ppu_debug_presentation();
	mailbox.write().begin(0, 0, {16, 16, 16, 255});
	mailbox.publish();
}

// The worker calls this between scheduler slices, never inside a fused
// span. Invalidate only host optimization certificates, not guest latches.
void ppu_debug_sync_request(bool loaded)
{
	const bool next = ppu_debug_requested.load(std::memory_order_relaxed);
	if (next == ppu_debug_active) return;
	ppu_debug_active = next;
	ppu_quiet_span.invalidate();
	ppu_bg_quiet_span.invalidate();
	if (next && loaded)
	{
		ppu_debug_clear_capture();
		ppu_debug_partial_capture = true;
		render_debug();
	}
	else
		ppu_debug_clear_presentation();
}

// Out-of-band VRAM/OAM edits invalidate only derived certificates.
// Retain the actual raster and its already sampled data.
void ppu_debug_memory_changed()
{
	ppu_quiet_span.invalidate();
	ppu_bg_quiet_span.invalidate();
	ppu_bg_next_probe = 0;
	if (ppu_debug_active) render_debug();
}

void ppu_debug_session_started()
{
	if (ppu_debug_active)
		render_debug();
}

void ppu_oam_search_tick();
void ppu_fetcher_tick();
void ppu_shifter_tick(bool write_aperture = false);
template<bool background_only> static void ppu_fetcher_tick_impl();
template<bool background_only> static void ppu_shifter_tick_impl(bool write_aperture);
static void ppu_try_arm_bg_quiet();
static inline void ppu_retire_shifter_edge(bool write_aperture);
static void ppu_close_window_shift()
{
	bool write_aperture;
	if (ppu_pending_window_shift.take(write_aperture))
		ppu_retire_shifter_edge(write_aperture);
}
void ppu_check_ly_compare();
void ppu_set_lcd_mode(uint8_t new_mode);
void ppu_fetcher_reset();
void extract_palette(uint16_t address, uint8_t* palette);
void ppu_check_stat_signal();
static void ppu_fetcher_try_cancel_obj(bool write_aperture = true);

// Temporary pixel-timing instrumentation. Set to 0 to compile it out.
#ifndef CORE_PPU_PIXEL_TRACE
#define CORE_PPU_PIXEL_TRACE 1
#endif

#if CORE_PPU_PIXEL_TRACE
// Frame zero is the first frame after boot/reset or LCD enable.
// Capture the second frame so the LCD's initial blank frame is excluded.
static constexpr uint32_t PPU_TRACE_FRAME = 1;
static uint32_t ppu_trace_frame = 0;
static uint8_t ppu_trace_previous_shade = 0xFF;

static bool ppu_trace_selected()
{
	if (ppu_trace_frame != PPU_TRACE_FRAME ||
		!LCDC_ENABLE_LCD ||
		ppu_final_vblank_line)
	{
		return false;
	}

	switch (ppu_lcd_registers->ly)
	{
	case 0:
	case 8:
	case 32:
	case 56:
	case 120:
		return true;
	default:
		return false;
	}
}

static void ppu_trace(const char* event, const char* details = nullptr, ...)
{
	if (!ppu_trace_selected())
		return;

	printf(
		"PPU %-12s F=%u CLK=%llu LY=%3u DOT=%3u "
		"M=%u PREV=%u X=%4d FIFO=%2u FETCH=%u TX=%u "
		"OBJ=%u PC=%04X IF=%02X IE=%02X SCX=%02X BGP=%02X",
		event,
		static_cast<unsigned>(ppu_trace_frame),
		static_cast<unsigned long long>(ppu_total_clocks),
		static_cast<unsigned>(ppu_lcd_registers->ly),
		static_cast<unsigned>(ppu_scanline_dot),
		static_cast<unsigned>(LCDS_PPU_MODE),
		static_cast<unsigned>(ppu_clocks.sampled_mode),
		static_cast<int>(ppu_shifter_pixel_x),
		static_cast<unsigned>(ppu_pixel_fifo_occupancy),
		static_cast<unsigned>(ppu_fetcher_internal_clock),
		static_cast<unsigned>(ppu_fetcher_internal_x_pos),
		static_cast<unsigned>(ppu_fetcher_sprite_active),
		static_cast<unsigned>(cpu_registers.pc),
		static_cast<unsigned>(memory[ADDR_IO_IF]),
		static_cast<unsigned>(memory[ADDR_IO_IE]),
		static_cast<unsigned>(ppu_lcd_registers->scx),
		static_cast<unsigned>(ppu_lcd_registers->bgp));

	if (details)
	{
		printf(" ");
		va_list args;
		va_start(args, details);
		vprintf(details, args);
		va_end(args);
	}

	printf("\n");
}
#else
#define ppu_trace(...) ((void)0)
#endif

// Optional entry point for tracing interrupt dispatch from interrupts.cpp.
// Does nothing when the trace is compiled out.
void ppu_trace_cpu_event(const char* event)
{
#if CORE_PPU_PIXEL_TRACE
	ppu_trace(event);
#else
	(void)event;
#endif
}


// The chip's palette banks feed combinational decode/mux gates
// (nelo, waly, mufa -> pero -> remy -> LD0, and LD1).
// Keep the LCD sampling phase separate from the CPU-visible register.
// A bounded, empirical palette-write transient is modeled below. The
// exact electrical LH5077 input aperture has not been reverse engineered.
static clock_data_latch<ppu_output_latch_data> lcd_palette_sample;
struct palette_transition { uint16_t addr; uint8_t bits; };
static clock_data_latch<palette_transition> lcd_palette_transition;
static palette_transition active_palette_transition = {};
// Per-bank write history is scoped to the current LCD line transfer.
// This models a history-dependent receiver aperture empirically, not a
// confirmed transistor-level property of the LH5077 column driver.
static clock_pulse_bank lcd_palette_line_writes;

// XYMO's LCDC.2 output feeds FUFO/GEJY and GOVU on the OBJ
// row/address path directly. Its receiving aperture can observe the
// transparent write before the other LCDC consumers on this dot.
static clock_retained_latch<bool> ppu_obj_size_pin;
// The CGB VRAM address receiver retains the old OBJ height through
// the second dot following an LCDC.2 transition. Both plane transfers
// observe this receiver independently (mixed tile rows are possible).
// Keep the direct pin for the Mode 2 comparator and the DMG fetcher.
// The normal-speed aperture is inferred from CGB-C/D hardware images;
// the earlier double-speed CPU write aperture is calibrated against
// Gambatte diagnostic ROMs. master_ticks are physical half-dot ticks.
static uint64_t cgb_obj_fetch_size_ready_at = 0;
static bool cgb_obj_fetch_size_previous = false;

static inline bool cgb_obj_fetch_size()
{
	return cgb_clock.master_ticks < cgb_obj_fetch_size_ready_at
		? cgb_obj_fetch_size_previous : ppu_obj_size_pin.level();
}
// CGB's OAM Y comparator accepts the large-height input from either
// observation in a two-dot entry. Represent only the outstanding
// falling-edge retention, leaving ordinary scans on the odd-dot path.
static constexpr uint8_t cgb_obj_scan_no_retention = 0xFF;
static uint8_t cgb_obj_scan_large_dot = cgb_obj_scan_no_retention;

// The OBJ transfer gate and LCD output mixer are distinct. On DMG
// AROR follows LCDC.1 at its local aperture. Physical CGB continues
// selecting and fetching sprites even when LCDC.1 masks their output.
static clock_retained_latch<bool> ppu_obj_fetch_pin;
static void ppu_sample_obj_pins(uint8_t value)
{
	const bool cgb = hardware_is_cgb();
	ppu_obj_fetch_pin.sample(cgb || (value & 0x02) != 0);
	const bool large = (value & 0x04) != 0;
	if (cgb && large != ppu_obj_size_pin.level())
	{
		cgb_obj_fetch_size_previous = cgb_obj_fetch_size();
		cgb_obj_fetch_size_ready_at = cgb_clock.master_ticks + (cgb_clock.double_speed ? 3 : 5);
	}
	ppu_obj_size_pin.sample(large);
}


// Combinational LCD colour/priority mux. Inputs are the eight retained
// pixel signals, the two live LCDC enable pins, and the ST/CP aperture.
// Each output encodes the bank (0=blank, 1=BG, 2/3=OBJ0/1) and colour.
// The palette bytes themselves remain live at the existing aperture.
struct ppu_priority_decode_table
{
	uint8_t entries[2048] = {};
	constexpr ppu_priority_decode_table()
	{
		for (unsigned key = 0; key < 2048; ++key)
		{
			const bool first = (key & 1024) != 0;
			const bool bg_enable = (key & 256) || (!first && (key & 64));
			const bool obj_enable = (key & (first ? 512 : 128)) != 0;
			const unsigned bg = bg_enable ? key & 3 : 0;
			const unsigned obj = (key >> 2) & 3;
			const bool use_obj = obj_enable && obj && (!(key & 32) || !bg);
			const unsigned bank = use_obj ? 2 + ((key >> 4) & 1) : unsigned(bg_enable);
			entries[key] = uint8_t((bank << 2) | (use_obj ? obj : bg));
		}
	}
};
static constexpr ppu_priority_decode_table ppu_priority_decode;
// CGB compatibility translates the masked BG colour (including zero)
// through BGP. Both LCDC mixer pins come from the pixel's shifter edge,
// not the DMG ST/CP observation or the current CPU register value.
struct cgb_compat_priority_table
{
	uint8_t entries[256] = {};
	constexpr cgb_compat_priority_table()
	{
		for (unsigned key = 0; key < 256; ++key)
		{
			const unsigned bg = (key & 0x40) ? key & 3 : 0;
			const unsigned obj = (key >> 2) & 3;
			const bool use_obj = (key & 0x80) && obj && (!(key & 0x20) || !bg);
			const unsigned bank = use_obj ? 2 + ((key >> 4) & 1) : 1;
			entries[key] = uint8_t((bank << 2) | (use_obj ? obj : bg));
		}
	}
};
static constexpr cgb_compat_priority_table cgb_compat_priority_decode;

// Decoded live palette banks, indexed directly by the priority mux result.
// Bank zero is the blank output. Refresh the other banks on reset/writes.
static uint8_t ppu_palette_shades[16] = {};
struct ppu_compat_shade { uint16_t rgb; uint8_t shade; };
static ppu_compat_shade ppu_compat_shades[16] = {};

static inline uint8_t ppu_pack_pixel_signals(uint8_t bg, uint8_t obj,
	bool palette, bool priority)
{
	return uint8_t((bg & 3) | ((obj & 3) << 2) | (unsigned(palette) << 4) |
		(unsigned(priority) << 5));
}

static inline void ppu_resolve_cgb_pixel(const ppu_output_latch_data& pixel)
{
	const unsigned screen = pixel.screen_index & (ppu_first_pixel_bit - 1);
	const unsigned bg = pixel.signals & 3;
	const unsigned obj = (pixel.signals >> 2) & 3;
	// Carry the native mixer inputs from the pixel's own shifter aperture.
	const bool bg_priority_enabled = (pixel.signals & 0x40) != 0;
	const bool obj_enabled = (pixel.signals & 0x80) != 0;
	// LCDC.0 is a master PRIORITY gate in native CGB, not a BG blanking gate.
	const bool bg_wins = bg_priority_enabled && bg &&
		((pixel.attributes & 8) || (pixel.signals & 0x20));
	const bool use_obj = obj_enabled && obj && !bg_wins;
	const unsigned select = use_obj ? ((pixel.attributes >> 4) & 7) * 4 + obj :
		(pixel.attributes & 7) * 4 + bg;
	cgb_frame_pixels[screen] = (use_obj ? cgb_obj_palette : cgb_bg_palette).color(select);
	// Keep a raw index for the legacy diagnostic buffer; RGB555 is authoritative.
	frame_pixels[screen] = uint8_t(use_obj ? obj : bg);
	if (ppu_debug_active) [[unlikely]]
	{
		ppu_debug_frame[screen] = {frame_pixels[screen],
			use_obj ? ppu_debug_source::obj : ppu_debug_palette_source,
			cgb_frame_pixels[screen]};
	}
}

template<bool quiet_palette, bool Compat = false>
static inline void ppu_resolve_palette_pixel(const ppu_output_latch_data& pixel)
{
	const uint16_t screen_index = pixel.screen_index & (ppu_first_pixel_bit - 1);
	uint8_t decoded;
	const bool cgb = Compat || hardware_is_cgb();
	if (cgb)
	{
		if (!Compat && cgb_clock.native_mode)
		{
			ppu_resolve_cgb_pixel(pixel);
			return;
		}
		decoded = cgb_compat_priority_decode.entries[pixel.signals];
	}
	else
	{
		// DMG's first ST sample observes live BG/OBJ pins; ordinary CP
		// samples retain the old BG enable on a falling write but
		// accept a live rising write. Retain the original DMG mux.
		const bool first_pixel = (pixel.screen_index & ppu_first_pixel_bit) != 0;
		const unsigned key = pixel.signals |
			(unsigned(ppu_lcd_registers->control & 3) << 8) |
			(unsigned(first_pixel) << 10);
		decoded = ppu_priority_decode.entries[key];
	}
#if !CORE_PPU_PIXEL_TRACE
	if constexpr (quiet_palette)
		if (cgb)
		{
			const auto entry = ppu_compat_shades[decoded];
			frame_pixels[screen_index] = entry.shade;
			cgb_frame_pixels[screen_index] = entry.rgb;
			return;
		}
#endif
	const unsigned bank = decoded >> 2;
	uint8_t shade;
	if constexpr (quiet_palette)
		shade = ppu_palette_shades[decoded];
	else
	{
		// Preserve the live register and transient selection on the cold path.
		const uint16_t addr = bank ? uint16_t(0xFF46 + bank) : 0;
		const uint8_t color = decoded & 3;
		// The first ST sample on DMG-CPU C observes the live BGP
		// value instead of the transient palette decode. The DMG-C
		// AGE hardware image distinguishes this from the DMG-B netlist.
		const uint8_t palette = addr == 0 ? 0 :
			(active_palette_transition.addr == addr &&
			 !(addr == 0xFF47 && current_hardware_model == hardware_model::dmg_c &&
			   (pixel.screen_index & ppu_first_pixel_bit)) ?
				active_palette_transition.bits : memory[addr]);
		shade = addr ? (palette >> (color * 2)) & 3 : 0;
	}
	frame_pixels[screen_index] = shade;
	if (cgb)
		cgb_frame_pixels[screen_index] = cgb_compat_colors[(bank << 2) | shade];
	if (ppu_debug_active) [[unlikely]]
	{
		const bool use_sprite = bank >= 2;
		const bool bg_enable = bank == 1 && (!hardware_is_cgb() || (pixel.signals & 0x40));
		ppu_debug_frame[screen_index] = {shade,
			use_sprite ? ppu_debug_source::obj :
				(bg_enable ? ppu_debug_palette_source : ppu_debug_source::blank),
			cgb ? cgb_frame_pixels[screen_index] : uint16_t(0)};
	}
#if CORE_PPU_PIXEL_TRACE
	const uint16_t addr = bank ? uint16_t(0xFF46 + bank) : 0;
	const uint8_t color = decoded & 3;
	const unsigned out_x = screen_index % LCD_PIXELS_WIDTH;
	const unsigned out_y = screen_index / LCD_PIXELS_WIDTH;
	if (out_x == 0 || out_x == LCD_PIXELS_WIDTH - 1 ||
		shade != ppu_trace_previous_shade)
		ppu_trace("PIXEL", "OUT_X=%u OUT_Y=%u SH=%u PAL=%04X COL=%u",
			out_x, out_y, static_cast<unsigned>(shade),
			static_cast<unsigned>(addr), static_cast<unsigned>(color));
	ppu_trace_previous_shade = shade;
#endif
}

template<bool quiet_palette = false, bool Compat = false>
static inline void ppu_sample_palette_output()
{
	ppu_output_latch_data pixel;
	if (lcd_palette_sample.take(pixel))
		ppu_resolve_palette_pixel<quiet_palette, Compat>(pixel);
}

template<bool Compat = false>
static void ppu_output_latch_tick()
{
	ppu_output_latch_data pixel;
	if (!ppu_output_latch.take(pixel))
		return;
	// Physical CGB already sampled these pins at the shifter.
	if (!Compat && !hardware_is_cgb())
		pixel.signals = uint8_t((pixel.signals & 0x3F) |
			((ppu_lcd_registers->control & 3) << 6));
	if (ppu_debug_active) [[unlikely]]
	{
		ppu_debug_palette_source = ppu_debug_latch_source;
	}
	lcd_palette_sample.capture(pixel);
}

static void ppu_init_boot_vram()
{
	// Both boot ROMs leave the doubled cartridge logo tiles in bank 0.
	memset(memory + 0x8000, 0, 0x2000);

	uint16_t dest = 0x8010;

	// Expand the cartridge header logo into 24 tiles.
	for (uint8_t source : cartridge_header->nintendo_logo)
	{
		// Each nibble represents four source pixels.
		for (uint8_t half = 0; half < 2; half++)
		{
			uint8_t expanded = 0;

			// Double each pixel horizontally.
			for (uint8_t bit = 0; bit < 4; bit++)
			{
				expanded <<= 2;

				if (source & 0x80)
					expanded |= 0x03;

				source <<= 1;
			}

			// Double each row vertically.
			// Only the low bitplane is populated.
			memory[dest++] = expanded;
			memory[dest++] = 0;
			memory[dest++] = expanded;
			memory[dest++] = 0;
		}
	}

	const bool dmg0_boot = current_hardware_model == hardware_model::dmg_0;
	// The launch firmware expands the same logo, but has no registered
	// trademark tile. Do not populate that tile or its tile-map entry.
	if (!dmg0_boot)
	{
		static constexpr uint8_t trademark[8] =
		{
			0x3C, 0x42, 0xB9, 0xA5,
			0xB9, 0xA5, 0x42, 0x3C
		};
		for (uint8_t row = 0; row < 8; row++)
		{
			memory[dest++] = trademark[row];
			memory[dest++] = 0;
		}
	}

	// Native CGB boot clears the tile map before cartridge handoff.
	if (hardware_is_cgb())
	{
		// CGB also leaves the original cartridge logo buffered in HRAM.
		memcpy(memory + 0xFF80, cartridge_header->nintendo_logo, 48);
		if (cgb_clock.native_mode ||
			!cgb_boot_profile_for(*cartridge_header).restore_logo_map()) return;
	}
	// Populate the background tile map.
	for (uint8_t column = 0; column < 12; column++)
	{
		memory[0x9904 + column] = 1 + column;
		memory[0x9924 + column] = 13 + column;
	}

	if (!dmg0_boot) memory[0x9910] = 0x19;
}

void ppu_init()
{
	ppu_quiet_span.invalidate();
	ppu_bg_high_address_held.clear();
	ppu_output_latch = {};
	ppu_pending_window_shift = {};
	lcd_palette_sample = {};
	lcd_palette_transition = {};
	active_palette_transition = {};
	lcd_palette_line_writes = {};
	memset(frame_pixels, 0,
		LCD_PIXELS_WIDTH * LCD_PIXELS_HEIGHT);

	memory_bus_init_vram();
	cgb_bg_palette.initialize();
	cgb_obj_palette.initialize();
	if (cgb_clock.native_mode)
	{
		// The native boot animation writes only OBJ palette byte 0
		// from cleared WRAM at D800. Model unwritten power-up bytes
		// as deterministic zero; CGB-C reads OBPI=C1, OBPD=00.
		memset(cgb_obj_palette.bytes, 0, sizeof(cgb_obj_palette.bytes));
		cgb_obj_palette.index = 0x81;
	}
	else if (hardware_is_cgb())
	{
		// The firmware installs the title/licensee-selected triplet from
		// the expanded WRAM table before locking palette data access.
		const uint8_t* selected = memory_bus_boot_compat_palettes();
		memcpy(cgb_obj_palette.bytes, selected, 16);
		memcpy(cgb_bg_palette.bytes, selected + 16, 8);
		cgb_bg_palette.index = 0x88;
		cgb_obj_palette.index = 0x90;
		for (unsigned shade = 0; shade < 4; ++shade)
		{
			cgb_compat_colors[4 + shade] = cgb_bg_palette.color(shade);
			cgb_compat_colors[8 + shade] = cgb_obj_palette.color(shade);
			cgb_compat_colors[12 + shade] = cgb_obj_palette.color(4 + shade);
		}
	}
	cgb_opri = 0;
	cgb_palette_release_at = 0;
	std::fill_n(cgb_frame_pixels, LCD_PIXELS_WIDTH * LCD_PIXELS_HEIGHT, uint16_t(0x7FFF));
	cgb_bg_attributes = cgb_saved_bg_attributes = 0;
	ppu_init_boot_vram();
}

void ppu_reset()
{
	ppu_quiet_span.invalidate();
	// A hardware reset seeds the local oscillator phase. LCDC transitions retain it.
	if (hardware_is_cgb()) ppu_total_clocks = 0;
	dmg_modes = {}; // post-boot physical VBlank, mode1 set
	const bool cgb_boot = hardware_is_cgb();
	const bool dmg0_boot = current_hardware_model == hardware_model::dmg_0;
	const bool boot_ly_zero = !cgb_boot && !dmg0_boot;
	cgb_lcd_started_double_speed = false; // boot finishes at normal speed
	cgb_render_cpu_hold_until = 0;
	cgb_mode0_irq_ready = false;
	cgb_mode2_irq_lead = false;
	cgb_stat_line_tail = 0;
	cgb_compat_stat_coincidence_tail = false;
	cgb_fine_scx_until = 0;
	dmg_modes.vbl = !boot_ly_zero; // DMG-0 and CGB have not reached LY wrap
	ppu_clocks.bus = {};
	ppu_clocks.obj_enable_rise.clear();
	cgb_stat_irq_aperture_active = false;
	cgb_stat_irq_boundary_pending = false;
	cgb_stat_irq_aperture_enables = 0;

	if (ppu_debug_active) [[unlikely]]
	{
		ppu_debug_clear_capture();
		ppu_debug_partial_capture = true;
	}
	ppu_output_latch = {};
	ppu_pending_window_shift = {};
	lcd_palette_sample = {};
	lcd_palette_transition = {};
	active_palette_transition = {};
	lcd_palette_line_writes = {};

#if CORE_PPU_PIXEL_TRACE
	ppu_trace_frame = 0;
	ppu_trace_previous_shade = 0xFF;
#endif


	// Later DMG firmware exits near the end of physical scanline 153.
	// LY has already wrapped to zero, but VBlank has not ended.
	// DMG-0 exits on line 145; CGB also exits before LY wraps.
	ppu_final_vblank_line = boot_ly_zero;
	ppu_post_boot_vblank_tail = true;

	ppu_lcd_registers->control = 0x91;
	ppu_sample_obj_pins(ppu_lcd_registers->control);
	cgb_obj_fetch_size_ready_at = 0;
	cgb_obj_fetch_size_previous = false;
	cgb_obj_scan_large_dot = cgb_obj_scan_no_retention;
	ppu_lcd_registers->status = boot_ly_zero ? 0x85 : 0x81;
	ppu_lcd_registers->ly = cgb_boot ? 144 : dmg0_boot ? 145 : 0;
	ppu_lcd_registers->lyc = 0;
	ppu_lcd_registers->oam_dma = cgb_boot ? 0x00 : 0xFF;
	ppu_lcd_registers->bgp = 0xFC;
	ppu_lcd_registers->obp0 = cgb_boot ? 0x00 : 0xFF;
	ppu_lcd_registers->obp1 = cgb_boot ? 0x00 : 0xFF;
	ppu_lcd_registers->wx = 0;
	ppu_lcd_registers->wy = 0;

	ppu_fetcher_last_sprite_x = -32768;
	// CGB-C post-boot raster: line 144, dot 164 (reference model
	// validated by display_startstate tests). Later DMG has 60 dots left
	// on physical line 153. Replaying the launch firmware in GoodBoy
	// and Gambatte places DMG-0 at line 145, dot 92 (24,844,328 T since
	// reset). Keep the standard VBlank circuitry and change its seed.
	ppu_scanline_dot = cgb_boot ? 164 : dmg0_boot ? 92 : 396;
	if (cgb_boot && !cgb_clock.native_mode)
	{
		// Post-VBlank palette selection and the logo comparison loop
		// also advance the raster. Keep the final poll's phase separate
		// from the title-dependent work done before LCD enable.
		const int vblank_dot =
			cgb_boot_profile_for(*cartridge_header).compatibility_vblank_dot();
		ppu_lcd_registers->ly = uint8_t(144 + vblank_dot / 456);
		ppu_scanline_dot = vblank_dot % 456;
	}
	ppu_clocks.sampled_mode = LCDS_MODE_1_V_BLANK;

	ppu_first_frame_after_lcd_enable = false;

	// LCDC starts with the window disabled.
	ppu_window_y_triggered = false;
	cgb_wy_ready_at = 0;
	cgb_wy_previous = 0;
	cgb_scy_ready_at = 0;
	cgb_scx_map_ready_at = 0;
	cgb_scy_previous = 0;
	cgb_lcdc_map_select = {};
	cgb_lcdc_data_select = {};
	cgb_tile_data_bus = 0;
	cgb_bg_high_select = {};
	ppu_wy_sample = false;
	ppu_wy_before_hclk = false;

	interrupt_drive_stat(false);
	ppu_clocks.source_pins = 0;
	ppu_ly_compare_input = ppu_lcd_registers->ly;
	ppu_clocks.lyc_source = boot_ly_zero;
	ppu_clocks.lyc_comparator = boot_ly_zero;
	cgb_lyc_irq.reset(boot_ly_zero, ppu_ly_compare_input);
	ppu_clocks.comparator_valid = true;
	ppu_clocks.hclk_reset_phase = ppu_hclk_phase();

	extract_palette(0xFF47, background_palette);
	extract_palette(0xFF48, sprite_palette_0);
	extract_palette(0xFF49, sprite_palette_1);

	ppu_oam_buffer_count = 0;
	ppu_obj_x_candidates.clear();

	ppu_fetcher_window_line_counter = 0xFF;
	ppu_window_select_request.clear();
	cgb_window_refill = false;
	ppu_window_previous_match = false;
	ppu_window_nunu_match = false;
	ppu_window_terminal_latch = false;
	ppu_window_terminal_match = false;
	ppu_window_reselected_before_hreset = false;
	ppu_fetcher_window_pixels = false;
}

void ppu_check_ly_compare()
{
	ppu_quiet_span.invalidate();
	if (!LCDC_ENABLE_LCD) return;

	const bool coincidence =
		ppu_ly_compare_input == ppu_lcd_registers->lyc;

	// An invalid comparison clears the visible flag but does not
	// discard the previous coincidence interrupt source.
	ppu_clocks.comparator_valid = ppu_ly_compare_input != ppu_ly_compare_invalid;
	ppu_clocks.lyc_comparator = coincidence;
	if (!clock_lyc_source && ppu_clocks.comparator_valid)
		ppu_clocks.lyc_source = coincidence;

	// STAT.2 is supplied by ropo, not the combinational comparator.
	ppu_check_stat_signal();
}

static void ppu_set_ly_compare_input(int16_t value)
{
	if (value != ppu_ly_compare_input && cgb_late_compat_stat_read())
		cgb_compat_stat_coincidence_tail = ppu_clocks.lyc_source;
	ppu_ly_compare_input = value;
	ppu_check_ly_compare();
}

static void ppu_begin_ly_compare()
{
	ppu_set_ly_compare_input(ppu_lcd_registers->ly);
}

// The two raster origins and their raw Mode 3 ownership decodes.
static constexpr unsigned ppu_startup_line_dots = 452;
static constexpr unsigned ppu_normal_line_dots = 456;
static constexpr unsigned ppu_startup_mode3_dot = 78;
static constexpr unsigned ppu_normal_mode3_dot = 80;
static unsigned ppu_mode_line_end();

static bool ppu_cgb_terminal_stat_aperture()
{
	// At normal speed on an LCD started in double speed, the CPU
	// mode readout can release on the penultimate pixel's aperture.
	// Do not release while OBJ/window work can still hold CLKPIPE.
	if (!dmg_modes.mode3 || ppu_shifter_pixel_x < int(LCD_PIXELS_WIDTH) - 2 ||
		ppu_fetcher_sprite_active || cgb_window_refill ||
		ppu_window_select_request.pending() ||
		(ppu_window_previous_match && LCDC_WINDOW_ENABLE))
		return false;
	if (ppu_obj_x_candidates.next_at_or_after(ppu_horizontal.count) <= LCD_PIXELS_WIDTH + 7)
		for (unsigned i = 0; i < ppu_oam_buffer_count; ++i)
			if (!ppu_oam_buffer[i].drawn && ppu_oam_buffer[i].x >= ppu_horizontal.count &&
				ppu_oam_buffer[i].x <= LCD_PIXELS_WIDTH + 7)
				return false;
	return true;
}

static uint8_t ppu_read_stat_driver()
{
	// On CGB-D/E, at normal speed the first line-0 CPU read aperture
	// still sees the preceding VBlank mode. The IRQ and OAM parser
	// use their existing raw mode edges.
	if (hardware_is_cgb() && current_hardware_model >= hardware_model::cgb_d &&
		!cgb_clock.double_speed && !cgb_lcd_started_double_speed &&
		LCDC_ENABLE_LCD && !ppu_first_frame_after_lcd_enable &&
		!ppu_final_vblank_line && ppu_lcd_registers->ly == 0 &&
		ppu_scanline_dot == 0)
		return (ppu_lcd_registers->status & 0xFC) | 0x81;

	if (cgb_lcd_started_double_speed && LCDC_ENABLE_LCD)
	{
		if (cgb_clock.double_speed)
		{
			// The T2-T4 precharge aperture can straddle the raster
			// boundary. The last line's mode/coincidence readout is
			// still driven through that aperture, independent of the
			// comparator used for IRQ generation and the OAM mux.
			const unsigned end = ppu_mode_line_end();
			const bool initial_line = end == ppu_startup_line_dots;
			if (ppu_scanline_dot == end - 1 ||
				(ppu_scanline_dot == 0 && !initial_line))
				return (ppu_lcd_registers->status & 0xF8) | 0x80 | cgb_stat_line_tail;
		}
		else if (ppu_cgb_terminal_stat_aperture())
			return (ppu_lcd_registers->status & 0xFC) | 0x80;
	}
	// The CPU's Mode 3 read driver leads the raw parser/render
	// ownership handoff by one dot on the normal-speed-started LCD
	// phase, and four dots after switching a DS-started LCD to NS.
	// An LCD started and still running in DS retains the raw edge.
	// This advances neither the IRQ sources nor the VRAM/OAM mux.
	if (hardware_is_cgb() && dmg_modes.oam_parsing &&
		(!cgb_lcd_started_double_speed || !cgb_clock.double_speed) &&
		ppu_scanline_dot < ppu_normal_mode3_dot &&
		ppu_scanline_dot >= ppu_normal_mode3_dot -
			(cgb_lcd_started_double_speed ? 4 : 1))
		return (ppu_lcd_registers->status & 0xFC) | 0x83;
	if (!dmg_modes.mode3 && cgb_render_cpu_hold())
		return (ppu_lcd_registers->status & 0xFC) | 0x83;
	return (ppu_lcd_registers->status & 0xFC) | dmg_modes.read_mode() | 0x80;
}

uint8_t ppu_read_stat()
{
	uint8_t value = ppu_read_stat_driver();
	// In the late CGB compatibility-mode read aperture, a previous
	// high coincidence survives the first dot of the following line,
	// or the first sampled dot of final-VBlank's 153->0 comparison.
	// The following read sees the new flag; IRQ timing, raster and
	// the CGB native-mode and early-model drivers remain unchanged.
	if (cgb_late_compat_stat_read() && LCDC_ENABLE_LCD &&
		cgb_compat_stat_coincidence_tail &&
		((!ppu_final_vblank_line && ppu_lcd_registers->ly != 0 && ppu_scanline_dot == 0) ||
		 (ppu_final_vblank_line && ppu_scanline_dot == 8)))
		value |= 4;
	return value;
}

struct ppu_bus_gates
{
	bool vram_read;
	bool vram_write;
	bool oam_read;
	bool oam_write;
};

// DMG XEDU: the renderer owns the VRAM address bus during XYMU.
// ASAM/AJUJ: CPU OAM addresses/data are isolated while parsing,
// rendering, or DMA owns OAM. The DMA source-bus conflict itself is
// handled by memory_bus before these PPU gates are queried.
//
// A CPU write succeeds if its strobe overlaps an available bus
// interval (including the brief BESU -> XYMU handoff), not merely
// if the bus is free at the final read observation. Project that
// aperture onto existing integer T boundaries using local pin history.
// HRESET starts BESU one dot ahead of the renderer's scanline origin,
// so the OAM parsing write aperture reaches back two samples.
static inline ppu_bus_gates ppu_decode_bus_gates()
{
	if (!LCDC_ENABLE_LCD)
		return {};

	const bool render_owner = dmg_modes.mode3;
	const bool scan_owner = dmg_modes.mode2_pin();
	const bool vram_write_block = render_owner && ppu_clocks.bus.render_before_dot;
	const bool oam_scan_write_block = dmg_modes.oam_parsing &&
		ppu_clocks.bus.scan_two_dots_ago;
	ppu_bus_gates gates{
		render_owner,
		vram_write_block,
		scan_owner || render_owner || dma_active,
		oam_scan_write_block || vram_write_block
	};

	// CGB OAM CPU strobes are independent of the DMG SRAM handoff.
	// On the first local parser dot the read driver still sees the
	// CPU-selected byte. The write strobe is inhibited on that dot
	// at double speed, and on the next dot at normal speed.
	// At the ordinary mode 2 -> 3 handoff, the render owner keeps
	// OAM writes inhibited, even though the VRAM write gate is open.
	if (hardware_is_cgb())
	{
		if (dmg_modes.oam_parsing)
		{
			gates.oam_read = (scan_owner && ppu_clocks.bus.scan_before_dot) ||
				render_owner || dma_active;
			gates.oam_write = (cgb_clock.double_speed || ppu_clocks.bus.scan_before_dot) ||
				vram_write_block;
		}
		if (render_owner && ppu_clocks.bus.scan_before_dot)
			gates.oam_write = true;

		// With a double-speed-started LCD, early CGB revisions enable OAM
		// read driver through the first line-boundary sample. Writes
		// remain isolated independently. Later revisions close it
		// before that sample.
		if (cgb_clock.double_speed && cgb_lcd_started_double_speed &&
			current_hardware_model <= hardware_model::cgb_c &&
			dmg_modes.oam_parsing && ppu_scanline_dot == 0)
			gates.oam_read = render_owner || dma_active;

		// The CPU's OAM strobes observe the retained Mode 3 aperture
		// even after the renderer has released its raw ownership.
		// On D/E the read driver also retains the normal-speed release
		// dot, independently of the already available write driver.
		if (cgb_render_cpu_hold())
			gates.oam_read = gates.oam_write = true;
		else if (!cgb_clock.double_speed &&
			current_hardware_model >= hardware_model::cgb_d &&
			ppu_clocks.bus.release_read_latched)
			gates.oam_read = true;
	}

	// At normal CGB speed the VRAM write strobe spans the renderer's
	// ownership handoff. The final CPU bus commit can occur two dots
	// into raw Mode 3 while the earlier write aperture was still open.
	// Do not carry this allowance into the independent OAM write gate.
	if (hardware_is_cgb() && !cgb_clock.double_speed && render_owner)
	{
		const bool startup = ppu_first_frame_after_lcd_enable &&
			ppu_lcd_registers->ly == 0 && !ppu_final_vblank_line;
		const unsigned rise = startup ? ppu_startup_mode3_dot : ppu_normal_mode3_dot;
		if (ppu_scanline_dot <= rise + 2)
			gates.vram_write = false;
	}

	// The first line has no OAM scan, but its CPU read and write
	// strobes close at different phases. A coincident read still sees
	// the old OAM driver while a write is already inhibited.
	// DMA ownership still wins.
	if (ppu_first_frame_after_lcd_enable && ppu_lcd_registers->ly == 0 &&
		!ppu_final_vblank_line && hardware_is_cgb())
	{
		if (cgb_clock.double_speed && ppu_scanline_dot == ppu_startup_mode3_dot)
		{
			gates.oam_read = dma_active;
			gates.oam_write = true;
		}
	}
	return gates;
}

bool ppu_vram_read_blocked()
{
	return ppu_decode_bus_gates().vram_read || cgb_render_cpu_hold();
}
bool ppu_vram_write_blocked()
{
	return ppu_decode_bus_gates().vram_write || cgb_render_cpu_hold();
}

// The palette port has a distinct sampling aperture from VRAM. It
// remains accessible during the initial render dots and retains the
// block for a short interval after XYMU releases. The index latch is
// independent, including auto-increment on a blocked data write.
static inline bool ppu_cgb_palette_blocked()
{
	if (!LCDC_ENABLE_LCD) return false;
	if (dmg_modes.mode3)
		return ppu_scanline_dot >= (cgb_clock.double_speed ? 82 : 84);
	return cgb_clock.master_ticks < cgb_palette_release_at;
}
static inline void ppu_cgb_render_release(bool falling)
{
	if (cgb_clock.native_mode)
	{
		cgb_palette_release_at = cgb_clock.master_ticks +
			(cgb_clock.double_speed ? 4 : 8);
		// The shortened startup line may notify palette release again
		// at final pixel retirement. Do not retrigger a closed CPU gate.
		if (falling && cgb_clock.double_speed && cgb_lcd_started_double_speed)
			cgb_render_cpu_hold_until = cgb_clock.master_ticks + 1;
	}
}
uint8_t ppu_read_cgb_color_register(uint16_t addr)
{
	if (addr == 0xFF6C) return uint8_t(0xFE | cgb_opri);
	const auto& ram = addr < 0xFF6A ? cgb_bg_palette : cgb_obj_palette;
	if (!(addr & 1)) return ram.index | 0x40;
	return ppu_cgb_palette_blocked() ? 0xFF : ram.bytes[ram.index & 63];
}
void ppu_write_cgb_color_register(uint16_t addr, uint8_t value)
{
	// OPRI is readable/writable after boot, but the object priority
	// arbitration selection itself was latched by the boot ROM.
	if (addr == 0xFF6C) { cgb_opri = value & 1; return; }
	auto& ram = addr < 0xFF6A ? cgb_bg_palette : cgb_obj_palette;
	if (!(addr & 1)) ram.index = value & 0xBF;
	else ram.write(value, ppu_cgb_palette_blocked());
}

// OAM is scanned as 20 rows of 8 bytes. Row zero cannot be the next
// parser row, but can be selected transiently by an address transition.
// The CPU address selects the OAM bus, not the parser row.
void ppu_oam_bus_conflict(const uint16_t addr, const ppu_oam_access access)
{
	if ((addr & 0xFF00) != 0xFE00 ||
		!LCDC_ENABLE_LCD ||
		LCDS_PPU_MODE != LCDS_MODE_2_OAM_SEARCH ||
		ppu_scanline_dot >= 76 || dma_active)
		return;
	if (hardware_is_cgb()) return; // no DMG OAM corruption on physical CGB

	const unsigned row = 1 + ppu_scanline_dot / 4;
	uint8_t* current = memory + OBJECT_ATTRIBUTE_ADDRESS + row * 8;
	uint8_t* previous = current - 8;

	if (access != ppu_oam_access::write && (row & 1u) == 0)
	{
		uint8_t* before_previous = current - 16;
		// The old two-cell differential remains on the sense amplifier
		// while the first-word column opens. Every ripple-selected
		// word line joins contention before precharge; extend the
		// established secondary-read approximation to all of them.
		uint8_t any[2] = { uint8_t(current[0] | previous[4]),
						   uint8_t(current[1] | previous[5]) };
		uint8_t all[2] = { uint8_t(current[0] & previous[4]),
						   uint8_t(current[1] & previous[5]) };
		unsigned intermediate = row - 1;
		for (unsigned bit = 1; intermediate & bit; bit <<= 1)
		{
			intermediate &= ~bit;
			const auto* cells = memory + OBJECT_ATTRIBUTE_ADDRESS + intermediate * 8;
			for (unsigned i = 0; i < 2; ++i)
			{
				any[i] |= cells[i];
				all[i] &= cells[i];
			}
		}
		// Retain the preceding row unless the other inputs unanimously
		// resolve the opposite level. This is a digital approximation,
		// not a calibrated model of differential cell/bit-line voltages.
		for (unsigned i = 0; i < 2; ++i)
			previous[i] = (previous[i] & any[i]) | all[i];
		memcpy(current, previous, 8);
		memcpy(before_previous, previous, 8);
	}

	for (unsigned i = 0; i < 2; ++i)
	{
		const uint8_t a = current[i];
		const uint8_t b = previous[i];
		const uint8_t c = previous[i + 4];

		current[i] = access == ppu_oam_access::write
			? ((a ^ c) & (b ^ c)) ^ c
			: b | (a & c);
	}
	memcpy(current + 2, previous + 2, 6);
	// A CPU read inhibits WAHE (word-line precharge) as well as WOVU
	// (bit-line precharge). The parser's ripple address can briefly
	// select additional word lines before settling at the next row.
	// In the DMG-CPU B default-delay netlist, the trailing set bits
	// clear in order: e.g. 7 -> 6 -> 4 -> 0 -> 8.
	//
	// The enabled word lines share the resolved bit lines. Use the
	// existing first-word contention equations above before spreading
	// the result to all selected rows; a literal digital SRAM copy
	// would lose the real-hardware first-word effect. The equations
	// remain an approximation for more complex multi-row contention.
	// Writes and IDU-only cycles precharge the word lines normally.
	if (access != ppu_oam_access::write)
	{
		auto& sram = ppu_clocks.bus.sram;
		sram.select_row(row);
		sram.select_row(row - 1);
		unsigned intermediate = row - 1;
		for (unsigned bit = 1; intermediate & bit; bit <<= 1)
		{
			intermediate &= ~bit;
			sram.select_row(intermediate);
		}
		sram.precharge_wordlines();
		sram.precharge_bitlines();
	}
}

bool ppu_oam_write_blocked() { return ppu_decode_bus_gates().oam_write; }
bool ppu_oam_read_blocked() { return ppu_decode_bus_gates().oam_read; }

// Derived from the same horizontal and vertical ripple-counter edges
// that schedule VCLK and HRESET in ppu_advance_mode_signals().
static constexpr unsigned ppu_final_vblank_clear_dot = 5;
// CGB's retained vertical window enable is sampled at these raster
// apertures. Use the actual line length on the shortened startup line.
static constexpr unsigned ppu_cgb_wy_frame_start_dot = 2;
static constexpr unsigned ppu_cgb_wy_current_before_end = 6;
static constexpr unsigned ppu_cgb_wy_next_before_end = 2;
// Stop before the earliest raw parsing-to-render ownership decode.
// In particular, do not bypass the last parser word-line handoff.
static constexpr unsigned ppu_quiet_scan_end = ppu_startup_mode3_dot - 1;

// Decode only the horizontal positions with a possible mode or
// vertical-input transition. This is a conservative combinational
// mask, not a sampled pin or a scheduled event. All actual
// line-kind, mode and VBL qualification remains at its old aperture.
enum ppu_dot_decode : uint8_t
{
	ppu_dot_mode_edge = 1,
	ppu_dot_vertical_input = 2,
	ppu_dot_cgb_wy = 4,
	ppu_dot_cgb_m2_lead = 8
};

struct ppu_dot_decode_table
{
	uint8_t flags[ppu_normal_line_dots] = {};
	constexpr ppu_dot_decode_table()
	{
		flags[ppu_final_vblank_clear_dot - 1] |= ppu_dot_mode_edge;
		flags[ppu_startup_mode3_dot - 1] |= ppu_dot_mode_edge;
		flags[ppu_normal_mode3_dot - 1] |= ppu_dot_mode_edge;
		flags[ppu_startup_line_dots - 3] |= ppu_dot_mode_edge;
		flags[ppu_normal_line_dots - 3] |= ppu_dot_mode_edge;
		flags[ppu_startup_line_dots - 5] |= ppu_dot_cgb_m2_lead;
		flags[ppu_normal_line_dots - 5] |= ppu_dot_cgb_m2_lead;
		flags[ppu_startup_line_dots - 2] |= ppu_dot_vertical_input;
		flags[ppu_normal_line_dots - 2] |= ppu_dot_vertical_input;
		flags[ppu_cgb_wy_frame_start_dot] |= ppu_dot_cgb_wy;
		flags[ppu_startup_line_dots - ppu_cgb_wy_current_before_end] |= ppu_dot_cgb_wy;
		flags[ppu_startup_line_dots - ppu_cgb_wy_next_before_end] |= ppu_dot_cgb_wy;
		flags[ppu_normal_line_dots - ppu_cgb_wy_current_before_end] |= ppu_dot_cgb_wy;
		flags[ppu_normal_line_dots - ppu_cgb_wy_next_before_end] |= ppu_dot_cgb_wy;
	}
	uint8_t at(unsigned dot) const
	{
		return dot < ppu_normal_line_dots ? flags[dot] : 0;
	}
};
static constexpr ppu_dot_decode_table ppu_dot_decodes{};

static unsigned ppu_mode_line_end()
{
	const bool short_line = ppu_first_frame_after_lcd_enable &&
		ppu_lcd_registers->ly == 0 && !ppu_final_vblank_line;
	return short_line ? ppu_startup_line_dots : ppu_normal_line_dots;
}

static uint8_t ppu_mode_next_vertical()
{
	return ppu_final_vblank_line ? 0 : uint8_t(ppu_lcd_registers->ly + 1);
}

// CGB CPU-visible LY readout precedes the raster counter boundary.
// Observe the readout aperture without advancing LY, LYC or the PPU.
uint8_t ppu_read_ly()
{
	const uint8_t ly = ppu_lcd_registers->ly;
	// The CPU read aperture on dot 4 of final VBlank retains 153
	// on a double-speed-started LCD in DS, and on CGB-D/E in NS.
	// Neither the vertical counter nor the comparator is rephased.
	if ((ppu_lcd_registers->control & 0x80) && ppu_final_vblank_line &&
		ppu_scanline_dot == 4 &&
		((cgb_clock.native_mode && cgb_clock.double_speed && cgb_lcd_started_double_speed) ||
		 (hardware_is_cgb() && current_hardware_model >= hardware_model::cgb_d &&
		  !cgb_clock.double_speed)))
		return 153;
	if (!cgb_clock.native_mode || !(ppu_lcd_registers->control & 0x80) ||
		ppu_final_vblank_line)
		return ly;

	const int half_dot = 2 * ppu_scanline_dot + cgb_clock.dot_phase;
	// Normal-speed CPU readout can meet the LY increment on a different
	// phase of the running LCD's four-dot clock after speed selection.
	// On the late aperture retain the preceding dot's LY driver, without
	// rephasing the actual raster, comparator or CPU clock.
	const unsigned lcd_phase = (ppu_hclk_phase() - ppu_clocks.hclk_reset_phase) & lcd_hclk_mask;
	const bool retain_ly = !cgb_clock.double_speed && !cgb_lcd_started_double_speed &&
		(lcd_phase == 3 || (lcd_phase == 2 && current_hardware_model == hardware_model::cgb_e));
	const int remaining = 2 * int(ppu_mode_line_end()) - half_dot + (retain_ly ? 2 : 0);
	if (remaining <= 2)
		return uint8_t(ly + 1);
	// The LY driver can expose the cleared bits of the increment
	// before the new value settles. The same aperture remains visible
	// after switching a normal-speed-started LCD to double speed.
	if (remaining == 4 && (!cgb_clock.double_speed || !cgb_lcd_started_double_speed))
		return uint8_t(ly & (ly + 1));
	return ly;
}

// An explicit SRAM read strobe is needed only if a parser ownership
// handoff can occur during the M-cycle. Keep the existing CPU sample
// policy for other reads, including DMA startup/retained-opcode windows.
// These are lookaheads of HRESET and STOP_OAM_PARSING, not extra clocks.
bool ppu_oam_cpu_read_needs_aperture(uint16_t addr)
{
	if (!LCDC_ENABLE_LCD || dma_active || dmg_modes.mode3 || hardware_is_cgb())
		return false;

	// A read strobe can hold the parser's last word line through the
	// ASAM gap before XYMU takes ownership of the address mux.
	if (dmg_modes.oam_parsing)
		return ppu_scanline_dot < ppu_normal_mode3_dot &&
			ppu_normal_mode3_dot - ppu_scanline_dot <= 4;

	// Unused FE addresses do not open a CPU SRAM word line. Only
	// the parser-release transition above can expose their decoder.
	if (addr >= 0xFEA0)
		return false;

	const unsigned pending = dmg_modes.events.remaining(ppu_mode_event::hreset_fall);
	if (pending)
		return !dmg_modes.vbl && pending <= 4;

	const unsigned end = ppu_mode_line_end();
	if ((ppu_mode_next_vertical() & 0x90) == 0x90 || ppu_scanline_dot >= end - 1)
		return false;
	return end - 1 - ppu_scanline_dot <= 4;
}

// HRESET opens the first parser word line before the previous CPU
// SRAM pulse has finished precharging. The raw scan-pin history brackets
// this aperture independently of the delayed STAT readout. The parser
// address counter has just reset, so its selected SRAM row is zero.
static bool ppu_oam_sram_overlap()
{
	return LCDC_ENABLE_LCD && !dma_active && dmg_modes.mode2_pin() &&
		!ppu_clocks.bus.scan_two_dots_ago;
}

// ASAM's CPU-to-parser address transition is not atomic. With the
// DMG-CPU B default-delay netlist, a few CPU row addresses briefly
// decode another valid word line before the parser selects row zero.
// These are the intermediate selections observed across a complete
// sweep of the CPU's 19 nonzero OAM rows, not a general MBC/PPU rule.
// Physical silicon and other delay conditions may differ.
static constexpr unsigned ppu_oam_handoff_intermediate_row(unsigned cpu_row)
{
	switch (cpu_row)
	{
	case 5:
	case 6:
	case 7:  return 4;
	case 9:  return 8;
	case 13: return 12;
	default: return 0; // No distinct intermediate word line observed.
	}
}

static void ppu_oam_complete_overlap(uint16_t addr, bool write, uint8_t value = 0)
{
	auto& sram = ppu_clocks.bus.sram;
	const unsigned cpu_row = (addr - OBJECT_ATTRIBUTE_ADDRESS) / 8;
	sram.select_row(cpu_row);
	if (write)
		sram.write_byte(addr, value);

	// ASAM transfers ownership while WOVU keeps the old bit lines live.
	// A transient decoded word line receives the retained row, just as
	// the final parser word line does. No extra emulated T-clock passes.
	const unsigned intermediate = ppu_oam_handoff_intermediate_row(cpu_row);
	if (intermediate != 0)
		sram.select_row(intermediate);

	// On the write handoff WAHE can clear the driver selection before
	// the parser opens its word line; the retained bit lines survive.
	if (write)
		sram.precharge_wordlines();
	if (write && cpu_row != 0 && current_hardware_model == hardware_model::dmg_c)
	{
		// DMG-C AGE measurements distinguish the two SRAM byte banks
		// at the CPU-to-parser overlap. Model the earlier columns of
		// the non-addressed bank as retaining the parser row's values.
		// This is a hardware-image/ROM-constrained projection, not a
		// DMG-C netlist: only the observed overlap is established.
		const unsigned byte = addr & 7;
		auto bits = sram.bit_lines.level();
		for (unsigned col = (byte ^ 1) & 1; col < (byte & ~1u); col += 2)
			bits.bytes[col] = memory[OBJECT_ATTRIBUTE_ADDRESS + col];
		sram.bit_lines.sample(bits);
	}
	sram.select_row(0);
	sram.precharge_wordlines();
	sram.precharge_bitlines();
}

// STOP_OAM_PARSING releases BESU slightly before XYMU is asserted.
// While a CPU read keeps WOVU's bit lines live, ASAM can expose the
// CPU address and briefly select additional rows. The last parser
// row is 19 (10011). Falling low address bits can retain their old
// selection; A7 can do the same when neither A5 nor A6 rises.
// This is the default-delay DMG-B netlist's decoder overlap, not
// a timing claim about all physical SRAM or silicon revisions.
static void ppu_oam_parser_release_overlap()
{
	auto& sram = ppu_clocks.bus.sram;
	const uint16_t addr = sram.parser_release_address.level();
	sram.parser_release_address.sample(0xFFFF);
	if (addr == 0xFFFF || dma_active)
		return;

	const unsigned row = (addr - OBJECT_ATTRIBUTE_ADDRESS) / 8;
	sram.select_row(19);
	if (row < 20)
	{
		const unsigned old_bits = ((row & 0x0C) ? 0x03u : 0x13u) & ~row;
		for (unsigned bits = old_bits;; bits = (bits - 1) & old_bits)
		{
			sram.select_row(row | bits);
			if (!bits)
				break;
		}
	}
	else if (row == 22)
	{
		// The FE-range decoder is still active, although row 22
		// has no SRAM word line. During 10011 -> 10110 the decoder
		// transiently selects row 18 in the default-delay DMG-B
		// netlist (WL mask C0000, including the last parser row).
		sram.select_row(18);
	}
	sram.precharge_wordlines();
	sram.precharge_bitlines();
}

void ppu_open_cpu_oam_read(uint16_t addr)
{
	auto& sram = ppu_clocks.bus.sram;
	sram.parser_release_address.sample(
		LCDC_ENABLE_LCD && !dma_active && dmg_modes.oam_parsing ? addr : 0xFFFF);
	// The CPU must have owned the SRAM before the parser acquired it.
	const bool owned = addr < 0xFEA0 && LCDC_ENABLE_LCD && !dma_active && !ppu_oam_read_blocked();
	sram.cpu_read_address.sample(owned ? addr : 0xFFFF);
}

void ppu_close_cpu_oam_read()
{
	auto& sram = ppu_clocks.bus.sram;
	const uint16_t addr = sram.cpu_read_address.level();
	sram.cpu_read_address.sample(0xFFFF);
	sram.parser_release_address.sample(0xFFFF);
	if (addr != 0xFFFF && ppu_oam_sram_overlap())
		ppu_oam_complete_overlap(addr, false);
}

void ppu_write_cpu_oam(uint16_t addr, uint8_t value)
{
	if (ppu_oam_write_blocked())
		return;
	if (hardware_is_cgb())
	{
		memory[addr] = value;
		return;
	}
	if (ppu_oam_sram_overlap())
		ppu_oam_complete_overlap(addr, true, value);
	else if (LCDC_ENABLE_LCD && !dma_active &&
		dmg_modes.mode3 && !ppu_clocks.bus.render_before_dot &&
		ppu_clocks.bus.scan_before_dot)
	{
		// At BESU -> XYMU, WAHE has cleared the last parser word
		// line but WOVU retains its bit-line contents. The open CPU
		// write selects a new row and drives only its addressed byte.
		auto& sram = ppu_clocks.bus.sram;
		sram.select_row(19);
		sram.precharge_wordlines();
		const unsigned row = (addr - OBJECT_ATTRIBUTE_ADDRESS) / 8;
		// A3's old high decoder input can briefly select the paired
		// odd row while the write gate opens. Unlike the read aperture,
		// WAHE has already cleared the parser word line.
		sram.select_row(row | 1);
		sram.select_row(row);
		sram.write_byte(addr, value);
		sram.precharge_wordlines();
		sram.precharge_bitlines();
	}
	else
		memory[addr] = value;
}

uint8_t ppu_read_cpu_oam(uint16_t addr)
{
	if (ppu_oam_read_blocked())
		return 0xFF;
	if (!hardware_is_cgb() && LCDC_ENABLE_LCD && ppu_clocks.bus.release_read_latched)
		return ppu_clocks.bus.release_data[addr & 1];
	return memory[addr];
}

// Local clock phase after ROPO's comparator observation and before
// raster work. Native measurements relative to NYPE rise:
// VCLK2 rises -1.994 T, HRESET falls -0.996 T on visible lines,
// POPU changes +0.005 T and VCLK2 falls +2.004 T.
// Quantize onto existing T boundaries (-2, -1, 0, +2), no extra ticks.
static void ppu_advance_mode_signals()
{
	const auto due = dmg_modes.events.advance();
	bool changed = false;
	if (due[ppu_mode_event::cgb_mode0_irq])
	{
		cgb_mode0_irq_ready = true;
		changed = true;
	}
	if (due[ppu_mode_event::vclk_end])
	{
		dmg_modes.vclk = false;
		changed = true;
	}
	// HRESET is suppressed during the raw VBlank region. WODU
	// remains high on the VBlank entry line until POPU masks TARU.
	if (due[ppu_mode_event::hreset_fall] && !dmg_modes.vbl)
	{
		dmg_modes.stop_mode3 = false;
		dmg_modes.oam_parsing = true;
		// ATEJ/XOFO resets selection; WAZY clocks the Y counter.
		// The carried terminal selection's ordinary reset is already
		// represented by the renderer's end-of-line advance.
		if (ppu_window_reselected_before_hreset)
			++ppu_fetcher_window_line_counter;
		ppu_window_reselected_before_hreset = false;
		changed = true;
	}
	bool vblank_rise = false;
	if (due[ppu_mode_event::nype_rise])
	{
		vblank_rise = !dmg_modes.mode1 && dmg_modes.vbl;
		// On DMG-0, the enabled VBlank-to-OAM IRQ handover can
		// release the retained coincidence input before its next
		// HCLK sample. The CPU-facing ROPO flag is not reset here.
		const uint8_t enables = ppu_stat_irq_enable_pins();
		if (current_hardware_model == hardware_model::dmg_0 &&
			dmg_modes.mode1 && !dmg_modes.vbl && dmg_modes.vclk &&
			(enables & 0x10) && (enables & 0x20))
			ppu_clocks.lyc_source = false;
		dmg_modes.mode1 = dmg_modes.vbl;
		if (cgb_stat_irq_boundary_pending)
		{
			cgb_stat_irq_aperture_active = true;
			cgb_stat_irq_boundary_pending = false;
		}
		changed = true;
	}

	const bool short_line = ppu_first_frame_after_lcd_enable &&
		ppu_lcd_registers->ly == 0 && !ppu_final_vblank_line;
	const unsigned line_end = ppu_mode_line_end();
	const unsigned dot = unsigned(ppu_scanline_dot) + 1;
	if (due[ppu_mode_event::mode3_release])
	{
		// Native BOTA/ASYT/BODE closes the OAM data latch just
		// before XYMU releases the render address bus. AMAB then
		// enables the CPU data drivers: the byte comes from the
		// old selected OAM pair, not from the newly requested address.
		const uint16_t addr = OBJECT_ATTRIBUTE_ADDRESS + ppu_clocks.bus.render_pair;
		ppu_clocks.bus.release_data[0] = memory[addr];
		ppu_clocks.bus.release_data[1] = memory[addr + 1];
		ppu_clocks.bus.release_read_latched = true;
		const bool falling = dmg_modes.mode3;
		dmg_modes.mode3 = false;
		ppu_cgb_render_release(falling);
	}
	// STOP_OAM_PARSING releases BESU and sets XYMU. Native startup
	// rise is ~78.47T from LCD enable; ordinary rise ~79.03T from
	// NYPE. Quantize on the existing startup/normal raster origins.
	// The following CPU read aperture, not this pin, retains old lows.
	if (!dmg_modes.mode1 && dot == (short_line ? ppu_startup_mode3_dot : ppu_normal_mode3_dot))
	{
		if (dmg_modes.oam_parsing)
			ppu_oam_parser_release_overlap();
		dmg_modes.oam_parsing = false;
		dmg_modes.mode3 = true;
		// The parsing address counter ran through 40 entries. In the
		// absence of an OBJ selection, the mux keeps its final index;
		// render forces address bit 1 high (tile/attribute pair).
		ppu_clocks.bus.render_pair = 0x9E;
	}
	// After switching a running double-speed-started LCD to normal
	// speed, the M2 IRQ source leads the raw VCLK edge by two dots.
	// Hold that source through VCLK; never rephase the actual raster.
	if (cgb_lcd_started_double_speed && !cgb_clock.double_speed &&
		!dmg_modes.mode1 && dot == line_end - 4)
	{
		cgb_mode2_irq_lead = true;
		changed = true;
	}
	if (dot == line_end - 2)
	{
		if (cgb_lcd_started_double_speed)
			cgb_stat_line_tail = (ppu_lcd_registers->status & 4) | uint8_t(dmg_modes.mode1);
		cgb_mode2_irq_lead = false;
		// VCLK clocks the vertical ripple chain. XYVO decodes v4 & v7.
		// LY's CPU-visible wrap and this raw counter have different phases.
		const uint8_t next_vertical = ppu_mode_next_vertical();
		dmg_modes.vbl = (next_vertical & 0x90) == 0x90;
		dmg_modes.vclk = true;
		// CPL is driven by VCLK through KASA/KAHE/KYMO. Begin a new
		// palette observation interval at the existing line-latch phase.
		lcd_palette_line_writes = {};
		dmg_modes.events.schedule(ppu_mode_event::hreset_fall, 1);
		dmg_modes.events.schedule(ppu_mode_event::nype_rise, 2);
		dmg_modes.events.schedule(ppu_mode_event::vclk_end, 4);
		changed = true;
	}
	// Final-line raw vertical counter clears via MYTA before POPU is
	// clocked again. It does not terminate the latched VBlank mode.
	if (ppu_final_vblank_line && dot == ppu_final_vblank_clear_dot)
		dmg_modes.vbl = false;

	if (changed)
		ppu_check_stat_signal();
	// The VYPU/INT_VBL wire is derived from POPU, not the renderer.
	if (vblank_rise)
		interrupt_raise_flag(INTERRUPT_FLAG_VBLANK);
}

#if !CORE_PPU_PIXEL_TRACE
static bool ppu_try_advance_drawing_span(uint8_t clocks);
#endif
#if !CORE_PPU_PIXEL_TRACE
static inline void ppu_advance_quiet_scan_blank(uint8_t clocks)
{
	ppu_total_clocks += clocks;
	// The scheduler has excluded DMA, serial and CPU observations
	// inside this window. Sample each odd-dot OAM entry in order,
	// using the parser/data-latch path. The ten-entry limit gates
	// selection, not the retained position bus.
	if (ppu_quiet_type == ppu_quiet_kind::scan)
	{
		const unsigned end = ppu_scanline_dot + clocks;
		for (ppu_scanline_dot |= 1;
			 ppu_scanline_dot < end;
			 ppu_scanline_dot += 2)
			ppu_oam_search_tick();
		ppu_scanline_dot = end;
	}
	else
		ppu_scanline_dot += clocks;
#if CORE_TIMING_DEBUG
	timing_debug.ppu_clocks += clocks;
	timing_debug.ppu_active_clocks += clocks;
#endif
}
#endif
uint16_t ppu_halt_quiet_dots()
{
	if (ppu_debug_active) return 0;
#if !CORE_PPU_PIXEL_TRACE
	if (ppu_quiet_type != ppu_quiet_kind::drawing)
		return ppu_quiet_span.remaining(ppu_scanline_dot);
	if (hardware_is_cgb() && !dmg_modes.stop_mode3 &&
		!ppu_pending_window_shift.pending() && !ppu_horizontal.write_aperture_edge)
	{
		// This is a HALT-wake certificate, not a rendering fast path.
		// Keep every real fetch, pixel and DMA dot. The earliest terminal
		// STAT source is WX=A6 / startup WODU at x=158; XANO can pulse at
		// H=167, and HDMA requests at x=159. A deferred window retirement
		// can add a second H/pixel step on one dot. Stop strictly before
		// any of those apertures, even if every dot retires two pixels.
		const int room_x = 157 - ppu_shifter_pixel_x;
		const int room_h = 166 - int(ppu_horizontal.count);
		const int room = std::min(room_x, room_h);
		if (room >= 2)
			return std::min<unsigned>(ppu_quiet_span.remaining(ppu_scanline_dot),
				unsigned(room) / 2);
	}
#endif
	return 0;
}

bool ppu_try_advance_quiet_clocks(uint8_t clocks)
{
	if (ppu_debug_active) return false;
#if !CORE_PPU_PIXEL_TRACE
	if (ppu_quiet_span.covers(ppu_scanline_dot, clocks))
	{
		// The caller has already certified timer, DMA, serial and link.
		// The drawing span may include live LCD pixel/fetch work, but not
		// an external observer, a mode change or a new raster event.
		if (ppu_quiet_type == ppu_quiet_kind::drawing)
			return ppu_try_advance_drawing_span(clocks);
		ppu_advance_quiet_scan_blank(clocks);
		return true;
	}
#endif
	return false;
}

// CGB scan and blanking certificates already exclude all raster events.
// Drawing has master-coordinate-dependent fetch apertures. The
// aligned compatibility scheduler uses a separate CGB drawing path.
bool ppu_try_advance_cgb_quiet_clocks(uint8_t clocks)
{
	if (ppu_debug_active) return false;
#if !CORE_PPU_PIXEL_TRACE
	if (ppu_quiet_type != ppu_quiet_kind::drawing && ppu_quiet_span.covers(ppu_scanline_dot, clocks))
	{
		ppu_advance_quiet_scan_blank(clocks);
		return true;
	}
	if (!LCDC_ENABLE_LCD && !ppu_pending_window_shift.pending() &&
		!ppu_quiet_span.quiet(ppu_scanline_dot))
	{
		ppu_quiet_span.invalidate();
		ppu_wx_changed = clocks == 1 && ppu_lcd_registers->wx != ppu_previous_wx;
		ppu_previous_wx = ppu_lcd_registers->wx;
#if CORE_TIMING_DEBUG
		timing_debug.ppu_clocks += clocks;
#endif
		return true;
	}
#endif
	return false;
}

// Retire the pending IRQ-input edge after this dot's raw mode edges.
// A coincident handover must observe the combined STAT wire in order;
// keep the ordinary control path until the deadline has been consumed.
static inline void ppu_cgb_retire_lyc_irq_edge()
{
	if (cgb_lyc_irq.deadline && cgb_clock.master_ticks >= cgb_lyc_irq.deadline) [[unlikely]]
	{
		if (cgb_lyc_irq.awaits_rise())
			cgb_lyc_irq.source = cgb_lyc_irq.target;
		cgb_lyc_irq.cancel();
		ppu_check_stat_signal();
	}
}

template<bool Compat>
static void ppu_advance_clocks_impl()
{
#if !CORE_PPU_PIXEL_TRACE
	// Skip only settled control work; keep each live raster data path.
	// WX/WY writes, like the other relevant control inputs, revoke
	// this certificate at the CPU write aperture. Sampling is unchanged.
	if (!ppu_debug_active && ppu_quiet_span.quiet(ppu_scanline_dot) &&
		(ppu_quiet_type != ppu_quiet_kind::drawing || !ppu_pending_window_shift.pending()))
	{
		++ppu_total_clocks;
		// On individual T-clocks DMA may be live. Keep the original
		// parser's current DMA ownership sample and odd-dot gate.
		if (ppu_quiet_type == ppu_quiet_kind::drawing)
		{
			// Retained bus/STAT/WY pins are already settled. Do not
			// bypass the LCD's two independent pixel observations or
			// the prior-PYCO sample, even during a fetcher stall.
			// The outer certificate excludes pending and active palette transients.
			ppu_sample_palette_output<true, Compat>();
			ppu_output_latch_tick<Compat>();
			ppu_window_nunu_match = ppu_window_previous_match;
			if (ppu_bg_quiet_span.quiet(ppu_horizontal.count))
			{
				ppu_fetcher_tick_impl<true>();
				ppu_shifter_tick_impl<true>(false);
			}
			else
			{
				ppu_fetcher_tick();
				ppu_shifter_tick();
				if (ppu_horizontal.count >= ppu_bg_next_probe &&
					ppu_quiet_span.quiet(ppu_scanline_dot))
					ppu_try_arm_bg_quiet();
			}
		}
		else if (ppu_quiet_type == ppu_quiet_kind::scan)
			ppu_oam_search_tick();
		++ppu_scanline_dot;
#if CORE_TIMING_DEBUG
		++timing_debug.ppu_clocks;
		++timing_debug.ppu_active_clocks;
#endif
		return;
	}
	ppu_quiet_span.invalidate();
#endif
	ppu_close_window_shift();
#if CORE_TIMING_DEBUG
	timing_debug.ppu_clocks++;
#endif

	ppu_wx_changed =
		ppu_lcd_registers->wx != ppu_previous_wx;

	ppu_previous_wx = ppu_lcd_registers->wx;

	if (!LCDC_ENABLE_LCD)
		return;

#if CORE_TIMING_DEBUG
	timing_debug.ppu_active_clocks++;
#endif

	ppu_clocks.sampled_mode = LCDS_PPU_MODE;
	ppu_clocks.bus.sample(dmg_modes);


	++ppu_total_clocks;
	// The transition holds for one dot. No need to clear an already
	// disconnected palette driver (address zero is the idle state).
	if (!lcd_palette_transition.take(active_palette_transition) &&
		active_palette_transition.addr != 0)
		active_palette_transition = {};

	ppu_sample_palette_output<false, Compat>();

	// Emit the previous dot's pixel.
	ppu_output_latch_tick<Compat>();

	uint8_t ppu_mode = LCDS_PPU_MODE;

	if (ppu_debug_active) [[unlikely]]
	{
		// Record the internal mode that actually handles this dot, not a
		// reconstructed interval or the delayed CPU-visible STAT mode.
		ppu_debug_capture_dot(ppu_mode);
	}

	// VCLK updates the vertical ripple counter before HRESET.
	// Only the two possible line-end positions can drive this input.
	const uint8_t dot_decode = ppu_dot_decodes.at(ppu_scanline_dot);
	if ((dot_decode & ppu_dot_vertical_input) &&
		(ppu_mode == LCDS_MODE_0_H_BLANK || ppu_mode == LCDS_MODE_1_V_BLANK) &&
		!ppu_final_vblank_line)
	{
		const bool short_start = ppu_first_frame_after_lcd_enable &&
			ppu_lcd_registers->ly == 0 && ppu_mode == LCDS_MODE_0_H_BLANK;
		const unsigned line_end = short_start ? ppu_startup_line_dots : ppu_normal_line_dots;
		if (ppu_scanline_dot == line_end - 2)
			ppu_set_ly_compare_input(uint8_t(ppu_lcd_registers->ly + 1));
	}
	
	// ropo samples the comparator on local hclk. The oscillator is
	// started by LCD enable, not by CPU DIV or the renderer's mode.
	if (clock_lyc_source && ppu_hclk_phase() == ppu_clocks.hclk_reset_phase)
	{
		// DMG PALO gates the raw V-counter comparison with LCDC.5.
		// SARY uses the same HCLK edge as ROPO, not visible LY.
		// CGB has a separate vertical window-enable sampling aperture.
		const bool cgb = hardware_is_cgb();
		ppu_wy_sample = !cgb && LCDC_WINDOW_ENABLE &&
			ppu_ly_compare_input == ppu_lcd_registers->wy;
		if (ppu_clocks.comparator_valid)
		{
			if (cgb)
			{
				if (cgb_lyc_irq.comparison != ppu_ly_compare_input)
				{
					// A natural vertical transition samples the live
					// input, including a match captured before FF45
					// was overwritten in the terminal aperture.
					cgb_lyc_irq.comparison = ppu_ly_compare_input;
					cgb_lyc_irq.target = ppu_clocks.lyc_comparator;
					cgb_lyc_irq.source = !cgb_lyc_irq.awaits_rise() &&
						(cgb_lyc_irq.target || cgb_lyc_irq.captured_match);
					cgb_lyc_irq.captured_match = false;
				}
				else if (!cgb_lyc_irq.awaits_rise())
					cgb_lyc_irq.source = cgb_lyc_irq.target;
			}
			ppu_clocks.lyc_source = ppu_clocks.lyc_comparator;
			CHANGE_BIT(ppu_lcd_registers->status, (ppu_clocks.lyc_source ? 1 : 0), 2);
			// ROPO still samples on every HCLK edge. The other STAT
			// sources are driven at their own transitions and writes.
			// If the sampled source and combined wire are unchanged,
			// there is no STAT mux edge. The source mask also catches
			// the initial post-boot evaluation (mask not yet driven).
			if (ppu_debug_active || bool(ppu_clocks.source_pins & 0x40) != (cgb ? cgb_lyc_irq.source : ppu_clocks.lyc_source) ||
				bool(ppu_clocks.source_pins & ppu_stat_irq_enable_pins()) != interrupt_stat_signal)
				ppu_check_stat_signal();
		}
	}

	// MEHE samples the prior PYCO value on the local oscillator,
	// including dots where ROCO/HCLK is held by the fetcher.
	ppu_window_nunu_match = ppu_window_previous_match;
	// The local mode pins can change on a queued edge or one of
	// these horizontal decodes. Between them there is no event-bank
	// countdown or VCLK/HRESET/XYMU transition to process.
	if (dmg_modes.events.any_pending() || (dot_decode & ppu_dot_mode_edge) ||
		((dot_decode & ppu_dot_cgb_m2_lead) && cgb_lcd_started_double_speed && !cgb_clock.double_speed))
		ppu_advance_mode_signals();

	// The gated horizontal comparison observes the previously
	// established REJO output on a coincident HCLK edge. A new SARY
	// sample cannot retroactively qualify the preceding WX comparison.
	ppu_wy_before_hclk = ppu_window_y_triggered;
	// REJO is reset by REPU (physical MODE1 or PPU reset).
	// LCDC.5 gates SARY's input, not a previously set REJO.
	if (dmg_modes.mode1)
		ppu_window_y_triggered = false;
	else if (ppu_wy_sample)
		ppu_window_y_triggered = true;
	else if ((dot_decode & ppu_dot_cgb_wy) && hardware_is_cgb())
	{
		// CGB samples the stored WY at the frame-start aperture and
		// near the end of each visible line. The delayed WY readout
		// used for horizontal matching remains independent.
		const unsigned line = ppu_lcd_registers->ly;
		const unsigned dot = ppu_scanline_dot;
		const unsigned line_end = ppu_mode_line_end();
		if (line == 0 && dot == ppu_cgb_wy_frame_start_dot)
			ppu_window_y_triggered = LCDC_WINDOW_ENABLE && ppu_lcd_registers->wy == 0;
		if (line < LCD_PIXELS_HEIGHT - 1 && LCDC_WINDOW_ENABLE &&
			((dot == line_end - ppu_cgb_wy_current_before_end && line == ppu_lcd_registers->wy) ||
			 (dot == line_end - ppu_cgb_wy_next_before_end && line + 1 == ppu_lcd_registers->wy)))
			ppu_window_y_triggered = true;
	}

	if (ppu_mode == LCDS_MODE_2_OAM_SEARCH)
	{
		ppu_oam_search_tick();

		if (ppu_scanline_dot == 79)
		{
			ppu_set_lcd_mode(LCDS_MODE_3_DRAWING);

			ppu_fine_count = 0;

			ppu_scx_discard_pending = true;

			ppu_trace(
				"M3_START",
				"DISCARD=%u OAM=%u FIRST=%u",
				static_cast<unsigned>(ppu_lcd_registers->scx & 7),
				static_cast<unsigned>(ppu_oam_buffer_count),
				static_cast<unsigned>(
					ppu_fetcher_first_scanline_steps)
			);

			ppu_fetcher_tick();

		}
	}
	else if (ppu_mode == LCDS_MODE_3_DRAWING)
	{
		// CGB's shortened first line can observe the zero fine-scroll
		// match before the initial FIFO fill. Retain the match (not
		// the complete SCX register); an unmatched counter continues
		// to observe live SCX during the ordinary discard sequence.
		if (ppu_first_frame_after_lcd_enable && ppu_lcd_registers->ly == 0 &&
			ppu_scanline_dot == ppu_normal_mode3_dot + 1 &&
			hardware_is_cgb() && (ppu_lcd_registers->scx & 7) == 0)
			ppu_scx_discard_pending = false;
		ppu_fetcher_tick();
		ppu_shifter_tick();

	}
	else if (ppu_mode == LCDS_MODE_0_H_BLANK)
	{
		if (ppu_first_frame_after_lcd_enable &&
			ppu_lcd_registers->ly == 0)
		{
			if (ppu_scanline_dot == 79)
			{
				ppu_set_lcd_mode(LCDS_MODE_3_DRAWING);

				ppu_fine_count = 0;

				ppu_scx_discard_pending = true;

				ppu_trace(
					"M3_START",
					"DISCARD=%u OAM=%u FIRST=%u",
					static_cast<unsigned>(ppu_lcd_registers->scx & 7),
					static_cast<unsigned>(ppu_oam_buffer_count),
					static_cast<unsigned>(
						ppu_fetcher_first_scanline_steps)
				);

				ppu_fetcher_tick();
			}
			else if (ppu_scanline_dot == 451)
			{
				ppu_scanline_dot = 0;
				ppu_lcd_registers->ly++;

				ppu_begin_ly_compare();

				ppu_set_lcd_mode(LCDS_MODE_2_OAM_SEARCH);

				ppu_fetcher_window_pixels = false;

				ppu_cgb_retire_lyc_irq_edge();
				return;
			}
		}

		if (ppu_scanline_dot == 455)
		{

			ppu_scanline_dot = 0;
			ppu_lcd_registers->ly++;

			ppu_begin_ly_compare();

			if (ppu_lcd_registers->ly == 144)
			{
				ppu_set_lcd_mode(LCDS_MODE_1_V_BLANK);
			}
			else
			{
				ppu_set_lcd_mode(LCDS_MODE_2_OAM_SEARCH);

				ppu_fetcher_window_pixels = false;
			}

			ppu_cgb_retire_lyc_irq_edge();
			return;
		}
	}
	else if (ppu_mode == LCDS_MODE_1_V_BLANK)
	{
		// LY readout and the comparator have independent phases
		// during the final VBlank scanline.
		if (ppu_final_vblank_line)
		{
			// A tick processes the current dot before incrementing it.
			// At dot 4, LY reads 0 while the comparison still sees 153.
			if (ppu_scanline_dot == 3)
				ppu_lcd_registers->ly = 0;
			// myta clears the ripple counter ~5T after line 153 begins.
			if (ppu_scanline_dot == 4)
				ppu_set_ly_compare_input(0);
		}

		if (ppu_scanline_dot == 455)
		{

			ppu_scanline_dot = 0;

			if (ppu_final_vblank_line)
			{
				ppu_final_vblank_line = false;

				if (ppu_post_boot_vblank_tail)
				{
					// The boot ROM drew the preceding frame, not this renderer.
					ppu_post_boot_vblank_tail = false;
				}
				else
				{
#if CORE_TIMING_DEBUG
					timing_debug.video_frames++;
#endif

#if CORE_PPU_PIXEL_TRACE
					++ppu_trace_frame;
#endif

					render_frame();

					if (ppu_debug_active) [[unlikely]]
					{
						render_debug();
					}
				}

				if (ppu_debug_active) [[unlikely]]
				{
					// Also discard the inherited boot-ROM VBlank tail.
					ppu_debug_clear_capture();
					ppu_debug_partial_capture = false;
				}

				ppu_set_lcd_mode(LCDS_MODE_2_OAM_SEARCH);

				ppu_first_frame_after_lcd_enable = false;

				ppu_fetcher_window_pixels = false;
			}
			else
			{
				ppu_lcd_registers->ly++;

				if (ppu_lcd_registers->ly == 153)
					ppu_final_vblank_line = true;

				ppu_begin_ly_compare();
			}

			ppu_cgb_retire_lyc_irq_edge();
			return;
		}
	}

	ppu_cgb_retire_lyc_irq_edge();
#if !CORE_PPU_PIXEL_TRACE
	// Certify only after the actual HCLK sampling edge. Raw bus and
	// mode control stages must be settled. Mode 2 retains its own data
	// aperture; Mode 3 retains all pixel pipeline edges, including
	// fetch stalls. Exclude early raw mode events and line-end decodes.
	// A pending window shift or register/mode transition must take the
	// ordinary path before the next raster step.
	const bool quiet_scan = ppu_mode == LCDS_MODE_2_OAM_SEARCH &&
		ppu_scanline_dot >= ppu_final_vblank_clear_dot - 1 &&
		ppu_scanline_dot + 1 < ppu_quiet_scan_end &&
		!dmg_modes.mode1 && dmg_modes.oam_parsing;
	// The middle VBlank lines have no parsing-to-render transition.
	// Keep the entry line, final LY=153/0 line and line-tail decodes
	// on the old bounds. Wait for the vertical clock handoff to settle
	// and retain every ordinary HCLK/bus/STAT admission check below.
	const bool quiet_blank = (ppu_mode == LCDS_MODE_0_H_BLANK || ppu_mode == LCDS_MODE_1_V_BLANK) &&
		(ppu_scanline_dot >= 88 ||
			(ppu_scanline_dot >= 8 && ppu_mode == LCDS_MODE_1_V_BLANK &&
				dmg_modes.mode1 && dmg_modes.vbl && !dmg_modes.vclk &&
				!ppu_final_vblank_line && ppu_lcd_registers->ly > LCD_PIXELS_HEIGHT &&
				ppu_lcd_registers->ly < 153)) &&
		ppu_scanline_dot < 448 && !dmg_modes.oam_parsing;
	const bool quiet_draw = ppu_mode == LCDS_MODE_3_DRAWING &&
		LCDS_PPU_MODE == LCDS_MODE_3_DRAWING &&
		ppu_scanline_dot >= 88 && ppu_scanline_dot < 448 &&
		!dmg_modes.mode1 && !dmg_modes.oam_parsing;
	// A pending coincidence release is itself a scheduled STAT edge.
	// Keep the ordinary control path until that aperture closes.
	if (!ppu_debug_active && !cgb_lyc_irq.deadline && (quiet_scan || quiet_blank || quiet_draw) &&
		ppu_hclk_phase() == ppu_clocks.hclk_reset_phase &&
		!dmg_modes.events.any_pending() && dmg_modes.mode3 == quiet_draw &&
		ppu_clocks.bus.render_before_dot == quiet_draw &&
		ppu_clocks.bus.scan_before_dot == quiet_scan &&
		ppu_clocks.bus.scan_two_dots_ago == quiet_scan &&
		!ppu_clocks.bus.release_read_latched &&
		!ppu_pending_window_shift.pending() &&
		(quiet_draw || (!ppu_fetcher_sprite_active && !ppu_output_latch.pending() &&
			!lcd_palette_sample.pending() && ppu_window_nunu_match == ppu_window_previous_match)) &&
		!lcd_palette_transition.pending() && active_palette_transition.addr == 0 &&
		!ppu_wx_changed &&
		ppu_wy_before_hclk == ppu_window_y_triggered &&
		ppu_clocks.comparator_valid &&
		ppu_clocks.lyc_source == ppu_clocks.lyc_comparator &&
		bool(ppu_clocks.source_pins & 0x40) == ppu_lyc_irq_source() &&
		bool(ppu_clocks.source_pins & ppu_lcd_registers->status) == interrupt_stat_signal)
	{
		ppu_quiet_type = quiet_scan ? ppu_quiet_kind::scan :
			quiet_draw ? ppu_quiet_kind::drawing : ppu_quiet_kind::blank;
		unsigned quiet_end = quiet_scan ? ppu_quiet_scan_end : 449;
		constexpr unsigned startup_wy_dot = ppu_startup_line_dots - ppu_cgb_wy_current_before_end;
		if (!quiet_scan && ppu_scanline_dot < startup_wy_dot &&
			ppu_first_frame_after_lcd_enable && ppu_lcd_registers->ly == 0 &&
			hardware_is_cgb())
			quiet_end = startup_wy_dot;
		if (!quiet_scan && cgb_lcd_started_double_speed && !cgb_clock.double_speed &&
			ppu_first_frame_after_lcd_enable && ppu_lcd_registers->ly == 0)
			quiet_end = std::min(quiet_end, ppu_startup_line_dots - 5);
		ppu_quiet_span.arm(quiet_end);
		// H resets, bus changes and register writes are handled by the
		// existing outer certificate. Never retain an inner certificate
		// across a new outer interval.
		ppu_bg_quiet_span.invalidate();
		ppu_bg_next_probe = 0;
		if (quiet_draw)
			ppu_try_arm_bg_quiet();
	}
#endif
	ppu_scanline_dot++;
}
void ppu_advance_clocks() { ppu_advance_clocks_impl<false>(); }
void ppu_advance_compat_clocks() { ppu_advance_clocks_impl<true>(); }

void ppu_check_stat_signal()
{
	ppu_quiet_span.invalidate();
	if (!LCDC_ENABLE_LCD)
	{
		// The LCD oscillator stops, but ropo and STAT's enable banks
		// are hard-reset-domain state. Mode sources are inactive.
		ppu_clocks.source_pins = ppu_clocks.lyc_source ? 0x40 : 0;
		interrupt_drive_stat((ppu_clocks.source_pins & ppu_stat_irq_enable_pins()) != 0);
		return;
	}

	uint8_t sources = 0;
	if (dmg_modes.mode0_pin())
	{
		// Raw WODU is earlier than the CPU-facing STAT source in this
		// LCD clock-reset phase. Commit a real source edge on the next
		// dot, not a delayed IF write. Other enabled sources can keep
		// the combined STAT wire high throughout the handoff.
		if (!cgb_delays_mode0_irq() || cgb_mode0_irq_ready ||
			(ppu_clocks.source_pins & 0x08))
			sources |= 0x08;
		else if (!dmg_modes.events.pending(ppu_mode_event::cgb_mode0_irq))
			dmg_modes.events.schedule(ppu_mode_event::cgb_mode0_irq, 1);
	}
	else if (cgb_lcd_started_double_speed)
	{
		cgb_mode0_irq_ready = false;
		if (dmg_modes.events.pending(ppu_mode_event::cgb_mode0_irq))
			dmg_modes.events.cancel(ppu_mode_event::cgb_mode0_irq);
	}
	if (dmg_modes.mode1) sources |= 0x10;
	if (dmg_modes.oam_irq_pin() || cgb_mode2_irq_lead) sources |= 0x20;

	if (ppu_lyc_irq_source() || cgb_lyc_irq.retains_high())
		sources |= 0x40;

	// suko: four independently produced source pins ANDed with their
	// enable latches, then ORed. voty drives lalu's IF clock input.
	ppu_clocks.source_pins = sources;
	const bool current = (ppu_clocks.source_pins & ppu_stat_irq_enable_pins()) != 0;

	if (ppu_debug_active) [[unlikely]]
	{
		// Record at the actual signal evaluation, including CPU register writes
		// and the independent STAT handoff phases within PPU clocks.
		ppu_debug_capture_stat(interrupt_stat_signal, current);
	}

	// A retained STAT wire does not clock the IF latch.
	if (current == interrupt_stat_signal)
		return;

	// Rising edge.
	if (current)
	{
		ppu_trace("STAT_RISE", "STAT=%02X",
			static_cast<unsigned>(ppu_lcd_registers->status));

	}

	interrupt_drive_stat(current);
}

// Project the IRQ comparator input across the write aperture, not
// CPU-visible LY/STAT. The last VBlank line has its short 153->0
// compare interval and then retains zero through the next line.
static void ppu_cgb_lyc_write_irq(uint8_t value)
{
	const int old = ppu_lcd_registers->lyc;
	const int current = cgb_lyc_irq.comparison;
	unsigned distance = ppu_normal_line_dots;
	int next = current;
	if (ppu_final_vblank_line)
	{
		constexpr unsigned zero_compare_sample = 8;
		if (ppu_scanline_dot < zero_compare_sample)
		{
			distance = zero_compare_sample - ppu_scanline_dot;
			next = 0;
		}
	}
	else
	{
		const unsigned end = ppu_mode_line_end();
		distance = end - ppu_scanline_dot;
		next = uint8_t(ppu_lcd_registers->ly + 1);
	}
	const bool transition = next != current &&
		distance <= ppu_cgb_lyc_irq_latch::write_lookahead_dots;
	const bool terminal = transition &&
		distance <= ppu_cgb_lyc_irq_latch::terminal_capture_dots;
	const bool old_match = old == current;
	const bool match = value == (transition ? next : current);

	// In the last part of the comparator aperture an already selected
	// incoming match cannot be withdrawn by the register write.
	if (terminal && old == next)
		cgb_lyc_irq.captured_match = true;

	// Earlier simultaneous increments of LY and LYC hold the source
	// across the HCLK transition; the register readback still changes.
	if (transition && !terminal && old_match && value == next)
	{
		cgb_lyc_irq.target = true;
		if (cgb_lyc_irq.awaits_rise()) cgb_lyc_irq.cancel();
		return;
	}

	// M1 can already own the combined line. Only its terminal release
	// permits a fresh write pulse while the old mode source is high.
	const bool vblank_release = ppu_final_vblank_line &&
		ppu_scanline_dot == ppu_normal_line_dots - 1;
	const bool m1_owns = (ppu_stat_irq_enable_pins() & 0x10) &&
		dmg_modes.mode1 && !vblank_release;
	const bool write_rise = match && (!old_match || terminal) && !m1_owns;

	cgb_lyc_irq.target = match;
	if (cgb_lyc_irq.awaits_rise()) cgb_lyc_irq.cancel();
	if (match)
	{
		cgb_lyc_irq.cancel();
		if (write_rise)
		{
			if (terminal)
				cgb_lyc_irq.source = false;

			// At NS, FF45-induced assertion has its own five-dot
			// propagation window. DS ordinarily samples on HCLK,
			// but terminal/mode handoffs retire after the raw pins.
			if (!cgb_clock.double_speed || terminal || vblank_release)
				cgb_lyc_irq.schedule(cgb_clock.master_ticks +
					(cgb_clock.double_speed ? 2 : ppu_cgb_lyc_irq_latch::write_delay_ticks), true);
		}
	}
	else if (!cgb_clock.double_speed && cgb_lyc_irq.source && old_match)
		cgb_lyc_irq.schedule(cgb_clock.master_ticks +
			ppu_cgb_lyc_irq_latch::write_delay_ticks, false);
}

void ppu_on_lyc_write(const uint8_t value)
{
	// Do not carry a natural transition's read tail across a write
	// to the comparison register.
	if (value != ppu_lcd_registers->lyc)
		cgb_compat_stat_coincidence_tail = false;
	if (hardware_is_cgb() && LCDC_ENABLE_LCD && value != ppu_lcd_registers->lyc)
		ppu_cgb_lyc_write_irq(value);

	ppu_lcd_registers->lyc = value;

	if (LCDC_ENABLE_LCD)
		ppu_check_ly_compare();
}

void ppu_set_lcd_mode(uint8_t new_mode)
{
	ppu_quiet_span.invalidate();
	const uint8_t ppu_mode = LCDS_PPU_MODE;

	const uint8_t prev_lcd_status =
		ppu_lcd_registers->status;

	const uint8_t new_lcd_status =
		(prev_lcd_status & 0b11111100) | new_mode;

	ppu_lcd_registers->status = new_lcd_status;

	if (new_mode != ppu_mode)
	{
		ppu_trace("MODE", "%u->%u",
			static_cast<unsigned>(ppu_mode),
			static_cast<unsigned>(new_mode));

		ppu_check_stat_signal();

		if (new_mode == LCDS_MODE_1_V_BLANK)
		{
			ppu_window_reselected_before_hreset = false;
			ppu_fetcher_reset();

			// REPU resets the window Y chain, not the PYNU select latch.
			// A terminal match at the previous line end can survive VBlank.
			ppu_fetcher_window_line_counter = ppu_window_terminal_latch ? 0 : 0xFF;
		}
		else if (new_mode == LCDS_MODE_2_OAM_SEARCH)
		{
			ppu_oam_buffer_count = 0;
			ppu_obj_x_candidates.clear();
			cgb_obj_scan_large_dot = cgb_obj_scan_no_retention;
		}
		else if (new_mode == LCDS_MODE_3_DRAWING)
		{
			ppu_clocks.obj_enable_rise.clear();
			// Reset per-scanline window state.
			ppu_window_start_pending = false;
			cgb_window_refill = false;
			ppu_window_select_request.clear();
			ppu_window_nunu_match = false;
			ppu_window_start_delay.clear();
			ppu_window_blank_suppressed = false;

			memset(ppu_pixel_fifo, 0, sizeof(ppu_pixel_fifo));
			if (ppu_debug_active) [[unlikely]]
			{
				memset(ppu_debug_fifo_sources, 0, sizeof(ppu_debug_fifo_sources));
			}
			memset(ppu_sprite_fifo, 0, sizeof(ppu_sprite_fifo));

			ppu_fetcher_last_sprite_x = -32768;
			ppu_fetcher_sprite_alignment_clocks = 0;
			ppu_fetcher_sprite_active = false;

			ppu_pixel_fifo_occupancy = 0;
			ppu_pixel_fifo_cursor = 0;

			ppu_fetcher_internal_clock = 0;
			// A terminal match can leave the window selected across HBlank.
			// Start the next scanline with the window column advanced once.
			ppu_fetcher_window_pixels = ppu_window_terminal_latch && LCDC_WINDOW_ENABLE;
			ppu_fetcher_internal_x_pos = ppu_fetcher_window_pixels ? 1 : 0;

			ppu_shifter_pixel_x = -8;
			ppu_horizontal.start_mode3(ppu_clocks.bus.render_before_dot);
		}
	}
}

// Shared by the OBJ-fetch cancellation logic and the CPU's first
// LCDC.1 write phase. The final OBJ transfer dot is not interruptible.
static bool ppu_obj_fetch_interruptible()
{
	return ppu_fetcher_sprite_active &&
		(ppu_fetcher_sprite_alignment_clocks != 0 ||
			ppu_fetcher_internal_clock < 5);
}

// During DMG drawing, a falling OBJ-enable edge can be observed at
// the first LCDC write phase by the fetcher or at the first LCD pixel.
// A pending output pixel represents the current LCD position even
// though the FIFO shifter has already advanced.
static bool ppu_lcdc_first_pixel()
{
	if (!LCDC_ENABLE_LCD ||
		LCDS_PPU_MODE != LCDS_MODE_3_DRAWING)
		return false;

	return (ppu_output_latch.pending() &&
		(ppu_output_latch.peek().screen_index & ppu_first_pixel_bit) != 0) ||
		(!ppu_output_latch.pending() && ppu_shifter_pixel_x == 0);
}

static bool ppu_lcdc_obj_disable_early()
{
	if (!LCDC_ENABLE_LCD ||
		LCDS_PPU_MODE != LCDS_MODE_3_DRAWING)
		return false;

	return ppu_obj_fetch_interruptible() || ppu_lcdc_first_pixel();
}

// Observe the decoded LCDC OBJ pins without replaying the register write.
static void ppu_observe_obj_gate(uint8_t value)
{
	ppu_quiet_span.invalidate();
	// At the first (even) dot's coincident CPU/PPU edge, the CGB
	// parser has already observed the old size. A preceding half-dot
	// write in double speed has not reached that aperture. Preserve
	// a falling large-size input until this entry's odd-dot match,
	// without delaying the live LCDC.2 pin seen by the OBJ fetcher.
	if (hardware_is_cgb() && LCDC_ENABLE_LCD && (value & 0x80) &&
		LCDS_PPU_MODE == LCDS_MODE_2_OAM_SEARCH && ppu_scanline_dot < 80 &&
		ppu_obj_size_pin.level() && !(value & 4) &&
		((ppu_scanline_dot & 1) || !cgb_clock.dot_phase))
		cgb_obj_scan_large_dot = uint8_t(ppu_scanline_dot | 1);
	ppu_sample_obj_pins(value);
	if (!ppu_obj_fetch_pin.level() && ppu_fetcher_sprite_active)
	{
		// This gate observation precedes the renderer step. Releasing
		// it does not put the horizontal counter in the *late* write
		// aperture; WODU must retain its normal terminal phase.
		ppu_fetcher_try_cancel_obj(false);
	}
}

// At normal CGB speed, the IRQ mux can observe an asserted new source
// before the T4 storage commit. Preserve old enables across that aperture
// when a live M0/M1 source overlaps the new source, or when enabling an
// already asserted M0 outside physical VBlank. No DMG all-high pulse.
static void ppu_cgb_observe_stat_irq_enable(uint8_t value)
{
	const uint8_t old = ppu_lcd_registers->status & 0x78;
	const uint8_t next = value & 0x78;
	const uint8_t pins = ppu_clocks.source_pins;
	// At the coincident VBlank boundary the new enable bank is sampled
	// by the incoming mode source, without a separate evaluation of
	// the outgoing source. The visible register still commits at T4.
	if (dmg_modes.events.remaining(ppu_mode_event::nype_rise) == 1 &&
		dmg_modes.mode1 != dmg_modes.vbl)
	{
		cgb_stat_irq_boundary_pending = true;
		cgb_stat_irq_aperture_enables = next;
		return;
	}
	if ((!dmg_modes.vbl && (pins & next & ~old & 0x08)) ||
		((pins & old & 0x18) && (pins & next & ~old)))
	{
		cgb_stat_irq_aperture_active = true;
		cgb_stat_irq_aperture_enables = old | next;
		ppu_check_stat_signal();
	}
}

// First-line low SCX data reaches the fine comparator after storage.
// Retain the preceding input briefly; the late post-increment
// comparator below still observes the newly stored bits.
static void ppu_cgb_observe_startup_scx(uint8_t value)
{
	if ((value ^ ppu_lcd_registers->scx) & 7)
	{
		cgb_fine_scx_value = ppu_lcd_registers->scx & 7;
		// Observed before the committing PPU step: retain through
		// that step and the next two local oscillator edges.
		cgb_fine_scx_until = ppu_total_clocks + 3;
	}
}

// Double-speed CPU write bus low SCX bits can be visible at the
// fine-match aperture before the full register storage commit.
static void ppu_cgb_observe_fine_scx(uint8_t value)
{
	cgb_fine_scx_value = value & 7;
	cgb_fine_scx_until = ppu_total_clocks + 1;
}

static inline uint8_t ppu_scy_readout()
{
	return cgb_clock.master_ticks < cgb_scy_ready_at ? cgb_scy_previous : ppu_lcd_registers->scy;
}
void ppu_on_scx_write(uint8_t value)
{
	if (hardware_is_cgb() && value != ppu_lcd_registers->scx)
	{
		cgb_scx_map_previous = ppu_scx_map_readout();
		// Relative to the real T3 storage commit, not a stall of the
		// CPU, FIFO, OBJ transfer or fine-scroll counter.
		cgb_scx_map_ready_at = cgb_clock.master_ticks + (cgb_clock.double_speed ? 2 : 5);
	}
	ppu_lcd_registers->scx = value;
	if (ppu_debug_active) [[unlikely]]
	{
		ppu_debug_capture_scroll_write(0xFF43);
	}
}
static void ppu_cgb_observe_scy(uint8_t value)
{
	if (value == ppu_lcd_registers->scy) return;
	cgb_scy_previous = ppu_scy_readout();
	// Normal speed: new SCY reaches the adder on the third following
	// dot. Double speed: retain for two master ticks, then observe at
	// the first eligible dot. These are dot-domain apertures, not measured
	// propagation delays within the physical CGB silicon.
	cgb_scy_ready_at = cgb_clock.master_ticks + (cgb_clock.double_speed ? 2 : 5);
}

// LCD register sampling policy. The CPU executes the returned events;
// it does not need to know why the PPU observes these phases.
bool ppu_plan_cpu_write(const uint16_t addr, const uint8_t value,
	cpu_bus_write_plan& plan)
{
	// DMG STAT writes temporarily assert all interrupt-enable bits.
	// The PPU sees this pulse for one real T-cycle before the data latches.
	if (addr == 0xFF41)
	{
		// CGB hardware has no DMG all-high STAT write pulse, including
		// monochrome compatibility mode. Commit the enables at T4.
		if (hardware_is_cgb())
		{
			// The early IRQ aperture is specific to normal-speed CGB.
			// Double speed retains the single T4 storage commit.
			if (!cgb_clock.double_speed)
			{
				plan = cpu_bus_write_plan::transition(
					cpu_bus_write_event::at({ 4, clock_phase::after_timer },
						{ value, ppu_cgb_observe_stat_irq_enable }),
					cpu_bus_write_event::at({ 4 }, value));
				return true;
			}
			plan = cpu_bus_write_plan::commit({ 4 }, value);
			return true;
		}

		// The real enable data is already transparent at the local
		// H/STAT evaluation edge of T3. Keep the transient all-high
		// aperture at T2, then commit the data before this PPU step.
		plan = cpu_bus_write_plan::transition(
			cpu_bus_write_event::at({ 2 }, 0xFF),
			cpu_bus_write_event::at({ 3, clock_phase::after_timer }, value));
		return true;
	}

	// Register storage is transparent under the common decoded PPU_WR.
	// LCD reset assertion (XONA -> XAPO) inhibits the next HCLK/ROPO
	// sample at that aperture. Reset release still starts the renderer
	// at its established T4 origin; it is not the reset assertion edge.
	// Other LCDC data continues to use the ordinary write aperture.
	const bool lcdc_data = addr == 0xFF40 &&
		(((ppu_lcd_registers->control ^ value) & 0x80) == 0 || !(value & 0x80));
	if (!lcdc_data && addr != 0xFF42 && addr != 0xFF43 && addr != 0xFF45 &&
		!(addr >= 0xFF47 && addr <= 0xFF49) &&
		addr != 0xFF4A && addr != 0xFF4B)
		return false;
	if (addr == 0xFF42 && hardware_is_cgb())
	{
		plan = cpu_bus_write_plan::transition(
			cpu_bus_write_event::at({ 3 }, { value, ppu_cgb_observe_scy }),
			cpu_bus_write_event::at({ 3 }, value));
		return true;
	}
	const uint8_t lcdc_change = ppu_lcd_registers->control ^ value;
	if (addr == 0xFF43 && ppu_first_frame_after_lcd_enable &&
		ppu_lcd_registers->ly == 0 && !ppu_final_vblank_line &&
		LCDC_ENABLE_LCD && hardware_is_cgb())
	{
		plan = cpu_bus_write_plan::transition(
			cpu_bus_write_event::at({ 3, clock_phase::after_timer },
				{ value, ppu_cgb_observe_startup_scx }),
			cpu_bus_write_event::at({ 3 }, value));
		return true;
	}
	if (addr == 0xFF43 && cgb_clock.double_speed && hardware_is_cgb() &&
		LCDC_ENABLE_LCD && LCDS_PPU_MODE == LCDS_MODE_3_DRAWING && ppu_scx_discard_pending)
	{
		plan = cpu_bus_write_plan::transition(
			cpu_bus_write_event::at({ 2, clock_phase::after_timer },
				{ value, ppu_cgb_observe_fine_scx }),
			cpu_bus_write_event::at({ 3 }, value));
		return true;
	}
	// DMG XOFO enables the sampled PYCO/NUNU match before NOPA's next
	// evaluation. CGB retains the ordinary T3 write aperture, so a late
	// rising enable cannot retroactively qualify the preceding H edge.
	if (!hardware_is_cgb() && lcdc_data &&
		(lcdc_change & 0xA0) == 0x20 && (value & 0x20))
	{
		plan = cpu_bus_write_plan::commit({ 3, clock_phase::after_timer }, value);
		return true;
	}

	const bool obj_alignment_disable = !hardware_is_cgb() && LCDC_ENABLE_LCD && LCDC_SPRITE_ENABLE &&
		!(value & 0x02) && ppu_obj_fetch_interruptible() &&
		ppu_fetcher_sprite_alignment_clocks != 0;
	if (lcdc_data && ((lcdc_change & 0x84) == 0x04 || obj_alignment_disable))
	{
		// Quantize the direct OBJ pins to an observation inside T3;
		// retire the complete CPU-visible LCDC write at its old edge.
		// Do not write a synthetic partial LCDC or replay its side effects.
		plan = cpu_bus_write_plan::transition(
			cpu_bus_write_event::at({ 3, clock_phase::after_timer },
				{ value, ppu_observe_obj_gate }),
			cpu_bus_write_event::at({ 3 }, value));
		return true;
	}
	plan = cpu_bus_write_plan::commit({ 3 }, value);
	return true;
}

void ppu_on_lcd_control_write(const uint8_t value)
{
	ppu_quiet_span.invalidate();
	const bool prev_lcd_enabled = LCDC_ENABLE_LCD;
	const bool prev_obj_enabled = LCDC_SPRITE_ENABLE;
	// The WXY request held this dot's pixel edge before the fetch reset.
	// A falling window enable at the CPU write aperture releases that edge.
	const bool release_window_gate = ppu_window_select_request.pending() &&
		LCDC_WINDOW_ENABLE && !(value & 0x20) &&
		(value & 0x80) && prev_lcd_enabled;

	ppu_trace("LCDC_WRITE", "OLD=%02X NEW=%02X",
		static_cast<unsigned>(ppu_lcd_registers->control),
		static_cast<unsigned>(value));

	// Disabling the window before its first pixel has
	// been shifted suppresses blank pixel insertion.
	if ((ppu_lcd_registers->control & 0x20) &&
		!(value & 0x20) &&
		(ppu_window_start_pending || ppu_window_select_request.pending()))
	{
		ppu_window_blank_suppressed = true;
	}

	if (!(value & 0x20))
	{
		ppu_window_terminal_latch = false;
		ppu_window_reselected_before_hreset = false;
	}
	// A rising enable observes the retained PYCO comparison before
	// the next NUNU evaluation. Do not compare the advanced X again.
	else if (!hardware_is_cgb() && ppu_window_previous_match && !LCDC_WINDOW_ENABLE &&
		!ppu_wx_changed && !ppu_fetcher_window_pixels &&
		LCDS_PPU_MODE == LCDS_MODE_3_DRAWING &&
		ppu_lcd_registers->wx < LCD_PIXELS_WIDTH + 6)
	{
		// XOFO releases PYNU while PYCO's comparison and the
		// corresponding pixel edge are still pending. Inhibit that
		// edge rather than retiring a BG pixel before the window.
		bool write_aperture;
		if (ppu_pending_window_shift.take(write_aperture))
			ppu_output_latch = {};
		ppu_window_select_request.sample();
		ppu_window_start_delay.clear();
	}
	else if (ppu_window_terminal_match && !ppu_window_terminal_latch)
	{
		// XOFO releases PYNU; NUNU can still be high even after the
		// raw horizontal counter has reset. Preserve that selection in
		// the existing fetcher, rather than requiring another WX match.
		ppu_window_terminal_latch = true;
		// SYNY (/REPU) holds the Y ripple chain reset during MODE1.
		// Keep the existing software row-index convention (FF before
		// first selection, 0 for an already-selected reset row).
		if (!dmg_modes.mode1)
			++ppu_fetcher_window_line_counter;
		else
			ppu_fetcher_window_line_counter = 0;
		// HRESET will interrupt a selection restored in HBlank.
		// WAZY clocks the corresponding Y transition at that phase.
		ppu_window_reselected_before_hreset =
			dmg_modes.stop_mode3 && !dmg_modes.mode1;
		if (LCDS_PPU_MODE == LCDS_MODE_3_DRAWING)
		{
			ppu_fetcher_window_pixels = true;
			ppu_fetcher_internal_x_pos = 1;
		}
	}
	if (hardware_is_cgb())
	{
		// Map bits 3/6 and the active-window map gate (bit 5) follow
		// the SCY aperture; bit 4 reaches its independent tile-data
		// mux one CPU clock earlier. The odd normal-speed deadlines
		// refer to the existing T3 write boundary, not measured
		// silicon propagation times.
		cgb_lcdc_map_select.observe(value, 0x68, cgb_clock.double_speed ? 2 : 5);
		cgb_lcdc_data_select.observe(value, 0x10, cgb_clock.double_speed ? 1 : 3);
	}
	ppu_lcd_registers->control = value;
	ppu_sample_obj_pins(value);
	if (!hardware_is_cgb() && !prev_obj_enabled && LCDC_SPRITE_ENABLE && prev_lcd_enabled &&
		LCDC_ENABLE_LCD && LCDS_PPU_MODE == LCDS_MODE_3_DRAWING)
		ppu_clocks.obj_enable_rise.sample();
	else if (!LCDC_SPRITE_ENABLE)
		ppu_clocks.obj_enable_rise.clear();
	if (cgb_window_refill && !(value & 0x20))
	{
		ppu_fetcher_window_pixels = false;
		ppu_fetcher_internal_x_pos =
			(ppu_shifter_pixel_x + 8 + (ppu_lcd_registers->scx & 7)) / 8;
		// Before the replacement map capture (phase two), cancellation
		// resumes the interrupted BG fetch as well as the retained FIFO.
		if (ppu_fetcher_internal_clock <= 1)
		{
			cgb_retained_bg_fetch.restore();
			cgb_window_refill = false;
		}
	}
	if (release_window_gate)
	{
		ppu_window_select_request.clear();
		ppu_window_start_delay.clear();
		// DMG can release the deferred edge at the write boundary.
		// CGB has already consumed that dot: cancellation must not
		// replay the shifter edge or remove the elapsed startup stall.
		if (!hardware_is_cgb())
			ppu_shifter_tick(true);
	}

	const bool new_lcd_enabled = LCDC_ENABLE_LCD;

	// On DMG, clearing OBJ enable can also interrupt a fetch
	// in progress. This is separate from masking OBJ at output.
	if (!hardware_is_cgb() && prev_lcd_enabled && new_lcd_enabled &&
		prev_obj_enabled && !LCDC_SPRITE_ENABLE &&
		LCDS_PPU_MODE == LCDS_MODE_3_DRAWING)
	{
		ppu_fetcher_try_cancel_obj();
	}

	if (new_lcd_enabled == prev_lcd_enabled)
		return;
	if (!new_lcd_enabled && cgb_clock.native_mode)
		cgb_vram_dma_lcd_off();

	if (ppu_debug_active) [[unlikely]]
	{
		// Never carry an incomplete frame or stale timing across LCD power changes.
		ppu_debug_clear_capture();
		ppu_debug_partial_capture = true;
	}
	// LCD power transitions discard any pending output
	// or pending STAT source / frame-start handoff.
	ppu_output_latch = {};
	ppu_pending_window_shift = {};
	lcd_palette_sample = {};
	lcd_palette_transition = {};
	active_palette_transition = {};
	lcd_palette_line_writes = {};
	ppu_final_vblank_line = false;
	ppu_post_boot_vblank_tail = false;

#if CORE_PPU_PIXEL_TRACE
	ppu_trace_frame = 0;
	ppu_trace_previous_shade = 0xFF;
#endif

#if CORE_TIMING_DEBUG
	if (new_lcd_enabled)
		timing_debug.lcd_enable_count++;
	else
		timing_debug.lcd_disable_count++;

	printf(
		"LCD %s: CLOCK=%llu LY=%u DOT=%u\n",
		new_lcd_enabled ? "ON" : "OFF",
		(unsigned long long)timing_debug.master_clocks,
		ppu_lcd_registers->ly,
		ppu_scanline_dot
	);
#endif

	dmg_modes = {};
	ppu_clocks.bus = {};
	ppu_clocks.obj_enable_rise.clear();
	cgb_lyc_irq.reset(ppu_clocks.lyc_source, ppu_ly_compare_input);
	cgb_palette_release_at = 0;
	cgb_render_cpu_hold_until = 0;
	cgb_mode0_irq_ready = false;
	cgb_mode2_irq_lead = false;
	cgb_stat_line_tail = 0;
	cgb_compat_stat_coincidence_tail = false;
	cgb_fine_scx_until = 0;
	cgb_lcd_started_double_speed = false;
	dmg_modes.vbl = dmg_modes.mode1 = dmg_modes.stop_mode3 = false;
	ppu_scanline_dot = 0;
	ppu_window_select_request.clear();
	cgb_window_refill = false;
	ppu_window_previous_match = false;
	ppu_window_nunu_match = false;
	ppu_window_terminal_latch = false;
	ppu_window_terminal_match = false;
	ppu_window_reselected_before_hreset = false;
	ppu_lcd_registers->ly = 0;
	ppu_window_y_triggered = false;
	cgb_wy_ready_at = 0;
	cgb_wy_previous = 0;
	cgb_scy_ready_at = 0;
	cgb_scx_map_ready_at = 0;
	cgb_scy_previous = 0;
	cgb_lcdc_map_select = {};
	cgb_lcdc_data_select = {};
	cgb_tile_data_bus = 0;
	cgb_bg_high_select = {};
	ppu_wy_sample = false;
	ppu_wy_before_hclk = false;

	// Set Mode 0 without prematurely evaluating STAT.
	ppu_lcd_registers->status &= 0b11111100;

	if (!new_lcd_enabled)
	{
		// The coincidence flip-flop holds; recompute the combinational STAT wire.
		ppu_check_stat_signal();
		render_frame();
		if (ppu_debug_active) [[unlikely]]
		{
			render_debug();
		}
		return;
	}

	// LCD enabled. The local hclk divider starts on LCD reset release.
	ppu_clocks.hclk_reset_phase = ppu_hclk_phase();
	ppu_first_frame_after_lcd_enable = true;
	cgb_lcd_started_double_speed = cgb_clock.native_mode && cgb_clock.double_speed;

	// Restart coincidence comparison.
	// Preserve the previous STAT line for edge detection.
	ppu_set_ly_compare_input(0);
	if (hardware_is_cgb())
		ppu_window_y_triggered = LCDC_WINDOW_ENABLE && ppu_lcd_registers->wy == 0;
	// Initial hclk edge is coincident with the quantized LCD enable boundary.
	ppu_clocks.lyc_source = ppu_clocks.lyc_comparator;
	cgb_lyc_irq.reset(ppu_clocks.lyc_comparator, ppu_ly_compare_input);
	CHANGE_BIT(ppu_lcd_registers->status, (ppu_clocks.lyc_source ? 1 : 0), 2);
	ppu_check_stat_signal();
}

void ppu_on_lcd_status_write(const uint8_t value)
{
	ppu_quiet_span.invalidate();
	cgb_stat_irq_aperture_active = false;
	cgb_stat_irq_boundary_pending = false;
	uint8_t prev_value = ppu_lcd_registers->status;
	uint8_t new_value = (prev_value & 0b10000111) | (value & 0b01111000);
	ppu_lcd_registers->status = new_value;
	ppu_check_stat_signal();
}
// Do not advance WX's sampled-change pulse or WY's HCLK latch here.
// Only revoke the settled control interval when the register changes.
void ppu_on_window_position_write(uint16_t addr, uint8_t value)
{
	if (memory[addr] != value)
	{
		ppu_quiet_span.invalidate();
		if (addr == 0xFF4A && hardware_is_cgb())
		{
			cgb_wy_previous = cgb_wy_readout();
			cgb_wy_ready_at = cgb_clock.master_ticks +
				(cgb_clock.double_speed ? 2 : 10);
		}
		memory[addr] = value;
	}
}

void ppu_on_palette_write(const uint16_t addr)
{
	ppu_quiet_span.invalidate();
	// A refresh with no preceding PAL_WRITE means the legacy path
	// was used and no write conflict could have been captured.
	ppu_trace("PAL_REFRESH", "ADDR=%04X VALUE=%02X",
		static_cast<unsigned>(addr),
		static_cast<unsigned>(memory[addr]));

	if (addr == 0xFF47) extract_palette(addr, background_palette);
	if (addr == 0xFF48) extract_palette(addr, sprite_palette_0);
	if (addr == 0xFF49) extract_palette(addr, sprite_palette_1);
}

void ppu_on_palette_write(const uint16_t addr, const uint8_t value)
{
	ppu_quiet_span.invalidate();
	const uint8_t previous_value = memory[addr];

	ppu_trace("PAL_WRITE", "ADDR=%04X OLD=%02X NEW=%02X",
		static_cast<unsigned>(addr),
		static_cast<unsigned>(previous_value),
		static_cast<unsigned>(value));

	memory[addr] = value;

	if (LCDC_ENABLE_LCD && addr >= 0xFF47 && addr <= 0xFF49)
	{
		const uint8_t bank = uint8_t(1u << (addr - 0xFF47));
		if (hardware_is_cgb())
		{
			// Physical CGB compatibility mode has no DMG palette OR pulse.
			// Early CGB retains the old palette at the first LCD aperture;
			// CGB-D/E exposes the newly committed value at that aperture.
			if (!cgb_clock.native_mode && current_hardware_model <= hardware_model::cgb_c &&
				lcd_palette_sample.pending() && previous_value != value)
				lcd_palette_transition.capture({addr, previous_value});
		}
		else
		{
			// First write: observe the new register value. Later changes in
			// this line can leave the old and new decode active for one sample.
			if (LCDS_PPU_MODE == LCDS_MODE_3_DRAWING && previous_value != value &&
				(lcd_palette_line_writes.pending() & bank))
				lcd_palette_transition.capture({addr, uint8_t(previous_value | value)});
			lcd_palette_line_writes.set(bank);
		}
	}

	// Update the normal palette lookup table.
	ppu_on_palette_write(addr);

}

// Hardware thread: publish exactly at the original LCD frame boundary.
void render_frame()
{
	auto& mailbox = lcd_presentation();
	auto& frame = mailbox.write();
	frame.blank = !LCDC_ENABLE_LCD || ppu_first_frame_after_lcd_enable;
	frame.cgb_color = hardware_is_cgb();
	if (!frame.blank)
	{
		if (frame.cgb_color)
		{
			memcpy(frame.colors.data(), cgb_frame_pixels, sizeof(cgb_frame_pixels));
			std::fill_n(cgb_frame_pixels, LCD_PIXELS_WIDTH * LCD_PIXELS_HEIGHT, uint16_t(0x7FFF));
		}
		if (!cgb_clock.native_mode)
			memcpy(frame.pixels.data(), frame_pixels, frame.pixels.size());
		// The working LCD buffer must not depend on host rendering success.
		memset(frame_pixels, 0, sizeof(frame_pixels));
	}
	if (hardware_is_sgb())
	{
		sgb::frame(frame.pixels.data(), frame.blank, LCDC_ENABLE_LCD && ppu_first_frame_after_lcd_enable);
		sgb::compose(frame.sgb_colors);
	}
	else frame.sgb_colors.clear();
	mailbox.publish();
}

static ppu_host_upload alternate_lcd_upload = nullptr;
void ppu_set_host_upload(ppu_host_upload upload) { alternate_lcd_upload = upload; }

// SDL thread: draw a completed snapshot, never read live PPU registers.
// Host presentation thread only. Blank LCDs use the same texture as
// active frames so the frontend can compose menus without clearing them.
bool ppu_upload_frame(bool redraw)
{
	const auto* frame = lcd_presentation().consume(redraw);
	if (!frame) return false;
	// consume may have released the previous reader slot to the producer.
	host_uploaded_lcd = nullptr;
	if (!gfx_render_ctx) return false;
	// Only the SGB raster takes this path. The handheld pixel conversion
	// below retains its native resolution and original color mapping.
	if (!frame->sgb_colors.empty())
	{
		if (alternate_lcd_upload)
		{
			static std::array<uint8_t, sgb::width * sgb::height * 4> rgba;
			for (size_t i = 0; i < frame->sgb_colors.size(); ++i)
			{
				const auto c = host_display::rgb555(frame->sgb_colors[i]);
				rgba[i*4] = c.r; rgba[i*4+1] = c.g; rgba[i*4+2] = c.b; rgba[i*4+3] = 255;
			}
			if (!alternate_lcd_upload(rgba.data(), rgba.size())) return false;
		}
		else
		{
			auto* texture = gfx_render_ctx->texture;
			void* pixels = nullptr;
			int pitch = 0;
			if (!SDL_LockTexture(texture, nullptr, &pixels, &pitch)) return false;
			const auto* format = SDL_GetPixelFormatDetails(texture->format);
			for (unsigned y = 0; y < sgb::height; ++y)
			{
				auto* row = reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(pixels) + y * pitch);
				for (unsigned x = 0; x < sgb::width; ++x)
				{
					const auto c = host_display::rgb555(frame->sgb_colors[y * sgb::width + x]);
					row[x] = SDL_MapRGBA(format, nullptr, c.r, c.g, c.b, 255);
				}
			}
			SDL_UnlockTexture(texture);
		}
		host_uploaded_lcd = frame;
		return true;
	}
	if (alternate_lcd_upload)
	{
		// Use the original color conversion and selected DMG palette. Do not
		// consume another mailbox slot or consult the live PPU state.
		static std::array<uint8_t, LCD_PIXELS_WIDTH * LCD_PIXELS_HEIGHT * 4> rgba;
		const auto& selected = host_display::palette(host_dmg_palette);
		const auto blank = frame->cgb_color ? host_display::rgb{255,255,255} : selected.blank;
		for (size_t i = 0; i < frame->pixels.size(); ++i)
		{
			const auto c = frame->blank ? blank : frame->cgb_color ?
				host_display::rgb555(frame->colors[i]) : selected.shades[frame->pixels[i]];
			rgba[i*4] = c.r;
			rgba[i*4+1] = c.g;
			rgba[i*4+2] = c.b;
			rgba[i*4+3] = 255;
		}
		if (!alternate_lcd_upload(rgba.data(), rgba.size())) return false;
		host_uploaded_lcd = frame;
		host_uploaded_palette = selected.id;
		return true;
	}
	SDL_Texture* texture = gfx_render_ctx->texture;
	void* pixels = nullptr;
	int pitch = 0;

	if (!SDL_LockTexture(texture, nullptr, &pixels, &pitch)) return false;


	// Map the four opaque colors to the actual packed texture format.
	const SDL_PixelFormatDetails* format = SDL_GetPixelFormatDetails(texture->format);
	uint32_t palette[4];
	const auto& selected = host_display::palette(host_dmg_palette);

	for (uint8_t i = 0; i < 4; i++)
	{
		const auto color = selected.shades[i];
		palette[i] = SDL_MapRGBA(format, nullptr, color.r, color.g, color.b, 255);
	}

	const uint16_t* color_src = frame->colors.data();
	const uint8_t* src = frame->pixels.data();
	uint8_t* dst = static_cast<uint8_t*>(pixels);

	// Copy the native-resolution framebuffer.
	for (uint16_t y = 0; y < LCD_PIXELS_HEIGHT; y++)
	{
		uint32_t* row = reinterpret_cast<uint32_t*>(dst);

		if (frame->blank)
		{
			const auto clear = frame->cgb_color ? host_display::rgb{255,255,255} : selected.blank;
			std::fill_n(row, LCD_PIXELS_WIDTH, SDL_MapRGBA(format, nullptr, clear.r, clear.g, clear.b, 255));
		}
		else if (frame->cgb_color)
		{
			// RGB555 -> full-range RGB888; LCD color correction is host policy.
			for (unsigned x = 0; x < LCD_PIXELS_WIDTH; ++x)
			{
				const auto c = host_display::rgb555(*color_src++);
				row[x] = SDL_MapRGBA(format, nullptr, c.r, c.g, c.b, 255);
			}
		}
		else
			for (uint16_t x = 0; x < LCD_PIXELS_WIDTH; ++x)
				row[x] = palette[*src++];

		dst += pitch;
	}

	SDL_UnlockTexture(texture);
	host_uploaded_lcd = frame;
	host_uploaded_palette = selected.id;

	return true;
}

bool ppu_presented_is_sgb()
{
	return host_uploaded_lcd && !host_uploaded_lcd->sgb_colors.empty();
}

bool ppu_capture_presented_rgb(std::vector<uint8_t>& rgb, bool border)
{
	// Main thread only: the worker cannot change the mailbox's reader slot.
	// Copy only on demand so the ordinary upload has no extra pixel pass.
	if (!host_uploaded_lcd) return false;
	const auto& frame = *host_uploaded_lcd;
	if (!frame.sgb_colors.empty())
	{
		const unsigned w = border ? sgb::width : LCD_PIXELS_WIDTH;
		const unsigned h = border ? sgb::height : LCD_PIXELS_HEIGHT;
		const unsigned ox = border ? 0 : sgb::lcd_x, oy = border ? 0 : sgb::lcd_y;
		rgb.resize(w * h * 3);
		auto* dst = rgb.data();
		for (unsigned y = 0; y < h; ++y)
			for (unsigned x = 0; x < w; ++x)
			{
				const auto c = host_display::rgb555(frame.sgb_colors[(y + oy) * sgb::width + x + ox]);
				*dst++ = c.r; *dst++ = c.g; *dst++ = c.b;
			}
		return true;
	}
	const auto& selected = host_display::palette(host_uploaded_palette);
	const auto blank = frame.cgb_color ? host_display::rgb{255,255,255} : selected.blank;
	rgb.resize(LCD_PIXELS_WIDTH * LCD_PIXELS_HEIGHT * 3);
	auto* dst = rgb.data();
	for (size_t i = 0; i < frame.pixels.size(); ++i)
	{
		const auto c = frame.blank ? blank : frame.cgb_color ?
			host_display::rgb555(frame.colors[i]) : selected.shades[frame.pixels[i]];
		*dst++ = c.r;
		*dst++ = c.g;
		*dst++ = c.b;
	}
	return true;
}

void ppu_present_frame(bool redraw)
{
	if (!ppu_upload_frame(redraw)) return;
	// The GPU frontend presents its own main viewport, not an SDL_Renderer.
	if (!gfx_render_ctx->renderer) return;
	SDL_Renderer* renderer = gfx_render_ctx->renderer;
	SDL_Texture* texture = gfx_render_ctx->texture;
	const unsigned width = ppu_presented_is_sgb() ? sgb::width : LCD_PIXELS_WIDTH;
	const unsigned height = ppu_presented_is_sgb() ? sgb::height : LCD_PIXELS_HEIGHT;
	if (!gfx_covers_output(gfx_render_ctx,
		width * PPU_RENDER_SCALE, height * PPU_RENDER_SCALE))
	{
		SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
		SDL_RenderClear(renderer);
	}

	// Explicitly scale the output to the configured resolution.
	const SDL_FRect src_rect =
	{
		0.0f,
		0.0f,
		static_cast<float>(width),
		static_cast<float>(height)
	};

	const SDL_FRect dst_rect =
	{
		0.0f,
		0.0f,
		static_cast<float>(width * PPU_RENDER_SCALE),
		static_cast<float>(height * PPU_RENDER_SCALE)
	};

	if (!SDL_RenderTexture(renderer, texture, &src_rect, &dst_rect)) return;
	SDL_RenderPresent(renderer);

}

void extract_palette(uint16_t address, uint8_t* palette)
{
	const uint8_t pal = memory[address];
	palette[0] = (pal & 0b00000011);
	palette[1] = (pal & 0b00001100) >> 2;
	palette[2] = (pal & 0b00110000) >> 4;
	palette[3] = (pal & 0b11000000) >> 6;
	if (address >= 0xFF47 && address <= 0xFF49)
	{
		const unsigned base = 4 * (address - 0xFF46);
		memcpy(ppu_palette_shades + base, palette, 4);
		if (hardware_is_cgb() && !cgb_clock.native_mode)
			for (unsigned i = 0; i < 4; ++i)
				ppu_compat_shades[base + i] = {cgb_compat_colors[base + palette[i]], palette[i]};
	}
}
void ppu_oam_search_tick()
{
	const uint16_t dot = ppu_scanline_dot;
	if (dot % 2 == 0)
		return;

	// Mode 2 advances its address counter on the same odd-dot
	// slots whether DMA owns OAM or not. DMA disables the data
	// read strobe, not the comparison/selection of retained data.
	const uint8_t attribute_data_index = (dot >> 1) * 4;
	auto& bus = ppu_clocks.bus;
	if (!dma_ppu_owns_oam_bus())
	{
		bus.obj_y_data = memory[OBJECT_ATTRIBUTE_ADDRESS + attribute_data_index];
		bus.obj_x_data = memory[OBJECT_ATTRIBUTE_ADDRESS + attribute_data_index + 1];
	}
	else if (!cpu_data_clock_running() || cgb_vram_dma_running)
	{
		// Halted/stopped OAM DMA and simultaneous VRAM DMA have
		// additional arbitration rules; retain the existing gate.
		return;
	}

	// The ten-entry limit prevents further selection, but the
	// position bus still samples each slot with no DMA conflict.
	if (ppu_oam_buffer_count == 10)
		return;

	const uint8_t sprite_height =
		(ppu_obj_size_pin.level() || cgb_obj_scan_large_dot == dot) ? 16 : 8;
	const int16_t pos_y = bus.obj_y_data;
	const uint8_t ly = ppu_lcd_registers->ly + 16;

	if (ly >= pos_y && ly < pos_y + sprite_height)
	{
		auto& selected = ppu_oam_buffer[ppu_oam_buffer_count];
		selected.oam_id = attribute_data_index;
		// SAVE_SPRITE_X/Y retain the selected X and the four-bit
		// line offset; later DMA writes to OAM cannot change them.
		selected.x = bus.obj_x_data;
		ppu_obj_x_candidates.add(selected.x);
		selected.row = uint8_t(ly - pos_y) & 0x0F;
		selected.drawn = false;
		ppu_oam_buffer_count++;
	}
}

static uint8_t ppu_get_sprite_alignment_penalty(
	const uint8_t sprite_x)
{
	// An OBJ immediately following another at the same X is aligned.
	if (ppu_fetcher_last_sprite_x == ppu_shifter_pixel_x)
		return 0;

	// Preserve the DMG's special penalty for an OBJ at OAM X=0.
	if (sprite_x == 0)
		return 5;

	// Wait until the BG fetcher reaches the high-bitplane fetch.
	// Clock 5 is the first half of that two-clock stage.
	// Clock 6 means the tile is complete and waiting for the FIFO.
	return ppu_fetcher_internal_clock < 5
		? 5 - ppu_fetcher_internal_clock
		: 0;
}

void ppu_fetcher_reset()
{
	ppu_bg_high_address_held.clear();
	ppu_horizontal.reset();
	ppu_clocks.obj_enable_rise.clear();
	ppu_fetcher_sprite_active = false;
	ppu_fetcher_sprite_alignment_clocks = 0;
	ppu_shifter_pixel_x = -8;
	ppu_fetcher_internal_clock = 0;
	ppu_fetcher_internal_x_pos = 0;
	ppu_fetcher_window_pixels = false;
	ppu_window_select_request.clear();
	cgb_window_refill = false;
	ppu_window_previous_match = false;
	ppu_window_nunu_match = false;
	ppu_fetcher_tile_no = 0;
	ppu_fetcher_last_sprite_x = -32768;
	memset(ppu_fetcher_tile_data, 0, sizeof(ppu_fetcher_tile_data));
	memset(ppu_pixel_fifo, 0, sizeof(ppu_pixel_fifo));
	if (ppu_debug_active) [[unlikely]]
	{
		memset(ppu_debug_fifo_sources, 0, sizeof(ppu_debug_fifo_sources));
	}
	memset(ppu_sprite_fifo, 0, sizeof(ppu_sprite_fifo));
	ppu_pixel_fifo_occupancy = 0;
	ppu_pixel_fifo_cursor = 0;
}

static void ppu_fetcher_save_bg_state()
{
	ppu_fetcher_saved_bg_clock =
		ppu_fetcher_internal_clock;

	cgb_saved_bg_attributes = cgb_bg_attributes;
	ppu_fetcher_saved_bg_tile_no =
		ppu_fetcher_tile_no;

	memcpy(
		ppu_fetcher_saved_bg_tile_data,
		ppu_fetcher_tile_data,
		sizeof(ppu_fetcher_saved_bg_tile_data)
	);
}

static void ppu_fetcher_restore_bg_state()
{
	ppu_bg_high_address_held.sample(ppu_fetcher_saved_bg_clock == 5);
	ppu_fetcher_internal_clock =
		ppu_fetcher_saved_bg_clock;

	cgb_bg_attributes = cgb_saved_bg_attributes;
	ppu_fetcher_tile_no =
		ppu_fetcher_saved_bg_tile_no;

	memcpy(
		ppu_fetcher_tile_data,
		ppu_fetcher_saved_bg_tile_data,
		sizeof(ppu_fetcher_saved_bg_tile_data)
	);
}


// LCDC.1 gates the X-match and pixel-clock paths independently of
// the sampled OBJ transfer request. Release the held shifter edge
// at the write aperture, even when the final transfer is committed.
// During alignment the live fetcher state still belongs to BG.
static void ppu_fetcher_try_cancel_obj(bool write_aperture)
{
	if (!ppu_fetcher_sprite_active)
		return;

	const bool aligning = ppu_fetcher_sprite_alignment_clocks != 0;

	// Once the first five transfer dots have elapsed, the final
	// high-plane transfer and FIFO overlay are allowed to finish.
	if (!ppu_obj_fetch_interruptible())
	{
		ppu_trace("OBJ_FINALIZE", "FETCH=%u",
			static_cast<unsigned>(ppu_fetcher_internal_clock));
		// The committed transfer can complete while the pixel gate is open.
		ppu_shifter_tick(true);
		return;
	}

	ppu_trace("OBJ_ABORT", "OAM=%u ALIGN=%u PHASE=%u",
		static_cast<unsigned>(ppu_oam_buffer[ppu_oam_sprite_fetcher_index].oam_id / 4),
		static_cast<unsigned>(ppu_fetcher_sprite_alignment_clocks),
		static_cast<unsigned>(ppu_fetcher_internal_clock));

	if (!aligning)
	{
		// OBJ has taken ownership: return the saved BG fetch state.
		ppu_fetcher_restore_bg_state();
	}
	else
	{
		// BG was still advancing; do not restore an older snapshot
		// or claim that a cancelled alignment reached its target.
		ppu_fetcher_last_sprite_x = -32768;
	}

	// Retire the interrupted candidate for this scanline; do not
	// manufacture a second selection from the same horizontal edge.
	ppu_oam_buffer[ppu_oam_sprite_fetcher_index].drawn = true;
	ppu_fetcher_sprite_alignment_clocks = 0;
	ppu_fetcher_sprite_active = false;

	// Already elapsed alignment/transfer clocks remain elapsed.
	// Release only the deferred pixel edge, not another oscillator tick.
	ppu_shifter_tick(write_aperture);
}

// Each table entry disperses one plane into alternating bits, with
// the leftmost source pixel in the least significant output pair.
struct ppu_tile_plane_table
{
	uint16_t bits[256];
	constexpr ppu_tile_plane_table() : bits{}
	{
		for (unsigned v = 0; v < 256; ++v)
			for (unsigned col = 0; col < 8; ++col)
				bits[v] |= uint16_t(((v >> (7 - col)) & 1) << (2 * col));
	}
};
static constexpr ppu_tile_plane_table ppu_tile_plane_bits = {};
struct ppu_tile_row
{
	uint16_t pixels;
	ppu_tile_row(uint8_t l, uint8_t h)
		: pixels(uint16_t(ppu_tile_plane_bits.bits[l] | (ppu_tile_plane_bits.bits[h] << 1))) {}
	uint8_t take()
	{
		const uint8_t color = uint8_t(pixels & 3);
		pixels >>= 2;
		return color;
	}
};

// Four adjacent BG pixels from an eight-bit group of packed colors.
// The FIFO stores native pixel_fifo_data objects (including source flags),
// so the copy has no dependency on byte order or struct packing.
struct ppu_bg_pixel_groups
{
	pixel_fifo_data pixels[256][4];
	constexpr ppu_bg_pixel_groups() : pixels{}
	{
		for (unsigned v = 0; v < 256; ++v)
			for (unsigned i = 0; i < 4; ++i)
				pixels[v][i] = {uint8_t((v >> (2 * i)) & 3), false};
	}
};
static constexpr ppu_bg_pixel_groups ppu_bg_groups = {};

static inline void ppu_fetcher_copy_bg_group(unsigned cursor, uint8_t packed)
{
	const auto& group = ppu_bg_groups.pixels[packed];
	if (cursor <= 12)
		memcpy(ppu_pixel_fifo + cursor, group, sizeof(group));
	else
	{
		const unsigned tail = 16 - cursor;
		memcpy(ppu_pixel_fifo + cursor, group, tail * sizeof(pixel_fifo_data));
		memcpy(ppu_pixel_fifo, group + tail, (4 - tail) * sizeof(pixel_fifo_data));
	}
}

// BG/window address selection remains live until the second map dot.
// On CGB the active-window map gate observes LCDC.5 at the same
// aperture as the tile-map select bits. A delayed falling level can
// still be visible after a CPU re-enable; do not mask it with live
// LCDC. New window requests and pending refill cancellation remain
// live and use the register rather than the settled map gate.
template<bool ObserveCgbSelect = true>
static inline void ppu_fetcher_sample_window_select()
{
	if (ppu_fetcher_window_pixels &&
		(ObserveCgbSelect && !cgb_window_refill
			? !(cgb_lcdc_map_select.readout() & 0x20)
			: !LCDC_WINDOW_ENABLE))
	{
		ppu_fetcher_window_pixels = false;
		ppu_fetcher_internal_x_pos =
			(ppu_shifter_pixel_x + 8 + (ppu_lcd_registers->scx & 7)) / 8;
	}
}

template<bool ObserveCgbSelect = true>
static inline void ppu_fetcher_begin_bg_map()
{
	ppu_fetcher_sample_window_select<ObserveCgbSelect>();
	// Address setup precedes LABU tile-number capture; SCX/SCY and
	// LCDC remain live at the effective VRAM read phase. This is a
	// dot-domain representation of the MA/MD timing, not a separate
	// hardware H address register.
	// Keep the address-phase observation independent of SCX storage,
	// the fine-scroll comparator, and the horizontal pixel clock.
	ppu_horizontal.begin_map_read(hardware_is_cgb() && !ppu_fetcher_sprite_active);
	ppu_bg_high_address_held.clear();
}

// MATU low leaves the renderer's own VRAM address selected.
// A live DMA pin can select either source bus; keep the decoder and
// byte-index arbitration in DMA, including during an FF46 restart.
static inline uint8_t ppu_read_vram(uint16_t addr, bool bank1 = false)
{
	if (bank1 && !dma_vram_bus_owned())
		return cgb_vram_bank1[addr & 0x1FFF];
	if (!dma_ppu_owns_oam_bus())
		return memory[addr];
	return dma_ppu_vram_read(addr);
}

template<bool ObserveCgbSelect = true>
static inline void ppu_fetcher_read_bg_map()
{
	ppu_fetcher_sample_window_select<ObserveCgbSelect>();
	ppu_fetcher_bg_y = uint8_t(ppu_lcd_registers->ly + ppu_scy_readout());
	const uint8_t map_select = ObserveCgbSelect
		? cgb_lcdc_map_select.readout() : ppu_lcd_registers->control;
	ppu_fetcher_tile_map_row_address = ppu_fetcher_window_pixels
		? ((map_select & 0x40) ? 0x9C00 : 0x9800) +
			32 * (ppu_fetcher_window_line_counter / 8)
		: ((map_select & 0x08) ? 0x9C00 : 0x9800) +
			32 * (ppu_fetcher_bg_y / 8);
	const uint8_t tile_x_offset = ppu_fetcher_window_pixels
		? (ppu_fetcher_internal_x_pos & 31)
		: ppu_horizontal.bg_column(ObserveCgbSelect ? ppu_scx_map_readout() : ppu_lcd_registers->scx);
	const uint16_t addr = ppu_fetcher_tile_map_row_address + tile_x_offset;
	ppu_fetcher_tile_no = ppu_read_vram(addr);
	// CGB captures map ID and its attribute byte at the same aperture.
	if (cgb_clock.native_mode)
		cgb_bg_attributes = ppu_read_vram(addr, true);
}

// CGB-D/E retain Y at tile-map capture; earlier revisions can select
// distinct rows for the two bitplanes. OBJ fetches do not change BG Y;
// cancelled window refills restore it through the retained BG state.
static inline bool cgb_retains_map_y()
{
	return current_hardware_model == hardware_model::cgb_d || current_hardware_model == hardware_model::cgb_e;
}
template<bool ObserveCgbSelect = true>
static inline void ppu_fetcher_sample_bg_plane_address()
{
	if (!cgb_retains_map_y())
		ppu_fetcher_bg_y = uint8_t(ppu_lcd_registers->ly + ppu_scy_readout());
	// LCDC tile-data selection remains independent of the retained Y.
	ppu_fetcher_bg_tileset = ObserveCgbSelect
		? (cgb_lcdc_data_select.readout() & 0x10) != 0 : LCDC_TILE_DATA_SELECT;
}

template<bool ObserveCgbSelect = true>
static inline void ppu_fetcher_read_bg_plane(bool high_byte, bool held = false)
{
	const int32_t base = ppu_fetcher_bg_tileset ? 0x8000 : 0x9000;
	const int32_t tile_index = ppu_fetcher_bg_tileset
		? ppu_fetcher_tile_no : (int8_t)ppu_fetcher_tile_no;
	unsigned row = ppu_fetcher_window_pixels
		? ppu_fetcher_window_line_counter & 7 : ppu_fetcher_bg_y & 7;
	const uint8_t attributes = cgb_clock.native_mode ? cgb_bg_attributes : 0;
	if (attributes & 0x40) row ^= 7;
	const uint16_t addr = uint16_t(base + tile_index * 16 + 2 * row + high_byte);
	uint8_t data = ppu_read_vram(addr, attributes & 8);
	if constexpr (ObserveCgbSelect)
	{
		if (hardware_is_cgb())
		{
			const bool unsigned_select = LCDC_TILE_DATA_SELECT;
			// Normal speed: the vulnerable read is two dots (four
			// master ticks) after the CPU's T3 write. Earlier captures
			// use the old selection, later ones see the settled mux.
			// A resumed OBJ-held address is not a new BG setup edge.
			const bool transition = !held && !cgb_clock.double_speed &&
				cgb_lcdc_data_select.ready_at &&
				cgb_clock.master_ticks == cgb_lcdc_data_select.ready_at + 1;
			if (transition)
			{
				if (unsigned_select)
					data = cgb_tile_data_bus;
				else
				{
					// Preserve the unsigned VRAM byte driven by the
					// interrupted read, independently of the payload.
					const uint16_t old_addr = uint16_t(0x8000 +
						ppu_fetcher_tile_no * 16 + 2 * row + high_byte);
					cgb_tile_data_bus = ppu_read_vram(old_addr, attributes & 8);
					// CGB-D has a different high-plane select conflict.
					// On other CGB revisions the non-overlapping tile index can
					// instead reach the bitplane latch.
					if (current_hardware_model == hardware_model::cgb_d)
					{
						if (high_byte)
							data = ppu_read_vram(addr & ~1, attributes & 8);
					}
					else if (!(ppu_fetcher_tile_no & 0x80))
						data = ppu_fetcher_tile_no;
				}
			}
			else if (high_byte && ppu_fetcher_bg_tileset && unsigned_select)
				cgb_tile_data_bus = data;
		}
	}
	ppu_fetcher_tile_data[high_byte] = data;
}

static inline void ppu_fetcher_read_obj_attributes()
{
	const auto& selected = ppu_oam_buffer[ppu_oam_sprite_fetcher_index];
	// The PPU's requested pair and the DMA-selected SRAM word
	// are different signals. Preserve the former for the CPU
	// release aperture, but sample tile/flags through the mux.
	uint16_t pair = OBJECT_ATTRIBUTE_ADDRESS + selected.oam_id + 2;
	if (dma_ppu_owns_oam_bus())
		pair = dma_ppu_oam_word_address(pair);
	ppu_fetcher_tile_no = memory[pair];
	ppu_fetcher_sprite_flags = memory[pair + 1];
	ppu_clocks.bus.obj_y_data = ppu_fetcher_tile_no;
	ppu_clocks.bus.render_pair = selected.oam_id + 2;
}

static inline void ppu_fetcher_read_obj_plane(bool high_byte)
{
	const bool sprite_size_16 = hardware_is_cgb()
		? cgb_obj_fetch_size() : ppu_obj_size_pin.level();
	const uint8_t tile_index = sprite_size_16
		? (ppu_fetcher_tile_no & 0xFE) : ppu_fetcher_tile_no;
	const uint8_t row_mask = sprite_size_16 ? 0x0F : 0x07;
	uint8_t row = ppu_oam_buffer[ppu_oam_sprite_fetcher_index].row & row_mask;
	if (CHECK_BIT(ppu_fetcher_sprite_flags, 6))
		row ^= row_mask;
	ppu_fetcher_tile_data[high_byte] = ppu_read_vram(
		uint16_t(0x8000 + tile_index * 16 + row * 2 + high_byte),
		cgb_clock.native_mode && (ppu_fetcher_sprite_flags & 8));
	if (high_byte && hardware_is_cgb())
		cgb_tile_data_bus = ppu_fetcher_tile_data[1];
}

static void ppu_fetcher_push_obj()
{
	const bool native = cgb_clock.native_mode;
	const uint8_t sprite_palette = native ? ppu_fetcher_sprite_flags & 7 :
		CHECK_BIT(ppu_fetcher_sprite_flags, 4);

	const bool sprite_flip_x =
		CHECK_BIT(ppu_fetcher_sprite_flags, 5);

	const bool sprite_bg_priority =
		CHECK_BIT(ppu_fetcher_sprite_flags, 7);

	ppu_tile_row row(ppu_fetcher_tile_data[0], ppu_fetcher_tile_data[1]);
	const uint8_t sprite_x = ppu_oam_buffer[ppu_oam_sprite_fetcher_index].x;
	const uint8_t oam_id = ppu_oam_buffer[ppu_oam_sprite_fetcher_index].oam_id;
	const int base_offset = int(sprite_x) - 8 - ppu_shifter_pixel_x;
	for (uint8_t column = 0; column < 8; column++)
	{
		const uint8_t pixel_value_sprite = row.take();
		const int16_t offset = base_offset + (sprite_flip_x ? 7 - column : column);

		if (pixel_value_sprite == 0 ||
			offset < 0 || offset >= 8)
		{
			continue;
		}

		const uint8_t index =
			(ppu_pixel_fifo_cursor + offset) % 16;

		sprite_fifo_data& pixel = ppu_sprite_fifo[index];

		// Native CGB uses OAM order, DMG uses X then OAM index.
		if (pixel.color == 0 || (native ? oam_id < pixel.oam_id :
			sprite_x < pixel.sprite_x ||
			(sprite_x == pixel.sprite_x && oam_id < pixel.oam_id)))
		{
			pixel.color = pixel_value_sprite;
			pixel.palette = sprite_palette;
			pixel.bg_priority = sprite_bg_priority;
			pixel.sprite_x = sprite_x;
			pixel.oam_id = oam_id;
		}
	}

	ppu_oam_buffer[ppu_oam_sprite_fetcher_index].drawn = true;

	ppu_fetcher_restore_bg_state();

	ppu_fetcher_sprite_active = false;

	ppu_trace("OBJ_END", "OAM=%u OAMX=%u",
		static_cast<unsigned>(
			ppu_oam_buffer[ppu_oam_sprite_fetcher_index].oam_id / 4),
		static_cast<unsigned>(ppu_oam_buffer[ppu_oam_sprite_fetcher_index].x));
}

// This comparison is also needed by a fused span at the first empty
// FIFO aperture, where the coordinate can be ahead of the current X.
static inline bool ppu_fetcher_blank_at(int x)
{
	// The disabled-window blank insertion belongs to the DMG fetch
	// path. CGB continues the completed BG row when WX matches with
	// LCDC.5 clear, even if WY was latched earlier in the frame.
	return ppu_window_y_triggered && !LCDC_WINDOW_ENABLE &&
		!ppu_window_blank_suppressed && x == int(ppu_lcd_registers->wx) - 7 &&
		!hardware_is_cgb();
}

static void ppu_fetcher_push_bg_row(unsigned cursor);

static void ppu_fetcher_push_bg()
{
	// The pending CGB replacement row uses the current FIFO cursor,
	// without the disabled-window blank insertion at this aperture.
	if (cgb_window_refill)
	{
		cgb_window_refill = false;
		ppu_fetcher_push_bg_row(ppu_pixel_fifo_cursor);
		return;
	}
	// A disabled window can insert a blank pixel at the refill aperture.
	if (ppu_fetcher_blank_at(ppu_shifter_pixel_x))
	{
		ppu_pixel_fifo[ppu_pixel_fifo_cursor].color = 0;
		ppu_pixel_fifo[ppu_pixel_fifo_cursor].from_sprite = false;
		if (ppu_debug_active) [[unlikely]]
		{
			ppu_debug_fifo_sources[ppu_pixel_fifo_cursor] = ppu_debug_source::blank;
		}

		ppu_pixel_fifo_occupancy = 1;

		// Retain the completed tile until the inserted
		// pixel has been consumed by the shifter.
		return;
	}

	ppu_fetcher_push_bg_row(ppu_pixel_fifo_cursor);
}

// Normal tile insertion at the logical FIFO cursor, after the last
// retired pixel (possibly within a certified multi-dot window).
static void ppu_fetcher_push_bg_row(unsigned cursor)
{
	const ppu_tile_row row(ppu_fetcher_tile_data[0], ppu_fetcher_tile_data[1]);
	// Copy complete groups into the empty ring; neither the
	// shifter nor a clock callback runs during insertion.
	if (cgb_clock.native_mode)
	{
		// Keep palette/priority metadata in the unused high BG color bits.
		const uint8_t tag = uint8_t(((cgb_bg_attributes & 7) << 2) |
			((cgb_bg_attributes & 0x80) >> 2));
		const bool flip = cgb_bg_attributes & 0x20;
		for (unsigned i = 0; i < 8; ++i)
			ppu_pixel_fifo[(cursor + i) & 15] = {
				uint8_t(tag | ((row.pixels >> (2 * (flip ? 7-i : i))) & 3)), false};
	}
	else
	{
		ppu_fetcher_copy_bg_group(cursor, uint8_t(row.pixels));
		ppu_fetcher_copy_bg_group((cursor + 4) & 15, uint8_t(row.pixels >> 8));
	}
	if (ppu_debug_active) [[unlikely]]
	{
		const auto source = ppu_fetcher_window_pixels
			? ppu_debug_source::window : ppu_debug_source::bg;
		for (unsigned i = 0; i < 8; ++i)
			ppu_debug_fifo_sources[(cursor + i) & 15] = source;
	}
	ppu_pixel_fifo_occupancy = 8;

	if (ppu_fetcher_internal_x_pos <= 1)
	{
		ppu_trace("BG_PUSH", "TILE=%02X FIRST=%u",
			static_cast<unsigned>(ppu_fetcher_tile_no),
			static_cast<unsigned>(
				ppu_fetcher_first_scanline_steps));
	}

	ppu_fetcher_internal_clock = 0;

	if (!ppu_fetcher_first_scanline_steps)
		ppu_fetcher_internal_x_pos++;
	else
		ppu_fetcher_first_scanline_steps = false;
}

// Only data captures and completed FIFO rows need the full data path.
// Leave the idle/held phases at the caller's clock aperture.
static void ppu_fetcher_bg_data(unsigned phase)
{
	if (phase == 2)
		ppu_fetcher_read_bg_map();
	else if (phase == 4)
	{
		ppu_fetcher_sample_bg_plane_address();
		ppu_fetcher_read_bg_plane(false);
	}
	else
	{
		// OBJ may have interrupted an already driven BG high address.
		const bool held = ppu_bg_high_address_held.take();
		if (!held)
			ppu_fetcher_sample_bg_plane_address();
		// The outstanding high address can retain the rising conflict's
		// pre-OBJ bus byte, even though OBJ has since driven the shared bus.
		const bool settled_held_select = held && hardware_is_cgb() &&
			!cgb_clock.double_speed && cgb_bg_high_select.ready_at &&
			cgb_bg_high_select.ready_at == cgb_lcdc_data_select.ready_at &&
			cgb_clock.master_ticks > cgb_bg_high_select.ready_at + 1;
		if (settled_held_select && !LCDC_TILE_DATA_SELECT)
		{
			// Keep the address's Y/attribute latches. Only the falling
			// tile-data select that was pending at setup can settle.
			ppu_fetcher_bg_tileset = false;
		}
		ppu_fetcher_read_bg_plane(true, held);
		if (settled_held_select && LCDC_TILE_DATA_SELECT)
			ppu_fetcher_tile_data[1] = cgb_bg_high_select.residue;
		if (ppu_pixel_fifo_occupancy == 0 ||
			(cgb_window_refill && LCDC_WINDOW_ENABLE && ppu_fetcher_window_pixels))
			ppu_fetcher_push_bg();
		else if (cgb_window_refill)
			cgb_window_refill = false;
	}
}

static inline void ppu_fetcher_step_bg()
{
	const unsigned phase = ppu_fetcher_internal_clock;
	if (phase >= 6)
	{
		if (ppu_pixel_fifo_occupancy == 0 ||
			(cgb_window_refill && LCDC_WINDOW_ENABLE && ppu_fetcher_window_pixels))
			ppu_fetcher_push_bg();
		else if (cgb_window_refill)
			cgb_window_refill = false;
		return;
	}
	ppu_fetcher_internal_clock = phase + 1;
	// Phase numbers before the current dot clocks.
	if (phase == 2)
		return;
	if (phase == 0)
		ppu_fetcher_begin_bg_map();
	else if (phase == 4)
	{
		ppu_fetcher_sample_bg_plane_address();
		if (hardware_is_cgb())
		{
			cgb_bg_high_select.ready_at = !cgb_clock.double_speed &&
				ppu_fetcher_bg_tileset != bool(LCDC_TILE_DATA_SELECT) &&
				cgb_clock.master_ticks < cgb_lcdc_data_select.ready_at
				? cgb_lcdc_data_select.ready_at : 0;
			if (cgb_bg_high_select.ready_at && LCDC_TILE_DATA_SELECT)
				cgb_bg_high_select.residue = cgb_tile_data_bus;
		}
	}
	else
		ppu_fetcher_bg_data(phase + 1);
}

static inline void ppu_fetcher_step_obj()
{
	const unsigned phase = ppu_fetcher_internal_clock;
	if (phase < 6)
	{
		ppu_fetcher_internal_clock = phase + 1;
		if (!(phase & 1))
			return;
		if (phase == 1)
		{
			ppu_fetcher_read_obj_attributes();
			return;
		}
		if (phase == 3)
		{
			ppu_fetcher_read_obj_plane(false);
			return;
		}
		ppu_fetcher_read_obj_plane(true);
	}
	ppu_fetcher_push_obj();
}

static inline void ppu_fetcher_step(const bool sprite_fetch)
{
	if (sprite_fetch)
		ppu_fetcher_step_obj();
	else
		ppu_fetcher_step_bg();
}

// Certify the tile transport while BG or a settled window owns the
// fetcher and all OBJ payloads have retired. H advances by one per
// retired pixel, never by elapsed oscillator dots. A live WX comparison
// is an event boundary, including the second comparison during a window
// and the retained comparison when the window is disabled.
static void ppu_try_arm_bg_quiet()
{
	ppu_bg_quiet_span.invalidate();
	const unsigned h = ppu_horizontal.count;
	ppu_bg_next_probe = uint16_t(h + 1);
	const bool window = ppu_fetcher_window_pixels;
	// A disabled window may still own the address mux until the next
	// map read. Do not certify across that pending deselection.
	if (window && !LCDC_WINDOW_ENABLE)
		return;
	// The existing shifter holds the fine-scroll comparator inactive
	// during an ordinary window, but not during the terminal selection.
	if (ppu_fetcher_sprite_active ||
		(ppu_scx_discard_pending && (!window || ppu_window_terminal_latch)) ||
		ppu_clocks.obj_enable_rise.pending() ||
		ppu_pending_window_shift.pending() ||
		ppu_window_select_request.pending() ||
		ppu_window_start_delay.pending() ||
		ppu_window_previous_match || ppu_window_start_pending || cgb_window_refill)
		return;

	// The mask retains the same X values as the original OAM scan.
	unsigned end = ppu_obj_x_candidates.next_at_or_after(uint8_t(h));
	// Blank insertion on a second WX equality is independent of WY.
	// Even when the fetch/FIFO phase would suppress that insertion,
	// take the general path at the equality.
	if (window || ppu_wy_before_hclk ||
		(hardware_is_cgb() && (ppu_lcd_registers->wy == ppu_lcd_registers->ly ||
			cgb_wy_readout() == ppu_lcd_registers->ly)))
	{
		// Only the initial CGB window selection uses the predecessor
		// H sample. An active window's second comparison is evaluated
		// at WX-7 by the shifter, including on the FIFO refill dot.
		const int distance = int(ppu_lcd_registers->wx) -
			(hardware_is_cgb() && !window ? 8 : 7) - ppu_shifter_pixel_x;
		if (distance >= 0 && h + unsigned(distance) < end)
			end = h + unsigned(distance);
	}
	// A very short run does not justify a separate dispatch. The
	// general path handles the whole gap and the next equality; don't
	// repeat the certificate scan for each intervening H position.
	if (end - h < 4)
	{
		ppu_bg_next_probe = uint16_t(end + 1);
		return;
	}
	for (const auto& pixel : ppu_sprite_fifo)
		if (pixel.color != 0)
		{
			// At most eight cursor retirements can drain a new OBJ
			// payload. Recheck rather than assuming it drained.
			ppu_bg_next_probe = uint16_t(h + 8);
			return;
		}

	ppu_bg_quiet_span.arm(uint16_t(end));
	ppu_bg_next_probe = uint16_t(end);
}

template<bool background_only>
static void ppu_fetcher_tick_impl()
{
	if (!background_only && ppu_window_select_request.take())
	{
		// The next fetch phase observes the selection pulse. XOFO
		// can reset PYNU before this aperture: leave the old BG FIFO
		// and fetch address intact rather than clearing them early.
		if (LCDC_WINDOW_ENABLE)
		{
			cgb_window_refill = hardware_is_cgb();
			if (cgb_window_refill)
				cgb_retained_bg_fetch.capture();
			else
			{
				memset(ppu_pixel_fifo, 0, sizeof(ppu_pixel_fifo));
				if (ppu_debug_active) [[unlikely]]
				{
					memset(ppu_debug_fifo_sources, 0, sizeof(ppu_debug_fifo_sources));
				}
				ppu_pixel_fifo_occupancy = 0;
			}
			// Keep the cursor and pending OBJ pixels across the switch.
			ppu_fetcher_internal_clock = 0;
			ppu_fetcher_internal_x_pos = 0;
			ppu_fetcher_first_scanline_steps = false;
			++ppu_fetcher_window_line_counter;
			ppu_fetcher_window_pixels = true;
			ppu_window_start_pending = true;
		}
		else
			ppu_window_start_delay.clear();
	}

	// WX=0 with fractional SCX introduces an additional
	// dot of window startup latency.
	if (!background_only && ppu_window_start_delay.take())
	{
		return;
	}

	if (background_only || !ppu_fetcher_sprite_active)
	{
		ppu_fetcher_step(false);
		return;
	}

	// The shifter stays stalled, but the BG fetcher keeps running
	// until the OBJ fetch can take ownership of the fetcher.
	if (ppu_fetcher_sprite_alignment_clocks > 0)
	{
		ppu_fetcher_step(false);

		if (--ppu_fetcher_sprite_alignment_clocks == 0)
		{
			// Preserve the state reached AFTER alignment,
			// including any tile data fetched during those clocks.
			ppu_fetcher_save_bg_state();

			ppu_fetcher_internal_clock = 0;

			ppu_trace("OBJ_ALIGNED", "BG_FETCH=%u",
				static_cast<unsigned>(
					ppu_fetcher_saved_bg_clock));
		}

		return;
	}

	// The OBJ transfer itself still takes six clocks.
	ppu_fetcher_step(true);
}


void ppu_fetcher_tick()
{
	ppu_fetcher_tick_impl<false>();
}

template<bool background_only>
static void ppu_shifter_tick_impl(bool write_aperture)
{
	if (!background_only)
	{
		ppu_close_window_shift();
		if (cgb_window_refill)
		{
			if (LCDC_WINDOW_ENABLE && ppu_fetcher_window_pixels)
				return;
			if (ppu_obj_fetch_pin.level() &&
				ppu_obj_x_candidates.contains(ppu_horizontal.count))
			{
				for (unsigned i = 0; i < ppu_oam_buffer_count; ++i)
					if (!ppu_oam_buffer[i].drawn && ppu_oam_buffer[i].x == ppu_horizontal.count)
						return;
			}
		}
	}
	const bool late_obj_match = !background_only && ppu_clocks.obj_enable_rise.take();

	// AROR removes the OBJ match from the VYBO/TYFA pixel gate
	// even if the transfer request is still in its final phase.
	if (!background_only && ppu_fetcher_sprite_active && ppu_obj_fetch_pin.level())
		return;

	if (ppu_pixel_fifo_occupancy == 0)
		return;

	// Dot-domain approximation of the next ROCO aperture: once
	// shifting can resume, the retained terminal comparison is replaced.
	ppu_window_terminal_match = false;

	if (!background_only && ppu_scx_discard_pending &&
		(!ppu_fetcher_window_pixels || ppu_window_terminal_latch))
	{
		unsigned early_scx = ppu_lcd_registers->scx & 7;
		if (cgb_fine_scx_until && cgb_fine_scx_until >= ppu_total_clocks) [[unlikely]]
			early_scx = cgb_fine_scx_value;
		if (ppu_fine_count == early_scx)
		{
			// The match opens the horizontal clock gate.
			ppu_scx_discard_pending = false;
		}
		else
		{
			ppu_trace("SCX_DROP", "FINE=%u TARGET=%u",
				static_cast<unsigned>(ppu_fine_count),
				static_cast<unsigned>(ppu_lcd_registers->scx & 7));

			// ROZE inhibits the ripple input at seven; PANY/SEKO
			// feed the PASO reset path. Quantize that terminal reset
			// to the end of the missed-match dot, not a free-running
			// eight-bit counter. The shifter's H clock stays held.
			if (ppu_fine_count == 7)
				ppu_fine_count = 0;
			else
				++ppu_fine_count;

			// At a raw-mode lead, the comparator observes the updated
			// fine counter before the next renderer step / CPU write.
			// Otherwise observe it at the next step's opening phase.
			if (ppu_horizontal.fine_compare_leads_shifter &&
				ppu_fine_count == (ppu_lcd_registers->scx & 7))
				ppu_scx_discard_pending = false;

			ppu_sprite_fifo[ppu_pixel_fifo_cursor] = {};
			--ppu_pixel_fifo_occupancy;
			ppu_pixel_fifo_cursor = (ppu_pixel_fifo_cursor + 1) % 16;
			return;
		}
	}

	// Window switch BEFORE sprite fetching.
	// CGB consumes the preceding WXY sample, including the sampled WX
	// range. A later WX write must not revoke the retained equality.
	// DMG keeps its original late-comparison and WX write aperture.
	if (!background_only && LCDC_WINDOW_ENABLE && !ppu_fetcher_window_pixels &&
		(hardware_is_cgb() ? ppu_window_previous_match :
			ppu_wy_before_hclk && ppu_lcd_registers->wx < LCD_PIXELS_WIDTH + 6 &&
			(ppu_shifter_pixel_x == (int16_t)ppu_lcd_registers->wx - 7 ||
			 (!ppu_wx_changed && ppu_window_previous_match &&
			  ppu_shifter_pixel_x == (int16_t)ppu_lcd_registers->wx - 6))))
	{
		ppu_window_select_request.sample();
		// Retain the previous startup delay calculation at match time.
		ppu_window_start_delay.sample(
			ppu_lcd_registers->wx == 0 &&
			(ppu_lcd_registers->scx & 7) != 0);
		return;
	}

	// A second WX comparison during an active window
	// can insert a blank pixel before the queued tile.
	if (!background_only && ppu_fetcher_window_pixels &&
		!ppu_window_start_pending &&
		ppu_fetcher_internal_clock == 0 &&
		ppu_pixel_fifo_occupancy == 8 &&
		ppu_shifter_pixel_x ==
		(int16_t)ppu_lcd_registers->wx - 7)
	{
		// Shift only the BG FIFO. Existing OBJ pixels must
		// retain their actual screen positions.
		for (uint8_t i = ppu_pixel_fifo_occupancy; i > 0; --i)
		{
			ppu_pixel_fifo[(ppu_pixel_fifo_cursor + i) % 16] =
				ppu_pixel_fifo[(ppu_pixel_fifo_cursor + i - 1) % 16];
			if (ppu_debug_active) [[unlikely]]
			{
				ppu_debug_fifo_sources[(ppu_pixel_fifo_cursor + i) % 16] =
					ppu_debug_fifo_sources[(ppu_pixel_fifo_cursor + i - 1) % 16];
			}
		}

		ppu_pixel_fifo[ppu_pixel_fifo_cursor].color = 0;
		ppu_pixel_fifo[ppu_pixel_fifo_cursor].from_sprite = false;
		if (ppu_debug_active) [[unlikely]]
		{
			ppu_debug_fifo_sources[ppu_pixel_fifo_cursor] = ppu_debug_source::blank;
		}

		ppu_pixel_fifo_occupancy++;
	}

	// Sprite fetching.
	if (!background_only && ppu_obj_fetch_pin.level() && ppu_oam_buffer_count > 0 &&
		ppu_obj_x_candidates.may_match(ppu_horizontal.count, late_obj_match))
	{
		for (uint8_t i = 0; i < ppu_oam_buffer_count; i++)
		{
			if (ppu_oam_buffer[i].drawn)
				continue;

			// The DMG X comparator is equality, not sprite coverage.
			// At a rising enable, the preceding H aperture may still
			// be observable at the CPU register-write boundary.
			if (ppu_oam_buffer[i].x == ppu_horizontal.count ||
				(late_obj_match && ppu_horizontal.count != 0 &&
					ppu_oam_buffer[i].x == ppu_horizontal.count - 1))
			{
				ppu_fetcher_sprite_alignment_clocks =
					ppu_get_sprite_alignment_penalty(
						ppu_oam_buffer[i].x);

				ppu_fetcher_last_sprite_x = ppu_shifter_pixel_x;

				const uint8_t bg_clock =
					ppu_fetcher_internal_clock;

				ppu_oam_sprite_fetcher_index = i;

				ppu_fetcher_sprite_active = true;
				// XANO's short H decode can reach WODU before the
				// longer sprite comparator path clears XENA. TARU
				// drives the asynchronous STAT wire, but VOGA samples
				// the settled stop signal. Quantize the propagation
				// pulse to the first OBJ selection at this H edge.
				// Further sprites at the same H do not clock XANO again.
				if (ppu_oam_buffer[i].x == ppu_horizontal.count &&
					ppu_horizontal.take_terminal_decode_edge() &&
					!dmg_modes.stop_mode3)
				{
					dmg_modes.stop_mode3 = true;
					ppu_check_stat_signal();
					dmg_modes.stop_mode3 = false;
					ppu_check_stat_signal();
				}


				// Enter the OBJ fetch immediately only if the BG
				// fetcher has already reached its alignment point.
				if (ppu_fetcher_sprite_alignment_clocks == 0)
				{
					ppu_fetcher_save_bg_state();

					ppu_fetcher_internal_clock = 0;
				}

				ppu_trace(
					"OBJ_START",
					"OAM=%u OAMX=%u ALIGN=%u BG_FETCH=%u",
					static_cast<unsigned>(
						ppu_oam_buffer[i].oam_id / 4),
					static_cast<unsigned>(ppu_oam_buffer[i].x),
					static_cast<unsigned>(
						ppu_fetcher_sprite_alignment_clocks),
					static_cast<unsigned>(bg_clock));

				return;
			}
		}
	}

	// Queue a visible pixel. Physical CGB captures the mixer-enable pins here;
	// palette data is still resolved at the final LCD aperture.
	if (ppu_shifter_pixel_x == -8)
		ppu_trace("SHIFT_START");

	if (ppu_shifter_pixel_x >= 0 &&
		ppu_shifter_pixel_x < LCD_PIXELS_WIDTH &&
		ppu_lcd_registers->ly < LCD_PIXELS_HEIGHT)
	{
		if (ppu_debug_active) [[unlikely]]
		{
			ppu_debug_latch_source = ppu_debug_fifo_sources[ppu_pixel_fifo_cursor];
		}
		const auto& obj = ppu_sprite_fifo[ppu_pixel_fifo_cursor];
		ppu_output_latch.capture({
			ppu_output_screen_index(ppu_lcd_registers->ly, ppu_shifter_pixel_x),
			uint8_t((background_only ? ppu_pixel_fifo[ppu_pixel_fifo_cursor].color & 3 :
				ppu_pack_pixel_signals(ppu_pixel_fifo[ppu_pixel_fifo_cursor].color,
					obj.color, obj.palette, obj.bg_priority)) |
				(hardware_is_cgb() ? (ppu_lcd_registers->control & 3) << 6 : 0)),
			uint8_t((ppu_pixel_fifo[ppu_pixel_fifo_cursor].color >> 2) |
				(background_only ? 0 : (obj.palette << 4)))
		});

	}

	// CGB samples WX at the predecessor pixel while the window enable
	// is asserted. DMG retains its original equality and late-enable gate.
	ppu_window_previous_match = !background_only &&
		(ppu_wy_before_hclk || (hardware_is_cgb() &&
			cgb_wy_readout() == ppu_lcd_registers->ly)) &&
		(hardware_is_cgb() ? LCDC_WINDOW_ENABLE && !ppu_fetcher_window_pixels &&
			ppu_lcd_registers->wx <= LCD_PIXELS_WIDTH + 6 &&
			ppu_shifter_pixel_x + 8 == ppu_lcd_registers->wx :
			ppu_shifter_pixel_x + 7 == ppu_lcd_registers->wx);
	// CGB WX=A6 starts a replacement fetch before the last visible
	// pixel. The M0 IRQ source asserts at the sampled H edge, but the
	// renderer and VRAM/OAM ownership must finish the window fetch.
	if (!background_only && ppu_window_previous_match && hardware_is_cgb() &&
		ppu_lcd_registers->wx == LCD_PIXELS_WIDTH + 6)
	{
		dmg_modes.stop_mode3 = true;
		ppu_check_stat_signal();
	}
	// Keep an unselected comparison's visible shift open until the
	// window-select gate settles. Do not defer the terminal pixel
	// or the independent WODU release edge of the shortened line.
	if (!background_only && !LCDC_WINDOW_ENABLE && !ppu_fetcher_window_pixels &&
		ppu_window_previous_match && ppu_output_latch.pending() &&
		ppu_lcd_registers->wx < LCD_PIXELS_WIDTH + 6 &&
		!(ppu_first_frame_after_lcd_enable && ppu_lcd_registers->ly == 0 &&
		  ppu_shifter_pixel_x == LCD_PIXELS_WIDTH - 3))
	{
		ppu_pending_window_shift.capture(write_aperture);
		return;
	}
	ppu_retire_shifter_edge(write_aperture);
}

void ppu_shifter_tick(bool write_aperture)
{
	ppu_shifter_tick_impl<false>(write_aperture);
}

static inline void ppu_begin_pixel_retirement()
{
	// Retire the window-start and OBJ signals, even for off-screen pixels.
	ppu_window_start_pending = false;
	ppu_sprite_fifo[ppu_pixel_fifo_cursor] = {};
}

static inline void ppu_advance_pixel_position(bool write_aperture)
{
	++ppu_shifter_pixel_x;
	// The XANO pulse must still be sampled on every retired H edge.
	ppu_horizontal.shift(write_aperture);
}

static inline void ppu_retire_pixel_fifo()
{
	--ppu_pixel_fifo_occupancy;
	ppu_pixel_fifo_cursor = (ppu_pixel_fifo_cursor + 1) % 16;
}

// Keep the infrequent terminal path out of the ordinary retirement
// path, as for the CPU/APU slow paths.
GOODBOY_NOINLINE
static void ppu_retire_exceptional_pixel(bool write_aperture)
{
	ppu_begin_pixel_retirement();

	// DMG terminal match occurs after the final visible pixel has been
	// selected. CGB handles WX=A6 as an ordinary window startup above.
	if (ppu_shifter_pixel_x + 7 == ppu_lcd_registers->wx &&
		ppu_shifter_pixel_x == LCD_PIXELS_WIDTH - 1 &&
		!hardware_is_cgb() && LCDC_WINDOW_ENABLE && ppu_window_y_triggered && !ppu_fetcher_window_pixels)
		++ppu_fetcher_window_line_counter;
	ppu_advance_pixel_position(write_aperture);
	// Independent DMA grant aperture, not STAT readout or renderer release.
	if (cgb_clock.native_mode && ppu_shifter_pixel_x == cgb_hdma_request_pixel)
		cgb_vram_dma_hblank();

	// XANO is decoded from H, not from the last visible pixel.
	// When the gate has released a deferred edge at a register write,
	// the local H edge leads the coarse renderer's final-pixel step.
	// WODU can assert here, but a matching OBJ still inhibits XENA.
	if (ppu_horizontal.write_aperture_edge &&
		ppu_horizontal.terminal_decode() && !dmg_modes.stop_mode3)
	{
		bool obj_match = false;
		if ((hardware_is_cgb() || LCDC_SPRITE_ENABLE) && ppu_obj_x_candidates.contains(ppu_horizontal.count))
			for (unsigned i = 0; i < ppu_oam_buffer_count; ++i)
				obj_match = (static_cast<unsigned>(obj_match) |
					static_cast<unsigned>(!ppu_oam_buffer[i].drawn &&
						ppu_oam_buffer[i].x == ppu_horizontal.count)) != 0;

		if (!obj_match)
		{
			dmg_modes.stop_mode3 = true;
			ppu_check_stat_signal();
			// The common VOGA sample will release XYMU and the OAM
			// data latch on the next local oscillator step.
			dmg_modes.events.schedule(ppu_mode_event::mode3_release, 1);
		}
	}

	ppu_retire_pixel_fifo();

	// WODU is independent of the XYMU mode-3 readout. The coarse
	// startup quantization retains the established first-line fetch edge.
	if (ppu_first_frame_after_lcd_enable &&
		ppu_lcd_registers->ly == 0 &&
		ppu_shifter_pixel_x == static_cast<int16_t>(LCD_PIXELS_WIDTH) - 2 &&
		!(hardware_is_cgb() && ppu_lcd_registers->wx == LCD_PIXELS_WIDTH + 6 && LCDC_WINDOW_ENABLE &&
			(ppu_window_y_triggered || cgb_wy_readout() == ppu_lcd_registers->ly)))
	{
		dmg_modes.stop_mode3 = true;
		// VOGA samples WODU on the following local oscillator step.
		// On the shortened startup line the raw bus/mode release can
		// precede the renderer's final-pixel retirement. Use the same
		// XYMU/OAM release event as on ordinary lines.
		dmg_modes.events.schedule(ppu_mode_event::mode3_release, 1);
		ppu_check_stat_signal();
	}

	// End of scanline.
	if (ppu_shifter_pixel_x == 160)
	{
		ppu_shifter_pixel_x = -8;
		ppu_horizontal.reset();

		ppu_pixel_fifo_cursor = 0;
		ppu_pixel_fifo_occupancy = 0;

		ppu_fetcher_internal_x_pos = 0;
		ppu_fetcher_internal_clock = 0;
		ppu_fetcher_first_scanline_steps = true;

		// DMG's terminal comparison is separate from the shifter reset
		// and can retain selection into the following scanline.
		// CGB completes its terminal window startup on this scanline.
		ppu_window_reselected_before_hreset = false;
		ppu_window_terminal_match = !hardware_is_cgb() && ppu_window_y_triggered &&
			ppu_lcd_registers->wx == LCD_PIXELS_WIDTH + 6;
		ppu_window_terminal_latch = LCDC_WINDOW_ENABLE && ppu_window_terminal_match;
		if (ppu_window_terminal_latch)
			++ppu_fetcher_window_line_counter;
		ppu_fetcher_window_pixels = false;

		// WODU rises at the fetch/shift completion boundary. The
		// renderer transition evaluates the new independent STAT wire.
		dmg_modes.stop_mode3 = true;
		// VOGA samples the WODU edge on the local oscillator and resets
		// XYMU. Quantize the ~0.45T separation onto the following tick.
		if (ppu_first_frame_after_lcd_enable && ppu_lcd_registers->ly == 0)
		{
			const bool falling = dmg_modes.mode3;
			dmg_modes.mode3 = false;
			ppu_cgb_render_release(falling);
		}
		else if (dmg_modes.mode3 && !dmg_modes.events.pending(ppu_mode_event::mode3_release))
			dmg_modes.events.schedule(ppu_mode_event::mode3_release, 1);
		ppu_set_lcd_mode(LCDS_MODE_0_H_BLANK);
	}
}

static inline void ppu_retire_shifter_edge(bool write_aperture)
{
	// Before x=157, no renderer-position terminal event can occur.
	// A CPU write aperture may lead H independently of that position.
	if (ppu_shifter_pixel_x < LCD_PIXELS_WIDTH - 3 &&
		!write_aperture && !ppu_horizontal.write_aperture_edge)
	{
		ppu_begin_pixel_retirement();
		ppu_advance_pixel_position(false);
		ppu_retire_pixel_fifo();
		return;
	}

	ppu_retire_exceptional_pixel(write_aperture);
}

#if !CORE_PPU_PIXEL_TRACE
// Given a non-empty FIFO throughout, a held fetch at phase 6 cannot
// push a row. Its H address setup, low/high data captures and phase-4
// address sample can therefore run directly, in original phase order.
// SCX/SCY/LCDC and VRAM cannot change within the certified window.
static inline void ppu_fetcher_advance_bg_nonempty(unsigned clocks)
{
	// DMG-only transport: no physical CGB fetch aperture can be pending here.
	const unsigned begin = ppu_fetcher_internal_clock;
	if (begin >= 6) return;
	const unsigned end = std::min(begin + clocks, 6u);
	if (begin == 0)
		ppu_fetcher_begin_bg_map<false>();
	if (begin <= 1 && end > 1)
		ppu_fetcher_read_bg_map<false>();
	const bool sample_low = begin <= 3 && end > 3;
	if (sample_low)
	{
		ppu_fetcher_sample_bg_plane_address<false>();
		ppu_fetcher_read_bg_plane<false>(false);
	}
	const bool sample_middle = begin <= 4 && end > 4;
	if (sample_middle && !sample_low)
		ppu_fetcher_sample_bg_plane_address<false>();
	if (end == 6)
	{
		const bool held = ppu_bg_high_address_held.take();
		if (!held && !sample_low && !sample_middle)
			ppu_fetcher_sample_bg_plane_address<false>();
		ppu_fetcher_read_bg_plane<false>(true);
	}
	ppu_fetcher_internal_clock = uint8_t(end);
}

// Every dot retires a visible, non-first BG pixel. Both previous LCD
// payloads may be live (including an OBJ or ST sample). Consume them at
// their respective logical apertures, using unchanged resolver logic.
// The two trailing payloads are reconstructed at the same boundaries.
// No intermediate pixel or peripheral state is observable by the CPU.
template<unsigned Clocks>
static inline void ppu_advance_fused_drawing()
{
	static_assert(Clocks == 2 || Clocks == 4);
	const unsigned cursor = ppu_pixel_fifo_cursor;
	const uint16_t screen = ppu_output_screen_index(ppu_lcd_registers->ly, ppu_shifter_pixel_x);
	const unsigned control = ppu_lcd_registers->control & 3;
	const unsigned enables = control << 6;
	ppu_sample_palette_output<true>();
	ppu_output_latch_data previous;
	if (ppu_output_latch.take(previous))
	{
		if (!hardware_is_cgb())
			previous.signals = uint8_t((previous.signals & 0x3f) | enables);
		ppu_resolve_palette_pixel<true>(previous);
	}

	const unsigned initial = ppu_pixel_fifo_occupancy;
	if (initial < Clocks)
	{
		// Admission proved that the first empty fetcher dot can insert
		// a complete tile. All preceding dots have an existing pixel.
		// Keep the address/plane captures at their original H apertures.
		if (initial)
		{
			ppu_fetcher_advance_bg_nonempty(initial);
			ppu_horizontal.count += initial;
		}

		// If the high plane is captured on the refill dot, retain the
		// original held-address logic. At phase 6 the complete row is
		// already waiting; this operation is then a no-op.
		ppu_fetcher_advance_bg_nonempty(1);
		ppu_fetcher_push_bg_row((cursor + initial) & 15);

		// The refill dot retires the first new pixel. The next tile's
		// address setup observes H after that retirement, not before.
		++ppu_horizontal.count;
		const unsigned remaining = Clocks - initial - 1;
		if (remaining)
			ppu_fetcher_advance_bg_nonempty(remaining);
		ppu_horizontal.count += remaining;

		// The retired old and newly inserted pixels occupy disjoint
		// ring slots (initial < 4, row size 8, ring size 16). Preserve
		// them until LCD output below consumes the logical span.
		// Account the full window once, after its output stages.
		ppu_pixel_fifo_occupancy += initial;
	}
	else
	{
		ppu_fetcher_advance_bg_nonempty(Clocks);
		ppu_horizontal.count += Clocks;
	}
	// The existing BG certificate proves all OBJ pixels are empty.
	// The only nonzero writes to an OBJ slot also set a nonzero color;
	// all retirement/reset paths zero the whole slot. No need to clear it.
	const uint8_t* shades = ppu_palette_shades + ((control & 1) ? 4 : 0);
	if (cgb_clock.native_mode)
	{
		for (unsigned i = 0; i < Clocks - 2; ++i)
		{
			const uint8_t bg = ppu_pixel_fifo[(cursor + i) & 15].color;
			frame_pixels[screen + i] = bg & 3;
			cgb_frame_pixels[screen + i] = cgb_bg_palette.color(bg & 31);
		}
	}
	else if (hardware_is_cgb())
	{
		if (!(control & 1))
		{
			const uint8_t shade = ppu_palette_shades[4];
			std::fill_n(frame_pixels + screen, Clocks - 2, shade);
			std::fill_n(cgb_frame_pixels + screen, Clocks - 2, cgb_compat_colors[4 + shade]);
		}
		else
			for (unsigned i = 0; i < Clocks - 2; ++i)
			{
				const uint8_t shade = shades[ppu_pixel_fifo[(cursor + i) & 15].color & 3];
				frame_pixels[screen + i] = shade;
				cgb_frame_pixels[screen + i] = cgb_compat_colors[4 + shade];
			}
	}
	else
		for (unsigned i = 0; i < Clocks - 2; ++i)
			frame_pixels[screen + i] = shades[ppu_pixel_fifo[(cursor + i) & 15].color & 3];
	const uint8_t penultimate = ppu_pixel_fifo[(cursor + Clocks - 2) & 15].color;
	const uint8_t final = ppu_pixel_fifo[(cursor + Clocks - 1) & 15].color;
	lcd_palette_sample.capture({uint16_t(screen + Clocks - 2),
		uint8_t((penultimate & 3) | enables), uint8_t(penultimate >> 2)});
	ppu_output_latch.capture({uint16_t(screen + Clocks - 1),
		uint8_t((final & 3) | (hardware_is_cgb() ? enables : 0)),
		uint8_t(final >> 2)});

	// Ordinary H edges before XANO's first decode at 167. The span
	// excludes deferred CPU write apertures; each edge samples false.
	ppu_horizontal.terminal_decode_edge.clear();
	ppu_window_nunu_match = ppu_window_previous_match; // false under BG certificate
	ppu_window_previous_match = false;
	ppu_window_terminal_match = false;
	ppu_window_start_pending = false;
	ppu_shifter_pixel_x += Clocks;
	ppu_pixel_fifo_occupancy -= Clocks;
	ppu_pixel_fifo_cursor = (cursor + Clocks) & 15;
	ppu_scanline_dot += Clocks;
	ppu_total_clocks += Clocks;
#if CORE_TIMING_DEBUG
	timing_debug.ppu_clocks += Clocks;
	timing_debug.ppu_active_clocks += Clocks;
#endif
}

#endif
// A nonempty BG FIFO cannot insert another row. Transport only
// the live map/plane apertures; the held phases require no clock work.
// During this isolated window no DMA or CPU observer is present, and
// the fetcher observes master ticks, H/X and its own phase, not DIV,
// CPU edges, total PPU clocks or the raster-dot count.
#if !CORE_PPU_PIXEL_TRACE
static inline void ppu_advance_cgb_nonempty(unsigned clocks)
{
	const unsigned begin = ppu_fetcher_internal_clock;
	const unsigned live = begin < 6 ? std::min(clocks, 6u - begin) : 0;
	const uint64_t master = cgb_clock.master_ticks;
	const unsigned h = ppu_horizontal.count;
	const int x = ppu_shifter_pixel_x;
	for (unsigned i = 0; i < live; ++i)
	{
		if (begin + i == 2)
		{
			++ppu_fetcher_internal_clock;
			continue;
		}
		cgb_clock.master_ticks = master + 2 * (i + 1);
		ppu_horizontal.count = uint8_t(h + i);
		ppu_shifter_pixel_x = int16_t(x + i);
		ppu_fetcher_step_bg();
	}
	cgb_clock.master_ticks = master + 2 * clocks;
	ppu_horizontal.count = uint8_t(h + clocks);
	ppu_shifter_pixel_x = int16_t(x + clocks);
	ppu_pixel_fifo_occupancy -= clocks;
	ppu_pixel_fifo_cursor = (ppu_pixel_fifo_cursor + clocks) & 15;
}

// A chunk is at most one tile long. The previous LCD samples and
// the last two outgoing samples retain their own logical apertures.
template<bool Native, unsigned FixedClocks = 0>
static inline void ppu_advance_cgb_fused_chunk(unsigned count)
{
	const unsigned clocks = FixedClocks ? FixedClocks : count;
	const unsigned cursor = ppu_pixel_fifo_cursor;
	const uint16_t screen = ppu_output_screen_index(ppu_lcd_registers->ly, ppu_shifter_pixel_x);
	const unsigned enables = (ppu_lcd_registers->control & 3) << 6;
	ppu_output_latch_data previous;
	if constexpr (Native)
	{
		// The two old LCD payloads may still contain OBJ evidence.
		// Use the ordinary live native RGB555 mixer at both apertures.
		if (lcd_palette_sample.take(previous))
			ppu_resolve_cgb_pixel(previous);
		if (ppu_output_latch.take(previous))
			ppu_resolve_cgb_pixel(previous);
	}
	else
	{
		ppu_sample_palette_output<true, true>();
		if (ppu_output_latch.take(previous))
			ppu_resolve_palette_pixel<true, true>(previous);
	}

	const unsigned initial = ppu_pixel_fifo_occupancy;
	if (initial >= clocks)
		ppu_advance_cgb_nonempty(clocks);
	else
	{
		if (initial) ppu_advance_cgb_nonempty(initial);
		cgb_clock.master_ticks += 2;
		ppu_fetcher_step_bg();
		assert(ppu_pixel_fifo_occupancy == 8);
		++ppu_horizontal.count;
		++ppu_shifter_pixel_x;
		--ppu_pixel_fifo_occupancy;
		ppu_pixel_fifo_cursor = (ppu_pixel_fifo_cursor + 1) & 15;
		if (const unsigned remaining = clocks - initial - 1)
			ppu_advance_cgb_nonempty(remaining);
	}

	// At most one refill, using disjoint ring slots; the retired
	// pixels remain available until both output latches are rebuilt.
	for (unsigned i = 0; i + 2 < clocks; ++i)
	{
		if constexpr (Native)
		{
			// The BG certificate excludes all OBJ payloads. LCDC.0
			// only controls priority on native CGB; it does not blank
			// the BG. The FIFO carries its original palette and color.
			const uint8_t bg = ppu_pixel_fifo[(cursor + i) & 15].color;
			frame_pixels[screen + i] = bg & 3;
			cgb_frame_pixels[screen + i] = cgb_bg_palette.color(bg & 31);
		}
		else
		{
			const unsigned bg = (enables & 0x40) ? ppu_pixel_fifo[(cursor + i) & 15].color & 3 : 0;
			const auto color = ppu_compat_shades[4 + bg];
			frame_pixels[screen + i] = color.shade;
			cgb_frame_pixels[screen + i] = color.rgb;
		}
	}
	const uint8_t penultimate = ppu_pixel_fifo[(cursor + clocks - 2) & 15].color;
	const uint8_t final = ppu_pixel_fifo[(cursor + clocks - 1) & 15].color;
	lcd_palette_sample.capture({uint16_t(screen + clocks - 2),
		uint8_t((penultimate & 3) | enables), uint8_t(penultimate >> 2)});
	ppu_output_latch.capture({uint16_t(screen + clocks - 1),
		uint8_t((final & 3) | enables), uint8_t(final >> 2)});
}
#endif

// Both CGB operating modes retain the physical fetch apertures and
// the scheduler's original CPU/APU clocks; no DMG fetch shortcut.
// The terminal certificate ends before native HDMA's x=159 request.
template<bool Native>
static bool ppu_try_advance_cgb_fused_drawing(uint8_t clocks, unsigned opening_phase)
{
#if !CORE_PPU_PIXEL_TRACE
	if (ppu_debug_active || clocks < 2 || ppu_quiet_type != ppu_quiet_kind::drawing ||
		!ppu_quiet_span.covers(ppu_scanline_dot, clocks) ||
		!ppu_bg_quiet_span.covers(ppu_horizontal.count, clocks) ||
		ppu_pending_window_shift.pending() || ppu_horizontal.write_aperture_edge ||
		ppu_shifter_pixel_x < 1 || ppu_shifter_pixel_x + clocks > LCD_PIXELS_WIDTH - 3 ||
		unsigned(ppu_horizontal.count) + clocks >= 167 ||
		ppu_lcd_registers->ly >= LCD_PIXELS_HEIGHT)
		return false;
	const unsigned initial = ppu_pixel_fifo_occupancy;
	if (initial < clocks && unsigned(ppu_fetcher_internal_clock) + initial < 5)
		return false;

	const uint64_t master = cgb_clock.master_ticks;
	// For an odd opening half-dot the first raster edge is one
	// master tick away, rather than two. Seed the local transport
	// at the preceding dot coordinate, then restore the scheduler.
	if constexpr (Native)
	{
		assert(opening_phase == cgb_clock.dot_phase);
		cgb_clock.master_ticks -= opening_phase;
		cgb_clock.dot_phase = 0;
	}
	// Once the first refill succeeds, six fetch phases fit into the
	// eight-pixel row. Later refills cannot stall under this certificate.
	unsigned remaining = clocks;
	if constexpr (Native)
	{
		// Double speed commonly advances exactly two PPU dots per
		// CPU window. Resolve the two old LCD payloads and reconstruct
		// the trailing pair without a dynamic interior-pixel loop.
		if (remaining == 2)
		{
			ppu_advance_cgb_fused_chunk<true, 2>(2);
			remaining = 0;
		}
		else if (remaining == 4)
		{
			ppu_advance_cgb_fused_chunk<true, 4>(4);
			remaining = 0;
		}
	}
	if (remaining)
	{
		while (remaining > 8)
		{
			const unsigned n = remaining == 9 ? 7 : 8;
			ppu_advance_cgb_fused_chunk<Native>(n);
			remaining -= n;
		}
		ppu_advance_cgb_fused_chunk<Native>(remaining);
	}
	cgb_clock.master_ticks = master;
	if constexpr (Native) cgb_clock.dot_phase = uint8_t(opening_phase);
	ppu_scanline_dot += clocks;
	ppu_total_clocks += clocks;
	ppu_horizontal.terminal_decode_edge.clear();
	ppu_window_nunu_match = false;
	ppu_window_previous_match = false;
	ppu_window_terminal_match = false;
	ppu_window_start_pending = false;
#if CORE_TIMING_DEBUG
	timing_debug.ppu_clocks += clocks;
	timing_debug.ppu_active_clocks += clocks;
#endif
	return true;
#else
	return false;
#endif
}


bool ppu_try_advance_compat_fused_drawing(uint8_t clocks)
{
	return ppu_try_advance_cgb_fused_drawing<false>(clocks, 0);
}

bool ppu_try_advance_native_fused_drawing(uint8_t clocks, unsigned opening_phase)
{
	return ppu_try_advance_cgb_fused_drawing<true>(clocks, opening_phase);
}

#if !CORE_PPU_PIXEL_TRACE

static bool ppu_try_advance_drawing_span(uint8_t clocks)
{
	// H advances by at most one per dot, so the existing H certificate
	// can conservatively cover a CPU clock window. Keep terminal and
	// deferred write edges on the unchanged per-dot path.
	if (clocks < 2 || !ppu_bg_quiet_span.covers(ppu_horizontal.count, clocks) ||
		ppu_pending_window_shift.pending() || ppu_horizontal.write_aperture_edge ||
		ppu_shifter_pixel_x < 1 || ppu_shifter_pixel_x + clocks > LCD_PIXELS_WIDTH - 3 ||
		unsigned(ppu_horizontal.count) + clocks >= 167)
		return false;
	const unsigned occupancy = ppu_pixel_fifo_occupancy;
	if (ppu_lcd_registers->ly < LCD_PIXELS_HEIGHT &&
		(occupancy >= clocks ||
			((clocks == 2 || clocks == 4) &&
				unsigned(ppu_fetcher_internal_clock) + occupancy >= 5 &&
				!ppu_fetcher_blank_at(ppu_shifter_pixel_x + int(occupancy)))))
	{
		if (clocks == 2)
		{
			ppu_advance_fused_drawing<2>(); return true;
		}
		if (clocks == 4)
		{
			ppu_advance_fused_drawing<4>(); return true;
		}
	}
	// The existing dot operations remain in order. Even if the FIFO
	// stalls, the outer and inner certificates cover every H position.
	// APUs run after this PPU span using the original independent path.
	for (unsigned i = 0; i < clocks; ++i)
	{
		++ppu_total_clocks;
		ppu_sample_palette_output<true>();
		ppu_output_latch_tick();
		ppu_window_nunu_match = ppu_window_previous_match;
		ppu_fetcher_tick_impl<true>();
		ppu_shifter_tick_impl<true>(false);
		++ppu_scanline_dot;
	}
#if CORE_TIMING_DEBUG
	timing_debug.ppu_clocks += clocks;
	timing_debug.ppu_active_clocks += clocks;
#endif
	return true;
}
#endif

// All debug panels write through a pitch-aware, bounds-checked helper.
static void ppu_debug_put_pixel(
	void* pixels,
	int pitch,
	int x,
	int y,
	const SDL_Color& color,
	int width = VRAM_DEBUG_WIDTH,
	int height = PPU_DEBUG_HEIGHT)
{
	if (x < 0 || y < 0 || x >= width || y >= height)
		return;

	const uint32_t packed =
		((uint32_t)color.r << 24) |
		((uint32_t)color.g << 16) |
		((uint32_t)color.b << 8) |
		color.a;

	uint8_t* dst =
		static_cast<uint8_t*>(pixels) + y * pitch + x * 4;

	memcpy(dst, &packed, sizeof(packed));
}

// Match the LCD's full-range RGB555 expansion. All diagnostic reads are
// worker-owned snapshots, not guest VRAM/DMA bus accesses.
static SDL_Color ppu_debug_rgb555(uint16_t color)
{
	const auto expand = [](uint8_t v) { return uint8_t((v << 3) | (v >> 2)); };
	return {expand(color & 31), expand((color >> 5) & 31), expand((color >> 10) & 31), 255};
}

static uint16_t ppu_debug_tile_address(uint8_t tile)
{
	return LCDC_TILE_DATA_SELECT ? 0x8000 + tile * 16 :
		0x9000 + static_cast<int8_t>(tile) * 16;
}

static uint8_t ppu_debug_tile_pixel(uint16_t address, uint8_t row, uint8_t column, bool bank1 = false)
{
	const uint8_t* data = bank1 ? cgb_vram_bank1 + (address - 0x8000) + row * 2 :
		memory + address + row * 2;
	const uint8_t bit = 7 - column;
	return ((data[0] >> bit) & 1) | (((data[1] >> bit) & 1) << 1);
}

// In native mode the palette number comes from the BG/OBJ attributes.
// Compatibility mode uses BGP/OBP0/OBP1 to select shades from the locked
// firmware palettes, not native tile attributes.
static std::array<SDL_Color, 4> ppu_debug_tile_colors(uint8_t palette, bool obj = false)
{
	if (!hardware_is_cgb())
		return {ppu_gb_colors_grey[0], ppu_gb_colors_grey[1],
			ppu_gb_colors_grey[2], ppu_gb_colors_grey[3]};
	std::array<SDL_Color, 4> colors;
	if (cgb_clock.native_mode)
	{
		const auto& ram = obj ? cgb_obj_palette : cgb_bg_palette;
		for (unsigned color = 0; color < 4; ++color)
			colors[color] = ppu_debug_rgb555(ram.color(palette * 4 + color));
	}
	else
	{
		const unsigned bank = obj ? 2 + (palette & 1) : 1;
		const uint8_t reg = memory[0xFF46 + bank];
		for (unsigned color = 0; color < 4; ++color)
			colors[color] = ppu_debug_rgb555(cgb_compat_colors[bank * 4 + ((reg >> (color * 2)) & 3)]);
	}
	return colors;
}

struct ppu_debug_tile_palette
{
	uint8_t palette = 0;
	bool obj = false;
	bool referenced = false;
};

static std::array<ppu_debug_tile_palette, 384> ppu_debug_vram_palettes(bool bank1 = false)
{
	// A VRAM tile has no palette of its own. Use the first reference in the
	// active BG map, then the enabled window map, then visible OAM entries
	// for tiles not already mapped. Unreferenced tiles use BG palette 0.
	// Match references to the bank being decoded. In compatibility mode
	// the references all address bank 0, so bank 1 uses the fallback.
	std::array<ppu_debug_tile_palette, 384> palettes{};
	const auto assign = [&](unsigned tile, uint8_t palette, bool obj)
	{
		auto& entry = palettes[tile];
		if (!entry.referenced) entry = {palette, obj, true};
	};
	const auto scan_map = [&](uint16_t map)
	{
		for (unsigned i = 0; i < 1024; ++i)
		{
			const uint8_t attr = cgb_clock.native_mode ? cgb_vram_bank1[map - 0x8000 + i] : 0;
			if (bool(attr & 8) != bank1) continue;
			const unsigned tile = (ppu_debug_tile_address(memory[map + i]) - 0x8000) / 16;
			assign(tile, attr & 7, false);
		}
	};
	const uint16_t bg_map = LCDC_BG_TILE_MAP_SELECT ? 0x9C00 : 0x9800;
	scan_map(bg_map);
	const uint16_t window_map = LCDC_WINDOW_TILE_MAP_SELECT ? 0x9C00 : 0x9800;
	if (LCDC_WINDOW_ENABLE && window_map != bg_map) scan_map(window_map);
	if (LCDC_SPRITE_ENABLE)
	{
		const unsigned height = LCDC_SPRITE_SIZE ? 16 : 8;
		for (unsigned i = 0; i < 40; ++i)
		{
			const uint8_t* oam = memory + OBJECT_ATTRIBUTE_ADDRESS + i * 4;
			if (!oam[1] || oam[1] >= 168 || unsigned(oam[0]) + height <= 16 || oam[0] >= 160)
				continue;
			const uint8_t attr = oam[3];
			if ((cgb_clock.native_mode && (attr & 8)) != bank1) continue;
			const uint8_t palette = cgb_clock.native_mode ? attr & 7 : (attr >> 4) & 1;
			const unsigned tile = height == 16 ? oam[2] & 0xFE : oam[2];
			assign(tile, palette, true);
			if (height == 16) assign(tile + 1, palette, true);
		}
	}
	return palettes;
}

static void render_debug_vram(void* atlas, int pitch, bool bank1)
{
	// 384 raw tiles, 32 per row. The destination starts at the atlas
	// origin, with either the full diagnostic bitmap or compact pitch.
	using frame = ppu_debug_presentation_frame;
	const auto palettes = hardware_is_cgb() ? ppu_debug_vram_palettes(bank1) :
		std::array<ppu_debug_tile_palette, 384>{};
	for (uint16_t tile = 0; tile < 384; ++tile)
	{
		const auto& palette = palettes[tile];
		const auto colors = ppu_debug_tile_colors(palette.palette, palette.obj);
		for (uint8_t y = 0; y < 8; ++y)
		{
			for (uint8_t x = 0; x < 8; ++x)
			{
				const uint8_t color = ppu_debug_tile_pixel(0x8000 + tile * 16, y, x, bank1);
				ppu_debug_put_pixel(atlas, pitch, (tile % 32) * 8 + x,
					(tile / 32) * 8 + y, colors[color], frame::atlas_width, frame::atlas_height);
			}
		}
	}
}

static void render_debug_background(void* pixels, int pitch)
{
	// This is explicitly a snapshot of the current BG map and VRAM.
	const uint16_t map = LCDC_BG_TILE_MAP_SELECT ? 0x9C00 : 0x9800;
	for (uint8_t ty = 0; ty < 32; ++ty)
	{
		for (uint8_t tx = 0; tx < 32; ++tx)
		{
			const unsigned entry = map + ty * 32 + tx;
			const uint16_t address = ppu_debug_tile_address(memory[entry]);
			const uint8_t attr = cgb_clock.native_mode ? cgb_vram_bank1[entry - 0x8000] : 0;
			const auto colors = ppu_debug_tile_colors(attr & 7);
			for (uint8_t y = 0; y < 8; ++y)
			{
				for (uint8_t x = 0; x < 8; ++x)
				{
					const uint8_t color = ppu_debug_tile_pixel(address,
						attr & 0x40 ? 7 - y : y, attr & 0x20 ? 7 - x : x, attr & 8);
					ppu_debug_put_pixel(pixels, pitch, tx * 8 + x, ty * 8 + y,
						colors[color]);
				}
			}
		}
	}
}

static void render_debug_viewport(void* pixels, int pitch)
{
	// Current register-based outline only; it is not the raster history.
	const int scx = ppu_lcd_registers->scx;
	const int scy = ppu_lcd_registers->scy;
	const SDL_Color outline = { 255, 220, 0, 255 };
	for (int x = 0; x < (int)LCD_PIXELS_WIDTH; ++x)
	{
		ppu_debug_put_pixel(pixels, pitch, (scx + x) & 255, scy, outline);
		ppu_debug_put_pixel(pixels, pitch, (scx + x) & 255,
			(scy + LCD_PIXELS_HEIGHT - 1) & 255, outline);
	}
	for (int y = 0; y < (int)LCD_PIXELS_HEIGHT; ++y)
	{
		ppu_debug_put_pixel(pixels, pitch, scx, (scy + y) & 255, outline);
		ppu_debug_put_pixel(pixels, pitch, (scx + LCD_PIXELS_WIDTH - 1) & 255,
			(scy + y) & 255, outline);
	}
}

// Nearest-neighbor expansion across the complete diagnostic texture.
static constexpr unsigned ppu_debug_graph_dot(unsigned x)
{
	static_assert(VRAM_DEBUG_WIDTH >= 456, "The graph must preserve every raster dot");
	return x * 456 / VRAM_DEBUG_WIDTH;
}

static void render_debug_scroll(void* pixels, int pitch)
{
	for (uint16_t y = 0; y < 154; ++y)
	{
		for (unsigned x = 0; x < VRAM_DEBUG_WIDTH; ++x)
		{
			const ppu_debug_scroll_sample& sample =
				ppu_debug_scroll[y][ppu_debug_graph_dot(x)];

			SDL_Color color = { 16, 16, 16, 255 }; // Unobserved

			if (sample.flags & PPU_DEBUG_SCROLL_OBSERVED)
			{
				const bool write_x =
					(sample.flags & PPU_DEBUG_SCROLL_SCX) != 0;

				const bool write_y =
					(sample.flags & PPU_DEBUG_SCROLL_SCY) != 0;

				if (write_x && write_y)
					color = { 255, 255, 255, 255 };
				else if (write_x)
					color = { 0, 255, 255, 255 };
				else if (write_y)
					color = { 255, 160, 40, 255 };
				else
				{
					// Dim cyan and orange components encode the raw register
					// values; the bright markers identify actual bus writes.
					color = {
						(uint8_t)(24 + sample.scy / 3),
						(uint8_t)(24 + sample.scx / 3 + sample.scy / 5),
						(uint8_t)(24 + sample.scx / 3),
						255
					};
				}
			}

			ppu_debug_put_pixel(
				pixels, pitch, x, 646 + y, color
			);
		}
	}
}

static void render_debug_scroll_recent(
	debug_presentation_frame& frame,
	uint8_t channel,
	int y)
{
	const uint32_t count =
		ppu_debug_scroll_write_count[channel];

	char text[65] = {};

	int length = snprintf(
		text,
		sizeof(text),
		"%s %u:",
		channel == 0 ? "SCX" : "SCY",
		(unsigned)count
	);

	const uint32_t first = count > PPU_DEBUG_RECENT_SCROLL_WRITES
		? count - PPU_DEBUG_RECENT_SCROLL_WRITES : 0;

	for (uint32_t i = first; i < count; ++i)
	{
		if (length < 0 || length >= (int)sizeof(text) - 1)
			break;

		const ppu_debug_scroll_write& write =
			ppu_debug_recent_scroll
			[channel][i % PPU_DEBUG_RECENT_SCROLL_WRITES];

		length += snprintf(
			text + length,
			sizeof(text) - length,
			" %02X@%03u:%03u",
			(unsigned)write.value,
			(unsigned)write.line,
			(unsigned)write.dot
		);
	}

	frame.text(0, (float)y, "%s", text);
}

static SDL_Color ppu_debug_output_color(const ppu_debug_pixel& pixel, bool cgb)
{
	static const SDL_Color blank_palette[4] = {
		{ 225, 180, 90, 255 }, { 165, 125, 55, 255 },
		{ 100, 75, 35, 255 }, { 50, 35, 15, 255 }
	};
	switch (pixel.source)
	{
	case ppu_debug_source::bg:
		return cgb ? ppu_debug_rgb555(pixel.rgb555) : ppu_gb_colors_grey[pixel.shade & 3];
	case ppu_debug_source::window:
		return ppu_gb_colors_blue[pixel.shade & 3];
	case ppu_debug_source::obj:
		return cgb ? ppu_debug_rgb555(pixel.rgb555) : ppu_gb_colors_red[pixel.shade & 3];
	case ppu_debug_source::blank:
		return blank_palette[pixel.shade & 3];
	default:
		return {16, 16, 16, 255};
	}
}

static SDL_Color ppu_debug_obj_highlight(unsigned x, unsigned y, SDL_Color original)
{
	// Outline the actual visible OBJ source, not its OAM bounding box.
	// Never overwrite a BG/window pixel. Tint the entire visible OBJ in
	// warm red tones, preserving its captured shading and some game color.
	// Choose a high-contrast edge against the surrounding final sources.
	unsigned brightness = 0, count = 0;
	const auto neighbor = [&](int nx, int ny)
	{
		SDL_Color color = {16, 16, 16, 255};
		if (nx >= 0 && nx < int(LCD_PIXELS_WIDTH) && ny >= 0 && ny < int(LCD_PIXELS_HEIGHT))
		{
			const auto& pixel = ppu_debug_frame[ny * LCD_PIXELS_WIDTH + nx];
			if (pixel.source == ppu_debug_source::obj) return;
			color = ppu_debug_output_color(pixel, true);
		}
		brightness += 3 * unsigned(color.r) + 6 * unsigned(color.g) + color.b;
		++count;
	};
	neighbor(int(x) - 1, y);
	neighbor(int(x) + 1, y);
	neighbor(x, int(y) - 1);
	neighbor(x, int(y) + 1);
	if (count)
		return brightness >= 1280 * count ? SDL_Color{96, 0, 0, 255} :
			SDL_Color{255, 180, 112, 255};

	// Vary the tint with the original brightness so details within a
	// sprite remain visible instead of becoming a flat source mask.
	const unsigned shade = (3 * unsigned(original.r) + 6 * unsigned(original.g) + original.b) / 10;
	const unsigned red = 112 + 143 * shade / 255;
	const unsigned green = 12 + 160 * shade / 255;
	const unsigned blue = 8 + 104 * shade / 255;
	return {
		uint8_t((original.r + 5 * red) / 6),
		uint8_t((original.g + 5 * green) / 6),
		uint8_t((original.b + 5 * blue) / 6),
		255
	};
}

static void render_debug_output(void* pixels, int pitch)
{
	const bool cgb = hardware_is_cgb();
	for (unsigned y = 0; y < LCD_PIXELS_HEIGHT; ++y)
	{
		for (unsigned x = 0; x < LCD_PIXELS_WIDTH; ++x)
		{
			const auto& pixel = ppu_debug_frame[y * LCD_PIXELS_WIDTH + x];
			if (pixel.source == ppu_debug_source::unseen) continue;
			SDL_Color color = ppu_debug_output_color(pixel, cgb);
			if (cgb && pixel.source == ppu_debug_source::obj)
				color = ppu_debug_obj_highlight(x, y, color);
			ppu_debug_put_pixel(pixels, pitch, 256 + x, 112 + y, color);
		}
	}
}

static void render_debug_timing(void* pixels, int pitch)
{
	// Each column represents an observed dot in one physical scanline.
	static const SDL_Color colors[5] = {
		{ 16, 16, 16, 255 },    // Not observed
		{ 128, 128, 128, 255 }, // Mode 0: HBlank
		{ 0, 255, 255, 255 },   // Mode 1: VBlank
		{ 255, 255, 0, 255 },   // Mode 2: OAM
		{ 0, 255, 0, 255 }      // Mode 3: Drawing
	};

	for (uint16_t y = 0; y < 154; ++y)
	{
		for (unsigned x = 0; x < VRAM_DEBUG_WIDTH; ++x)
		{
			const unsigned dot = ppu_debug_graph_dot(x);
			ppu_debug_put_pixel(
				pixels, pitch, x, 272 + y,
				colors[ppu_debug_modes[y][dot]]
			);

			// The second graph has identical dot/physical-line coordinates.
			const uint8_t stat = ppu_debug_stat[y][dot];

			SDL_Color stat_color = { 16, 16, 16, 255 }; // Unobserved

			if (stat & PPU_DEBUG_STAT_OBSERVED)
			{
				const bool rise = (stat & PPU_DEBUG_STAT_RISE) != 0;
				const bool fall = (stat & PPU_DEBUG_STAT_FALL) != 0;

				if (rise && fall)
					stat_color = { 255, 64, 64, 255 };   // Both edges
				else if (rise)
					stat_color = { 255, 255, 255, 255 }; // STAT IRQ request
				else if (fall)
					stat_color = { 255, 176, 64, 255 };  // Falling edge
				else if (stat & PPU_DEBUG_STAT_HIGH)
					stat_color = { 208, 64, 208, 255 };  // High
				else
					stat_color = { 48, 48, 56, 255 };    // Low
			}

			ppu_debug_put_pixel(
				pixels, pitch, x, 458 + y, stat_color
			);
		}
	}
}

void render_debug()
{
	auto& mailbox = ppu_debug_presentation();
	auto& frame = mailbox.write();
	frame.begin(VRAM_DEBUG_WIDTH, PPU_DEBUG_HEIGHT, {16, 16, 16, 255}, true, hardware_is_cgb());
	void* pixels = frame.pixels.data();
	const int pitch = VRAM_DEBUG_WIDTH * 4;

	render_debug_background(pixels, pitch);
	render_debug_viewport(pixels, pitch);
	using ppu_frame = ppu_debug_presentation_frame;
	render_debug_vram(frame.pixels.data() + ppu_frame::atlas_y * pitch + ppu_frame::atlas_x * 4,
		pitch, false);
	if (frame.has_bank1())
		render_debug_vram(frame.bank1_tiles.data(), ppu_frame::atlas_width * 4, true);
	render_debug_output(pixels, pitch);
	render_debug_timing(pixels, pitch);
	render_debug_scroll(pixels, pitch);

	frame.set_color(255, 255, 255, 255);

	frame.text(
		0, 258, "BG map (yellow: viewport)");

	frame.text(
		256, 258, frame.has_bank1() ? "VRAM bank:" : "VRAM tiles snapshot");

	frame.text(
		256, 98,
		ppu_first_frame_after_lcd_enable
		? "FIFO output (LCD blank)"
		: "FIFO output / final source");

	frame.text(
		0, 430,
		"Internal PPU mode (456 x 154, scaled)");

	frame.text(
		0, 616,
		"Actual STAT IRQ line per dot (aligned to mode graph)");

	frame.text(
		0, 804,
		"Scroll register history (dim: values, bright: writes)");

	frame.text(
		0, 862,
		"LCDC:%02X STAT:%02X LY:%02X LYC:%02X SCX:%02X SCY:%02X",
		(unsigned)ppu_lcd_registers->control,
		(unsigned)ppu_lcd_registers->status,
		(unsigned)ppu_lcd_registers->ly,
		(unsigned)ppu_lcd_registers->lyc,
		(unsigned)ppu_lcd_registers->scx,
		(unsigned)ppu_lcd_registers->scy);

	frame.text(
		0, 874,
		"WX:%02X WY:%02X BGP:%02X OBP0:%02X OBP1:%02X",
		(unsigned)ppu_lcd_registers->wx,
		(unsigned)ppu_lcd_registers->wy,
		(unsigned)ppu_lcd_registers->bgp,
		(unsigned)ppu_lcd_registers->obp0,
		(unsigned)ppu_lcd_registers->obp1);

	// Pixel source legend.
	frame.set_color(200, 200, 200, 255);
	frame.text(424, 120, hardware_is_cgb() ? "BG (game)" : "BG");

	frame.set_color(90, 140, 255, 255);
	frame.text(424, 134, "Window");

	if (hardware_is_cgb())
		frame.set_color(255, 140, 96, 255);
	else
		frame.set_color(255, 90, 90, 255);
	frame.text(424, 148, hardware_is_cgb() ? "OBJ tint" : "OBJ");

	frame.set_color(225, 180, 90, 255);
	frame.text(424, 162, "Blank");

	if (ppu_debug_partial_capture)
		frame.text(424, 180, "Partial");

	// PPU mode legend.
	frame.set_color(128, 128, 128, 255);
	frame.text(0, 444, "0 HBlank");

	frame.set_color(0, 255, 255, 255);
	frame.text(104, 444, "1 VBlank");

	frame.set_color(255, 255, 0, 255);
	frame.text(208, 444, "2 OAM");

	frame.set_color(0, 255, 0, 255);
	frame.text(296, 444, "3 Drawing");

	// STAT signal legend.
	frame.set_color(120, 120, 130, 255);
	frame.text(0, 630, "Low");

	frame.set_color(208, 64, 208, 255);
	frame.text(56, 630, "High");

	frame.set_color(255, 255, 255, 255);
	frame.text(112, 630, "Rise (IRQ)");

	frame.set_color(255, 176, 64, 255);
	frame.text(216, 630, "Fall");

	frame.set_color(255, 64, 64, 255);
	frame.text(280, 630, "Both edges");

	// Scroll register legend.
	frame.set_color(0, 255, 255, 255);
	frame.text(0, 816, "SCX write");

	frame.set_color(255, 160, 40, 255);
	frame.text(104, 816, "SCY write");

	frame.set_color(255, 255, 255, 255);
	frame.text(208, 816, "Both");
	frame.text(280, 816, "Hex@line:dot");

	// Recent scroll register writes.
	frame.set_color(0, 255, 255, 255);
	render_debug_scroll_recent(frame, 0, 830);

	frame.set_color(255, 160, 40, 255);
	render_debug_scroll_recent(frame, 1, 842);

	mailbox.publish();
}


static void state_fields(state_archive& ar, ppu_horizontal_address_phases& v) { ar(v.count, v.address_h, v.fine_compare_leads_shifter, v.terminal_decode_edge, v.write_aperture_edge); }
static void state_fields(state_archive& ar, ppu_dmg_mode_signals& v) { ar(v.vbl, v.mode1, v.vclk, v.stop_mode3, v.oam_parsing, v.mode3, v.events); }
static void state_fields(state_archive& ar, ppu_oam_sram_row& v) { ar(v.bytes); }
static void state_fields(state_archive& ar, ppu_oam_sram_handoff& v) { ar(v.selected_rows, v.bit_lines, v.bit_lines_live, v.cpu_read_address, v.parser_release_address); }
static void state_fields(state_archive& ar, ppu_bus_clock_samples& v) { ar(v.render_before_dot, v.scan_before_dot, v.scan_two_dots_ago, v.sram, v.render_pair, v.obj_y_data, v.obj_x_data, v.release_read_latched, v.release_data); }
static void state_fields(state_archive& ar, ppu_clock_latches& v) { ar(v.sampled_mode, v.bus, v.lyc_source, v.source_pins, v.hclk_reset_phase, v.lyc_comparator, v.comparator_valid, v.obj_enable_rise); }
static void state_fields(state_archive& ar, ppu_cgb_lyc_irq_latch& v) { ar(v.source, v.target, v.captured_match, v.comparison, v.deadline, v.pending_rise); }
static void state_fields(state_archive& ar, cgb_palette_ram& v) { ar(v.bytes, v.index); }
static void state_fields(state_archive& ar, cgb_lcdc_fetch_select& v) { ar(v.ready_at, v.previous); }
static void state_fields(state_archive& ar, cgb_bg_high_select_state& v) { ar(v.ready_at, v.residue); }
static void state_fields(state_archive& ar, sprite_fifo_data& v) { ar(v.color, v.palette, v.bg_priority, v.sprite_x, v.oam_id); }
static void state_fields(state_archive& ar, ppu_output_latch_data& v) { ar(v.screen_index, v.signals, v.attributes); }
static void state_fields(state_archive& ar, ppu_cgb_bg_fetch_state& v) { ar(v.map_row_address, v.phase, v.tile_number, v.tile_data, v.bg_y, v.column, v.address_h, v.attributes, v.tileset, v.first_scanline_steps, v.high_address_held, v.high_select); }
static void state_fields(state_archive& ar, palette_transition& v) { ar(v.addr, v.bits); }
static void state_fields(state_archive& ar, oam_buffer_data& v) { ar(v.oam_id, v.drawn, v.x, v.row); }
static void state_fields(state_archive& ar, pixel_fifo_data& v) { ar(v.color, v.from_sprite); }

void ppu_state(state_archive& ar, lcd_presentation_frame* preview)
{
	lcd_presentation_frame local_displayed{};
	auto& displayed = preview ? *preview : local_displayed;
	if (ar.saving()) lcd_presentation().copy_latest(displayed);
	const auto display_fields = [&](state_archive& fields) {
		fields(displayed.blank, displayed.cgb_color, displayed.pixels, displayed.colors);
	};
	if (preview) ar.read_local(display_fields);
	else display_fields(ar);
	ar(ppu_total_clocks, ppu_fetcher_sprite_alignment_clocks, ppu_fetcher_saved_bg_clock, ppu_fetcher_saved_bg_tile_no, ppu_fetcher_tile_map_row_address);
	ar(ppu_fetcher_bg_y, ppu_horizontal, ppu_fetcher_saved_bg_tile_data, ppu_fetcher_last_sprite_x, ppu_final_vblank_line);
	ar(ppu_post_boot_vblank_tail, ppu_fetcher_bg_tileset, dmg_modes, ppu_clocks, cgb_lyc_irq);
	ar(cgb_stat_irq_aperture_active, cgb_stat_irq_boundary_pending, cgb_stat_irq_aperture_enables, frame_pixels, cgb_frame_pixels);
	ar(cgb_bg_palette, cgb_obj_palette, cgb_palette_release_at, cgb_lcd_started_double_speed);
	ar(cgb_render_cpu_hold_until, cgb_mode0_irq_ready, cgb_mode2_irq_lead, cgb_stat_line_tail, cgb_compat_stat_coincidence_tail);
	ar(cgb_fine_scx_value, cgb_fine_scx_until, cgb_opri, cgb_bg_attributes, cgb_saved_bg_attributes);
	ar(ppu_scanline_dot, ppu_first_frame_after_lcd_enable);
	ar.bounded(ppu_oam_buffer_count, uint8_t(10));
	ar(ppu_oam_buffer, ppu_fetcher_internal_clock, ppu_fetcher_sprite_active);
	ar.bounded(ppu_oam_sprite_fetcher_index, uint8_t(9));
	ar(ppu_fetcher_tile_no, ppu_fetcher_sprite_flags, ppu_bg_high_address_held, ppu_fetcher_window_pixels);
	ar(ppu_fetcher_internal_x_pos, ppu_fetcher_window_line_counter, ppu_window_start_pending, cgb_window_refill, cgb_wy_ready_at);
	ar(cgb_wy_previous, cgb_scy_ready_at, cgb_scy_previous, cgb_scx_map_ready_at, cgb_scx_map_previous);
	ar(cgb_lcdc_map_select, cgb_lcdc_data_select, cgb_tile_data_bus, cgb_bg_high_select, ppu_window_select_request);
	ar(ppu_window_previous_match, ppu_window_nunu_match, ppu_window_terminal_latch, ppu_window_terminal_match, ppu_window_reselected_before_hreset);
	ar(ppu_window_blank_suppressed, ppu_window_start_delay, ppu_previous_wx, ppu_wx_changed, ppu_fetcher_tile_data);
	ar.bounded(ppu_pixel_fifo_cursor, uint8_t(15));
	ar(ppu_pixel_fifo, ppu_output_latch, ppu_pending_window_shift, ppu_sprite_fifo);
	ar.bounded(ppu_pixel_fifo_occupancy, uint8_t(16));
	ar(ppu_fetcher_first_scanline_steps, cgb_retained_bg_fetch, ppu_shifter_pixel_x, ppu_fine_count);
	ar(ppu_scx_discard_pending, ppu_window_y_triggered, ppu_wy_sample, ppu_wy_before_hclk, ppu_ly_compare_input);
	ar(lcd_palette_sample, lcd_palette_transition, active_palette_transition, lcd_palette_line_writes, ppu_obj_size_pin);
	ar(cgb_obj_fetch_size_ready_at, cgb_obj_fetch_size_previous, cgb_obj_scan_large_dot, ppu_obj_fetch_pin);
	if (ar.loading())
	{
		// Rebuild combinational palette/OBJ lookup tables from the restored
		// hardware registers and the actual retained OAM selection.
		std::fill_n(cgb_compat_colors, 16, uint16_t(0));
		if (hardware_is_cgb() && !cgb_clock.native_mode)
			for (unsigned shade = 0; shade < 4; ++shade)
			{
				cgb_compat_colors[4 + shade] = cgb_bg_palette.color(shade);
				cgb_compat_colors[8 + shade] = cgb_obj_palette.color(shade);
				cgb_compat_colors[12 + shade] = cgb_obj_palette.color(4 + shade);
			}
		std::fill_n(ppu_palette_shades, 16, uint8_t(0));
		std::fill_n(ppu_compat_shades, 16, ppu_compat_shade{});
		extract_palette(0xFF47, background_palette);
		extract_palette(0xFF48, sprite_palette_0);
		extract_palette(0xFF49, sprite_palette_1);
		ppu_obj_x_candidates.clear();
		for (unsigned i = 0; i < ppu_oam_buffer_count; ++i)
			ppu_obj_x_candidates.add(ppu_oam_buffer[i].x);
		// No certificate or its probe schedule belongs to the file.
		ppu_quiet_span.invalidate();
		ppu_bg_quiet_span.invalidate();
		ppu_quiet_type = ppu_quiet_kind::blank;
		ppu_bg_next_probe = 0;
		if (hardware_is_sgb()) sgb::compose(displayed.sgb_colors);
		lcd_presentation().write() = displayed;
		lcd_presentation().publish();
		if (ppu_debug_active)
		{
			ppu_debug_clear_capture();
			ppu_debug_partial_capture = true;
		}
	}
}

void ppu_state_refresh_debug()
{
	if (ppu_debug_active) render_debug();
}
