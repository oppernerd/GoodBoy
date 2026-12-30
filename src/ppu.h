#pragma once
#include <stdint.h>
#include <vector>
#include <cstddef>

const uint32_t LCD_PIXELS_WIDTH = 160;
const uint32_t LCD_PIXELS_HEIGHT = 144;
const uint32_t VRAM_DEBUG_WIDTH = 512;
const uint32_t PPU_RENDER_SCALE = 6;

const uint8_t LCDS_MODE_0_H_BLANK = 0;
const uint8_t LCDS_MODE_1_V_BLANK = 1;
const uint8_t LCDS_MODE_2_OAM_SEARCH = 2;
const uint8_t LCDS_MODE_3_DRAWING = 3;

const uint32_t PPU_DEBUG_HEIGHT = 892;
const uint16_t OBJECT_ATTRIBUTE_ADDRESS = 0xFE00;


enum class ppu_oam_access : unsigned int
{
	write,
	read,
	read_idu
};

void ppu_oam_bus_conflict(
	const uint16_t addr,
	const ppu_oam_access access);

struct lcd_registers {
	uint8_t control;
	uint8_t status;
	uint8_t scy;
	uint8_t scx;
	uint8_t ly;
	uint8_t lyc;
	uint8_t oam_dma;
	uint8_t bgp;
	uint8_t obp0;
	uint8_t obp1;
	uint8_t wy;
	uint8_t wx;
};

struct object_attribute_data {
	uint8_t pos_y;
	uint8_t pos_x;
	uint8_t tile_id;
	uint8_t flags;
};

struct oam_buffer_data {
	uint8_t oam_id;
	bool drawn;
	uint8_t x;
	uint8_t row;
};

struct pixel_fifo_data {
	uint8_t color;
	bool from_sprite;
};

extern lcd_registers* ppu_lcd_registers;

// LCD Control Flags
#define LCDC_ENABLE_LCD CHECK_BIT(ppu_lcd_registers->control, 7)
#define LCDC_WINDOW_TILE_MAP_SELECT CHECK_BIT(ppu_lcd_registers->control, 6)
#define LCDC_WINDOW_ENABLE CHECK_BIT(ppu_lcd_registers->control, 5)
#define LCDC_TILE_DATA_SELECT CHECK_BIT(ppu_lcd_registers->control, 4)
#define LCDC_BG_TILE_MAP_SELECT CHECK_BIT(ppu_lcd_registers->control, 3)
#define LCDC_SPRITE_SIZE CHECK_BIT(ppu_lcd_registers->control, 2)
#define LCDC_SPRITE_ENABLE CHECK_BIT(ppu_lcd_registers->control, 1)
#define LCDC_BG_WINDOW_ENABLE CHECK_BIT(ppu_lcd_registers->control, 0)

// LCD Status Flags
#define LCDS_LYC_EQUALS_LY_INTERRUPT_ENABLE CHECK_BIT(ppu_lcd_registers->status, 6)
#define LCDS_MODE_2_STAT_INTERRUPT_ENABLE CHECK_BIT(ppu_lcd_registers->status, 5)
#define LCDS_MODE_1_STAT_INTERRUPT_ENABLE CHECK_BIT(ppu_lcd_registers->status, 4)
#define LCDS_MODE_0_STAT_INTERRUPT_ENABLE CHECK_BIT(ppu_lcd_registers->status, 3)
#define LCDS_COINCIDENCE_FLAG CHECK_BIT(ppu_lcd_registers->status, 2)
#define LCDS_PPU_MODE (ppu_lcd_registers->status & 0b00000011)

void ppu_init();
void ppu_reset();
void ppu_advance_clocks();
void ppu_advance_compat_clocks();
bool ppu_try_advance_compat_fused_drawing(uint8_t clocks);
bool ppu_try_advance_native_fused_drawing(uint8_t clocks, unsigned opening_phase = 0);
// False leaves all state untouched; true advances an entire quiet span.
bool ppu_try_advance_quiet_clocks(uint8_t clocks);
// CGB bulk PPU spans exclude the DMG fused drawing path.
bool ppu_try_advance_cgb_quiet_clocks(uint8_t clocks);
// A read-only raster certificate for HALT batching. Drawing may end
// before the outer raster bound, so it is intentionally excluded.
uint16_t ppu_halt_quiet_dots();

struct cpu_bus_write_plan;
bool ppu_plan_cpu_write(const uint16_t addr, const uint8_t value,
	cpu_bus_write_plan& plan);

void ppu_on_window_position_write(uint16_t addr, uint8_t value);
void ppu_on_lyc_write(const uint8_t value);
void ppu_on_scx_write(uint8_t value);
void ppu_on_lcd_control_write(const uint8_t value);
void ppu_on_lcd_status_write(const uint8_t value);
void ppu_on_palette_write(const uint16_t addr);
void ppu_on_palette_write(const uint16_t addr, const uint8_t value);

uint8_t ppu_read_cgb_color_register(uint16_t addr);
void ppu_write_cgb_color_register(uint16_t addr, uint8_t value);
uint8_t ppu_read_stat();
uint8_t ppu_read_ly();
bool ppu_oam_read_blocked();
uint8_t ppu_read_cpu_oam(uint16_t addr);
bool ppu_oam_cpu_read_needs_aperture(uint16_t addr);
void ppu_open_cpu_oam_read(uint16_t addr);
void ppu_close_cpu_oam_read();
void ppu_write_cpu_oam(uint16_t addr, uint8_t value);
bool ppu_oam_write_blocked();
bool ppu_vram_write_blocked();
bool ppu_vram_read_blocked();
void render_frame();
void render_debug();
// Main thread request; all remaining operations belong to the emulation worker.
void ppu_debug_request(bool enabled);
bool ppu_debug_request_pending();
void ppu_debug_sync_request(bool loaded);
void ppu_debug_clear_presentation();
void ppu_debug_session_started();
void ppu_debug_memory_changed();
void ppu_debug_capture_scroll_write(uint16_t addr);




// Presentation thread only.
namespace host_display { enum class palette_id; }
void ppu_host_set_dmg_palette(host_display::palette_id palette);
void ppu_present_frame(bool redraw);
bool ppu_upload_frame(bool redraw);
// Main-thread presentation only. The callback receives display-order RGBA8
// from the same immutable LCD snapshot as the regular SDL_Texture upload.
using ppu_host_upload = bool (*)(const uint8_t* rgba, std::size_t bytes);
void ppu_set_host_upload(ppu_host_upload upload);
// SDL thread: copy the last uploaded LCD in display-order RGB888 bytes.
bool ppu_presented_is_sgb();
bool ppu_capture_presented_rgb(std::vector<uint8_t>& rgb, bool border = true);
