#include "timing_debug.h"
#include "emulator_core.h"
#include "host_pacing.h"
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
// Remember a link even if it disconnects before the next host frame.
static bool core_frame_linked = false;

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
	link_bgb_open_from_environment();
	link_bgb_set_wait_callback(core_link_wait_events);
	core_frame_linked = link_bgb_connected;
	// Load the RTC at the emulation boundary, after host initialization.
	if (cart_has_rtc())
	{
		rtc_init();
		rtc_load();
	}
	core_frame_pacer.reset(host_frame_pacer::clock::now());
	while (!core_quit_requested)
	{
		if (link_bgb_connected)
			core_frame_linked = true;
		if (link_bgb_connected && link_bgb_poll_reply())
		{
			rtc_checkpoint();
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
	rtc_checkpoint();
	link_bgb_set_wait_callback(nullptr);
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
	SDL_Quit();
}

void core_on_frame()
{
	rtc_checkpoint();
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
	// BGB already synchronizes its peers. Do not accumulate catch-up debt
	// across a link wait, connection, or disconnection in this frame.
	const bool legacy = core_frame_linked || link_bgb_connected;
	const auto now = host_frame_pacer::clock::now();
	const auto target = core_frame_pacer.target(now, legacy);
	if (target > now)
	{
		core_sleep_until(target);
		rtc_pacing_complete(target);
	}
	core_frame_pacer.complete(host_frame_pacer::clock::now(), legacy);
	core_frame_linked = link_bgb_connected;
}

void core_advance_cpu_clocks(const uint8_t clocks)
{
	if (cpu_halt_count != 2)
	{
#if CORE_TIMING_DEBUG
		timing_debug.master_clocks += clocks;
#endif
		for (int c = 0; c < clocks; c++)
		{
			timer_advance_clocks();
			ppu_advance_clocks();
			apu_tick();
			dma_advance_clocks();
			serial_advance_clocks();
			if (link_bgb_connected)
				link_bgb_tick();
		}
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

	// The cartridge oscillator continues while the CPU is in HALT or STOP.
	rtc_advance_clocks(clocks, true);

	static uint32_t frame_clock_counter = 0;

	frame_clock_counter += clocks;

	if (frame_clock_counter >= host_frame_pacer::clocks_per_frame)
	{
		frame_clock_counter -= host_frame_pacer::clocks_per_frame;
		core_on_frame();
	}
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
		"GoodBoy"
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
	auto now = host_frame_pacer::clock::now();
	auto buffer = std::chrono::milliseconds(2);

	if (targetTime - now > buffer)
	{
		std::this_thread::sleep_until(targetTime - buffer);
	}

	while (host_frame_pacer::clock::now() < targetTime)
	{
		std::this_thread::yield();
	}
}
