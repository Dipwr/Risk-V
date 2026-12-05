/* ============================================================================
 * RV32IM BARE-METAL RGB565 VGA & DAC VERIFICATION TEST
 * Target: 320x200 Double-Buffered 16-bit RGB565 Framebuffer
 *
 * Views (switch via UART keys '1', '2', '3', 'a' auto, 'q' exit):
 *   1 (default): All-in-One RGB565 DAC Test Card
 *                - 32-level Red ramp (R[4:0])
 *                - 64-level Green ramp (G[5:0])
 *                - 32-level Blue ramp (B[4:0])
 *                - 32-level Grayscale ramp
 *                - 16 individual walking-1 DAC bit bars (R0..R4, G0..G5, B0..B4)
 *                - 8 solid primary/secondary bars
 *                - 320x88 2D full-hue/value/saturation RGB565 spectrum
 *   2:           All 65,536 RGB565 Colors 1:1 Grid (60x 32x32 R/B tiles per page,
 *                alternating G=0..59 and G=4..63 every 2 seconds)
 *   3:           Full-Screen Solid Color Stepper (1s per color or Space to step)
 * ============================================================================
 */

#include "bsp.h"
#include "gfx.h"
#include <stdint.h>

#define COLOR_BLACK   GFX_BLACK
#define COLOR_WHITE   GFX_WHITE
#define COLOR_RED     GFX_RED
#define COLOR_GREEN   GFX_GREEN
#define COLOR_BLUE    GFX_BLUE
#define COLOR_YELLOW  GFX_YELLOW
#define COLOR_CYAN    GFX_CYAN
#define COLOR_MAGENTA GFX_MAGENTA

/* Fast integer HSV-to-RGB565 spectrum renderer (precomputes hue row once) */
static void render_spectrum(volatile uint16_t *vram, int y_start) {
	uint8_t base_r[SCREEN_WIDTH];
	uint8_t base_g[SCREEN_WIDTH];
	uint8_t base_b[SCREEN_WIDTH];

	for (int x = 0; x < SCREEN_WIDTH; x++) {
		int scaled = x * 6;
		int sector = scaled / 320;
		int rem = scaled - sector * 320;
		uint32_t frac = (uint32_t)((rem * 255) / 319);

		switch (sector) {
			case 0: base_r[x] = 255;                base_g[x] = (uint8_t)frac;       base_b[x] = 0;                  break;
			case 1: base_r[x] = (uint8_t)(255 - frac); base_g[x] = 255;              base_b[x] = 0;                  break;
			case 2: base_r[x] = 0;                  base_g[x] = 255;                 base_b[x] = (uint8_t)frac;       break;
			case 3: base_r[x] = 0;                  base_g[x] = (uint8_t)(255 - frac); base_b[x] = 255;                break;
			case 4: base_r[x] = (uint8_t)frac;      base_g[x] = 0;                   base_b[x] = 255;                break;
			default: base_r[x] = 255;               base_g[x] = 0;                   base_b[x] = (uint8_t)(255 - frac); break;
		}
	}

	for (int y_rel = 0; y_rel < 88; y_rel++) {
		volatile uint16_t *row = &vram[(y_start + y_rel) * SCREEN_WIDTH];
		if (y_rel < 44) {
			uint32_t val = (uint32_t)(((y_rel + 1) * 256) / 44);
			for (int x = 0; x < SCREEN_WIDTH; x++) {
				uint32_t r8 = (base_r[x] * val) >> 8;
				uint32_t g8 = (base_g[x] * val) >> 8;
				uint32_t b8 = (base_b[x] * val) >> 8;
				row[x] = RGB565(r8 >> 3, g8 >> 2, b8 >> 3);
			}
		} else {
			uint32_t tint = (uint32_t)(((y_rel - 43) * 256) / 44);
			for (int x = 0; x < SCREEN_WIDTH; x++) {
				uint32_t r8 = base_r[x] + (((255U - base_r[x]) * tint) >> 8);
				uint32_t g8 = base_g[x] + (((255U - base_g[x]) * tint) >> 8);
				uint32_t b8 = base_b[x] + (((255U - base_b[x]) * tint) >> 8);
				row[x] = RGB565(r8 >> 3, g8 >> 2, b8 >> 3);
			}
		}
	}
}

static void render_dac_test_card(int page) {
	volatile uint16_t *vram = bsp_vram_page(page);

	/* 1. Red 32-level ramp (y = 0..17, 10 px per step) */
	for (int y = 0; y < 18; y++) {
		volatile uint16_t *row = &vram[y * SCREEN_WIDTH];
		for (int x = 0; x < SCREEN_WIDTH; x++) {
			row[x] = RGB565(x / 10, 0, 0);
		}
	}
	gfx_draw_str_5x7(page, 4, 5, "R[4:0] 0..31", COLOR_WHITE, 1);

	/* 2. Green 64-level ramp (y = 18..35, 5 px per step) */
	for (int y = 18; y < 36; y++) {
		volatile uint16_t *row = &vram[y * SCREEN_WIDTH];
		for (int x = 0; x < SCREEN_WIDTH; x++) {
			row[x] = RGB565(0, x / 5, 0);
		}
	}
	gfx_draw_str_5x7(page, 4, 23, "G[5:0] 0..63", COLOR_WHITE, 1);

	/* 3. Blue 32-level ramp (y = 36..53, 10 px per step) */
	for (int y = 36; y < 54; y++) {
		volatile uint16_t *row = &vram[y * SCREEN_WIDTH];
		for (int x = 0; x < SCREEN_WIDTH; x++) {
			row[x] = RGB565(0, 0, x / 10);
		}
	}
	gfx_draw_str_5x7(page, 4, 41, "B[4:0] 0..31", COLOR_WHITE, 1);

	/* 4. Grayscale 64-step luminance ramp (y = 54..71) */
	for (int y = 54; y < 72; y++) {
		volatile uint16_t *row = &vram[y * SCREEN_WIDTH];
		for (int x = 0; x < SCREEN_WIDTH; x++) {
			int rb = x / 10;
			int g  = x / 5;
			row[x] = RGB565(rb, g, rb);
		}
	}
	gfx_draw_str_5x7(page, 4, 59, "GRAYSCALE", COLOR_WHITE, 1);

	/* 5. Walking-1 DAC Bit Header + 16 isolated bit bars (y = 72..99) */
	for (int y = 72; y < 80; y++) {
		volatile uint16_t *row = &vram[y * SCREEN_WIDTH];
		for (int x = 0; x < SCREEN_WIDTH; x++) {
			row[x] = COLOR_BLACK;
		}
	}
	static const char *const bit_labels[16] = {
		"R0", "R1", "R2", "R3", "R4",
		"G0", "G1", "G2", "G3", "G4", "G5",
		"B0", "B1", "B2", "B3", "B4"
	};
	for (int c = 0; c < 16; c++) {
		uint16_t lbl_col = (c < 5) ? RGB565(31, 16, 16) :
		                   (c < 11) ? RGB565(16, 63, 16) :
		                              RGB565(16, 24, 31);
		gfx_draw_str_5x7(page, c * 20 + 4, 72, bit_labels[c], lbl_col, 1);
	}
	for (int y = 80; y < 100; y++) {
		volatile uint16_t *row = &vram[y * SCREEN_WIDTH];
		for (int x = 0; x < SCREEN_WIDTH; x++) {
			int col = x / 20;
			int local_x = x - col * 20;
			if (local_x == 19) {
				row[x] = COLOR_BLACK;
			} else if (col < 5) {
				row[x] = RGB565(1U << col, 0, 0);
			} else if (col < 11) {
				row[x] = RGB565(0, 1U << (col - 5), 0);
			} else {
				row[x] = RGB565(0, 0, 1U << (col - 11));
			}
		}
	}

	/* 6. 8 Solid Primary / Secondary Color Bars (y = 100..111) */
	static const uint16_t bars[8] = {
		COLOR_WHITE, COLOR_YELLOW, COLOR_CYAN, COLOR_GREEN,
		COLOR_MAGENTA, COLOR_RED, COLOR_BLUE, COLOR_BLACK
	};
	for (int y = 100; y < 112; y++) {
		volatile uint16_t *row = &vram[y * SCREEN_WIDTH];
		for (int x = 0; x < SCREEN_WIDTH; x++) {
			row[x] = bars[x / 40];
		}
	}

	/* 7. Full 2D RGB565 Spectrum (y = 112..199) */
	render_spectrum(vram, 112);
	gfx_draw_str_5x7(page, 4, 190, "RGB565 16-BIT TEST", COLOR_BLACK, 1);
}

/* 60 tiles of 32x32 (R x B) = 61,440 unique colors per frame; g_offset=0 or 4 covers all 65,536 */
static void render_all_65536_grid(int page, int g_offset) {
	volatile uint16_t *vram = bsp_vram_page(page);

	for (int ty = 0; ty < 6; ty++) {
		for (int py = 0; py < 32; py++) {
			int y = ty * 32 + py;
			volatile uint16_t *row = &vram[y * SCREEN_WIDTH];
			for (int tx = 0; tx < 10; tx++) {
				int g = g_offset + ty * 10 + tx;
				int base_x = tx * 32;
				for (int px = 0; px < 32; px++) {
					row[base_x + px] = RGB565(px, g, py);
				}
			}
		}
	}

	for (int y = 192; y < SCREEN_HEIGHT; y++) {
		volatile uint16_t *row = &vram[y * SCREEN_WIDTH];
		for (int x = 0; x < SCREEN_WIDTH; x++) {
			row[x] = COLOR_BLACK;
		}
	}
	if (g_offset == 0) {
		gfx_draw_str_5x7(page, 4, 192, "ALL 65536 RGB565 TILES  G=00..59 (R=X,B=Y)", COLOR_WHITE, 1);
	} else {
		gfx_draw_str_5x7(page, 4, 192, "ALL 65536 RGB565 TILES  G=04..63 (R=X,B=Y)", COLOR_WHITE, 1);
	}
}

typedef struct {
	const char *name;
	uint16_t color;
} SolidPattern;

static const SolidPattern solid_patterns[] = {
	{"RED   31,0,0   (0xF800)", COLOR_RED},
	{"GREEN 0,63,0   (0x07E0)", COLOR_GREEN},
	{"BLUE  0,0,31   (0x001F)", COLOR_BLUE},
	{"WHITE 31,63,31 (0xFFFF)", COLOR_WHITE},
	{"GRAY  15,31,15 (0x7BEF)", RGB565(15, 31, 15)},
	{"YELLOW         (0xFFE0)", COLOR_YELLOW},
	{"CYAN           (0x07FF)", COLOR_CYAN},
	{"MAGENTA        (0xF81F)", COLOR_MAGENTA},
	{"BLACK 0,0,0    (0x0000)", COLOR_BLACK},
};

#define NUM_SOLID_PATTERNS ((int)(sizeof(solid_patterns) / sizeof(solid_patterns[0])))

static void render_solid_step(int page, int idx) {
	uint16_t bg = solid_patterns[idx].color;
	gfx_clear(page, bg);
	uint16_t fg = (bg == COLOR_WHITE || bg == COLOR_YELLOW || bg == COLOR_CYAN)
	                  ? COLOR_BLACK
	                  : COLOR_WHITE;
	gfx_draw_str_5x7(page, 8, 8, solid_patterns[idx].name, fg, 1);
}

static void print_menu(void) {
	bsp_puts("\n====================================================\n");
	bsp_puts("  Risk-V RGB565 VGA & DAC Verification Test\n");
	bsp_puts("====================================================\n");
	bsp_puts("  [1] All-in-One RGB565 DAC Test Card (default)\n");
	bsp_puts("  [2] All 65,536 RGB565 Colors 1:1 Grid (G=0..63)\n");
	bsp_puts("  [3] Full-Screen Solid Color Stepper\n");
	bsp_puts("  [a] Toggle Auto-Cycle Views\n");
	bsp_puts("  [q] Exit to Bootloader\n");
	bsp_puts("====================================================\n");
}

int main(void) {
	print_menu();

	int active_page = 0;
	int view = 1;
	int auto_cycle = 0;
	int grid_offset = 0;
	int solid_idx = 0;
	uint32_t last_tick_ms = bsp_time_ms();

	render_dac_test_card(0);
	bsp_present_page(0);
	bsp_puts("[VGA] View 1: DAC & RGB565 Test Card active.\n");

	while (1) {
		int redraw = 0;

		if (bsp_key_avail()) {
			char c = bsp_getc();
			if (c == 'q' || c == 'Q') {
				bsp_puts("[VGA] Exiting to bootloader...\n");
				break;
			} else if (c == '1') {
				view = 1;
				auto_cycle = 0;
				redraw = 1;
				bsp_puts("[VGA] View 1: DAC & RGB565 Test Card\n");
			} else if (c == '2') {
				view = 2;
				auto_cycle = 0;
				grid_offset = 0;
				last_tick_ms = bsp_time_ms();
				redraw = 1;
				bsp_puts("[VGA] View 2: All 65,536 RGB565 Colors Grid\n");
			} else if (c == '3') {
				view = 3;
				auto_cycle = 0;
				solid_idx = 0;
				last_tick_ms = bsp_time_ms();
				redraw = 1;
				bsp_puts("[VGA] View 3: Solid Color Stepper\n");
			} else if (c == 'a' || c == 'A') {
				auto_cycle = !auto_cycle;
				last_tick_ms = bsp_time_ms();
				bsp_puts(auto_cycle ? "[VGA] Auto-cycle ON\n" : "[VGA] Auto-cycle OFF\n");
			} else if (c == ' ') {
				if (view == 2) {
					grid_offset = (grid_offset == 0) ? 4 : 0;
					redraw = 1;
				} else if (view == 3) {
					solid_idx = (solid_idx + 1) % NUM_SOLID_PATTERNS;
					redraw = 1;
				}
				last_tick_ms = bsp_time_ms();
			} else if (c == 'h' || c == 'H' || c == '?') {
				print_menu();
			}
		}

		uint32_t now_ms = bsp_time_ms();
		if (auto_cycle && (now_ms - last_tick_ms) >= 4000U) {
			last_tick_ms = now_ms;
			view = (view % 3) + 1;
			grid_offset = 0;
			solid_idx = 0;
			redraw = 1;
		} else if (!auto_cycle && view == 2 && (now_ms - last_tick_ms) >= 2000U) {
			last_tick_ms = now_ms;
			grid_offset = (grid_offset == 0) ? 4 : 0;
			redraw = 1;
		} else if (!auto_cycle && view == 3 && (now_ms - last_tick_ms) >= 1200U) {
			last_tick_ms = now_ms;
			solid_idx = (solid_idx + 1) % NUM_SOLID_PATTERNS;
			redraw = 1;
		}

		if (redraw) {
			int back_page = 1 - active_page;
			if (view == 1) {
				render_dac_test_card(back_page);
			} else if (view == 2) {
				render_all_65536_grid(back_page, grid_offset);
			} else {
				render_solid_step(back_page, solid_idx);
			}
			bsp_present_page(back_page);
			active_page = back_page;
		}

		bsp_delay_ms(10);
	}

	bsp_exit();
	return 0;
}
