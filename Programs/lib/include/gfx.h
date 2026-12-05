#ifndef GFX_H
#define GFX_H

#include "bsp.h"
#include <stdint.h>

/* 16-bit RGB565 color macro (5-bit Red, 6-bit Green, 5-bit Blue) */
#define RGB565(r, g, b)                                                        \
  ((uint16_t)((((uint32_t)(r) & 0x1FU) << 11) |                                \
              (((uint32_t)(g) & 0x3FU) << 5) | ((uint32_t)(b) & 0x1FU)))

/* Standard RGB565 color constants */
#define GFX_BLACK   ((uint16_t)0x0000)
#define GFX_WHITE   RGB565(31, 63, 31)
#define GFX_RED     RGB565(31, 0, 0)
#define GFX_GREEN   RGB565(0, 63, 0)
#define GFX_BLUE    RGB565(0, 0, 31)
#define GFX_YELLOW  RGB565(31, 63, 0)
#define GFX_CYAN    RGB565(0, 63, 31)
#define GFX_MAGENTA RGB565(31, 0, 31)

static inline void gfx_put_pixel(int page, int x, int y, uint16_t color) {
  if ((uint32_t)x < SCREEN_WIDTH && (uint32_t)y < SCREEN_HEIGHT) {
    bsp_vram_page(page)[(uint32_t)y * SCREEN_WIDTH + (uint32_t)x] = color;
  }
}

void gfx_clear(int page, uint16_t color);
void gfx_fill_rect(int page, int x, int y, int w, int h, uint16_t color);
void gfx_draw_rect(int page, int x, int y, int w, int h, uint16_t color);
void gfx_draw_line(int page, int x0, int y0, int x1, int y1, uint16_t color);

void gfx_draw_char_5x7(int page, int x, int y, char c, uint16_t fg, int scale);
void gfx_draw_str_5x7(int page, int x, int y, const char *s, uint16_t fg,
                      int scale);
void gfx_draw_char_5x7_bg(int page, int x, int y, char c, uint16_t fg,
                          uint16_t bg);
void gfx_draw_str_5x7_bg(int page, int x, int y, const char *s, uint16_t fg,
                         uint16_t bg);
void gfx_draw_cell_6x8(int page, int px, int py, char c, uint16_t fg,
                       uint16_t bg);

void gfx_draw_char_8x8(int page, int x, int y, char c, uint16_t fg);
void gfx_draw_str_8x8(int page, int x, int y, const char *s, uint16_t fg);

#endif /* GFX_H */
