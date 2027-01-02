#pragma once
#include "frontend_session.h"
#include "gfx.h"
#include "frontend_debug_imgui.h"
#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>
#include <future>
#include <chrono>

// Independent native SDL window. Only copied pages are used for rendering
// and hit testing; even byte edits are requests to the emulator worker.
class frontend_memory_debug_window
{
public:
	static constexpr int width = 576, height = 440;
	static constexpr int window_width = width * 3 / 2, window_height = height * 3 / 2;

	bool visible() const { return context_ && !closing_; }
	bool owns(SDL_WindowID id) const { return context_ && id && gfx_window_id(context_) == id; }

	bool set_visible(bool show, frontend_session& session)
	{
		if (show == visible()) return true;
		if (show)
		{
			if (context_) return false;
			auto* context = gfx_init_viewer(window_width, window_height, "GoodBoy - Memory viewer", 1, 1, debug_window_kind::memory);
			if (!context) return false;
			// Native widgets no longer need the legacy 1.5x SDL canvas.
			if (gfx_is_imgui_viewer(context))
			{ context->fixed_width = 740; context->fixed_height = 610; }
			if (!gfx_set_logical_presentation(context, width, height))
			{
				gfx_destroy(context);
				return false;
			}
			context_ = context;
			selected_ = 0;
			last_watch_hit_ = 0;
			navigation_pending_ = false;
			last_view_ = {};
			dirty_ = true;
		}
		else
		{
			closing_ = true;
			stop_editing();
		}
		session.set_memory_viewer_visible(show);
		if (!presenting_) finish_close();
		return true;
	}

	void present(const frontend_status& status, bool controls_allowed)
	{
		if (!visible() || presenting_) return;
		if (gfx_is_imgui_viewer(context_)) return;
		presenting_ = true;
		const bool correcting = gfx_enforce_fixed_size(context_);
		const auto view = make_view(status, controls_allowed);
		sync(view);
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
			const auto view = make_view(status, controls_allowed);
			sync(view);
			last_view_ = view;
			draw_imgui(view, status, session);
		});
	}

	void event(const SDL_Event& event, frontend_status& status, bool controls_allowed, frontend_session& session)
	{
		if (!visible()) return;
		if (event.type >= SDL_EVENT_WINDOW_FIRST && event.type <= SDL_EVENT_WINDOW_LAST)
		{
			dirty_ = true;
			if (event.type == SDL_EVENT_WINDOW_FOCUS_LOST) stop_editing();
			return;
		}
		const auto view = make_view(status, controls_allowed);
		// Do not edit or navigate using a page that has not been painted.
		if (!ready(view))
		{
			stop_editing();
			return;
		}
		if (event.type == SDL_EVENT_MOUSE_WHEEL)
		{
			float scroll = event.wheel.y;
			if (event.wheel.direction == SDL_MOUSEWHEEL_FLIPPED) scroll = -scroll;
			if (scroll > 0 && view.debug.base) navigate(uint16_t(view.debug.base - 256), session);
			else if (scroll < 0 && view.debug.base < 0xFF00) navigate(uint16_t(view.debug.base + 256), session);
			return;
		}
		if (event.type == SDL_EVENT_MOUSE_BUTTON_DOWN && event.button.button == SDL_BUTTON_LEFT)
		{
			float x, y;
			if (!gfx_viewer_coordinates(context_, event.button.x, event.button.y, &x, &y)) return;
			if (inside(address_box, x, y)) { start_editing(field::address); return; }
			if (inside(value_box, x, y) && writable(view)) { start_editing(field::value); return; }
			if (inside(bank_box, x, y) && view.debug.banks.count) { start_editing(field::bank); return; }
			stop_editing();
			uint16_t address = 0;
			if (inside(go_button, x, y) && parse(address_, 4, address)) navigate(address, session);
			else if (inside(prev_button, x, y) && view.debug.base) navigate(uint16_t(view.debug.base - 256), session);
			else if (inside(next_button, x, y) && view.debug.base < 0xFF00) navigate(uint16_t(view.debug.base + 256), session);
			else if (inside(pc_button, x, y)) navigate(view.debug.pc, session, memory_debug_mapped_bank);
			else if (inside(bank_select_button, x, y)) select_bank(view, session);
			else if (inside(bank_prev_button, x, y)) adjacent_bank(view, session, -1);
			else if (inside(bank_next_button, x, y)) adjacent_bank(view, session, 1);
			else if (inside(mapped_button, x, y) && view.debug.bank != memory_debug_mapped_bank)
				navigate(selected_, session, memory_debug_mapped_bank);
			else if (inside(apply_button, x, y)) apply(view, status, session);
			else if (inside(read_watch_button, x, y)) watch(view, status, session, memory_watch_read);
			else if (inside(write_watch_button, x, y)) watch(view, status, session, memory_watch_write);
			else if (inside(clear_watch_button, x, y) && view.debug.watchpoint_count)
				watch(view, status, session, 0);
			else if (y >= grid_y && y < grid_y + 16 * row_height)
			{
				int col = -1;
				if (x >= hex_x && x < hex_x + 16 * hex_stride) col = int((x - hex_x) / hex_stride);
				else if (x >= ascii_x && x < ascii_x + 16 * 8) col = int((x - ascii_x) / 8);
				if (col >= 0)
				{
					selected_ = uint16_t(view.debug.base + int((y - grid_y) / row_height) * 16 + col);
					reset_fields(view);
					dirty_ = true;
				}
			}
			return;
		}
		if (editing_ == field::none) return;
		if (event.type == SDL_EVENT_TEXT_INPUT && event.text.text)
		{
			insert(event.text.text);
			return;
		}
		if (event.type != SDL_EVENT_KEY_DOWN) return;
		auto& input = edit_input();
		const bool control = (event.key.mod & (SDL_KMOD_CTRL | SDL_KMOD_GUI)) != 0;
		switch (event.key.scancode)
		{
		case SDL_SCANCODE_A: if (control) select_all_ = true; break;
		case SDL_SCANCODE_C: if (control) SDL_SetClipboardText(input.c_str()); break;
		case SDL_SCANCODE_V:
			if (control && !event.key.repeat)
				if (char* clipboard = SDL_GetClipboardText()) { insert(clipboard); SDL_free(clipboard); }
			break;
		case SDL_SCANCODE_BACKSPACE:
			if (select_all_) { input.clear(); caret_ = 0; }
			else if (caret_) input.erase(--caret_, 1);
			select_all_ = false;
			break;
		case SDL_SCANCODE_DELETE:
			if (select_all_) { input.clear(); caret_ = 0; }
			else if (caret_ < input.size()) input.erase(caret_, 1);
			select_all_ = false;
			break;
		case SDL_SCANCODE_LEFT:
			if (select_all_) caret_ = 0;
			else if (caret_) --caret_;
			select_all_ = false;
			break;
		case SDL_SCANCODE_RIGHT:
			if (select_all_) caret_ = input.size();
			else if (caret_ < input.size()) ++caret_;
			select_all_ = false;
			break;
		case SDL_SCANCODE_HOME: caret_ = 0; select_all_ = false; break;
		case SDL_SCANCODE_END: caret_ = input.size(); select_all_ = false; break;
		case SDL_SCANCODE_ESCAPE: stop_editing(); reset_fields(view); break;
		case SDL_SCANCODE_RETURN:
		case SDL_SCANCODE_KP_ENTER:
			if (!event.key.repeat)
			{
				uint16_t address;
				if (editing_ == field::address && parse(address_, 4, address)) navigate(address, session);
				else if (editing_ == field::value) apply(view, status, session);
				else if (editing_ == field::bank) select_bank(view, session);
			}
			break;
		default: break;
		}
		dirty_ = true;
	}

private:
	enum class field { none, address, value, bank };
	struct view_state
	{
		memory_debug_snapshot debug;
		uint64_t generation = 0;
		bool ready = false;
		const char* reason = nullptr;
		bool operator==(const view_state&) const = default;
	};

	static view_state make_view(const frontend_status& status, bool controls_allowed)
	{
		view_state view{status.memory_debug, status.generation};
		view.ready = controls_allowed && !status.busy && frontend_can_debug_memory(status);
		if (!status.loaded) view.reason = "Load a ROM to inspect memory.";
		else if (!frontend_link_offline(status)) view.reason = "Memory viewer suspended: active link";
		else if (status.fast_forward_speed > 1 || status.fast_forward_requested || status.rewinding || status.rewind_requested)
			view.reason = "Memory viewer suspended: fast-forward/rewind";
		else if (status.preferences_open || !controls_allowed) view.reason = "Memory viewer suspended: dialog open";
		else if (status.busy) view.reason = "Waiting for emulation worker...";
		else if (!status.paused || !status.manual_paused)
			view.reason = view.debug.watchpoint_count && frontend_can_watch_memory(status) ?
				"Running | memory breakpoints armed" : "Pause emulation to inspect or edit memory.";
		else if (!view.debug.available) view.reason = "Waiting for memory snapshot...";
		return view;
	}

	bool ready(const view_state& view) const
	{
		return view.ready && last_view_.ready && !navigation_pending_ &&
			view.generation == last_view_.generation && view.debug.revision == last_view_.debug.revision;
	}

	bool writable(const view_state& view) const
	{
		return view.ready && (selected_ & 0xFF00) == view.debug.base &&
			view.debug.permissions[selected_ & 0xFF] == memory_debug_snapshot::writable;
	}

	void sync(const view_state& view)
	{
		if (view.generation != last_view_.generation)
		{
			navigation_pending_ = false;
			last_watch_hit_ = 0;
			selected_ = view.debug.base;
		}
		if (!view.ready) stop_editing();
		if (view.ready && (view.debug.revision != last_view_.debug.revision || !last_view_.ready ||
			view.generation != last_view_.generation))
		{
			stop_editing();
			if (navigation_pending_ && (selected_ & 0xFF00) == view.debug.base && pending_bank_ == view.debug.bank)
				navigation_pending_ = false;
			if (!navigation_pending_ && (selected_ & 0xFF00) != view.debug.base) selected_ = view.debug.base;
			if (view.debug.watch_hit && view.debug.watch_hit->serial != last_watch_hit_)
			{
				const auto& hit = *view.debug.watch_hit;
				last_watch_hit_ = hit.serial;
				// The worker jumps to the watched page and scope on a hit.
				// Select the precise byte once; later browsing stays manual.
				if ((hit.address & 0xFF00) == view.debug.base && hit.bank == view.debug.bank)
				{
					selected_ = hit.address;
					navigation_pending_ = false;
				}
			}
			if (!navigation_pending_) reset_fields(view);
		}
	}

	static bool prefix(std::string_view input, unsigned digits)
	{
		if (input.starts_with('$')) input.remove_prefix(1);
		else if (input.starts_with("0x") || input.starts_with("0X")) input.remove_prefix(2);
		if (input.size() > digits) return false;
		for (char c : input)
			if (!((c >= '0' && c <= '9') || (c >= 'A' && c <= 'F') || (c >= 'a' && c <= 'f'))) return false;
		return true;
	}
	static bool parse(std::string_view input, unsigned digits, uint16_t& result)
	{
		if (!prefix(input, digits)) return false;
		if (input.starts_with('$')) input.remove_prefix(1);
		else if (input.starts_with("0x") || input.starts_with("0X")) input.remove_prefix(2);
		if (input.empty()) return false;
		result = 0;
		for (char c : input)
			result = uint16_t((result << 4) | (c <= '9' ? c - '0' : c <= 'F' ? c - 'A' + 10 : c - 'a' + 10));
		return true;
	}

	void reset_fields(const view_state& view)
	{
		char hex[5];
		std::snprintf(hex, sizeof(hex), "%04X", unsigned(selected_));
		address_ = hex;
		const unsigned i = selected_ & 0xFF;
		if (view.debug.permissions[i] != memory_debug_snapshot::unavailable)
		{
			std::snprintf(hex, sizeof(hex), "%02X", unsigned(view.debug.bytes[i]));
			value_ = hex;
		}
		else value_.clear();
		const auto bank = displayed_bank(view);
		if (bank != memory_debug_mapped_bank)
		{
			std::snprintf(hex, sizeof(hex), "%03X", unsigned(bank));
			bank_ = hex;
		}
		else bank_.clear();
	}

	static uint16_t displayed_bank(const view_state& view)
	{
		return view.debug.bank == memory_debug_mapped_bank ? view.debug.banks.mapped : view.debug.bank;
	}

	static const char* bank_region(uint16_t addr)
	{
		switch (memory_debug_region_at(addr))
		{
		case memory_debug_region::rom_lower:
		case memory_debug_region::rom_upper: return "ROM";
		case memory_debug_region::vram: return "VRAM";
		case memory_debug_region::sram: return "SRAM";
		case memory_debug_region::wram_fixed:
		case memory_debug_region::wram_banked: return "WRAM";
		default: return "";
		}
	}

	void navigate(uint16_t address, frontend_session& session)
	{
		// Keep an explicitly selected bank while paging within its window.
		const auto bank = memory_debug_region_at(address) == memory_debug_region_at(last_view_.debug.base) ?
			last_view_.debug.bank : memory_debug_mapped_bank;
		navigate(address, session, bank);
	}

	void navigate(uint16_t address, frontend_session& session, uint16_t bank)
	{
		if (!session.set_memory_viewer_address(address, bank)) return;
		stop_editing();
		selected_ = address;
		pending_bank_ = bank;
		navigation_pending_ = (address & 0xFF00) != last_view_.debug.base || bank != last_view_.debug.bank;
		if (!navigation_pending_) reset_fields(last_view_);
		dirty_ = true;
	}

	void select_bank(const view_state& view, frontend_session& session)
	{
		uint16_t bank;
		if (parse(bank_, 3, bank) && view.debug.banks.contains(bank))
			navigate(selected_, session, bank);
	}

	static uint16_t adjacent_bank_number(const view_state& view, int delta)
	{
		const auto& banks = view.debug.banks;
		auto bank = displayed_bank(view);
		if (!banks.contains(bank))
			return delta > 0 && banks.count ? banks.first : memory_debug_mapped_bank;
		const int next = int(bank) + delta;
		return next >= 0 && banks.contains(uint16_t(next)) ? uint16_t(next) : memory_debug_mapped_bank;
	}

	void adjacent_bank(const view_state& view, frontend_session& session, int delta)
	{
		const auto bank = adjacent_bank_number(view, delta);
		if (bank != memory_debug_mapped_bank) navigate(selected_, session, bank);
	}

	void apply(const view_state& view, frontend_status& status, frontend_session& session)
	{
		uint16_t value;
		if (!ready(view) || !writable(view) || !parse(value_, 2, value)) return;
		frontend_command command{frontend_action::memory_write};
		command.address = selected_;
		command.memory_value = uint8_t(value);
		command.memory_revision = view.debug.revision;
		if (session.submit(std::move(command)))
		{
			status.busy = true;
			stop_editing();
		}
	}

	static uint8_t watch_flags(const view_state& view, uint16_t address)
	{
		for (unsigned i = 0; i < view.debug.watchpoint_count; ++i)
		{
			const auto& watchpoint = view.debug.watchpoints[i];
			if (watchpoint.address == address && watchpoint.bank == view.debug.bank)
				return watchpoint.access;
		}
		return 0;
	}

	bool watch_room(const view_state& view) const
	{
		return watch_flags(view, selected_) || view.debug.watchpoint_count < memory_watchpoint_limit;
	}

	void watch(const view_state& view, frontend_status& status, frontend_session& session, uint8_t access)
	{
		if (!ready(view) || (selected_ & 0xFF00) != view.debug.base || (access && !watch_room(view))) return;
		frontend_command command{access ? frontend_action::memory_watch_toggle : frontend_action::memory_watch_clear};
		command.address = selected_;
		command.memory_value = access;
		command.memory_revision = view.debug.revision;
		if (session.submit(std::move(command))) status.busy = true;
	}

	void start_editing(field next)
	{
		if (editing_ == field::none && !gfx_start_text_input(context_)) return;
		editing_ = next;
		select_all_ = true;
		caret_ = edit_input().size();
		dirty_ = true;
	}

	void stop_editing()
	{
		if (editing_ == field::none) return;
		editing_ = field::none;
		select_all_ = false;
		dirty_ = true;
		gfx_stop_text_input(context_);
	}

	std::string& edit_input()
	{
		return editing_ == field::address ? address_ : editing_ == field::bank ? bank_ : value_;
	}

	void insert(std::string_view input)
	{
		const unsigned digits = editing_ == field::address ? 4 : editing_ == field::bank ? 3 : 2;
		if (input.size() > digits + 2) return;
		auto& target = edit_input();
		auto next = select_all_ ? std::string{} : target;
		const size_t pos = select_all_ ? 0 : caret_;
		next.insert(pos, input);
		if (!prefix(next, digits)) return;
		target = std::move(next);
		caret_ = pos + input.size();
		select_all_ = false;
		dirty_ = true;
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

	static constexpr float grid_y = 103, row_height = 15, hex_x = 68, hex_stride = 23, ascii_x = 436;
	static constexpr SDL_FRect address_box{76, 28, 72, 22}, go_button{156, 28, 44, 22},
		prev_button{224, 28, 64, 22}, next_button{296, 28, 64, 22}, pc_button{378, 28, 80, 22};
	static constexpr SDL_FRect bank_box{76, 56, 64, 22}, bank_select_button{148, 56, 64, 22},
		bank_prev_button{220, 56, 30, 22}, bank_next_button{258, 56, 30, 22}, mapped_button{296, 56, 72, 22};
	static constexpr SDL_FRect value_box{210, 352, 58, 22}, apply_button{276, 352, 64, 22};
	static constexpr SDL_FRect read_watch_button{76, 380, 88, 22}, write_watch_button{172, 380, 96, 22},
		clear_watch_button{276, 380, 88, 22};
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
	void button(const SDL_FRect& rect, const char* label, bool enabled, bool selected = false)
	{
		fill(rect, enabled ? selected ? SDL_Color{114, 81, 35, 255} : SDL_Color{51, 102, 160, 255} : SDL_Color{44, 44, 48, 255});
		text(rect.x + (rect.w - 8.f * std::strlen(label)) / 2, rect.y + 7, enabled ? white_ : muted_, label);
	}
	void draw_field(SDL_FRect rect, field type, const std::string& input, bool enabled)
	{
		const bool active = editing_ == type;
		fill(rect, active ? SDL_Color{44, 80, 120, 255} : SDL_Color{44, 44, 48, 255});
		if (active && select_all_ && !input.empty())
			fill({rect.x + 6, rect.y + 4, 8.f * input.size(), 14}, {70, 120, 180, 255});
		text(rect.x + 6, rect.y + 7, enabled ? white_ : muted_, input.c_str());
		if (active && !select_all_)
			fill({rect.x + 6 + 8.f * caret_, rect.y + 5, 1, 12}, white_);
	}

	void draw_value_tools(const view_state& view, frontend_status& status, frontend_session& session)
	{
		const auto& debug = view.debug;
		const auto enabled = [&] { return ready(view) && !status.busy && !navigation_pending_; };
		const auto submit = [&](frontend_action action, uint16_t address = 0, uint16_t bank = memory_debug_mapped_bank,
			std::string name = {}, memory_search_mode mode = memory_search_mode::exact, uint8_t value = 0) {
			frontend_command command{action};
			command.address = address;
			command.debug_bank = bank;
			command.value = std::move(name);
			command.debug_generation = view.generation;
			command.memory_revision = debug.revision;
			command.search_mode = mode;
			command.memory_value = value;
			if (!session.submit(std::move(command))) return false;
			status.busy = true;
			return true;
		};
		ImGui::Text("Named watches (%u/32)", unsigned(debug.named_watches.size()));
		ImGui::Text("Selected: $%04X", unsigned(selected_));
		ImGui::SameLine();
		if (debug.bank == memory_debug_mapped_bank) ImGui::TextUnformatted("Mapped");
		else ImGui::Text("Bank $%03X", unsigned(debug.bank));
		ImGui::BeginDisabled(!enabled());
		ImGui::SetNextItemWidth(200);
		ImGui::InputText("##watch-name", watch_name_, sizeof(watch_name_));
		ImGui::EndDisabled();
		ImGui::SameLine();
		if (debug_imgui::button("Add / rename watch", enabled() && *watch_name_))
			submit(frontend_action::named_watch_set, selected_, debug.bank, watch_name_);
		const unsigned pages = (std::max)(1u, (unsigned(debug.named_watches.size()) + 4) / 5);
		named_page_ = (std::min)(named_page_, pages - 1);
		if (debug_imgui::button("Prev##named", named_page_ > 0)) --named_page_;
		ImGui::SameLine(); ImGui::Text("%u/%u", named_page_ + 1, pages);
		ImGui::SameLine(); if (debug_imgui::button("Next##named", named_page_ + 1 < pages)) ++named_page_;
		for (unsigned i = named_page_ * 5; i < debug.named_watches.size() && i < (named_page_ + 1) * 5; ++i)
		{
			const auto& w = debug.named_watches[i];
			ImGui::PushID(int(i));
			if (debug_imgui::button("Go", enabled()) && submit(frontend_action::named_watch_goto, w.address, w.bank))
			{
				selected_ = w.address;
				pending_bank_ = w.bank;
				navigation_pending_ = (w.address & 0xFF00) != debug.base || w.bank != debug.bank;
				if (!navigation_pending_) reset_fields(view);
				value_tools_ = false;
			}
			ImGui::SameLine();
			if (debug_imgui::button("Remove", enabled())) submit(frontend_action::named_watch_remove, w.address, w.bank);
			ImGui::SameLine();
			if (w.bank == memory_debug_mapped_bank) ImGui::Text("map:%04X", unsigned(w.address));
			else ImGui::Text("%03X:%04X", unsigned(w.bank), unsigned(w.address));
			ImGui::SameLine();
			if (w.value) ImGui::Text("$%02X", unsigned(*w.value));
			else ImGui::TextUnformatted("??");
			ImGui::SameLine(); ImGui::TextUnformatted(w.name.c_str());
			ImGui::PopID();
		}
		ImGui::Separator();
		ImGui::TextUnformatted("Value search (mapped CPU addresses, hexadecimal bytes)");
		ImGui::TextWrapped("Search results are captured values. Resume, pause and refine to compare; bank switches can change mapped values.");
		uint16_t value = 0;
		debug_imgui::hex_input("##search-value", search_value_, 80, enabled());
		const bool valid = parse(search_value_, 2, value);
		ImGui::SameLine();
		if (debug_imgui::button("Start exact", enabled() && valid))
		{
			if (submit(frontend_action::memory_search_start, 0, memory_debug_mapped_bank, {}, memory_search_mode::exact, uint8_t(value))) search_page_ = 0;
		}
		ImGui::SameLine();
		if (debug_imgui::button("Start unknown", enabled()))
		{
			if (submit(frontend_action::memory_search_start, 0, memory_debug_mapped_bank, {}, memory_search_mode::unknown)) search_page_ = 0;
		}
		ImGui::SameLine();
		if (debug_imgui::button("Clear search", enabled() && bool(debug.search)))
			submit(frontend_action::memory_search_clear);
		const auto refine = [&](const char* label, memory_search_mode mode, bool allow = true) {
			if (debug_imgui::button(label, enabled() && bool(debug.search) && allow) &&
				submit(frontend_action::memory_search_refine, 0, memory_debug_mapped_bank, {}, mode, uint8_t(value))) search_page_ = 0;
		};
		refine("Exact", memory_search_mode::exact, valid); ImGui::SameLine();
		refine("Changed", memory_search_mode::changed); ImGui::SameLine();
		refine("Unchanged", memory_search_mode::unchanged); ImGui::SameLine();
		refine("Increased", memory_search_mode::increased); ImGui::SameLine();
		refine("Decreased", memory_search_mode::decreased);
		if (!debug.search) { ImGui::TextDisabled("No available search"); return; }
		const auto& matches = *debug.search;
		const unsigned search_pages = (std::max)(1u, (unsigned(matches.size()) + 7) / 8);
		search_page_ = (std::min)(search_page_, search_pages - 1);
		ImGui::Text("%u matches", unsigned(matches.size())); ImGui::SameLine();
		if (debug_imgui::button("Prev##search", search_page_ > 0)) --search_page_;
		ImGui::SameLine(); ImGui::Text("%u/%u", search_page_ + 1, search_pages);
		ImGui::SameLine(); if (debug_imgui::button("Next##search", search_page_ + 1 < search_pages)) ++search_page_;
		ImGui::SameLine();
		uint16_t jump = 0;
		const bool enter = debug_imgui::hex_input("##search-jump", search_jump_, 82, enabled() && !matches.empty());
		const bool valid_jump = parse(search_jump_, 4, jump);
		ImGui::SameLine();
		if ((debug_imgui::button("Find address", enabled() && !matches.empty() && valid_jump) || enter) && enabled() && !matches.empty() && valid_jump)
		{
			const auto at = std::lower_bound(matches.begin(), matches.end(), jump,
				[](const memory_search_match& m, uint16_t address) { return m.address < address; });
			search_page_ = unsigned((at == matches.end() ? matches.size() - 1 : size_t(at - matches.begin())) / 8);
		}
		for (unsigned i = search_page_ * 8; i < matches.size() && i < (search_page_ + 1) * 8; ++i)
		{
			const auto& hit = matches[i];
			ImGui::PushID(int(hit.address));
			char row[40];
			std::snprintf(row, sizeof(row), "$%04X = $%02X", unsigned(hit.address), unsigned(hit.value));
			if (debug_imgui::selectable(row, white_, false, enabled()))
			{
				navigate(hit.address, session, memory_debug_mapped_bank);
				value_tools_ = false;
			}
			ImGui::PopID();
		}
	}

	static std::string capture_hex(uint16_t value)
	{
		char hex[5]; std::snprintf(hex, sizeof(hex), "%04X", unsigned(value)); return hex;
	}
	static std::string capture_bank(uint16_t bank)
	{
		return bank == memory_debug_mapped_bank ? "----" : capture_hex(bank);
	}
	static std::string capture_value(const debugger_memory_cell& cell)
	{
		if (!cell.value) return "??";
		char hex[3]; std::snprintf(hex, sizeof(hex), "%02X", unsigned(*cell.value)); return hex;
	}

	void draw_snapshot_tools(const view_state& view, frontend_status& status, frontend_session& session)
	{
		const auto& debug = view.debug;
		const bool enabled = ready(view) && !status.busy && !navigation_pending_;
		if (memory_export_.valid() && memory_export_.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
		{
			try
			{
				const auto result = memory_export_.get();
				memory_export_message_ = result.error.empty() ? "Saved: " + result.path : result.error;
			}
			catch (const std::exception& e) { memory_export_message_ = e.what(); }
		}

		ImGui::TextUnformatted("Capture memory at the current paused instruction boundary");
		if (debug.bank == memory_debug_mapped_bank) ImGui::TextUnformatted("Mapped CPU address space");
		else ImGui::Text("Physical bank $%04X (selected in hex viewer)", unsigned(debug.bank));
		if (debug_imgui::button("Current page", enabled))
		{
			capture_first_ = capture_hex(debug.base);
			capture_last_ = capture_hex(uint16_t(debug.base + 0xFF));
			capture_whole_ = false;
		}
		ImGui::SameLine();
		if (debug_imgui::button("Entire address space", enabled && debug.bank == memory_debug_mapped_bank))
		{
			capture_first_ = "0000"; capture_last_ = "FFFF"; capture_whole_ = false;
		}
		if (debug.bank == memory_debug_mapped_bank) capture_whole_ = false;
		ImGui::BeginDisabled(!enabled || debug.bank == memory_debug_mapped_bank);
		ImGui::Checkbox("Whole physical bank", &capture_whole_);
		ImGui::EndDisabled();
		ImGui::TextUnformatted(capture_whole_ ? "Bank window address" : "First address"); ImGui::SameLine();
		debug_imgui::hex_input("##capture-first", capture_first_, 110, enabled);
		if (!capture_whole_)
		{
			ImGui::SameLine(); ImGui::TextUnformatted("Last address"); ImGui::SameLine();
			debug_imgui::hex_input("##capture-last", capture_last_, 110, enabled);
		}
		debugger_memory_request request;
		request.bank = debug.bank;
		request.whole_bank = capture_whole_;
		const bool valid = parse(capture_first_, 4, request.first) &&
			(capture_whole_ || parse(capture_last_, 4, request.last)) && request.valid() &&
			(debug.bank == memory_debug_mapped_bank || memory_debug_region_at(request.first) == memory_debug_region_at(debug.base));
		const auto take = [&](unsigned slot) {
			frontend_command command{frontend_action::memory_capture};
			command.capture_slot = uint8_t(slot);
			command.capture_request = request;
			command.memory_revision = debug.revision;
			command.debug_generation = view.generation;
			if (session.submit(std::move(command))) status.busy = true;
		};
		if (debug_imgui::button("Capture A", enabled && valid)) take(0);
		ImGui::SameLine();
		if (debug_imgui::button("Capture B", enabled && valid && !status.busy)) take(1);
		ImGui::SameLine();
		ImGui::TextUnformatted("?? = unavailable, ---- = unknown/unbanked");

		const auto& captures = status.memory_captures;
		if (compared_ != captures)
		{
			compared_ = captures;
			comparison_ = {};
			if (captures[0] && captures[1])
			{
				try { comparison_ = debugger_compare_memory(*captures[0], *captures[1]); }
				catch (const std::exception& e) { comparison_.error = e.what(); }
			}
			report_page_ = captures[0] && captures[1] && comparison_.error.empty() ? 0 : captures[0] ? 1 : 2;
		}
		for (unsigned i = 0; i < captures.size(); ++i)
		{
			ImGui::PushID(int(i));
			const auto& capture = captures[i];
			if (!capture) ImGui::Text("Snapshot %c: empty", char('A' + i));
			else
			{
				const auto bank = capture->bank == memory_debug_mapped_bank ? "mapped" : capture_bank(capture->bank);
				ImGui::Text("%c: %04X-%04X | %s | %s | PC %04X", char('A' + i),
					unsigned(capture->first), unsigned(capture->last), bank.c_str(),
					hardware_model_name(capture->model), unsigned(capture->pc));
				ImGui::TextWrapped("%s", capture->rom.c_str());
				if (debug_imgui::button("Export text", !memory_export_.valid()))
				{
					try
					{
						memory_export_ = std::async(std::launch::async, [capture] { return debugger_save_memory(*capture); });
						memory_export_message_ = "Exporting memory snapshot...";
					}
					catch (const std::exception& e) { memory_export_message_ = e.what(); }
				}
			}
			ImGui::PopID();
		}
		if (!memory_export_message_.empty()) ImGui::TextWrapped("%s", memory_export_message_.c_str());
		ImGui::Separator();
		if (captures[0] && captures[1] && !comparison_.error.empty())
			ImGui::TextWrapped("%s", comparison_.error.c_str());
		const bool comparable = captures[0] && captures[1] && comparison_.error.empty();
		if (debug_imgui::button("Differences", comparable)) report_page_ = 0;
		ImGui::SameLine();
		if (debug_imgui::button("A bytes", bool(captures[0]))) report_page_ = 1;
		ImGui::SameLine();
		if (debug_imgui::button("B bytes", bool(captures[1]))) report_page_ = 2;
		if (report_page_ == 0 && comparable)
		{
			ImGui::Text("%u changed coordinates | values %u | availability %u | banks %u",
				unsigned(comparison_.changes.size()), unsigned(comparison_.values), unsigned(comparison_.availability),
				unsigned(comparison_.mappings));
			ImGui::Text("Unchanged %u | unavailable in both (same bank) %u", unsigned(comparison_.unchanged), unsigned(comparison_.unknown));
			ImGui::TextUnformatted("Address   A bank A byte   B bank B byte   Changes");
			if (ImGui::BeginChild("##capture-deltas", ImVec2(0, 0), ImGuiChildFlags_Borders))
			{
				ImGuiListClipper clipper;
				clipper.Begin(int(comparison_.changes.size()));
				while (clipper.Step())
					for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i)
					{
						const auto& delta = comparison_.changes[size_t(i)];
						const size_t offset = delta.address - captures[0]->first;
						const auto& a = captures[0]->cells[offset];
						const auto& b = captures[1]->cells[offset];
						ImGui::Text("%04X      %s   %s       %s   %s       %s%s%s", unsigned(delta.address),
							capture_bank(a.bank).c_str(), capture_value(a).c_str(), capture_bank(b.bank).c_str(),
							capture_value(b).c_str(), delta.value ? "Value " : "", delta.availability ? "Availability " : "",
							delta.mapping ? "Bank" : "");
					}
			}
			ImGui::EndChild();
		}
		else if (report_page_ > 0 && captures[report_page_ - 1])
		{
			const auto& capture = *captures[report_page_ - 1];
			ImGui::Text("Snapshot %c | %u address coordinates", char('A' + report_page_ - 1), unsigned(capture.cells.size()));
			ImGui::TextUnformatted("Address   Bank    Byte");
			if (ImGui::BeginChild("##capture-bytes", ImVec2(0, 0), ImGuiChildFlags_Borders))
			{
				ImGuiListClipper clipper;
				clipper.Begin(int(capture.cells.size()));
				while (clipper.Step())
					for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i)
					{
						const auto& cell = capture.cells[size_t(i)];
						ImGui::Text("%04X      %s    %s", unsigned(capture.first) + unsigned(i),
							capture_bank(cell.bank).c_str(), capture_value(cell).c_str());
					}
			}
			ImGui::EndChild();
		}
	}

	void draw_imgui(const view_state& view, frontend_status& status, frontend_session& session)
	{
		const debug_imgui::compact_layout compact;
		const auto& debug = view.debug;
		const bool enabled = ready(view);
		// Revisions and generations protect both editable fields and the hex
		// grid against a press/release spanning a worker page change.
		ImGui::PushID(int(view.generation >> 32)); ImGui::PushID(int(view.generation));
		ImGui::PushID(int(debug.revision >> 32)); ImGui::PushID(int(debug.revision));
		if (view.reason) ImGui::TextWrapped("%s", view.reason);
		else debug_imgui::text(green_, navigation_pending_ ? "Updating page..." :
			debug.bank == memory_debug_mapped_bank ? "Paused | currently mapped CPU memory" : "Paused | physical bank memory");
		if (debug_imgui::button(value_tools_ || snapshot_tools_ ? "Back to hex viewer" : "Named watches / value search", true))
		{
			value_tools_ = !value_tools_ && !snapshot_tools_;
			snapshot_tools_ = false;
		}
		ImGui::SameLine();
		if (debug_imgui::button("Memory snapshots", !snapshot_tools_))
		{
			snapshot_tools_ = true;
			value_tools_ = false;
			capture_first_ = capture_hex(debug.base);
			capture_last_ = capture_hex(uint16_t(debug.base + 0xFF));
			capture_whole_ = false;
		}
		if (snapshot_tools_)
		{
			draw_snapshot_tools(view, status, session);
			ImGui::PopID(); ImGui::PopID(); ImGui::PopID(); ImGui::PopID();
			return;
		}
		if (value_tools_)
		{
			draw_value_tools(view, status, session);
			ImGui::PopID(); ImGui::PopID(); ImGui::PopID(); ImGui::PopID();
			return;
		}
		uint16_t hex = 0;
		ImGui::TextUnformatted("Address"); ImGui::SameLine();
		const bool enter_addr = debug_imgui::hex_input("##address", address_, 96, enabled);
		ImGui::SameLine();
		const bool valid_addr = parse(address_, 4, hex);
		if ((debug_imgui::button("Go", enabled && valid_addr) || enter_addr) && enabled && valid_addr) navigate(hex, session);
		ImGui::SameLine();
		if (debug_imgui::button("Prev", enabled && !navigation_pending_ && debug.base)) navigate(uint16_t(debug.base - 256), session);
		ImGui::SameLine();
		if (debug_imgui::button("Next", enabled && !navigation_pending_ && debug.base < 0xFF00)) navigate(uint16_t(debug.base + 256), session);
		ImGui::SameLine();
		if (debug_imgui::button("Go to PC", enabled && !navigation_pending_)) navigate(debug.pc, session, memory_debug_mapped_bank);
		if (enabled) { ImGui::SameLine(); debug_imgui::text(green_, "PC $%04X", unsigned(debug.pc)); }
		ImGui::TextUnformatted("Bank"); ImGui::SameLine();
		const bool bank_enabled = enabled && !navigation_pending_ && debug.banks.count;
		const bool enter_bank = debug_imgui::hex_input("##bank", bank_, 96, bank_enabled);
		ImGui::SameLine();
		const bool valid_bank = parse(bank_, 3, hex) && debug.banks.contains(hex);
		if ((debug_imgui::button("Select", bank_enabled && valid_bank) || enter_bank) && bank_enabled && valid_bank) select_bank(view, session);
		ImGui::SameLine();
		if (debug_imgui::button("-", bank_enabled && !navigation_pending_ && adjacent_bank_number(view, -1) != memory_debug_mapped_bank)) adjacent_bank(view, session, -1);
		ImGui::SameLine();
		if (debug_imgui::button("+", bank_enabled && !navigation_pending_ && adjacent_bank_number(view, 1) != memory_debug_mapped_bank)) adjacent_bank(view, session, 1);
		ImGui::SameLine();
		if (debug_imgui::button("Mapped", enabled && !navigation_pending_ && debug.bank != memory_debug_mapped_bank)) navigate(selected_, session, memory_debug_mapped_bank);
		if (enabled && debug.banks.count)
		{
			ImGui::Text("%s | banks $%03X-$%03X", bank_region(debug.base), unsigned(debug.banks.first),
				unsigned(debug.banks.first + debug.banks.count - 1));
			ImGui::SameLine();
			if (debug.banks.mapped == memory_debug_mapped_bank) ImGui::TextUnformatted("CPU bank ---");
			else ImGui::Text("CPU bank $%03X", unsigned(debug.banks.mapped));
			ImGui::SameLine();
			ImGui::TextUnformatted(debug.bank == memory_debug_mapped_bank ? "Mapped" : "Physical");
		}
		const bool grid_enabled = enabled && !navigation_pending_;
		const auto grid_start = ImGui::GetCursorScreenPos();
		const float grid_width = ImGui::GetContentRegionAvail().x;
		if (ImGui::BeginTable("hex dump", 18, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH))
		{
			ImGui::TableSetupColumn("ADDR", ImGuiTableColumnFlags_WidthFixed, 40);
			for (unsigned col = 0; col < 16; ++col)
			{
				char title[4]; std::snprintf(title, sizeof(title), "%02X", col);
				ImGui::TableSetupColumn(title, ImGuiTableColumnFlags_WidthStretch);
			}
			ImGui::TableSetupColumn("ASCII", ImGuiTableColumnFlags_WidthFixed, 16 * ImGui::CalcTextSize("M").x + 4);
			ImGui::TableHeadersRow();
			if (grid_enabled)
				for (unsigned row = 0; row < 16; ++row)
				{
					ImGui::PushID(int(row));
					ImGui::TableNextRow(); ImGui::TableSetColumnIndex(0);
					ImGui::Text("%04X", unsigned(debug.base + row * 16));
					for (unsigned col = 0; col < 16; ++col)
					{
						const unsigned i = row * 16 + col;
						const auto address = uint16_t(debug.base + i);
						const bool pc = address == debug.pc && (debug.bank == memory_debug_mapped_bank || debug.bank == debug.banks.mapped);
						const auto permission = debug.permissions[i];
						const auto color = pc ? green_ : permission == memory_debug_snapshot::writable ? white_ : muted_;
						const auto flags = watch_flags(view, address);
						ImGui::TableSetColumnIndex(int(col + 1)); ImGui::PushID(int(col));
						if (flags) ImGui::TableSetBgColor(ImGuiTableBgTarget_CellBg,
							flags == (memory_watch_read | memory_watch_write) ? IM_COL32(105,50,115,255) :
							flags & memory_watch_read ? IM_COL32(30,83,100,255) : IM_COL32(115,45,45,255));
						char label[4];
						if (permission == memory_debug_snapshot::unavailable) std::strcpy(label, "??");
						else std::snprintf(label, sizeof(label), "%02X", unsigned(debug.bytes[i]));
						if (debug_imgui::selectable(label, color, selected_ == address, !status.busy))
						{ selected_ = address; reset_fields(view); }
						ImGui::PopID();
					}
					ImGui::TableSetColumnIndex(17);
					ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, 0));
					const float cell = ImGui::CalcTextSize("M").x;
					for (unsigned col = 0; col < 16; ++col)
					{
						if (col) ImGui::SameLine(0, 0);
						const unsigned i = row * 16 + col;
						const auto address = uint16_t(debug.base + i);
						const unsigned byte = debug.bytes[i];
						const char c = debug.permissions[i] == memory_debug_snapshot::unavailable ? '?' : byte >= 32 && byte < 127 ? char(byte) : '.';
						char label[]{c, '\0'};
						ImGui::PushID(int(col + 16));
						const bool pc = address == debug.pc && (debug.bank == memory_debug_mapped_bank || debug.bank == debug.banks.mapped);
						const auto color = pc ? green_ : debug.permissions[i] == memory_debug_snapshot::writable ? white_ : muted_;
						if (debug_imgui::selectable(label, color, selected_ == address, !status.busy, 0, ImVec2(cell, 0)))
						{ selected_ = address; reset_fields(view); }
						ImGui::PopID();
					}
					ImGui::PopStyleVar(); ImGui::PopID();
				}
			ImGui::EndTable();
		}
		const float scroll = debug_imgui::wheel_over(grid_start, ImVec2(grid_start.x + grid_width, ImGui::GetCursorScreenPos().y));
		if (grid_enabled && !navigation_pending_ && !status.busy)
		{
			if (scroll > 0 && debug.base) navigate(uint16_t(debug.base - 256), session);
			else if (scroll < 0 && debug.base < 0xFF00) navigate(uint16_t(debug.base + 256), session);
		}
		ImGui::Separator();
		ImGui::PushID(int(selected_));
		if (grid_enabled)
		{
			const auto p = debug.permissions[selected_ & 0xFF];
			ImGui::Text("$%04X | %s", unsigned(selected_), p == memory_debug_snapshot::writable ? "RAM" : p == memory_debug_snapshot::read_only ? "Read-only" : "Unavailable");
			ImGui::SameLine();
		}
		const bool edit = grid_enabled && !navigation_pending_ && !status.busy && writable(view);
		ImGui::TextUnformatted("Value"); ImGui::SameLine();
		const bool enter_val = debug_imgui::hex_input("##value", value_, 80, edit);
		ImGui::SameLine();
		if ((debug_imgui::button("Apply", edit && parse(value_, 2, hex)) || enter_val) && edit) apply(view, status, session);
		ImGui::SameLine(); ImGui::TextDisabled("RAM edits clear rewind");
		const auto flags = grid_enabled ? watch_flags(view, selected_) : 0;
		const bool watch_enabled = grid_enabled && !navigation_pending_ && !status.busy && watch_room(view);
		bool read = (flags & memory_watch_read) != 0, write = (flags & memory_watch_write) != 0;
		ImGui::BeginDisabled(!watch_enabled);
		if (ImGui::Checkbox("Read BP", &read)) watch(view, status, session, memory_watch_read);
		ImGui::SameLine();
		if (ImGui::Checkbox("Write BP", &write) && !status.busy) watch(view, status, session, memory_watch_write);
		ImGui::EndDisabled();
		ImGui::SameLine();
		if (debug_imgui::button("Clear all", grid_enabled && !navigation_pending_ && !status.busy && debug.watchpoint_count)) watch(view, status, session, 0);
		ImGui::SameLine();
		if (grid_enabled && debug.bank != memory_debug_mapped_bank)
			ImGui::Text("%u/64 | Bank $%03X", debug.watchpoint_count, unsigned(debug.bank));
		else ImGui::Text("%u/64 | All banks", debug.watchpoint_count);
		ImGui::PopID();
		if (grid_enabled && debug.watch_hit)
		{
			const auto& hit = *debug.watch_hit;
			const char* access = hit.access == memory_watch_read ? "Read" : "Write";
			if (hit.mapped_bank == memory_debug_mapped_bank)
				debug_imgui::text(amber_, "%s $%04X = $%02X | dispatch PC $%04X", access, unsigned(hit.address), unsigned(hit.value), unsigned(hit.dispatch_pc));
			else debug_imgui::text(amber_, "%s $%04X = $%02X | bank $%03X | dispatch PC $%04X", access, unsigned(hit.address), unsigned(hit.value), unsigned(hit.mapped_bank), unsigned(hit.dispatch_pc));
		}
		ImGui::TextUnformatted("White: RAM   Gray: protected   Green: PC");
		ImGui::SameLine(); debug_imgui::text(cyan_, "Cyan: R");
		ImGui::SameLine(); debug_imgui::text(red_, "Red: W");
		ImGui::SameLine(); debug_imgui::text({210,120,230,255}, "Purple: R/W");
		ImGui::Separator();
		ImGui::Text("Watchpoints (%u/64)", debug.watchpoint_count);
		const unsigned pages = (std::max)(1u, (unsigned(debug.watchpoint_count) + 5) / 6);
		watch_page_ = (std::min)(watch_page_, pages - 1);
		ImGui::SameLine();
		if (debug_imgui::button("Prev##watch", watch_page_ > 0)) --watch_page_;
		ImGui::SameLine(); ImGui::Text("%u/%u", watch_page_ + 1, pages);
		ImGui::SameLine();
		if (debug_imgui::button("Next##watch", watch_page_ + 1 < pages)) ++watch_page_;
		for (unsigned i = watch_page_ * 6; i < debug.watchpoint_count && i < (watch_page_ + 1) * 6; ++i)
		{
			const auto& w = debug.watchpoints[i];
			ImGui::PushID(int(w.address)); ImGui::PushID(int(w.bank));
			const char* access = w.access == (memory_watch_read | memory_watch_write) ? "R/W" : w.access == memory_watch_read ? "R" : "W";
			if (w.bank == memory_debug_mapped_bank) ImGui::Text("all:%04X %s", unsigned(w.address), access);
			else ImGui::Text("%03X:%04X %s", unsigned(w.bank), unsigned(w.address), access);
			const auto list_action = [&](frontend_action action) {
				frontend_command command{action};
				command.address = w.address;
				command.debug_bank = w.bank;
				command.memory_revision = debug.revision;
				if (session.submit(std::move(command)))
				{
					status.busy = true;
					if (action == frontend_action::memory_watch_goto)
					{
						selected_ = w.address;
						pending_bank_ = w.bank;
						navigation_pending_ = true;
						if ((w.address & 0xFF00) == debug.base && w.bank == debug.bank)
						{ navigation_pending_ = false; reset_fields(view); }
					}
				}
			};
			const bool ready = grid_enabled && !navigation_pending_ && !status.busy;
			ImGui::SameLine();
			if (debug_imgui::button("Go", ready)) list_action(frontend_action::memory_watch_goto);
			ImGui::SameLine();
			if (debug_imgui::button("Remove", ready && !status.busy)) list_action(frontend_action::memory_watch_remove);
			if (status.symbols && w.bank != memory_debug_mapped_bank)
			{
				const auto label = status.symbols->label(w.address, w.bank);
				if (!label.empty()) { ImGui::SameLine(); debug_imgui::text(cyan_, "%.*s", int(label.size()), label.data()); }
			}
			ImGui::PopID(); ImGui::PopID();
		}
		ImGui::PopID(); ImGui::PopID(); ImGui::PopID(); ImGui::PopID();
	}

	void draw(const view_state& view)
	{
		gfx_clear(context_, {16, 16, 16, 255});
		const bool enabled = view.ready && !navigation_pending_;
		text(12, 10, view.reason ? muted_ : green_, view.reason ? view.reason :
			navigation_pending_ ? "Updating page..." : view.debug.bank == memory_debug_mapped_bank ?
			"Paused | currently mapped CPU memory" : "Paused | physical bank memory");
		if (enabled && view.debug.banks.count)
			text(390, 10, muted_, "Banks $%03X-$%03X", unsigned(view.debug.banks.first),
				unsigned(view.debug.banks.first + view.debug.banks.count - 1));
		text(12, 35, muted_, "Address");
		draw_field(address_box, field::address, enabled ? address_ : std::string{}, enabled);
		uint16_t hex;
		button(go_button, "Go", enabled && parse(address_, 4, hex));
		button(prev_button, "Prev", enabled && view.debug.base);
		button(next_button, "Next", enabled && view.debug.base < 0xFF00);
		button(pc_button, "Go to PC", enabled);
		if (enabled) text(470, 35, green_, "PC $%04X", unsigned(view.debug.pc));
		text(12, 63, muted_, "Bank");
		const bool bank_enabled = enabled && view.debug.banks.count;
		draw_field(bank_box, field::bank, bank_enabled ? bank_ : std::string{}, bank_enabled);
		button(bank_select_button, "Select", bank_enabled && parse(bank_, 3, hex) && view.debug.banks.contains(hex));
		button(bank_prev_button, "-", bank_enabled && adjacent_bank_number(view, -1) != memory_debug_mapped_bank);
		button(bank_next_button, "+", bank_enabled && adjacent_bank_number(view, 1) != memory_debug_mapped_bank);
		button(mapped_button, "Mapped", enabled && view.debug.bank != memory_debug_mapped_bank);
		if (enabled && view.debug.banks.count)
		{
			const char* mode = view.debug.bank == memory_debug_mapped_bank ? "Mapped" : "Physical";
			if (view.debug.banks.mapped == memory_debug_mapped_bank)
				text(378, 63, muted_, "%s CPU:--- %s", bank_region(view.debug.base), mode);
			else
				text(378, 63, muted_, "%s CPU:%03X %s", bank_region(view.debug.base), unsigned(view.debug.banks.mapped), mode);
		}
		text(12, 87, muted_, "ADDR");
		for (unsigned col = 0; col < 16; ++col) text(hex_x + col * hex_stride + 2, 87, muted_, "%02X", col);
		text(ascii_x, 87, muted_, "ASCII");
		if (enabled)
		{
			for (unsigned row = 0; row < 16; ++row)
			{
				const float y = grid_y + row * row_height;
				if (row & 1) fill({8, y, width - 16.f, row_height}, {25, 25, 30, 255});
				text(12, y + 3, muted_, "%04X", unsigned(view.debug.base + row * 16));
				for (unsigned col = 0; col < 16; ++col)
				{
					const unsigned i = row * 16 + col;
					const auto permission = view.debug.permissions[i];
					const unsigned byte = view.debug.bytes[i];
					const float x = hex_x + col * hex_stride;
					if (selected_ == view.debug.base + i)
					{
						fill({x, y, hex_stride, row_height}, {51, 102, 160, 255});
						fill({ascii_x + col * 8, y, 8, row_height}, {51, 102, 160, 255});
					}
					const uint8_t flags = watch_flags(view, uint16_t(view.debug.base + i));
					if (flags & memory_watch_read) fill({x + 2, y + row_height - 2, 8, 2}, cyan_);
					if (flags & memory_watch_write) fill({x + 10, y + row_height - 2, 8, 2}, red_);
					const bool pc = view.debug.pc == view.debug.base + i &&
						(view.debug.bank == memory_debug_mapped_bank || view.debug.bank == view.debug.banks.mapped);
					const auto color = pc ? green_ : permission == memory_debug_snapshot::writable ? white_ : muted_;
					if (permission == memory_debug_snapshot::unavailable) text(x + 2, y + 3, muted_, "??");
					else text(x + 2, y + 3, color, "%02X", byte);
					text(ascii_x + col * 8, y + 3, color, "%c",
						permission == memory_debug_snapshot::unavailable ? '?' : byte >= 32 && byte < 127 ? int(byte) : '.');
				}
			}
		}
		const bool edit = enabled && writable(view);
		if (enabled)
		{
			const auto permission = view.debug.permissions[selected_ & 0xFF];
			text(12, 359, permission == memory_debug_snapshot::writable ? green_ : muted_, "$%04X  %s",
				unsigned(selected_), permission == memory_debug_snapshot::writable ? "RAM" :
				permission == memory_debug_snapshot::read_only ? "Read-only" : "Unavailable");
		}
		text(155, 359, muted_, "Value");
		draw_field(value_box, field::value, enabled ? value_ : std::string{}, edit);
		button(apply_button, "Apply", edit && parse(value_, 2, hex));
		text(350, 359, muted_, "RAM edits clear rewind");
		text(12, 387, muted_, "Watch");
		const auto flags = enabled ? watch_flags(view, selected_) : 0;
		const bool watch_enabled = enabled && watch_room(view);
		button(read_watch_button, "Read BP", watch_enabled, (flags & memory_watch_read) != 0);
		button(write_watch_button, "Write BP", watch_enabled, (flags & memory_watch_write) != 0);
		button(clear_watch_button, "Clear all", enabled && view.debug.watchpoint_count);
		if (enabled && view.debug.bank != memory_debug_mapped_bank)
			text(376, 387, muted_, "%u/64 Bank $%03X", view.debug.watchpoint_count, unsigned(view.debug.bank));
		else text(376, 387, muted_, "%u/64 All banks", view.debug.watchpoint_count);
		if (enabled && view.debug.watch_hit)
		{
			const auto& hit = *view.debug.watch_hit;
			const char* access = hit.access == memory_watch_read ? "Read" : "Write";
			if (hit.mapped_bank == memory_debug_mapped_bank)
				text(12, 409, amber_, "%s $%04X = $%02X | dispatch PC $%04X", access,
					unsigned(hit.address), unsigned(hit.value), unsigned(hit.dispatch_pc));
			else
				text(12, 409, amber_, "%s $%04X = $%02X | bank $%03X | dispatch PC $%04X", access,
					unsigned(hit.address), unsigned(hit.value), unsigned(hit.mapped_bank), unsigned(hit.dispatch_pc));
		}
		else text(12, 409, muted_, "Select an address and toggle Read BP / Write BP while paused.");
		text(12, 423, muted_, "White: RAM  Gray: protected  Green: PC");
		text(324, 423, cyan_, "Cyan: R");
		text(412, 423, red_, "Red: W");
		gfx_update(context_);
	}

	gfx_context* context_ = nullptr;
	bool presenting_ = false, closing_ = false, dirty_ = true, navigation_pending_ = false;
	field editing_ = field::none;
	bool select_all_ = false;
	size_t caret_ = 0;
	unsigned watch_page_ = 0, named_page_ = 0, search_page_ = 0;
	bool value_tools_ = false, snapshot_tools_ = false, capture_whole_ = false;
	std::string capture_first_ = "0000", capture_last_ = "00FF", memory_export_message_;
	std::array<std::shared_ptr<const debugger_memory_capture>, 2> compared_;
	debugger_memory_comparison comparison_;
	unsigned report_page_ = 0;
	std::future<debugger_memory_export> memory_export_;
	char watch_name_[49]{};
	std::string search_value_ = "00", search_jump_ = "C000";
	uint16_t selected_ = 0, pending_bank_ = memory_debug_mapped_bank;
	uint64_t last_watch_hit_ = 0;
	std::string address_, value_, bank_;
	view_state last_view_{};
	static constexpr SDL_Color white_{230, 230, 230, 255}, muted_{152, 152, 160, 255}, green_{140, 230, 160, 255},
		cyan_{112, 220, 245, 255}, red_{255, 112, 112, 255}, amber_{255, 195, 106, 255};
};
