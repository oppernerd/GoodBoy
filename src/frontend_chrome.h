#pragma once

// Host UI state only. The GUI supplies logical viewport coordinates and
// ImGui's monotonic clock; emulated time and guest input are untouched.
class frontend_chrome
{
public:
	struct visibility { bool menu, status; };
	static constexpr float reveal_margin = 12.0f;
	static constexpr double hide_delay = 0.45;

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

		// An absent/outside pointer (including ImGui's invalid position)
		// doesn't count as an edge hover.
		const bool inside = x >= 0 && x < width && y >= 0 && y < height;
		if (menu_open || (inside && y < menu_height + reveal_margin))
			menu_until = now + hide_delay;
		if (inside && height - y <= status_height + reveal_margin)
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
