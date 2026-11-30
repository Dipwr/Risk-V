/* ============================================================================
 * RV32IM BARE-METAL 3D TEXTURED & LIT SOFTWARE RENDERER (16-BIT RGB565)
 * ============================================================================
 * Features:
 *   - 240-triangle Utah Teapot with vertex normals and UV coordinates
 *   - 16-bit Z-buffer + backface culling + constant-gradient scanline rasterizer
 *   - Blinn-Phong per-vertex Gouraud diffuse + specular lighting
 *   - 4 procedural 64x64 RGB565 textures (Delft Ceramic, Mahogany, Jade, Copper)
 *   - 5 render modes: Tex+Lit, Gouraud, Flat, TexUnlit, Wireframe
 *   - Double-buffered 320x200 RGB565 with HUD, Help overlay & UART telemetry
 * ============================================================================
 */

#include "bsp.h"
#include "teapot_mesh.h"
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

#define TEX_SIZE     64
#define NUM_TEXTURES 4
#define NUM_MODES    5

enum {
  RENDER_TEX_LIT = 0,
  RENDER_GOURAUD = 1,
  RENDER_FLAT = 2,
  RENDER_TEX_UNLIT = 3,
  RENDER_WIREFRAME = 4,
};

// ----------------------------------------------------------------------------
// BUFFERS (.bss)
// ----------------------------------------------------------------------------
static uint16_t zbuf[PAGE_PIXELS];
static uint16_t active_tex[TEX_SIZE * TEX_SIZE];

typedef struct {
  int32_t x, y, z;
} Vec3;

static Vec3 tv[MESH_NUM_VERTS];
static Vec3 tn[MESH_NUM_NORMS];
static int16_t proj_x[MESH_NUM_VERTS];
static int16_t proj_y[MESH_NUM_VERTS];
static uint16_t proj_z[MESH_NUM_VERTS];
static int16_t vert_lit[MESH_NUM_VERTS];

// ----------------------------------------------------------------------------
// TRIGONOMETRY (Q8.8) & INTEGER HELPERS
// ----------------------------------------------------------------------------
static int16_t isin(uint8_t angle) {
  static const int16_t sin_quad[65] = {
      0,   6,   12,  18,  25,  31,  37,  43,  49,  56,  62,  68,  74,
      80,  86,  92,  97,  103, 109, 115, 120, 126, 131, 136, 142, 147,
      152, 157, 162, 167, 171, 176, 180, 185, 189, 193, 197, 201, 205,
      208, 212, 215, 219, 222, 225, 228, 231, 233, 236, 238, 240, 242,
      244, 246, 247, 249, 250, 251, 252, 253, 254, 255, 255, 256, 256};
  if (angle <= 64)
    return sin_quad[angle];
  if (angle <= 128)
    return sin_quad[128 - angle];
  if (angle <= 192)
    return -sin_quad[angle - 128];
  return -sin_quad[256 - angle];
}

static inline int16_t icos(uint8_t angle) { return isin((uint8_t)(angle + 64U)); }

static uint32_t isqrt_u32(uint32_t n) {
  uint32_t res = 0;
  uint32_t bit = 1U << 30;
  while (bit > n)
    bit >>= 2;
  while (bit != 0) {
    if (n >= res + bit) {
      n -= res + bit;
      res = (res >> 1) + bit;
    } else {
      res >>= 1;
    }
    bit >>= 2;
  }
  return res;
}

static inline int iabs(int v) { return (v < 0) ? -v : v; }

// ----------------------------------------------------------------------------
// 4 PROCEDURAL 64x64 RGB565 TEXTURES
// ----------------------------------------------------------------------------
static const char *const tex_names[NUM_TEXTURES] = {
    "Delft",
    "Mahogany",
    "Jade",
    "Copper",
};

static const char *const mode_names[NUM_MODES] = {
    "Tex+Lit",
    "Gouraud",
    "Flat",
    "TexUnlit",
    "Wire",
};

static void generate_texture(int tex_id) {
  for (int y = 0; y < TEX_SIZE; y++) {
    for (int x = 0; x < TEX_SIZE; x++) {
      int r = 0, g = 0, b = 0;

      if (tex_id == 0) {
        /* Delft Ceramic: crisp blue & white porcelain checker + tile border */
        int tx = (x >> 3) & 1;
        int ty = (y >> 3) & 1;
        int border = ((x & 7) == 0 || (y & 7) == 0) ? 1 : 0;
        int diag = (((x + y) & 7) == 3) ? 1 : 0;
        if (tx ^ ty) {
          r = border ? 4 : 6;
          g = border ? 16 : 24;
          b = border ? 22 : 29;
        } else {
          r = diag ? 22 : (border ? 25 : 30);
          g = diag ? 48 : (border ? 52 : 61);
          b = diag ? 28 : (border ? 27 : 31);
        }
      } else if (tex_id == 1) {
        /* Mahogany Wood: concentric wood grain rings + warm RGB565 gradient */
        int dx = x - 32;
        int dy = (y - 32) >> 1;
        int ring = (int)isqrt_u32((uint32_t)(dx * dx + dy * dy)) * 18 +
                   (isin((uint8_t)(y * 4)) >> 5);
        int wave = (isin((uint8_t)ring) + 256) >> 1; /* 0..256 */
        r = 12 + ((wave * 15) >> 8);
        g = 8 + ((wave * 24) >> 8);
        b = 2 + ((wave * 6) >> 8);
      } else if (tex_id == 2) {
        /* Jade Marble: swirling emerald/teal/ivory veins */
        int turb = isin((uint8_t)(x * 4 + (isin((uint8_t)(y * 6)) >> 4))) >> 3;
        int v = isin((uint8_t)(x * 3 + y * 5 + turb));
        int vein = 256 - iabs(v); /* high near 0-crossings */
        int vein2 = (vein * vein) >> 8;
        r = 3 + ((vein2 * 22) >> 8);
        g = 18 + ((vein2 * 40) >> 8);
        b = 12 + ((vein2 * 16) >> 8);
      } else {
        /* Brushed Copper: warm metallic horizontal bands */
        int band = (isin((uint8_t)(y * 12 + (x >> 2))) + 256) >> 1;
        int fine = ((x * 5 + y * 13) & 7);
        r = 20 + ((band * 9) >> 8) + (fine >> 2);
        g = 22 + ((band * 20) >> 8) + (fine >> 1);
        b = 6 + ((band * 8) >> 8);
      }

      if (r > 31) r = 31;
      if (g > 63) g = 63;
      if (b > 31) b = 31;
      active_tex[y * TEX_SIZE + x] = MAKE_RGB565(r, g, b);
    }
  }
}

// ----------------------------------------------------------------------------
// EMBEDDED 8x8 FONT & OVERLAYS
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
      if (px >= 0 && px < SCREEN_WIDTH)
        vram[row_offset + px] = color;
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
        if (bits & (1U << (7 - col)))
          vram[row_offset + px] = color;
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

// ----------------------------------------------------------------------------
// CLEAR BACKGROUND & Z-BUFFER
// ----------------------------------------------------------------------------
static void clear_frame(int page) {
  volatile uint32_t *vram32 = (volatile uint32_t *)bsp_vram_page(page);
  for (int y = 0; y < SCREEN_HEIGHT; y++) {
    /* Studio navy-slate to dark charcoal RGB565 gradient */
    uint32_t r = (uint32_t)(2 + ((SCREEN_HEIGHT - 1 - y) * 4) / SCREEN_HEIGHT);
    uint32_t g = (uint32_t)(5 + ((SCREEN_HEIGHT - 1 - y) * 10) / SCREEN_HEIGHT);
    uint32_t b = (uint32_t)(4 + ((SCREEN_HEIGHT - 1 - y) * 10) / SCREEN_HEIGHT);
    uint16_t bg = MAKE_RGB565(r, g, b);
    uint32_t pair = ((uint32_t)bg << 16) | (uint32_t)bg;
    int row32 = y * (SCREEN_WIDTH / 2);
    for (int x = 0; x < SCREEN_WIDTH / 2; x++)
      vram32[row32 + x] = pair;
  }

  uint32_t *zb32 = (uint32_t *)zbuf;
  for (int i = 0; i < PAGE_PIXELS / 2; i++)
    zb32[i] = 0xFFFFFFFFU;
}

// ----------------------------------------------------------------------------
// SHADING & WIREFRAME HELPERS
// ----------------------------------------------------------------------------
static inline uint16_t shade_rgb565(uint16_t base, int32_t lit) {
  uint32_t r = (base >> 11) & 0x1FU;
  uint32_t g = (base >> 5) & 0x3FU;
  uint32_t b = base & 0x1FU;
  uint32_t scale = (lit <= 256) ? (uint32_t)lit : 256U;
  uint32_t spec = (lit > 256) ? (uint32_t)(lit - 256) : 0U;

  r = ((r * scale) >> 8) + (spec >> 3);
  g = ((g * scale) >> 8) + (spec >> 2);
  b = ((b * scale) >> 8) + (spec >> 3);
  if (r > 31U) r = 31U;
  if (g > 63U) g = 63U;
  if (b > 31U) b = 31U;
  return (uint16_t)((r << 11) | (g << 5) | b);
}

static void draw_line(int page, int x0, int y0, int x1, int y1,
                      uint16_t color) {
  int dx = iabs(x1 - x0);
  int sx = (x0 < x1) ? 1 : -1;
  int dy = -iabs(y1 - y0);
  int sy = (y0 < y1) ? 1 : -1;
  int err = dx + dy;
  volatile uint16_t *vram = bsp_vram_page(page);

  while (1) {
    if (x0 >= 0 && x0 < SCREEN_WIDTH && y0 >= 0 && y0 < SCREEN_HEIGHT)
      vram[y0 * SCREEN_WIDTH + x0] = color;
    if (x0 == x1 && y0 == y1)
      break;
    int e2 = 2 * err;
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

// ----------------------------------------------------------------------------
// SCANLINE TRIANGLE RASTERIZER WITH 16-BIT Z-BUFFER
// ----------------------------------------------------------------------------
typedef struct {
  int x, y;
  uint16_t z;
  uint16_t u, v;
  int16_t lit;
} RastVert;

static inline void swap_rast_vert(RastVert *a, RastVert *b) {
  RastVert t = *a;
  *a = *b;
  *b = t;
}

static void rasterize_triangle(int page, RastVert v0, RastVert v1, RastVert v2,
                               int render_mode, uint16_t flat_color) {
  /* Sort vertices by y ascending: v0.y <= v1.y <= v2.y */
  if (v0.y > v1.y) swap_rast_vert(&v0, &v1);
  if (v1.y > v2.y) swap_rast_vert(&v1, &v2);
  if (v0.y > v1.y) swap_rast_vert(&v0, &v1);

  int total_h = v2.y - v0.y;
  if (total_h <= 0)
    return;
  if (v2.y < 0 || v0.y >= SCREEN_HEIGHT)
    return;

  int32_t dx1 = v1.x - v0.x;
  int32_t dy1 = v1.y - v0.y;
  int32_t dx2 = v2.x - v0.x;
  int32_t dy2 = v2.y - v0.y;
  int32_t area = dx1 * dy2 - dx2 * dy1;
  if (area == 0)
    return;

  /* Constant per-triangle horizontal gradients (Q12 for z/lit, Q8 extra for uv) */
  int32_t dz_dx = (int32_t)((((int64_t)((int32_t)v1.z - (int32_t)v0.z) * dy2 -
                              (int64_t)((int32_t)v2.z - (int32_t)v0.z) * dy1) << 12) / area);
  int32_t du_dx = (int32_t)((((int64_t)((int32_t)v1.u - (int32_t)v0.u) * dy2 -
                              (int64_t)((int32_t)v2.u - (int32_t)v0.u) * dy1) << 8) / area);
  int32_t dv_dx = (int32_t)((((int64_t)((int32_t)v1.v - (int32_t)v0.v) * dy2 -
                              (int64_t)((int32_t)v2.v - (int32_t)v0.v) * dy1) << 8) / area);
  int32_t dl_dx = (int32_t)((((int64_t)((int32_t)v1.lit - (int32_t)v0.lit) * dy2 -
                              (int64_t)((int32_t)v2.lit - (int32_t)v0.lit) * dy1) << 12) / area);

  volatile uint16_t *vram = bsp_vram_page(page);
  const uint16_t gouraud_base = MAKE_RGB565(27, 40, 16);

  int y_start = (v0.y < 0) ? 0 : v0.y;
  int y_end = (v2.y >= SCREEN_HEIGHT) ? (SCREEN_HEIGHT - 1) : v2.y;

  for (int y = y_start; y <= y_end; y++) {
    int second_half = (y > v1.y) || (v1.y == v0.y);
    int seg_h = second_half ? (v2.y - v1.y) : (v1.y - v0.y);
    if (seg_h <= 0)
      continue;

    int dy_long = y - v0.y;
    int dy_short = second_half ? (y - v1.y) : (y - v0.y);

    int32_t xa_q12 = (v0.x << 12) + ((dx2 * dy_long) << 12) / total_h;
    int32_t za_q12 = ((int32_t)v0.z << 12) + ((((int32_t)v2.z - (int32_t)v0.z) * dy_long) << 12) / total_h;
    int32_t ua_q16 = ((int32_t)v0.u << 8) + ((((int32_t)v2.u - (int32_t)v0.u) * dy_long) << 8) / total_h;
    int32_t va_q16 = ((int32_t)v0.v << 8) + ((((int32_t)v2.v - (int32_t)v0.v) * dy_long) << 8) / total_h;
    int32_t la_q12 = ((int32_t)v0.lit << 12) + ((((int32_t)v2.lit - (int32_t)v0.lit) * dy_long) << 12) / total_h;

    RastVert sa = second_half ? v1 : v0;
    RastVert sb = second_half ? v2 : v1;

    int32_t xb_q12 = (sa.x << 12) + (((sb.x - sa.x) * dy_short) << 12) / seg_h;
    int32_t zb_q12 = ((int32_t)sa.z << 12) + ((((int32_t)sb.z - (int32_t)sa.z) * dy_short) << 12) / seg_h;
    int32_t ub_q16 = ((int32_t)sa.u << 8) + ((((int32_t)sb.u - (int32_t)sa.u) * dy_short) << 8) / seg_h;
    int32_t vb_q16 = ((int32_t)sa.v << 8) + ((((int32_t)sb.v - (int32_t)sa.v) * dy_short) << 8) / seg_h;
    int32_t lb_q12 = ((int32_t)sa.lit << 12) + ((((int32_t)sb.lit - (int32_t)sa.lit) * dy_short) << 12) / seg_h;

    int xl = xa_q12 >> 12;
    int xr = xb_q12 >> 12;
    int32_t z_cur = za_q12;
    int32_t u_cur = ua_q16;
    int32_t v_cur = va_q16;
    int32_t l_cur = la_q12;

    if (xl > xr) {
      xl = xb_q12 >> 12;
      xr = xa_q12 >> 12;
      z_cur = zb_q12;
      u_cur = ub_q16;
      v_cur = vb_q16;
      l_cur = lb_q12;
    }

    if (xr < 0 || xl >= SCREEN_WIDTH)
      continue;

    if (xl < 0) {
      int skip = -xl;
      z_cur += dz_dx * skip;
      u_cur += du_dx * skip;
      v_cur += dv_dx * skip;
      l_cur += dl_dx * skip;
      xl = 0;
    }
    if (xr >= SCREEN_WIDTH)
      xr = SCREEN_WIDTH - 1;

    int row_offset = y * SCREEN_WIDTH;
    for (int x = xl; x <= xr; x++) {
      uint16_t z16 = (uint16_t)(z_cur >> 12);
      int idx = row_offset + x;
      if (z16 < zbuf[idx]) {
        zbuf[idx] = z16;
        if (render_mode == RENDER_TEX_LIT) {
          uint32_t tu = ((uint32_t)(u_cur >> 16)) & 63U;
          uint32_t tv_idx = ((uint32_t)(v_cur >> 16)) & 63U;
          uint16_t texel = active_tex[(tv_idx << 6) | tu];
          int32_t lit = l_cur >> 12;
          if (lit < 0) lit = 0;
          vram[idx] = shade_rgb565(texel, lit);
        } else if (render_mode == RENDER_GOURAUD) {
          int32_t lit = l_cur >> 12;
          if (lit < 0) lit = 0;
          vram[idx] = shade_rgb565(gouraud_base, lit);
        } else if (render_mode == RENDER_FLAT) {
          vram[idx] = flat_color;
        } else {
          /* RENDER_TEX_UNLIT */
          uint32_t tu = ((uint32_t)(u_cur >> 16)) & 63U;
          uint32_t tv_idx = ((uint32_t)(v_cur >> 16)) & 63U;
          vram[idx] = active_tex[(tv_idx << 6) | tu];
        }
      }
      z_cur += dz_dx;
      u_cur += du_dx;
      v_cur += dv_dx;
      l_cur += dl_dx;
    }
  }
}

// ----------------------------------------------------------------------------
// SCENE STATE, LIGHTING & RENDER PIPELINE
// ----------------------------------------------------------------------------
static int render_mode = RENDER_TEX_LIT;
static int tex_id = 0;
static int auto_spin = 1;
static int orbit_light = 0;
static int cull_backface = 1;
static int vsync_on = 0;
static int show_hud = 1;
static int show_help = 0;
static uint8_t rot_x = 18;
static uint8_t rot_y = 0;
static uint8_t light_angle = 32;
static int32_t z_cam = 1600;
static uint32_t last_frame_ms = 0;

static void render_scene(int page) {
  uint32_t t0 = bsp_time_ms();
  clear_frame(page);

  int32_t cx = icos(rot_x);
  int32_t sx = isin(rot_x);
  int32_t cy = icos(rot_y);
  int32_t sy = isin(rot_y);

  /* Light vector L (unit Q8.8) and Blinn-Phong half-vector H */
  int32_t lx = orbit_light ? ((icos(light_angle) * 200) >> 8) : 110;
  int32_t ly = 130;
  int32_t lz = orbit_light ? ((isin(light_angle) * 200) >> 8) : 190;
  int32_t l_len = (int32_t)isqrt_u32((uint32_t)(lx * lx + ly * ly + lz * lz));
  if (l_len > 0) {
    lx = (lx << 8) / l_len;
    ly = (ly << 8) / l_len;
    lz = (lz << 8) / l_len;
  }

  int32_t hx = lx;
  int32_t hy = ly;
  int32_t hz = lz + 256;
  int32_t h_len = (int32_t)isqrt_u32((uint32_t)(hx * hx + hy * hy + hz * hz));
  if (h_len > 0) {
    hx = (hx << 8) / h_len;
    hy = (hy << 8) / h_len;
    hz = (hz << 8) / h_len;
  }

  const int32_t focal = 250;

  /* Transform vertices & normals, project & compute per-vertex lighting */
  for (int i = 0; i < MESH_NUM_VERTS; i++) {
    int32_t vx = mesh_verts[i].x;
    int32_t vy = mesh_verts[i].y;
    int32_t vz = mesh_verts[i].z;

    /* Yaw around Y, then Pitch around X */
    int32_t x1 = (vx * cy - vz * sy) >> 8;
    int32_t z1 = (vx * sy + vz * cy) >> 8;
    int32_t y2 = (vy * cx - z1 * sx) >> 8;
    int32_t z2 = (vy * sx + z1 * cx) >> 8;

    tv[i].x = x1;
    tv[i].y = y2;
    tv[i].z = z2;

    int32_t depth = z_cam - z2;
    if (depth < 128)
      depth = 128;
    int32_t inv_z = (focal << 8) / depth;
    proj_x[i] = (int16_t)(160 + ((x1 * inv_z) >> 8));
    proj_y[i] = (int16_t)(100 - ((y2 * inv_z) >> 8));
    proj_z[i] = (uint16_t)depth;

    /* Transform vertex normal */
    int32_t nx = mesh_norms[i].x;
    int32_t ny = mesh_norms[i].y;
    int32_t nz = mesh_norms[i].z;

    int32_t nx1 = (nx * cy - nz * sy) >> 8;
    int32_t nz1 = (nx * sy + nz * cy) >> 8;
    int32_t ny2 = (ny * cx - nz1 * sx) >> 8;
    int32_t nz2 = (ny * sx + nz1 * cx) >> 8;

    tn[i].x = nx1;
    tn[i].y = ny2;
    tn[i].z = nz2;

    int32_t diff = (nx1 * lx + ny2 * ly + nz2 * lz) >> 8;
    if (diff < 0) diff = 0;

    int32_t sdot = (nx1 * hx + ny2 * hy + nz2 * hz) >> 8;
    int32_t spec = 0;
    if (sdot > 0) {
      int32_t s2 = (sdot * sdot) >> 8;
      int32_t s4 = (s2 * s2) >> 8;
      int32_t s8 = (s4 * s4) >> 8;
      spec = (s8 * 140) >> 8;
    }

    vert_lit[i] = (int16_t)(48 + ((diff * 208) >> 8) + spec);
  }

  const uint16_t flat_base = MAKE_RGB565(10, 38, 28);

  /* Rasterize 240 triangles */
  for (int i = 0; i < MESH_NUM_TRIS; i++) {
    uint8_t i0 = mesh_tris[i].v[0];
    uint8_t i1 = mesh_tris[i].v[1];
    uint8_t i2 = mesh_tris[i].v[2];

    int x0 = proj_x[i0], y0 = proj_y[i0];
    int x1 = proj_x[i1], y1 = proj_y[i1];
    int x2 = proj_x[i2], y2 = proj_y[i2];

    int32_t area = (x1 - x0) * (y2 - y0) - (y1 - y0) * (x2 - x0);
    if (area == 0)
      continue;
    if (cull_backface && area > 0)
      continue;

    if (render_mode == RENDER_WIREFRAME) {
      draw_line(page, x0, y0, x1, y1, COLOR_CYAN);
      draw_line(page, x1, y1, x2, y2, COLOR_CYAN);
      draw_line(page, x2, y2, x0, y0, COLOR_CYAN);
      continue;
    }

    uint16_t flat_color = flat_base;
    if (render_mode == RENDER_FLAT) {
      uint8_t n0 = mesh_tris[i].vn[0];
      uint8_t n1 = mesh_tris[i].vn[1];
      uint8_t n2 = mesh_tris[i].vn[2];
      int32_t fnx = (tn[n0].x + tn[n1].x + tn[n2].x) / 3;
      int32_t fny = (tn[n0].y + tn[n1].y + tn[n2].y) / 3;
      int32_t fnz = (tn[n0].z + tn[n1].z + tn[n2].z) / 3;
      int32_t fdiff = (fnx * lx + fny * ly + fnz * lz) >> 8;
      if (fdiff < 0) fdiff = 0;
      flat_color = shade_rgb565(flat_base, 48 + ((fdiff * 220) >> 8));
    }

    RastVert rv0 = {x0, y0, proj_z[i0], mesh_uvs[mesh_tris[i].vt[0]].u,
                    mesh_uvs[mesh_tris[i].vt[0]].v, vert_lit[i0]};
    RastVert rv1 = {x1, y1, proj_z[i1], mesh_uvs[mesh_tris[i].vt[1]].u,
                    mesh_uvs[mesh_tris[i].vt[1]].v, vert_lit[i1]};
    RastVert rv2 = {x2, y2, proj_z[i2], mesh_uvs[mesh_tris[i].vt[2]].u,
                    mesh_uvs[mesh_tris[i].vt[2]].v, vert_lit[i2]};

    rasterize_triangle(page, rv0, rv1, rv2, render_mode, flat_color);
  }

  last_frame_ms = bsp_time_ms() - t0;
}

static void draw_hud(int page) {
  if (show_hud) {
    draw_filled_rect(page, 0, SCREEN_HEIGHT - 12, SCREEN_WIDTH, 12, COLOR_HUD_BG);
    char line[48];
    char *p = line;
    p = append_str(p, mode_names[render_mode]);
    p = append_str(p, " ");
    p = append_str(p, tex_names[tex_id]);
    if (last_frame_ms > 0) {
      uint32_t fps = 1000U / last_frame_ms;
      p = append_str(p, " ");
      p = append_uint(p, fps);
      p = append_str(p, "fps(");
      p = append_uint(p, last_frame_ms);
      p = append_str(p, "ms)");
    }
    draw_string(page, 4, SCREEN_HEIGHT - 10, line, COLOR_WHITE);
    draw_string(page, SCREEN_WIDTH - 52, SCREEN_HEIGHT - 10, "H:Help", COLOR_CYAN);
  }

  if (show_help) {
    int w = 288, h = 152;
    int x = (SCREEN_WIDTH - w) / 2;
    int y = (SCREEN_HEIGHT - h) / 2;
    draw_filled_rect(page, x, y, w, h, COLOR_WHITE);
    draw_filled_rect(page, x + 2, y + 2, w - 4, h - 4, COLOR_GRAY);
    draw_string(page, x + 48, y + 8,  "3D RGB565 UTAH TEAPOT", COLOR_CYAN);
    draw_string(page, x + 10, y + 26, "Space : Pause / Resume Spin", COLOR_WHITE);
    draw_string(page, x + 10, y + 40, "WASD  : Rotate Pitch / Yaw", COLOR_WHITE);
    draw_string(page, x + 10, y + 54, "I / O : Zoom In / Out", COLOR_WHITE);
    draw_string(page, x + 10, y + 68, "M     : Render Mode (5)", COLOR_YELLOW);
    draw_string(page, x + 10, y + 82, "T     : Texture (4 RGB565)", COLOR_YELLOW);
    draw_string(page, x + 10, y + 96, "L     : Toggle Orbiting Light", COLOR_WHITE);
    draw_string(page, x + 10, y + 110,"B     : Toggle Backface Cull", COLOR_WHITE);
    draw_string(page, x + 10, y + 124,"V:VSync X:HUD R:Reset Q:Quit", COLOR_WHITE);
  }
}

static void print_telemetry(void) {
  char buf[128];
  char *p = buf;
  p = append_str(p, "[3D] mode=");
  p = append_str(p, mode_names[render_mode]);
  p = append_str(p, " tex=");
  p = append_str(p, tex_names[tex_id]);
  p = append_str(p, cull_backface ? " cull=1" : " cull=0");
  p = append_str(p, orbit_light ? " light=Orbit" : " light=Fixed");
  p = append_str(p, " frame=");
  p = append_uint(p, last_frame_ms);
  p = append_str(p, "ms fps=");
  p = append_uint(p, (last_frame_ms > 0) ? (1000U / last_frame_ms) : 0U);
  p = append_str(p, "\n");
  bsp_puts(buf);
}

// ----------------------------------------------------------------------------
// MAIN LOOP
// ----------------------------------------------------------------------------
int main(void) {
  generate_texture(tex_id);
  bsp_set_vsync(vsync_on);
  bsp_puts("\n=== Risk-V 3D Textured & Lit Utah Teapot (RGB565) ===\n");
  bsp_puts("Keys: Space spin, WASD rotate, I/O zoom, M mode, T texture, L light, B cull, H help, Q quit\n");

  uint32_t active_page = 0;
  uint32_t frame_count = 0;

  while (1) {
    if (bsp_key_avail()) {
      uint8_t key = (uint8_t)bsp_getc();
      if (key == ' ') {
        auto_spin = !auto_spin;
      } else if (key == 'w' || key == 'W') {
        rot_x -= 4;
      } else if (key == 's' || key == 'S') {
        rot_x += 4;
      } else if (key == 'a' || key == 'A') {
        rot_y -= 4;
      } else if (key == 'd' || key == 'D') {
        rot_y += 4;
      } else if (key == 'i' || key == 'I' || key == '+') {
        if (z_cam > 900)
          z_cam -= 80;
      } else if (key == 'o' || key == 'O' || key == '-') {
        if (z_cam < 3200)
          z_cam += 80;
      } else if (key == 'm' || key == 'M') {
        render_mode = (render_mode + 1) % NUM_MODES;
        print_telemetry();
      } else if (key == 't' || key == 'T') {
        tex_id = (tex_id + 1) % NUM_TEXTURES;
        generate_texture(tex_id);
        print_telemetry();
      } else if (key == 'l' || key == 'L') {
        orbit_light = !orbit_light;
        print_telemetry();
      } else if (key == 'b' || key == 'B') {
        cull_backface = !cull_backface;
        print_telemetry();
      } else if (key == 'v' || key == 'V') {
        vsync_on = !vsync_on;
        bsp_set_vsync(vsync_on);
      } else if (key == 'x' || key == 'X') {
        show_hud = !show_hud;
      } else if (key == 'h' || key == 'H') {
        show_help = !show_help;
      } else if (key == 'r' || key == 'R') {
        rot_x = 18;
        rot_y = 0;
        z_cam = 1600;
        auto_spin = 1;
        orbit_light = 0;
        cull_backface = 1;
        render_mode = RENDER_TEX_LIT;
        tex_id = 0;
        generate_texture(tex_id);
      } else if (key == 'q' || key == 'Q' || key == 27) {
        break;
      }
    }

    uint32_t back_page = active_page ^ 1U;
    render_scene((int)back_page);
    draw_hud((int)back_page);

    active_page = back_page;
    bsp_present_page((int)active_page);

    if (frame_count == 0 || (frame_count % 30U) == 0U)
      print_telemetry();
    frame_count++;

    if (auto_spin)
      rot_y += 2;
    if (orbit_light)
      light_angle += 3;
  }

  bsp_exit();
  return 0;
}
