/* ============================================================================
 * RV32IM BARE-METAL MULTI-BALL PHYSICS SIMULATION (RGB565 UPDATED)
 * Target: Custom RV32IM Core (320x200 @ Double-Buffered 16-bit VRAM)
 * ============================================================================
 */

#include "bsp.h"
#include "gfx.h"
#include "imath.h"
#include <stdint.h>

#define COLOR_BLACK  GFX_BLACK
#define COLOR_WHITE  GFX_WHITE
#define COLOR_GRAY   RGB565(15, 31, 15)
#define COLOR_RED    GFX_RED
#define COLOR_GREEN  GFX_GREEN
#define COLOR_BLUE   GFX_BLUE
#define COLOR_YELLOW GFX_YELLOW
#define COLOR_CYAN   GFX_CYAN
#define COLOR_MAGENTA GFX_MAGENTA
#define COLOR_ORANGE RGB565(31, 36, 0)
#define COLOR_LIME   RGB565(18, 63, 0)

// ----------------------------------------------------------------------------
// 2. FIXED-POINT Q16.16 ARITHMETIC & MATH FUNCTIONS
// ----------------------------------------------------------------------------
typedef int32_t fixed_t;

#define FIXED_SHIFT 16
#define INT_TO_FIXED(x) ((fixed_t)((x) << FIXED_SHIFT))
#define FIXED_TO_INT(x) ((int32_t)((x) >> FIXED_SHIFT))

static inline fixed_t fixed_mul(fixed_t a, fixed_t b) {
  return (fixed_t)(((int64_t)a * b) >> FIXED_SHIFT);
}

static inline fixed_t fixed_div(fixed_t a, fixed_t b) {
  return (fixed_t)((((int64_t)a) << FIXED_SHIFT) / b);
}

// ----------------------------------------------------------------------------
// 3. GRAPHICS RENDERER (16-BIT RGB565)
// ----------------------------------------------------------------------------
void draw_filled_circle(int page, int cx, int cy, int radius, uint16_t color) {
  int r2 = radius * radius;
  volatile uint16_t *vram = bsp_vram_page(page);

  for (int dy = -radius; dy <= radius; dy++) {
    int py = cy + dy;
    if (py < 0 || py >= SCREEN_HEIGHT)
      continue;

    int max_x = isqrt_u32(r2 - dy * dy);
    int start_x = cx - max_x;
    int end_x = cx + max_x;

    if (start_x < 0)
      start_x = 0;
    if (end_x >= SCREEN_WIDTH)
      end_x = SCREEN_WIDTH - 1;

    uint32_t row_offset = (uint32_t)py * SCREEN_WIDTH;
    for (int px = start_x; px <= end_x; px++) {
      vram[row_offset + px] = color;
    }
  }
}

void draw_spawner_pipe(int page, int x, int y) {
  volatile uint16_t *vram = bsp_vram_page(page);
  for (int py = y - 10; py <= y + 10; py++) {
    if (py < 0 || py >= SCREEN_HEIGHT)
      continue;
    uint32_t row = (uint32_t)py * SCREEN_WIDTH;
    for (int px = x - 5; px < SCREEN_WIDTH; px++) {
      vram[row + px] = COLOR_GRAY;
    }
  }
}

// ----------------------------------------------------------------------------
// 4. PHYSICS ENGINE & CONTINUOUS SPAWNER LOGIC
// ----------------------------------------------------------------------------
#define MAX_BALLS 40
#define SPAWN_INTERVAL 8
#define SPAWN_X 295
#define SPAWN_Y 20

#define GRAVITY 0x00003800
#define RESTITUTION 0x0000E600
#define FRICTION 0x0000FE00

typedef struct {
  fixed_t x, y;
  fixed_t vx, vy;
  fixed_t radius;
  uint16_t color;
  int active;
} Ball;

Ball balls[MAX_BALLS];
int active_ball_count = 0;
int next_spawn_slot = 0;
uint32_t frame_counter = 0;

static const uint16_t palette[8] = {COLOR_RED,    COLOR_GREEN, COLOR_BLUE,
                                    COLOR_YELLOW, COLOR_CYAN,  COLOR_MAGENTA,
                                    COLOR_ORANGE, COLOR_LIME};

void spawn_ball(void) {
  int slot = next_spawn_slot;

  int r = 5 + (frame_counter % 4);
  balls[slot].radius = INT_TO_FIXED(r);
  balls[slot].x = INT_TO_FIXED(SPAWN_X);
  balls[slot].y = INT_TO_FIXED(SPAWN_Y);

  fixed_t launch_vx = -INT_TO_FIXED(2) - (INT_TO_FIXED(frame_counter % 3) / 2);
  fixed_t launch_vy = INT_TO_FIXED(frame_counter % 2);

  balls[slot].vx = launch_vx;
  balls[slot].vy = launch_vy;
  balls[slot].color = palette[frame_counter % 8];
  balls[slot].active = 1;

  if (active_ball_count < MAX_BALLS) {
    active_ball_count++;
  }

  next_spawn_slot = (next_spawn_slot + 1) % MAX_BALLS;
}

void init_physics(void) {
  for (int i = 0; i < MAX_BALLS; i++) {
    balls[i].active = 0;
  }
  active_ball_count = 0;
  next_spawn_slot = 0;
  frame_counter = 0;

  spawn_ball();
}

void update_physics(void) {
  fixed_t min_x = INT_TO_FIXED(0);
  fixed_t max_x = INT_TO_FIXED(SCREEN_WIDTH - 1);
  fixed_t min_y = INT_TO_FIXED(0);
  fixed_t max_y = INT_TO_FIXED(SCREEN_HEIGHT - 1);

  frame_counter++;
  if ((frame_counter % SPAWN_INTERVAL) == 0) {
    spawn_ball();
  }

  for (int i = 0; i < MAX_BALLS; i++) {
    if (!balls[i].active)
      continue;

    balls[i].vy += GRAVITY;

    balls[i].vx = fixed_mul(balls[i].vx, FRICTION);
    balls[i].vy = fixed_mul(balls[i].vy, FRICTION);

    balls[i].x += balls[i].vx;
    balls[i].y += balls[i].vy;

    if (balls[i].x - balls[i].radius < min_x) {
      balls[i].x = min_x + balls[i].radius;
      balls[i].vx = -fixed_mul(balls[i].vx, RESTITUTION);
    } else if (balls[i].x + balls[i].radius > max_x) {
      balls[i].x = max_x - balls[i].radius;
      balls[i].vx = -fixed_mul(balls[i].vx, RESTITUTION);
    }

    if (balls[i].y - balls[i].radius < min_y) {
      balls[i].y = min_y + balls[i].radius;
      balls[i].vy = -fixed_mul(balls[i].vy, RESTITUTION);
    } else if (balls[i].y + balls[i].radius > max_y) {
      balls[i].y = max_y - balls[i].radius;
      balls[i].vy = -fixed_mul(balls[i].vy, RESTITUTION);
    }
  }

  for (int i = 0; i < MAX_BALLS; i++) {
    if (!balls[i].active)
      continue;

    for (int j = i + 1; j < MAX_BALLS; j++) {
      if (!balls[j].active)
        continue;

      fixed_t dx = balls[j].x - balls[i].x;
      fixed_t dy = balls[j].y - balls[i].y;

      int32_t idx = FIXED_TO_INT(dx);
      int32_t idy = FIXED_TO_INT(dy);
      uint32_t dist_sq = (uint32_t)(idx * idx + idy * idy);

      int32_t min_dist = FIXED_TO_INT(balls[i].radius + balls[j].radius);
      uint32_t min_dist_sq = (uint32_t)(min_dist * min_dist);

      if (dist_sq < min_dist_sq && dist_sq > 0) {
        uint32_t dist = isqrt_u32(dist_sq);
        if (dist == 0)
          continue;

        fixed_t nx = fixed_div(dx, INT_TO_FIXED(dist));
        fixed_t ny = fixed_div(dy, INT_TO_FIXED(dist));

        fixed_t kx = balls[i].vx - balls[j].vx;
        fixed_t ky = balls[i].vy - balls[j].vy;
        fixed_t p = fixed_mul(kx, nx) + fixed_mul(ky, ny);

        if (p > 0) {
          fixed_t impulse = fixed_mul(p, RESTITUTION);
          balls[i].vx -= fixed_mul(impulse, nx);
          balls[i].vy -= fixed_mul(impulse, ny);
          balls[j].vx += fixed_mul(impulse, nx);
          balls[j].vy += fixed_mul(impulse, ny);
        }

        int32_t overlap = min_dist - dist;
        fixed_t sep_x = fixed_mul(INT_TO_FIXED(overlap / 2), nx);
        fixed_t sep_y = fixed_mul(INT_TO_FIXED(overlap / 2), ny);

        balls[i].x -= sep_x;
        balls[i].y -= sep_y;
        balls[j].x += sep_x;
        balls[j].y += sep_y;
      }
    }
  }
}

// ----------------------------------------------------------------------------
// 5. MAIN APPLICATION LOOP
// ----------------------------------------------------------------------------
int main(void) {
  uint32_t active_page = 0;

  bsp_puts(
      "[RV32IM Core] Continuous Top-Right Spawner Simulation Active...\n");

  init_physics();

  gfx_clear(0, COLOR_BLACK);
  gfx_clear(1, COLOR_BLACK);

  while (1) {
    if (bsp_key_avail()) {
      (void)bsp_getc();
      break;
    }

    uint32_t back_page = active_page ^ 1;

    gfx_clear(back_page, COLOR_BLACK);
    update_physics();
    draw_spawner_pipe(back_page, SPAWN_X, SPAWN_Y);

    for (int i = 0; i < MAX_BALLS; i++) {
      if (!balls[i].active)
        continue;
      int cx = FIXED_TO_INT(balls[i].x);
      int cy = FIXED_TO_INT(balls[i].y);
      int r = FIXED_TO_INT(balls[i].radius);
      draw_filled_circle(back_page, cx, cy, r, balls[i].color);
    }

    bsp_present_page((int)back_page);
    active_page = back_page;
  }

  bsp_puts("[RV32IM Core] Exiting, returning control to bootloader.\n");
  bsp_exit();
  return 0;
}