/* ============================================================================
 * RV32IM BARE-METAL 3D SOFT-BODY PHYSICS SIMULATION (16-BIT RGB565)
 * ============================================================================
 * Fixed-point Q12.12 4-substep Verlet mass-spring-damper + orientation-aware
 * shape-matching solver with Painter's algorithm 3D software rasterizer,
 * Blinn-Phong shading, drop shadow, and 3D perspective floor grid.
 * ============================================================================
 */

#include "bsp.h"
#include "fmt.h"
#include "gfx.h"
#include "imath.h"
#include <stdint.h>

// ----------------------------------------------------------------------------
// FIXED-POINT Q12.12 & LIMITS
// ----------------------------------------------------------------------------
#define FP_SHIFT 12
#define FP_ONE   (1 << FP_SHIFT) /* 4096 = 1.0 */

#define MAX_NODES       32
#define MAX_CONSTRAINTS 200
#define MAX_TRIS        112

#define FLOOR_Y  (-2 * FP_ONE)
#define WALL_LIM (4 * FP_ONE)

typedef struct {
  int32_t x, y, z;
} Vec3;

typedef struct {
  uint8_t a, b;
  int32_t rest_len;
  uint8_t stiff_scale; /* 256 = 1.0x material stiffness */
} Constraint;

typedef struct {
  uint8_t v0, v1, v2;
} Tri;

// ----------------------------------------------------------------------------
// SHAPES, MATERIALS, MODES & PALETTES
// ----------------------------------------------------------------------------
enum {
  SHAPE_CUBE = 0,
  SHAPE_TOWER = 1,
  SHAPE_BALL = 2,
  SHAPE_CLOTH = 3,
  NUM_SHAPES = 4
};

enum {
  MAT_JELLO = 0,
  MAT_RUBBER = 1,
  MAT_SLIME = 2,
  MAT_WOBBLY = 3,
  NUM_MATERIALS = 4
};

enum {
  MODE_FLAT_WIRE = 0,
  MODE_FLAT = 1,
  MODE_GOURAUD = 2,
  MODE_WIRE = 3,
  NUM_MODES = 4
};

typedef struct {
  const char *name;
  int32_t k_q12;      /* Hooke spring stiffness (Q12 per substep) */
  int32_t k_shape_q12;/* Shape-matching anti-collapse stiffness (Q12) */
  int32_t sdamp_q8;   /* spring-axis velocity damping (Q8) */
  int32_t air_damp_q8;/* global velocity retention per substep (0..256) */
  int32_t bounce_q8;  /* floor restitution (0..256) */
  int32_t fric_q8;    /* floor horizontal friction (0..256) */
} Material;

static const Material materials[NUM_MATERIALS] = {
    {"Jello",  38, 18, 12, 255, 165, 185},
    {"Rubber", 88, 36, 12, 255, 220, 225},
    {"Slime",  20, 12, 32, 254,  45, 120},
    {"Wobbly", 30, 14,  5, 255, 180, 195},
};

static const char *const shape_names[NUM_SHAPES] = {
    "Cube", "Tower", "Ball", "Cloth"};

static const char *const mode_names[NUM_MODES] = {
    "Flat+Wire", "Flat", "Gouraud", "Wire"};

typedef struct {
  const char *name;
  uint16_t base;
  uint16_t wire;
} Palette;

static const Palette palettes[5] = {
    {"Strawberry", RGB565(29, 10,  8), RGB565(31, 48, 22)},
    {"Lime",       RGB565( 8, 52,  8), RGB565(24, 63, 18)},
    {"Ice",        RGB565( 6, 44, 29), RGB565(22, 61, 31)},
    {"Amber",      RGB565(30, 38,  4), RGB565(31, 58, 16)},
    {"Violet",     RGB565(22, 16, 29), RGB565(30, 44, 31)},
};
#define NUM_PALETTES 5

// ----------------------------------------------------------------------------
// SIMULATION & RENDER STATE (.bss)
// ----------------------------------------------------------------------------
static Vec3 pos[MAX_NODES];
static Vec3 prev_pos[MAX_NODES];
static Vec3 rest_pos[MAX_NODES];
static Vec3 acc[MAX_NODES];
static uint8_t pinned[MAX_NODES];
static int num_nodes = 0;
static int32_t inv_n_q12 = FP_ONE;
static int32_t rest_h = FP_ONE;
static int32_t rest_w = FP_ONE;
static int32_t cur_h_pct = 100;
static int32_t cur_w_pct = 100;
static uint32_t toss_phase = 0;
static uint32_t bg_row_pair[SCREEN_HEIGHT];

static Constraint constraints[MAX_CONSTRAINTS];
static int num_constraints = 0;

static Tri tris[MAX_TRIS];
static int num_tris = 0;

/* View-space & projected vertices */
static Vec3 view_v[MAX_NODES];
static int16_t proj_x[MAX_NODES];
static int16_t proj_y[MAX_NODES];
static int32_t proj_z[MAX_NODES];
static int16_t sh_x[MAX_NODES];
static int16_t sh_y[MAX_NODES];
static int32_t sh_z[MAX_NODES];

/* Per-vertex accumulated normals for Gouraud mode */
static Vec3 vert_norm[MAX_NODES];
static int16_t vert_lit[MAX_NODES];

/* Painter's sort list */
static uint8_t sort_idx[MAX_TRIS];
static int32_t sort_depth[MAX_TRIS];
static uint16_t tri_color[MAX_TRIS];

/* Interactive state */
static int cur_shape = SHAPE_CUBE;
static int cur_mat = MAT_JELLO;
static int cur_mode = MODE_FLAT_WIRE;
static int cur_pal = 0;
static int grav_mode = 0; /* 0: Normal, 1: Low-G, 2: Zero-G */
static int auto_toss = 1;
static int auto_orbit = 1;
static int paused = 0;
static int vsync_on = 1;
static int show_hud = 1;
static int show_help = 0;

static uint8_t cam_yaw = 24;
static uint8_t cam_pitch = 16;
static int32_t cam_dist = 10 * FP_ONE;

static uint32_t frame_count = 0;
static uint32_t toss_timer = 0;
static uint32_t last_phys_us = 0;
static uint32_t last_rend_us = 0;
static uint32_t last_total_us = 0;
static uint32_t last_cycles = 0;

// ----------------------------------------------------------------------------
// MESH & CONSTRAINT BUILDERS
// ----------------------------------------------------------------------------
static void add_constraint(int a, int b, uint8_t stiff_scale) {
  if (num_constraints >= MAX_CONSTRAINTS || a == b)
    return;
  if (a > b) {
    int t = a;
    a = b;
    b = t;
  }
  for (int i = 0; i < num_constraints; i++) {
    if (constraints[i].a == a && constraints[i].b == b)
      return;
  }
  int32_t dx = pos[b].x - pos[a].x;
  int32_t dy = pos[b].y - pos[a].y;
  int32_t dz = pos[b].z - pos[a].z;
  uint32_t d2 = (uint32_t)(dx * dx + dy * dy + dz * dz);
  int32_t len = (int32_t)isqrt_u32(d2);
  if (len < 16)
    len = 16;
  constraints[num_constraints].a = (uint8_t)a;
  constraints[num_constraints].b = (uint8_t)b;
  constraints[num_constraints].rest_len = len;
  constraints[num_constraints].stiff_scale = stiff_scale;
  num_constraints++;
}

static void add_quad(int a, int b, int c, int d) {
  if (num_tris + 2 > MAX_TRIS)
    return;
  tris[num_tris++] = (Tri){(uint8_t)a, (uint8_t)b, (uint8_t)c};
  tris[num_tris++] = (Tri){(uint8_t)a, (uint8_t)c, (uint8_t)d};
}

static inline int grid_idx(int ix, int iy, int iz, int nx, int ny) {
  return (iz * ny + iy) * nx + ix;
}

static void build_grid_body(int nx, int ny, int nz, int32_t step,
                            int sphere_shell) {
  num_nodes = 0;
  num_constraints = 0;
  num_tris = 0;

  int32_t ox = -((nx - 1) * step) / 2;
  int32_t oy = -((ny - 1) * step) / 2;
  int32_t oz = -((nz - 1) * step) / 2;

  for (int iz = 0; iz < nz; iz++) {
    for (int iy = 0; iy < ny; iy++) {
      for (int ix = 0; ix < nx; ix++) {
        int32_t x = ox + ix * step;
        int32_t y = oy + iy * step;
        int32_t z = oz + iz * step;
        if (sphere_shell && !(x == 0 && y == 0 && z == 0)) {
          uint32_t r2 = (uint32_t)(x * x + y * y + z * z);
          int32_t r = (int32_t)isqrt_u32(r2);
          int32_t target_r = (3 * FP_ONE) / 2;
          if (r > 0) {
            x = (x * target_r) / r;
            y = (y * target_r) / r;
            z = (z * target_r) / r;
          }
        }
        pos[num_nodes] = (Vec3){x, y, z};
        pinned[num_nodes] = 0;
        num_nodes++;
      }
    }
  }

  /* Structural + face shear + 3D space diagonals per sub-cell */
  for (int iz = 0; iz < nz; iz++) {
    for (int iy = 0; iy < ny; iy++) {
      for (int ix = 0; ix < nx; ix++) {
        int i000 = grid_idx(ix, iy, iz, nx, ny);
        if (ix + 1 < nx)
          add_constraint(i000, grid_idx(ix + 1, iy, iz, nx, ny), 255);
        if (iy + 1 < ny)
          add_constraint(i000, grid_idx(ix, iy + 1, iz, nx, ny), 255);
        if (iz + 1 < nz)
          add_constraint(i000, grid_idx(ix, iy, iz + 1, nx, ny), 255);

        if (ix + 1 < nx && iy + 1 < ny) {
          add_constraint(i000, grid_idx(ix + 1, iy + 1, iz, nx, ny), 220);
          add_constraint(grid_idx(ix + 1, iy, iz, nx, ny),
                         grid_idx(ix, iy + 1, iz, nx, ny), 220);
        }
        if (ix + 1 < nx && iz + 1 < nz) {
          add_constraint(i000, grid_idx(ix + 1, iy, iz + 1, nx, ny), 220);
          add_constraint(grid_idx(ix + 1, iy, iz, nx, ny),
                         grid_idx(ix, iy, iz + 1, nx, ny), 220);
        }
        if (iy + 1 < ny && iz + 1 < nz) {
          add_constraint(i000, grid_idx(ix, iy + 1, iz + 1, nx, ny), 220);
          add_constraint(grid_idx(ix, iy + 1, iz, nx, ny),
                         grid_idx(ix, iy, iz + 1, nx, ny), 220);
        }
        if (!sphere_shell && ix + 1 < nx && iy + 1 < ny && iz + 1 < nz) {
          add_constraint(i000, grid_idx(ix + 1, iy + 1, iz + 1, nx, ny), 180);
          add_constraint(grid_idx(ix + 1, iy, iz, nx, ny),
                         grid_idx(ix, iy + 1, iz + 1, nx, ny), 180);
          add_constraint(grid_idx(ix, iy + 1, iz, nx, ny),
                         grid_idx(ix + 1, iy, iz + 1, nx, ny), 180);
          add_constraint(grid_idx(ix, iy, iz + 1, nx, ny),
                         grid_idx(ix + 1, iy + 1, iz, nx, ny), 180);
        }
      }
    }
  }

  /* For Ball, add radial spokes from center core node to every shell node */
  if (sphere_shell) {
    int center = grid_idx(1, 1, 1, nx, ny);
    for (int i = 0; i < num_nodes; i++) {
      if (i != center)
        add_constraint(center, i, 240);
    }
  }

  /* Outer boundary surface triangles (CCW outward in Y-up) */
  /* +Z front */
  for (int iy = 0; iy < ny - 1; iy++) {
    for (int ix = 0; ix < nx - 1; ix++) {
      add_quad(grid_idx(ix, iy, nz - 1, nx, ny),
               grid_idx(ix + 1, iy, nz - 1, nx, ny),
               grid_idx(ix + 1, iy + 1, nz - 1, nx, ny),
               grid_idx(ix, iy + 1, nz - 1, nx, ny));
    }
  }
  /* -Z back */
  for (int iy = 0; iy < ny - 1; iy++) {
    for (int ix = 0; ix < nx - 1; ix++) {
      add_quad(grid_idx(ix + 1, iy, 0, nx, ny),
               grid_idx(ix, iy, 0, nx, ny),
               grid_idx(ix, iy + 1, 0, nx, ny),
               grid_idx(ix + 1, iy + 1, 0, nx, ny));
    }
  }
  /* +X right */
  for (int iy = 0; iy < ny - 1; iy++) {
    for (int iz = 0; iz < nz - 1; iz++) {
      add_quad(grid_idx(nx - 1, iy, iz + 1, nx, ny),
               grid_idx(nx - 1, iy, iz, nx, ny),
               grid_idx(nx - 1, iy + 1, iz, nx, ny),
               grid_idx(nx - 1, iy + 1, iz + 1, nx, ny));
    }
  }
  /* -X left */
  for (int iy = 0; iy < ny - 1; iy++) {
    for (int iz = 0; iz < nz - 1; iz++) {
      add_quad(grid_idx(0, iy, iz, nx, ny),
               grid_idx(0, iy, iz + 1, nx, ny),
               grid_idx(0, iy + 1, iz + 1, nx, ny),
               grid_idx(0, iy + 1, iz, nx, ny));
    }
  }
  /* +Y top */
  for (int iz = 0; iz < nz - 1; iz++) {
    for (int ix = 0; ix < nx - 1; ix++) {
      add_quad(grid_idx(ix, ny - 1, iz + 1, nx, ny),
               grid_idx(ix + 1, ny - 1, iz + 1, nx, ny),
               grid_idx(ix + 1, ny - 1, iz, nx, ny),
               grid_idx(ix, ny - 1, iz, nx, ny));
    }
  }
  /* -Y bottom */
  for (int iz = 0; iz < nz - 1; iz++) {
    for (int ix = 0; ix < nx - 1; ix++) {
      add_quad(grid_idx(ix, 0, iz, nx, ny),
               grid_idx(ix + 1, 0, iz, nx, ny),
               grid_idx(ix + 1, 0, iz + 1, nx, ny),
               grid_idx(ix, 0, iz + 1, nx, ny));
    }
  }
}

static void build_cloth_body(void) {
  const int n = 5;
  const int32_t step = (3 * FP_ONE) / 4; /* 0.75 */
  num_nodes = 0;
  num_constraints = 0;
  num_tris = 0;

  int32_t ox = -((n - 1) * step) / 2;
  int32_t oy = -((n - 1) * step) / 2;

  for (int iy = 0; iy < n; iy++) {
    for (int ix = 0; ix < n; ix++) {
      int32_t x = ox + ix * step;
      int32_t y = oy + iy * step + FP_ONE;
      int32_t z = ((n - 1 - iy) * FP_ONE) / 8; /* slight forward drape */
      pos[num_nodes] = (Vec3){x, y, z};
      pinned[num_nodes] = (iy == n - 1 && (ix == 0 || ix == n - 1)) ? 1 : 0;
      num_nodes++;
    }
  }

  for (int iy = 0; iy < n; iy++) {
    for (int ix = 0; ix < n; ix++) {
      int id = iy * n + ix;
      if (ix + 1 < n)
        add_constraint(id, id + 1, 255);
      if (iy + 1 < n)
        add_constraint(id, id + n, 255);
      if (ix + 1 < n && iy + 1 < n) {
        add_constraint(id, id + n + 1, 200);
        add_constraint(id + 1, id + n, 200);
      }
      if (ix + 2 < n)
        add_constraint(id, id + 2, 128);
      if (iy + 2 < n)
        add_constraint(id, id + 2 * n, 128);
    }
  }

  for (int iy = 0; iy < n - 1; iy++) {
    for (int ix = 0; ix < n - 1; ix++) {
      int a = iy * n + ix;
      add_quad(a, a + 1, a + n + 1, a + n);
    }
  }
}

static void apply_toss_impulse(int32_t up_v, int32_t spin_v) {
  if (cur_shape == SHAPE_CLOTH) {
    /* Wind gust on cloth */
    for (int i = 0; i < num_nodes; i++) {
      if (!pinned[i]) {
        prev_pos[i].z -= (FP_ONE / 28);
        prev_pos[i].x -= (spin_v / 4);
      }
    }
    return;
  }

  /* Compute center of mass */
  int32_t cx = 0, cy = 0, cz = 0;
  for (int i = 0; i < num_nodes; i++) {
    cx += pos[i].x;
    cy += pos[i].y;
    cz += pos[i].z;
  }
  cx /= num_nodes;
  cy /= num_nodes;
  cz /= num_nodes;

  for (int i = 0; i < num_nodes; i++) {
    if (pinned[i])
      continue;
    int32_t rx = pos[i].x - cx;
    int32_t ry = pos[i].y - cy;
    int32_t rz = pos[i].z - cz;
    int32_t vx = (spin_v * (-rz + ry)) >> (FP_SHIFT + 2);
    int32_t vy = up_v + ((spin_v * rx) >> (FP_SHIFT + 2));
    int32_t vz = (spin_v * (rx - ry)) >> (FP_SHIFT + 2);
    prev_pos[i].x = pos[i].x - vx;
    prev_pos[i].y = pos[i].y - vy;
    prev_pos[i].z = pos[i].z - vz;
  }
}

static void apply_shear_slap(void) {
  if (cur_shape == SHAPE_CLOTH) {
    apply_toss_impulse(0, FP_ONE / 16);
    return;
  }
  int32_t min_y = pos[0].y, max_y = pos[0].y;
  for (int i = 1; i < num_nodes; i++) {
    if (pos[i].y < min_y) min_y = pos[i].y;
    if (pos[i].y > max_y) max_y = pos[i].y;
  }
  int32_t h = max_y - min_y;
  if (h < 16) h = 16;
  for (int i = 0; i < num_nodes; i++) {
    if (pinned[i]) continue;
    int32_t frac = ((pos[i].y - min_y) << 8) / h; /* 0 at bottom, 256 at top */
    prev_pos[i].x -= (FP_ONE * frac) >> 13;
    prev_pos[i].z -= (FP_ONE * frac) >> 14;
  }
}

static void init_body(int shape) {
  cur_shape = shape;
  if (shape == SHAPE_CUBE) {
    build_grid_body(3, 3, 3, (5 * FP_ONE) / 4, 0);
  } else if (shape == SHAPE_TOWER) {
    build_grid_body(2, 4, 2, (5 * FP_ONE) / 4, 0);
  } else if (shape == SHAPE_BALL) {
    build_grid_body(3, 3, 3, FP_ONE, 1);
  } else {
    build_cloth_body();
  }

  /* Record centered rest coordinates & bounding box for shape matching + telemetry */
  inv_n_q12 = (num_nodes > 0) ? (FP_ONE / num_nodes) : FP_ONE;
  int32_t min_x = pos[0].x, max_x = pos[0].x;
  int32_t min_y = pos[0].y, max_y = pos[0].y;
  for (int i = 0; i < num_nodes; i++) {
    rest_pos[i] = pos[i];
    if (pos[i].x < min_x) min_x = pos[i].x;
    if (pos[i].x > max_x) max_x = pos[i].x;
    if (pos[i].y < min_y) min_y = pos[i].y;
    if (pos[i].y > max_y) max_y = pos[i].y;
  }
  rest_w = (max_x - min_x > 16) ? (max_x - min_x) : FP_ONE;
  rest_h = (max_y - min_y > 16) ? (max_y - min_y) : FP_ONE;
  cur_h_pct = 100;
  cur_w_pct = 100;

  /* Lift with a gentle 7 deg tilt so first impact produces a clean vertical squash */
  if (shape != SHAPE_CLOTH) {
    const int32_t c = 254; /* ~cos(7 deg) Q8 */
    const int32_t s = 31;  /* ~sin(7 deg) Q8 */
    for (int i = 0; i < num_nodes; i++) {
      int32_t x = pos[i].x;
      int32_t y = pos[i].y;
      int32_t z = pos[i].z;
      int32_t x1 = (x * c - y * s) >> 8;
      int32_t y1 = (x * s + y * c) >> 8;
      int32_t z2 = (z * c - x1 * s) >> 8;
      int32_t x2 = (z * s + x1 * c) >> 8;
      pos[i].x = x2;
      pos[i].y = y1 + ((13 * FP_ONE) / 5);
      pos[i].z = z2;
      prev_pos[i] = pos[i];
    }
  } else {
    for (int i = 0; i < num_nodes; i++)
      prev_pos[i] = pos[i];
  }

  toss_timer = 0;
  toss_phase = 0;
}

// ----------------------------------------------------------------------------
// 4-SUBSTEP VERLET MASS-SPRING-DAMPER + SHAPE-MATCHING SOLVER
// ----------------------------------------------------------------------------
static inline Vec3 normalize_q8(int32_t x, int32_t y, int32_t z, Vec3 fallback) {
  while (iabs(x) > 16384 || iabs(y) > 16384 || iabs(z) > 16384) {
    x >>= 2;
    y >>= 2;
    z >>= 2;
  }
  uint32_t d2 = (uint32_t)(x * x + y * y + z * z);
  int32_t len = (int32_t)isqrt_u32(d2);
  if (len <= 0)
    return fallback;
  int32_t inv = (1 << 16) / len;
  return (Vec3){(x * inv) >> 8, (y * inv) >> 8, (z * inv) >> 8};
}

static void step_physics(void) {
  const Material *mat = &materials[cur_mat];
  const int32_t grav = (grav_mode == 0) ? -9 : ((grav_mode == 1) ? -3 : 0);
  const int32_t wind = (cur_shape == SHAPE_CLOTH)
                           ? ((isin((uint8_t)(frame_count * 3U)) * 5) >> 8)
                           : 0;

  for (int sub = 0; sub < 4; sub++) {
    /* 1. Initialize node accelerations with gravity + wind */
    for (int i = 0; i < num_nodes; i++) {
      acc[i].x = wind >> 1;
      acc[i].y = grav;
      acc[i].z = wind;
    }

    /* 2. Orientation-aware shape matching (prevents cell inversion / collapse) */
    if (cur_shape != SHAPE_CLOTH && mat->k_shape_q12 > 0) {
      int32_t cx = 0, cy = 0, cz = 0;
      for (int i = 0; i < num_nodes; i++) {
        cx += pos[i].x;
        cy += pos[i].y;
        cz += pos[i].z;
      }
      cx = (cx * inv_n_q12) >> FP_SHIFT;
      cy = (cy * inv_n_q12) >> FP_SHIFT;
      cz = (cz * inv_n_q12) >> FP_SHIFT;

      int32_t ax = 0, ay_x = 0, az_x = 0;
      int32_t bx = 0, by_y = 0, bz_y = 0;
      for (int i = 0; i < num_nodes; i++) {
        int32_t dx = pos[i].x - cx;
        int32_t dy = pos[i].y - cy;
        int32_t dz = pos[i].z - cz;
        int32_t rxw = rest_pos[i].x >> 6;
        int32_t ryw = rest_pos[i].y >> 6;
        ax += dx * rxw; ay_x += dy * rxw; az_x += dz * rxw;
        bx += dx * ryw; by_y += dy * ryw; bz_y += dz * ryw;
      }

      Vec3 rx = normalize_q8(ax >> 10, ay_x >> 10, az_x >> 10, (Vec3){256, 0, 0});
      Vec3 ay_raw = {bx >> 10, by_y >> 10, bz_y >> 10};
      int32_t cz_x = (rx.y * ay_raw.z - rx.z * ay_raw.y) >> 8;
      int32_t cz_y = (rx.z * ay_raw.x - rx.x * ay_raw.z) >> 8;
      int32_t cz_z = (rx.x * ay_raw.y - rx.y * ay_raw.x) >> 8;
      Vec3 rz = normalize_q8(cz_x, cz_y, cz_z, (Vec3){0, 0, 256});
      Vec3 ry = {
          (rz.y * rx.z - rz.z * rx.y) >> 8,
          (rz.z * rx.x - rz.x * rx.z) >> 8,
          (rz.x * rx.y - rz.y * rx.x) >> 8,
      };

      for (int i = 0; i < num_nodes; i++) {
        int32_t rpx = rest_pos[i].x, rpy = rest_pos[i].y, rpz = rest_pos[i].z;
        int32_t gx = (rx.x * rpx + ry.x * rpy + rz.x * rpz) >> 8;
        int32_t gy = (rx.y * rpx + ry.y * rpy + rz.y * rpz) >> 8;
        int32_t gz = (rx.z * rpx + ry.z * rpy + rz.z * rpz) >> 8;
        acc[i].x += ((cx + gx - pos[i].x) * mat->k_shape_q12) >> FP_SHIFT;
        acc[i].y += ((cy + gy - pos[i].y) * mat->k_shape_q12) >> FP_SHIFT;
        acc[i].z += ((cz + gz - pos[i].z) * mat->k_shape_q12) >> FP_SHIFT;
      }
    }

    /* 3. Accumulate Hooke spring + axis-damping + anti-inversion repulsion forces */
    for (int c = 0; c < num_constraints; c++) {
      int a = constraints[c].a;
      int b = constraints[c].b;
      int32_t dx = pos[b].x - pos[a].x;
      int32_t dy = pos[b].y - pos[a].y;
      int32_t dz = pos[b].z - pos[a].z;

      uint32_t d2 = (uint32_t)(dx * dx + dy * dy + dz * dz);
      int32_t dist = (int32_t)isqrt_u32(d2);
      if (dist < 16) {
        acc[a].y -= 24;
        acc[b].y += 24;
        continue;
      }

      int32_t inv_d = (FP_ONE << 8) / dist; /* Q20 / dist -> Q8 reciprocal */
      int32_t err = dist - constraints[c].rest_len;
      int32_t k_eff = (mat->k_q12 * constraints[c].stiff_scale) >> 8;
      int32_t f_spring = (err * k_eff) >> FP_SHIFT;

      /* Smooth repulsive force below 45% rest length to prevent collapse */
      int32_t min_len = (constraints[c].rest_len * 9) >> 5;
      if (dist < min_len) {
        f_spring += ((dist - min_len) * 96) >> FP_SHIFT;
      }

      int32_t rvx = (pos[b].x - prev_pos[b].x) - (pos[a].x - prev_pos[a].x);
      int32_t rvy = (pos[b].y - prev_pos[b].y) - (pos[a].y - prev_pos[a].y);
      int32_t rvz = (pos[b].z - prev_pos[b].z) - (pos[a].z - prev_pos[a].z);
      int32_t v_rel = (((rvx * dx + rvy * dy + rvz * dz) >> FP_SHIFT) * inv_d) >> 8;
      int32_t f_damp = (v_rel * mat->sdamp_q8) >> 8;

      int32_t f = f_spring + f_damp;
      if (f > 400) f = 400;
      if (f < -400) f = -400;

      int32_t scale = (f * inv_d) >> 8;
      int32_t fx = (dx * scale) >> FP_SHIFT;
      int32_t fy = (dy * scale) >> FP_SHIFT;
      int32_t fz = (dz * scale) >> FP_SHIFT;

      acc[a].x += fx; acc[a].y += fy; acc[a].z += fz;
      acc[b].x -= fx; acc[b].y -= fy; acc[b].z -= fz;
    }

    /* 4. Verlet integration + velocity clamp + floor/wall collisions */
    for (int i = 0; i < num_nodes; i++) {
      if (pinned[i])
        continue;

      int32_t vx = ((pos[i].x - prev_pos[i].x) * mat->air_damp_q8) >> 8;
      int32_t vy = ((pos[i].y - prev_pos[i].y) * mat->air_damp_q8) >> 8;
      int32_t vz = ((pos[i].z - prev_pos[i].z) * mat->air_damp_q8) >> 8;

      int32_t nx = vx + acc[i].x;
      int32_t ny = vy + acc[i].y;
      int32_t nz = vz + acc[i].z;
      if (nx > 600) nx = 600; else if (nx < -600) nx = -600;
      if (ny > 600) ny = 600; else if (ny < -600) ny = -600;
      if (nz > 600) nz = 600; else if (nz < -600) nz = -600;

      prev_pos[i] = pos[i];
      pos[i].x += nx;
      pos[i].y += ny;
      pos[i].z += nz;

      if (pos[i].y < FLOOR_Y) {
        int32_t cvy = pos[i].y - prev_pos[i].y;
        int32_t cvx = pos[i].x - prev_pos[i].x;
        int32_t cvz = pos[i].z - prev_pos[i].z;
        pos[i].y = FLOOR_Y;
        prev_pos[i].y = FLOOR_Y + ((cvy * mat->bounce_q8) >> 8);
        prev_pos[i].x = pos[i].x - ((cvx * mat->fric_q8) >> 8);
        prev_pos[i].z = pos[i].z - ((cvz * mat->fric_q8) >> 8);
      } else if (pos[i].y > 5 * FP_ONE) {
        int32_t cvy = pos[i].y - prev_pos[i].y;
        pos[i].y = 5 * FP_ONE;
        prev_pos[i].y = (5 * FP_ONE) + ((cvy * mat->bounce_q8) >> 8);
      }

      if (pos[i].x < -WALL_LIM) {
        int32_t cvx = pos[i].x - prev_pos[i].x;
        pos[i].x = -WALL_LIM;
        prev_pos[i].x = -WALL_LIM + ((cvx * mat->bounce_q8) >> 8);
      } else if (pos[i].x > WALL_LIM) {
        int32_t cvx = pos[i].x - prev_pos[i].x;
        pos[i].x = WALL_LIM;
        prev_pos[i].x = WALL_LIM + ((cvx * mat->bounce_q8) >> 8);
      }

      if (pos[i].z < -WALL_LIM) {
        int32_t cvz = pos[i].z - prev_pos[i].z;
        pos[i].z = -WALL_LIM;
        prev_pos[i].z = -WALL_LIM + ((cvz * mat->bounce_q8) >> 8);
      } else if (pos[i].z > WALL_LIM) {
        int32_t cvz = pos[i].z - prev_pos[i].z;
        pos[i].z = WALL_LIM;
        prev_pos[i].z = WALL_LIM + ((cvz * mat->bounce_q8) >> 8);
      }
    }
  }

  /* Update bounding-box deformation ratio (h% and w%) */
  int32_t min_x = pos[0].x, max_x = pos[0].x;
  int32_t min_y = pos[0].y, max_y = pos[0].y;
  for (int i = 1; i < num_nodes; i++) {
    if (pos[i].x < min_x) min_x = pos[i].x;
    if (pos[i].x > max_x) max_x = pos[i].x;
    if (pos[i].y < min_y) min_y = pos[i].y;
    if (pos[i].y > max_y) max_y = pos[i].y;
  }
  cur_h_pct = ((max_y - min_y) * 100) / rest_h;
  cur_w_pct = ((max_x - min_x) * 100) / rest_w;
}

// ----------------------------------------------------------------------------
// 3D SOFTWARE RASTERIZER (PAINTER'S + FLAT / GOURAUD / WIRE)
// ----------------------------------------------------------------------------
static inline uint16_t shade_rgb565(uint16_t base, int32_t lit) {
  if (lit < 0)
    lit = 0;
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

static void init_background_lut(void) {
  for (int y = 0; y < SCREEN_HEIGHT; y++) {
    uint16_t bg;
    if (y < 76) {
      uint32_t r = 1 + (uint32_t)(y * 3) / 76U;
      uint32_t g = 4 + (uint32_t)(y * 8) / 76U;
      uint32_t b = 5 + (uint32_t)(y * 7) / 76U;
      bg = RGB565(r, g, b);
    } else {
      int fy = y - 76;
      uint32_t r = 3 + (uint32_t)(fy * 2) / 124U;
      uint32_t g = 7 + (uint32_t)(fy * 4) / 124U;
      uint32_t b = 5 + (uint32_t)(fy * 3) / 124U;
      bg = RGB565(r, g, b);
    }
    bg_row_pair[y] = ((uint32_t)bg << 16) | (uint32_t)bg;
  }
}

static void draw_background(int page) {
  volatile uint32_t *vram32 = (volatile uint32_t *)bsp_vram_page(page);
  for (int y = 0; y < SCREEN_HEIGHT; y++) {
    uint32_t pair = bg_row_pair[y];
    volatile uint32_t *row32 = &vram32[y * (SCREEN_WIDTH / 2)];
    for (int x = 0; x < SCREEN_WIDTH / 2; x += 4) {
      row32[x]     = pair;
      row32[x + 1] = pair;
      row32[x + 2] = pair;
      row32[x + 3] = pair;
    }
  }
}

static void draw_line_fast(int page, int x0, int y0, int x1, int y1,
                           uint16_t color) {
  int dx = iabs(x1 - x0);
  int sx = (x0 < x1) ? 1 : -1;
  int dy = -iabs(y1 - y0);
  int sy = (y0 < y1) ? 1 : -1;
  int sy_off = (y0 < y1) ? SCREEN_WIDTH : -SCREEN_WIDTH;
  int err = dx + dy;
  volatile uint16_t *vram = bsp_vram_page(page);

  if ((uint32_t)x0 < SCREEN_WIDTH && (uint32_t)y0 < SCREEN_HEIGHT &&
      (uint32_t)x1 < SCREEN_WIDTH && (uint32_t)y1 < SCREEN_HEIGHT) {
    volatile uint16_t *p = &vram[y0 * SCREEN_WIDTH + x0];
    while (1) {
      *p = color;
      if (x0 == x1 && y0 == y1)
        break;
      int e2 = err << 1;
      if (e2 >= dy) {
        err += dy;
        x0 += sx;
        p += sx;
      }
      if (e2 <= dx) {
        err += dx;
        y0 += sy;
        p += sy_off;
      }
    }
    return;
  }

  while (1) {
    if ((uint32_t)x0 < SCREEN_WIDTH && (uint32_t)y0 < SCREEN_HEIGHT)
      vram[(uint32_t)y0 * SCREEN_WIDTH + (uint32_t)x0] = color;
    if (x0 == x1 && y0 == y1)
      break;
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

static int project_point(Vec3 p, int32_t cy, int32_t sy, int32_t cp,
                         int32_t sp, int16_t *sx_out, int16_t *sy_out,
                         int32_t *depth_out, Vec3 *view_out) {
  int32_t x1 = (p.x * cy - p.z * sy) >> 8;
  int32_t z1 = (p.x * sy + p.z * cy) >> 8;
  int32_t y2 = (p.y * cp - z1 * sp) >> 8;
  int32_t z2 = (p.y * sp + z1 * cp) >> 8;

  if (view_out) {
    view_out->x = x1;
    view_out->y = y2;
    view_out->z = z2;
  }

  int32_t depth = cam_dist - z2;
  if (depth < FP_ONE)
    depth = FP_ONE;

  /* focal = 230 in Q12.12: screen_x = 160 + (x1 * 230) / depth */
  int32_t inv_z = (230 << FP_SHIFT) / depth;
  *sx_out = (int16_t)(160 + ((x1 * inv_z) >> FP_SHIFT));
  *sy_out = (int16_t)(98 - ((y2 * inv_z) >> FP_SHIFT));
  if (depth_out)
    *depth_out = depth;
  return (cam_dist - z2) >= FP_ONE;
}

static void draw_floor_grid(int page, int32_t cy, int32_t sy, int32_t cp,
                            int32_t sp) {
  const uint16_t grid_col = RGB565(6, 16, 10);
  const uint16_t axis_col = RGB565(9, 24, 14);
  const int32_t lim = 4 * FP_ONE;

  for (int g = -4; g <= 4; g += 2) {
    int32_t coord = g * FP_ONE;
    uint16_t col = (g == 0) ? axis_col : grid_col;

    int16_t x0, y0, x1, y1;
    if (project_point((Vec3){coord, FLOOR_Y, -lim}, cy, sy, cp, sp, &x0, &y0,
                      0, 0) &&
        project_point((Vec3){coord, FLOOR_Y, lim}, cy, sy, cp, sp, &x1, &y1,
                      0, 0)) {
      draw_line_fast(page, x0, y0, x1, y1, col);
    }

    if (project_point((Vec3){-lim, FLOOR_Y, coord}, cy, sy, cp, sp, &x0, &y0,
                      0, 0) &&
        project_point((Vec3){lim, FLOOR_Y, coord}, cy, sy, cp, sp, &x1, &y1,
                      0, 0)) {
      draw_line_fast(page, x0, y0, x1, y1, col);
    }
  }
}

static void fill_span_flat(volatile uint16_t *row, int xl, int xr,
                           uint16_t color) {
  if (xl > xr)
    return;
  if ((xl & 1) && xl <= xr) {
    row[xl++] = color;
  }
  uint32_t pair = ((uint32_t)color << 16) | (uint32_t)color;
  volatile uint32_t *row32 = (volatile uint32_t *)row;
  while (xl + 1 <= xr) {
    row32[xl >> 1] = pair;
    xl += 2;
  }
  if (xl <= xr) {
    row[xl] = color;
  }
}

static void raster_flat_tri(int page, int x0, int y0, int x1, int y1, int x2,
                            int y2, uint16_t color) {
  if (y0 > y1) {
    int tx = x0, ty = y0;
    x0 = x1; y0 = y1; x1 = tx; y1 = ty;
  }
  if (y1 > y2) {
    int tx = x1, ty = y1;
    x1 = x2; y1 = y2; x2 = tx; y2 = ty;
  }
  if (y0 > y1) {
    int tx = x0, ty = y0;
    x0 = x1; y0 = y1; x1 = tx; y1 = ty;
  }

  int total_h = y2 - y0;
  if (total_h <= 0 || y2 < 0 || y0 >= SCREEN_HEIGHT)
    return;

  volatile uint16_t *vram = bsp_vram_page(page);
  int32_t dxa = ((x2 - x0) << 12) / total_h;
  int32_t xa_q12 = (x0 << 12);

  int h1 = y1 - y0;
  if (h1 > 0) {
    int32_t dxb = ((x1 - x0) << 12) / h1;
    int32_t xb_q12 = (x0 << 12);
    int ys = (y0 < 0) ? 0 : y0;
    int ye = (y1 >= SCREEN_HEIGHT) ? (SCREEN_HEIGHT - 1) : y1;
    if (ys > y0) {
      int skip = ys - y0;
      xa_q12 += dxa * skip;
      xb_q12 += dxb * skip;
    }
    for (int y = ys; y < ye; y++) {
      int xl = xa_q12 >> 12;
      int xr = xb_q12 >> 12;
      if (xl > xr) { int t = xl; xl = xr; xr = t; }
      if (xr >= 0 && xl < SCREEN_WIDTH) {
        if (xl < 0) xl = 0;
        if (xr >= SCREEN_WIDTH) xr = SCREEN_WIDTH - 1;
        fill_span_flat(&vram[y * SCREEN_WIDTH], xl, xr, color);
      }
      xa_q12 += dxa;
      xb_q12 += dxb;
    }
    xa_q12 = (x0 << 12) + dxa * h1;
  }

  int h2 = y2 - y1;
  if (h2 > 0) {
    int32_t dxb = ((x2 - x1) << 12) / h2;
    int32_t xb_q12 = (x1 << 12);
    int ys = (y1 < 0) ? 0 : y1;
    int ye = (y2 >= SCREEN_HEIGHT) ? (SCREEN_HEIGHT - 1) : y2;
    if (ys > y1) {
      int skip = ys - y1;
      xa_q12 += dxa * skip;
      xb_q12 += dxb * skip;
    }
    for (int y = ys; y <= ye; y++) {
      int xl = xa_q12 >> 12;
      int xr = xb_q12 >> 12;
      if (xl > xr) { int t = xl; xl = xr; xr = t; }
      if (xr >= 0 && xl < SCREEN_WIDTH) {
        if (xl < 0) xl = 0;
        if (xr >= SCREEN_WIDTH) xr = SCREEN_WIDTH - 1;
        fill_span_flat(&vram[y * SCREEN_WIDTH], xl, xr, color);
      }
      xa_q12 += dxa;
      xb_q12 += dxb;
    }
  }
}

static void raster_gouraud_tri(int page, int x0, int y0, int16_t l0, int x1,
                               int y1, int16_t l1, int x2, int y2, int16_t l2,
                               uint16_t base_color) {
  if (y0 > y1) {
    int tx = x0, ty = y0; int16_t tl = l0;
    x0 = x1; y0 = y1; l0 = l1; x1 = tx; y1 = ty; l1 = tl;
  }
  if (y1 > y2) {
    int tx = x1, ty = y1; int16_t tl = l1;
    x1 = x2; y1 = y2; l1 = l2; x2 = tx; y2 = ty; l2 = tl;
  }
  if (y0 > y1) {
    int tx = x0, ty = y0; int16_t tl = l0;
    x0 = x1; y0 = y1; l0 = l1; x1 = tx; y1 = ty; l1 = tl;
  }

  int total_h = y2 - y0;
  if (total_h <= 0 || y2 < 0 || y0 >= SCREEN_HEIGHT)
    return;

  int32_t dx1 = x1 - x0, dy1 = y1 - y0;
  int32_t dx2 = x2 - x0, dy2 = y2 - y0;
  int32_t area = dx1 * dy2 - dx2 * dy1;
  if (area == 0)
    return;

  int32_t dl_dx = (((int32_t)(l1 - l0) * dy2 - (int32_t)(l2 - l0) * dy1) << 12) / area;
  int32_t dxa = (dx2 << 12) / total_h;
  int32_t dla = ((int32_t)(l2 - l0) << 12) / total_h;
  int32_t xa_q12 = (x0 << 12);
  int32_t la_q12 = ((int32_t)l0 << 12);

  volatile uint16_t *vram = bsp_vram_page(page);

  int h1 = y1 - y0;
  if (h1 > 0) {
    int32_t dxb = ((x1 - x0) << 12) / h1;
    int32_t dlb = ((int32_t)(l1 - l0) << 12) / h1;
    int32_t xb_q12 = (x0 << 12);
    int32_t lb_q12 = ((int32_t)l0 << 12);
    int ys = (y0 < 0) ? 0 : y0;
    int ye = (y1 >= SCREEN_HEIGHT) ? (SCREEN_HEIGHT - 1) : y1;
    if (ys > y0) {
      int skip = ys - y0;
      xa_q12 += dxa * skip; la_q12 += dla * skip;
      xb_q12 += dxb * skip; lb_q12 += dlb * skip;
    }
    for (int y = ys; y < ye; y++) {
      int xl = xa_q12 >> 12;
      int xr = xb_q12 >> 12;
      int32_t lcur = la_q12;
      if (xl > xr) { int t = xl; xl = xr; xr = t; lcur = lb_q12; }
      if (xr >= 0 && xl < SCREEN_WIDTH) {
        if (xl < 0) { lcur += dl_dx * (-xl); xl = 0; }
        if (xr >= SCREEN_WIDTH) xr = SCREEN_WIDTH - 1;
        volatile uint16_t *row = &vram[y * SCREEN_WIDTH];
        for (int x = xl; x <= xr; x++) {
          row[x] = shade_rgb565(base_color, lcur >> 12);
          lcur += dl_dx;
        }
      }
      xa_q12 += dxa; la_q12 += dla;
      xb_q12 += dxb; lb_q12 += dlb;
    }
    xa_q12 = (x0 << 12) + dxa * h1;
    la_q12 = ((int32_t)l0 << 12) + dla * h1;
  }

  int h2 = y2 - y1;
  if (h2 > 0) {
    int32_t dxb = ((x2 - x1) << 12) / h2;
    int32_t dlb = ((int32_t)(l2 - l1) << 12) / h2;
    int32_t xb_q12 = (x1 << 12);
    int32_t lb_q12 = ((int32_t)l1 << 12);
    int ys = (y1 < 0) ? 0 : y1;
    int ye = (y2 >= SCREEN_HEIGHT) ? (SCREEN_HEIGHT - 1) : y2;
    if (ys > y1) {
      int skip = ys - y1;
      xa_q12 += dxa * skip; la_q12 += dla * skip;
      xb_q12 += dxb * skip; lb_q12 += dlb * skip;
    }
    for (int y = ys; y <= ye; y++) {
      int xl = xa_q12 >> 12;
      int xr = xb_q12 >> 12;
      int32_t lcur = la_q12;
      if (xl > xr) { int t = xl; xl = xr; xr = t; lcur = lb_q12; }
      if (xr >= 0 && xl < SCREEN_WIDTH) {
        if (xl < 0) { lcur += dl_dx * (-xl); xl = 0; }
        if (xr >= SCREEN_WIDTH) xr = SCREEN_WIDTH - 1;
        volatile uint16_t *row = &vram[y * SCREEN_WIDTH];
        for (int x = xl; x <= xr; x++) {
          row[x] = shade_rgb565(base_color, lcur >> 12);
          lcur += dl_dx;
        }
      }
      xa_q12 += dxa; la_q12 += dla;
      xb_q12 += dxb; lb_q12 += dlb;
    }
  }
}

static void render_scene(int page) {
  draw_background(page);

  int32_t cy = icos(cam_yaw);
  int32_t sy = isin(cam_yaw);
  int32_t cp = icos(cam_pitch);
  int32_t sp = isin(cam_pitch);

  draw_floor_grid(page, cy, sy, cp, sp);

  /* Project body nodes and floor shadow nodes */
  for (int i = 0; i < num_nodes; i++) {
    project_point(pos[i], cy, sy, cp, sp, &proj_x[i], &proj_y[i], &proj_z[i],
                  &view_v[i]);
    project_point((Vec3){pos[i].x, FLOOR_Y, pos[i].z}, cy, sy, cp, sp, &sh_x[i],
                  &sh_y[i], &sh_z[i], 0);
    vert_norm[i] = (Vec3){0, 0, 0};
  }

  /* Drop shadow on floor (backface-culled downward projection) */
  const uint16_t shadow_col = RGB565(1, 3, 2);
  for (int i = 0; i < num_tris; i++) {
    uint8_t i0 = tris[i].v0, i1 = tris[i].v1, i2 = tris[i].v2;
    int32_t area = (int32_t)(sh_x[i1] - sh_x[i0]) * (sh_y[i2] - sh_y[i0]) -
                   (int32_t)(sh_y[i1] - sh_y[i0]) * (sh_x[i2] - sh_x[i0]);
    if (area >= 0)
      continue;
    raster_flat_tri(page, sh_x[i0], sh_y[i0], sh_x[i1], sh_y[i1], sh_x[i2],
                    sh_y[i2], shadow_col);
  }

  /* View-space light vector (Q8) & Blinn-Phong half-vector (Q8) */
  const int32_t lx = 115, ly = 165, lz = 158;  /* ~unit Q8 */
  const int32_t hx = 63, hy = 91, hz = 229;    /* normalize(L + (0,0,256)) */

  const uint16_t base_col = palettes[cur_pal].base;
  const int cull = (cur_shape != SHAPE_CLOTH);

  int visible_count = 0;
  for (int i = 0; i < num_tris; i++) {
    uint8_t i0 = tris[i].v0, i1 = tris[i].v1, i2 = tris[i].v2;
    int x0 = proj_x[i0], y0 = proj_y[i0];
    int x1 = proj_x[i1], y1 = proj_y[i1];
    int x2 = proj_x[i2], y2 = proj_y[i2];

    int32_t area = (x1 - x0) * (y2 - y0) - (y1 - y0) * (x2 - x0);
    if (area == 0)
      continue;
    if (cull && area > 0)
      continue;

    /* Compute view-space face normal (shifted down to avoid overflow) */
    int32_t e1x = (view_v[i1].x - view_v[i0].x) >> 4;
    int32_t e1y = (view_v[i1].y - view_v[i0].y) >> 4;
    int32_t e1z = (view_v[i1].z - view_v[i0].z) >> 4;
    int32_t e2x = (view_v[i2].x - view_v[i0].x) >> 4;
    int32_t e2y = (view_v[i2].y - view_v[i0].y) >> 4;
    int32_t e2z = (view_v[i2].z - view_v[i0].z) >> 4;

    int32_t nx = e1y * e2z - e1z * e2y;
    int32_t ny = e1z * e2x - e1x * e2z;
    int32_t nz = e1x * e2y - e1y * e2x;
    if (!cull && area > 0) {
      nx = -nx;
      ny = -ny;
      nz = -nz;
    }

    /* Normalize normal to Q8 */
    while (iabs(nx) > 16384 || iabs(ny) > 16384 || iabs(nz) > 16384) {
      nx >>= 2;
      ny >>= 2;
      nz >>= 2;
    }
    uint32_t n2 = (uint32_t)(nx * nx + ny * ny + nz * nz);
    int32_t nlen = (int32_t)isqrt_u32(n2);
    if (nlen > 0) {
      int32_t inv_n = (1 << 16) / nlen;
      nx = (nx * inv_n) >> 8;
      ny = (ny * inv_n) >> 8;
      nz = (nz * inv_n) >> 8;
    }

    if (cur_mode == MODE_GOURAUD) {
      vert_norm[i0].x += nx; vert_norm[i0].y += ny; vert_norm[i0].z += nz;
      vert_norm[i1].x += nx; vert_norm[i1].y += ny; vert_norm[i1].z += nz;
      vert_norm[i2].x += nx; vert_norm[i2].y += ny; vert_norm[i2].z += nz;
    } else {
      int32_t diff = (nx * lx + ny * ly + nz * lz) >> 8;
      if (diff < 0) diff = 0;
      int32_t sdot = (nx * hx + ny * hy + nz * hz) >> 8;
      int32_t spec = 0;
      if (sdot > 0) {
        int32_t s2 = (sdot * sdot) >> 8;
        int32_t s4 = (s2 * s2) >> 8;
        int32_t s8 = (s4 * s4) >> 8;
        spec = (s8 * 160) >> 8;
      }
      tri_color[i] = shade_rgb565(base_col, 56 + ((diff * 200) >> 8) + spec);
    }

    sort_idx[visible_count] = (uint8_t)i;
    sort_depth[visible_count] = proj_z[i0] + proj_z[i1] + proj_z[i2];
    visible_count++;
  }

  /* If Gouraud, normalize accumulated vertex normals & compute per-vertex lit */
  if (cur_mode == MODE_GOURAUD) {
    for (int i = 0; i < num_nodes; i++) {
      int32_t nx = vert_norm[i].x;
      int32_t ny = vert_norm[i].y;
      int32_t nz = vert_norm[i].z;
      uint32_t n2 = (uint32_t)(nx * nx + ny * ny + nz * nz);
      int32_t nlen = (int32_t)isqrt_u32(n2);
      if (nlen > 0) {
        int32_t inv_n = (1 << 16) / nlen;
        nx = (nx * inv_n) >> 8;
        ny = (ny * inv_n) >> 8;
        nz = (nz * inv_n) >> 8;
      }
      int32_t diff = (nx * lx + ny * ly + nz * lz) >> 8;
      if (diff < 0) diff = 0;
      int32_t sdot = (nx * hx + ny * hy + nz * hz) >> 8;
      int32_t spec = 0;
      if (sdot > 0) {
        int32_t s2 = (sdot * sdot) >> 8;
        int32_t s4 = (s2 * s2) >> 8;
        int32_t s8 = (s4 * s4) >> 8;
        spec = (s8 * 160) >> 8;
      }
      vert_lit[i] = (int16_t)(56 + ((diff * 200) >> 8) + spec);
    }
  }

  /* Painter's algorithm: insertion sort descending by average depth (far -> near) */
  for (int i = 1; i < visible_count; i++) {
    uint8_t ki = sort_idx[i];
    int32_t kd = sort_depth[i];
    int j = i - 1;
    while (j >= 0 && sort_depth[j] < kd) {
      sort_idx[j + 1] = sort_idx[j];
      sort_depth[j + 1] = sort_depth[j];
      j--;
    }
    sort_idx[j + 1] = ki;
    sort_depth[j + 1] = kd;
  }

  const uint16_t wire_col = palettes[cur_pal].wire;

  for (int k = 0; k < visible_count; k++) {
    int ti = sort_idx[k];
    uint8_t i0 = tris[ti].v0, i1 = tris[ti].v1, i2 = tris[ti].v2;
    int x0 = proj_x[i0], y0 = proj_y[i0];
    int x1 = proj_x[i1], y1 = proj_y[i1];
    int x2 = proj_x[i2], y2 = proj_y[i2];

    if (cur_mode == MODE_WIRE) {
      if (ti & 1) {
        draw_line_fast(page, x1, y1, x2, y2, wire_col);
        draw_line_fast(page, x2, y2, x0, y0, wire_col);
      } else {
        draw_line_fast(page, x0, y0, x1, y1, wire_col);
        draw_line_fast(page, x1, y1, x2, y2, wire_col);
      }
    } else if (cur_mode == MODE_GOURAUD) {
      raster_gouraud_tri(page, x0, y0, vert_lit[i0], x1, y1, vert_lit[i1], x2,
                         y2, vert_lit[i2], base_col);
    } else {
      raster_flat_tri(page, x0, y0, x1, y1, x2, y2, tri_color[ti]);
      if (cur_mode == MODE_FLAT_WIRE) {
        if (ti & 1) {
          draw_line_fast(page, x1, y1, x2, y2, wire_col);
          draw_line_fast(page, x2, y2, x0, y0, wire_col);
        } else {
          draw_line_fast(page, x0, y0, x1, y1, wire_col);
          draw_line_fast(page, x1, y1, x2, y2, wire_col);
        }
      }
    }
  }
}

// ----------------------------------------------------------------------------
// HUD, HELP & UART TELEMETRY
// ----------------------------------------------------------------------------
static void draw_hud(int page) {
  if (show_hud) {
    gfx_fill_rect(page, 0, SCREEN_HEIGHT - 12, SCREEN_WIDTH, 12,
                  RGB565(2, 4, 3));
    char line[56];
    char *p = line;
    p = fmt_append_str(p, shape_names[cur_shape]);
    p = fmt_append_str(p, " ");
    p = fmt_append_str(p, materials[cur_mat].name);
    p = fmt_append_str(p, " ");
    p = fmt_append_str(p, mode_names[cur_mode]);
    if (last_total_us > 0) {
      uint32_t ms = (last_total_us + 500U) / 1000U;
      uint32_t fps = 1000000U / last_total_us;
      if (vsync_on && fps > 60U)
        fps = 60U;
      p = fmt_append_str(p, " ");
      p = fmt_append_u32(p, fps);
      p = fmt_append_str(p, "fps(");
      p = fmt_append_u32(p, ms);
      p = fmt_append_str(p, "ms)");
    }
    gfx_draw_str_8x8(page, 4, SCREEN_HEIGHT - 10, line, GFX_WHITE);
    gfx_draw_str_8x8(page, SCREEN_WIDTH - 52, SCREEN_HEIGHT - 10, "H:Help",
                     GFX_CYAN);
  }

  if (show_help) {
    int w = 296, h = 166;
    int x = (SCREEN_WIDTH - w) / 2;
    int y = (SCREEN_HEIGHT - h) / 2;
    gfx_fill_rect(page, x, y, w, h, GFX_WHITE);
    gfx_fill_rect(page, x + 2, y + 2, w - 4, h - 4, RGB565(3, 6, 5));
    gfx_draw_str_8x8(page, x + 36, y + 8,   "3D SOFT-BODY PHYSICS", GFX_CYAN);
    gfx_draw_str_8x8(page, x + 10, y + 24,  "1-4/N : Cube/Tower/Ball/Cloth", GFX_YELLOW);
    gfx_draw_str_8x8(page, x + 10, y + 38,  "B     : Material (Jello/etc)", GFX_YELLOW);
    gfx_draw_str_8x8(page, x + 10, y + 52,  "M / C : Render Mode / Palette", GFX_WHITE);
    gfx_draw_str_8x8(page, x + 10, y + 66,  "Space : Toss  F:Poke  E:Jolt", GFX_WHITE);
    gfx_draw_str_8x8(page, x + 10, y + 80,  "G     : Gravity (Norm/Low/0)", GFX_WHITE);
    gfx_draw_str_8x8(page, x + 10, y + 94,  "WASD  : Orbit  I/O: Zoom", GFX_WHITE);
    gfx_draw_str_8x8(page, x + 10, y + 108, "T     : Auto-Toss  L:Orbit", GFX_WHITE);
    gfx_draw_str_8x8(page, x + 10, y + 122, "P     : Pause  V:VSync X:HUD", GFX_WHITE);
    gfx_draw_str_8x8(page, x + 10, y + 136, "R     : Reset  Q:Quit", GFX_WHITE);
  }
}

static void print_telemetry(void) {
  char buf[160];
  char *p = buf;
  p = fmt_append_str(p, "[SOFT3D] shape=");
  p = fmt_append_str(p, shape_names[cur_shape]);
  p = fmt_append_str(p, " mat=");
  p = fmt_append_str(p, materials[cur_mat].name);
  p = fmt_append_str(p, " mode=");
  p = fmt_append_str(p, mode_names[cur_mode]);
  p = fmt_append_str(p, " phys=");
  p = fmt_append_u32(p, last_phys_us);
  p = fmt_append_str(p, "us rend=");
  p = fmt_append_u32(p, last_rend_us);
  p = fmt_append_str(p, "us total=");
  p = fmt_append_u32(p, last_total_us);
  p = fmt_append_str(p, "us fps=");
  p = fmt_append_u32(p, (last_total_us > 0U) ? (1000000U / last_total_us) : 0U);
  p = fmt_append_str(p, " cyc=");
  p = fmt_append_u32(p, last_cycles);
  p = fmt_append_str(p, " h=");
  p = fmt_append_u32(p, (uint32_t)cur_h_pct);
  p = fmt_append_str(p, "% w=");
  p = fmt_append_u32(p, (uint32_t)cur_w_pct);
  p = fmt_append_str(p, "%\n");
  bsp_puts(buf);
}

// ----------------------------------------------------------------------------
// MAIN LOOP
// ----------------------------------------------------------------------------
int main(void) {
  init_background_lut();
  init_body(SHAPE_CUBE);
  bsp_set_vsync(vsync_on);

  bsp_puts("\n=== Risk-V 3D Soft-Body Physics Simulation (RV32IM) ===\n");
  bsp_puts("Keys: 1-4/N shape, B mat, M mode, C color, Space toss, F poke, E jolt, G grav, WASD orbit, T auto-toss, V vsync, H help, Q quit\n");

  uint32_t active_page = 0;

  while (1) {
    if (bsp_key_avail()) {
      uint8_t key = (uint8_t)bsp_getc();
      if (key == '1') {
        init_body(SHAPE_CUBE);
        print_telemetry();
      } else if (key == '2') {
        init_body(SHAPE_TOWER);
        print_telemetry();
      } else if (key == '3') {
        init_body(SHAPE_BALL);
        print_telemetry();
      } else if (key == '4') {
        init_body(SHAPE_CLOTH);
        print_telemetry();
      } else if (key == 'n' || key == 'N') {
        init_body((cur_shape + 1) % NUM_SHAPES);
        print_telemetry();
      } else if (key == 'b' || key == 'B') {
        cur_mat = (cur_mat + 1) % NUM_MATERIALS;
        print_telemetry();
      } else if (key == 'm' || key == 'M') {
        cur_mode = (cur_mode + 1) % NUM_MODES;
        print_telemetry();
      } else if (key == 'c' || key == 'C') {
        cur_pal = (cur_pal + 1) % NUM_PALETTES;
      } else if (key == ' ') {
        apply_toss_impulse(FP_ONE / 9, FP_ONE / 14);
      } else if (key == 'f' || key == 'F') {
        apply_shear_slap();
      } else if (key == 'e' || key == 'E') {
        for (int i = 0; i < num_nodes; i++) {
          if (!pinned[i]) {
            prev_pos[i].y -= FP_ONE / 14;
            prev_pos[i].x += ((i & 1) ? 1 : -1) * (FP_ONE / 24);
          }
        }
      } else if (key == 'g' || key == 'G') {
        grav_mode = (grav_mode + 1) % 3;
      } else if (key == 'w' || key == 'W') {
        cam_pitch -= 3;
      } else if (key == 's' || key == 'S') {
        cam_pitch += 3;
      } else if (key == 'a' || key == 'A') {
        cam_yaw -= 4;
      } else if (key == 'd' || key == 'D') {
        cam_yaw += 4;
      } else if (key == 'i' || key == 'I' || key == '+') {
        if (cam_dist > 5 * FP_ONE) cam_dist -= FP_ONE / 2;
      } else if (key == 'o' || key == 'O' || key == '-') {
        if (cam_dist < 14 * FP_ONE) cam_dist += FP_ONE / 2;
      } else if (key == 't' || key == 'T') {
        auto_toss = !auto_toss;
      } else if (key == 'l' || key == 'L') {
        auto_orbit = !auto_orbit;
      } else if (key == 'p' || key == 'P') {
        paused = !paused;
      } else if (key == 'v' || key == 'V') {
        vsync_on = !vsync_on;
        bsp_set_vsync(vsync_on);
      } else if (key == 'x' || key == 'X') {
        show_hud = !show_hud;
      } else if (key == 'h' || key == 'H') {
        show_help = !show_help;
      } else if (key == 'r' || key == 'R') {
        cam_yaw = 24;
        cam_pitch = 16;
        cam_dist = 10 * FP_ONE;
        grav_mode = 0;
        paused = 0;
        init_body(cur_shape);
      } else if (key == 'q' || key == 'Q' || key == 27) {
        break;
      }
    }

    uint64_t c0 = bsp_read_cycle();
    uint64_t t0 = bsp_time_us();

    if (!paused) {
      step_physics();
      toss_timer++;
      if (auto_toss && toss_timer >= 95U) {
        toss_timer = 0;
        toss_phase++;
        if (toss_phase & 1U) {
          apply_toss_impulse(FP_ONE / 9, FP_ONE / 16);
        } else {
          apply_shear_slap();
        }
      }
    }

    uint64_t t1 = bsp_time_us();

    uint32_t back_page = active_page ^ 1U;
    render_scene((int)back_page);
    draw_hud((int)back_page);

    uint64_t t2 = bsp_time_us();
    uint64_t c1 = bsp_read_cycle();

    last_phys_us = (uint32_t)(t1 - t0);
    last_rend_us = (uint32_t)(t2 - t1);
    last_total_us = (uint32_t)(t2 - t0);
    last_cycles = (uint32_t)(c1 - c0);

    active_page = back_page;
    bsp_present_page((int)active_page);

    if (frame_count == 0 || (frame_count % 15U) == 0U)
      print_telemetry();
    frame_count++;

    if (auto_orbit)
      cam_yaw += 1;
  }

  bsp_exit();
  return 0;
}
