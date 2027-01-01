#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <string_view>

// Host presentation only. The guest continues to publish its original
// two-bit DMG shades or RGB555 CGB pixels, independent of these colors.
namespace host_display
{
	struct rgb { uint8_t r, g, b; };
	// Shared by the texture upload and native-resolution screenshot.
	inline constexpr rgb rgb555(uint16_t color)
	{
		auto expand = [](uint8_t v) { return uint8_t((v << 3) | (v >> 2)); };
		return {expand(color & 31), expand((color >> 5) & 31), expand((color >> 10) & 31)};
	}
	enum class palette_id { original, classic_green, grayscale, amber, ice, game_boy_light };
	struct dmg_palette
	{
		palette_id id;
		const char* key;
		const char* name;
		std::array<rgb, 4> shades;
		rgb blank;
	};
	inline constexpr dmg_palette palettes[] = {
		{palette_id::original, "original", "Original",
			{{{185,200,90}, {131,145,0}, {74,82,4}, {40,44,4}}}, {223,230,179}},
		{palette_id::classic_green, "classic-green", "Classic green",
			{{{155,188,15}, {139,172,15}, {48,98,48}, {15,56,15}}}, {202,220,110}},
		{palette_id::grayscale, "grayscale", "Grayscale",
			{{{240,240,240}, {170,170,170}, {88,88,88}, {16,16,16}}}, {255,255,255}},
		{palette_id::amber, "amber", "Warm amber",
			{{{255,226,151}, {211,157,72}, {133,82,33}, {49,29,17}}}, {255,243,210}},
		{palette_id::ice, "ice", "Cool blue",
			{{{218,240,249}, {143,190,211}, {68,113,147}, {23,41,66}}}, {242,250,255}},
		{palette_id::game_boy_light, "game-boy-light", "Game Boy Light",
			{{{119,226,194}, {79,167,145}, {41,98,86}, {14,40,37}}}, {139,239,210}}
	};

	inline constexpr const dmg_palette& palette(palette_id id)
	{
		for (const auto& entry : palettes) if (entry.id == id) return entry;
		return palettes[0];
	}

	inline constexpr palette_id palette_from_key(std::string_view key)
	{
		for (const auto& entry : palettes) if (key == entry.key) return entry.id;
		return palette_id::original;
	}

	// Slot previews retain neutral grayscale for monochrome guest pixels.
	// Recolor only explicitly tagged monochrome previews, on the host;
	// RGB555 CGB/SGB pixels (including gray pixels) must not be remapped.
	inline constexpr rgb slot_preview_color(rgb color, bool monochrome, const dmg_palette& selected)
	{
		if (!monochrome || color.r != color.g || color.r != color.b) return color;
		const auto& neutral = palette(palette_id::grayscale);
		if (color.r == neutral.blank.r) return selected.blank;
		for (unsigned i = 0; i < neutral.shades.size(); ++i)
			if (color.r == neutral.shades[i].r) return selected.shades[i];
		return color;
	}

	struct lcd_rect { float x = 0, y = 0, width = 0, height = 0; };

	struct pixel_extent { uint32_t width = 0, height = 0; };

	// A raster image needs whole pixel dimensions even when the SDL
	// destination rectangle has fractional edges. Use physical pixels,
	// not the logical window preset or the entire framebuffer.
	inline pixel_extent lcd_pixel_extent(const lcd_rect& rect, float dpi_x, float dpi_y)
	{
		if (!(dpi_x > 0 && dpi_y > 0)) return {};
		const double width = std::round(double(rect.width) * dpi_x);
		const double height = std::round(double(rect.height) * dpi_y);
		if (!(width >= 1 && height >= 1 && width <= 0x7FFFFFFF && height <= 0x7FFFFFFF)) return {};
		return {uint32_t(width), uint32_t(height)};
	}

	// Fit the native LCD within the content area in physical framebuffer
	// pixels, then convert back to ImGui coordinates. Both enlargement
	// and reduction use the full aspect-preserving area; the texture's
	// nearest-neighbor sampling policy is independent of the scale.
	inline lcd_rect fit_lcd(float width, float height, float menu, float status,
		float dpi_x, float dpi_y, unsigned native_width = 160, unsigned native_height = 144)
	{
		if (!native_width || !native_height) return {};
		if (!(dpi_x > 0 && dpi_y > 0 && std::isfinite(dpi_x) && std::isfinite(dpi_y)) ||
			!std::isfinite(width) || !std::isfinite(height) ||
			!std::isfinite(menu) || !std::isfinite(status)) return {};
		// The framebuffer scale is a ratio of integer output pixels to
		// logical dimensions. Round away floating-point ratio error.
		const double right = std::round(double(width) * dpi_x);
		const double top = std::ceil(double(menu) * dpi_y);
		const double bottom = std::round(double(height) * dpi_y) - std::ceil(double(status) * dpi_y);
		const double available = bottom - top;
		if (right <= 0 || available <= 0) return {};

		// Choose the limiting dimension exactly, then derive the other
		// from the native image aspect ratio. Fractional output sizes are valid.
		// Center only along the unused axis, without quantizing the scale.
		double w = right, h = right * native_height / native_width;
		if (h > available)
		{
			h = available;
			w = available * native_width / native_height;
		}
		return {float((right - w) * .5 / dpi_x),
			float((top + (available - h) * .5) / dpi_y),
			float(w / dpi_x), float(h / dpi_y)};
	}
}
