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

// Only callbacks publish host events. The emulation thread consumes
// them at the same frame boundary as the old event loop.
static std::atomic<bool> core_quit_requested{false};
static std::atomic<bool> core_redraw_requested{false};
struct core_key_event
{
	SDL_Scancode scancode;
	bool down;
};
static std::mutex core_input_mutex;
static std::vector<core_key_event> core_pending_keys;
static std::vector<core_key_event> core_frame_keys;

// Frame boundary and all guest state are owned by the worker.
static bool core_frame_completed = false;
static host_frame_pacer core_frame_pacer;
// Cartridge hardware is fixed for the duration of a run.
static bool core_cartridge_has_rtc = false;
// Already counts the cartridge oscillator's T-clocks, independent of CPU
// HALT/STOP. The RTC samples it on demand, not on each scheduling window.
static uint32_t frame_clock_counter = 0;
// Link state at the previous host frame.
static bool core_previous_linked = false;

bool core_init_gfx_contexts();
void core_on_key_press(SDL_Scancode sym, bool down);
void core_sleep_until(host_frame_pacer::clock::time_point targetTime);

// Main thread only: SDL video, native file picker and renderer creation.
// Cartridge initial loading is transferred to the worker before it starts.
int core_init()
{
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO))
        return -1;

    if (!cart_open_file())
    {
        SDL_Quit();
        return -1;
    }
    if (!core_init_gfx_contexts())
    {
        cart_close();
        core_release_host();
        return -1;
    }
    return 0;
}

void core_request_quit()
{
    core_quit_requested.store(true, std::memory_order_relaxed);
}

bool core_quitting()
{
    return core_quit_requested.load(std::memory_order_relaxed);
}

// Main thread only. Expose may be nested inside a native render/message
// call, so do not acquire a second consumer slot in a reentrant callback.
void core_present()
{
    static bool presenting = false;
    if (presenting || core_quitting()) return;
    presenting = true;
    const bool redraw = core_redraw_requested.exchange(false, std::memory_order_relaxed);
    ppu_present_frame(redraw);
#if CORE_RENDER_PPU_DEBUG || CORE_RENDER_APU_DEBUG
    gfx_present_debug(gfx_debug_ctx, redraw);
#endif
    presenting = false;
}

// After the worker has joined, or after partial host initialization.
void core_release_host()
{
    gfx_destroy(gfx_render_ctx);
    gfx_render_ctx = nullptr;
#if CORE_RENDER_PPU_DEBUG || CORE_RENDER_APU_DEBUG
    gfx_destroy(gfx_debug_ctx);
    gfx_debug_ctx = nullptr;
#endif
    SDL_Quit();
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
    case SDL_EVENT_WINDOW_EXPOSED:
        core_redraw_requested.store(true, std::memory_order_relaxed);
        break;
	case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
	case SDL_EVENT_QUIT:
		core_request_quit();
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

// Worker thread: all device initialization, guest clocks and persistence.
void core_start()
{
    if (cart_has_battery()) cart_load_sram();
    cart_print_info();
    memset(memory, 0, MEMORY_SIZE);
    memory_bus_init_wram();
    memory[ADDR_IO_IF] = 0x01;
    joypad_init();
    serial_init();
    dma_init();
    ppu_init();
    timer_init();
    apu_init();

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
}

// One frame or one bounded serial-reply service slice. The worker is
// independent of SDL's iteration cadence. Keep the existing precise
// instruction boundary and mandatory BGB waits.
bool core_iterate()
{
    core_frame_completed = false;
    while (!core_frame_completed && !core_quitting())
    {
        if (link_bgb_connected && link_bgb_poll_reply())
        {
            if (core_cartridge_has_rtc) rtc_checkpoint();
            if (!core_link_wait_events(nullptr))
            {
                link_bgb_close();
                break;
            }
            if (link_bgb_poll_reply(1))
                break;
            continue;
        }
        cpu_tick();
    }
    return !core_quitting();
}

void core_shutdown()
{
	// Finish the same RTC/serial boundary work formerly done by core_run.
	if (core_cartridge_has_rtc) rtc_checkpoint();
	link_bgb_set_wait_callback(nullptr);
	link_bgb_set_host_frame_pacing(false);
	link_bgb_close();
	apu_shutdown();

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
    // Link timing keeps the existing one-frame policy. The local worker
    // can retain up to 6 frames of recent lateness for bounded catch-up.
    const unsigned late_frames = linked_before_wait ? 1 : 6;
    auto target = core_frame_pacer.target(now, legacy, late_frames);
    if (!legacy && !linked_before_wait && target < now)
        target = core_frame_pacer.limit_recovery(now,
            std::chrono::milliseconds(apu_host_catchup_budget_ms()));
    if (target > now)
    {
        core_sleep_until(target);
        if (core_cartridge_has_rtc) rtc_pacing_complete(target);
    }
	// Compare peer time after the ordinary host wait. Peer throttling
	// must not merely replace time the host would have slept anyway.
	if (!core_quit_requested.load(std::memory_order_relaxed) && link_bgb_connected)
	link_bgb_pace_peer(apu_host_playback_wait_budget_ms());
	const bool peer_waited = link_bgb_take_host_wait();
	const bool reanchor = legacy || peer_waited || linked_before_wait != link_bgb_connected;
    core_frame_pacer.complete(host_frame_pacer::clock::now(), reanchor, late_frames);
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

bool core_init_gfx_contexts()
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

    if (!gfx_debug_ctx) return false;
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

    if (!gfx_render_ctx) return false;
	gfx_clear(gfx_render_ctx, COLOR_BLACK);
	gfx_update(gfx_render_ctx);
    return true;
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
	// The presentation thread no longer depends on this wait. Sleep
	// directly to the deadline when a precise timer is available, but
	// preserve the established packet servicing and pacing when linked.
	if (!link_bgb_connected && host_wait::shared_backend().allows_short_margin())
	{
		host_wait::sleep_until(targetTime);
		return;
	}

	static host_wait::adaptive_margin margin;
	host_wait::wait_until(targetTime, margin, [](host_wait::time_point wake) {
		// Keep servicing the peer during the blocking portion of a host wait.
		if (link_bgb_connected) link_bgb_service_until(wake);
	});
}
