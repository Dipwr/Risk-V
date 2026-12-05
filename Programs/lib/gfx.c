#include "gfx.h"
#include "imath.h"

void gfx_clear(int page, uint16_t color) {
  uint32_t pair = ((uint32_t)color << 16) | (uint32_t)color;
  volatile uint32_t *v32 = (volatile uint32_t *)bsp_vram_page(page);
  for (uint32_t i = 0; i < (PAGE_PIXELS / 2U); i++) {
    v32[i] = pair;
  }
}

void gfx_fill_rect(int page, int x, int y, int w, int h, uint16_t color) {
  if (x < 0) {
    w += x;
    x = 0;
  }
  if (y < 0) {
    h += y;
    y = 0;
  }
  if (x + w > SCREEN_WIDTH) {
    w = SCREEN_WIDTH - x;
  }
  if (y + h > SCREEN_HEIGHT) {
    h = SCREEN_HEIGHT - y;
  }
  if (w <= 0 || h <= 0) {
    return;
  }

  volatile uint16_t *vram = bsp_vram_page(page);
  for (int dy = 0; dy < h; dy++) {
    uint32_t row = (uint32_t)(y + dy) * SCREEN_WIDTH + (uint32_t)x;
    for (int dx = 0; dx < w; dx++) {
      vram[row + (uint32_t)dx] = color;
    }
  }
}

void gfx_draw_rect(int page, int x, int y, int w, int h, uint16_t color) {
  if (w <= 0 || h <= 0) {
    return;
  }
  gfx_fill_rect(page, x, y, w, 1, color);
  gfx_fill_rect(page, x, y + h - 1, w, 1, color);
  gfx_fill_rect(page, x, y, 1, h, color);
  gfx_fill_rect(page, x + w - 1, y, 1, h, color);
}

void gfx_draw_line(int page, int x0, int y0, int x1, int y1, uint16_t color) {
  int dx = iabs(x1 - x0);
  int sx = (x0 < x1) ? 1 : -1;
  int dy = -iabs(y1 - y0);
  int sy = (y0 < y1) ? 1 : -1;
  int err = dx + dy;

  while (1) {
    gfx_put_pixel(page, x0, y0, color);
    if (x0 == x1 && y0 == y1) {
      break;
    }
    int e2 = err << 1;
    if (e2 >= dy) {
      err += dy;
      x0 += sx;
    }
    if (e2 <= dx) {
      err += dx;
      y0 += sy;
    }
  }
}
