/* ============================================================================
 * RV32I BARE-METAL 3D WIREFRAME MODEL RENDERER (RGB565 UPDATED)
 * ============================================================================
 */

#include "bsp.h"
#include "gfx.h"
#include "imath.h"
#include <stdint.h>

#define COLOR_WHITE GFX_WHITE
#define COLOR_BLACK GFX_BLACK

struct Vec3 {
  int x, y, z;
};
struct Vec2 {
  int x, y;
};

#include "model_data.h"

int main(void) {
  uint32_t active_page = 0;
  struct Vec2 proj_history[2][NUM_VERTICES];

  for (int p = 0; p < 2; p++) {
    for (int i = 0; i < NUM_VERTICES; i++) {
      proj_history[p][i].x = -1;
      proj_history[p][i].y = -1;
    }
  }

  gfx_clear(0, COLOR_WHITE);
  gfx_clear(1, COLOR_WHITE);
  int vsync_on = 0;
  bsp_set_vsync(vsync_on);
  bsp_set_page(0);

  uint8_t angle_x = 127;
  uint8_t angle_y = 0;

  while (1) {
    if (bsp_key_avail()) {
      char k = bsp_getc();
      if (k == 'v' || k == 'V') {
        vsync_on ^= 1;
        bsp_set_vsync(vsync_on);
      } else {
        break;
      }
    }

    uint32_t back_page = active_page ^ 1;

    for (int i = 0; i < NUM_EDGES; i++) {
      int v0 = edges[i][0];
      int v1 = edges[i][1];
      gfx_draw_line(back_page, proj_history[back_page][v0].x,
                    proj_history[back_page][v0].y,
                    proj_history[back_page][v1].x,
                    proj_history[back_page][v1].y, COLOR_WHITE);
    }

    int cx = icos(angle_x);
    int sx = isin(angle_x);
    int cy = icos(angle_y);
    int sy = isin(angle_y);

    for (int i = 0; i < NUM_VERTICES; i++) {
      int x = vertices[i].x;
      int y = vertices[i].y;
      int z = vertices[i].z;

      int x_rot1 = (x * cy - z * sy) >> 8;
      int z_rot1 = (x * sy + z * cy) >> 8;

      int y_rot2 = (y * cx - z_rot1 * sx) >> 8;
      int z_rot2 = (y * sx + z_rot1 * cx) >> 8;

      int cam_z = 250;
      int fl = 300;

      int z_depth = z_rot2 + cam_z;
      if (z_depth == 0)
        z_depth = 1;

      // Center projection mapped to 320x200 (160, 100)
      proj_history[back_page][i].x =
          ((x_rot1 * fl) / z_depth) + (SCREEN_WIDTH / 2);
      proj_history[back_page][i].y =
          ((y_rot2 * fl) / z_depth) + (SCREEN_HEIGHT / 2);
    }

    for (int i = 0; i < NUM_EDGES; i++) {
      int v0 = edges[i][0];
      int v1 = edges[i][1];
      gfx_draw_line(back_page, proj_history[back_page][v0].x,
                    proj_history[back_page][v0].y,
                    proj_history[back_page][v1].x,
                    proj_history[back_page][v1].y, COLOR_BLACK);
    }

    active_page = back_page;
    bsp_present_page((int)active_page);

    angle_x += 1;
    angle_y += 2;
  }

  bsp_set_vsync(1);
  gfx_clear(0, COLOR_WHITE);
  bsp_exit();
  return 0;
}