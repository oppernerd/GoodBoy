#include "timing_debug.h"
#include "emulator_core.h"
#include "peripheral_clock.h"
#include "host_pacing.h"
#include "host_wait.h"
#include "rtc.h"
#include "cart.h"
#include "cpu.h"
#include "timer.h"
#include "interrupts.h"
#include "ppu.h"
#include "memory_bus.h"
#include "joypad.h"
#include "apu.h"
#include "dma.h"
#include "serial.h"
#include "link_bgb.h"
#include <chrono>
#include <thread>
#include <cstdlib>
#include <atomic>
#include <mutex>
#include <vector>
#include <windows.h>

uint16_t host_sync_dots;
gfx_context* gfx_debug_ctx = nullptr;
gfx_context* gfx_render_ctx = nullptr;
extern uint8_t cpu_halt_count;

// Only callbacks publish host events. The main/emulation thread consumes
// them at the same frame boundary as the old event loop.
static std::atomic<bool> core_quit_requested{false};
struct core_key_event
{
	SDL_Scancode scancode;
	bool down;
};
static std::mutex core_input_mutex;
static std::vector<core_key_event> core_pending_keys;
static std::vector<core_key_event> core_frame_keys;

// SDL can invoke an iteration while servicing a platform modal loop.
// Never enter a second CPU instruction on an already active call stack.
static bool core_iterating = false;
static bool core_frame_completed = false;
static bool core_frame_late = false;
// SDL normally calls iterate immediately after we return. A measurable
// gap means that the host has already paced this iteration (e.g. a
// native modal move/size timer). Only the unlinked host path uses it.
static bool core_callback_paced = false;
static host_frame_pacer::time_point core_callback_return{};

static host_frame_pacer core_frame_pacer;
// Cartridge hardware is fixed for the duration of a run.
static bool core_cartridge_has_rtc = false;
// Already counts the cartridge oscillator's T-clocks, independent of CPU
// HALT/STOP. The RTC samples it on demand, not on each scheduling window.
static uint32_t frame_clock_counter = 0;
// Link state at the previous host frame.
static bool core_previous_linked = false;

void core_init_gfx_contexts();
void core_on_key_press(SDL_Scancode sym, bool down);
void core_sleep_until(host_frame_pacer::clock::time_point targetTime);

int core_init()
{
	if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO))
	{
		return -1;
	}

	if (!cart_open_file()) // populates current_rom
	{
		return -1;
	}
	if (cart_has_battery())
	{
		cart_load_sram();
	}
	cart_print_info();

	core_init_gfx_contexts();
	memset(memory, 0, MEMORY_SIZE);
	memory_bus_init_wram();
	memory[ADDR_IO_IF] = 0x01;
	joypad_init();
	serial_init();
	dma_init();
	ppu_init();
	timer_init();
	apu_init();

	return 0;
}

void core_handle_event(const SDL_Event& event)
{
	switch (event.type)
	{
	case SDL_EVENT_KEY_DOWN:
	case SDL_EVENT_KEY_UP:
	{
		std::lock_guard<std::mutex> lock(core_input_mutex);
		core_pending_keys.push_back({event.key.scancode, event.type == SDL_EVENT_KEY_DOWN});
		break;
	}
	case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
	case SDL_EVENT_QUIT:
		core_quit_requested.store(true, std::memory_order_relaxed);
		break;
	default:
		break;
	}
}

static void core_apply_input()
{
	{
		std::lock_guard<std::mutex> lock(core_input_mutex);
		core_frame_keys.swap(core_pending_keys);
	}
	for (const auto& event : core_frame_keys)
		core_on_key_press(event.scancode, event.down);
	core_frame_keys.clear();
}

static bool core_link_wait_events(void*)
{
	// The exact-edge fallback must retain its CPU call stack. Do not
	// pump SDL here: SDL owns event delivery and a modal pump could
	// suspend the socket wait indefinitely. A delivered quit cancels it.
	return !core_quit_requested.load(std::memory_order_relaxed);
}

void core_start()
{
	cpu_reset();
	ppu_reset();
	apu_reset();
	link_bgb_set_host_frame_pacing(true);
	link_bgb_open_from_environment();
	link_bgb_set_wait_callback(core_link_wait_events);
	core_previous_linked = link_bgb_connected;
	link_bgb_take_host_wait();
	// Load the RTC at the emulation boundary, after host initialization.
	core_cartridge_has_rtc = cart_has_rtc();
	if (core_cartridge_has_rtc)
	{
		rtc_init();
		rtc_load();
		rtc_bind_frame_clock(frame_clock_counter);
	}
	const auto now = host_frame_pacer::clock::now();
	core_frame_pacer.reset(now);
	core_callback_return = now;
}

static void core_run_slice()
{
	// Normally one paced frame. If a modal callback arrived slightly
	// late, permit one additional frame, using the existing pacer's
	// deadline; never repay a full-frame stall or a real link wait.
	for (unsigned frame = 0; frame < 2; ++frame)
	{
		core_frame_completed = false;
		core_frame_late = false;
		while (!core_frame_completed && !core_quit_requested.load(std::memory_order_relaxed))
		{
			if (link_bgb_connected && link_bgb_poll_reply())
			{
				if (core_cartridge_has_rtc) rtc_checkpoint();
				if (!core_link_wait_events(nullptr))
				{
					link_bgb_close();
					return;
				}

				// The guest is stopped at an instruction boundary.
				// Service one bounded socket slice, then let SDL run.
				if (link_bgb_poll_reply(1))
					return;
				continue; // A ready reply must not wait for another callback.
			}
			cpu_tick();
		}
		if (!core_frame_late || core_quit_requested.load(std::memory_order_relaxed))
			return;
	}
}

bool core_iterate()
{
	if (core_iterating)
		return true;
	core_iterating = true;
	const auto now = host_frame_pacer::clock::now();
	core_callback_paced = !link_bgb_connected &&
		now - core_callback_return >= std::chrono::milliseconds(2);

	// Complete only the preceding frame's outstanding deadline.
	// Waiting before generation instead of afterwards lets SDL service
	// native timers during the remaining frame time. Never skip an
	// early callback: the next timer delivery might be late.
	const auto deadline = core_frame_pacer.deadline();
	if (deadline > now)
		core_sleep_until(deadline);
	core_run_slice();
	core_callback_return = host_frame_pacer::clock::now();
	core_iterating = false;
	return !core_quit_requested.load(std::memory_order_relaxed);
}

void core_shutdown()
{
	// Finish the same RTC/serial boundary work formerly done by core_run.
	if (core_cartridge_has_rtc) rtc_checkpoint();
	link_bgb_set_wait_callback(nullptr);
	link_bgb_set_host_frame_pacing(false);
	link_bgb_close();
	apu_shutdown();

	gfx_destroy(gfx_render_ctx);
#if CORE_RENDER_PPU_DEBUG || CORE_RENDER_APU_DEBUG
	gfx_destroy(gfx_debug_ctx);
#endif
	if (cart_has_battery())
	{
		cart_save_sram();
	}
	if (cart_has_rtc())
	{
		rtc_save();
	}
	cart_close(); // zeroes current_rom
	core_cartridge_has_rtc = false;
	SDL_Quit();
}

void core_on_frame()
{
	if (core_cartridge_has_rtc) rtc_checkpoint();
	core_apply_input();
	core_frame_completed = true;
	if (!core_quit_requested.load(std::memory_order_relaxed))
		link_bgb_poll_listener();
	// The heartbeat governs relative peer time. Ordinary linked frames
	// can still use the host deadline; do not repay actual network waits.
	const bool link_waited = link_bgb_take_host_wait();
	const bool legacy = link_waited ||
		(core_previous_linked != link_bgb_connected);
	const bool linked_before_wait = link_bgb_connected;
	const auto now = host_frame_pacer::clock::now();
	// A modal callback can arrive slightly more than one frame late.
	// Retain at most two frames of lateness in that case; ordinary
	// pacing, real link waits and full stalls keep their old semantics.
	const bool callback_paced = core_callback_paced &&
		!legacy && !link_bgb_connected;
	const unsigned late_frames = callback_paced ? 2 : 1;
	const auto target = core_frame_pacer.target(now, legacy, late_frames);
	const bool defer_wait = target > now && callback_paced &&
		!core_quit_requested.load(std::memory_order_relaxed);
	if (target > now)
	{
		if (!defer_wait)
			core_sleep_until(target);
		if (core_cartridge_has_rtc) rtc_pacing_complete(target);
	}
	// Compare peer time after the ordinary host wait. Peer throttling
	// must not merely replace time the host would have slept anyway.
	if (!core_quit_requested.load(std::memory_order_relaxed) && link_bgb_connected)
	link_bgb_pace_peer(apu_host_playback_wait_budget_ms());
	const bool peer_waited = link_bgb_take_host_wait();
	const bool reanchor = legacy || peer_waited || linked_before_wait != link_bgb_connected;
	core_frame_pacer.complete(defer_wait ? target :
		host_frame_pacer::clock::now(), reanchor, late_frames);
	// target() returns now on a full-frame stall. Only catch up a short
	// lateness, not a reset deadline or peer-induced suspension.
	core_frame_late = !reanchor && target < now;
	core_previous_linked = link_bgb_connected;
}

static void core_account_clocks(const uint8_t clocks, bool active)
{
    if (active)
    {
#if CORE_TIMING_DEBUG
		static uint32_t debug_clock_counter = 0;

		debug_clock_counter += clocks;

		if (debug_clock_counter >= 4194304)
		{
			debug_clock_counter -= 4194304;
			timing_debug_report();
		}
#endif
	}

	frame_clock_counter += clocks;

	if (frame_clock_counter >= host_frame_pacer::clocks_per_frame)
	{
		if (core_cartridge_has_rtc)
			rtc_frame_boundary(host_frame_pacer::clocks_per_frame);
		frame_clock_counter -= host_frame_pacer::clocks_per_frame;
		core_on_frame();
	}
}

template<typename Observe>
static void core_advance_cpu_clocks_impl(const uint8_t clocks, Observe observe)
{
    const bool active = cpu_halt_count != 2;
#if CORE_TIMING_DEBUG
    if (active) timing_debug.master_clocks += clocks;
#endif
    for (int c = 0; c < clocks; ++c)
    {
        clock_peripheral_tick(active, timer_advance_clocks,
            ppu_advance_clocks, apu_clock_tick, dma_advance_clocks,
            serial_advance_clocks, []() {
                if (link_bgb_connected) link_bgb_tick();
            }, observe);
    }
    core_account_clocks(clocks, active);
}

void core_advance_cpu_clocks(const uint8_t clocks)
{
    const bool active = cpu_halt_count != 2;
#if CORE_TIMING_DEBUG
    if (active) timing_debug.master_clocks += clocks;
#endif
    clock_peripheral_window(active, clocks, ppu_advance_clocks, []() {});
    core_account_clocks(clocks, active);
}

void core_advance_cpu_clock_phased(clock_phase_action action, void* context)
{
    core_advance_cpu_clocks_impl(1, [=](clock_phase phase) {
        action(context, phase);
    });
}

void core_init_gfx_contexts()
{
	const SDL_Color COLOR_BLACK = { 0, 0, 0, 0 };

#if CORE_RENDER_PPU_DEBUG || CORE_RENDER_APU_DEBUG

#if CORE_RENDER_PPU_DEBUG
	gfx_debug_ctx = gfx_init(
		VRAM_DEBUG_WIDTH,
		PPU_DEBUG_HEIGHT,
		"Debug"
	);
#else
	gfx_debug_ctx = gfx_init(
		VRAM_DEBUG_WIDTH,
		VRAM_DEBUG_HEIGHT,
		"Debug"
	);
#endif

	gfx_clear(gfx_debug_ctx, COLOR_BLACK);
	gfx_update(gfx_debug_ctx);

#endif

	gfx_render_ctx = gfx_init(
		LCD_PIXELS_WIDTH * PPU_RENDER_SCALE,
		LCD_PIXELS_HEIGHT * PPU_RENDER_SCALE,
		"GoodBoy",
		LCD_PIXELS_WIDTH,
		LCD_PIXELS_HEIGHT,
		true
	);

	gfx_clear(gfx_render_ctx, COLOR_BLACK);
	gfx_update(gfx_render_ctx);
}	

void core_on_key_press(SDL_Scancode sym, bool down)
{
	switch (sym)
	{
	case SDL_SCANCODE_A:
		on_joypad_button_a(down);
		break;
	case SDL_SCANCODE_S:
		on_joypad_button_b(down);
		break;
	case SDL_SCANCODE_RETURN:
		on_joypad_button_start(down);
		break;
	case SDL_SCANCODE_SPACE:
		on_joypad_button_select(down);
		break;
	case SDL_SCANCODE_RIGHT:
		on_joypad_dpad_right(down);
		break;
	case SDL_SCANCODE_LEFT:
		on_joypad_dpad_left(down);
		break;
	case SDL_SCANCODE_DOWN:
		on_joypad_dpad_down(down);
		break;
	case SDL_SCANCODE_UP:
		on_joypad_dpad_up(down);
		break;
	default:
		break;
	}
}

void core_sleep_until(host_frame_pacer::clock::time_point targetTime)
{
	static host_wait::adaptive_margin margin;
	host_wait::wait_until(targetTime, margin, [](host_wait::time_point wake) {
		// Keep servicing the peer during the blocking portion of a host wait.
		if (link_bgb_connected) link_bgb_service_until(wake);
	});
}
