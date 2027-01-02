#pragma once
#include "cart.h"
#include "link_bgb.h"
#include "link_ir.h"
#include "gb_printer.h"
#include "gb_mobile.h"
#include "cheats.h"
#include "input_movie.h"
#include "camera_album.h"
#include "cpu_debugger.h"
#include "memory_debugger.h"
#include "debugger_tools.h"
#include "host_serial_monitor.h"
#include "state_storage.h"
#include "battery_backup.h"
#include "host_battery_checkpoint.h"
#include <condition_variable>
#include <atomic>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

namespace host_config { class document; }

// Host-only messages. No SDL/UI thread reads mutable guest or socket state.
enum class frontend_action { load, close, reset, pause, resume, frame_advance, save_state, load_state, listen, connect, disconnect, cancel_listen,
	debug_pause, debug_resume, debug_step, breakpoint_add, breakpoint_remove, breakpoint_clear, memory_write, memory_watch_toggle, memory_watch_clear, printer_connect, printer_disconnect, printer_clear, ir_listen, ir_connect, ir_disconnect, mobile_connect, mobile_disconnect, mobile_configure, cheat_update, camera_album_snapshot, debug_symbols_set, debug_trace_start, debug_trace_stop, memory_watch_remove, memory_watch_goto, movie_record, movie_play, movie_stop, state_slots_snapshot, named_watch_set, named_watch_remove, named_watch_goto,
	memory_search_start, memory_search_refine, memory_search_clear, battery_backup, memory_capture, battery_checkpoint, state_slot_export, state_slot_import, debug_run_to, debug_step_over, debug_run_cancel };
struct frontend_state_transfer
{
	uint64_t generation = 0;
	unsigned slot = 0;
	state_storage::slot_key expected;
	bool replace_confirmed = false;
};
struct frontend_command
{
	frontend_action action;
	std::string value;
	hardware_request model = hardware_request::automatic;
	compatibility_request compatibility = compatibility_request::automatic;
	bool restore_rtc = false;
	uint16_t address = 0;
	uint8_t memory_value = 0;
	uint64_t memory_revision = 0;
	std::optional<gb_mobile_profile> mobile_profile;
	bool mobile_restore_defaults = false;
	std::shared_ptr<const cheats::configuration> cheat_base;
	std::optional<cheats::configuration> cheat_config;
	uint16_t debug_bank = memory_debug_mapped_bank;
	uint64_t debug_generation = 0;
	std::shared_ptr<const debugger_symbols> symbols;
	std::shared_ptr<const host_config::document> rom_configuration; // load/reset only
	bool explicit_hardware = false;
	std::optional<breakpoint_condition> condition;
	memory_search_mode search_mode = memory_search_mode::exact;
	std::optional<battery_backup::request> battery_request;
	std::optional<debugger_memory_request> capture_request;
	uint8_t capture_slot = 0;
	std::optional<frontend_state_transfer> state_transfer;
	std::string patch_path; // explicitly selected with a load command
};
struct frontend_status
{
	bool loaded = false, paused = false, busy = false, mbc7 = false, camera = false;
	bool manual_paused = false, preferences_open = false;
	bool native_cgb = false, double_speed = false;
	bool movie_supported = false;
	bool battery_checkpoint_ready = false;
	input_movie::status movie;
	unsigned fast_forward_speed = 1;
	bool fast_forward_requested = false;
	bool rewind_requested = false, rewinding = false;
	unsigned rewind_available = 0, rewind_speed = 1;
	hardware_model model = default_dmg_model;
	std::string path, error, notice;
	std::string rom_key; // immutable prepared ROM identity, not live flash contents
	std::string patch_path, persistence_path;
	link_bgb_info link;
	link_bgb_diagnostics link_diagnostics;
	link_ir_info ir;
	link_ir_diagnostics ir_diagnostics;
	bool ir_supported = false;
	bool printer_connected = false;
	gb_printer_diagnostics printer_diagnostics;
	const char* printer_event = "";
	gb_mobile_info mobile;
	gb_mobile_diagnostics mobile_diagnostics;
	gb_mobile_profile mobile_profile;
	std::shared_ptr<const cheats::configuration> cheat_config;
	std::shared_ptr<const camera_album::snapshot> camera_snapshot;
	std::shared_ptr<const state_storage::slot_catalog> state_slots;
	std::shared_ptr<const battery_backup::catalog> battery_catalog;
	uint8_t printer_status = 0;
	std::shared_ptr<const gb_printer_paper> printer_paper;
	cpu_debug_snapshot cpu_debug;
	memory_debug_snapshot memory_debug;
	std::array<std::shared_ptr<const debugger_memory_capture>, 2> memory_captures; // immutable host copies
	std::shared_ptr<const debugger_symbols> symbols;
	std::shared_ptr<const debugger_trace> trace_capture; // stopped, immutable
	bool trace_active = false;
	size_t trace_count = 0;
	uint64_t generation = 0;
	// Increment on each successful command, including repeated saves
	// to the same slot. The notice itself survives snapshot publication.
	uint64_t notice_serial = 0;
};

// Shared UI/worker eligibility; callers separately gate pending commands.
inline bool frontend_can_frame_advance(const frontend_status& status)
{
	return !status.movie.active() && status.loaded && status.paused && status.manual_paused && !status.preferences_open &&
		!status.printer_connected && !status.mobile.attached && status.ir.state == link_ir_state::disconnected && status.link.state == link_bgb_state::disconnected && !status.link.listener &&
		!status.link.reconnecting && !status.link.peer_paused;
}

inline bool frontend_can_fast_forward(const frontend_status& status)
{
	return !status.movie.active() && status.loaded && !status.paused && !status.preferences_open &&
		!status.printer_connected && !status.mobile.attached && status.ir.state == link_ir_state::disconnected && status.link.state == link_bgb_state::disconnected && !status.link.listener &&
		!status.link.reconnecting && !status.link.peer_paused;
}

inline bool frontend_link_offline(const frontend_status& status)
{
	return !status.printer_connected && !status.mobile.attached && status.ir.state == link_ir_state::disconnected && status.link.state == link_bgb_state::disconnected && !status.link.listener &&
		!status.link.reconnecting && !status.link.peer_paused;
}

inline bool frontend_can_checkpoint_battery(const frontend_status& status)
{
	return status.loaded && status.battery_checkpoint_ready && !status.movie.active() &&
		!status.preferences_open && status.fast_forward_speed == 1 && !status.fast_forward_requested &&
		!status.rewinding && !status.rewind_requested && frontend_link_offline(status);
}

// An empty frontend has no operating mode yet. Validate again at startup
// using the actual ROM and selected hardware, not the last loaded model.
inline bool frontend_mobile_supported(const frontend_status& status)
{
	return !status.loaded || status.native_cgb;
}

// A live snapshot is an explicit offline operation, never a mapped
// memory read or a request to stop playback/change RTC policy.
inline bool frontend_can_read_camera_album(const frontend_status& status)
{
	return !status.movie.active() && status.loaded && status.camera && !status.preferences_open &&
		status.fast_forward_speed == 1 && !status.fast_forward_requested &&
		!status.rewinding && !status.rewind_requested && frontend_link_offline(status);
}

inline bool frontend_cheats_active(const frontend_status& status)
{
	return status.cheat_config && status.cheat_config->active;
}

inline bool frontend_can_edit_cheats(const frontend_status& status)
{
	return !status.movie.active() && status.loaded && status.cheat_config && !status.preferences_open &&
		status.fast_forward_speed == 1 && !status.fast_forward_requested &&
		!status.rewinding && !status.rewind_requested && frontend_link_offline(status);
}

inline bool frontend_can_clear_printer(const frontend_status& status)
{
	return !status.movie.active() && !status.busy && !status.preferences_open &&
		status.fast_forward_speed == 1 && !status.fast_forward_requested &&
		!status.rewinding && !status.rewind_requested &&
		(status.printer_connected || frontend_link_offline(status));
}

inline bool frontend_is_cpu_debug_action(frontend_action action)
{
	return action == frontend_action::debug_pause || action == frontend_action::debug_resume ||
		action == frontend_action::debug_step || action == frontend_action::breakpoint_add ||
		action == frontend_action::breakpoint_remove || action == frontend_action::breakpoint_clear ||
		action == frontend_action::debug_symbols_set || action == frontend_action::debug_trace_start ||
		action == frontend_action::debug_trace_stop || action == frontend_action::debug_run_to ||
		action == frontend_action::debug_step_over || action == frontend_action::debug_run_cancel;
}

inline bool frontend_can_cpu_debug(const frontend_status& status)
{
	return !status.movie.active() && status.loaded && status.cpu_debug.visible && status.cpu_debug.available && !status.preferences_open &&
		status.fast_forward_speed == 1 && !status.fast_forward_requested &&
		!status.rewinding && !status.rewind_requested && frontend_link_offline(status);
}

inline bool frontend_can_cpu_step(const frontend_status& status)
{
	return frontend_can_cpu_debug(status) && status.paused && status.manual_paused;
}

inline bool frontend_valid_run_control(const frontend_status& status, const frontend_command& command)
{
	if (command.action != frontend_action::debug_run_to && command.action != frontend_action::debug_step_over &&
		command.action != frontend_action::debug_run_cancel) return true;
	if (command.debug_generation != status.generation) return false;
	if (command.action == frontend_action::debug_run_cancel) return true;
	if (!frontend_can_cpu_step(status) || status.cpu_debug.crashed) return false;
	if (command.action == frontend_action::debug_step_over) return status.cpu_debug.step_over_target.has_value();
	return command.debug_bank == memory_debug_mapped_bank ||
		(command.address < 0x8000 && command.debug_bank < status.cpu_debug.rom_bank_count);
}

inline bool frontend_is_memory_inspection_action(frontend_action action)
{
	return action == frontend_action::named_watch_set || action == frontend_action::named_watch_remove ||
		action == frontend_action::named_watch_goto || action == frontend_action::memory_search_start ||
		action == frontend_action::memory_search_refine || action == frontend_action::memory_search_clear ||
		action == frontend_action::memory_capture;
}

inline bool frontend_is_memory_debug_action(frontend_action action)
{
	return action == frontend_action::memory_write || action == frontend_action::memory_watch_toggle ||
		action == frontend_action::memory_watch_clear || action == frontend_action::memory_watch_remove ||
		action == frontend_action::memory_watch_goto || frontend_is_memory_inspection_action(action);
}

inline bool frontend_can_watch_memory(const frontend_status& status)
{
	return !status.movie.active() && status.loaded && status.memory_debug.visible && !status.preferences_open &&
		status.fast_forward_speed == 1 && !status.fast_forward_requested &&
		!status.rewinding && !status.rewind_requested && frontend_link_offline(status);
}

inline bool frontend_can_debug_memory(const frontend_status& status)
{
	return !status.movie.active() && status.loaded && status.paused && status.manual_paused && !status.preferences_open &&
		status.memory_debug.visible && status.memory_debug.available &&
		status.fast_forward_speed == 1 && !status.fast_forward_requested &&
		!status.rewinding && !status.rewind_requested && frontend_link_offline(status);
}

inline bool frontend_can_rewind(const frontend_status& status)
{
	return !status.movie.active() && status.loaded && !status.preferences_open && status.rewind_available &&
		status.fast_forward_speed == 1 && !status.fast_forward_requested && frontend_link_offline(status);
}

inline bool frontend_is_link_start(frontend_action action)
{
	return action == frontend_action::listen || action == frontend_action::connect;
}

inline bool frontend_is_movie_start(frontend_action action)
{
	return action == frontend_action::movie_record || action == frontend_action::movie_play;
}

inline bool frontend_can_start_movie(const frontend_status& status)
{
	return status.loaded && status.movie_supported && !status.movie.active() && !status.preferences_open &&
		status.fast_forward_speed == 1 && !status.fast_forward_requested &&
		!status.rewinding && !status.rewind_requested && !frontend_cheats_active(status) &&
		frontend_link_offline(status);
}

inline bool frontend_movie_allows(const frontend_status& status, frontend_action action)
{
	if (!status.movie.active()) return action != frontend_action::movie_stop;
	return action == frontend_action::movie_stop ||
		action == frontend_action::pause ||
		(action == frontend_action::resume && (status.movie.state == input_movie::mode::recording ||
			status.movie.state == input_movie::mode::playing));
}

// Backup commands are serialized with load/close on the existing worker.
// All file operations require an unloaded, disconnected local session.
inline bool frontend_can_manage_battery(const frontend_status& status)
{
	return !status.loaded && !status.movie.active() && !status.preferences_open &&
		status.fast_forward_speed == 1 && !status.fast_forward_requested &&
		!status.rewinding && !status.rewind_requested && frontend_link_offline(status);
}

inline bool frontend_is_state_action(frontend_action action)
{
	return action == frontend_action::save_state || action == frontend_action::load_state;
}

inline bool frontend_can_save_state(const frontend_status& status)
{
	return !status.movie.active() && status.loaded && !status.preferences_open &&
		!status.printer_connected && !status.mobile.attached && status.ir.state == link_ir_state::disconnected && status.link.state == link_bgb_state::disconnected && !status.link.listener &&
		!status.link.reconnecting && !status.link.peer_paused;
}

// Inspection is opt-in. Unlike a state operation, it must never stop
// fast-forward/rewind or wake a linked guest at a serial edge.
inline bool frontend_can_read_state_slots(const frontend_status& status)
{
	return frontend_can_save_state(status) && status.fast_forward_speed == 1 &&
		!status.fast_forward_requested && !status.rewinding && !status.rewind_requested;
}

inline bool frontend_is_state_transfer(frontend_action action)
{
	return action == frontend_action::state_slot_import || action == frontend_action::state_slot_export;
}

inline bool frontend_valid_state_transfer(const frontend_status& status, const frontend_command& command)
{
	if (!command.state_transfer || command.value.empty() || !status.state_slots || !status.state_slots->error.empty()) return false;
	const auto& transfer = *command.state_transfer;
	if (transfer.generation != status.generation || transfer.slot < 1 || transfer.slot > state_storage::slot_count) return false;
	const auto& slot = status.state_slots->slots[transfer.slot - 1];
	if (slot.key != transfer.expected) return false;
	return command.action == frontend_action::state_slot_import ?
		!slot.key.length || transfer.replace_confirmed : slot.health == state_storage::slot_health::present && slot.compatible;
}

class frontend_session
{
public:
	~frontend_session();
	bool start(std::optional<prepared_cartridge> initial = {}, std::filesystem::path mobile_profile_file = {},
		std::shared_ptr<const host_config::document> rom_configuration = {});
	// Uses the same worker and movie playback as the desktop. Joins at completion.
	static input_movie::verification_result verify_movie(prepared_cartridge cartridge, input_movie::recording movie);
	bool submit(frontend_command command);
	frontend_status status();
	// Host log access needs neither a guest command nor the session mutex.
	bool read_serial_monitor(host_serial_monitor::snapshot& out) { return serial_monitor_.read(out); }
	void clear_serial_monitor() { serial_monitor_.clear(); }
	// Drain acknowledged-by-main-thread file reports, even after stop().
	std::string take_file_errors();
	void notify_host_change();
	void set_preferences_open(bool open);
	void set_cpu_debugger_visible(bool visible);
	void set_memory_viewer_visible(bool visible);
	bool set_memory_viewer_address(uint16_t address, uint16_t bank = memory_debug_mapped_bank);
	bool set_cpu_disassembly_address(std::optional<uint16_t> address, uint16_t bank = memory_debug_mapped_bank,
		std::optional<uint64_t> generation = {});
	void set_rtc_while_paused(bool enabled);
	bool set_fast_forward(unsigned speed, bool rtc_follows_speed);
	void set_rewind_seconds(int seconds);
	void set_battery_checkpoint_seconds(int seconds);
	bool set_rewind(bool held, bool restore_rtc, unsigned speed);
	void stop();
private:
	bool start_worker(std::optional<prepared_cartridge> initial, std::filesystem::path mobile_profile_file,
		std::shared_ptr<const host_config::document> rom_configuration, std::optional<input_movie::recording> verification);
	void run(std::optional<prepared_cartridge> initial, std::filesystem::path mobile_profile_file,
		std::shared_ptr<const host_config::document> rom_configuration, std::optional<input_movie::recording> verification);
	void publish(bool instruction_boundary = true);
	void execute(frontend_command command);
	void launch(prepared_cartridge&& cartridge, bool command_line = false, bool reset = false,
		std::shared_ptr<const host_config::document> rom_configuration = {}, bool explicit_hardware = false);
	void close(bool command_line = false);
	void finish_debug_trace();
	void attach_printer();
	void detach_printer();
	void queue_file_errors(const std::string& errors);
	void sync_pause();
	void sync_fast_forward();
	void sync_rewind();
	void record_rewind();
	void service_battery_checkpoint();
	bool rewind_changed() const; // mutex held
	void service_pause_at_edge();
	bool pause_changed() const;
	std::mutex mutex_;
	std::condition_variable changed_;
	std::optional<frontend_command> pending_;
	std::thread worker_;
	frontend_status snapshot_, guest_;
	host_serial_monitor serial_monitor_; // bounded host log, independent of guest state
	gb_printer printer_; // worker only; paper snapshots are immutable
	cheats::storage cheat_storage_; // worker only; published lists are immutable
	std::string file_errors_;
	bool command_line_cartridge_ = false;
	bool startup_link_ = true;
	bool verification_only_ = false; // worker-owned
	input_movie::verification_result verification_result_; // read by caller only after join
	std::atomic<bool> cancel_link_wait_{false};
	std::atomic<bool> manual_requested_{false}, preferences_requested_{false};
	std::atomic<bool> rtc_pause_requested_{false};
	bool rtc_pause_applied_ = false;
	bool cpu_debugger_requested_ = false, cpu_debugger_reset_requested_ = false; // mutex protected
	std::optional<uint16_t> cpu_disassembly_requested_; // mutex protected
	uint16_t cpu_disassembly_bank_requested_ = memory_debug_mapped_bank; // mutex protected
	bool memory_viewer_requested_ = false; // mutex protected
	uint16_t memory_page_requested_ = 0, memory_bank_requested_ = memory_debug_mapped_bank; // mutex protected
	cpu_debug_breakpoints cpu_breakpoints_; // worker only
	memory_watchpoints memory_watches_; // worker only
	std::vector<named_memory_watch> named_watches_; // worker only
	memory_value_search memory_search_; // worker only
	std::shared_ptr<debugger_trace> trace_capture_; // mutable only on worker
	// Protected by mutex_; guest_.fast_forward_speed is worker-owned.
	unsigned fast_forward_requested_ = 1;
	bool fast_forward_rtc_requested_ = true;
	// Protected by mutex_; history and active restores are worker-owned.
	int rewind_seconds_requested_ = 0, rewind_seconds_applied_ = -1;
	std::atomic<int> battery_checkpoint_seconds_{0};
	host_battery_checkpoint battery_checkpoint_; // worker only
	bool rewind_requested_ = false, rewind_restore_rtc_requested_ = false;
	unsigned rewind_speed_requested_ = 1;
};
