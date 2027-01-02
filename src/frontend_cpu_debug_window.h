#pragma once
#include "frontend_session.h"
#include "gfx.h"
#include "frontend_debug_imgui.h"
#include <algorithm>
#include <future>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// The CPU viewer has the same native SDL ownership model as the PPU/APU
// viewers. All drawing, text editing and hit testing are main-thread only;
// the emulator worker still owns breakpoints and all hardware state.
class frontend_cpu_debug_window
{
public:
	static constexpr int width = 696, height = 366;
	static constexpr int window_width = width * 3 / 2, window_height = height * 3 / 2;
	static constexpr unsigned page_size = 8;

	bool visible() const { return context_ && !closing_; }
	bool owns(SDL_WindowID id) const { return context_ && id && gfx_window_id(context_) == id; }

	bool set_visible(bool show, frontend_session& session)
	{
		if (show == visible()) return true;
		if (show)
		{
			if (context_) return false; // a reentrant close is still unwinding
			auto* context = gfx_init_viewer(window_width, window_height, "GoodBoy - CPU debugger", 1, 1, debug_window_kind::cpu);
			if (!context) return false;
			// Native widgets no longer need the legacy 1.5x SDL canvas.
			if (gfx_is_imgui_viewer(context))
			{ context->fixed_width = 1080; context->fixed_height = 640; }
			// A fixed-size viewer can still be resized by some Linux WMs.
			// Use a single logical coordinate space for drawing and input.
			if (!gfx_set_logical_presentation(context, width, height))
			{
				gfx_destroy(context);
				return false;
			}
			context_ = context;
			page_ = 0;
			disassembly_history_.clear();
			navigation_pending_ = false;
			navigation_generation_ = UINT64_MAX;
			dirty_ = true;
		}
		else
		{
			closing_ = true;
			stop_editing();
		}
		session.set_cpu_debugger_visible(show);
		if (!presenting_) finish_close();
		return true;
	}

	// Strict unsigned 16-bit hexadecimal CPU address; no bus access.
	static bool parse_address(std::string_view text, uint16_t& address)
	{
		if (!valid_prefix(text)) return false;
		if (text.starts_with('$')) text.remove_prefix(1);
		else if (text.starts_with("0x") || text.starts_with("0X")) text.remove_prefix(2);
		if (text.empty()) return false;
		unsigned value = 0;
		for (char c : text)
		{
			const unsigned digit = c >= '0' && c <= '9' ? unsigned(c - '0') :
				c >= 'A' && c <= 'F' ? unsigned(c - 'A') + 10 : unsigned(c - 'a') + 10;
			value = (value << 4) | digit;
		}
		address = uint16_t(value);
		return true;
	}

	void present(const frontend_status& status, bool controls_allowed)
	{
		if (!visible() || presenting_) return;
		if (gfx_is_imgui_viewer(context_)) return;
		presenting_ = true;
		const bool correcting = gfx_enforce_fixed_size(context_);
		sync_navigation(status);
		const auto view = make_view(status, controls_allowed);
		if (!view.ready) stop_editing();
		clamp_page(view.debug.count);
		// Redraw on the actual snapshot, edit, expose or size correction.
		// Opening a viewer during a pause never requires guest execution.
		if (!closing_ && (dirty_ || correcting || view != last_view_))
		{
			last_view_ = view;
			dirty_ = false;
			draw(view);
		}
		presenting_ = false;
		finish_close();
	}

	void prepare_imgui(frontend_status& status, bool controls_allowed, frontend_session& session)
	{
		if (!visible() || !gfx_is_imgui_viewer(context_)) return;
		gfx_set_imgui_viewer_draw(context_, [this, &status, controls_allowed, &session] {
			sync_navigation(status);
			const auto view = make_view(status, controls_allowed);
			clamp_page(view.debug.count);
			last_view_ = view;
			draw_imgui(view, status, session);
		});
	}

	// Called exclusively for this window's events, before ImGui/gameplay
	// routing. Controls use the same eligibility checks as their rendering.
	void event(const SDL_Event& event, frontend_status& status, bool controls_allowed, frontend_session& session)
	{
		if (!visible()) return;
		sync_navigation(status);
		const auto view = make_view(status, controls_allowed);
		clamp_page(view.debug.count);
		if (event.type >= SDL_EVENT_WINDOW_FIRST && event.type <= SDL_EVENT_WINDOW_LAST)
		{
			dirty_ = true;
			if (event.type == SDL_EVENT_WINDOW_FOCUS_LOST) stop_editing();
			return;
		}
		if (event.type == SDL_EVENT_MOUSE_WHEEL)
		{
			float scroll = event.wheel.y;
			if (event.wheel.direction == SDL_MOUSEWHEEL_FLIPPED) scroll = -scroll;
			float x, y;
			if (gfx_viewer_coordinates(context_, event.wheel.mouse_x, event.wheel.mouse_y, &x, &y) &&
				x >= disassembly_x)
			{
				if (scroll > 0) disassembly_previous(view, session);
				else if (scroll < 0) disassembly_next(view, session);
				return;
			}
			if (scroll > 0 && page_) { --page_; dirty_ = true; }
			else if (scroll < 0 && page_ + 1 < pages(view.debug.count)) { ++page_; dirty_ = true; }
			return;
		}
		if (event.type == SDL_EVENT_MOUSE_BUTTON_DOWN && event.button.button == SDL_BUTTON_RIGHT)
		{
			float x, y;
			if (view.step && !navigation_pending_ && last_view_.generation == view.generation &&
				gfx_viewer_coordinates(context_, event.button.x, event.button.y, &x, &y))
				for (unsigned i = 0; i < last_view_.debug.disassembly_count; ++i)
					if (inside(disassembly_row(i), x, y))
					{
						const auto pc = last_view_.debug.disassembly[i].address;
						submit(session, status, frontend_action::debug_run_to, pc, run_bank(last_view_.debug, i));
						break;
					}
			return;
		}
		if (event.type == SDL_EVENT_MOUSE_BUTTON_DOWN && event.button.button == SDL_BUTTON_LEFT)
		{
			float x, y;
			if (!gfx_viewer_coordinates(context_, event.button.x, event.button.y, &x, &y)) return;
			if (inside(address_box, x, y) && view.ready)
			{
				if (!editing_ && gfx_start_text_input(context_))
				{
					editing_ = true;
					select_all_ = true;
					caret_ = address_.size();
				}
				dirty_ = true;
				return;
			}
			stop_editing();
			if (inside(prev_button, x, y) && page_) { --page_; dirty_ = true; return; }
			if (inside(next_button, x, y) && page_ + 1 < pages(view.debug.count)) { ++page_; dirty_ = true; return; }
			if (!view.ready) return;
			const auto pos = coordinate(address_, status);
			const bool room = view.debug.count < view.debug.breakpoints.size();
			if (x >= disassembly_x)
			{
				if (inside(follow_button, x, y))
				{
					if (navigation_ready(view) && last_view_.debug.disassembly_address &&
						navigate(session, std::nullopt))
						disassembly_history_.clear();
				}
				else if (inside(goto_button, x, y) && navigation_ready(view) && pos && valid_run_coordinate(view.debug, *pos))
				{
					if (navigate(session, pos->address, pos->bank))
						disassembly_history_.clear();
				}
				else if (inside(disassembly_prev_button, x, y)) disassembly_previous(view, session);
				else if (inside(disassembly_next_button, x, y)) disassembly_next(view, session);
				else if (last_view_.ready && last_view_.debug.available &&
					last_view_.generation == view.generation)
				{
					// Hit-test the rows that were actually painted, not the
					// latest worker PC. Running code may cross a frame between
					// painting and receipt of this queued mouse event.
					for (unsigned i = 0; i < last_view_.debug.disassembly_count; ++i)
						if (inside(disassembly_row(i), x, y))
						{
							const auto pc = last_view_.debug.disassembly[i].address;
							const auto bp = breakpoint_at(last_view_.debug, pc, last_view_.debug.disassembly_banks[i]);
							if (bp || room)
								submit(session, status, bp ? frontend_action::breakpoint_remove : frontend_action::breakpoint_add, pc, bp.value_or(last_view_.debug.disassembly_bank));
							break;
						}
				}
				return;
			}
			if (inside(pause_button, x, y)) submit(session, status, view.manual_paused ? frontend_action::debug_resume : frontend_action::debug_pause);
			else if (inside(step_button, x, y) && view.step) submit(session, status, frontend_action::debug_step);
			else if (inside(step_over_button, x, y) && view.step && view.debug.step_over_target)
				submit(session, status, frontend_action::debug_step_over);
			else if (inside(add_button, x, y) && room && pos && valid_run_coordinate(view.debug, *pos))
				submit(session, status, frontend_action::breakpoint_add, pos->address, pos->bank);
			else if (inside(pc_button, x, y) && room) submit(session, status, frontend_action::breakpoint_add, view.debug.pc);
			else if (inside(clear_button, x, y) && view.debug.count) submit(session, status, frontend_action::breakpoint_clear);
			else
				for (unsigned i = 0; i < page_size && page_ * page_size + i < view.debug.count; ++i)
					if (inside(remove_button(i), x, y))
					{
						submit(session, status, frontend_action::breakpoint_remove, view.debug.breakpoints[page_ * page_size + i], view.debug.breakpoint_banks[page_ * page_size + i]);
						break;
					}
			return;
		}
		if (!editing_) return;
		if (!view.ready) { stop_editing(); return; }
		if (event.type == SDL_EVENT_TEXT_INPUT && event.text.text)
		{
			insert(event.text.text);
			return;
		}
		if (event.type != SDL_EVENT_KEY_DOWN) return;
		const bool control = (event.key.mod & (SDL_KMOD_CTRL | SDL_KMOD_GUI)) != 0;
		switch (event.key.scancode)
		{
		case SDL_SCANCODE_A:
			if (control) select_all_ = true;
			break;
		case SDL_SCANCODE_C:
			if (control) SDL_SetClipboardText(address_.c_str());
			break;
		case SDL_SCANCODE_V:
			if (control && !event.key.repeat)
				if (char* text = SDL_GetClipboardText()) { insert(text); SDL_free(text); }
			break;
		case SDL_SCANCODE_BACKSPACE:
			if (select_all_) { address_.clear(); caret_ = 0; }
			else if (caret_) address_.erase(--caret_, 1);
			select_all_ = false;
			break;
		case SDL_SCANCODE_DELETE:
			if (select_all_) { address_.clear(); caret_ = 0; }
			else if (caret_ < address_.size()) address_.erase(caret_, 1);
			select_all_ = false;
			break;
		case SDL_SCANCODE_LEFT:
			if (select_all_) caret_ = 0;
			else if (caret_) --caret_;
			select_all_ = false;
			break;
		case SDL_SCANCODE_RIGHT:
			if (select_all_) caret_ = address_.size();
			else if (caret_ < address_.size()) ++caret_;
			select_all_ = false;
			break;
		case SDL_SCANCODE_HOME: caret_ = 0; select_all_ = false; break;
		case SDL_SCANCODE_END: caret_ = address_.size(); select_all_ = false; break;
		case SDL_SCANCODE_ESCAPE: stop_editing(); break;
		case SDL_SCANCODE_RETURN:
		case SDL_SCANCODE_KP_ENTER:
		{
			const auto pos = coordinate(address_, status);
			if (!event.key.repeat && view.debug.count < view.debug.breakpoints.size() && pos && valid_run_coordinate(view.debug, *pos))
			{
				submit(session, status, frontend_action::breakpoint_add, pos->address, pos->bank);
				stop_editing();
			}
			break;
		}
		default: break;
		}
		dirty_ = true;
	}

private:
	struct view_state
	{
		cpu_debug_snapshot debug;
		uint64_t generation = 0;
		bool navigation_pending = false;
		bool ready = false, step = false, paused = false, manual_paused = false;
		const char* reason = nullptr;
		bool operator==(const view_state&) const = default;
	};

	view_state make_view(const frontend_status& status, bool controls_allowed) const
	{
		view_state view;
		view.debug = status.cpu_debug;
		view.generation = status.generation;
		view.navigation_pending = navigation_pending_;
		view.paused = status.paused;
		view.manual_paused = status.manual_paused;
		view.ready = controls_allowed && !status.busy && frontend_can_cpu_debug(status);
		view.step = view.ready && frontend_can_cpu_step(status);
		if (!status.loaded) view.reason = "Load a ROM to inspect the CPU.";
		else if (!frontend_link_offline(status)) view.reason = "Debugger suspended: active link";
		else if (status.fast_forward_speed > 1 || status.fast_forward_requested || status.rewinding || status.rewind_requested)
			view.reason = "Debugger suspended: fast-forward/rewind";
		else if (status.preferences_open || !controls_allowed) view.reason = "Debugger suspended: dialog open";
		else if (status.busy) view.reason = "Waiting for emulation worker...";
		else if (!view.debug.available) view.reason = "Waiting for CPU snapshot...";
		return view;
	}

	static bool valid_prefix(std::string_view text)
	{
		if (text.starts_with('$')) text.remove_prefix(1);
		else if (text.starts_with("0x") || text.starts_with("0X")) text.remove_prefix(2);
		if (text.size() > 4) return false;
		for (char c : text)
			if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F')))
				return false;
		return true;
	}

	void insert(std::string_view text)
	{
		// Reject overlong clipboard/text input before allocating it.
		if (text.size() > 9) return;
		auto next = select_all_ ? std::string{} : address_;
		const size_t pos = select_all_ ? 0 : caret_;
		next.insert(pos, text);
		const auto colon = next.find(':');
		if (colon == std::string::npos ? !valid_prefix(next) :
			(next.size() > 9 || !valid_prefix(std::string_view(next).substr(0, colon)) ||
			 !valid_prefix(std::string_view(next).substr(colon + 1)))) return;
		address_ = std::move(next);
		caret_ = pos + text.size();
		select_all_ = false;
		dirty_ = true;
	}

	void stop_editing()
	{
		if (!editing_) return;
		editing_ = select_all_ = false;
		dirty_ = true;
		gfx_stop_text_input(context_);
	}

	void finish_close()
	{
		if (!closing_) return;
		auto* context = context_;
		context_ = nullptr;
		closing_ = false;
		last_view_ = {};
		gfx_destroy(context);
	}

	static void submit(frontend_session& session, frontend_status& status, frontend_action action, uint16_t address = 0, uint16_t bank = memory_debug_mapped_bank,
		std::optional<breakpoint_condition> condition = {})
	{
		frontend_command command{action};
		command.address = address;
		command.debug_bank = bank;
		command.debug_generation = status.generation;
		command.condition = condition;
		if (session.submit(std::move(command))) status.busy = true;
	}

	// Merely changing the view address is a host request, not a CPU
	// execution command. The worker wakes even if it is paused.
	void sync_navigation(const frontend_status& status)
	{
		if (navigation_generation_ != status.generation)
		{
			navigation_generation_ = status.generation;
			navigation_pending_ = false;
			disassembly_history_.clear();
			dirty_ = true;
		}
		if (navigation_pending_ && status.cpu_debug.disassembly_address == navigation_target_ &&
			status.cpu_debug.disassembly_bank == navigation_bank_)
		{
			navigation_pending_ = false;
			dirty_ = true;
		}
	}

	bool navigation_ready(const view_state& view) const
	{
		return view.ready && !navigation_pending_ && last_view_.ready && last_view_.debug.available &&
			last_view_.generation == view.generation;
	}

	bool navigate(frontend_session& session, std::optional<uint16_t> address, uint16_t bank = memory_debug_mapped_bank)
	{
		if (!session.set_cpu_disassembly_address(address, bank, navigation_generation_)) return false;
		navigation_target_ = address;
		navigation_bank_ = bank;
		navigation_pending_ = address != last_view_.debug.disassembly_address || bank != last_view_.debug.disassembly_bank;
		dirty_ = true;
		return true;
	}

	void disassembly_next(const view_state& view, frontend_session& session)
	{
		if (!navigation_ready(view) || !last_view_.debug.disassembly_has_next ||
			!navigate(session, last_view_.debug.disassembly_next, last_view_.debug.disassembly_bank)) return;
		// SM83 instructions vary in length; reverse disassembly has no
		// unique alignment. Remember exact page starts instead of guessing.
		if (disassembly_history_.size() == 64) disassembly_history_.erase(disassembly_history_.begin());
		disassembly_history_.push_back({last_view_.debug.disassembly.front().address, last_view_.debug.disassembly_bank});
	}

	void disassembly_previous(const view_state& view, frontend_session& session)
	{
		if (!navigation_ready(view) || disassembly_history_.empty()) return;
		if (navigate(session, disassembly_history_.back().address, disassembly_history_.back().bank)) disassembly_history_.pop_back();
	}

	static std::optional<uint16_t> breakpoint_at(const cpu_debug_snapshot& debug, uint16_t pc, uint16_t mapped = memory_debug_mapped_bank)
	{
		for (unsigned i = 0; i < debug.count; ++i)
			if (debug.breakpoints[i] == pc && (debug.breakpoint_banks[i] == mapped || debug.breakpoint_banks[i] == memory_debug_mapped_bank))
				return debug.breakpoint_banks[i];
		return {};
	}
	static bool valid_run_coordinate(const cpu_debug_snapshot& debug, debugger_coordinate pos)
	{
		return pos.bank == memory_debug_mapped_bank || (pos.address < 0x8000 && pos.bank < debug.rom_bank_count);
	}
	static uint16_t run_bank(const cpu_debug_snapshot& debug, unsigned row)
	{
		return debug.disassembly[row].address < 0x8000 ? debug.disassembly_banks[row] : memory_debug_mapped_bank;
	}
	static std::optional<debugger_coordinate> coordinate(std::string_view input, const frontend_status& status = {})
	{
		debugger_coordinate pos;
		const auto colon = input.find(':');
		if (colon != std::string_view::npos)
		{
			if (!parse_address(input.substr(0, colon), pos.bank) || pos.bank == memory_debug_mapped_bank ||
				!parse_address(input.substr(colon + 1), pos.address)) return {};
		}
		else if (status.symbols)
		{
			if (auto named = status.symbols->resolve(input)) pos = *named;
			else if (!parse_address(input, pos.address)) return {};
		}
		else if (!parse_address(input, pos.address)) return {};
		if (pos.address >= 0xFE00 && pos.bank == 0) pos.bank = memory_debug_mapped_bank;
		return pos;
	}
	void draw_tools(const view_state& view, frontend_status& status, frontend_session& session)
	{
		if (trace_export_.valid() && trace_export_.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
		{
			try
			{
				const auto result = trace_export_.get();
				tool_message_ = result.error.empty() ? "Trace saved: " + result.path : result.error;
			}
			catch (const std::exception& e) { tool_message_ = e.what(); }
		}
		const bool enabled = view.ready && !status.busy;
		ImGui::BeginDisabled(!enabled);
		ImGui::TextUnformatted("Symbol file"); ImGui::SameLine();
		ImGui::SetNextItemWidth(390);
		ImGui::InputText("##symbol-file", symbol_file_, sizeof(symbol_file_));
		ImGui::EndDisabled();
		ImGui::SameLine();
		if (debug_imgui::button("Load .sym", enabled && symbol_file_[0]))
		{
			std::string error;
			auto symbols = debugger_symbols::load(symbol_file_, error);
			if (!symbols) tool_message_ = error;
			else
			{
				frontend_command command{frontend_action::debug_symbols_set};
				command.debug_generation = status.generation;
				command.symbols = std::move(symbols);
				if (session.submit(std::move(command))) { status.busy = true; tool_message_.clear(); }
			}
		}
		ImGui::SameLine();
		if (debug_imgui::button("Clear symbols", enabled && !status.busy && bool(status.symbols)))
		{
			frontend_command command{frontend_action::debug_symbols_set};
			command.debug_generation = status.generation;
			if (session.submit(std::move(command))) { status.busy = true; tool_message_.clear(); }
		}
		ImGui::SameLine();
		if (status.symbols) ImGui::Text("%zu symbols", status.symbols->size());
		else ImGui::TextDisabled("No symbols (optional)");
		ImGui::BeginDisabled(!enabled || status.busy);
		ImGui::SetNextItemWidth(245);
		ImGui::InputText("##symbol-query", symbol_query_, sizeof(symbol_query_));
		ImGui::EndDisabled();
		ImGui::SameLine();
		const auto pos = coordinate(symbol_query_, status);
		if (debug_imgui::button("Add symbol/bank BP", enabled && !status.busy && pos.has_value() && view.debug.count < view.debug.breakpoints.size()))
			submit(session, status, frontend_action::breakpoint_add, pos->address, pos->bank);
		ImGui::SameLine();
		if (debug_imgui::button("Go (mapped)", enabled && !status.busy && navigation_ready(view) && pos.has_value()) && navigate(session, pos->address))
			disassembly_history_.clear();
		ImGui::SameLine();
		const bool physical = pos && pos->bank != memory_debug_mapped_bank && valid_run_coordinate(view.debug, *pos);
		if (debug_imgui::button("Go (bank)", enabled && !status.busy && navigation_ready(view) && physical) &&
			navigate(session, pos->address, pos->bank)) disassembly_history_.clear();
		ImGui::SameLine();
		if (debug_imgui::button("Run to input", view.step && !status.busy && pos && valid_run_coordinate(view.debug, *pos) && !view.debug.crashed))
			submit(session, status, frontend_action::debug_run_to, pos->address, pos->bank);
		ImGui::SameLine(); ImGui::TextDisabled("Label or BANK:ADDR");
		if (debug_imgui::button("Start new trace", enabled && !status.busy && !status.trace_active))
			submit(session, status, frontend_action::debug_trace_start);
		ImGui::SameLine();
		if (debug_imgui::button("Stop trace", enabled && !status.busy && status.trace_active))
			submit(session, status, frontend_action::debug_trace_stop);
		ImGui::SameLine();
		if (debug_imgui::button("Export trace", enabled && !status.busy && status.trace_capture && status.trace_count && !trace_export_.valid()))
		{
			try
			{
				trace_export_ = std::async(std::launch::async, [capture = status.trace_capture] { return debugger_save_trace(*capture); });
				tool_message_ = "Exporting trace...";
			}
			catch (const std::exception& e) { tool_message_ = e.what(); }
		}
		ImGui::SameLine(); ImGui::Text("%zu/%zu | %s", status.trace_count, debugger_trace::limit,
			status.trace_active ? "Capturing" : status.trace_capture ?
			(status.trace_count >= debugger_trace::limit ? "Full - export to view" : "Stopped - export to view") : "Off");
		if (!tool_message_.empty()) ImGui::TextWrapped("%s", tool_message_.c_str());
		ImGui::Separator();
	}

	static unsigned pages(unsigned count) { return (std::max)(1u, (count + page_size - 1) / page_size); }
	void clamp_page(unsigned count)
	{
		if (page_ >= pages(count)) { page_ = pages(count) - 1; dirty_ = true; }
	}

	static constexpr float disassembly_x = 344;
	static constexpr SDL_FRect follow_button{356, 28, 88, 22}, goto_button{452, 28, 96, 22},
		disassembly_prev_button{556, 28, 60, 22}, disassembly_next_button{624, 28, 60, 22};
	static constexpr SDL_FRect disassembly_row(unsigned row) { return {356, 68.f + row * 15, 328, 14}; }
	static constexpr SDL_FRect pause_button{12, 114, 76, 22}, step_button{96, 114, 144, 22}, step_over_button{248, 114, 84, 22};
	static constexpr SDL_FRect address_box{12, 160, 92, 22}, add_button{112, 160, 48, 22},
		pc_button{168, 160, 72, 22}, clear_button{248, 160, 84, 22};
	static constexpr SDL_FRect prev_button{12, 312, 64, 22}, next_button{268, 312, 64, 22};
	static constexpr SDL_FRect remove_button(unsigned row) { return {260, 186.f + row * 15, 72, 14}; }
	static bool inside(const SDL_FRect& r, float x, float y)
	{
		return x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h;
	}

	void fill(const SDL_FRect& rect, SDL_Color color)
	{
		gfx_fill_rect(context_, rect, color);
	}
	template<typename... Args>
	void text(float x, float y, SDL_Color color, const char* format, Args... args)
	{
		gfx_text_format(context_, x, y, color, format, args...);
	}
	void button(const SDL_FRect& rect, const char* label, bool enabled)
	{
		fill(rect, enabled ? SDL_Color{51, 102, 160, 255} : SDL_Color{44, 44, 48, 255});
		text(rect.x + (rect.w - 8.f * std::strlen(label)) / 2, rect.y + (rect.h - 8) / 2,
			enabled ? white_ : muted_, label);
	}

	void draw_imgui_disassembly(const view_state& view, frontend_status& status, frontend_session& session)
	{
		const auto& debug = view.debug;
		ImGui::TextUnformatted("Disassembly");
		ImGui::SameLine();
		if (navigation_pending_) debug_imgui::text(muted_, "Updating...");
		else if (debug.available)
		{
			if (debug.disassembly_address && debug.disassembly_bank != memory_debug_mapped_bank)
				debug_imgui::text(cyan_, "Physical ROM %03X:%04X", unsigned(debug.disassembly_bank), unsigned(*debug.disassembly_address));
			else if (debug.disassembly_address) debug_imgui::text(muted_, "From $%04X", unsigned(*debug.disassembly_address));
			else debug_imgui::text(green_, "Following PC");
		}
		const bool nav = navigation_ready(view) && !status.busy;
		uint16_t address = 0;
		if (debug_imgui::button("Follow PC", nav && debug.disassembly_address.has_value()) && navigate(session, std::nullopt))
			disassembly_history_.clear();
		ImGui::SameLine();
		if (debug_imgui::button("Go to input", nav && !navigation_pending_ && parse_address(address_, address)) && navigate(session, address))
			disassembly_history_.clear();
		ImGui::SameLine();
		if (debug_imgui::button("Prev", nav && !navigation_pending_ && !disassembly_history_.empty())) disassembly_previous(view, session);
		ImGui::SameLine();
		if (debug_imgui::button("Next", nav && !navigation_pending_ && debug.disassembly_has_next)) disassembly_next(view, session);
		const auto table_start = ImGui::GetCursorScreenPos();
		const float table_width = ImGui::GetContentRegionAvail().x;
		if (ImGui::BeginTable("instructions", 5, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH))
		{
			ImGui::TableSetupColumn("BP", ImGuiTableColumnFlags_WidthFixed, 24);
			ImGui::TableSetupColumn("Address", ImGuiTableColumnFlags_WidthFixed, 88);
			ImGui::TableSetupColumn("Bytes", ImGuiTableColumnFlags_WidthFixed, 68);
			ImGui::TableSetupColumn("Instruction", ImGuiTableColumnFlags_WidthStretch);
			ImGui::TableSetupColumn("Run to", ImGuiTableColumnFlags_WidthFixed, 52);
			ImGui::TableHeadersRow();
			if (debug.available)
				for (unsigned i = 0; i < debug.disassembly_count; ++i)
				{
					const auto& line = debug.disassembly[i];
					const auto bank = debug.disassembly_banks[i];
					const bool pc = line.address == debug.pc && bank == debug.pc_bank;
					const auto bp = breakpoint_at(debug, line.address, bank);
					const bool marked = bp.has_value();
					ImGui::PushID(int(line.address));
					ImGui::PushID(int(bank));
					ImGui::TableNextRow();
					ImGui::TableSetColumnIndex(0);
					const bool room = debug.count < debug.breakpoints.size();
					// The ID is the address, not the row index. A running PC may
					// change between press and release; never toggle a different instruction.
					if (debug_imgui::selectable(marked ? "B###bp" : pc ? ">###bp" : ".###bp",
						marked ? breakpoint_color_ : pc ? green_ : muted_, pc || marked,
						view.ready && !status.busy && !navigation_pending_ && (room || marked)))
						submit(session, status, marked ? frontend_action::breakpoint_remove : frontend_action::breakpoint_add, line.address, bp.value_or(debug.disassembly_bank));
					ImGui::TableSetColumnIndex(1);
					if (bank == memory_debug_mapped_bank) debug_imgui::text(pc ? green_ : white_, "----:%04X", unsigned(line.address));
					else debug_imgui::text(pc ? green_ : white_, "%03X:%04X", unsigned(bank), unsigned(line.address));
					ImGui::TableSetColumnIndex(2);
					char bytes[3][3]{};
					for (unsigned j = 0; j < line.length && j < std::size(bytes); ++j)
						cpu_disassembly_byte(bytes[j], line.bytes[j], (line.valid & (1u << j)) != 0);
					debug_imgui::text(white_, "%s %s %s", bytes[0], bytes[1], bytes[2]);
					ImGui::TableSetColumnIndex(3);
					debug_imgui::text(line.valid & 1 ? white_ : muted_, line.mnemonic.data());
					if (status.symbols)
					{
						const auto label = status.symbols->label(line.address, bank);
						if (!label.empty()) { ImGui::SameLine(); debug_imgui::text(cyan_, "%.*s", int(label.size()), label.data()); }
					}
					ImGui::TableSetColumnIndex(4);
					if (debug_imgui::button("Run", view.step && !status.busy && !navigation_pending_ && !debug.crashed))
						submit(session, status, frontend_action::debug_run_to, line.address, run_bank(debug, i));
					ImGui::PopID(); ImGui::PopID();
				}
			ImGui::EndTable();
		}
		const float scroll = debug_imgui::wheel_over(table_start, ImVec2(table_start.x + table_width, ImGui::GetCursorScreenPos().y));
		if (nav && !status.busy && !navigation_pending_)
		{
			if (scroll > 0) disassembly_previous(view, session);
			else if (scroll < 0) disassembly_next(view, session);
		}
		if (debug.available && !debug.disassembly_has_next) ImGui::TextDisabled("End of physical bank window.");
		ImGui::TextUnformatted("BP toggles a breakpoint; Run stops at the selected row.");
	}

	void draw_imgui(const view_state& view, frontend_status& status, frontend_session& session)
	{
		const debug_imgui::compact_layout compact;
		const auto& debug = view.debug;
		// Include the ROM generation in IDs so a release from the old ROM
		// cannot activate a row or input belonging to the next ROM.
		ImGui::PushID(int(view.generation >> 32));
		ImGui::PushID(int(view.generation));
		draw_tools(view, status, session);
		if (ImGui::BeginTable("cpu layout", 2))
		{
			// Keep enough width for all breakpoint controls, and give the
			// remainder to disassembly (including the longest mnemonics).
			ImGui::TableSetupColumn("Controls", ImGuiTableColumnFlags_WidthFixed, 396);
			ImGui::TableSetupColumn("Disassembly", ImGuiTableColumnFlags_WidthStretch);
			ImGui::TableNextRow();
			ImGui::TableSetColumnIndex(0);
			if (view.reason) ImGui::TextWrapped("%s", view.reason);
			else
			{
				const char* states[] = {"Active", "HALT", "STOP", "Speed switch"};
				debug_imgui::text(view.paused ? amber_ : green_, "%s | %s", view.paused ? "Paused" : "Running",
					debug.crashed ? "Illegal opcode" : states[debug.halt & 3]);
			}
			if (debug.available)
			{
				if (ImGui::BeginTable("registers", 2))
				{
					const auto reg = [&](const char* left, uint16_t a, const char* right, uint16_t b) {
						ImGui::TableNextRow(); ImGui::TableSetColumnIndex(0);
						ImGui::Text("%s $%04X", left, unsigned(a));
						ImGui::TableSetColumnIndex(1); ImGui::Text("%s $%04X", right, unsigned(b));
					};
					reg("PC", debug.pc, "SP", debug.sp);
					reg("AF", debug.af, "BC", debug.bc);
					reg("DE", debug.de, "HL", debug.hl);
					ImGui::TableNextRow(); ImGui::TableSetColumnIndex(0);
					ImGui::Text("IF $%02X", unsigned(debug.interrupt_flags));
					ImGui::TableSetColumnIndex(1); ImGui::Text("IE $%02X", unsigned(debug.interrupt_enable));
					ImGui::EndTable();
				}
				ImGui::Text("Z:%u  N:%u  H:%u  C:%u     IME:%u", unsigned((debug.af >> 7) & 1),
					unsigned((debug.af >> 6) & 1), unsigned((debug.af >> 5) & 1), unsigned((debug.af >> 4) & 1), unsigned(debug.ime));
				if (debug.hit) debug_imgui::text(amber_, "%s at $%04X", debug.temporary_hit ?
					(debug.temporary_hit->stack_pointer ? "Step over completed" : "Run target reached") : "Breakpoint", unsigned(*debug.hit));
			}
			if (debug_imgui::button(view.manual_paused ? "Resume" : "Pause", view.ready && !status.busy))
				submit(session, status, view.manual_paused ? frontend_action::debug_resume : frontend_action::debug_pause);
			ImGui::SameLine();
			if (debug_imgui::button("Step instruction", view.step && !status.busy)) submit(session, status, frontend_action::debug_step);
			ImGui::SameLine();
			if (debug_imgui::button("Step over", view.step && !status.busy && debug.step_over_target.has_value()))
				submit(session, status, frontend_action::debug_step_over);
			if (debug.temporary)
			{
				const auto& t = *debug.temporary;
				const char* label = t.stack_pointer ? "Step over" : "Run to";
				if (t.bank == memory_debug_mapped_bank) ImGui::Text("%s $%04X (mapped)", label, unsigned(t.address));
				else ImGui::Text("%s %03X:%04X", label, unsigned(t.bank), unsigned(t.address));
				ImGui::SameLine();
				if (debug_imgui::button("Cancel run", view.ready && !status.busy)) submit(session, status, frontend_action::debug_run_cancel);
			}
			ImGui::Separator();
			ImGui::Text("Address breakpoints (%u/%zu, %u/page)", debug.count, debug.breakpoints.size(), page_size);
			static const char* operands[] = {"AF", "BC", "DE", "HL", "SP", "A", "B", "C", "D", "E", "H", "L", "F", "Memory byte"};
			static const char* comparisons[] = {"==", "!=", "<", "<=", ">", ">="};
			ImGui::BeginDisabled(!view.ready || status.busy);
			ImGui::Checkbox("Conditional", &conditional_);
			std::optional<breakpoint_condition> condition;
			bool valid_condition = true;
			uint16_t breakpoint_bank = memory_debug_mapped_bank;
			if (conditional_)
			{
				ImGui::SetNextItemWidth(116);
				ImGui::Combo("##operand", &condition_operand_, operands, 14);
				ImGui::SameLine(); ImGui::SetNextItemWidth(65);
				ImGui::Combo("##compare", &condition_compare_, comparisons, 6);
				ImGui::SameLine();
				debug_imgui::hex_input("##condition-value", condition_value_, 78, view.ready && !status.busy);
				breakpoint_condition c;
				c.operand = breakpoint_operand(condition_operand_);
				c.compare = breakpoint_compare(condition_compare_);
				valid_condition = parse_address(condition_value_, c.value);
				if (c.operand == breakpoint_operand::memory)
				{
					ImGui::TextUnformatted("Memory address"); ImGui::SameLine();
					debug_imgui::hex_input("##condition-address", condition_address_, 82, view.ready && !status.busy);
					valid_condition = parse_address(condition_address_, c.address) && valid_condition;
					ImGui::TextUnformatted("Bank (blank = mapped)"); ImGui::SameLine();
					debug_imgui::hex_input("##condition-bank", condition_bank_, 70, view.ready && !status.busy);
					if (!condition_bank_.empty()) valid_condition = parse_address(condition_bank_, c.bank) && c.bank != memory_debug_mapped_bank && valid_condition;
				}
				ImGui::TextUnformatted("Breakpoint bank (blank = all)"); ImGui::SameLine();
				debug_imgui::hex_input("##breakpoint-bank", conditional_breakpoint_bank_, 70, view.ready && !status.busy);
				if (!conditional_breakpoint_bank_.empty()) valid_condition = parse_address(conditional_breakpoint_bank_, breakpoint_bank) && breakpoint_bank != memory_debug_mapped_bank && valid_condition;
				valid_condition = valid_condition && c.valid();
				condition = c;
			}
			ImGui::EndDisabled();
			const bool enter = debug_imgui::hex_input("##breakpoint", address_, 104, view.ready && !status.busy);
			uint16_t address = 0;
			const auto can_add = [&](uint16_t pc) {
				if (!view.ready || status.busy || !valid_condition) return false;
				if (debug.count < debug.breakpoints.size()) return true;
				for (unsigned i = 0; i < debug.count; ++i)
					if (debug.breakpoints[i] == pc && debug.breakpoint_banks[i] == breakpoint_bank) return true;
				return false;
			};
			ImGui::SameLine();
			const bool valid = parse_address(address_, address);
			if ((debug_imgui::button("Add", can_add(address) && valid) || enter) && can_add(address) && valid)
				submit(session, status, frontend_action::breakpoint_add, address, breakpoint_bank, condition);
			ImGui::SameLine();
			if (debug_imgui::button("Add PC", can_add(debug.pc))) submit(session, status, frontend_action::breakpoint_add, debug.pc, breakpoint_bank, condition);
			ImGui::SameLine();
			if (debug_imgui::button("Clear all", view.ready && !status.busy && debug.count)) submit(session, status, frontend_action::breakpoint_clear);
			const auto bp_start = ImGui::GetCursorScreenPos();
			const float bp_width = ImGui::GetContentRegionAvail().x;
			if (!debug.count) ImGui::TextDisabled("No breakpoints");
			for (unsigned i = 0; i < page_size && page_ * page_size + i < debug.count; ++i)
			{
				const auto index = page_ * page_size + i;
				const auto pc = debug.breakpoints[index], bank = debug.breakpoint_banks[index];
				ImGui::PushID(int(pc)); ImGui::PushID(int(bank));
				const SDL_Color color = debug.hit == pc && (bank == memory_debug_mapped_bank || bank == debug.hit_bank) ? amber_ : white_;
				if (bank == memory_debug_mapped_bank) debug_imgui::text(color, "all:%04X", unsigned(pc));
				else debug_imgui::text(color, "%03X:%04X", unsigned(bank), unsigned(pc));
				ImGui::SameLine();
				if (debug_imgui::button("Remove", view.ready && !status.busy)) submit(session, status, frontend_action::breakpoint_remove, pc, bank);
				if (const auto& c = debug.breakpoint_conditions[index])
				{
					if (c->operand == breakpoint_operand::memory)
					{
						if (c->bank == memory_debug_mapped_bank) ImGui::Text("  if [$%04X] %s $%02X", unsigned(c->address), comparisons[unsigned(c->compare)], unsigned(c->value));
						else ImGui::Text("  if [%03X:%04X] %s $%02X", unsigned(c->bank), unsigned(c->address), comparisons[unsigned(c->compare)], unsigned(c->value));
					}
					else ImGui::Text("  if %s %s $%X", operands[unsigned(c->operand)], comparisons[unsigned(c->compare)], unsigned(c->value));
				}
				if (status.symbols && bank != memory_debug_mapped_bank)
				{
					const auto label = status.symbols->label(pc, bank);
					if (!label.empty()) { ImGui::SameLine(); debug_imgui::text(cyan_, "%.22s", label.data()); }
				}
				ImGui::PopID(); ImGui::PopID();
			}
			const float bp_scroll = debug_imgui::wheel_over(bp_start, ImVec2(bp_start.x + bp_width, ImGui::GetCursorScreenPos().y));
			if (bp_scroll > 0 && view.ready && page_) --page_;
			else if (bp_scroll < 0 && view.ready && page_ + 1 < pages(debug.count)) ++page_;
			if (debug_imgui::button("Prev##breakpoints", view.ready && page_ > 0)) --page_;
			const unsigned first = page_ * page_size;
			const unsigned shown = debug.count > first ? (std::min)(page_size, debug.count - first) : 0u;
			ImGui::SameLine(); ImGui::Text("Page %u/%u (%u/%u shown)", page_ + 1, pages(debug.count), shown, page_size);
			ImGui::SameLine(); if (debug_imgui::button("Next##breakpoints", view.ready && page_ + 1 < pages(debug.count))) ++page_;
			ImGui::TextWrapped("Conditions and symbol labels appear with each entry. Breakpoints are active only with this window open; frame advance ignores them.");
			ImGui::TableSetColumnIndex(1);
			draw_imgui_disassembly(view, status, session);
			ImGui::EndTable();
		}
		ImGui::PopID(); ImGui::PopID();
	}

	void draw_disassembly(const view_state& view)
	{
		const auto& debug = view.debug;
		fill({disassembly_x, 0, 1, height}, {54, 54, 60, 255});
		text(356, 10, white_, "Disassembly");
		if (view.navigation_pending) text(476, 10, muted_, "Updating...");
		else if (debug.available)
		{
			if (debug.disassembly_address && debug.disassembly_bank != memory_debug_mapped_bank)
				text(476, 10, cyan_, "ROM %03X:%04X", unsigned(debug.disassembly_bank), unsigned(*debug.disassembly_address));
			else if (debug.disassembly_address) text(476, 10, muted_, "From $%04X", unsigned(*debug.disassembly_address));
			else text(476, 10, green_, "Following PC");
		}
		const auto pos = coordinate(address_);
		const bool nav = view.ready && !view.navigation_pending;
		button(follow_button, "Follow PC", nav && debug.disassembly_address.has_value());
		button(goto_button, "Go to input", nav && pos && valid_run_coordinate(debug, *pos));
		button(disassembly_prev_button, "Prev", nav && !disassembly_history_.empty());
		button(disassembly_next_button, "Next", nav && debug.disassembly_has_next);
		text(356, 56, muted_, "BP ADDR    BYTES     INSTRUCTION");
		if (debug.available)
		{
			for (unsigned i = 0; i < debug.disassembly_count; ++i)
			{
				const auto& line = debug.disassembly[i];
				const auto rect = disassembly_row(i);
				const bool pc = line.address == debug.pc && debug.disassembly_banks[i] == debug.pc_bank;
				const bool marked = breakpoint_at(debug, line.address, debug.disassembly_banks[i]).has_value();
				if (pc) fill(rect, {34, 69, 96, 255});
				else if (marked) fill(rect, {70, 40, 40, 255});
				else if (i & 1) fill(rect, {26, 26, 30, 255});
				text(rect.x + 2, rect.y + 3, marked ? breakpoint_color_ : muted_, marked ? "B" : ".");
				if (pc) text(rect.x + 10, rect.y + 3, green_, ">");
				text(378, rect.y + 3, pc ? green_ : white_, "$%04X", unsigned(line.address));
				char bytes[3][3]{};
				for (unsigned j = 0; j < line.length && j < std::size(bytes); ++j)
					cpu_disassembly_byte(bytes[j], line.bytes[j], (line.valid & (1u << j)) != 0);
				text(432, rect.y + 3, muted_, "%s %s %s", bytes[0], bytes[1], bytes[2]);
				text(510, rect.y + 3, line.valid & 1 ? white_ : muted_, line.mnemonic.data());
			}
		}
		else text(356, 76, muted_, "Waiting for CPU snapshot");
		text(356, 342, muted_, "Left: breakpoint. Right: run to row.");
		text(356, 354, muted_, "Go to: ADDR or BANK:ADDR at left.");
	}

	void draw(const view_state& view)
	{
		const auto& debug = view.debug;
		gfx_clear(context_, {16, 16, 16, 255});
		if (view.reason) text(12, 10, muted_, view.reason);
		else
		{
			const char* states[] = {"Active", "HALT", "STOP", "Speed switch"};
			text(12, 10, view.paused ? amber_ : green_, "%s | %s", view.paused ? "Paused" : "Running",
				debug.crashed ? "Illegal opcode" : states[debug.halt & 3]);
		}
		if (debug.available)
		{
			const auto reg = [&](float y, const char* left, uint16_t a, const char* right, uint16_t b) {
				text(12, y, white_, "%s $%04X", left, unsigned(a));
				text(180, y, white_, "%s $%04X", right, unsigned(b));
			};
			reg(28, "PC", debug.pc, "SP", debug.sp);
			reg(42, "AF", debug.af, "BC", debug.bc);
			reg(56, "DE", debug.de, "HL", debug.hl);
			text(12, 70, white_, "Z:%u  N:%u  H:%u  C:%u     IME:%u",
				unsigned((debug.af >> 7) & 1), unsigned((debug.af >> 6) & 1),
				unsigned((debug.af >> 5) & 1), unsigned((debug.af >> 4) & 1), unsigned(debug.ime));
			text(12, 84, white_, "IF $%02X", unsigned(debug.interrupt_flags));
			text(180, 84, white_, "IE $%02X", unsigned(debug.interrupt_enable));
			if (debug.temporary)
			{
				const auto& t = *debug.temporary;
				if (t.bank == memory_debug_mapped_bank) text(12, 98, amber_, "Running to $%04X", unsigned(t.address));
				else text(12, 98, amber_, "Running to %03X:%04X", unsigned(t.bank), unsigned(t.address));
			}
			else if (debug.hit) text(12, 98, amber_, "%s $%04X", debug.temporary_hit ? "Run target" : "Breakpoint", unsigned(*debug.hit));
		}
		button(pause_button, view.manual_paused ? "Resume" : "Pause", view.ready);
		button(step_button, "Step instruction", view.step);
		button(step_over_button, "Step over", view.step && debug.step_over_target.has_value());
		text(12, 146, white_, "Breakpoints (hex, %u/page)", page_size);
		text(284, 146, muted_, "%u/64", debug.count);
		const bool room = debug.count < debug.breakpoints.size();
		const auto pos = coordinate(address_);
		fill(address_box, editing_ ? SDL_Color{44, 80, 120, 255} : SDL_Color{44, 44, 48, 255});
		if (select_all_ && editing_ && !address_.empty())
			fill({address_box.x + 6, address_box.y + 4, 8.f * address_.size(), 14}, {70, 120, 180, 255});
		text(address_box.x + 6, address_box.y + 7, view.ready ? white_ : muted_, address_.empty() && !editing_ ? "$0000" : address_.c_str());
		if (editing_ && !select_all_)
			fill({address_box.x + 6 + 8.f * caret_, address_box.y + 5, 1, 12}, white_);
		button(add_button, "Add", view.ready && room && pos && valid_run_coordinate(debug, *pos));
		button(pc_button, "Add PC", view.ready && room);
		button(clear_button, "Clear all", view.ready && debug.count);
		for (unsigned i = 0; i < page_size && page_ * page_size + i < debug.count; ++i)
		{
			const auto pc = debug.breakpoints[page_ * page_size + i];
			const auto bank = debug.breakpoint_banks[page_ * page_size + i];
			const bool hit = debug.hit == pc && (bank == memory_debug_mapped_bank || bank == debug.hit_bank);
			const auto rect = remove_button(i);
			if (hit) fill({12, rect.y, 240, rect.h}, {82, 61, 32, 255});
			if (bank == memory_debug_mapped_bank) text(16, rect.y + 3, hit ? amber_ : white_, "all:%04X", unsigned(pc));
			else text(16, rect.y + 3, hit ? amber_ : white_, "%03X:%04X", unsigned(bank), unsigned(pc));
			button(rect, "Remove", view.ready);
		}
		if (!debug.count) text(16, 193, muted_, "No breakpoints");
		button(prev_button, "Prev", page_ > 0);
		button(next_button, "Next", page_ + 1 < pages(debug.count));
		text(128, 319, muted_, "Page %u/%u", page_ + 1, pages(debug.count));
		text(12, 342, muted_, "Breakpoints active only with this");
		text(12, 354, muted_, "window open; frame advance ignores them.");
		draw_disassembly(view);
		gfx_update(context_);
	}

	gfx_context* context_ = nullptr;
	bool presenting_ = false, closing_ = false, dirty_ = true;
	bool editing_ = false, select_all_ = false;
	bool conditional_ = false;
	int condition_operand_ = int(breakpoint_operand::a), condition_compare_ = 0;
	std::string condition_value_ = "00", condition_address_ = "C000", condition_bank_, conditional_breakpoint_bank_;
	std::string address_, tool_message_;
	char symbol_file_[1024]{}, symbol_query_[256]{};
	std::future<debugger_trace_export> trace_export_;
	size_t caret_ = 0;
	unsigned page_ = 0;
	uint64_t navigation_generation_ = UINT64_MAX;
	bool navigation_pending_ = false;
	std::optional<uint16_t> navigation_target_;
	uint16_t navigation_bank_ = memory_debug_mapped_bank;
	std::vector<debugger_coordinate> disassembly_history_;
	view_state last_view_{};
	static constexpr SDL_Color white_{230, 230, 230, 255}, muted_{152, 152, 160, 255},
		cyan_{115, 210, 230, 255}, amber_{255, 195, 106, 255}, green_{140, 230, 160, 255}, breakpoint_color_{255, 112, 112, 255};
};
