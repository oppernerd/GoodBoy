#pragma once
#include "gfx.h"
#include "clock_phase.h"
#include "cpu_debugger.h"
#include "memory_debugger.h"
#include "input_movie.h"
#include <stdint.h>
#include <string>

// Low-level PPU pixel tracing remains a compile-time developer option.
#define CORE_PPU_PIXEL_TRACE 0
extern gfx_context* gfx_render_ctx;

// Main thread: initialize and release host resources.
int core_init();
void core_prepare_cartridge_input();
void core_prepare_cartridge_input(bool mbc7);
void core_frontend_input_release();
void core_host_set_recovery_overspeed(uint64_t percent);
bool core_frontend_present(bool force_redraw = false);
bool core_ppu_debug_visible();
bool core_set_ppu_debug_visible(bool visible);
bool core_apu_debug_visible();
bool core_set_apu_debug_visible(bool visible);
bool core_close_debug_window(SDL_WindowID id);
// Return true when a diagnostic control needs to wake the emulation worker.
bool core_handle_debug_window_event(const SDL_Event& event);
bool core_handle_imgui_debug_actions();
void core_release_host();
void core_present();
void core_request_quit();
bool core_quitting();
// Worker thread: hardware lifetime and execution.
void core_prepare_new_session(bool retain_idle_mobile = false);
// Verification is a one-shot, read-only host session, not a hardware mode.
void core_start(bool startup_link = true, std::string* errors = nullptr, bool verification = false);
void core_set_paused(bool paused);
// Worker only: empty session or native CGB, mutually exclusive with serial/IR endpoints.
bool core_mobile_connect(const std::string& server, std::string& error);
// Intentional offline host speed (1 = normal). Worker only.
bool core_set_fast_forward(unsigned speed, bool rtc_follows_speed);
// Worker-only preference; the default freezes the RTC during a pause.
void core_set_rtc_while_paused(bool enabled);
bool core_iterate();
// Attached printer only: read the existing completed-window dot position.
// During the final instruction of an iteration it may extend past one
// frame; the worker retires the frame after core_iterate() returns.
uint32_t core_printer_clock_position();
// Optional offline CPU debugger. The ordinary hot loop has no breakpoint
// checks. Step uses the same atomic CPU dispatch as normal execution.
bool core_iterate_debug(cpu_debug_breakpoints& debugger);
class debugger_trace;
bool core_iterate_debug(cpu_debug_breakpoints* debugger, memory_watchpoints* watches, debugger_trace* trace = nullptr);
void core_cpu_debug_snapshot(cpu_debug_snapshot& out);
std::optional<cpu_debug_run_target> core_cpu_debug_step_over_target();
bool core_cpu_debug_step(bool& retired, debugger_trace* trace = nullptr);
bool core_memory_debug_snapshot(memory_debug_snapshot& out);
struct debugger_memory_request;
struct debugger_memory_capture;
std::shared_ptr<const debugger_memory_capture> core_memory_debug_capture(const debugger_memory_request& request,
	const std::string& rom_key, const std::string& rom, std::string& error);
memory_debug_write_result core_memory_debug_write(uint16_t addr, uint8_t value, uint16_t bank = memory_debug_mapped_bank);
// A single normal host-frame boundary while manually paused/offline.
bool core_advance_frame();
// Worker-only rewind: record after a completed scheduler frame; restore
// only while offline, without dispatching guest clocks.
void core_rewind_configure(unsigned seconds);
void core_rewind_clear();
unsigned core_rewind_available();
bool core_rewind_record();
bool core_rewind_begin(bool restore_rtc);
bool core_rewind_step(unsigned frames = 1);
void core_rewind_end();
// Worker only: disconnected ROM, at a completed scheduler slice.
bool core_save_state(unsigned slot, bool load, bool restore_rtc, std::string& error);
// Worker-only read of the host archive, without restoring guest state.
namespace state_storage { struct slot_catalog; struct slot_key; }
state_storage::slot_catalog core_inspect_state_slots();
// Transfer one validated record, never capture or restore the live guest.
bool core_transfer_state(unsigned slot, bool importing, const std::filesystem::path& path,
	const state_storage::slot_key& expected, bool replace_confirmed, std::string& error);
// Host input movies reuse the ordinary guest state and input boundary.
input_movie::status core_movie_status();
bool core_movie_start(const std::filesystem::path& path, bool playback, std::string& error);
// Same playback admission and restoration, with an archive already read
// for command-line hardware selection. No second read or playback path.
bool core_movie_start(input_movie::recording&& movie, std::string& error, input_movie::verification_code& failure);
bool core_movie_stop(std::string& error);
void core_handle_event(const SDL_Event& event);
// Worker-only battery persistence, using the same writers as shutdown.
// Availability includes frame-boundary and forward-after-rewind checks.
bool core_battery_checkpoint_ready();
bool core_checkpoint_battery(std::string& error);
void core_shutdown(std::string* errors = nullptr);
void core_on_frame();
