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
	enum class palette_id { original, classic_green, grayscale, amber, ice };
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
			{{{218,240,249}, {143,190,211}, {68,113,147}, {23,41,66}}}, {242,250,255}}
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

	struct lcd_rect { float x = 0, y = 0, width = 0, height = 0; };

	// Fit the native LCD within the content area in physical framebuffer
	// pixels, then convert back to ImGui coordinates. Use fractional
	// downscaling only when there isn't space even for one native LCD.
	inline lcd_rect fit_lcd(float width, float height, float menu, float status,
		float dpi_x, float dpi_y)
	{
		if (!(dpi_x > 0 && dpi_y > 0 && std::isfinite(dpi_x) && std::isfinite(dpi_y)) ||
			!std::isfinite(width) || !std::isfinite(height) ||
			!std::isfinite(menu) || !std::isfinite(status)) return {};
		// The framebuffer scale is a ratio of integer output pixels to
		// logical dimensions. Round away floating-point ratio error.
		const float right = std::round(width * dpi_x);
		const float top = std::ceil(menu * dpi_y);
		const float bottom = std::round(height * dpi_y) - std::ceil(status * dpi_y);
		const float available = bottom - top;
		if (right <= 0 || available <= 0) return {};
		const float fit = (std::min)(right / 160.f, available / 144.f);
		const float scale = fit >= 1.f ? std::floor(fit) : fit;
		const float w = 160.f * scale, h = 144.f * scale;
		return {std::floor((right - w) * .5f) / dpi_x,
			(top + std::floor((available - h) * .5f)) / dpi_y,
			w / dpi_x, h / dpi_y};
	}
}
