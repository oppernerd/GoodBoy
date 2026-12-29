#pragma once
#include "frontend_session.h"
#include "gfx.h"
#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>

// Independent native SDL window. Only copied pages are used for rendering
// and hit testing; even byte edits are requests to the emulator worker.
class frontend_memory_debug_window
{
public:
	static constexpr int width = 576, height = 398;
	static constexpr int window_width = width * 3 / 2, window_height = height * 3 / 2;

	bool visible() const { return context_ && !closing_; }
	bool owns(SDL_WindowID id) const { return context_ && id && SDL_GetWindowID(context_->window) == id; }

	bool set_visible(bool show, frontend_session& session)
	{
		if (show == visible()) return true;
		if (show)
		{
			if (context_) return false;
			auto* context = gfx_init(window_width, window_height, "GoodBoy - Memory viewer", 1, 1, true, true);
			if (!context) return false;
			if (!SDL_SetRenderLogicalPresentation(context->renderer, width, height, SDL_LOGICAL_PRESENTATION_LETTERBOX))
			{
				gfx_destroy(context);
				return false;
			}
			context_ = context;
			selected_ = 0;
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
			if (!SDL_RenderCoordinatesFromWindow(context_->renderer, event.button.x, event.button.y, &x, &y)) return;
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
		else if (!status.paused || !status.manual_paused) view.reason = "Pause emulation to inspect or edit memory.";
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

	void start_editing(field next)
	{
		if (editing_ == field::none && !SDL_StartTextInput(context_->window)) return;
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
		SDL_StopTextInput(context_->window);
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
	static bool inside(const SDL_FRect& r, float x, float y)
	{
		return x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h;
	}

	void fill(const SDL_FRect& rect, SDL_Color color)
	{
		SDL_SetRenderDrawColor(context_->renderer, color.r, color.g, color.b, color.a);
		SDL_RenderFillRect(context_->renderer, &rect);
	}
	template<typename... Args>
	void text(float x, float y, SDL_Color color, const char* format, Args... args)
	{
		SDL_SetRenderDrawColor(context_->renderer, color.r, color.g, color.b, color.a);
		if constexpr (sizeof...(Args) == 0)
			SDL_RenderDebugTextFormat(context_->renderer, x, y, "%s", format);
		else
			SDL_RenderDebugTextFormat(context_->renderer, x, y, format, args...);
	}
	void button(const SDL_FRect& rect, const char* label, bool enabled)
	{
		fill(rect, enabled ? SDL_Color{51, 102, 160, 255} : SDL_Color{44, 44, 48, 255});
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
		text(12, 383, muted_, "White: RAM   Gray: read-only / unknown   Green: PC");
		gfx_update(context_);
	}

	gfx_context* context_ = nullptr;
	bool presenting_ = false, closing_ = false, dirty_ = true, navigation_pending_ = false;
	field editing_ = field::none;
	bool select_all_ = false;
	size_t caret_ = 0;
	uint16_t selected_ = 0, pending_bank_ = memory_debug_mapped_bank;
	std::string address_, value_, bank_;
	view_state last_view_{};
	static constexpr SDL_Color white_{230, 230, 230, 255}, muted_{152, 152, 160, 255}, green_{140, 230, 160, 255};
};
