/* ============================================================================
 * RV32IM BARE-METAL BOUNCING BOX / DVD LOGO SIMULATION (RGB565 UPDATED)
 * Target: Custom RV32IM Core (320x200 @ Double-Buffered 16-bit VRAM)
 * ============================================================================
 */

#include "bsp.h"
#include "gfx.h"
#include <stdint.h>

#define BOX_WIDTH 32
#define BOX_HEIGHT 20

static const uint16_t color_palette[7] = {
    GFX_RED,  GFX_GREEN,   GFX_BLUE, GFX_YELLOW,
    GFX_CYAN, GFX_MAGENTA, GFX_WHITE};

/* --- Main Program --- */
int main(void) {
  bsp_puts("[RV32IM Core] Bouncing Box Simulation (16-bit RGB565)\n");

  gfx_clear(0, GFX_BLACK);
  gfx_clear(1, GFX_BLACK);

  int x = 10, y = 10;
  int dx = 2, dy = 1;
  int color_idx = 0;
  uint32_t active_page = 0;

  while (1) {
    if (bsp_key_avail()) {
      (void)bsp_getc();
      bsp_puts("[Exiting to Bootloader...]\n");
      break;
    }

    uint32_t back_page = 1 - active_page;

    gfx_clear(back_page, GFX_BLACK);

    x += dx;
    y += dy;

    int bounced = 0;
    if (x <= 0 || (x + BOX_WIDTH) >= SCREEN_WIDTH) {
      dx = -dx;
      bounced = 1;
    }
    if (y <= 0 || (y + BOX_HEIGHT) >= SCREEN_HEIGHT) {
      dy = -dy;
      bounced = 1;
    }

    if (bounced) {
      color_idx = (color_idx + 1) % 7;
    }

    gfx_fill_rect(back_page, x, y, BOX_WIDTH, BOX_HEIGHT,
                  color_palette[color_idx]);

    bsp_present_page((int)back_page);
    active_page = back_page;

    bsp_delay_ms(5);
  }

  bsp_exit();
  return 0;
}