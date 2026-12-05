/* ============================================================================
 * RV32IM REALISTIC WORKLOAD PROFILER & BENCHMARK
 * ============================================================================
 * Target: Custom RV32IM Core (Bare-Metal)
 *
 * This program serves as a realistic workload for Profile-Guided Optimization
 * (PGO) and simulator profiling:
 *  - 3D Fixed-Point Matrix Rotation & Perspective Projection (heavy MUL, SRA,
 * ADD)
 *  - Integer Bresenham 3D Wireframe Rasterization
 *  - Double-Buffered RGB565 Framebuffer Page Flipping
 *  - Procedural Plasma/Texture Generation (Division, Modulo, Bitwise Logic)
 * ============================================================================
 */

#include "bsp.h"
#include "gfx.h"
#include "imath.h"
#include <stdint.h>

#define COLOR_BLACK GFX_BLACK
#define COLOR_WHITE GFX_WHITE
#define COLOR_CYAN GFX_CYAN
#define COLOR_YELLOW GFX_YELLOW
#define COLOR_MAGENTA GFX_MAGENTA

/* --- 16-BIT FIXED-POINT MATH (8.8 FIXED POINT) --- */
#define FP_SHIFT 8
#define FP_ONE (1 << FP_SHIFT)
#define INT_TO_FP(x) ((x) << FP_SHIFT)
#define FP_TO_INT(x) ((x) >> FP_SHIFT)
#define FP_MUL(a, b) (((a) * (b)) >> FP_SHIFT)
#define FP_DIV(a, b) (((a) << FP_SHIFT) / (b))

/* --- 3D MESH DEFINITION (Cube with 8 vertices, 12 edges) --- */
typedef struct {
  int x, y, z;
} Vec3;
typedef struct {
  int u, v;
} Edge;

static const Vec3 cube_verts[8] = {
    {-40, -40, -40}, {40, -40, -40}, {40, 40, -40}, {-40, 40, -40},
    {-40, -40, 40},  {40, -40, 40},  {40, 40, 40},  {-40, 40, 40}};

static const Edge cube_edges[12] = {{0, 1}, {1, 2}, {2, 3}, {3, 0},
                                    {4, 5}, {5, 6}, {6, 7}, {7, 4},
                                    {0, 4}, {1, 5}, {2, 6}, {3, 7}};

/* Background generator: exercises math/modulo pipeline */
void render_procedural_background(int page, uint8_t time) {
  volatile uint16_t *vram = bsp_vram_page(page);
  for (int y = 0; y < SCREEN_HEIGHT; y += 4) {
    for (int x = 0; x < SCREEN_WIDTH; x += 4) {
      uint8_t val = (uint8_t)((x ^ y) + time);
      uint16_t col = RGB565(val >> 3, (val >> 2) & 0x1F, (x + y) >> 4);

      // Fill 4x4 block
      for (int dy = 0; dy < 4; dy++) {
        for (int dx = 0; dx < 4; dx++) {
          vram[((y + dy) * SCREEN_WIDTH) + (x + dx)] = col;
        }
      }
    }
  }
}

/* --- MASTER BENCHMARK / PROFILER LOOP --- */
int main(void) {
  uint32_t active_page = 0;
  uint8_t angle_x = 0;
  uint8_t angle_y = 0;
  uint8_t angle_z = 0;

  // Run uncapped (>60 FPS) for CPU/simulator throughput benchmarking
  bsp_set_vsync(0);

  // Profiling frame limit (run 1000 full frames, or until keypress)
  const uint32_t TOTAL_FRAMES = 100000;

  for (uint32_t frame = 0; frame < TOTAL_FRAMES; frame++) {
    uint32_t back_page = active_page ^ 1;

    // 1. Procedural background compute & memory sweep
    render_procedural_background(back_page, (uint8_t)frame);

    // 2. Fixed-point Trigonometric Matrix Transform (RV32M MUL heavy)
    int16_t sin_x = isin(angle_x), cos_x = icos(angle_x);
    int16_t sin_y = isin(angle_y), cos_y = icos(angle_y);
    int16_t sin_z = isin(angle_z), cos_z = icos(angle_z);

    int proj_x[8], proj_y[8];

    for (int i = 0; i < 8; i++) {
      int x = cube_verts[i].x;
      int y = cube_verts[i].y;
      int z = cube_verts[i].z;

      // Rotate Y
      int x1 = (x * cos_y + z * sin_y) >> FP_SHIFT;
      int z1 = (-x * sin_y + z * cos_y) >> FP_SHIFT;

      // Rotate X
      int y2 = (y * cos_x - z1 * sin_x) >> FP_SHIFT;
      int z2 = (y * sin_x + z1 * cos_x) >> FP_SHIFT;

      // Rotate Z
      int x3 = (x1 * cos_z - y2 * sin_z) >> FP_SHIFT;
      int y3 = (x1 * sin_z + y2 * cos_z) >> FP_SHIFT;

      // Perspective Projection (RV32M DIV)
      int z_dist = z2 + 180;
      if (z_dist < 1)
        z_dist = 1;

      proj_x[i] = 160 + ((x3 * 220) / z_dist);
      proj_y[i] = 100 + ((y3 * 220) / z_dist);
    }

    // 3. Rasterize 3D Wireframe Edges
    for (int e = 0; e < 12; e++) {
      int u = cube_edges[e].u;
      int v = cube_edges[e].v;
      gfx_draw_line(back_page, proj_x[u], proj_y[u], proj_x[v], proj_y[v],
                    COLOR_WHITE);
    }

    // 4. Hardware Page Flip via MMIO
    bsp_present_page((int)back_page);
    active_page = back_page;

    angle_x += 2;
    angle_y += 3;
    angle_z += 1;

    if (bsp_key_avail()) {
      (void)bsp_getc();
      break;
    }
  }

  // Return to Wozmon ROM
  bsp_exit();
  return 0;
}