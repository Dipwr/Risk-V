/* ============================================================================
 * RV32IM BARE-METAL MANDELBROT & JULIA SET EXPLORER (16-BIT RGB565)
 * ============================================================================
 * Features:
 *   - Q10.22 fixed-point math (~45,000x zoom depth) using RV32IM 64-bit mul
 *   - True smooth fractional escape-time coloring (zero banding) via log2 LUT
 *   - 6 full 16-bit RGB565 palettes (2048-entry LUT) with instant recoloring
 *   - Live smooth palette cycling animation (Space)
 *   - Interactive Mandelbrot <-> Julia mode + 6 presets + live c nudging
 *   - 2x2 SSAA anti-aliasing, compact HUD bar, Help overlay, UART telemetry
 * ============================================================================
 */

#include "bsp.h"
#include <stdint.h>

#define MAKE_RGB565(r, g, b)                                                   \
  ((uint16_t)((((uint32_t)(r) & 0x1FU) << 11) |                                \
              (((uint32_t)(g) & 0x3FU) << 5) | ((uint32_t)(b) & 0x1FU)))

#define COLOR_BLACK  MAKE_RGB565(0, 0, 0)
#define COLOR_WHITE  MAKE_RGB565(31, 63, 31)
#define COLOR_CYAN   MAKE_RGB565(0, 63, 31)
#define COLOR_YELLOW MAKE_RGB565(31, 63, 0)
#define COLOR_GRAY   MAKE_RGB565(5, 10, 5)
#define COLOR_HUD_BG MAKE_RGB565(2, 4, 3)

// ----------------------------------------------------------------------------
// FIXED-POINT MATH ENGINE (Q10.22)
// ----------------------------------------------------------------------------
#define FIXED_SHIFT  22
#define FIXED_ONE    (1 << FIXED_SHIFT)
#define ESCAPE_BOUND (16 << FIXED_SHIFT) /* |z|^2 > 16  =>  |z| > 4 */

static inline int32_t fix_mul(int32_t a, int32_t b) {
  return (int32_t)(((int64_t)a * (int64_t)b) >> FIXED_SHIFT);
}

/* round(256 * log2(1 + m/256)) for m = 0..255 */
static const uint8_t log2_lut[256] = {
      0,   1,   3,   4,   6,   7,   9,  10,  11,  13,  14,  16,  17,  18,  20,  21,
     22,  24,  25,  26,  28,  29,  30,  32,  33,  34,  36,  37,  38,  40,  41,  42,
     44,  45,  46,  47,  49,  50,  51,  52,  54,  55,  56,  57,  59,  60,  61,  62,
     63,  65,  66,  67,  68,  69,  71,  72,  73,  74,  75,  77,  78,  79,  80,  81,
     82,  84,  85,  86,  87,  88,  89,  90,  92,  93,  94,  95,  96,  97,  98,  99,
    100, 102, 103, 104, 105, 106, 107, 108, 109, 110, 111, 112, 113, 114, 116, 117,
    118, 119, 120, 121, 122, 123, 124, 125, 126, 127, 128, 129, 130, 131, 132, 133,
    134, 135, 136, 137, 138, 139, 140, 141, 142, 143, 144, 145, 146, 147, 148, 149,
    150, 151, 152, 153, 154, 155, 155, 156, 157, 158, 159, 160, 161, 162, 163, 164,
    165, 166, 167, 168, 169, 169, 170, 171, 172, 173, 174, 175, 176, 177, 178, 178,
    179, 180, 181, 182, 183, 184, 185, 185, 186, 187, 188, 189, 190, 191, 192, 192,
    193, 194, 195, 196, 197, 198, 198, 199, 200, 201, 202, 203, 203, 204, 205, 206,
    207, 208, 208, 209, 210, 211, 212, 212, 213, 214, 215, 216, 216, 217, 218, 219,
    220, 220, 221, 222, 223, 224, 224, 225, 226, 227, 228, 228, 229, 230, 231, 231,
    232, 233, 234, 234, 235, 236, 237, 238, 238, 239, 240, 241, 241, 242, 243, 244,
    244, 245, 246, 247, 247, 248, 249, 249, 250, 251, 252, 252, 253, 254, 255, 255,
};

/* Fixed-point cosine helper: angle 0..2047 -> output -256..256 */
static int integer_cos_2048(int angle) {
  int x = (angle & 2047) >> 1; /* map to 0..1023 */
  if (x < 256)
    return 256 - ((x * x) >> 6);
  if (x < 512) {
    int dx = x - 256;
    return -((dx * dx) >> 6);
  }
  if (x < 768) {
    int dx = 512 - x;
    return -((dx * dx) >> 6);
  }
  int dx = 1024 - x;
  return 256 - ((dx * dx) >> 6);
}

// ----------------------------------------------------------------------------
// 2048-STEP FULL 16-BIT RGB565 PALETTE SYSTEM
// ----------------------------------------------------------------------------
#define PALETTE_SIZE 2048
#define NUM_PALETTES 6

static uint16_t palette_lut[PALETTE_SIZE];
static uint16_t smooth_buf[PAGE_PIXELS]; /* Q10.6 smooth escape values; 0xFFFF = interior */

static const char *const palette_names[NUM_PALETTES] = {
    "Ultra",
    "Inferno",
    "Oceanic",
    "Cyber",
    "Sunset",
    "Spectrum",
};

typedef struct {
  int pos; /* 0..2048 */
  uint8_t r, g, b;
} PaletteStop;

static void build_stop_palette(const PaletteStop *stops, int count) {
  for (int i = 0; i < PALETTE_SIZE; i++) {
    int seg = 0;
    while (seg < count - 2 && i >= stops[seg + 1].pos)
      seg++;
    int range = stops[seg + 1].pos - stops[seg].pos;
    int offset = i - stops[seg].pos;
    int r8 = stops[seg].r + ((stops[seg + 1].r - stops[seg].r) * offset) / range;
    int g8 = stops[seg].g + ((stops[seg + 1].g - stops[seg].g) * offset) / range;
    int b8 = stops[seg].b + ((stops[seg + 1].b - stops[seg].b) * offset) / range;
    palette_lut[i] = MAKE_RGB565(r8 >> 3, g8 >> 2, b8 >> 3);
  }
}

static void init_palette(int palette_id) {
  static const PaletteStop p_ultra[] = {
      {0, 0, 7, 100},     {328, 32, 107, 203}, {860, 237, 255, 255},
      {1310, 255, 170, 0}, {1740, 0, 2, 0},     {2048, 0, 7, 100},
  };
  static const PaletteStop p_inferno[] = {
      {0, 6, 3, 18},      {410, 88, 16, 110},  {880, 198, 42, 62},
      {1350, 252, 152, 10}, {1720, 255, 250, 190}, {2048, 6, 3, 18},
  };
  static const PaletteStop p_oceanic[] = {
      {0, 2, 16, 48},     {450, 0, 92, 148},   {920, 20, 195, 165},
      {1380, 190, 240, 110}, {1740, 245, 255, 235}, {2048, 2, 16, 48},
  };
  static const PaletteStop p_cyber[] = {
      {0, 14, 6, 46},     {420, 140, 12, 145}, {900, 255, 45, 150},
      {1360, 0, 235, 255}, {1740, 240, 255, 255}, {2048, 14, 6, 46},
  };

  if (palette_id == 0) {
    build_stop_palette(p_ultra, 6);
  } else if (palette_id == 1) {
    build_stop_palette(p_inferno, 6);
  } else if (palette_id == 2) {
    build_stop_palette(p_oceanic, 6);
  } else if (palette_id == 3) {
    build_stop_palette(p_cyber, 6);
  } else if (palette_id == 4) {
    /* Sunset: smooth cosine warm/violet gradient */
    for (int i = 0; i < PALETTE_SIZE; i++) {
      int r8 = 138 + ((117 * integer_cos_2048(i)) >> 8);
      int g8 = 72 + ((72 * integer_cos_2048(i + 682)) >> 8);
      int b8 = 96 + ((88 * integer_cos_2048(i + 1365)) >> 8);
      palette_lut[i] = MAKE_RGB565(r8 >> 3, g8 >> 2, b8 >> 3);
    }
  } else {
    /* Spectrum: full 360-degree RGB565 rainbow wave */
    for (int i = 0; i < PALETTE_SIZE; i++) {
      int r8 = 128 + ((127 * integer_cos_2048(i)) >> 8);
      int g8 = 128 + ((127 * integer_cos_2048(i + 682)) >> 8);
      int b8 = 128 + ((127 * integer_cos_2048(i + 1365)) >> 8);
      palette_lut[i] = MAKE_RGB565(r8 >> 3, g8 >> 2, b8 >> 3);
    }
  }
}

// ----------------------------------------------------------------------------
// EMBEDDED 8x8 VGA FONT & GUI DRAWING ROUTINES
// ----------------------------------------------------------------------------
static const uint8_t font8x8_basic[95][8] = {
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x18, 0x3C, 0x3C, 0x18, 0x18, 0x00, 0x18, 0x00},
    {0x36, 0x36, 0x24, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x6C, 0x6C, 0xFE, 0x6C, 0xFE, 0x6C, 0x6C, 0x00},
    {0x18, 0x3E, 0x60, 0x3C, 0x06, 0x7C, 0x18, 0x00},
    {0x00, 0x63, 0x66, 0x0C, 0x18, 0x33, 0x63, 0x00},
    {0x38, 0x6C, 0x38, 0x76, 0xDC, 0xCC, 0x76, 0x00},
    {0x30, 0x30, 0x10, 0x20, 0x00, 0x00, 0x00, 0x00},
    {0x0C, 0x18, 0x30, 0x30, 0x30, 0x18, 0x0C, 0x00},
    {0x30, 0x18, 0x0C, 0x0C, 0x0C, 0x18, 0x30, 0x00},
    {0x00, 0x66, 0x3C, 0xFF, 0x3C, 0x66, 0x00, 0x00},
    {0x00, 0x18, 0x18, 0x7E, 0x18, 0x18, 0x00, 0x00},
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x18, 0x18, 0x30},
    {0x00, 0x00, 0x00, 0x7E, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x18, 0x18, 0x00},
    {0x00, 0x06, 0x0C, 0x18, 0x30, 0x60, 0x40, 0x00},
    {0x3C, 0x66, 0x6E, 0x76, 0x66, 0x66, 0x3C, 0x00},
    {0x18, 0x38, 0x18, 0x18, 0x18, 0x18, 0x7E, 0x00},
    {0x3C, 0x66, 0x06, 0x0C, 0x18, 0x30, 0x7E, 0x00},
    {0x3C, 0x66, 0x06, 0x1C, 0x06, 0x66, 0x3C, 0x00},
    {0x0C, 0x1C, 0x3C, 0x6C, 0xFE, 0x0C, 0x0C, 0x00},
    {0x7E, 0x60, 0x7C, 0x06, 0x06, 0x66, 0x3C, 0x00},
    {0x3C, 0x66, 0x60, 0x7C, 0x66, 0x66, 0x3C, 0x00},
    {0x7E, 0x66, 0x0C, 0x18, 0x18, 0x18, 0x18, 0x00},
    {0x3C, 0x66, 0x66, 0x3C, 0x66, 0x66, 0x3C, 0x00},
    {0x3C, 0x66, 0x66, 0x3E, 0x06, 0x66, 0x3C, 0x00},
    {0x00, 0x18, 0x18, 0x00, 0x18, 0x18, 0x00, 0x00},
    {0x00, 0x18, 0x18, 0x00, 0x18, 0x18, 0x30, 0x00},
    {0x06, 0x0C, 0x18, 0x30, 0x18, 0x0C, 0x06, 0x00},
    {0x00, 0x00, 0x7E, 0x00, 0x7E, 0x00, 0x00, 0x00},
    {0x60, 0x30, 0x18, 0x0C, 0x18, 0x30, 0x60, 0x00},
    {0x3C, 0x66, 0x0C, 0x18, 0x18, 0x00, 0x18, 0x00},
    {0x3C, 0x66, 0x6E, 0x6E, 0x60, 0x3E, 0x00, 0x00},
    {0x18, 0x3C, 0x66, 0x66, 0x7E, 0x66, 0x66, 0x00},
    {0xFC, 0x66, 0x66, 0x7C, 0x66, 0x66, 0xFC, 0x00},
    {0x3C, 0x66, 0x60, 0x60, 0x60, 0x66, 0x3C, 0x00},
    {0xF8, 0x6C, 0x66, 0x66, 0x66, 0x6C, 0xF8, 0x00},
    {0xFE, 0x60, 0x60, 0x7C, 0x60, 0x60, 0xFE, 0x00},
    {0xFE, 0x60, 0x60, 0x7C, 0x60, 0x60, 0x60, 0x00},
    {0x3C, 0x66, 0x60, 0x6E, 0x66, 0x66, 0x3E, 0x00},
    {0x66, 0x66, 0x66, 0x7E, 0x66, 0x66, 0x66, 0x00},
    {0x3C, 0x18, 0x18, 0x18, 0x18, 0x18, 0x3C, 0x00},
    {0x1E, 0x06, 0x06, 0x06, 0x06, 0x66, 0x3C, 0x00},
    {0x66, 0x6C, 0x78, 0x70, 0x78, 0x6C, 0x66, 0x00},
    {0x60, 0x60, 0x60, 0x60, 0x60, 0x60, 0xFE, 0x00},
    {0x63, 0x77, 0x7F, 0x6B, 0x63, 0x63, 0x63, 0x00},
    {0x66, 0x76, 0x7E, 0x6E, 0x66, 0x66, 0x66, 0x00},
    {0x3C, 0x66, 0x66, 0x66, 0x66, 0x66, 0x3C, 0x00},
    {0xFC, 0x66, 0x66, 0x7C, 0x60, 0x60, 0x60, 0x00},
    {0x3C, 0x66, 0x66, 0x66, 0x66, 0x3C, 0x0E, 0x00},
    {0xFC, 0x66, 0x66, 0x7C, 0x6C, 0x66, 0x66, 0x00},
    {0x3C, 0x66, 0x60, 0x3C, 0x06, 0x66, 0x3C, 0x00},
    {0x7E, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x00},
    {0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x3C, 0x00},
    {0x66, 0x66, 0x66, 0x66, 0x66, 0x3C, 0x18, 0x00},
    {0x63, 0x63, 0x63, 0x6B, 0x7F, 0x77, 0x36, 0x00},
    {0x66, 0x66, 0x3C, 0x18, 0x3C, 0x66, 0x66, 0x00},
    {0x66, 0x66, 0x66, 0x3C, 0x18, 0x18, 0x18, 0x00},
    {0xFE, 0x06, 0x0C, 0x18, 0x30, 0x60, 0xFE, 0x00},
    {0x3C, 0x30, 0x30, 0x30, 0x30, 0x30, 0x3C, 0x00},
    {0x00, 0x60, 0x30, 0x18, 0x0C, 0x06, 0x02, 0x00},
    {0x3C, 0x0C, 0x0C, 0x0C, 0x0C, 0x0C, 0x3C, 0x00},
    {0x10, 0x38, 0x6C, 0xC6, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xFF},
    {0x30, 0x18, 0x0C, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x00, 0x3C, 0x06, 0x3E, 0x66, 0x3E, 0x00},
    {0x60, 0x60, 0x7C, 0x66, 0x66, 0x66, 0x7C, 0x00},
    {0x00, 0x00, 0x3C, 0x66, 0x60, 0x66, 0x3C, 0x00},
    {0x06, 0x06, 0x3E, 0x66, 0x66, 0x66, 0x3E, 0x00},
    {0x00, 0x00, 0x3C, 0x66, 0x7E, 0x60, 0x3C, 0x00},
    {0x1C, 0x30, 0x7C, 0x30, 0x30, 0x30, 0x30, 0x00},
    {0x00, 0x00, 0x3E, 0x66, 0x66, 0x3E, 0x06, 0x3C},
    {0x60, 0x60, 0x7C, 0x66, 0x66, 0x66, 0x66, 0x00},
    {0x18, 0x00, 0x18, 0x18, 0x18, 0x18, 0x3C, 0x00},
    {0x0C, 0x00, 0x1C, 0x0C, 0x0C, 0x0C, 0x0C, 0x38},
    {0x60, 0x60, 0x66, 0x6C, 0x78, 0x6C, 0x66, 0x00},
    {0x38, 0x18, 0x18, 0x18, 0x18, 0x18, 0x3C, 0x00},
    {0x00, 0x00, 0x6C, 0xFE, 0xD6, 0xC6, 0xC6, 0x00},
    {0x00, 0x00, 0x7C, 0x66, 0x66, 0x66, 0x66, 0x00},
    {0x00, 0x00, 0x3C, 0x66, 0x66, 0x66, 0x3C, 0x00},
    {0x00, 0x00, 0x7C, 0x66, 0x66, 0x7C, 0x60, 0x60},
    {0x00, 0x00, 0x3E, 0x66, 0x66, 0x3E, 0x06, 0x06},
    {0x00, 0x00, 0x7C, 0x66, 0x60, 0x60, 0x60, 0x00},
    {0x00, 0x00, 0x3E, 0x60, 0x3C, 0x06, 0x7C, 0x00},
    {0x18, 0x18, 0x7E, 0x18, 0x18, 0x18, 0x0E, 0x00},
    {0x00, 0x00, 0x66, 0x66, 0x66, 0x66, 0x3E, 0x00},
    {0x00, 0x00, 0x66, 0x66, 0x66, 0x3C, 0x18, 0x00},
    {0x00, 0x00, 0xC6, 0xC6, 0xD6, 0xFE, 0x6C, 0x00},
    {0x00, 0x00, 0x66, 0x3C, 0x18, 0x3C, 0x66, 0x00},
    {0x00, 0x00, 0x66, 0x66, 0x66, 0x3E, 0x06, 0x3C},
    {0x00, 0x00, 0x7E, 0x0C, 0x18, 0x30, 0x7E, 0x00},
    {0x0E, 0x18, 0x18, 0x70, 0x18, 0x18, 0x0E, 0x00},
    {0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x00},
    {0x70, 0x18, 0x18, 0x0E, 0x18, 0x18, 0x70, 0x00},
    {0x3A, 0x5C, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
};

static void draw_filled_rect(int page, int x, int y, int w, int h,
                             uint16_t color) {
  volatile uint16_t *vram = bsp_vram_page(page);
  for (int dy = 0; dy < h; dy++) {
    int py = y + dy;
    if (py < 0 || py >= SCREEN_HEIGHT)
      continue;
    int row_offset = py * SCREEN_WIDTH;
    for (int dx = 0; dx < w; dx++) {
      int px = x + dx;
      if (px >= 0 && px < SCREEN_WIDTH) {
        vram[row_offset + px] = color;
      }
    }
  }
}

static void draw_char(int page, int x, int y, char c, uint16_t color) {
  if (c < 32 || c > 126)
    return;
  const uint8_t *glyph = font8x8_basic[c - 32];
  volatile uint16_t *vram = bsp_vram_page(page);

  for (int row = 0; row < 8; row++) {
    int py = y + row;
    if (py < 0 || py >= SCREEN_HEIGHT)
      continue;
    int row_offset = py * SCREEN_WIDTH;
    uint8_t bits = glyph[row];
    for (int col = 0; col < 8; col++) {
      int px = x + col;
      if (px >= 0 && px < SCREEN_WIDTH) {
        if (bits & (1U << (7 - col))) {
          vram[row_offset + px] = color;
        }
      }
    }
  }
}

static void draw_string(int page, int x, int y, const char *str,
                        uint16_t color) {
  int cur_x = x;
  while (*str) {
    draw_char(page, cur_x, y, *str, color);
    cur_x += 8;
    str++;
  }
}

static void draw_crosshair(int page) {
  volatile uint16_t *vram = bsp_vram_page(page);
  int cx = SCREEN_WIDTH / 2;
  int cy = SCREEN_HEIGHT / 2;
  for (int d = -4; d <= 4; d++) {
    if (d == 0)
      continue;
    vram[cy * SCREEN_WIDTH + (cx + d)] ^= 0xFFFFU;
    vram[(cy + d) * SCREEN_WIDTH + cx] ^= 0xFFFFU;
  }
}

// ----------------------------------------------------------------------------
// SMALL FORMATTING HELPERS (NO PRINTF BLOAT)
// ----------------------------------------------------------------------------
static char *append_str(char *dst, const char *src) {
  while (*src)
    *dst++ = *src++;
  *dst = '\0';
  return dst;
}

static char *append_uint(char *dst, uint32_t v) {
  char tmp[12];
  int n = 0;
  if (v == 0) {
    *dst++ = '0';
    *dst = '\0';
    return dst;
  }
  while (v > 0) {
    tmp[n++] = (char)('0' + (v % 10U));
    v /= 10U;
  }
  while (n > 0)
    *dst++ = tmp[--n];
  *dst = '\0';
  return dst;
}

static char *append_q10_22(char *dst, int32_t val) {
  if (val < 0) {
    *dst++ = '-';
    val = -val;
  } else {
    *dst++ = '+';
  }
  uint32_t u = (uint32_t)val;
  uint32_t whole = u >> FIXED_SHIFT;
  uint32_t frac = (uint32_t)(((uint64_t)(u & (FIXED_ONE - 1)) * 10000ULL) >> FIXED_SHIFT);
  dst = append_uint(dst, whole);
  *dst++ = '.';
  *dst++ = (char)('0' + (frac / 1000U) % 10U);
  *dst++ = (char)('0' + (frac / 100U) % 10U);
  *dst++ = (char)('0' + (frac / 10U) % 10U);
  *dst++ = (char)('0' + frac % 10U);
  *dst = '\0';
  return dst;
}

// ----------------------------------------------------------------------------
// EXPLORER STATE & JULIA PRESETS
// ----------------------------------------------------------------------------
#define MODE_MANDELBROT 0
#define MODE_JULIA      1
#define NUM_PRESETS     6
#define JULIA_NUDGE     20972 /* ~0.005 in Q10.22 */

typedef struct {
  const char *name;
  int32_t cx;
  int32_t cy;
} JuliaPreset;

static const JuliaPreset julia_presets[NUM_PRESETS] = {
    {"Seahorse", -3126434, 473956},  /* -0.7454 + 0.1130i */
    {"Rabbit",   -515899,  3124756}, /* -0.1230 + 0.7450i */
    {"Dragon",   -3355443, 654311},  /* -0.8000 + 0.1560i */
    {"Siegel",   -1639973, -2462056},/* -0.3910 - 0.5870i */
    {"Galaxy",    1195377, 41943},   /* +0.2850 + 0.0100i */
    {"SanMarco", -3145728, 0},       /* -0.7500 + 0.0000i */
};

static int mode = MODE_MANDELBROT;
static int max_iter = 80;
static int active_palette = 0;
static int smooth_mode = 1;
static int color_density = 24;
static int palette_phase = 0;
static int cycling = 0;
static int use_ssaa = 0;
static int show_hud = 1;
static int show_help = 0;
static int julia_preset_idx = 0;
static uint32_t last_render_ms = 0;

/* Separate camera states for Mandelbrot and Julia */
static int32_t mandel_cx = -3145728; /* -0.75 */
static int32_t mandel_cy = 0;
static int32_t mandel_scale = 38912; /* ~0.00928 per pixel */

static int32_t julia_cam_x = 0;
static int32_t julia_cam_y = 0;
static int32_t julia_scale = 45056;  /* ~0.01074 per pixel */
static int32_t julia_cr = -3126434;  /* Preset 0: Seahorse */
static int32_t julia_ci = 473956;

static inline int32_t *cur_cam_x(void) {
  return (mode == MODE_MANDELBROT) ? &mandel_cx : &julia_cam_x;
}
static inline int32_t *cur_cam_y(void) {
  return (mode == MODE_MANDELBROT) ? &mandel_cy : &julia_cam_y;
}
static inline int32_t *cur_scale(void) {
  return (mode == MODE_MANDELBROT) ? &mandel_scale : &julia_scale;
}

// ----------------------------------------------------------------------------
// FRACTAL KERNEL (MANDELBROT + JULIA + SMOOTH LOG2 ESCAPE)
// ----------------------------------------------------------------------------
static inline int in_mandelbrot_interior(int32_t x0, int32_t y0) {
  int32_t x_sub = x0 - (FIXED_ONE >> 2);
  int32_t y2 = fix_mul(y0, y0);
  int32_t q = fix_mul(x_sub, x_sub) + y2;

  if (fix_mul(q, q + x_sub) < (y2 >> 2))
    return 1;
  if ((fix_mul(x0 + FIXED_ONE, x0 + FIXED_ONE) + y2) < (FIXED_ONE >> 4))
    return 1;
  return 0;
}

/* Returns Q10.6 smooth iteration count, or 0xFFFF for interior */
static inline uint16_t sample_fractal(int32_t x0, int32_t y0) {
  int32_t zr, zi, cr, ci;

  if (mode == MODE_MANDELBROT) {
    if (in_mandelbrot_interior(x0, y0))
      return 0xFFFFU;
    zr = 0;
    zi = 0;
    cr = x0;
    ci = y0;
  } else {
    zr = x0;
    zi = y0;
    cr = julia_cr;
    ci = julia_ci;
  }

  int iter = 0;
  int32_t zr2 = 0;
  int32_t zi2 = 0;

  while (iter < max_iter) {
    zr2 = fix_mul(zr, zr);
    zi2 = fix_mul(zi, zi);
    if ((uint32_t)zr2 + (uint32_t)zi2 > (uint32_t)ESCAPE_BOUND)
      break;
    int32_t two_zr_zi = (int32_t)(((int64_t)zr * (int64_t)zi) >> (FIXED_SHIFT - 1));
    zr = zr2 - zi2 + cr;
    zi = two_zr_zi + ci;
    iter++;
  }

  if (iter >= max_iter)
    return 0xFFFFU;

  /* Continuous smooth escape: iter + 1 - log2(log2(|z|)) */
  uint32_t mag2 = (uint32_t)zr2 + (uint32_t)zi2;
  int e = 31 - __builtin_clz(mag2);
  uint32_t m = (mag2 >> (e - 8)) & 0xFFU;
  int log2_mag2_q8 = ((e - FIXED_SHIFT) << 8) + (int)log2_lut[m];

  uint32_t u = (uint32_t)(log2_mag2_q8 >> 1); /* log2(|z|) in Q8.8, >= 512 */
  int e2 = 31 - __builtin_clz(u);
  uint32_t m2 = (u >> (e2 - 8)) & 0xFFU;
  int log2_log2_q8 = ((e2 - 8) << 8) + (int)log2_lut[m2];

  int smooth_q8 = (iter << 8) + 512 - log2_log2_q8;
  if (smooth_q8 < 0)
    smooth_q8 = 0;

  uint32_t raw = (uint32_t)smooth_q8 >> 2; /* Q10.6 */
  if (raw >= 0xFFFFU)
    raw = 0xFFFEU;
  return (uint16_t)raw;
}

static inline uint16_t color_from_raw(uint16_t raw) {
  if (raw == 0xFFFFU)
    return COLOR_BLACK;
  uint32_t val = smooth_mode ? (uint32_t)raw : ((uint32_t)raw & 0xFFC0U);
  uint32_t idx = (((val * (uint32_t)color_density) >> 6) + (uint32_t)palette_phase) &
                 (PALETTE_SIZE - 1U);
  return palette_lut[idx];
}

// ----------------------------------------------------------------------------
// RENDER & FAST RECOLOR PIPELINES
// ----------------------------------------------------------------------------
static void render_fractal(int page) {
  uint32_t t0 = bsp_time_ms();
  volatile uint16_t *vram = bsp_vram_page(page);

  int32_t cx = *cur_cam_x();
  int32_t cy = *cur_cam_y();
  int32_t sc = *cur_scale();

  int half_w = SCREEN_WIDTH / 2;
  int half_h = SCREEN_HEIGHT / 2;
  int32_t quarter_step = sc >> 2;
  int effective_ssaa = (use_ssaa && quarter_step > 0) ? 1 : 0;

  int32_t x_start = cx - half_w * sc;
  int32_t y_start = cy - half_h * sc;
  int32_t y0 = y_start;

  for (int py = 0; py < SCREEN_HEIGHT; py++) {
    int row_offset = py * SCREEN_WIDTH;
    int32_t x0 = x_start;

    for (int px = 0; px < SCREEN_WIDTH; px++) {
      uint16_t raw = sample_fractal(x0, y0);
      smooth_buf[row_offset + px] = raw;

      if (effective_ssaa) {
        uint16_t c0 = color_from_raw(sample_fractal(x0 - quarter_step, y0 - quarter_step));
        uint16_t c1 = color_from_raw(sample_fractal(x0 + quarter_step, y0 - quarter_step));
        uint16_t c2 = color_from_raw(sample_fractal(x0 - quarter_step, y0 + quarter_step));
        uint16_t c3 = color_from_raw(sample_fractal(x0 + quarter_step, y0 + quarter_step));

        uint32_t r = ((c0 >> 11) & 0x1FU) + ((c1 >> 11) & 0x1FU) +
                     ((c2 >> 11) & 0x1FU) + ((c3 >> 11) & 0x1FU);
        uint32_t g = ((c0 >> 5) & 0x3FU) + ((c1 >> 5) & 0x3FU) +
                     ((c2 >> 5) & 0x3FU) + ((c3 >> 5) & 0x3FU);
        uint32_t b = (c0 & 0x1FU) + (c1 & 0x1FU) + (c2 & 0x1FU) + (c3 & 0x1FU);

        vram[row_offset + px] =
            (uint16_t)(((r >> 2) << 11) | ((g >> 2) << 5) | (b >> 2));
      } else {
        vram[row_offset + px] = color_from_raw(raw);
      }
      x0 += sc;
    }
    y0 += sc;
  }

  last_render_ms = bsp_time_ms() - t0;
}

static void recolor_from_smooth_buf(int page) {
  volatile uint32_t *vram32 = (volatile uint32_t *)bsp_vram_page(page);
  const uint32_t mask = smooth_mode ? 0xFFFFU : 0xFFC0U;
  const uint32_t dens = (uint32_t)color_density;
  const uint32_t phase = (uint32_t)palette_phase;

  for (int i = 0; i < PAGE_PIXELS; i += 2) {
    uint16_t r0 = smooth_buf[i];
    uint16_t r1 = smooth_buf[i + 1];
    uint16_t p0 = (r0 == 0xFFFFU)
                      ? COLOR_BLACK
                      : palette_lut[(((((uint32_t)r0 & mask) * dens) >> 6) + phase) &
                                    (PALETTE_SIZE - 1U)];
    uint16_t p1 = (r1 == 0xFFFFU)
                      ? COLOR_BLACK
                      : palette_lut[(((((uint32_t)r1 & mask) * dens) >> 6) + phase) &
                                    (PALETTE_SIZE - 1U)];
    vram32[i >> 1] = ((uint32_t)p1 << 16) | (uint32_t)p0;
  }
}

// ----------------------------------------------------------------------------
// OVERLAYS (HUD BAR + HELP WINDOW) & UART TELEMETRY
// ----------------------------------------------------------------------------
static void draw_hud(int page) {
  if (mode == MODE_MANDELBROT && !show_help)
    draw_crosshair(page);

  if (!show_hud)
    return;

  draw_filled_rect(page, 0, SCREEN_HEIGHT - 12, SCREEN_WIDTH, 12, COLOR_HUD_BG);

  char line[44];
  char *p = line;
  p = append_str(p, (mode == MODE_MANDELBROT) ? "MND " : "JUL ");
  p = append_str(p, palette_names[active_palette]);
  p = append_str(p, smooth_mode ? " SM " : " BN ");
  p = append_str(p, "I:");
  p = append_uint(p, (uint32_t)max_iter);
  if (last_render_ms > 0) {
    p = append_str(p, " ");
    p = append_uint(p, last_render_ms);
    p = append_str(p, "ms");
  }
  draw_string(page, 4, SCREEN_HEIGHT - 10, line, COLOR_WHITE);
  draw_string(page, SCREEN_WIDTH - 52, SCREEN_HEIGHT - 10, "H:Help", COLOR_CYAN);
}

static void draw_help_window(int page) {
  int w = 296, h = 176;
  int x = (SCREEN_WIDTH - w) / 2;
  int y = (SCREEN_HEIGHT - h) / 2;

  draw_filled_rect(page, x, y, w, h, COLOR_WHITE);
  draw_filled_rect(page, x + 2, y + 2, w - 4, h - 4, COLOR_GRAY);

  draw_string(page, x + 48, y + 8,  "RGB565 FRACTAL EXPLORER", COLOR_CYAN);
  draw_string(page, x + 10, y + 24, "WASD : Pan   I/O : Zoom", COLOR_WHITE);
  draw_string(page, x + 10, y + 38, "[ / ] : Max Iter (16..512)", COLOR_WHITE);
  draw_string(page, x + 10, y + 52, "P     : Palette (6 RGB565)", COLOR_WHITE);
  draw_string(page, x + 10, y + 66, "C / V : Color Density", COLOR_WHITE);
  draw_string(page, x + 10, y + 80, "G     : Smooth / Banded", COLOR_WHITE);
  draw_string(page, x + 10, y + 94, "Space : Cycle Colors Live", COLOR_WHITE);
  draw_string(page, x + 10, y + 108,"J / M : Julia Mode / Pick c", COLOR_YELLOW);
  draw_string(page, x + 10, y + 122,"1 - 6 : Julia Presets", COLOR_YELLOW);
  draw_string(page, x + 10, y + 136,", . ; ' : Nudge Julia c", COLOR_YELLOW);
  draw_string(page, x + 10, y + 150,"T:SSAA X:HUD R:Reset Q:Quit", COLOR_WHITE);
}

static void print_telemetry(void) {
  char buf[160];
  char *p = buf;
  p = append_str(p, "[FRACTAL] ");
  p = append_str(p, (mode == MODE_MANDELBROT) ? "Mandelbrot" : "Julia(");
  if (mode == MODE_JULIA) {
    p = append_q10_22(p, julia_cr);
    p = append_str(p, ",");
    p = append_q10_22(p, julia_ci);
    p = append_str(p, "i)");
  }
  p = append_str(p, " pal=");
  p = append_str(p, palette_names[active_palette]);
  p = append_str(p, smooth_mode ? " smooth=1" : " smooth=0");
  p = append_str(p, " iter=");
  p = append_uint(p, (uint32_t)max_iter);
  p = append_str(p, " dens=");
  p = append_uint(p, (uint32_t)color_density);
  p = append_str(p, " cycle=");
  p = append_uint(p, (uint32_t)cycling);
  p = append_str(p, " render=");
  p = append_uint(p, last_render_ms);
  p = append_str(p, "ms\n");
  bsp_puts(buf);
}

static void reset_current_view(void) {
  if (mode == MODE_MANDELBROT) {
    mandel_cx = -3145728;
    mandel_cy = 0;
    mandel_scale = 38912;
  } else {
    julia_cam_x = 0;
    julia_cam_y = 0;
    julia_scale = 45056;
  }
}

// ----------------------------------------------------------------------------
// MAIN LOOP
// ----------------------------------------------------------------------------
int main(void) {
  init_palette(active_palette);
  bsp_puts("\n=== Risk-V RGB565 Mandelbrot & Julia Explorer ===\n");
  bsp_puts("Keys: WASD pan, I/O zoom, P palette, G smooth, Space cycle, J julia, 1-6 presets, H help, Q quit\n");

  uint32_t active_page = 0;
  int needs_rerender = 1;
  int needs_recolor = 0;

  while (1) {
    if (needs_rerender) {
      uint32_t back_page = active_page ^ 1U;
      render_fractal((int)back_page);
      draw_hud((int)back_page);
      if (show_help)
        draw_help_window((int)back_page);

      active_page = back_page;
      bsp_present_page((int)active_page);
      needs_rerender = 0;
      needs_recolor = 0;
      print_telemetry();
    } else if (needs_recolor || cycling) {
      if (cycling)
        palette_phase = (palette_phase + 16) & (PALETTE_SIZE - 1);

      uint32_t back_page = active_page ^ 1U;
      recolor_from_smooth_buf((int)back_page);
      draw_hud((int)back_page);
      if (show_help)
        draw_help_window((int)back_page);

      active_page = back_page;
      bsp_present_page((int)active_page);
      if (needs_recolor && !cycling)
        print_telemetry();
      needs_recolor = 0;
    }

    if (bsp_key_avail()) {
      uint8_t key = (uint8_t)bsp_getc();
      int32_t move_step = (*cur_scale()) * 16;

      if (key == 'w' || key == 'W') {
        *cur_cam_y() -= move_step;
        needs_rerender = 1;
      } else if (key == 's' || key == 'S') {
        *cur_cam_y() += move_step;
        needs_rerender = 1;
      } else if (key == 'a' || key == 'A') {
        *cur_cam_x() -= move_step;
        needs_rerender = 1;
      } else if (key == 'd' || key == 'D') {
        *cur_cam_x() += move_step;
        needs_rerender = 1;
      } else if (key == 'i' || key == 'I' || key == '+') {
        int32_t next_sc = (*cur_scale() * 3) >> 2;
        *cur_scale() = (next_sc > 1) ? next_sc : 1;
        needs_rerender = 1;
      } else if (key == 'o' || key == 'O' || key == '-') {
        int32_t next_sc = (*cur_scale() * 5) >> 2;
        if (next_sc == *cur_scale())
          next_sc++;
        if (next_sc <= 262144)
          *cur_scale() = next_sc;
        needs_rerender = 1;
      } else if (key == ']' || key == 'k' || key == 'K') {
        if (max_iter < 512) {
          max_iter += 16;
          if (max_iter > 512)
            max_iter = 512;
          needs_rerender = 1;
        }
      } else if (key == '[') {
        if (max_iter > 16) {
          max_iter -= 16;
          if (max_iter < 16)
            max_iter = 16;
          needs_rerender = 1;
        }
      } else if (key == 'p' || key == 'P') {
        active_palette = (active_palette + 1) % NUM_PALETTES;
        init_palette(active_palette);
        needs_recolor = 1;
      } else if (key == 'c' || key == 'C') {
        if (color_density > 2) {
          color_density -= 2;
          needs_recolor = 1;
        }
      } else if (key == 'v' || key == 'V') {
        if (color_density < 128) {
          color_density += 2;
          needs_recolor = 1;
        }
      } else if (key == 'g' || key == 'G') {
        smooth_mode = !smooth_mode;
        needs_recolor = 1;
      } else if (key == ' ') {
        cycling = !cycling;
        needs_recolor = 1;
      } else if (key == 'j' || key == 'J') {
        mode = (mode == MODE_MANDELBROT) ? MODE_JULIA : MODE_MANDELBROT;
        needs_rerender = 1;
      } else if (key == 'm' || key == 'M' || key == '\r' || key == '\n') {
        if (mode == MODE_MANDELBROT) {
          julia_cr = mandel_cx;
          julia_ci = mandel_cy;
          mode = MODE_JULIA;
          julia_cam_x = 0;
          julia_cam_y = 0;
          julia_scale = 45056;
        } else {
          julia_preset_idx = (julia_preset_idx + 1) % NUM_PRESETS;
          julia_cr = julia_presets[julia_preset_idx].cx;
          julia_ci = julia_presets[julia_preset_idx].cy;
        }
        needs_rerender = 1;
      } else if (key >= '1' && key <= '6') {
        julia_preset_idx = (int)(key - '1');
        julia_cr = julia_presets[julia_preset_idx].cx;
        julia_ci = julia_presets[julia_preset_idx].cy;
        mode = MODE_JULIA;
        julia_cam_x = 0;
        julia_cam_y = 0;
        julia_scale = 45056;
        needs_rerender = 1;
      } else if (key == ',') {
        julia_cr -= JULIA_NUDGE;
        mode = MODE_JULIA;
        needs_rerender = 1;
      } else if (key == '.') {
        julia_cr += JULIA_NUDGE;
        mode = MODE_JULIA;
        needs_rerender = 1;
      } else if (key == ';') {
        julia_ci -= JULIA_NUDGE;
        mode = MODE_JULIA;
        needs_rerender = 1;
      } else if (key == '\'') {
        julia_ci += JULIA_NUDGE;
        mode = MODE_JULIA;
        needs_rerender = 1;
      } else if (key == 't' || key == 'T') {
        use_ssaa = !use_ssaa;
        needs_rerender = 1;
      } else if (key == 'x' || key == 'X') {
        show_hud = !show_hud;
        needs_recolor = 1;
      } else if (key == 'h' || key == 'H') {
        show_help = !show_help;
        needs_recolor = 1;
      } else if (key == 'r' || key == 'R') {
        reset_current_view();
        palette_phase = 0;
        cycling = 0;
        needs_rerender = 1;
      } else if (key == 'q' || key == 'Q' || key == 27) {
        break;
      }
    }
  }

  bsp_exit();
  return 0;
}
