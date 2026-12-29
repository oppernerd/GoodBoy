#pragma once

#include "frontend_session.h"
#include "gfx.h"
#include "frontend_debug_imgui.h"
#include <algorithm>
#include <array>
#include <cstring>
#include <vector>

// Native SDL window like the other diagnostic tools. No guest reads,
// renderer access from the worker, or additional ImGui contexts.
class frontend_printer_window
{
public:
	bool visible() const { return context_ && !closing_; }
	bool owns(SDL_WindowID id) const { return context_ && id && gfx_window_id(context_) == id; }

	bool set_visible(bool show)
	{
		if (show == visible()) return true;
		if (show)
		{
			if (context_) return false;
			auto* ctx = gfx_init_viewer(width, height, "GoodBoy - Game Boy Printer",
				gb_printer_page::width, view_rows);
			if (!ctx) return false;
			if (!gfx_set_logical_presentation(ctx, width, height))
			{
				gfx_destroy(ctx);
				return false;
			}
			context_ = ctx;
			dirty_ = true;
		}
		else
		{
			closing_ = true;
			if (!presenting_) finish_close();
		}
		return true;
	}

	void present(const frontend_status& status, bool exporting)
	{
		if (!visible() || presenting_) return;
#ifdef GOODBOY_EXPERIMENTAL_SDL_GPU
		if (gfx_is_gpu_viewer(context_)) return;
#endif
		presenting_ = true;
		const bool correcting = gfx_enforce_fixed_size(context_);
		sync(status);
		const bool available = frontend_can_clear_printer(status);
		if (!closing_ && (dirty_ || correcting || connected_ != status.printer_connected ||
			device_status_ != status.printer_status || exporting_ != exporting || available_ != available))
		{
			connected_ = status.printer_connected;
			device_status_ = status.printer_status;
			exporting_ = exporting;
			available_ = available;
			dirty_ = false;
			draw();
		}
		presenting_ = false;
		finish_close();
	}

#ifdef GOODBOY_EXPERIMENTAL_SDL_GPU
	void prepare_imgui(frontend_status& status, bool exporting, bool controls_allowed, frontend_session& session,
		std::function<void(std::shared_ptr<const gb_printer_page>)> save)
	{
		if (!visible() || !gfx_is_gpu_viewer(context_)) return;
		gfx_set_gpu_viewer_draw(context_, [this, &status, exporting, controls_allowed, &session, save = std::move(save)] {
			sync(status);
			const auto enabled = controls_allowed;
			ImGui::TextUnformatted(!status.printer_connected ? "Printer disconnected" :
				(status.printer_status & 2) ? "Printer: printing..." : "Printer connected");
			if (debug_imgui::button("Prev", enabled && page_ > 0)) { --page_; scroll_ = 0; dirty_ = true; }
			ImGui::SameLine();
			if (debug_imgui::button("Next", enabled && paper_ && page_ + 1 < paper_->size())) { ++page_; scroll_ = 0; dirty_ = true; }
			const auto page = current();
			ImGui::SameLine();
			if (debug_imgui::button(exporting ? "Saving..." : "Save PNG", enabled && page && !exporting)) save(page);
			ImGui::SameLine();
			if (debug_imgui::button("Clear", enabled && page && frontend_can_clear_printer(status)) && session.submit({frontend_action::printer_clear, {}})) status.busy = true;
			if (!page) { ImGui::TextDisabled("No completed print yet."); return; }
			ImGui::Text("Paper %u/%u   160 x %u", unsigned(page_ + 1), unsigned(paper_->size()), page->height());
			if (max_scroll())
			{
				int scroll = int(scroll_);
				ImGui::BeginDisabled(!enabled);
				ImGui::SetNextItemWidth(-1);
				if (ImGui::SliderInt("##paper scroll", &scroll, 0, int(max_scroll()), "Row %d", ImGuiSliderFlags_NoInput))
				{ scroll_ = unsigned(scroll); dirty_ = true; }
				ImGui::EndDisabled();
			}
			const unsigned rows = (std::min)(view_rows, page->height() - scroll_);
			if (rows && dirty_) { image_ready_ = upload(*page, rows); dirty_ = !image_ready_; }
			if (rows && image_ready_)
			{
				const float room = ImGui::GetContentRegionAvail().x;
				const float w = (std::min)(320.f, room);
				ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (room - w) * .5f);
				gfx_draw_gpu_image(context_, {0, 0, float(gb_printer_page::width), float(rows)}, w, rows * w / 160.f);
				if (enabled && max_scroll() && ImGui::IsItemHovered())
				{
					const float wheel = ImGui::GetIO().MouseWheel;
					const auto old = scroll_;
					if (wheel > 0) scroll_ = scroll_ >= 24 ? scroll_ - 24 : 0;
					else if (wheel < 0) scroll_ = (std::min)(scroll_ + 24, max_scroll());
					dirty_ |= old != scroll_;
				}
			}
		});
	}
#endif

	// Return a completed sheet only for an export click. It is safe to
	// hold this immutable image while a later print/clear is published.
	std::shared_ptr<const gb_printer_page> event(const SDL_Event& event, frontend_status& status,
		bool exporting, frontend_session& session)
	{
		if (!visible()) return {};
		sync(status);
		if (event.type >= SDL_EVENT_WINDOW_FIRST && event.type <= SDL_EVENT_WINDOW_LAST)
			dirty_ = true;
		else if (event.type == SDL_EVENT_MOUSE_WHEEL)
		{
			float scroll = event.wheel.y;
			if (event.wheel.direction == SDL_MOUSEWHEEL_FLIPPED) scroll = -scroll;
			if (scroll > 0) scroll_ = scroll_ >= 24 ? scroll_ - 24 : 0;
			else if (scroll < 0) scroll_ = (std::min)(scroll_ + 24, max_scroll());
			dirty_ = true;
		}
		else if (event.type == SDL_EVENT_MOUSE_BUTTON_DOWN && event.button.button == SDL_BUTTON_LEFT)
		{
			float x, y;
			if (!gfx_viewer_coordinates(context_, event.button.x, event.button.y, &x, &y))
				return {};
			if (inside(prev_button, x, y) && page_)
			{
				--page_; scroll_ = 0; dirty_ = true;
			}
			else if (inside(next_button, x, y) && paper_ && page_ + 1 < paper_->size())
			{
				++page_; scroll_ = 0; dirty_ = true;
			}
			else if (inside(save_button, x, y) && !exporting) return current();
			else if (inside(clear_button, x, y) && current() && frontend_can_clear_printer(status) &&
				session.submit({frontend_action::printer_clear, {}}))
			{
				status.busy = true;
				dirty_ = true;
			}
		}
		return {};
	}

private:
	static constexpr int width = 384, height = 552;
	static constexpr unsigned view_rows = 224;
	static constexpr SDL_FRect prev_button{12, 28, 72, 22}, next_button{92, 28, 72, 22},
		save_button{172, 28, 108, 22}, clear_button{288, 28, 84, 22};
	gfx_context* context_ = nullptr;
	bool closing_ = false, presenting_ = false, dirty_ = true;
	bool connected_ = false, exporting_ = false, available_ = false;
#ifdef GOODBOY_EXPERIMENTAL_SDL_GPU
	bool image_ready_ = false;
#endif
	uint8_t device_status_ = 0;
	std::shared_ptr<const gb_printer_paper> paper_;
	size_t page_ = 0;
	unsigned scroll_ = 0;

	void finish_close()
	{
		if (!closing_) return;
		gfx_destroy(context_);
		context_ = nullptr;
		closing_ = false;
	}
	std::shared_ptr<const gb_printer_page> current() const
	{
		return paper_ && page_ < paper_->size() ? (*paper_)[page_] : nullptr;
	}
	unsigned max_scroll() const
	{
		const auto page = current();
		return page && page->height() > view_rows ? page->height() - view_rows : 0;
	}
	void sync(const frontend_status& status)
	{
		if (paper_ == status.printer_paper) return;
		const bool following = !paper_ || paper_->empty() || page_ + 1 == paper_->size();
		const bool at_tail = scroll_ == max_scroll();
		const auto old = current();
		paper_ = status.printer_paper;
		if (!paper_ || paper_->empty()) { page_ = 0; scroll_ = 0; }
		else if (following)
		{
			page_ = paper_->size() - 1;
			scroll_ = old && at_tail ? max_scroll() : (std::min)(scroll_, max_scroll());
		}
		else
		{
			const auto found = std::find(paper_->begin(), paper_->end(), old);
			page_ = found != paper_->end() ? size_t(found - paper_->begin()) : 0;
			scroll_ = (std::min)(scroll_, max_scroll());
		}
		dirty_ = true;
	}
	static bool inside(const SDL_FRect& r, float x, float y)
	{
		return x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h;
	}
	void fill(const SDL_FRect& r, SDL_Color c)
	{
		gfx_fill_rect(context_, r, c);
	}
	template<typename... Args>
	void text(float x, float y, const char* format, Args... args)
	{
		gfx_text_format(context_, x, y, {224,224,228,255}, format, args...);
	}
	void button(const SDL_FRect& r, const char* label, bool enabled)
	{
		fill(r, enabled ? SDL_Color{51, 102, 160, 255} : SDL_Color{44, 44, 48, 255});
		text(r.x + (r.w - std::strlen(label) * 8.f) / 2, r.y + 7, label);
	}
	bool upload(const gb_printer_page& page, unsigned rows)
	{
#ifdef GOODBOY_EXPERIMENTAL_SDL_GPU
		if (gfx_is_gpu_viewer(context_))
		{
			std::vector<uint8_t> rgba(size_t(gb_printer_page::width) * rows * 4);
			for (size_t i = 0; i < rgba.size() / 4; ++i)
			{
				const uint8_t shade = page.pixels[size_t(scroll_) * gb_printer_page::width + i];
				rgba[i*4] = rgba[i*4+1] = rgba[i*4+2] = shade;
				rgba[i*4+3] = 255;
			}
			return gfx_upload_gpu_viewer(context_, rgba.data(), gb_printer_page::width, rows);
		}
#endif
		void* pixels = nullptr;
		int pitch = 0;
		const SDL_Rect region{0, 0, int(gb_printer_page::width), int(rows)};
		const auto* details = SDL_GetPixelFormatDetails(context_->texture->format);
		if (!details || !SDL_LockTexture(context_->texture, &region, &pixels, &pitch)) return false;
		if (!pixels || pitch < int(gb_printer_page::width * 4))
		{
			SDL_UnlockTexture(context_->texture);
			return false;
		}
		std::array<uint32_t, 256> colors{};
		for (unsigned i = 0; i < colors.size(); ++i)
			colors[i] = SDL_MapRGBA(details, nullptr, uint8_t(i), uint8_t(i), uint8_t(i), 255);
		for (unsigned y = 0; y < rows; ++y)
		{
			auto* dst = static_cast<uint8_t*>(pixels) + size_t(y) * pitch;
			for (unsigned x = 0; x < gb_printer_page::width; ++x)
			{
				const auto pixel = colors[page.pixels[size_t(y + scroll_) * gb_printer_page::width + x]];
				std::memcpy(dst + x * 4, &pixel, 4);
			}
		}
		SDL_UnlockTexture(context_->texture);
		return true;
	}
	void draw()
	{
		gfx_clear(context_, {18,19,22,255});
		const auto page = current();
		text(12, 10, "%s", !connected_ ? "Printer disconnected" :
			(device_status_ & 2) ? "Printer: printing..." : "Printer connected");
		button(prev_button, "Prev", page_ > 0);
		button(next_button, "Next", paper_ && page_ + 1 < paper_->size());
		button(save_button, exporting_ ? "Saving..." : "Save PNG", page && !exporting_);
		button(clear_button, "Clear", page && available_);
		if (page)
		{
			text(12, 59, "Paper %u/%u   160 x %u", unsigned(page_ + 1), unsigned(paper_->size()), page->height());
			const unsigned rows = (std::min)(view_rows, page->height() - scroll_);
			if (rows && upload(*page, rows))
			{
				const SDL_FRect src{0, 0, float(gb_printer_page::width), float(rows)};
				const SDL_FRect dst{32, 76, 320, float(rows * 2)};
				SDL_RenderTexture(context_->renderer, context_->texture, &src, &dst);
			}
			if (max_scroll()) text(12, 536, "Rows %u-%u/%u  (mouse wheel)", scroll_ + 1, scroll_ + rows, page->height());
		}
		else text(56, 240, "No completed print yet.");
		gfx_update(context_);
	}
};
