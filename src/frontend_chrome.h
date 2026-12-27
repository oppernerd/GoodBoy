#pragma once

// Host UI state only. The GUI supplies logical viewport coordinates and
// ImGui's monotonic clock; emulated time and guest input are untouched.
class frontend_chrome
{
public:
	struct visibility { bool menu, status; };
	struct pointer_regions { bool inside, menu, status; };
	static constexpr float reveal_margin = 12.0f;
	static constexpr double hide_delay = 0.45;

	// An absent/outside pointer (including ImGui's invalid position)
	// doesn't count as an edge hover.
	static constexpr pointer_regions hit_test(float x, float y, float width, float height,
		float menu_height, float status_height)
	{
		const bool inside = x >= 0 && x < width && y >= 0 && y < height;
		return {inside, inside && y < menu_height + reveal_margin,
			inside && height - y <= status_height + reveal_margin};
	}

	visibility update(double now, bool auto_hide, bool keep_both, bool menu_open,
		float x, float y, float width, float height, float menu_height, float status_height)
	{
		// Independent deadlines mean hovering near one edge doesn't reveal
		// the opposite bar. An open dropdown also keeps the menu bar alive.
		if (!initialized || !auto_hide || keep_both)
		{
			menu_until = status_until = now + hide_delay;
			initialized = true;
		}
		if (!auto_hide || keep_both) return {true, true};

		const auto pointer = hit_test(x, y, width, height, menu_height, status_height);
		if (menu_open || pointer.menu)
			menu_until = now + hide_delay;
		if (pointer.status)
			status_until = now + hide_delay;
		return {menu_open || now < menu_until, now < status_until};
	}

	// While a ROM is loaded, revealing either bar is an overlay, not a
	// resize. Pausing, opening a popup and hovering do not move the LCD.
	static constexpr bool overlay(bool auto_hide, bool loaded) { return auto_hide && loaded; }

private:
	bool initialized = false;
	double menu_until = 0, status_until = 0;
};


// Auto-hiding the pointer is independent of bar visibility, but uses the
// same delay. Leaving the edge/menu starts both timers at once.
class frontend_cursor
{
public:
	bool should_hide(double now, bool eligible, float x, float y, bool activity)
	{
		// Also compare the sampled position: this handles movement caused
		// by a window-mode/geometry change without a mouse-motion event.
		if (!eligible || !was_eligible || activity || x != last_x || y != last_y)
			hide_at = now + frontend_chrome::hide_delay;
		was_eligible = eligible;
		last_x = x;
		last_y = y;
		return eligible && now >= hide_at;
	}

private:
	bool was_eligible = false;
	float last_x = 0, last_y = 0;
	double hide_at = 0;
};
