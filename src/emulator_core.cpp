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
#include <windows.h>

uint16_t host_sync_dots;
gfx_context* gfx_debug_ctx = nullptr;
gfx_context* gfx_render_ctx = nullptr;
extern uint8_t cpu_halt_count;

bool core_quit_requested = false;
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

static bool core_link_wait_events(void*)
{
	if (core_quit_requested) return false;

	SDL_PumpEvents();
	if (SDL_HasEvent(SDL_EVENT_QUIT) ||
		SDL_HasEvent(SDL_EVENT_WINDOW_CLOSE_REQUESTED))
		core_quit_requested = true;

	return !core_quit_requested;
}

void core_run()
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
	core_frame_pacer.reset(host_frame_pacer::clock::now());
	while (!core_quit_requested)
	{
		if (link_bgb_connected && link_bgb_poll_reply())
		{
			if (core_cartridge_has_rtc) rtc_checkpoint();
			// Game Boy time is suspended at an instruction boundary.
			if (!core_link_wait_events(nullptr))
			{
				link_bgb_close();
				break;
			}

			// Optional host-only socket receive slice to avoid busy-spinning.
			// Wake as soon as the socket becomes readable.
			link_bgb_poll_reply(1);
			continue;
		}
		cpu_tick();
	}
	if (core_cartridge_has_rtc) rtc_checkpoint();
	link_bgb_set_wait_callback(nullptr);
	link_bgb_set_host_frame_pacing(false);
}

void core_shutdown()
{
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
	while (SDL_PollEvent(&gfx_render_ctx->event))
	{
		switch (gfx_render_ctx->event.type)
		{
		case SDL_EVENT_KEY_DOWN:
			core_on_key_press(gfx_render_ctx->event.key.scancode, true);
			break;
		case SDL_EVENT_KEY_UP:
			core_on_key_press(gfx_render_ctx->event.key.scancode, false);
			break;
		case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
			core_quit_requested = true;
			break;
		case SDL_EVENT_QUIT:
			core_quit_requested = true;
			break;

		default:
			break;
		}
	}
#if CORE_RENDER_PPU_DEBUG || CORE_RENDER_APU_DEBUG
	if (gfx_debug_ctx->window)
	{
		if (SDL_PollEvent(&gfx_debug_ctx->event) &&
			gfx_debug_ctx->event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED)
		{
			core_quit_requested = true;
		}
	}
#endif
	if (!core_quit_requested)
		link_bgb_poll_listener();
	// The heartbeat governs relative peer time. Ordinary linked frames
	// can still use the host deadline; do not repay actual network waits.
	const bool link_waited = link_bgb_take_host_wait();
	const bool legacy = link_waited ||
		(core_previous_linked != link_bgb_connected);
	const bool linked_before_wait = link_bgb_connected;
	const auto now = host_frame_pacer::clock::now();
	const auto target = core_frame_pacer.target(now, legacy);
	if (target > now)
	{
		core_sleep_until(target);
		if (core_cartridge_has_rtc) rtc_pacing_complete(target);
	}
	// Compare peer time after the ordinary host wait. Peer throttling
	// must not merely replace time the host would have slept anyway.
	if (!core_quit_requested && link_bgb_connected)
	link_bgb_pace_peer(apu_host_playback_wait_budget_ms());
	const bool peer_waited = link_bgb_take_host_wait();
	core_frame_pacer.complete(host_frame_pacer::clock::now(),
		legacy || peer_waited || linked_before_wait != link_bgb_connected);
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
