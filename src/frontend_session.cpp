#include "host_console.h"
#include "host_file_error.h"
#include "debug_log.h"
#include "frontend_session.h"
#include <algorithm>
#include "emulator_core.h"
#include "memory_bus.h"
#include "state_storage.h"
#include "frontend_preferences.h"
#include "ppu.h"
#include "apu.h"
#include "cgb_clock.h"
#include "options.h"
#include "host_path.h"
#include "host_pacing.h"
#include "rewind_history.h"
#include "serial.h"
#include <chrono>
#include <cstdio>
#include <utility>
#include <system_error>

frontend_session::~frontend_session() { stop(); }

bool frontend_session::start(std::optional<prepared_cartridge> initial, std::filesystem::path mobile_profile_file,
	std::shared_ptr<const host_config::document> rom_configuration)
{
	return start_worker(std::move(initial), std::move(mobile_profile_file), std::move(rom_configuration), {});
}

bool frontend_session::start_worker(std::optional<prepared_cartridge> initial, std::filesystem::path mobile_profile_file,
	std::shared_ptr<const host_config::document> rom_configuration, std::optional<input_movie::recording> verification)
{
	try
	{
		serial_monitor_.clear();
		snapshot_.busy = initial.has_value();
		if (verification)
		{
			worker_ = std::thread([this, initial = std::move(initial), verification = std::move(verification)]() mutable {
				try { run(std::move(initial), {}, {}, std::move(verification)); }
				catch (const std::exception& error)
				{
					verification_result_.code = input_movie::verification_code::host_error;
					verification_result_.error = error.what();
					// Even cleanup after an unexpected host failure must
					// use the existing read-only shutdown path.
					try { if (guest_.loaded) close(true); }
					catch (const std::exception&) {}
					serial_set_output_callback(nullptr);
				}
			});
		}
		else
			worker_ = std::thread(&frontend_session::run, this, std::move(initial), std::move(mobile_profile_file), std::move(rom_configuration), std::nullopt);
		return true;
	}
	catch (const std::system_error& error)
	{
		if (verification_result_.model) verification_result_.error = error.what();
		else errorprintf("Could not start emulation worker: %s\n", error.what());
		return false;
	}
}

input_movie::verification_result frontend_session::verify_movie(prepared_cartridge cartridge, input_movie::recording movie)
{
	frontend_session session;
	session.verification_result_ = input_movie::describe_verification(movie);
	if (session.start_worker(std::move(cartridge), {}, {}, std::move(movie)))
		session.worker_.join(); // no quit request: let ordinary playback finish
	else if (session.verification_result_.error.empty())
		session.verification_result_.error = "Could not start emulation worker.";
	if (auto errors = session.take_file_errors(); !errors.empty())
	{
		if (session.verification_result_.success()) session.verification_result_.code = input_movie::verification_code::host_error;
		append_file_error(session.verification_result_.error, errors);
	}
	return std::move(session.verification_result_);
}

namespace
{
	bool listed_watch_action(frontend_action action)
	{
		return action == frontend_action::memory_watch_remove || action == frontend_action::memory_watch_goto;
	}
	bool listed_watch(const memory_debug_snapshot& view, const frontend_command& command)
	{
		return std::any_of(view.watchpoints.begin(), view.watchpoints.begin() + view.watchpoint_count,
			[&](const auto& w) { return w.address == command.address && w.bank == command.debug_bank; });
	}
	bool memory_debug_coordinate(const frontend_status& status, const frontend_command& command)
	{
		const auto& view = status.memory_debug;
		if (frontend_is_memory_inspection_action(command.action))
		{
			if (command.debug_generation != status.generation) return false;
			switch (command.action)
			{
			case frontend_action::named_watch_set:
				return (command.address & 0xFF00) == view.base && command.debug_bank == view.bank &&
					!command.value.empty() && command.value.size() <= 48 &&
					std::none_of(command.value.begin(), command.value.end(), [](unsigned char ch) { return ch < 32 || ch == 127; });
			case frontend_action::named_watch_goto:
			case frontend_action::named_watch_remove:
				return std::any_of(view.named_watches.begin(), view.named_watches.end(), [&](const auto& w) {
					return w.address == command.address && w.bank == command.debug_bank;
				});
			case frontend_action::memory_search_start:
				return command.search_mode == memory_search_mode::exact || command.search_mode == memory_search_mode::unknown;
			case frontend_action::memory_search_refine:
				return view.search && command.search_mode != memory_search_mode::unknown &&
					command.search_mode <= memory_search_mode::decreased;
			case frontend_action::memory_search_clear: return true;
			case frontend_action::memory_capture:
				return command.capture_slot < status.memory_captures.size() && command.capture_request &&
					command.capture_request->valid() && command.capture_request->bank == view.bank &&
					(view.bank == memory_debug_mapped_bank ||
					 memory_debug_region_at(command.capture_request->first) == memory_debug_region_at(view.base));
			default: return false;
			}
		}
		return listed_watch_action(command.action) ? listed_watch(view, command) :
			(command.address & 0xFF00) == view.base;
	}

	bool valid_breakpoint_request(const frontend_status& status, const frontend_command& command)
	{
		if (command.action != frontend_action::breakpoint_add && command.action != frontend_action::breakpoint_remove) return true;
		if (command.debug_generation && command.debug_generation != status.generation) return false;
		return command.action != frontend_action::breakpoint_add || !command.condition ||
			(command.debug_generation == status.generation && command.condition->valid());
	}

}

bool frontend_session::submit(frontend_command command)
{
	std::lock_guard<std::mutex> lock(mutex_);
	if (snapshot_.busy || pending_ || core_quitting() || !frontend_movie_allows(snapshot_, command.action)) return false;
	if (command.action == frontend_action::battery_backup)
	{
		if (!command.battery_request || !frontend_can_manage_battery(snapshot_) || preferences_requested_)
			return false;
		pending_ = std::move(command);
		snapshot_.busy = true;
		changed_.notify_one();
		return true;
	}
	if (command.action == frontend_action::battery_checkpoint)
	{
		if (!frontend_can_checkpoint_battery(snapshot_) || preferences_requested_ ||
			fast_forward_requested_ > 1 || rewind_requested_) return false;
		pending_ = std::move(command);
		snapshot_.busy = true;
		changed_.notify_one();
		return true; // do not end rewind/fast-forward or change input/pause
	}
	if (frontend_is_movie_start(command.action) &&
		(!frontend_can_start_movie(snapshot_) || preferences_requested_ || rtc_pause_requested_ ||
		 fast_forward_requested_ > 1 || rewind_requested_)) return false;
	if (command.action == frontend_action::state_slots_snapshot || frontend_is_state_transfer(command.action))
	{
		if (!frontend_can_read_state_slots(snapshot_) || preferences_requested_ ||
			fast_forward_requested_ > 1 || rewind_requested_ ||
			(frontend_is_state_transfer(command.action) && !frontend_valid_state_transfer(snapshot_, command))) return false;
		pending_ = std::move(command);
		snapshot_.busy = true;
		changed_.notify_one();
		return true;
	}
	if (command.action == frontend_action::camera_album_snapshot)
	{
		if (!frontend_can_read_camera_album(snapshot_) || preferences_requested_ ||
			fast_forward_requested_ > 1 || rewind_requested_) return false;
		pending_ = std::move(command);
		snapshot_.busy = true;
		changed_.notify_one();
		return true;
	}
	if (frontend_is_cpu_debug_action(command.action) &&
		(!cpu_debugger_requested_ || !frontend_can_cpu_debug(snapshot_) || preferences_requested_ ||
		 rewind_requested_ || fast_forward_requested_ > 1 ||
		 (command.action == frontend_action::debug_step && !frontend_can_cpu_step(snapshot_)) ||
		 !valid_breakpoint_request(snapshot_, command) ||
		 !frontend_valid_run_control(snapshot_, command) ||
		 (command.action == frontend_action::debug_symbols_set && command.debug_generation != snapshot_.generation)))
		return false;
	if (frontend_is_memory_debug_action(command.action) &&
		(!memory_viewer_requested_ || !frontend_can_debug_memory(snapshot_) || !manual_requested_ ||
		 preferences_requested_ || rewind_requested_ || fast_forward_requested_ > 1 ||
		 command.memory_revision != snapshot_.memory_debug.revision ||
		 snapshot_.memory_debug.base != memory_page_requested_ || snapshot_.memory_debug.bank != memory_bank_requested_ ||
		 !memory_debug_coordinate(snapshot_, command) ||
		 (command.action == frontend_action::memory_write &&
		  snapshot_.memory_debug.permissions[command.address & 0xFF] != memory_debug_snapshot::writable) ||
		 (command.action == frontend_action::memory_watch_toggle &&
		  command.memory_value != memory_watch_read && command.memory_value != memory_watch_write)))
		return false;
	if (command.action == frontend_action::cheat_update &&
		(!command.cheat_config || !frontend_can_edit_cheats(snapshot_) || command.cheat_base != snapshot_.cheat_config ||
		 preferences_requested_ || fast_forward_requested_ > 1 || rewind_requested_)) return false;
	if (frontend_cheats_active(snapshot_) && (frontend_is_link_start(command.action) ||
		command.action == frontend_action::ir_listen || command.action == frontend_action::ir_connect ||
		command.action == frontend_action::printer_connect || command.action == frontend_action::mobile_connect)) return false;
	if (snapshot_.loaded && !hardware_has_link_port(snapshot_.model) &&
		(frontend_is_link_start(command.action) || command.action == frontend_action::printer_connect)) return false;
	if (frontend_is_link_start(command.action) &&
		(snapshot_.printer_connected || snapshot_.mobile.attached || snapshot_.ir.state != link_ir_state::disconnected || fast_forward_requested_ > 1 || snapshot_.fast_forward_speed > 1 ||
		 rewind_requested_ || snapshot_.rewinding)) return false;
	if (command.action == frontend_action::ir_listen || command.action == frontend_action::ir_connect)
	{
		if (!snapshot_.loaded || !snapshot_.ir_supported || !frontend_link_offline(snapshot_) ||
			snapshot_.paused || preferences_requested_ || manual_requested_ || fast_forward_requested_ > 1 ||
			snapshot_.fast_forward_speed > 1 || rewind_requested_ || snapshot_.rewinding) return false;
	}
	if (command.action == frontend_action::ir_disconnect && snapshot_.ir.state == link_ir_state::disconnected) return false;
	if (snapshot_.ir.state != link_ir_state::disconnected &&
		(command.action == frontend_action::load || command.action == frontend_action::reset)) return false;
	if (command.action == frontend_action::printer_connect &&
		(!frontend_link_offline(snapshot_) || preferences_requested_ || fast_forward_requested_ > 1 ||
		 snapshot_.fast_forward_speed > 1 || rewind_requested_ || snapshot_.rewinding)) return false;
	if (command.action == frontend_action::printer_disconnect && !snapshot_.printer_connected) return false;
	if (command.action == frontend_action::mobile_connect &&
		(!frontend_mobile_supported(snapshot_) || !frontend_link_offline(snapshot_) ||
		 preferences_requested_ || fast_forward_requested_ > 1 || snapshot_.fast_forward_speed > 1 ||
		 rewind_requested_ || snapshot_.rewinding)) return false;
	if (command.action == frontend_action::mobile_configure &&
		(!command.mobile_profile || !frontend_link_offline(snapshot_) || preferences_requested_ ||
		 fast_forward_requested_ > 1 || snapshot_.fast_forward_speed > 1 || rewind_requested_ || snapshot_.rewinding)) return false;
	if (command.action == frontend_action::mobile_disconnect && !snapshot_.mobile.attached) return false;
	if (command.action == frontend_action::printer_clear &&
		(!frontend_can_clear_printer(snapshot_) || preferences_requested_ || fast_forward_requested_ > 1 || rewind_requested_))
		return false;
	if (command.action == frontend_action::pause || command.action == frontend_action::resume)
	{
		if (!snapshot_.loaded || preferences_requested_) return false;
		const bool requested = command.action == frontend_action::pause;
		if (manual_requested_ == requested) return false;
		manual_requested_ = requested;
		rewind_requested_ = snapshot_.rewind_requested = false;
		fast_forward_requested_ = 1;
		snapshot_.fast_forward_requested = false;
		snapshot_.busy = true;
		changed_.notify_one();
		return true;
	}
	if (command.action == frontend_action::frame_advance &&
		(!frontend_can_frame_advance(snapshot_) || !manual_requested_ || preferences_requested_))
		return false;
	if (frontend_is_state_action(command.action) &&
		(!frontend_can_save_state(snapshot_) || preferences_requested_)) return false;
	// A paused exact-edge wait owns the live serial call stack.
	if (snapshot_.paused && snapshot_.link.state != link_bgb_state::disconnected &&
		(command.action == frontend_action::load || command.action == frontend_action::reset))
		return false;
	// A deliberate close/disconnect must be able to leave a stalled
	// peer gate or exact-edge byte wait. No other command interrupts it.
	if (command.action == frontend_action::disconnect || command.action == frontend_action::ir_disconnect || command.action == frontend_action::close)
		cancel_link_wait_.store(true, std::memory_order_relaxed);
	fast_forward_requested_ = 1;
	snapshot_.fast_forward_requested = false;
	rewind_requested_ = snapshot_.rewind_requested = false;
	pending_ = std::move(command);
	snapshot_.busy = true;
	changed_.notify_one();
	return true;
}

frontend_status frontend_session::status()
{
	std::lock_guard<std::mutex> lock(mutex_);
	return snapshot_;
}

std::string frontend_session::take_file_errors()
{
	std::lock_guard<std::mutex> lock(mutex_);
	std::string errors;
	errors.swap(file_errors_);
	return errors;
}

void frontend_session::queue_file_errors(const std::string& errors)
{
	if (errors.empty()) return;
	std::lock_guard<std::mutex> lock(mutex_);
	append_file_error(file_errors_, errors);
}

void frontend_session::set_preferences_open(bool open)
{
	std::lock_guard<std::mutex> lock(mutex_);
	preferences_requested_ = open;
	if (open)
	{
		rewind_requested_ = snapshot_.rewind_requested = false;
		fast_forward_requested_ = 1;
		snapshot_.fast_forward_requested = false;
	}
	changed_.notify_one();
}

void frontend_session::set_cpu_debugger_visible(bool visible)
{
	std::lock_guard<std::mutex> lock(mutex_);
	if (cpu_debugger_requested_ != visible)
	{
		cpu_debugger_reset_requested_ = true;
		cpu_disassembly_requested_.reset();
		cpu_disassembly_bank_requested_ = memory_debug_mapped_bank;
	}
	cpu_debugger_requested_ = visible;
	changed_.notify_one();
}

bool frontend_session::set_cpu_disassembly_address(std::optional<uint16_t> address, uint16_t bank,
	std::optional<uint64_t> generation)
{
	std::lock_guard<std::mutex> lock(mutex_);
	if (!cpu_debugger_requested_ || snapshot_.busy || pending_ ||
		!frontend_can_cpu_debug(snapshot_) || preferences_requested_ || rewind_requested_ ||
		fast_forward_requested_ > 1 || core_quitting() ||
		(generation && *generation != snapshot_.generation) ||
		(bank != memory_debug_mapped_bank && (!address || *address >= 0x8000 || bank >= snapshot_.cpu_debug.rom_bank_count)))
		return false;
	cpu_disassembly_requested_ = address;
	cpu_disassembly_bank_requested_ = bank;
	changed_.notify_one();
	return true;
}

void frontend_session::set_memory_viewer_visible(bool visible)
{
	std::lock_guard<std::mutex> lock(mutex_);
	if (memory_viewer_requested_ != visible) memory_bank_requested_ = memory_debug_mapped_bank;
	memory_viewer_requested_ = visible;
	changed_.notify_one();
}

bool frontend_session::set_memory_viewer_address(uint16_t address, uint16_t bank)
{
	std::lock_guard<std::mutex> lock(mutex_);
	if (!memory_viewer_requested_ || snapshot_.busy || pending_ ||
		!frontend_can_debug_memory(snapshot_) || !manual_requested_ || preferences_requested_ ||
		rewind_requested_ || fast_forward_requested_ > 1 || core_quitting())
		return false;
	// A physical selection is valid only within the published region.
	// Crossing to a different CPU window must start in mapped mode.
	const auto& view = snapshot_.memory_debug;
	if (bank != memory_debug_mapped_bank &&
		(memory_debug_region_at(address) != memory_debug_region_at(view.base) || !view.banks.contains(bank)))
		return false;
	memory_page_requested_ = address & 0xFF00;
	memory_bank_requested_ = bank;
	changed_.notify_one();
	return true;
}

void frontend_session::set_rtc_while_paused(bool enabled)
{
	std::lock_guard<std::mutex> lock(mutex_);
	rtc_pause_requested_ = enabled;
	changed_.notify_one();
}

bool frontend_session::set_fast_forward(unsigned speed, bool rtc_follows_speed)
{
	std::lock_guard<std::mutex> lock(mutex_);
	if (speed != 1 && (speed < unsigned(host_fast_forward_pacer::min_speed) ||
		speed > unsigned(host_fast_forward_pacer::max_speed) || snapshot_.busy || pending_ ||
		!frontend_can_fast_forward(snapshot_) || rewind_requested_ || snapshot_.rewinding || manual_requested_ || preferences_requested_ || core_quitting()))
		return false;
	fast_forward_requested_ = speed;
	fast_forward_rtc_requested_ = rtc_follows_speed;
	snapshot_.fast_forward_requested = speed > 1;
	changed_.notify_one();
	return true;
}

void frontend_session::sync_fast_forward()
{
	std::lock_guard<std::mutex> lock(mutex_);
	guest_.link = link_bgb_get_info();
	guest_.ir = link_ir_get_info();
	if (!frontend_can_fast_forward(guest_) || rewind_requested_ || guest_.rewinding || manual_requested_ || preferences_requested_ || pending_)
		fast_forward_requested_ = 1;
	if (guest_.loaded)
	{
		if (!core_set_fast_forward(fast_forward_requested_, fast_forward_rtc_requested_))
		{
			fast_forward_requested_ = 1;
			core_set_fast_forward(1, true);
		}
		guest_.fast_forward_speed = fast_forward_requested_;
	}
	else guest_.fast_forward_speed = 1;
	snapshot_.fast_forward_speed = guest_.fast_forward_speed;
	snapshot_.fast_forward_requested = fast_forward_requested_ > 1;
}

void frontend_session::set_rewind_seconds(int seconds)
{
	std::lock_guard<std::mutex> lock(mutex_);
	rewind_seconds_requested_ = std::clamp(seconds, 0, rewind_history::max_seconds);
	if (rewind_seconds_requested_ != rewind_seconds_applied_)
		rewind_requested_ = snapshot_.rewind_requested = false;
	changed_.notify_one();
}

void frontend_session::set_battery_checkpoint_seconds(int seconds)
{
	std::lock_guard<std::mutex> lock(mutex_);
	battery_checkpoint_seconds_.store(std::clamp(seconds, 0, host_battery_checkpoint::max_seconds),
		std::memory_order_relaxed);
	changed_.notify_one();
}

bool frontend_session::set_rewind(bool held, bool restore_rtc, unsigned speed)
{
	std::lock_guard<std::mutex> lock(mutex_);
	if (held && (speed < unsigned(host_fast_forward_pacer::min_speed) ||
		speed > unsigned(host_fast_forward_pacer::max_speed) ||
		!rewind_seconds_requested_ || snapshot_.busy || pending_ ||
		!frontend_can_rewind(snapshot_) || preferences_requested_ || core_quitting()))
		return false;
	rewind_requested_ = snapshot_.rewind_requested = held;
	rewind_restore_rtc_requested_ = restore_rtc;
	if (held) rewind_speed_requested_ = speed;
	changed_.notify_one();
	return true;
}

bool frontend_session::rewind_changed() const
{
	return rewind_requested_ != guest_.rewinding || rewind_seconds_requested_ != rewind_seconds_applied_;
}

void frontend_session::sync_rewind()
{
	std::lock_guard<std::mutex> lock(mutex_);
	guest_.link = link_bgb_get_info();
	guest_.ir = link_ir_get_info();
	const bool offline = frontend_link_offline(guest_);
	if (!guest_.loaded || !offline || preferences_requested_ || pending_ ||
		core_quitting() || pause_changed() || !rewind_seconds_requested_)
		rewind_requested_ = false;
	if (guest_.rewinding && !rewind_requested_)
	{
		core_rewind_end();
		guest_.rewinding = false;
		guest_.rewind_speed = 1;
	}
	if (rewind_seconds_requested_ != rewind_seconds_applied_)
	{
		core_rewind_configure(unsigned(rewind_seconds_requested_));
		rewind_seconds_applied_ = rewind_seconds_requested_;
	}
	if (!offline) core_rewind_clear();
	guest_.rewind_available = core_rewind_available();
	if (!guest_.rewinding && rewind_requested_)
	{
		if (frontend_can_rewind(guest_) && core_rewind_begin(rewind_restore_rtc_requested_))
		{
			guest_.camera_snapshot.reset();
			guest_.rewinding = true;
			guest_.rewind_speed = rewind_speed_requested_;
		}
		else rewind_requested_ = false;
	}
	snapshot_.rewind_requested = rewind_requested_;
	snapshot_.rewinding = guest_.rewinding;
	snapshot_.rewind_speed = guest_.rewind_speed;
	snapshot_.rewind_available = guest_.rewind_available;
}

void frontend_session::record_rewind()
{
	if (!guest_.printer_connected && !guest_.mobile.attached && !core_rewind_record())
		guest_.error = "Rewind history could not be allocated. Capture is disabled until a new ROM or preference change.";
}

bool frontend_session::pause_changed() const
{
	return guest_.manual_paused != manual_requested_ ||
		guest_.preferences_open != preferences_requested_ ||
		rtc_pause_applied_ != (!guest_.movie.active() && rtc_pause_requested_);
}

void frontend_session::sync_pause()
{
	sync_fast_forward();
	const bool rtc_policy = !guest_.movie.active() && rtc_pause_requested_;
	if (rtc_policy != rtc_pause_applied_)
	{
		core_set_rtc_while_paused(rtc_policy);
		rtc_pause_applied_ = rtc_policy;
	}
	const bool manual = guest_.loaded && manual_requested_;
	if (manual != guest_.manual_paused) guest_.error.clear();
	guest_.manual_paused = manual;
	guest_.preferences_open = preferences_requested_;
	const bool local = guest_.loaded && (guest_.manual_paused || guest_.preferences_open);
	link_bgb_set_local_paused(local);
	link_ir_set_local_paused(local);
	const bool paused = guest_.loaded && (local || link_bgb_peer_paused() || link_ir_get_info().peer_paused);
	if (paused != guest_.paused)
	{
		if (!paused) cpu_breakpoints_.begin_slice(); // clear completed host-only stop; retain persistent resume exemption
		core_set_paused(paused);
		guest_.paused = paused;
	}
}

// A serial-bit callback cannot unwind an unanswered edge. Keep its
// stack alive and service host-only events until all pause reasons clear.
void frontend_session::service_pause_at_edge()
{
	while (!core_quitting() && !cancel_link_wait_)
	{
		sync_pause();
		{
			std::lock_guard<std::mutex> lock(mutex_);
			if (guest_.paused && pending_ &&
				(pending_->action == frontend_action::load || pending_->action == frontend_action::reset ||
					pending_->action == frontend_action::frame_advance || frontend_is_state_action(pending_->action) ||
					pending_->action == frontend_action::state_slots_snapshot || frontend_is_state_transfer(pending_->action) ||
					frontend_is_cpu_debug_action(pending_->action) || frontend_is_memory_debug_action(pending_->action)))
			{
				const bool step = pending_->action == frontend_action::frame_advance;
				const bool state = frontend_is_state_action(pending_->action) || pending_->action == frontend_action::state_slots_snapshot ||
					frontend_is_state_transfer(pending_->action);
				const bool debug = frontend_is_cpu_debug_action(pending_->action);
				const bool memory_edit = frontend_is_memory_debug_action(pending_->action);
				pending_.reset();
				guest_.error = memory_edit ? "Disconnect the link before using memory debugger controls." :
					debug ? "Disconnect the link before using CPU execution controls." :
					state ? "Disconnect the link before using save states." :
					step ? "Disconnect the link before advancing a frame." :
					"Resume or disconnect the link before replacing the ROM.";
			}
		}
		publish(false); // a live serial callback is not an instruction boundary
		if (!guest_.paused) break;
		{
			std::unique_lock<std::mutex> lock(mutex_);
			changed_.wait_for(lock, std::chrono::milliseconds(2), [&]{
				return pause_changed() || core_quitting() || cancel_link_wait_;
			});
		}
		if (!core_quitting() && !cancel_link_wait_)
		{
			link_bgb_poll();
			link_ir_poll();
		}
	}
}

void frontend_session::notify_host_change()
{
	// Pair the request with the sleeping worker's condition-variable mutex.
	std::lock_guard<std::mutex> lock(mutex_);
	changed_.notify_one();
}

void frontend_session::stop()
{
	if (!worker_.joinable()) return;
	{
		// Pair the quit predicate with the condition-variable mutex so an
		// indefinitely sleeping empty frontend cannot miss the wakeup.
		std::lock_guard<std::mutex> lock(mutex_);
		core_request_quit();
	}
	changed_.notify_one();
	worker_.join();
}

void frontend_session::publish(bool instruction_boundary)
{
	guest_.movie = core_movie_status();
	guest_.battery_checkpoint_ready = instruction_boundary && guest_.loaded && core_battery_checkpoint_ready();
	if (guest_.loaded)
	{
		guest_.double_speed = cgb_clock.native_mode && cgb_clock.double_speed;
		guest_.native_cgb = cgb_clock.native_mode;
	}
	guest_.link = link_bgb_get_info();
	guest_.link_diagnostics = link_bgb_get_diagnostics();
	guest_.ir = link_ir_get_info();
	guest_.ir_diagnostics = link_ir_get_diagnostics();
	guest_.ir_supported = guest_.loaded && link_ir_supported();
	if (auto ir_error = link_ir_take_error(); !ir_error.empty()) guest_.error = std::move(ir_error);
	guest_.mobile = gb_mobile_get_info();
	guest_.mobile_diagnostics = gb_mobile_get_diagnostics();
	guest_.mobile_profile = gb_mobile_get_profile();
	guest_.printer_status = printer_.status();
	if (guest_.loaded && guest_.printer_connected) guest_.printer_diagnostics = printer_.diagnostics();
	guest_.printer_paper = printer_.paper();
	std::lock_guard<std::mutex> lock(mutex_);
	// A command can arrive while a completed frame is being published.
	guest_.busy = pending_.has_value() || pause_changed();
	guest_.fast_forward_requested = fast_forward_requested_ > 1;
	guest_.rewind_requested = rewind_requested_;
	guest_.rewind_available = core_rewind_available();
	if (cpu_debugger_reset_requested_)
	{
		cpu_breakpoints_.reset_stop();
		cpu_debugger_reset_requested_ = false;
	}
	guest_.cpu_debug.visible = cpu_debugger_requested_;
	guest_.cpu_debug.available = guest_.loaded && guest_.cpu_debug.visible &&
		instruction_boundary && frontend_link_offline(guest_);
	guest_.cpu_debug.disassembly_address = cpu_disassembly_requested_;
	guest_.cpu_debug.disassembly_bank = cpu_disassembly_bank_requested_;
	if (guest_.cpu_debug.available) core_cpu_debug_snapshot(guest_.cpu_debug);
	if (guest_.paused || !frontend_can_cpu_debug(guest_) || preferences_requested_ || guest_.cpu_debug.crashed)
		cpu_breakpoints_.cancel_temporary();
	if (trace_capture_ && (trace_capture_->full() || !frontend_can_cpu_debug(guest_) || preferences_requested_))
		finish_debug_trace();
	if (trace_capture_) guest_.trace_count = trace_capture_->rows().size();
	cpu_breakpoints_.publish(guest_.cpu_debug);
	auto& memory_view = guest_.memory_debug;
	if (memory_view.visible != memory_viewer_requested_) memory_watches_.reset_stop();
	memory_view.visible = memory_viewer_requested_;
	memory_view.base = memory_page_requested_;
	memory_view.bank = memory_bank_requested_;
	memory_view.available = instruction_boundary && memory_view.visible && guest_.loaded &&
		guest_.paused && guest_.manual_paused && !guest_.preferences_open &&
		!preferences_requested_ && !guest_.busy && guest_.fast_forward_speed == 1 &&
		!guest_.fast_forward_requested && !guest_.rewinding && !guest_.rewind_requested &&
		frontend_link_offline(guest_) && core_memory_debug_snapshot(memory_view);
	// A new publication invalidates any queued edit of an older page.
	if (memory_view.available) ++memory_view.revision;
	memory_watches_.publish(memory_view);
	// No sampling or scanning in the disabled/running path.
	memory_view.named_watches.clear();
	memory_view.search.reset();
	if (memory_view.available && !guest_.movie.active())
	{
		memory_view.named_watches = named_watches_;
		for (auto& watch : memory_view.named_watches)
		{
			uint8_t value = 0;
			if (memory_bus_debug_peek_bank(watch.address, watch.bank, value)) watch.value = value;
		}
		memory_view.search = memory_search_.results();
	}
	snapshot_ = guest_;
}

void frontend_session::attach_printer()
{
	// The worker owns both endpoints. No BGB callbacks can be active
	// here, including a listener or a reconnecting transport.
	printer_.reset_session(guest_.persistence_path.empty() ? guest_.path : guest_.persistence_path);
	guest_.printer_event = "Serial device attached";
	serial_set_console_output(false);
	serial_set_control_callback([](uint8_t control, uint8_t, void* context) {
		static_cast<gb_printer*>(context)->control(control, core_printer_clock_position());
	}, &printer_);
	serial_set_exchange_callback([](bool outgoing, void* context) {
		return static_cast<gb_printer*>(context)->exchange_bit(outgoing, core_printer_clock_position());
	}, &printer_);
}

void frontend_session::detach_printer()
{
	guest_.printer_diagnostics = printer_.diagnostics();
	guest_.printer_event = "Serial device detached";
	serial_set_exchange_callback(nullptr);
	serial_set_control_callback(nullptr);
	serial_set_console_output(true);
	printer_.reset_session();
}

void frontend_session::finish_debug_trace()
{
	if (!trace_capture_) return;
	guest_.trace_count = trace_capture_->rows().size();
	guest_.trace_capture = std::move(trace_capture_);
	guest_.trace_active = false;
}

void frontend_session::close(bool command_line)
{
	if (!guest_.loaded) return;
	battery_checkpoint_.reset_session();
	guest_.battery_checkpoint_ready = false;
	finish_debug_trace();
	guest_.trace_capture.reset();
	guest_.trace_count = 0;
	guest_.symbols.reset();
	cpu_breakpoints_.clear();
	memory_watches_.clear();
	named_watches_.clear();
	memory_search_.clear();
	{
		std::lock_guard<std::mutex> lock(mutex_);
		cpu_disassembly_requested_.reset();
		cpu_disassembly_bank_requested_ = memory_debug_mapped_bank;
		memory_bank_requested_ = memory_debug_mapped_bank;
	}
	core_rewind_end();
	core_rewind_clear();
	guest_.rewinding = false;
	guest_.rewind_speed = 1;
	core_set_fast_forward(1, true);
	guest_.fast_forward_speed = 1;
	if (guest_.paused) core_set_paused(false); // anchor a deliberate pause, no guest ticks
	std::string errors;
	link_ir_close();
	if (guest_.printer_connected) detach_printer();
	core_shutdown(command_line && !verification_only_ ? nullptr : &errors);
	cheat_storage_.close();
	guest_.cheat_config.reset();
	guest_.camera_snapshot.reset();
	guest_.state_slots.reset();
	// EEPROM is physical adapter data, not cartridge state. Flush only
	// after the core's existing RTC/shutdown checkpoint has completed.
	std::string mobile_error;
	if (!verification_only_ && !gb_mobile_flush_profile(mobile_error)) append_file_error(errors, mobile_error);
	guest_.mobile = gb_mobile_get_info();
	queue_file_errors(errors);
	command_line_cartridge_ = false;
	manual_requested_ = false;
	guest_.loaded = guest_.paused = guest_.manual_paused = guest_.mbc7 = guest_.camera = guest_.movie_supported = false;
	guest_.movie = {};
	guest_.native_cgb = guest_.double_speed = false;
	guest_.path.clear();
	guest_.patch_path.clear();
	guest_.persistence_path.clear();
	guest_.rom_key.clear();
	guest_.notice.clear();
	++guest_.generation;
}

void frontend_session::launch(prepared_cartridge&& cartridge, bool command_line, bool reset,
	std::shared_ptr<const host_config::document> rom_configuration, bool explicit_hardware)
{
	// Resolve against the very bytes cart_prepare validated, before the
	// previous cartridge is closed or a new RTC/frame epoch is started.
	const auto rom_key = frontend_preferences::rom_key(cartridge.bytes.data(), cartridge.bytes.size(),
		cartridge.gb_memory_map);
	if (rom_configuration && !explicit_hardware)
	{
		std::string ignored; // UI reports invalid groups when presenting the new ROM.
		const auto profile = frontend_preferences::read_rom(*rom_configuration, rom_key, ignored);
		const auto hardware = frontend_preferences::choose_hardware(profile,
			{cartridge.model, cartridge.compatibility}, false);
		cartridge.model = hardware.model;
		cartridge.compatibility = hardware.compatibility;
	}
	// A pre-attached adapter has no guest session. Keep it through the
	// first compatible boot. A power cycle retains only its endpoint;
	// close() still tears down live sockets before starting a new ROM.
	const bool idle_mobile = !guest_.loaded && gb_mobile_attached();
	const std::string mobile_endpoint = reset ? gb_mobile_endpoint() : std::string{};
	close();
	std::string path = host_path_to_utf8(cartridge.path);
	const auto patch_path = host_path_to_utf8(cartridge.patch_path);
	const auto requested_model = cartridge.model;
	const auto requested_compat = cartridge.compatibility;
	std::string errors;
	auto* sink = command_line && !verification_only_ ? nullptr : &errors;
	if (!cart_commit(std::move(cartridge), sink))
	{
		queue_file_errors(errors);
		return;
	}
	// Load host policy before the RTC/frame-pacer epoch starts. Codes
	// remain disabled, including when a command-line link is requested.
	cheats::configuration cheat_config;
	std::string cheat_error;
	if (!verification_only_ && !cheat_storage_.open(cart_rom_path(), uint32_t(cartridge_rom_size),
		state_storage::hash(cart_rom_data(), cartridge_rom_size), cheat_config, cheat_error))
		append_file_error(errors, cheat_error);
	guest_.cheat_config = std::make_shared<const cheats::configuration>(std::move(cheat_config));
	core_prepare_new_session(idle_mobile);
	core_start(startup_link_, sink, verification_only_);
	// The core has resolved the real boot mode and detached an incompatible
	// idle adapter before serial initialization. Flush only after detaching.
	if (idle_mobile && !gb_mobile_attached())
	{
		std::string mobile_error;
		if (!gb_mobile_flush_profile(mobile_error)) append_file_error(errors, mobile_error);
	}
	queue_file_errors(errors);
	command_line_cartridge_ = command_line;
	// Same cancellation contract as the core's normal quit callback.
	// Only explicit host disconnect/close changes the answer.
	link_bgb_set_wait_callback([](void* context) {
		auto* self = static_cast<frontend_session*>(context);
		return !core_quitting() && !self->cancel_link_wait_.load(std::memory_order_relaxed);
	}, this);
	link_bgb_set_pause_callbacks([](void* context) {
		auto* self = static_cast<frontend_session*>(context);
		return self->manual_requested_.load() || self->preferences_requested_.load();
	}, [](void* context) {
		static_cast<frontend_session*>(context)->service_pause_at_edge();
	}, this);
	link_ir_set_callbacks([](void* context) {
		auto* self = static_cast<frontend_session*>(context);
		return !core_quitting() && !self->cancel_link_wait_.load(std::memory_order_relaxed);
	}, [](void* context) {
		auto* self = static_cast<frontend_session*>(context);
		return self->manual_requested_.load() || self->preferences_requested_.load();
	}, [](void* context) {
		static_cast<frontend_session*>(context)->service_pause_at_edge();
	}, this);
	startup_link_ = false;
	guest_.loaded = true;
	battery_checkpoint_.reset_session();
	// Re-enable a capture suspended by allocation failure in the old ROM.
	{
		std::lock_guard<std::mutex> lock(mutex_);
		rewind_seconds_applied_ = -1;
	}
	guest_.paused = false;
	guest_.path = std::move(path);
	guest_.patch_path = patch_path;
	guest_.persistence_path = host_path_to_utf8(cart_rom_path());
	guest_.rom_key = rom_key;
	if (guest_.printer_connected && !hardware_has_link_port(current_hardware_model))
	{
		guest_.printer_connected = false;
		printer_.reset_session();
		guest_.printer_event = "Incompatible hardware (no link port)";
		guest_.notice = "SGB1 has no external link port; printer disconnected";
		++guest_.notice_serial;
	}
	if (guest_.printer_connected) attach_printer(); // serial_init has completed
	// Restore the Mobile Adapter only after serial_init and before the
	// worker can execute the first instruction of the power-cycled ROM.
	if (!mobile_endpoint.empty() && cgb_clock.native_mode)
		core_mobile_connect(mobile_endpoint, guest_.error);
	if ((idle_mobile || !mobile_endpoint.empty()) && !cgb_clock.native_mode)
	{
		guest_.notice = "Mobile Adapter disconnected: native CGB mode required";
		++guest_.notice_serial;
	}
	guest_.mobile = gb_mobile_get_info();
	guest_.model = current_hardware_model;
	guest_.native_cgb = cgb_clock.native_mode;
	guest_.mbc7 = !cartridge_gb_memory && cartridge_header->cartridge_type == 0x22;
	guest_.camera = !cartridge_gb_memory && cartridge_header->cartridge_type == 0xFC;
	guest_.movie_supported = !cartridge_gb_memory && cartridge_header->cartridge_type != 0x20;
	++guest_.generation;
#ifdef DEBUG
	const bool report_hardware = true;
#else
	const bool report_hardware = command_line && (options::get("model") || options::get("compat"));
#endif
	if (report_hardware)
		std::fprintf(stderr, "[Hardware] %s%s (%s selection)\n", hardware_model_name(guest_.model),
			hardware_is_cgb() && !guest_.native_cgb ? " compatibility mode" : "",
			requested_model == hardware_request::automatic ? "automatic" : "explicit");
	if (requested_compat != compatibility_request::automatic)
	{
		if (report_hardware) std::fprintf(stderr, "[Hardware] compatibility override: %s (boot A=%02X)\n",
			compatibility_request_name(requested_compat),
			requested_compat == compatibility_request::dmg ? 0x01 : 0x11);
		if ((cartridge_header->cgb_flag & 0xC0) == 0xC0)
			std::fprintf(stderr, "[Hardware] warning: CGB-only cartridge may not run with compatibility forced.\n");
	}
}

void frontend_session::execute(frontend_command command)
{
	guest_.movie = core_movie_status();
	if (!frontend_movie_allows(guest_, command.action))
	{
		guest_.error = "Stop the input movie before using this control.";
		return;
	}
	if (command.action == frontend_action::battery_checkpoint)
	{
		// A save checkpoint is a host request, not a lifecycle/state command.
		guest_.link = link_bgb_get_info();
		guest_.ir = link_ir_get_info();
		guest_.mobile = gb_mobile_get_info();
		guest_.battery_checkpoint_ready = core_battery_checkpoint_ready();
		{
			std::lock_guard<std::mutex> lock(mutex_);
			if (!frontend_can_checkpoint_battery(guest_) || preferences_requested_ ||
				rewind_requested_ || fast_forward_requested_ > 1)
			{
				guest_.error = "Battery checkpoint requires an offline battery-backed ROM at a complete forward frame boundary.";
				return;
			}
		}
		// Settle an already requested RTC pause policy through the ordinary
		// session path, not through an independent clock or pause transition.
		sync_pause();
		guest_.error.clear();
		const bool ok = core_checkpoint_battery(guest_.error);
		battery_checkpoint_.attempted(host_battery_checkpoint::clock::now(), ok);
		if (ok)
		{
			guest_.notice = "Battery data saved";
			++guest_.notice_serial;
		}
		return;
	}
	if (command.action == frontend_action::battery_backup)
	{
		// A file-only request cannot resolve an active cart or any transport.
		guest_.link = link_bgb_get_info();
		guest_.ir = link_ir_get_info();
		guest_.mobile = gb_mobile_get_info();
		guest_.error.clear();
		if (!command.battery_request || !frontend_can_manage_battery(guest_) || preferences_requested_)
		{
			guest_.error = "Close the ROM and disconnect all link devices before managing battery backups.";
			return;
		}
		try
		{
			guest_.battery_catalog = std::make_shared<const battery_backup::catalog>(
				battery_backup::execute(*command.battery_request));
		}
		catch (const std::exception& e) { guest_.error = std::string("Battery backup: ") + e.what(); }
		return;
	}
	if (frontend_is_movie_start(command.action))
	{
		guest_.link = link_bgb_get_info();
		guest_.ir = link_ir_get_info();
		guest_.mobile = gb_mobile_get_info();
		guest_.error.clear();
		if (!frontend_can_start_movie(guest_) || rtc_pause_requested_ || preferences_requested_ ||
			cpu_breakpoints_.armed() || memory_watches_.armed() || trace_capture_)
		{
			guest_.error = "Input movies require normal speed, frozen pause RTC, no link, supported cartridge, and disabled cheats/breakpoints/tracing.";
			return;
		}
		// A recently changed pause preference may still be pending in
		// the worker. Settle it through the ordinary pause-policy path
		// before checking/capturing the movie's RTC state.
		sync_pause();
		const bool playback = command.action == frontend_action::movie_play;
		const bool started = core_movie_start(host_path_from_utf8(command.value), playback, guest_.error);
		guest_.movie = core_movie_status();
		if (started)
		{
			guest_.notice = playback ? "Input movie playback started" : "Input movie recording started";
			++guest_.notice_serial;
			if (playback) manual_requested_ = false;
		}
		else if (guest_.movie.active()) manual_requested_ = true;
		return;
	}
	if (command.action == frontend_action::movie_stop)
	{
		const bool playback = guest_.movie.playback;
		// Stop playback (including a failed replay) while paused. The
		// original guest state then resumes only at the user's request.
		if (guest_.movie.state != input_movie::mode::recording)
		{
			manual_requested_ = true;
			sync_pause();
		}
		if (core_movie_stop(guest_.error))
		{
			guest_.notice = playback ? "Original session restored" : "Input movie saved";
			++guest_.notice_serial;
		}
		guest_.movie = core_movie_status();
		return;
	}

	if (frontend_is_state_transfer(command.action))
	{
		guest_.link = link_bgb_get_info();
		guest_.ir = link_ir_get_info();
		guest_.mobile = gb_mobile_get_info();
		guest_.error.clear();
		{
			std::lock_guard<std::mutex> lock(mutex_);
			if (!frontend_can_read_state_slots(guest_) || preferences_requested_ ||
				rewind_requested_ || fast_forward_requested_ > 1 || !frontend_valid_state_transfer(guest_, command))
			{
				guest_.error = "Portable save state request is no longer valid. Refresh the slot manager.";
				return;
			}
		}
		try
		{
			const auto& transfer = *command.state_transfer;
			const bool importing = command.action == frontend_action::state_slot_import;
			const bool ok = core_transfer_state(transfer.slot, importing, host_path_from_utf8(command.value),
				transfer.expected, transfer.replace_confirmed, guest_.error);
			if (importing || !ok) guest_.state_slots.reset(); // re-read disk; never restore guest
			if (ok)
			{
				guest_.notice = std::string(importing ? "Imported state " : "Exported state ") + std::to_string(transfer.slot);
				++guest_.notice_serial;
			}
		}
		catch (const std::exception& e) { guest_.error = std::string("Portable save state: ") + e.what(); }
		return;
	}

	if (command.action == frontend_action::state_slots_snapshot)
	{
		guest_.link = link_bgb_get_info();
		guest_.ir = link_ir_get_info();
		guest_.mobile = gb_mobile_get_info();
		if (!frontend_can_read_state_slots(guest_) || preferences_requested_)
		{
			guest_.error = "Save state inspection requires normal speed and no attached link device.";
			return;
		}
		guest_.error.clear();
		try { guest_.state_slots = std::make_shared<const state_storage::slot_catalog>(core_inspect_state_slots()); }
		catch (const std::exception& e) { guest_.error = std::string("Could not inspect save states: ") + e.what(); }
		return;
	}

	if (command.action == frontend_action::camera_album_snapshot)
	{
		// At a worker/frame boundary, SRAM is owned by this thread.
		// Do not synchronize Camera or call cart_save_sram: the album
		// excludes the sensor exchange buffer, and this is observation only.
		guest_.link = link_bgb_get_info();
		guest_.ir = link_ir_get_info();
		guest_.mobile = gb_mobile_get_info();
		if (!frontend_can_read_camera_album(guest_) || preferences_requested_)
		{
			guest_.error = "Reading current Camera photos requires a Camera ROM at normal speed with no attached link device.";
			return;
		}
		try
		{
			auto snapshot = std::make_shared<camera_album::snapshot>();
			auto path = cart_rom_path();
			path.replace_extension(".sav");
			snapshot->path = host_path_to_utf8(path);
			if (!cart_copy_camera_sram(snapshot->bytes))
			{
				guest_.error = "No current Camera SRAM is available.";
				return;
			}
			guest_.camera_snapshot = std::move(snapshot);
		}
		catch (const std::exception& error)
		{
			guest_.error = std::string("Could not read Camera album: ") + error.what();
		}
		return;
	}
	guest_.error.clear();
	guest_.notice.clear();
	if (frontend_is_link_start(command.action) || command.action == frontend_action::ir_listen ||
		command.action == frontend_action::ir_connect || command.action == frontend_action::printer_connect ||
		command.action == frontend_action::mobile_connect)
		finish_debug_trace();
	switch (command.action)
	{
	case frontend_action::movie_record:
	case frontend_action::movie_play:
	case frontend_action::movie_stop:
	case frontend_action::camera_album_snapshot:
	case frontend_action::battery_backup:
	case frontend_action::battery_checkpoint:
	case frontend_action::state_slot_export:
	case frontend_action::state_slot_import:
		break; // handled above without changing guest notices or input
	case frontend_action::load:
	case frontend_action::reset:
	{
		if (link_ir_get_info().state != link_ir_state::disconnected) break;
		const std::string path = command.action == frontend_action::reset ? guest_.path : command.value;
		if (path.empty()) break;
		prepared_cartridge cartridge;
		// If not valid, leave the current game, RTC, saves and link untouched.
		std::string errors;
		const auto& patch = command.action == frontend_action::reset ? guest_.patch_path : command.patch_path;
		const bool prepared = patch.empty() ?
			cart_prepare(path.c_str(), command.model, command.compatibility, cartridge, &errors) :
			cart_prepare_patched(path.c_str(), patch.c_str(), command.model, command.compatibility, cartridge, &errors);
		if (!prepared)
			queue_file_errors(errors);
		else
		{
			// A reset retains address breakpoints for this cartridge,
			// but never the old one-shot resume exemption.
			auto saved_breakpoints = cpu_breakpoints_;
			auto saved_watches = memory_watches_;
			auto saved_named_watches = named_watches_;
			finish_debug_trace();
			auto saved_symbols = guest_.symbols;
			auto saved_trace = guest_.trace_capture;
			launch(std::move(cartridge), false, command.action == frontend_action::reset,
				std::move(command.rom_configuration), command.explicit_hardware);
			if (command.action == frontend_action::reset && guest_.loaded)
			{
				cpu_breakpoints_ = std::move(saved_breakpoints);
				cpu_breakpoints_.reset_stop();
				memory_watches_ = std::move(saved_watches);
				named_watches_ = std::move(saved_named_watches);
				memory_watches_.reset_stop();
				guest_.symbols = std::move(saved_symbols);
				guest_.trace_capture = std::move(saved_trace);
				guest_.trace_count = guest_.trace_capture ? guest_.trace_capture->rows().size() : 0;
				if (guest_.notice.empty())
				{
					guest_.notice = "Reset";
					++guest_.notice_serial;
				}
			}
		}
		break;
	}
	case frontend_action::close:
		close();
		break;
	case frontend_action::pause:
	case frontend_action::resume:
		break; // independent pause requests are handled by sync_pause()
	case frontend_action::frame_advance:
		finish_debug_trace();
		cpu_breakpoints_.reset_stop();
		memory_watches_.reset_stop();
		// Recheck on the worker, including every live transport state.
		// Keep manual pause asserted; never advertise a link resume.
		guest_.link = link_bgb_get_info();
		guest_.ir = link_ir_get_info();
		if (!frontend_can_frame_advance(guest_) || !manual_requested_ || preferences_requested_)
			guest_.error = "Frame advance requires a manually paused ROM with no attached link device.";
		else if (!core_quitting())
		{
			ppu_debug_sync_request(true);
			apu_debug_sync_request(true);
			if (core_advance_frame())
			{
				record_rewind();
				guest_.notice = "Frame advanced";
				++guest_.notice_serial;
			}
			else if (!core_quitting()) guest_.error = "Could not advance a frame.";
		}
		break;
	case frontend_action::save_state:
	case frontend_action::load_state:
	{
		guest_.link = link_bgb_get_info();
		guest_.ir = link_ir_get_info();
		if (!frontend_can_save_state(guest_) || preferences_requested_)
			guest_.error = "Save states require a loaded ROM and no attached link device.";
		else if (command.value.size() != 1 || command.value[0] < '1' || command.value[0] > '9')
			guest_.error = "Invalid save state slot.";
		else
		{
			const bool load = command.action == frontend_action::load_state;
			if (core_save_state(unsigned(command.value[0] - '0'), load, command.restore_rtc, guest_.error))
			{
				if (load) { finish_debug_trace(); cpu_breakpoints_.reset_stop(); memory_watches_.reset_stop(); guest_.camera_snapshot.reset(); }
				else guest_.state_slots.reset(); // refresh only if the manager is opened
				guest_.notice = std::string(load ? "Loaded state " : "Saved state ") + command.value;
				++guest_.notice_serial;
			}
		}
		break;
	}
	case frontend_action::cheat_update:
	{
		guest_.link = link_bgb_get_info();
		guest_.ir = link_ir_get_info();
		guest_.mobile = gb_mobile_get_info();
		if (!command.cheat_config || command.cheat_base != guest_.cheat_config ||
			!frontend_can_edit_cheats(guest_) || preferences_requested_)
		{
			guest_.error = "Cheat changes require a current ROM at normal speed and no attached link device.";
			break;
		}
		auto next = std::move(*command.cheat_config);
		if (!cheats::validate(next, guest_.error)) break;
		if (next == *guest_.cheat_config) break;
		// Master enable is deliberately not stored. Persist edits before
		// publishing or changing the effective rules; never overwrite a
		// malformed or stale sidecar or partially apply an invalid list.
		if (next.entries != guest_.cheat_config->entries)
		{
			if (!cart_persistence_safe()) { guest_.error = "Unsafe patched-ROM persistence directory."; break; }
			if (!cheat_storage_.save(next, guest_.error)) break;
		}
		if (cheats::install(next))
		{
			finish_debug_trace();
			core_rewind_clear();
			cpu_breakpoints_.reset_stop();
			memory_watches_.reset_stop();
		}
		guest_.cheat_config = std::make_shared<const cheats::configuration>(std::move(next));
		guest_.notice = "Cheats updated";
		++guest_.notice_serial;
		break;
	}
	case frontend_action::memory_write:
	case frontend_action::memory_watch_toggle:
	case frontend_action::memory_watch_clear:
	case frontend_action::memory_watch_remove:
	case frontend_action::memory_watch_goto:
	case frontend_action::named_watch_set:
	case frontend_action::named_watch_remove:
	case frontend_action::named_watch_goto:
	case frontend_action::memory_search_start:
	case frontend_action::memory_search_refine:
	case frontend_action::memory_search_clear:
	case frontend_action::memory_capture:
	{
		guest_.link = link_bgb_get_info();
		guest_.ir = link_ir_get_info();
		std::lock_guard<std::mutex> lock(mutex_);
		const auto& view = guest_.memory_debug;
		if (!memory_viewer_requested_ || !frontend_can_debug_memory(guest_) ||
			!manual_requested_ || preferences_requested_ || rewind_requested_ || fast_forward_requested_ > 1 ||
			command.memory_revision != view.revision || view.base != memory_page_requested_ ||
			view.bank != memory_bank_requested_ || !memory_debug_coordinate(guest_, command))
		{
			guest_.error = "Memory controls require a current paused snapshot and no active link.";
			break;
		}
		if (frontend_is_memory_inspection_action(command.action))
		{
			const auto at = std::find_if(named_watches_.begin(), named_watches_.end(), [&](const auto& w) {
				return w.address == command.address && w.bank == command.debug_bank;
			});
			switch (command.action)
			{
			case frontend_action::named_watch_set:
				if (at != named_watches_.end()) at->name = command.value;
				else if (named_watches_.size() < named_memory_watch_limit)
					named_watches_.push_back({command.address, command.debug_bank, command.value, {}});
				else guest_.error = "At most 32 named watches are supported.";
				break;
			case frontend_action::named_watch_remove:
				if (at != named_watches_.end()) named_watches_.erase(at);
				break;
			case frontend_action::named_watch_goto:
				memory_page_requested_ = command.address & 0xFF00;
				memory_bank_requested_ = command.debug_bank;
				break;
			case frontend_action::memory_search_start:
			case frontend_action::memory_search_refine:
				if (!memory_search_.scan(command.action == frontend_action::memory_search_start,
					command.search_mode, command.memory_value, memory_bus_debug_peek))
					guest_.error = "Start a value search before refining it.";
				break;
			case frontend_action::memory_search_clear: memory_search_.clear(); break;
			case frontend_action::memory_capture:
			{
				std::string error;
				auto capture = core_memory_debug_capture(*command.capture_request, guest_.rom_key, guest_.path, error);
				if (!capture) guest_.error = std::move(error);
				else
				{
					guest_.memory_captures[command.capture_slot] = std::move(capture);
					guest_.notice = command.capture_slot == 0 ? "Captured memory A" : "Captured memory B";
					++guest_.notice_serial;
				}
				break;
			}
			default: break;
			}
		}
		else if (command.action == frontend_action::memory_write)
		{
			const auto result = view.permissions[command.address & 0xFF] != memory_debug_snapshot::writable ?
				memory_debug_write_result::rejected : core_memory_debug_write(command.address, command.memory_value, view.bank);
			if (result == memory_debug_write_result::rejected) guest_.error = "Memory edits require a writable RAM byte.";
			else if (result == memory_debug_write_result::changed) finish_debug_trace();
		}
		else if (command.action == frontend_action::memory_watch_clear)
			memory_watches_.clear();
		else if (command.action == frontend_action::memory_watch_remove)
			memory_watches_.remove(command.address, command.debug_bank);
		else if (command.action == frontend_action::memory_watch_goto)
		{
			memory_page_requested_ = command.address & 0xFF00;
			memory_bank_requested_ = command.debug_bank;
		}
		else if (!memory_watches_.toggle(command.address, view.bank, command.memory_value))
			guest_.error = "At most 64 memory watchpoints are supported.";
		break;
	}
	case frontend_action::debug_pause:
	case frontend_action::debug_resume:
	case frontend_action::debug_step:
	case frontend_action::debug_run_to:
	case frontend_action::debug_step_over:
	case frontend_action::debug_run_cancel:
	case frontend_action::breakpoint_add:
	case frontend_action::breakpoint_remove:
	case frontend_action::breakpoint_clear:
	case frontend_action::debug_symbols_set:
	case frontend_action::debug_trace_start:
	case frontend_action::debug_trace_stop:
	{
		guest_.link = link_bgb_get_info();
		guest_.ir = link_ir_get_info();
		{
			std::lock_guard<std::mutex> lock(mutex_);
			if (!cpu_debugger_requested_ || !frontend_can_cpu_debug(guest_) ||
				preferences_requested_ || rewind_requested_ || fast_forward_requested_ > 1 ||
				!valid_breakpoint_request(guest_, command) ||
				!frontend_valid_run_control(guest_, command) ||
				(command.action == frontend_action::debug_symbols_set && command.debug_generation != guest_.generation))
			{
				guest_.error = "CPU debugger controls require a loaded ROM, normal speed and no active link.";
				break;
			}
		}
		switch (command.action)
		{
		case frontend_action::debug_pause:
		case frontend_action::debug_run_cancel:
			cpu_breakpoints_.cancel_temporary();
			manual_requested_ = true;
			break;
		case frontend_action::debug_run_to:
		case frontend_action::debug_step_over:
		{
			if (!manual_requested_) break;
			std::optional<cpu_debug_run_target> target;
			if (command.action == frontend_action::debug_step_over)
			{
				target = core_cpu_debug_step_over_target();
				if (!target || target != guest_.cpu_debug.step_over_target)
				{
					guest_.error = "Step over requires a stable CALL or RST at the current PC.";
					break;
				}
			}
			else
			{
				target = cpu_debug_run_target{command.address, command.debug_bank, {}};
				if (target->address == guest_.cpu_debug.pc &&
					(target->bank == memory_debug_mapped_bank || target->bank == guest_.cpu_debug.pc_bank))
				{
					guest_.notice = "Already at run target";
					++guest_.notice_serial;
					break;
				}
			}
			cpu_breakpoints_.arm_temporary(*target);
			manual_requested_ = false;
			break;
		}
		case frontend_action::debug_resume: manual_requested_ = false; break;
		case frontend_action::debug_step:
		{
			bool retired = false;
			if (frontend_can_cpu_step(guest_) && manual_requested_)
			{
				ppu_debug_sync_request(true);
				apu_debug_sync_request(true);
			}
			if (!frontend_can_cpu_step(guest_) || !manual_requested_ ||
				!core_cpu_debug_step(retired, trace_capture_.get()))
			{
				if (!core_quitting()) guest_.error = "CPU stepping requires a manually paused ROM with no active link.";
				break;
			}
			cpu_breakpoints_.reset_stop();
			memory_watches_.reset_stop();
			record_rewind(); // only if the step completed a whole frame
			guest_.notice = retired ? "Instruction stepped" : "CPU slice stepped (no retired instruction)";
			++guest_.notice_serial;
			break;
		}
		case frontend_action::breakpoint_add:
			if (!cpu_breakpoints_.add(command.address, command.debug_bank, command.condition)) guest_.error = "At most 64 CPU breakpoints are supported.";
			break;
		case frontend_action::breakpoint_remove: cpu_breakpoints_.remove(command.address, command.debug_bank); break;
		case frontend_action::breakpoint_clear: cpu_breakpoints_.clear_persistent(); break;
		case frontend_action::debug_symbols_set:
			guest_.symbols = std::move(command.symbols);
			break;
		case frontend_action::debug_trace_start:
			if (!trace_capture_)
			{
				try
				{
					trace_capture_ = std::make_shared<debugger_trace>(guest_.path, guest_.symbols);
					guest_.trace_capture.reset();
					guest_.trace_count = 0;
					guest_.trace_active = true;
				}
				catch (const std::exception& e) { guest_.error = std::string("Could not allocate trace: ") + e.what(); }
			}
			break;
		case frontend_action::debug_trace_stop: finish_debug_trace(); break;
		default: break;
		}
		break;
	}
	case frontend_action::printer_connect:
	{
		if (guest_.loaded && !hardware_has_link_port(current_hardware_model)) break;
		guest_.link = link_bgb_get_info();
		guest_.ir = link_ir_get_info();
		if (cheats::active || !frontend_link_offline(guest_) || guest_.fast_forward_speed > 1 || guest_.rewinding || preferences_requested_)
		{
			guest_.error = "Disconnect the BGB link and stop fast-forward or rewind before connecting the printer.";
			break;
		}
		core_rewind_clear();
		cpu_breakpoints_.reset_stop();
		memory_watches_.reset_stop();
		guest_.printer_connected = true;
		guest_.printer_diagnostics = {};
		guest_.printer_event = "Waiting for cartridge";
		if (guest_.loaded) attach_printer();
		guest_.notice = "Game Boy Printer connected";
		++guest_.notice_serial;
		break;
	}
	case frontend_action::printer_disconnect:
		if (guest_.printer_connected)
		{
			if (guest_.loaded) detach_printer();
			else printer_.reset_session();
			guest_.printer_event = "Disconnected";
			guest_.printer_connected = false;
			core_rewind_clear();
			guest_.notice = "Game Boy Printer disconnected";
			++guest_.notice_serial;
		}
		break;
	case frontend_action::printer_clear:
		printer_.clear_paper();
		break;
	case frontend_action::mobile_configure:
	{
		guest_.link = link_bgb_get_info();
		guest_.ir = link_ir_get_info();
		guest_.mobile = gb_mobile_get_info();
		if (!command.mobile_profile || !frontend_link_offline(guest_) ||
			guest_.fast_forward_speed > 1 || guest_.rewinding || preferences_requested_)
		{
			guest_.error = "Disconnect link devices and stop playback tools before editing the Mobile Adapter.";
			break;
		}
		if (gb_mobile_set_profile(*command.mobile_profile, command.mobile_restore_defaults, guest_.error))
		{
			guest_.notice = "Mobile Adapter configuration updated";
			++guest_.notice_serial;
		}
		break;
	}
	case frontend_action::mobile_connect:
	{
		guest_.link = link_bgb_get_info();
		guest_.ir = link_ir_get_info();
		guest_.mobile = gb_mobile_get_info();
		if (cheats::active || !frontend_mobile_supported(guest_) || !frontend_link_offline(guest_) ||
			guest_.fast_forward_speed > 1 || guest_.rewinding || preferences_requested_)
		{
			guest_.error = "Disconnect other link devices and use native CGB mode if a ROM is loaded.";
			break;
		}
		// Reject an invalid endpoint before committing any profile edit.
		gb_mobile_server target;
		if (!gb_mobile_parse_server(command.value, target))
		{
			guest_.error = "Use an IPv4 address or server hostname, optionally followed by :port, or explicit direct mode.";
			break;
		}
		if (command.mobile_profile &&
			!gb_mobile_set_profile(*command.mobile_profile, command.mobile_restore_defaults, guest_.error)) break;
		if (core_mobile_connect(command.value, guest_.error))
		{
			cpu_breakpoints_.reset_stop();
			memory_watches_.reset_stop();
			guest_.mobile = gb_mobile_get_info();
			guest_.notice = "Mobile Adapter GB connected";
			++guest_.notice_serial;
		}
		break;
	}
	case frontend_action::mobile_disconnect:
		if (guest_.mobile.attached)
		{
			gb_mobile_detach();
			std::string error;
			if (!gb_mobile_flush_profile(error)) queue_file_errors(error);
			guest_.mobile = gb_mobile_get_info();
			core_rewind_clear();
			guest_.notice = "Mobile Adapter GB disconnected";
			++guest_.notice_serial;
		}
		break;
	case frontend_action::listen:
	case frontend_action::connect:
	{
		if (guest_.loaded && !hardware_has_link_port(current_hardware_model)) break;
		if (cheats::active || guest_.printer_connected || gb_mobile_attached() || link_ir_get_info().state != link_ir_state::disconnected ||
			guest_.paused || guest_.fast_forward_speed > 1 || guest_.rewinding) break;
		// Even a failed connection attempt must not bridge link epochs.
		core_rewind_clear();
		cpu_breakpoints_.reset_stop();
		memory_watches_.reset_stop();
		options::endpoint endpoint;
		if (!options::parse_endpoint(command.value.c_str(), endpoint, command.action == frontend_action::listen))
			guest_.error = "Enter host:port (e.g. localhost:8765) or [IPv6]:port; listening requires an IP literal.";
		else if (!(command.action == frontend_action::listen
			? link_bgb_listen(endpoint.address.c_str(), endpoint.port)
			: link_bgb_connect(endpoint.address.c_str(), endpoint.port)))
		{
			if (host_console::stderr_available())
				guest_.error = "Could not start link. See console for details.";
		}
		break;
	}
	case frontend_action::ir_listen:
	case frontend_action::ir_connect:
	{
		guest_.link = link_bgb_get_info();
		guest_.ir = link_ir_get_info();
		if (cheats::active || !guest_.loaded || !link_ir_supported() || !frontend_link_offline(guest_) || guest_.paused ||
			guest_.fast_forward_speed > 1 || guest_.rewinding || preferences_requested_) break;
		core_rewind_clear();
		cpu_breakpoints_.reset_stop();
		memory_watches_.reset_stop();
		options::endpoint endpoint;
		if (!options::parse_endpoint(command.value.c_str(), endpoint, command.action == frontend_action::ir_listen))
			guest_.error = "Enter host:port (e.g. localhost:8766) or [IPv6]:port; listening requires an IP literal.";
		else if (!link_ir_open(endpoint.address.c_str(), endpoint.port, command.action == frontend_action::ir_listen))
			guest_.error = "Could not start infrared communication.";
		break;
	}
	case frontend_action::ir_disconnect:
		link_ir_close();
		break;
	case frontend_action::disconnect:
		link_bgb_close();
		break;
	case frontend_action::cancel_listen:
		link_bgb_cancel_listen();
		break;
	}
}

void frontend_session::service_battery_checkpoint()
{
	if (!battery_checkpoint_.enabled()) return;
	{
		std::lock_guard<std::mutex> lock(mutex_);
		guest_.link = link_bgb_get_info();
		guest_.ir = link_ir_get_info();
		guest_.mobile = gb_mobile_get_info();
		guest_.battery_checkpoint_ready = core_battery_checkpoint_ready();
		if (pending_ || manual_requested_ || preferences_requested_ || rewind_requested_ ||
			fast_forward_requested_ > 1 || guest_.paused ||
			battery_checkpoint_seconds_.load(std::memory_order_relaxed) != battery_checkpoint_.seconds() ||
			!frontend_can_checkpoint_battery(guest_))
		{
			battery_checkpoint_.defer();
			return;
		}
	}
	if (!battery_checkpoint_.due(host_battery_checkpoint::clock::now())) return;
	std::string error;
	const bool ok = core_checkpoint_battery(error);
	battery_checkpoint_.attempted(host_battery_checkpoint::clock::now(), ok);
	if (!ok) guest_.error = "Automatic battery checkpoint suspended: " + error;
}

void frontend_session::run(std::optional<prepared_cartridge> initial, std::filesystem::path mobile_profile_file,
	std::shared_ptr<const host_config::document> rom_configuration, std::optional<input_movie::recording> verification)
{
	verification_only_ = verification.has_value();
	if (verification_only_) startup_link_ = false;
	// The desktop redirects standalone bytes even without an OS console.
	// Own the callback for this worker's complete lifetime, across ROM resets.
	serial_set_output_callback([](uint8_t byte, void* context) {
		static_cast<host_serial_monitor*>(context)->append(byte);
	}, &serial_monitor_);
	std::string profile_error;
	if (!verification_only_ && !gb_mobile_open_profile(mobile_profile_file, profile_error)) queue_file_errors(profile_error);
	// Opt-in temporary diagnostics. Open a new file before guest startup;
	// write the buffered metadata only after the final core shutdown.
	if (const char* path = SDL_getenv("GOODBOY_MOBILE_TRACE"); !verification_only_ && path && *path)
	{
		if (!gb_mobile_open_trace(host_path_from_utf8(path), profile_error)) queue_file_errors(profile_error);
	}
	link_bgb_set_local_running(false);
	if (initial && !core_quitting()) launch(std::move(*initial), true, false, std::move(rom_configuration),
		verification_only_ || options::get("model") || options::get("compat"));
	bool verification_started = false;
	if (verification_only_)
	{
		using input_movie::verification_code;
		if (guest_.loaded)
		{
			verification_started = core_movie_start(std::move(*verification), guest_.error, verification_result_.code);
			if (!verification_started) verification_result_.error = guest_.error;
		}
		else
		{
			verification_result_.code = core_quitting() ? verification_code::interrupted : verification_code::rom_error;
			verification_result_.error = "Could not start recorded cartridge.";
		}
	}
	// Startup options also apply to an empty frontend. Do not reopen
	// that link when the first cartridge is subsequently loaded.
	if (startup_link_ && !core_quitting())
	{
		startup_link_ = false;
		if (!link_bgb_open_from_options())
		{
			if (host_console::stderr_available())
				guest_.error = "Could not start link. See console for details.";
		}
	}
	sync_pause();
	sync_rewind();
	publish();
	auto rewind_deadline = host_frame_pacer::clock::now();
	while (!core_quitting() && (!verification_only_ ||
		(verification_started && guest_.movie.state == input_movie::mode::playing)))
	{
		std::optional<frontend_command> command;
		{
			std::unique_lock<std::mutex> lock(mutex_);
			if (!guest_.loaded || guest_.paused || guest_.rewinding || link_ir_get_info().state == link_ir_state::handshaking)
			{
				auto wake = [&]{ return pending_.has_value() || pause_changed() || rewind_changed() ||
					battery_checkpoint_seconds_.load(std::memory_order_relaxed) != battery_checkpoint_.seconds() ||
					core_quitting() || ppu_debug_request_pending() || apu_debug_request_pending() ||
					cpu_debugger_reset_requested_ || guest_.cpu_debug.visible != cpu_debugger_requested_ ||
					guest_.cpu_debug.disassembly_address != cpu_disassembly_requested_ ||
					guest_.cpu_debug.disassembly_bank != cpu_disassembly_bank_requested_ ||
					guest_.memory_debug.visible != memory_viewer_requested_ ||
					guest_.memory_debug.base != memory_page_requested_ ||
					guest_.memory_debug.bank != memory_bank_requested_; };
				if (guest_.rewinding)
					changed_.wait_until(lock, rewind_deadline, wake);
				else if (link_bgb_get_state() != link_bgb_state::disconnected || link_ir_get_info().state != link_ir_state::disconnected)
					changed_.wait_for(lock, std::chrono::milliseconds(2), wake);
				else
					changed_.wait(lock, wake);
			}
			if (core_quitting()) break;
			command.swap(pending_);
			if (command) cancel_link_wait_.store(false, std::memory_order_relaxed);
		}
		battery_checkpoint_.configure(battery_checkpoint_seconds_.load(std::memory_order_relaxed));
		const bool was_rewinding = guest_.rewinding;
		sync_rewind(); // end rewind before pause/state/lifetime/transport commands
		if (command)
		{
			sync_fast_forward(); // stop before state/lifetime/transport commands
			execute(std::move(*command));
		}
		link_ir_poll(); // handshake starts only at a worker/frame boundary
		sync_pause();
		// Commands may have replaced the cartridge or changed transport.
		sync_rewind();
		if (!was_rewinding && guest_.rewinding)
		{
			cpu_breakpoints_.reset_stop();
			memory_watches_.reset_stop();
			rewind_deadline = host_frame_pacer::clock::now();
		}
		if (guest_.fast_forward_speed > 1 || !frontend_link_offline(guest_))
		{
			cpu_breakpoints_.reset_stop();
			memory_watches_.reset_stop();
		}
		publish();
		if (!guest_.loaded || guest_.paused || guest_.rewinding || guest_.fast_forward_speed != 1 ||
			guest_.movie.active() || !frontend_link_offline(guest_))
			battery_checkpoint_.defer();
		if (!core_quitting())
		{
			ppu_debug_sync_request(guest_.loaded);
			apu_debug_sync_request(guest_.loaded);
		}
		if (guest_.rewinding && !core_quitting())
		{
			const auto rewind_interval = std::chrono::nanoseconds(
				host_frame_pacer::frame_numerator / hardware_clock_hz(guest_.model));
			if (host_frame_pacer::clock::now() >= rewind_deadline)
			{
				// Restore at most one snapshot per host display interval. Rewind
				// speed controls how many historical frames are skipped.
				if (!core_rewind_step(guest_.rewind_speed))
				{
					std::lock_guard<std::mutex> lock(mutex_);
					rewind_requested_ = false;
					if (!core_quitting()) guest_.error = "Could not restore rewind history.";
				}
				// No catch-up bursts after a slow restore or host stall.
				rewind_deadline += rewind_interval;
				const auto now = host_frame_pacer::clock::now();
				if (rewind_deadline < now) rewind_deadline = now + rewind_interval;
				publish();
			}
		}
		else if (guest_.loaded && !guest_.paused && !core_quitting() &&
			link_ir_get_info().state != link_ir_state::handshaking)
		{
			const bool offline = frontend_link_offline(guest_);
			const bool debugging = frontend_can_cpu_debug(guest_) && cpu_breakpoints_.armed();
			const bool watching = frontend_can_watch_memory(guest_) && memory_watches_.armed();
			auto* trace = frontend_can_cpu_debug(guest_) ? trace_capture_.get() : nullptr;
			if (!(debugging || watching || trace ? core_iterate_debug(debugging ? &cpu_breakpoints_ : nullptr,
				watching ? &memory_watches_ : nullptr, trace) : core_iterate())) break;
			// A printer session has no BGB wait slices or debugger stops:
			// each successful iteration completes one ordinary guest frame.
			if (guest_.printer_connected) printer_.advance_frame(core_printer_clock_position());
			const bool hit = debugging && cpu_breakpoints_.hit.has_value();
			const bool memory_hit = watching && memory_watches_.hit.has_value();
			if (hit)
			{
				std::lock_guard<std::mutex> lock(mutex_);
				if (cpu_debugger_requested_)
				{
					manual_requested_ = true;
					char message[64];
					const char* reason = !cpu_breakpoints_.temporary_hit ? "Breakpoint" :
						cpu_breakpoints_.temporary_hit->stack_pointer ? "Step over completed" : "Run target reached";
					std::snprintf(message, sizeof(message), "%s at $%04X", reason, unsigned(*cpu_breakpoints_.hit));
					guest_.notice = message;
					++guest_.notice_serial;
				}
				else cpu_breakpoints_.reset_stop();
			}
			if (memory_hit)
			{
				std::lock_guard<std::mutex> lock(mutex_);
				if (memory_viewer_requested_)
				{
					manual_requested_ = true;
					const auto& access = *memory_watches_.hit;
					memory_page_requested_ = access.address & 0xFF00;
					memory_bank_requested_ = access.bank;
					char message[64];
					std::snprintf(message, sizeof(message), "Memory %s breakpoint at $%04X",
						access.access == memory_watch_read ? "read" : "write", unsigned(access.address));
					guest_.notice = message;
					++guest_.notice_serial;
				}
				else memory_watches_.reset_stop();
			}
			// A slice that started linked can end disconnected. Never
			// record its state in the new offline history.
			if (offline && !hit && !memory_hit) record_rewind();
			guest_.movie = core_movie_status();
			const bool finished_movie = guest_.movie.state == input_movie::mode::finished;
			const bool failed_movie = guest_.movie.state == input_movie::mode::failed;
			if (finished_movie || failed_movie) manual_requested_ = true;
			sync_pause();
			if (finished_movie)
			{
				guest_.notice = "Playback verified. Stop playback to return to the original session.";
				++guest_.notice_serial;
			}
			else if (failed_movie) guest_.error = guest_.movie.error;
			service_battery_checkpoint();
			publish();
		}
		else if (!core_quitting() &&
			(link_bgb_get_state() != link_bgb_state::disconnected || link_ir_get_info().state != link_ir_state::disconnected))
		{
			// Service only transport while empty or paused; no guest
			// CPU, peripheral or serial clocks advance.
			link_bgb_poll();
			sync_pause();
			publish();
		}
	}
	if (verification_started)
	{
		using input_movie::verification_code;
		const auto final = core_movie_status();
		verification_result_.frames = final.frames;
		verification_result_.actual_hash = final.actual_hash;
		verification_result_.error = final.error;
		if (final.state == input_movie::mode::finished && final.frames == verification_result_.total &&
			final.actual_hash && final.actual_hash == verification_result_.expected_hash)
			verification_result_.code = verification_code::verified;
		else if (final.actual_hash && final.actual_hash != verification_result_.expected_hash)
			verification_result_.code = verification_code::digest_mismatch;
		else if (final.state == input_movie::mode::failed)
			verification_result_.code = verification_code::playback_failed;
		else
		{
			verification_result_.code = verification_code::interrupted;
			verification_result_.error = "Playback did not reach its final frame.";
		}
	}
	if (guest_.loaded) close(command_line_cartridge_);
	else
	{
		link_bgb_close();
		// An adapter may have been attached without ever loading a ROM.
		gb_mobile_detach();
		if (!verification_only_ && !gb_mobile_flush_profile(profile_error)) queue_file_errors(profile_error);
	}
	link_ir_close();
	link_ir_set_callbacks(nullptr, nullptr, nullptr, nullptr);
	link_bgb_set_wait_callback(nullptr);
	link_bgb_set_pause_callbacks(nullptr, nullptr);
	if (!verification_only_ && !gb_mobile_finish_trace(profile_error)) queue_file_errors(profile_error);
	serial_set_output_callback(nullptr);
	publish();
}
