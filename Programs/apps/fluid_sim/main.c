/* ============================================================================
 * 2D EULERIAN WIND TUNNEL - OPTIMIZED RGB565 CFD SOLVER
 * ============================================================================
 * Target: Custom RV32IM Core (Bare-Metal)
 *
 * Optimizations & Upgrades:
 *  - Division-free Gauss-Seidel SOR solver via precomputed open_mask & sor_gain
 *  - O(1) pointer-swapping double buffers for u, v, and smoke (zero-copy)
 *  - 5 full 16-bit RGB565 visualization modes (Inferno, Vorticity, Pressure,
 *    Speed, Ink) with 256-entry LUTs & shift-only bilinear 160x100 upscaling
 *  - 4 interactive obstacle shapes (Cylinder, Airfoil, Square, Twin)
 *  - CLINT timer FPS HUD, Help overlay, and UART telemetry
 * ============================================================================
 */

#include "bsp.h"
#include <stdint.h>

/* --- GRID CONFIGURATION --- */
#define GW 80
#define GH 50
#define CELL_SCALE 4 /* 80 * 4 = 320, 50 * 4 = 200 */
#define NUM_CELLS (GW * GH)
#define IDX(x, y) (((y) * GW) + (x))

/* --- 10.6 FIXED-POINT CONFIGURATION --- */
#define FP_SHIFT 6
#define FP_ONE (1 << FP_SHIFT) /* 64 = 1.0 cell/frame */
#define OVER_RELAXATION 118    /* 1.84375 in Q10.6 */

/* --- RGB565 COLORS --- */
#define MAKE_RGB(r, g, b)                                                      \
  ((uint16_t)((((uint32_t)(r) & 0x1FU) << 11) |                                \
              (((uint32_t)(g) & 0x3FU) << 5) | ((uint32_t)(b) & 0x1FU)))

#define COLOR_WHITE      ((uint16_t)0xFFFF)
#define COLOR_BLACK      ((uint16_t)0x0000)
#define COLOR_OBS_FILL   MAKE_RGB(3, 10, 14)
#define COLOR_OBS_EDGE   MAKE_RGB(9, 26, 24)
#define COLOR_HUD_BG     MAKE_RGB(2, 4, 3)
#define COLOR_HUD_BORDER MAKE_RGB(0, 50, 28)
#define COLOR_YELLOW     MAKE_RGB(31, 63, 0)
#define COLOR_CYAN       MAKE_RGB(0, 63, 31)

#define NUM_VIEWS  5
#define NUM_SHAPES 4

/* --- SIMULATION STATE BUFFERS (DOUBLE-BUFFERED FOR O(1) SWAP) --- */
static int16_t u_buf[2][NUM_CELLS];
static int16_t v_buf[2][NUM_CELLS];
static int16_t smoke_buf[2][NUM_CELLS];

static int16_t *u = u_buf[0];
static int16_t *v = v_buf[0];
static int16_t *smoke = smoke_buf[0];
static int16_t *new_u = u_buf[1];
static int16_t *new_v = v_buf[1];
static int16_t *new_smoke = smoke_buf[1];

static int16_t pressure[NUM_CELLS];
static uint8_t is_solid[NUM_CELLS];
static uint8_t open_mask[NUM_CELLS]; /* bits 0..3: L, R, B, T open */
static int16_t sor_gain[NUM_CELLS];  /* Q12 precomputed OVER_RELAXATION/(64*s_tot) */
static uint8_t scalar_field[NUM_CELLS];

/* --- 256-ENTRY RGB565 PALETTE LUTS --- */
static uint16_t pal_inferno[256];
static uint16_t pal_vorticity[256];
static uint16_t pal_pressure[256];
static uint16_t pal_speed[256];
static uint16_t pal_ink[256];

static const char *const view_names[NUM_VIEWS] = {
    "Inferno",
    "Vorticity",
    "Pressure",
    "Speed",
    "Ink",
};

static const char *const shape_names[NUM_SHAPES] = {
    "Cylinder",
    "Airfoil",
    "Square",
    "Twin",
};

/* Runtime Tunable Parameters */
static int32_t g_inflow_speed = 140; /* ~2.18 cells/frame */
static int g_pressure_iters = 8;
static int g_view_mode = 0;     /* 0:Inferno, 1:Vort, 2:Pres, 3:Speed, 4:Ink */
static int g_obs_shape = 0;     /* 0:Cylinder, 1:Airfoil, 2:Square, 3:Twin */
static int g_smooth_render = 1; /* 1 = 160x100 bilinear upscale */
static int g_paused = 0;
static int g_show_hud = 1;
static int g_show_help = 0;

static int g_obstacle_radius = 6; /* 2..15 */
static int g_smoke_y = 24;
static int g_smoke_thickness = 2; /* 2 => 5 cells wide */
static uint32_t g_last_frame_ms = 0;

/* ============================================================================
 * PALETTE INITIALIZATION (256-STEP RGB565 GRADIENTS)
 * ============================================================================
 */
typedef struct {
  int pos;
  uint8_t r, g, b;
} ColorStop;

static void build_lut(uint16_t *lut, const ColorStop *stops, int count) {
  for (int i = 0; i < 256; i++) {
    int seg = 0;
    while (seg < count - 2 && i >= stops[seg + 1].pos)
      seg++;
    int range = stops[seg + 1].pos - stops[seg].pos;
    int off = i - stops[seg].pos;
    int r8 = stops[seg].r + ((stops[seg + 1].r - stops[seg].r) * off) / range;
    int g8 = stops[seg].g + ((stops[seg + 1].g - stops[seg].g) * off) / range;
    int b8 = stops[seg].b + ((stops[seg + 1].b - stops[seg].b) * off) / range;
    lut[i] = MAKE_RGB(r8 >> 3, g8 >> 2, b8 >> 3);
  }
}

static void init_palettes(void) {
  static const ColorStop s_inferno[] = {
      {0, 10, 12, 34},    {64, 92, 16, 110},   {136, 210, 54, 48},
      {200, 252, 168, 14}, {255, 255, 252, 210},
  };
  static const ColorStop s_vort[] = {
      {0, 0, 240, 255},   {64, 16, 90, 200},   {128, 12, 14, 24},
      {192, 220, 48, 96}, {255, 255, 220, 60},
  };
  static const ColorStop s_pres[] = {
      {0, 0, 0, 160},     {64, 0, 180, 255},   {128, 20, 235, 110},
      {192, 255, 210, 0}, {255, 240, 20, 20},
  };
  static const ColorStop s_speed[] = {
      {0, 18, 10, 48},    {72, 48, 84, 148},   {144, 32, 182, 140},
      {208, 180, 226, 48}, {255, 255, 250, 140},
  };
  static const ColorStop s_ink[] = {
      {0, 255, 255, 255}, {255, 12, 14, 18},
  };

  build_lut(pal_inferno, s_inferno, 5);
  build_lut(pal_vorticity, s_vort, 5);
  build_lut(pal_pressure, s_pres, 5);
  build_lut(pal_speed, s_speed, 5);
  build_lut(pal_ink, s_ink, 2);
}

/* ============================================================================
 * EMBEDDED 5x7 BITMAP FONT ENGINE & HELPERS
 * ============================================================================
 */
static const uint8_t font5x7[95][5] = {
    {0x00, 0x00, 0x00, 0x00, 0x00}, {0x00, 0x00, 0x5F, 0x00, 0x00},
    {0x00, 0x07, 0x00, 0x07, 0x00}, {0x14, 0x7F, 0x14, 0x7F, 0x14},
    {0x24, 0x2A, 0x7F, 0x2A, 0x12}, {0x23, 0x13, 0x08, 0x64, 0x62},
    {0x36, 0x49, 0x55, 0x22, 0x50}, {0x00, 0x05, 0x03, 0x00, 0x00},
    {0x00, 0x1C, 0x22, 0x41, 0x00}, {0x00, 0x41, 0x22, 0x1C, 0x00},
    {0x14, 0x08, 0x3E, 0x08, 0x14}, {0x08, 0x08, 0x3E, 0x08, 0x08},
    {0x00, 0x50, 0x30, 0x00, 0x00}, {0x08, 0x08, 0x08, 0x08, 0x08},
    {0x00, 0x60, 0x60, 0x00, 0x00}, {0x20, 0x10, 0x08, 0x04, 0x02},
    {0x3E, 0x51, 0x49, 0x45, 0x3E}, {0x00, 0x42, 0x7F, 0x40, 0x00},
    {0x42, 0x61, 0x51, 0x49, 0x46}, {0x21, 0x41, 0x45, 0x4B, 0x31},
    {0x18, 0x14, 0x12, 0x7F, 0x10}, {0x27, 0x45, 0x45, 0x45, 0x39},
    {0x3C, 0x4A, 0x49, 0x49, 0x30}, {0x01, 0x71, 0x09, 0x05, 0x03},
    {0x36, 0x49, 0x49, 0x49, 0x36}, {0x06, 0x49, 0x49, 0x29, 0x1E},
    {0x00, 0x36, 0x36, 0x00, 0x00}, {0x00, 0x56, 0x36, 0x00, 0x00},
    {0x08, 0x14, 0x22, 0x41, 0x00}, {0x14, 0x14, 0x14, 0x14, 0x14},
    {0x00, 0x41, 0x22, 0x14, 0x08}, {0x02, 0x01, 0x51, 0x09, 0x06},
    {0x32, 0x49, 0x79, 0x41, 0x3E}, {0x7E, 0x11, 0x11, 0x11, 0x7E},
    {0x7F, 0x49, 0x49, 0x49, 0x36}, {0x3E, 0x41, 0x41, 0x41, 0x22},
    {0x7F, 0x41, 0x41, 0x22, 0x1C}, {0x7F, 0x49, 0x49, 0x49, 0x41},
    {0x7F, 0x09, 0x09, 0x09, 0x01}, {0x3E, 0x41, 0x49, 0x49, 0x7A},
    {0x7F, 0x08, 0x08, 0x08, 0x7F}, {0x00, 0x41, 0x7F, 0x41, 0x00},
    {0x20, 0x40, 0x41, 0x3F, 0x01}, {0x7F, 0x08, 0x14, 0x22, 0x41},
    {0x7F, 0x40, 0x40, 0x40, 0x40}, {0x7F, 0x02, 0x0C, 0x02, 0x7F},
    {0x7F, 0x04, 0x08, 0x10, 0x7F}, {0x3E, 0x41, 0x41, 0x41, 0x3E},
    {0x7F, 0x09, 0x09, 0x09, 0x06}, {0x3E, 0x41, 0x51, 0x21, 0x5E},
    {0x7F, 0x09, 0x19, 0x29, 0x46}, {0x46, 0x49, 0x49, 0x49, 0x31},
    {0x01, 0x01, 0x7F, 0x01, 0x01}, {0x3F, 0x40, 0x40, 0x40, 0x3F},
    {0x1F, 0x20, 0x40, 0x20, 0x1F}, {0x3F, 0x40, 0x38, 0x40, 0x3F},
    {0x63, 0x14, 0x08, 0x14, 0x63}, {0x07, 0x08, 0x70, 0x08, 0x07},
    {0x61, 0x51, 0x49, 0x45, 0x43}, {0x00, 0x7F, 0x41, 0x41, 0x00},
    {0x02, 0x04, 0x08, 0x10, 0x20}, {0x00, 0x41, 0x41, 0x7F, 0x00},
    {0x04, 0x02, 0x01, 0x02, 0x04}, {0x40, 0x40, 0x40, 0x40, 0x40},
    {0x00, 0x01, 0x02, 0x04, 0x00}, {0x20, 0x54, 0x54, 0x54, 0x78},
    {0x7F, 0x48, 0x44, 0x44, 0x38}, {0x38, 0x44, 0x44, 0x44, 0x20},
    {0x38, 0x44, 0x44, 0x48, 0x7F}, {0x38, 0x54, 0x54, 0x54, 0x18},
    {0x08, 0x7E, 0x09, 0x01, 0x02}, {0x0C, 0x52, 0x52, 0x52, 0x3E},
    {0x7F, 0x08, 0x04, 0x04, 0x78}, {0x00, 0x44, 0x7D, 0x40, 0x00},
    {0x20, 0x40, 0x44, 0x3D, 0x00}, {0x7F, 0x10, 0x28, 0x44, 0x00},
    {0x00, 0x41, 0x7F, 0x40, 0x00}, {0x7C, 0x04, 0x18, 0x04, 0x78},
    {0x7C, 0x08, 0x04, 0x04, 0x78}, {0x38, 0x44, 0x44, 0x44, 0x38},
    {0x7C, 0x14, 0x14, 0x14, 0x08}, {0x08, 0x14, 0x14, 0x18, 0x7C},
    {0x7C, 0x08, 0x04, 0x04, 0x08}, {0x48, 0x54, 0x54, 0x54, 0x20},
    {0x04, 0x3F, 0x44, 0x40, 0x20}, {0x3C, 0x40, 0x40, 0x20, 0x7C},
    {0x1C, 0x20, 0x40, 0x20, 0x1C}, {0x3C, 0x40, 0x30, 0x40, 0x3C},
    {0x44, 0x28, 0x10, 0x28, 0x44}, {0x0C, 0x50, 0x50, 0x50, 0x3C},
    {0x44, 0x64, 0x54, 0x4C, 0x44}, {0x00, 0x08, 0x36, 0x41, 0x00},
    {0x00, 0x00, 0x7F, 0x00, 0x00}, {0x00, 0x41, 0x36, 0x08, 0x00},
    {0x08, 0x08, 0x2A, 0x1C, 0x08},
};

static inline void put_pixel(int page, int x, int y, uint16_t color) {
  if ((uint32_t)x < SCREEN_WIDTH && (uint32_t)y < SCREEN_HEIGHT)
    bsp_vram_page(page)[(y * SCREEN_WIDTH) + x] = color;
}

static void fill_rect(int page, int x, int y, int w, int h, uint16_t color) {
  volatile uint16_t *vram = bsp_vram_page(page);
  for (int j = 0; j < h; j++) {
    int py = y + j;
    if (py < 0 || py >= SCREEN_HEIGHT)
      continue;
    for (int i = 0; i < w; i++) {
      int px = x + i;
      if (px >= 0 && px < SCREEN_WIDTH)
        vram[(py * SCREEN_WIDTH) + px] = color;
    }
  }
}

static void draw_char(int page, char c, int x, int y, uint16_t color) {
  if (c < 32 || c > 126)
    return;
  const uint8_t *glyph = font5x7[c - 32];
  for (int col = 0; col < 5; col++) {
    uint8_t line = glyph[col];
    for (int row = 0; row < 7; row++) {
      if (line & (1 << row))
        put_pixel(page, x + col, y + row, color);
    }
  }
}

static void draw_text(int page, const char *str, int x, int y, uint16_t color) {
  int cur_x = x;
  while (*str) {
    draw_char(page, *str++, cur_x, y, color);
    cur_x += 6;
  }
}

static char *append_str(char *dst, const char *src) {
  while (*src)
    *dst++ = *src++;
  *dst = '\0';
  return dst;
}

static char *append_uint(char *dst, uint32_t val) {
  char tmp[12];
  int n = 0;
  if (val == 0) {
    *dst++ = '0';
    *dst = '\0';
    return dst;
  }
  while (val > 0) {
    tmp[n++] = (char)('0' + (val % 10U));
    val /= 10U;
  }
  while (n > 0)
    *dst++ = tmp[--n];
  *dst = '\0';
  return dst;
}

/* ============================================================================
 * DYNAMIC GEOMETRY & PRECOMPUTED SOLVER MASKS (4 SHAPES)
 * ============================================================================
 */
static inline int iabs(int v) { return (v < 0) ? -v : v; }

static void update_obstacle_geometry(void) {
  for (int i = 0; i < NUM_CELLS; i++) {
    is_solid[i] = 0;
    open_mask[i] = 0;
    sor_gain[i] = 0;
  }

  /* Top and Bottom Boundary Walls */
  for (int x = 0; x < GW; x++) {
    is_solid[IDX(x, 0)] = 1;
    is_solid[IDX(x, GH - 1)] = 1;
  }

  int cx = 20;
  int cy = 24;
  int r = g_obstacle_radius;
  int r2 = r * r;

  for (int y = 1; y < GH - 1; y++) {
    for (int x = 2; x < GW - 2; x++) {
      int hit = 0;
      int dx = x - cx;
      int dy = y - cy;

      if (g_obs_shape == 0) {
        /* 0: Cylinder */
        hit = (dx * dx + dy * dy <= r2);
      } else if (g_obs_shape == 1) {
        /* 1: Streamlined Airfoil (leading edge at cx-r, trailing tail at cx+2r) */
        int tx = x - (cx - r);
        int chord = r * 3;
        if (tx >= 0 && tx <= chord) {
          int half_t = (r * (chord - tx) * 10) / (chord * 9);
          if (tx < r)
            half_t = (half_t * (tx + 2)) / (r + 1);
          if (half_t < 1)
            half_t = 1;
          /* Slight camber */
          int camber = -(tx * (chord - tx)) / (chord * 3);
          hit = (iabs(dy - camber) <= half_t);
        }
      } else if (g_obs_shape == 2) {
        /* 2: Bluff Square */
        hit = (iabs(dx) <= r && iabs(dy) <= r);
      } else {
        /* 3: Twin Cylinders */
        int sr = (r * 2) / 3;
        if (sr < 2) sr = 2;
        int sr2 = sr * sr;
        int dy1 = y - (cy - sr - 2);
        int dy2 = y - (cy + sr + 2);
        hit = ((dx * dx + dy1 * dy1 <= sr2) || (dx * dx + dy2 * dy2 <= sr2));
      }

      if (hit) {
        int idx = IDX(x, y);
        is_solid[idx] = 1;
        u[idx] = 0;
        v[idx] = 0;
        smoke[idx] = 0;
      }
    }
  }

  /* Precompute open_mask and division-free SOR gain for interior cells */
  for (int y = 1; y < GH - 1; y++) {
    int idx = y * GW + 1;
    for (int x = 1; x < GW - 1; x++, idx++) {
      if (is_solid[idx])
        continue;
      int s_l = (x > 1 && !is_solid[idx - 1]) ? 1 : 0;
      int s_r = !is_solid[idx + 1] ? 1 : 0;
      int s_b = !is_solid[idx - GW] ? 1 : 0;
      int s_t = !is_solid[idx + GW] ? 1 : 0;
      int s_tot = s_l + s_r + s_b + s_t;
      if (s_tot == 0)
        continue;

      open_mask[idx] = (uint8_t)(s_l | (s_r << 1) | (s_b << 2) | (s_t << 3));
      sor_gain[idx] = (int16_t)((OVER_RELAXATION << 6) / s_tot); /* Q12 */
    }
  }
}

static void init_fluid_scene(void) {
  for (int i = 0; i < NUM_CELLS; i++) {
    u[i] = 0;
    v[i] = 0;
    new_u[i] = 0;
    new_v[i] = 0;
    smoke[i] = 0;
    new_smoke[i] = 0;
    pressure[i] = 0;
  }
  update_obstacle_geometry();
}

/* ============================================================================
 * EULERIAN FLUID SOLVER (PURE NAVIER-STOKES, ZERO INNER-LOOP DIVIDES)
 * ============================================================================
 */
static void inject_inflow(void) {
  int y_min = g_smoke_y - g_smoke_thickness;
  int y_max = g_smoke_y + g_smoke_thickness;
  if (y_min < 1) y_min = 1;
  if (y_max > GH - 2) y_max = GH - 2;

  for (int y = 1; y < GH - 1; y++) {
    u[IDX(1, y)] = (int16_t)g_inflow_speed;
    u[IDX(2, y)] = (int16_t)g_inflow_speed;
    v[IDX(1, y)] = 0;
    if (y >= y_min && y <= y_max) {
      smoke[IDX(1, y)] = FP_ONE;
      smoke[IDX(2, y)] = FP_ONE;
    }
  }
}

static void solve_incompressibility(void) {
  uint32_t *p32 = (uint32_t *)pressure;
  for (int i = 0; i < NUM_CELLS / 2; i++)
    p32[i] = 0;

  for (int iter = 0; iter < g_pressure_iters; iter++) {
    for (int y = 1; y < GH - 1; y++)
      u[IDX(1, y)] = (int16_t)g_inflow_speed;

    for (int y = 1; y < GH - 1; y++) {
      int idx = y * GW + 1;
      for (int x = 1; x < GW - 1; x++, idx++) {
        uint8_t mask = open_mask[idx];
        if (!mask)
          continue;

        int32_t div = (u[idx + 1] - u[idx]) + (v[idx + GW] - v[idx]);
        int32_t p = (-div * (int32_t)sor_gain[idx]) >> 12;

        pressure[idx] = (int16_t)(pressure[idx] + p);

        if (mask & 1U) u[idx] = (int16_t)(u[idx] - p);
        if (mask & 2U) u[idx + 1] = (int16_t)(u[idx + 1] + p);
        if (mask & 4U) v[idx] = (int16_t)(v[idx] - p);
        if (mask & 8U) v[idx + GW] = (int16_t)(v[idx + GW] + p);
      }
    }

    for (int y = 1; y < GH - 1; y++) {
      u[IDX(GW - 1, y)] = u[IDX(GW - 2, y)];
      v[IDX(GW - 1, y)] = v[IDX(GW - 2, y)];
    }
  }
}

static inline int16_t sample_bilinear(const int16_t *field, int fp_x, int fp_y) {
  int x0 = fp_x >> FP_SHIFT;
  int y0 = fp_y >> FP_SHIFT;
  int fx, fy;

  if (x0 < 0) {
    x0 = 0;
    fx = 0;
  } else if (x0 > GW - 2) {
    x0 = GW - 2;
    fx = FP_ONE;
  } else {
    fx = fp_x - (x0 << FP_SHIFT);
  }

  if (y0 < 0) {
    y0 = 0;
    fy = 0;
  } else if (y0 > GH - 2) {
    y0 = GH - 2;
    fy = FP_ONE;
  } else {
    fy = fp_y - (y0 << FP_SHIFT);
  }

  int idx = IDX(x0, y0);
  int s00 = field[idx];
  int s10 = field[idx + 1];
  int s01 = field[idx + GW];
  int s11 = field[idx + GW + 1];

  int top_row = s00 + ((((s10 - s00) * fx) + (FP_ONE >> 1)) >> FP_SHIFT);
  int bot_row = s01 + ((((s11 - s01) * fx) + (FP_ONE >> 1)) >> FP_SHIFT);
  return (int16_t)(top_row + ((((bot_row - top_row) * fy) + (FP_ONE >> 1)) >> FP_SHIFT));
}

static void advect_fields(void) {
  for (int y = 1; y < GH - 1; y++) {
    int idx = y * GW + 2;
    for (int x = 2; x < GW; x++, idx++) {
      if (is_solid[idx] || is_solid[idx - 1]) {
        new_u[idx] = 0;
        continue;
      }
      int avg_v = (v[idx - 1] + v[idx] + v[idx - 1 + GW] + v[idx + GW]) >> 2;
      new_u[idx] = sample_bilinear(u, (x << FP_SHIFT) - u[idx],
                                      (y << FP_SHIFT) - avg_v);
    }
  }

  for (int y = 1; y < GH - 1; y++) {
    int idx = y * GW + 1;
    for (int x = 1; x < GW - 1; x++, idx++) {
      if (is_solid[idx] || is_solid[idx - GW]) {
        new_v[idx] = 0;
        continue;
      }
      int avg_u = (u[idx - GW] + u[idx + 1 - GW] + u[idx] + u[idx + 1]) >> 2;
      new_v[idx] = sample_bilinear(v, (x << FP_SHIFT) - avg_u,
                                      (y << FP_SHIFT) - v[idx]);
    }
  }

  for (int y = 1; y < GH - 1; y++) {
    int idx = y * GW + 1;
    for (int x = 1; x < GW - 1; x++, idx++) {
      if (is_solid[idx]) {
        new_smoke[idx] = 0;
        continue;
      }
      int center_u = (u[idx] + u[idx + 1]) >> 1;
      int center_v = (v[idx] + v[idx + GW]) >> 1;
      new_smoke[idx] = sample_bilinear(smoke, (x << FP_SHIFT) - center_u,
                                              (y << FP_SHIFT) - center_v);
    }
  }

  /* O(1) zero-copy pointer swap */
  int16_t *tmp = u; u = new_u; new_u = tmp;
  tmp = v; v = new_v; new_v = tmp;
  tmp = smoke; smoke = new_smoke; new_smoke = tmp;
}

/* ============================================================================
 * SCALAR FIELD EXTRACTION & RGB565 BILINEAR RENDERING
 * ============================================================================
 */
static const uint16_t *build_scalar_field(void) {
  const uint16_t *pal = pal_inferno;
  if (g_view_mode == 1) pal = pal_vorticity;
  else if (g_view_mode == 2) pal = pal_pressure;
  else if (g_view_mode == 3) pal = pal_speed;
  else if (g_view_mode == 4) pal = pal_ink;

  const int32_t spd_scale = (255 << 8) / (g_inflow_speed + 40);

  for (int y = 0; y < GH; y++) {
    int idx = y * GW;
    for (int x = 0; x < GW; x++, idx++) {
      if (is_solid[idx]) {
        scalar_field[idx] = 0;
        continue;
      }
      int val = 0;
      if (g_view_mode == 0 || g_view_mode == 4) {
        /* Smoke concentration: 0..FP_ONE (64) -> 0..255 */
        val = smoke[idx] << 2;
      } else if (g_view_mode == 1) {
        /* Vorticity (curl): centered at 128 */
        int dvdx = (x > 0 && x < GW - 1) ? (v[idx + 1] - v[idx - 1]) : 0;
        int dudy = (y > 0 && y < GH - 1) ? (u[idx + GW] - u[idx - GW]) : 0;
        val = 128 + ((dvdx - dudy) >> 1);
      } else if (g_view_mode == 2) {
        /* Pressure: centered at 128 */
        val = 128 + (pressure[idx] * 4);
      } else {
        /* Speed magnitude: octagonal approx |u| + |v|, zero divides */
        int au = iabs(u[idx]);
        int av = iabs(v[idx]);
        int spd = (au > av) ? (au + (av >> 1)) : (av + (au >> 1));
        val = (spd * spd_scale) >> 8;
      }
      if (val < 0) val = 0;
      if (val > 255) val = 255;
      scalar_field[idx] = (uint8_t)val;
    }
  }
  return pal;
}

static void render_fluid_frame(int page) {
  const uint16_t *pal = build_scalar_field();
  volatile uint32_t *vram32 = (volatile uint32_t *)bsp_vram_page(page);
  const int stride32 = SCREEN_WIDTH / 2;

  for (int gy = 0; gy < GH; gy++) {
    int row_base = gy * GW;
    volatile uint32_t *r0 = vram32 + (gy * CELL_SCALE) * stride32;
    volatile uint32_t *r1 = r0 + stride32;
    volatile uint32_t *r2 = r1 + stride32;
    volatile uint32_t *r3 = r2 + stride32;

    for (int gx = 0; gx < GW; gx++, r0 += 2, r1 += 2, r2 += 2, r3 += 2) {
      int idx = row_base + gx;

      if (is_solid[idx]) {
        uint16_t oc = COLOR_OBS_FILL;
        if (gy > 0 && gy < GH - 1 &&
            ((gx > 0 && !is_solid[idx - 1]) ||
             (gx < GW - 1 && !is_solid[idx + 1]) ||
             !is_solid[idx - GW] || !is_solid[idx + GW])) {
          oc = COLOR_OBS_EDGE;
        }
        uint32_t oc32 = ((uint32_t)oc << 16) | (uint32_t)oc;
        r0[0] = oc32; r0[1] = oc32;
        r1[0] = oc32; r1[1] = oc32;
        r2[0] = oc32; r2[1] = oc32;
        r3[0] = oc32; r3[1] = oc32;
      } else if (g_smooth_render) {
        int s00 = scalar_field[idx];
        int s10 = (gx + 1 < GW && !is_solid[idx + 1]) ? scalar_field[idx + 1] : s00;
        int s01 = (gy + 1 < GH && !is_solid[idx + GW]) ? scalar_field[idx + GW] : s00;
        int s11 = (gx + 1 < GW && gy + 1 < GH && !is_solid[idx + GW + 1])
                      ? scalar_field[idx + GW + 1]
                      : s00;

        uint16_t c00 = pal[s00];
        uint16_t c10 = pal[(s00 + s10) >> 1];
        uint16_t c01 = pal[(s00 + s01) >> 1];
        uint16_t c11 = pal[(s00 + s10 + s01 + s11) >> 2];

        uint32_t tl = ((uint32_t)c00 << 16) | (uint32_t)c00;
        uint32_t tr = ((uint32_t)c10 << 16) | (uint32_t)c10;
        uint32_t bl = ((uint32_t)c01 << 16) | (uint32_t)c01;
        uint32_t br = ((uint32_t)c11 << 16) | (uint32_t)c11;

        r0[0] = tl; r0[1] = tr;
        r1[0] = tl; r1[1] = tr;
        r2[0] = bl; r2[1] = br;
        r3[0] = bl; r3[1] = br;
      } else {
        uint16_t c = pal[scalar_field[idx]];
        uint32_t c32 = ((uint32_t)c << 16) | (uint32_t)c;
        r0[0] = c32; r0[1] = c32;
        r1[0] = c32; r1[1] = c32;
        r2[0] = c32; r2[1] = c32;
        r3[0] = c32; r3[1] = c32;
      }
    }
  }

  /* Top HUD Status Bar */
  if (g_show_hud) {
    fill_rect(page, 0, 0, SCREEN_WIDTH, 11, COLOR_HUD_BG);
    char line[52];
    char *p = line;
    p = append_str(p, view_names[g_view_mode]);
    p = append_str(p, " ");
    p = append_str(p, shape_names[g_obs_shape]);
    if (g_last_frame_ms > 0) {
      p = append_str(p, " ");
      p = append_uint(p, 1000U / g_last_frame_ms);
      p = append_str(p, "fps");
    }
    p = append_str(p, " IT:");
    p = append_uint(p, (uint32_t)g_pressure_iters);
    p = append_str(p, " SP:");
    p = append_uint(p, (uint32_t)g_inflow_speed);
    draw_text(page, line, 4, 2, COLOR_WHITE);
    draw_text(page, "[H]HELP", 272, 2, COLOR_CYAN);
  }

  /* Help Overlay */
  if (g_show_help) {
    fill_rect(page, 26, 20, 268, 162, COLOR_HUD_BG);
    for (int i = 0; i < 268; i++) {
      put_pixel(page, 26 + i, 20, COLOR_HUD_BORDER);
      put_pixel(page, 26 + i, 181, COLOR_HUD_BORDER);
    }
    for (int j = 0; j < 162; j++) {
      put_pixel(page, 26, 20 + j, COLOR_HUD_BORDER);
      put_pixel(page, 293, 20 + j, COLOR_HUD_BORDER);
    }
    draw_text(page, "-- RGB565 WIND TUNNEL CFD --", 46, 28, COLOR_CYAN);
    draw_text(page, "[V]     : VIEW MODE (5 RGB565)", 36, 44, COLOR_YELLOW);
    draw_text(page, "[B]     : OBSTACLE SHAPE (4)", 36, 56, COLOR_YELLOW);
    draw_text(page, "[F]     : SMOOTH / BLOCKY", 36, 68, COLOR_WHITE);
    draw_text(page, "[W]/[S] : SMOKE Y-POSITION", 36, 80, COLOR_WHITE);
    draw_text(page, "[T]/[G] : SMOKE THICKNESS (+/-)", 36, 92, COLOR_WHITE);
    draw_text(page, "[O]/[L] : OBSTACLE SIZE (+/-)", 36, 104, COLOR_WHITE);
    draw_text(page, "[I]/[K] : PRESSURE ITERS (+/-2)", 36, 116, COLOR_WHITE);
    draw_text(page, "[+]/[-] : WIND SPEED (+/-)", 36, 128, COLOR_WHITE);
    draw_text(page, "[SPACE] : PAUSE   [X] : HUD", 36, 140, COLOR_WHITE);
    draw_text(page, "[R]     : RESET   [Q] : QUIT", 36, 152, COLOR_WHITE);
    draw_text(page, "PRESS [H] TO CLOSE", 96, 166, COLOR_CYAN);
  }
}

static void print_telemetry(void) {
  char buf[128];
  char *p = buf;
  p = append_str(p, "[CFD] view=");
  p = append_str(p, view_names[g_view_mode]);
  p = append_str(p, " obs=");
  p = append_str(p, shape_names[g_obs_shape]);
  p = append_str(p, g_smooth_render ? " smooth=1" : " smooth=0");
  p = append_str(p, " iter=");
  p = append_uint(p, (uint32_t)g_pressure_iters);
  p = append_str(p, " spd=");
  p = append_uint(p, (uint32_t)g_inflow_speed);
  p = append_str(p, " frame=");
  p = append_uint(p, g_last_frame_ms);
  p = append_str(p, "ms fps=");
  p = append_uint(p, g_last_frame_ms > 0 ? (1000U / g_last_frame_ms) : 0U);
  p = append_str(p, "\n");
  bsp_puts(buf);
}

/* ============================================================================
 * MAIN ENTRY POINT
 * ============================================================================
 */
int main(void) {
  init_palettes();
  init_fluid_scene();
  bsp_set_vsync(0);
  bsp_set_page(0);

  bsp_puts("\n=== Risk-V RGB565 Eulerian Wind Tunnel CFD ===\n");
  bsp_puts("Keys: V view, B shape, F smooth, WASD/WS smoke, O/L size, I/K iters, +/- speed, Space pause, H help, Q quit\n");

  uint32_t active_page = 0;
  uint32_t frame_count = 0;

  while (1) {
    if (bsp_key_avail()) {
      char key = bsp_try_getc();
      if (key == 'v' || key == 'V') {
        g_view_mode = (g_view_mode + 1) % NUM_VIEWS;
        print_telemetry();
      } else if (key == 'b' || key == 'B') {
        g_obs_shape = (g_obs_shape + 1) % NUM_SHAPES;
        update_obstacle_geometry();
        print_telemetry();
      } else if (key == 'f' || key == 'F') {
        g_smooth_render = !g_smooth_render;
        print_telemetry();
      } else if (key == ' ') {
        g_paused = !g_paused;
      } else if (key == 'x' || key == 'X') {
        g_show_hud = !g_show_hud;
      } else if (key == 'h' || key == 'H') {
        g_show_help = !g_show_help;
      } else if (key == 'w' || key == 'W') {
        if (g_smoke_y > 3) g_smoke_y--;
      } else if (key == 's' || key == 'S') {
        if (g_smoke_y < GH - 4) g_smoke_y++;
      } else if (key == 't' || key == 'T') {
        if (g_smoke_thickness < 8) g_smoke_thickness++;
      } else if (key == 'g' || key == 'G') {
        if (g_smoke_thickness > 0) g_smoke_thickness--;
      } else if (key == 'o' || key == 'O') {
        if (g_obstacle_radius < 15) {
          g_obstacle_radius++;
          update_obstacle_geometry();
        }
      } else if (key == 'l' || key == 'L') {
        if (g_obstacle_radius > 2) {
          g_obstacle_radius--;
          update_obstacle_geometry();
        }
      } else if (key == 'i' || key == 'I') {
        if (g_pressure_iters < 50) g_pressure_iters += 2;
      } else if (key == 'k' || key == 'K') {
        if (g_pressure_iters > 2) g_pressure_iters -= 2;
      } else if (key == '+' || key == '=') {
        g_inflow_speed += 20;
      } else if (key == '-' || key == '_') {
        if (g_inflow_speed > 40) g_inflow_speed -= 20;
      } else if (key == 'r' || key == 'R') {
        init_fluid_scene();
      } else if (key == 27 || key == 'q' || key == 'Q') {
        break;
      }
    }

    uint32_t t0 = bsp_time_ms();
    if (!g_paused) {
      inject_inflow();
      solve_incompressibility();
      advect_fields();
    }

    uint32_t back_page = active_page ^ 1U;
    render_fluid_frame((int)back_page);
    bsp_present_page((int)back_page);
    active_page = back_page;

    g_last_frame_ms = bsp_time_ms() - t0;
    if (frame_count == 0 || (frame_count % 30U) == 0U)
      print_telemetry();
    frame_count++;
  }

  bsp_exit();
  return 0;
}
