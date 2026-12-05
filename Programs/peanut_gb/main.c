#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "bsp.h"
#include "fmt.h"
#include "gb_rom.h"
#include "gfx.h"

#define ENABLE_SOUND 0
#define ENABLE_LCD   1
#define PEANUT_GB_HIGH_LCD_ACCURACY 1
#include "peanut_gb.h"

/* ============================================================================
 * Display Geometry & Palettes (160x144 GB LCD centered in 320x200 VGA)
 * ============================================================================ */
#define GB_X0 ((SCREEN_WIDTH - LCD_WIDTH) / 2) /* 80 */
#define GB_Y0 20

#define C_UI_BG     RGB565(2, 4, 3)
#define C_BEZEL     RGB565(7, 14, 9)
#define C_BEZEL_IN  RGB565(3, 6, 4)
#define C_HDR_BG    RGB565(4, 16, 12)
#define C_HDR_FG    RGB565(31, 63, 31)
#define C_HINT_FG   RGB565(20, 48, 24)

static uint8_t g_cart_ram[32768];
static int g_draw_page = 0;
static int g_line_drawn = 0;
static int g_palette_idx = 0;
static int g_vsync_en = 0;
static char g_rom_title[17];

/* 4 palettes x 3 layers (0=OBJ0, 1=OBJ1, 2=BG) x 4 shades (0=white..3=black) */
static const uint16_t g_palettes[4][3][4] = {
	/* 0: Classic DMG Pea-Green */
	{
		{RGB565(19, 47, 3), RGB565(12, 34, 2), RGB565(6, 20, 4), RGB565(1, 6, 2)},
		{RGB565(19, 47, 3), RGB565(12, 34, 2), RGB565(6, 20, 4), RGB565(1, 6, 2)},
		{RGB565(19, 47, 3), RGB565(12, 34, 2), RGB565(6, 20, 4), RGB565(1, 6, 2)},
	},
	/* 1: Game Boy Pocket Neutral Gray */
	{
		{RGB565(29, 59, 28), RGB565(20, 40, 19), RGB565(10, 21, 10), RGB565(2, 4, 2)},
		{RGB565(29, 59, 28), RGB565(20, 40, 19), RGB565(10, 21, 10), RGB565(2, 4, 2)},
		{RGB565(29, 59, 28), RGB565(20, 40, 19), RGB565(10, 21, 10), RGB565(2, 4, 2)},
	},
	/* 2: GBC-style 3-Layer Colorization (OBJ0=warm, OBJ1=cyan, BG=pastel) */
	{
		{RGB565(31, 63, 31), RGB565(31, 38, 12), RGB565(24, 14, 6), RGB565(3, 3, 5)},
		{RGB565(31, 63, 31), RGB565(12, 48, 30), RGB565(5, 24, 22), RGB565(2, 5, 8)},
		{RGB565(30, 61, 27), RGB565(16, 44, 16), RGB565(7, 22, 13), RGB565(2, 5, 6)},
	},
	/* 3: Amber Phosphor */
	{
		{RGB565(31, 52, 6), RGB565(24, 34, 2), RGB565(14, 16, 0), RGB565(3, 3, 0)},
		{RGB565(31, 52, 6), RGB565(24, 34, 2), RGB565(14, 16, 0), RGB565(3, 3, 0)},
		{RGB565(31, 52, 6), RGB565(24, 34, 2), RGB565(14, 16, 0), RGB565(3, 3, 0)},
	},
};

/* ============================================================================
 * Peanut-GB Callbacks
 * ============================================================================ */
static uint8_t gb_rom_read(struct gb_s *gb, const uint_fast32_t addr) {
	(void)gb;
	return (addr < GB_ROM_LEN) ? g_gb_rom[addr] : 0xFFU;
}

static uint8_t gb_cart_ram_read(struct gb_s *gb, const uint_fast32_t addr) {
	(void)gb;
	return (addr < sizeof(g_cart_ram)) ? g_cart_ram[addr] : 0xFFU;
}

static void gb_cart_ram_write(struct gb_s *gb, const uint_fast32_t addr,
                               const uint8_t val) {
	(void)gb;
	if (addr < sizeof(g_cart_ram)) {
		g_cart_ram[addr] = val;
	}
}

static void gb_error_cb(struct gb_s *gb, const enum gb_error_e gb_err,
                        const uint16_t addr) {
	(void)gb;
	printf("\n[Peanut-GB ERROR %d at 0x%04X]\n", (int)gb_err, (unsigned int)addr);
	bsp_exit();
}

static void lcd_draw_line_cb(struct gb_s *gb, const uint8_t pixels[LCD_WIDTH],
                             const uint_fast8_t line) {
	(void)gb;
	volatile uint16_t *dst =
		&bsp_vram_page(g_draw_page)[(uint32_t)(GB_Y0 + line) * SCREEN_WIDTH + GB_X0];
	const uint16_t(*pal)[4] = g_palettes[g_palette_idx];

	for (unsigned int x = 0; x < LCD_WIDTH; x++) {
		uint8_t px = pixels[x];
		uint8_t layer = (uint8_t)((px >> 4) & 3U);
		if (layer > 2U) {
			layer = 2U;
		}
		dst[x] = pal[layer][px & 3U];
	}
	g_line_drawn = 1;
}

/* ============================================================================
 * UI Chrome & UART Joypad Polling
 * ============================================================================ */
static void draw_static_chrome(int page) {
	gfx_clear(page, C_UI_BG);

	/* Top header bar */
	gfx_fill_rect(page, 0, 0, SCREEN_WIDTH, 13, C_HDR_BG);
	gfx_draw_str_5x7(page, 6, 3, "PEANUT-GB", C_HDR_FG, 1);
	gfx_draw_str_5x7(page, 72, 3, g_rom_title, RGB565(24, 60, 24), 1);

	/* DMG bezel around 160x144 viewport */
	gfx_fill_rect(page, GB_X0 - 6, GB_Y0 - 4, LCD_WIDTH + 12, LCD_HEIGHT + 8, C_BEZEL);
	gfx_draw_rect(page, GB_X0 - 2, GB_Y0 - 2, LCD_WIDTH + 4, LCD_HEIGHT + 4, C_BEZEL_IN);
	gfx_fill_rect(page, GB_X0, GB_Y0, LCD_WIDTH, LCD_HEIGHT, g_palettes[g_palette_idx][2][0]);

	/* Bottom UART control legend */
	gfx_draw_str_5x7(page, 16, 174, "WASD/Arrows:D-Pad  Z/Spc:A  X:B  Ent:Start", C_HINT_FG, 1);
	gfx_draw_str_5x7(page, 16, 186, "Tab/BS:Sel  P:Pal  F:FSkip  V:VSync  R:Reset", C_HINT_FG, 1);
}

static void draw_hud_fps(int page, uint32_t fps, int fskip, int vsync) {
	static uint32_t last_fps[2] = {0xFFFFFFFFU, 0xFFFFFFFFU};
	static int last_flags[2] = {-1, -1};
	int flags = (fskip ? 1 : 0) | (vsync ? 2 : 0);
	if (last_fps[page] == fps && last_flags[page] == flags) {
		return;
	}
	last_fps[page] = fps;
	last_flags[page] = flags;

	char buf[24];
	char *p = buf;
	p = fmt_append_u32(p, fps);
	p = fmt_append_str(p, "fps");
	if (fskip) {
		p = fmt_append_str(p, " FS");
	}
	if (vsync) {
		p = fmt_append_str(p, " VS");
	}
	*p = '\0';

	gfx_fill_rect(page, 210, 0, 110, 13, C_HDR_BG);
	gfx_draw_str_5x7(page, 214, 3, buf, RGB565(31, 63, 12), 1);
}

/* Button hold duration in emulated Game Boy frames (independent of FPS/clock) */
#define TAP_HOLD_FRAMES 2

static uint8_t g_btn_frames[8];

static void trigger_btn(int bit_idx) {
	g_btn_frames[bit_idx] = TAP_HOLD_FRAMES;
}

static uint32_t g_live_fps = 0;

static void poll_uart_controls(struct gb_s *gb) {
	static int esc_state = 0;

	while (bsp_key_avail()) {
		char c = bsp_getc();

		if (esc_state == 1) {
			if (c == '[') {
				esc_state = 2;
				continue;
			}
			esc_state = 0;
		} else if (esc_state == 2) {
			esc_state = 0;
			if (c == 'A') {
				trigger_btn(6); /* UP */
			} else if (c == 'B') {
				trigger_btn(7); /* DOWN */
			} else if (c == 'C') {
				trigger_btn(4); /* RIGHT */
			} else if (c == 'D') {
				trigger_btn(5); /* LEFT */
			}
			continue;
		}

		if ((unsigned char)c == 0x1B) {
			esc_state = 1;
			continue;
		}

		switch (c) {
		case 'w':
		case 'W':
			trigger_btn(6); /* JOYPAD_UP */
			break;
		case 's':
		case 'S':
			trigger_btn(7); /* JOYPAD_DOWN */
			break;
		case 'd':
		case 'D':
			trigger_btn(4); /* JOYPAD_RIGHT */
			break;
		case 'a':
		case 'A':
			trigger_btn(5); /* JOYPAD_LEFT */
			break;
		case 'z':
		case 'Z':
		case 'j':
		case 'J':
		case ' ':
			trigger_btn(0); /* JOYPAD_A */
			break;
		case 'x':
		case 'X':
		case 'k':
		case 'K':
			trigger_btn(1); /* JOYPAD_B */
			break;
		case '\t':
		case '\b':
		case 0x7F:
			trigger_btn(2); /* JOYPAD_SELECT */
			break;
		case '\r':
		case '\n':
			trigger_btn(3); /* JOYPAD_START */
			break;
		case 'p':
		case 'P':
			g_palette_idx = (g_palette_idx + 1) & 3;
			break;
		case 'f':
		case 'F':
			gb->direct.frame_skip = !gb->direct.frame_skip;
			break;
		case 'v':
		case 'V':
			g_vsync_en = !g_vsync_en;
			bsp_set_vsync(g_vsync_en);
			break;
		case 'r':
		case 'R':
			gb_reset(gb);
			break;
		case 'i':
		case 'I':
			printf("[Peanut-GB] %s | %u fps | pal=%d fskip=%d vsync=%d\n",
			       g_rom_title, (unsigned int)g_live_fps,
			       g_palette_idx, (int)gb->direct.frame_skip, g_vsync_en);
			break;
		case 'q':
		case 'Q':
			printf("[Peanut-GB] Exiting to bootloader...\n");
			bsp_exit();
			break;
		default:
			break;
		}
	}

	/* Peanut-GB joypad register is active-low (0 = pressed, 1 = released) */
	uint8_t joy = 0xFFU;
	for (int i = 0; i < 8; i++) {
		if (g_btn_frames[i] > 0) {
			joy &= (uint8_t)~(1U << i);
			g_btn_frames[i]--;
		}
	}
	gb->direct.joypad = joy;
}

int main(void) {
	static struct gb_s gb;

	memset(g_cart_ram, 0, sizeof(g_cart_ram));
	memset(g_btn_frames, 0, sizeof(g_btn_frames));

	enum gb_init_error_e ret = gb_init(&gb, &gb_rom_read, &gb_cart_ram_read,
	                                   &gb_cart_ram_write, &gb_error_cb, NULL);
	if (ret != GB_INIT_NO_ERROR) {
		printf("[Peanut-GB] gb_init failed: %d\n", (int)ret);
		bsp_exit();
	}

	size_t save_sz = 0;
	gb_get_save_size_s(&gb, &save_sz);
	if (save_sz > sizeof(g_cart_ram)) {
		printf("[Peanut-GB] Warning: cart RAM (%u B) exceeds 32 KB buffer\n",
		       (unsigned int)save_sz);
	}

	gb_get_rom_name(&gb, g_rom_title);
	if (g_rom_title[0] == '\0') {
		snprintf(g_rom_title, sizeof(g_rom_title), "%s", GB_ROM_NAME);
	}
	gb_init_lcd(&gb, &lcd_draw_line_cb);
	gb.direct.frame_skip = 0;
	gb.direct.interlace = 0;

	bsp_set_vsync(g_vsync_en);
	draw_static_chrome(0);
	draw_static_chrome(1);
	bsp_set_page(0);
	g_draw_page = 1;

	printf("\n============================================\n");
	printf(" Peanut-GB on Risk-V (RV32IM)\n");
	printf(" ROM: %s (Title: %s, %u bytes)\n", GB_ROM_NAME, g_rom_title,
	       (unsigned int)GB_ROM_LEN);
	printf(" Controls (UART):\n");
	printf("   WASD / Arrows : D-Pad\n");
	printf("   Z / J / Space : A\n");
	printf("   X / K         : B\n");
	printf("   Enter         : Start\n");
	printf("   Tab / BS      : Select\n");
	printf("   P: Palette  F: FrameSkip  V: VSync  R: Reset  I: Info  Q: Quit\n");
	printf("============================================\n");

	uint64_t fps_t0 = bsp_time_us();
	uint32_t frame_cnt = 0;

	while (1) {
		poll_uart_controls(&gb);

		g_line_drawn = 0;
		gb_run_frame(&gb);

		uint64_t now = bsp_time_us();
		frame_cnt++;
		uint64_t elapsed = now - fps_t0;
		if (elapsed >= 1000000ULL) {
			g_live_fps = (uint32_t)(((uint64_t)frame_cnt * 1000000ULL) / elapsed);
			frame_cnt = 0;
			fps_t0 = now;
		}

		if (g_line_drawn) {
			draw_hud_fps(g_draw_page, g_live_fps, gb.direct.frame_skip, g_vsync_en);
			if (g_vsync_en) {
				bsp_present_page(g_draw_page);
			} else {
				bsp_set_page(g_draw_page);
			}
			g_draw_page ^= 1;
		}
	}

	return 0;
}
