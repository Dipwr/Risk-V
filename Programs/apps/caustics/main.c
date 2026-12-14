/* ============================================================================
 * RV32IM BARE-METAL 3D VOLUMETRIC CAUSTICS RENDERER (NATIVE 320x190 RGB565)
 * ============================================================================
 * Features:
 *   - Full native 320x190 3D Q16.16 fixed-point raytracing & volumetric fog
 *   - Crisp 3D glass spheres (Fresnel + Blinn-Phong + double refraction) and
 *     beveled mirror slabs inside a studio Cornell box
 *   - Depth-tested 3D volumetric photon beams + 3x3 Gaussian wall/floor caustics
 *   - 3 clean 2-sphere scenes:
 *       1. DualOrb    - spotlight -> Sphere 1 -> Mirror -> Sphere 2 -> wall
 *       2. TwoSpheres - spotlight -> Sphere 1 -> waist -> Sphere 2 -> wall
 *       3. MirrorLoop - Sphere 1 -> Mirror 1 -> Mirror 2 -> Sphere 2
 *   - Live color theme switching (Warm / Cyan / Gold) & HDR exposure (+/-)
 *   - Zero-flicker Help menu & HUD
 * ============================================================================
 */

#include "bsp.h"
#include "fmt.h"
#include "gfx.h"
#include "imath.h"
#include <stdint.h>

/* ============================================================================
 * DISPLAY & NATIVE 320x190 BUFFERS
 * ============================================================================ */
#define VIEW_W      320
#define VIEW_H      190
#define VIEW_PIXELS (VIEW_W * VIEW_H)
#define HUD_Y       190
#define HUD_H       10

#define BOX_X FX(1.45)
#define BOX_Y FX(1.00)
#define BOX_Z FX(1.10)

#define MAX_SPHERES 2
#define MAX_SLABS   2
#define MAX_BOUNCES 8

#define COLOR_HUD_BG RGB565(2, 4, 6)
#define COLOR_GRAY   RGB565(8, 16, 8)

/* Full 320x190 HDR volumetric fog + wall caustic buffer (121,600 B) */
static uint16_t acc[VIEW_PIXELS];

/* Full 320x190 quantized 8-bit opaque camera depth buffer (60,800 B) */
static uint8_t zbuf[VIEW_PIXELS];

/* ============================================================================
 * Q16.16 FIXED-POINT MATH & 3D VECTOR ENGINE
 * ============================================================================ */
#define FX_SHIFT 16
#define FX_ONE   65536
#define FX_HALF  32768
#define FX(x)    ((int32_t)((x) * 65536.0))

static inline int32_t fx_mul(int32_t a, int32_t b) {
  return (int32_t)(((int64_t)a * (int64_t)b) >> FX_SHIFT);
}

static inline int32_t fx_abs(int32_t a) { return (a < 0) ? -a : a; }

static inline int32_t fx_clamp(int32_t v, int32_t lo, int32_t hi) {
  if (v < lo)
    return lo;
  if (v > hi)
    return hi;
  return v;
}

static int32_t fx_sqrt(int32_t x) {
  if (x <= 0)
    return 0;
  uint32_t ux = (uint32_t)x;
  if (ux < (1U << 16))
    return (int32_t)isqrt_u32(ux << 16);
  if (ux < (1U << 24))
    return (int32_t)(isqrt_u32(ux << 8) << 4);
  return (int32_t)(isqrt_u32(ux) << 8);
}

/* Fast Q16.16 reciprocal using 32-bit DIVU (avoids 64-bit __divdi3) */
static int32_t fx_rcp(int32_t x) {
  if (x == 0)
    return 0x7FFFFFFF;
  int neg = (x < 0);
  uint32_t ux = (uint32_t)(neg ? -x : x);
  if (ux <= 2U)
    return neg ? -0x7FFFFFFF : 0x7FFFFFFF;
  uint32_t q = 0xFFFFFFFFU / ux;
  uint32_t rem = 0xFFFFFFFFU - q * ux + 1U;
  if (rem >= ux)
    q++;
  if (q > 0x7FFFFFFFU)
    q = 0x7FFFFFFFU;
  return neg ? -(int32_t)q : (int32_t)q;
}

static inline int32_t fx_sin(uint8_t a) { return ((int32_t)isin(a)) << 8; }
static inline int32_t fx_cos(uint8_t a) { return ((int32_t)icos(a)) << 8; }

typedef struct {
  int32_t x, y, z;
} Vec3;

static inline Vec3 v3(int32_t x, int32_t y, int32_t z) {
  Vec3 r = {x, y, z};
  return r;
}

static inline Vec3 v3_add(Vec3 a, Vec3 b) {
  return v3(a.x + b.x, a.y + b.y, a.z + b.z);
}

static inline Vec3 v3_sub(Vec3 a, Vec3 b) {
  return v3(a.x - b.x, a.y - b.y, a.z - b.z);
}

static inline Vec3 v3_scale(Vec3 a, int32_t s) {
  return v3(fx_mul(a.x, s), fx_mul(a.y, s), fx_mul(a.z, s));
}

static inline int32_t v3_dot(Vec3 a, Vec3 b) {
  int64_t d = (int64_t)a.x * b.x + (int64_t)a.y * b.y + (int64_t)a.z * b.z;
  return (int32_t)(d >> FX_SHIFT);
}

static inline Vec3 v3_cross(Vec3 a, Vec3 b) {
  return v3(fx_mul(a.y, b.z) - fx_mul(a.z, b.y),
            fx_mul(a.z, b.x) - fx_mul(a.x, b.z),
            fx_mul(a.x, b.y) - fx_mul(a.y, b.x));
}

static Vec3 v3_norm(Vec3 a) {
  int64_t len2 = (int64_t)a.x * a.x + (int64_t)a.y * a.y + (int64_t)a.z * a.z;
  int32_t len2_fx = (int32_t)(len2 >> FX_SHIFT);
  if (len2_fx <= 16)
    return v3(0, FX_ONE, 0);
  return v3_scale(a, fx_rcp(fx_sqrt(len2_fx)));
}

static inline Vec3 v3_reflect(Vec3 I, Vec3 N) {
  int32_t d = v3_dot(I, N);
  return v3_sub(I, v3_scale(N, d << 1));
}

static int v3_refract(Vec3 I, Vec3 N, int32_t eta, Vec3 *T) {
  int32_t cos_i = -v3_dot(I, N);
  if (cos_i < 0)
    cos_i = 0;
  int32_t sin2_i = FX_ONE - fx_mul(cos_i, cos_i);
  int32_t sin2_t = fx_mul(fx_mul(eta, eta), sin2_i);
  if (sin2_t >= FX_ONE)
    return 0;
  int32_t cos_t = fx_sqrt(FX_ONE - sin2_t);
  int32_t k = fx_mul(eta, cos_i) - cos_t;
  *T = v3_norm(v3_add(v3_scale(I, eta), v3_scale(N, k)));
  return 1;
}

static int32_t fresnel_schlick(int32_t cos_i, int32_t r0) {
  int32_t m = fx_clamp(FX_ONE - cos_i, 0, FX_ONE);
  int32_t m2 = fx_mul(m, m);
  int32_t m5 = fx_mul(fx_mul(m2, m2), m);
  return r0 + fx_mul(FX_ONE - r0, m5);
}

/* ============================================================================
 * COLOR THEME LUT
 * ============================================================================ */
#define NUM_THEMES 3
static const char *const theme_names[NUM_THEMES] = {"Warm", "Cyan", "Gold"};
static uint8_t lut_r[256], lut_g[256], lut_b[256];

static void build_theme_lut(int theme) {
  for (int i = 0; i < 256; i++) {
    int r, g, b;
    if (theme == 0) {
      /* Warm: strictly neutral warm studio white (zero purple/magenta cast) */
      r = i;
      g = i;
      b = (i * 242) >> 8;
      if (i > 180) {
        int hot = i - 180;
        b += (hot * 8) / 75;
      }
    } else if (theme == 1) {
      /* Cyan: deep slate-blue fog -> crisp ice-cyan -> white-hot core */
      r = (i > 128) ? (((i - 128) * 240) >> 7) : ((i * 40) >> 7);
      g = (i * 235) >> 8;
      b = (i < 180) ? ((i * 255) / 180) : 255;
    } else {
      /* Gold: warm amber fog -> golden caustic -> white-hot core */
      r = (i < 150) ? ((i * 255) / 150) : 255;
      g = (i * 210) >> 8;
      b = (i > 110) ? (((i - 110) * 235) / 145) : ((i * 35) >> 7);
    }
    lut_r[i] = (uint8_t)fx_clamp(r, 0, 255);
    lut_g[i] = (uint8_t)fx_clamp(g, 0, 255);
    lut_b[i] = (uint8_t)fx_clamp(b, 0, 255);
  }
}

/* ============================================================================
 * 3D SCENE DEFINITIONS & CAMERA
 * ============================================================================ */
typedef struct {
  Vec3 c;
  int32_t r, r2;
} Sphere3D;

typedef struct {
  Vec3 c, u, v, n;
  int32_t hu, hv;
} Slab3D;

typedef struct {
  const char *name;
  Vec3 light_pos;
  Vec3 light_dir;
  int32_t light_spread;
  int32_t ior_default;
  int n_spheres;
  Sphere3D spheres[MAX_SPHERES];
  int n_slabs;
  Slab3D slabs[MAX_SLABS];
} Scene3D;

enum {
  SCENE_DUALORB = 0,
  SCENE_TWOSPHERES = 1,
  SCENE_MIRRORLOOP = 2,
  NUM_SCENES = 3,
};

static Scene3D sc3d;
static int cur_scene = SCENE_DUALORB;
static int cur_theme = 0;
static int show_hud = 1;
static int show_help = 0;
static int paused = 0;

static int8_t cam_yaw = 14;
static int8_t cam_pitch = 12;
static int32_t cam_dist = FX(3.75);
static int8_t light_aim = 0;
static int32_t ior_q16 = FX(1.50);
static int32_t exposure_lvl = 6;

static Vec3 cam_pos, cam_fwd, cam_right, cam_up;
static uint32_t total_photons = 0;
static uint32_t rng_u = 0x13572468U;
static uint32_t rng_v = 0x9ABCDEF0U;
static uint32_t rng_fres = 0x2468ACE1U;

static Slab3D make_slab(Vec3 c, Vec3 u_raw, Vec3 v_raw, int32_t hu, int32_t hv) {
  Slab3D s;
  s.c = c;
  s.u = v3_norm(u_raw);
  s.v = v3_norm(v_raw);
  s.n = v3_norm(v3_cross(s.u, s.v));
  s.hu = hu;
  s.hv = hv;
  return s;
}

static void load_scene(int sc) {
  cur_scene = sc;
  sc3d.n_spheres = 0;
  sc3d.n_slabs = 0;
  cam_yaw = (sc == SCENE_DUALORB) ? 14 : 12;
  cam_pitch = (sc == SCENE_DUALORB) ? 12 : 11;
  cam_dist = FX(3.75);
  light_aim = 0;

  if (sc == SCENE_DUALORB) {
    sc3d.name = "DualOrb";
    sc3d.light_pos = v3(FX(-1.22), FX(0.86), FX(-0.36));
    sc3d.light_dir = v3_norm(v3(FX(0.725), FX(-0.649), FX(0.229)));
    sc3d.light_spread = FX(0.50);
    sc3d.ior_default = FX(1.50);

    sc3d.spheres[0] = (Sphere3D){v3(FX(-0.46), FX(0.18), FX(-0.12)), FX(0.36), FX(0.1296)};
    sc3d.spheres[1] = (Sphere3D){v3(FX(0.686), FX(0.166), FX(0.239)), FX(0.28), FX(0.0784)};
    sc3d.n_spheres = 2;

    sc3d.slabs[0] = make_slab(v3(FX(0.12), FX(-0.34), FX(0.06)), v3(FX_ONE, 0, 0),
                              v3(0, 0, FX_ONE), FX(0.40), FX(0.36));
    sc3d.n_slabs = 1;
  } else if (sc == SCENE_TWOSPHERES) {
    sc3d.name = "TwoSpheres";
    sc3d.light_pos = v3(FX(-1.32), FX(0.04), FX(-0.22));
    sc3d.light_dir = v3_norm(v3(FX(0.985), FX(-0.02), FX(0.17)));
    sc3d.light_spread = FX(0.52);
    sc3d.ior_default = FX(1.50);

    sc3d.spheres[0] = (Sphere3D){v3(FX(-0.52), FX(0.02), FX(-0.08)), FX(0.38), FX(0.1444)};
    sc3d.spheres[1] = (Sphere3D){v3(FX(0.52), 0, FX(0.10)), FX(0.32), FX(0.1024)};
    sc3d.n_spheres = 2;
  } else {
    sc3d.name = "MirrorLoop";
    sc3d.light_pos = v3(FX(-1.32), FX(0.42), FX(-0.18));
    sc3d.light_dir = v3_norm(v3(FX(0.99), 0, FX(0.12)));
    sc3d.light_spread = FX(0.42);
    sc3d.ior_default = FX(1.50);

    sc3d.spheres[0] = (Sphere3D){v3(FX(-0.52), FX(0.42), FX(-0.08)), FX(0.32), FX(0.1024)};
    sc3d.spheres[1] = (Sphere3D){v3(FX(-0.36), FX(-0.42), FX(0.16)), FX(0.26), FX(0.0676)};
    sc3d.n_spheres = 2;

    sc3d.slabs[0] = make_slab(v3(FX(0.94), FX(0.42), FX(0.06)), v3(FX(0.707), FX(-0.707), 0),
                              v3(0, 0, FX_ONE), FX(0.36), FX(0.32));
    sc3d.slabs[1] = make_slab(v3(FX(0.94), FX(-0.42), FX(0.12)), v3(FX(0.707), FX(0.707), 0),
                              v3(0, 0, FX_ONE), FX(0.36), FX(0.32));
    sc3d.n_slabs = 2;
  }

  ior_q16 = sc3d.ior_default;
}

static void update_camera(void) {
  int32_t cy = fx_cos((uint8_t)cam_yaw);
  int32_t sy = fx_sin((uint8_t)cam_yaw);
  int32_t cp = fx_cos((uint8_t)cam_pitch);
  int32_t sp = fx_sin((uint8_t)cam_pitch);

  Vec3 target = v3(0, FX(-0.05), 0);
  cam_pos = v3(target.x + fx_mul(cam_dist, fx_mul(cp, sy)),
               target.y + fx_mul(cam_dist, sp),
               target.z + fx_mul(cam_dist, fx_mul(cp, cy)));
  cam_fwd = v3_norm(v3_sub(target, cam_pos));
  cam_right = v3_norm(v3_cross(cam_fwd, v3(0, FX_ONE, 0)));
  cam_up = v3_cross(cam_right, cam_fwd);
}

/* ============================================================================
 * 3D INTERSECTION HELPERS
 * ============================================================================ */
static int32_t intersect_sphere_3d(Vec3 O, Vec3 D, const Sphere3D *s) {
  Vec3 oc = v3_sub(O, s->c);
  int32_t b = v3_dot(oc, D);
  int64_t c_val = (int64_t)oc.x * oc.x + (int64_t)oc.y * oc.y +
                  (int64_t)oc.z * oc.z;
  int32_t c = (int32_t)(c_val >> FX_SHIFT) - s->r2;
  int64_t disc = (int64_t)b * b - (int64_t)c * FX_ONE;
  if (disc <= 0)
    return -1;
  int32_t sq = fx_sqrt((int32_t)(disc >> FX_SHIFT));
  int32_t t0 = -b - sq;
  if (t0 > FX(0.004))
    return t0;
  int32_t t1 = -b + sq;
  if (t1 > FX(0.004))
    return t1;
  return -1;
}

static int32_t intersect_slab_3d(Vec3 O, Vec3 D, const Slab3D *s) {
  int32_t denom = v3_dot(D, s->n);
  if (fx_abs(denom) < 128)
    return -1;
  int32_t t = fx_mul(v3_dot(v3_sub(s->c, O), s->n), fx_rcp(denom));
  if (t <= FX(0.004))
    return -1;
  Vec3 d = v3_sub(v3_add(O, v3_scale(D, t)), s->c);
  if (fx_abs(v3_dot(d, s->u)) > s->hu)
    return -1;
  if (fx_abs(v3_dot(d, s->v)) > s->hv)
    return -1;
  return t;
}

static int32_t intersect_box_walls(Vec3 O, Vec3 D, Vec3 *out_n, int *out_wall) {
  int32_t best_t = 0x7FFFFFFF;
  int w = -1;
  Vec3 n = v3(0, 0, FX_ONE);

  if (D.x < -64) {
    int32_t t = fx_mul(-BOX_X - O.x, fx_rcp(D.x));
    if (t > FX(0.002) && t < best_t) {
      best_t = t;
      w = 0;
      n = v3(FX_ONE, 0, 0);
    }
  } else if (D.x > 64) {
    int32_t t = fx_mul(BOX_X - O.x, fx_rcp(D.x));
    if (t > FX(0.002) && t < best_t) {
      best_t = t;
      w = 1;
      n = v3(-FX_ONE, 0, 0);
    }
  }
  if (D.y < -64) {
    int32_t t = fx_mul(-BOX_Y - O.y, fx_rcp(D.y));
    if (t > FX(0.002) && t < best_t) {
      best_t = t;
      w = 2;
      n = v3(0, FX_ONE, 0);
    }
  } else if (D.y > 64) {
    int32_t t = fx_mul(BOX_Y - O.y, fx_rcp(D.y));
    if (t > FX(0.002) && t < best_t) {
      best_t = t;
      w = 3;
      n = v3(0, -FX_ONE, 0);
    }
  }
  if (D.z < -64) {
    int32_t t = fx_mul(-BOX_Z - O.z, fx_rcp(D.z));
    if (t > FX(0.002) && t < best_t) {
      best_t = t;
      w = 4;
      n = v3(0, 0, FX_ONE);
    }
  }

  *out_n = n;
  *out_wall = w;
  return (w >= 0) ? best_t : -1;
}

/* ============================================================================
 * PHASE A: FULL 320x190 2x2 SSAA 3D BASE SCENE RAYTRACER
 * ============================================================================ */
static int shadow_hit_3d(Vec3 P, int sub) {
  static const int32_t jx[4] = {FX(-0.04), FX(0.04), FX(-0.02), FX(0.02)};
  static const int32_t jy[4] = {FX(-0.02), FX(0.02), FX(0.04), FX(-0.04)};
  Vec3 L_pos = v3(sc3d.light_pos.x + jx[sub & 3], sc3d.light_pos.y + jy[sub & 3],
                  sc3d.light_pos.z);
  Vec3 to_l = v3_sub(L_pos, P);
  int32_t dist_l = fx_sqrt(v3_dot(to_l, to_l));
  if (dist_l <= FX(0.01))
    return 0;
  Vec3 D = v3_scale(to_l, fx_rcp(dist_l));
  Vec3 O = v3_add(P, v3_scale(D, FX(0.005)));

  for (int i = 0; i < sc3d.n_spheres; i++) {
    int32_t t = intersect_sphere_3d(O, D, &sc3d.spheres[i]);
    if (t > 0 && t < dist_l)
      return 1;
  }
  for (int i = 0; i < sc3d.n_slabs; i++) {
    int32_t t = intersect_slab_3d(O, D, &sc3d.slabs[i]);
    if (t > 0 && t < dist_l)
      return 1;
  }
  return 0;
}

static void shade_box_wall(Vec3 P, int wall, int sub, int32_t *r, int32_t *g,
                           int32_t *b) {
  /* Smooth continuous corner ambient occlusion (zero hard steps) */
  int32_t ax = BOX_X - fx_abs(P.x);
  int32_t ay = BOX_Y - fx_abs(P.y);
  int32_t az = BOX_Z - fx_abs(P.z);
  int32_t ao = 256;
  if (wall != 0 && wall != 1 && ax < FX(0.45))
    ao = (ao * (141 + (ax >> 8))) >> 8;
  if (wall != 2 && wall != 3 && ay < FX(0.45))
    ao = (ao * (141 + (ay >> 8))) >> 8;
  if (wall != 4 && az < FX(0.45))
    ao = (ao * (141 + (az >> 8))) >> 8;
  if (ao < 80)
    ao = 80;
  if (ao > 256)
    ao = 256;

  /* True neutral charcoal studio walls & perspective floor tiles */
  int32_t base = 36;
  if (wall == 2) {
    int chk = ((P.x >> 15) ^ (P.z >> 15)) & 1;
    base = chk ? 24 : 38;
    if (shadow_hit_3d(P, sub))
      ao = (ao * 170) >> 8;
  } else if (wall == 3) {
    base = 30;
  } else if (wall == 4) {
    base = 32 + ((P.y + BOX_Y) >> 12);
    if (shadow_hit_3d(P, sub))
      ao = (ao * 195) >> 8;
  }
  int32_t val = (base * ao) >> 8;
  *r = val;
  *g = val;
  *b = val;
}

static void trace_base_ray(Vec3 O, Vec3 D, int depth, int sub, int32_t *r,
                           int32_t *g, int32_t *b, int32_t *opaque_dist) {
  int32_t best_t = 0x7FFFFFFF;
  int hit_type = 0; /* 0=wall, 1=sphere, 2=slab */
  int hit_idx = 0;
  int wall_id = -1;
  Vec3 wall_n = v3(0, 0, FX_ONE);

  int32_t tw = intersect_box_walls(O, D, &wall_n, &wall_id);
  if (tw > 0) {
    best_t = tw;
    hit_type = 0;
  }
  for (int i = 0; i < sc3d.n_spheres; i++) {
    int32_t ts = intersect_sphere_3d(O, D, &sc3d.spheres[i]);
    if (ts > 0 && ts < best_t) {
      best_t = ts;
      hit_type = 1;
      hit_idx = i;
    }
  }
  for (int i = 0; i < sc3d.n_slabs; i++) {
    int32_t tl = intersect_slab_3d(O, D, &sc3d.slabs[i]);
    if (tl > 0 && tl < best_t) {
      best_t = tl;
      hit_type = 2;
      hit_idx = i;
    }
  }

  if (wall_id < 0 && hit_type == 0) {
    *r = 8;
    *g = 8;
    *b = 8;
    *opaque_dist = FX(12.0);
    return;
  }

  Vec3 P = v3_add(O, v3_scale(D, best_t));

  if (hit_type == 0) {
    shade_box_wall(P, wall_id, sub, r, g, b);
    *opaque_dist = best_t;
    return;
  }

  if (hit_type == 2) {
    /* Reflective mirror slab with crisp neutral metallic border bevel */
    *opaque_dist = best_t;
    const Slab3D *sl = &sc3d.slabs[hit_idx];
    Vec3 d_loc = v3_sub(P, sl->c);
    if (fx_abs(v3_dot(d_loc, sl->u)) > sl->hu - FX(0.032) ||
        fx_abs(v3_dot(d_loc, sl->v)) > sl->hv - FX(0.032)) {
      *r = 105;
      *g = 105;
      *b = 105;
      return;
    }
    if (depth >= 2) {
      *r = 32;
      *g = 32;
      *b = 32;
      return;
    }
    Vec3 N = sl->n;
    if (v3_dot(D, N) > 0)
      N = v3(-N.x, -N.y, -N.z);
    Vec3 R = v3_reflect(D, N);
    int32_t dummy;
    trace_base_ray(v3_add(P, v3_scale(N, FX(0.004))), R, depth + 1, sub, r, g,
                   b, &dummy);
    *r = (*r * 200) >> 8;
    *g = (*g * 200) >> 8;
    *b = (*b * 200) >> 8;
    return;
  }

  /* Glass sphere: Fresnel reflection + Blinn-Phong glint + double refraction */
  const Sphere3D *sp = &sc3d.spheres[hit_idx];
  Vec3 N = v3_norm(v3_sub(P, sp->c));
  int32_t fres = fresnel_schlick(-v3_dot(D, N), FX(0.05));

  int32_t rr = 34, rg = 34, rb = 34;
  int32_t tr = 30, tg = 30, tb = 30;
  int32_t behind_d = best_t + (sp->r << 1);

  if (depth < 2) {
    int32_t dummy;
    Vec3 R = v3_reflect(D, N);
    trace_base_ray(v3_add(P, v3_scale(N, FX(0.004))), R, depth + 1, sub, &rr,
                   &rg, &rb, &dummy);

    Vec3 T_in;
    if (v3_refract(D, N, fx_rcp(ior_q16), &T_in)) {
      int32_t t_exit = -2 * v3_dot(v3_sub(P, sp->c), T_in);
      if (t_exit > 0) {
        Vec3 P2 = v3_add(P, v3_scale(T_in, t_exit));
        Vec3 N2 = v3_norm(v3_sub(sp->c, P2));
        Vec3 T_out;
        if (v3_refract(T_in, N2, ior_q16, &T_out)) {
          int32_t bd = FX(4.0);
          trace_base_ray(v3_add(P2, v3_scale(T_out, FX(0.004))), T_out,
                         depth + 1, sub, &tr, &tg, &tb, &bd);
          behind_d = best_t + t_exit + bd;
        }
      }
    }
  }

  /* Soft Blinn-Phong specular highlight from spotlight */
  Vec3 L_glint = v3_norm(v3_sub(sc3d.light_pos, P));
  Vec3 H = v3_norm(v3_sub(L_glint, D));
  int32_t ndoth = fx_clamp(v3_dot(N, H), 0, FX_ONE);
  int32_t spec = 0;
  if (ndoth > FX(0.92)) {
    int32_t s = (ndoth - FX(0.92)) >> 6;
    spec = (s * s) >> 3;
    if (spec > 190)
      spec = 190;
  }

  *opaque_dist = behind_d;
  int32_t wr = fres >> 8;
  int32_t wt = 256 - wr;
  *r = ((rr * wr + tr * wt) >> 8) + spec + 6;
  *g = ((rg * wr + tg * wt) >> 8) + spec + 6;
  *b = ((rb * wr + tb * wt) >> 8) + spec + 6;
}

static inline uint16_t pack_rgb565_dither(int32_t r, int32_t g, int32_t b,
                                          int x, int y) {
  static const int8_t bayer_rb[4] = {-2, 1, 2, -1};
  static const int8_t bayer_g[4] = {-1, 0, 1, 0};
  int m = ((y & 1) << 1) | (x & 1);
  int r5 = (r + bayer_rb[m]) >> 3;
  int g6 = (g + bayer_g[m]) >> 2;
  int b5 = (b + bayer_rb[m]) >> 3;
  if (r5 < 0)
    r5 = 0;
  else if (r5 > 31)
    r5 = 31;
  if (g6 < 0)
    g6 = 0;
  else if (g6 > 63)
    g6 = 63;
  if (b5 < 0)
    b5 = 0;
  else if (b5 > 31)
    b5 = 31;
  return RGB565(r5, g6, b5);
}

static inline uint8_t quantize_depth(int32_t z_fwd) {
  int32_t q = (z_fwd - FX(1.5)) >> 10; /* [1.5..5.5] -> 0..255 */
  if (q < 0)
    return 0;
  if (q > 255)
    return 255;
  return (uint8_t)q;
}

static void draw_hud(int page);

static int render_base_3d(void) {
  volatile uint16_t *front = bsp_vram_page(0);
  volatile uint16_t *clean = bsp_vram_page(1);

  update_camera();
  for (int i = 0; i < VIEW_PIXELS; i++)
    acc[i] = 0;
  total_photons = 0;
  draw_hud(0);

  Vec3 step_r = v3_scale(cam_right, FX(1.68) / VIEW_W);
  Vec3 step_u = v3_scale(cam_up, FX(1.00) / VIEW_H);
  Vec3 half_r = v3(step_r.x >> 1, step_r.y >> 1, step_r.z >> 1);
  Vec3 half_u = v3(step_u.x >> 1, step_u.y >> 1, step_u.z >> 1);
  Vec3 qtr_r = v3(half_r.x >> 1, half_r.y >> 1, half_r.z >> 1);
  Vec3 qtr_u = v3(half_u.x >> 1, half_u.y >> 1, half_u.z >> 1);
  Vec3 row_start = v3_add(
      cam_fwd, v3_add(v3_scale(step_r, -(VIEW_W / 2) << FX_SHIFT),
                      v3_scale(step_u, (VIEW_H / 2) << FX_SHIFT)));
  row_start = v3_add(row_start, v3_sub(qtr_r, qtr_u));

  for (int y = 0; y < VIEW_H; y++) {
    if ((y & 1) == 0 && bsp_key_avail())
      return 0;
    Vec3 ray_raw = row_start;
    int row_off = y * VIEW_W;
    for (int x = 0; x < VIEW_W; x++) {
      Vec3 sub_rays[4] = {
          ray_raw,
          v3_add(ray_raw, half_r),
          v3_sub(ray_raw, half_u),
          v3_sub(v3_add(ray_raw, half_r), half_u),
      };
      int32_t sr = 0, sg = 0, sb = 0, sz = 0;
      for (int s = 0; s < 4; s++) {
        Vec3 D = v3_norm(sub_rays[s]);
        int32_t r, g, b, op_t;
        trace_base_ray(cam_pos, D, 0, s, &r, &g, &b, &op_t);
        sr += r;
        sg += g;
        sb += b;
        sz += fx_mul(op_t, v3_dot(D, cam_fwd));
      }

      uint16_t c565 = pack_rgb565_dither(sr >> 2, sg >> 2, sb >> 2, x, y);
      clean[row_off + x] = c565;
      front[row_off + x] = c565;
      zbuf[row_off + x] = quantize_depth(sz >> 2);
      ray_raw = v3_add(ray_raw, step_r);
    }
    row_start = v3_sub(row_start, step_u);
  }
  return 1;
}

/* ============================================================================
 * PHASE B: 3D VOLUMETRIC PHOTON BEAMS & WALL CAUSTICS
 * ============================================================================ */
static inline void splat_acc(int x, int y, uint8_t dq, uint16_t e) {
  if ((uint32_t)x >= VIEW_W || (uint32_t)y >= VIEW_H)
    return;
  int idx = y * VIEW_W + x;
  if (dq > zbuf[idx])
    return;
  uint32_t nv = (uint32_t)acc[idx] + e;
  acc[idx] = (nv > 65535U) ? 65535U : (uint16_t)nv;
}

static int project_3d(Vec3 P, int32_t *sx_q16, int32_t *sy_q16, uint8_t *dq) {
  Vec3 rel = v3_sub(P, cam_pos);
  int32_t zc = v3_dot(rel, cam_fwd);
  if (zc < FX(0.25))
    return 0;
  int32_t inv_z = fx_rcp(zc);
  int32_t nx = fx_mul(v3_dot(rel, cam_right), inv_z);
  int32_t ny = fx_mul(v3_dot(rel, cam_up), inv_z);
  *sx_q16 = ((VIEW_W / 2) << FX_SHIFT) + fx_mul(nx, FX(VIEW_W / 1.68));
  *sy_q16 = ((VIEW_H / 2) << FX_SHIFT) - fx_mul(ny, FX(VIEW_H / 1.00));
  *dq = quantize_depth(zc);
  return 1;
}

static void splat_beam_3d(Vec3 p0, Vec3 p1, uint16_t energy) {
  int32_t x0, y0, x1, y1;
  uint8_t d0, d1;
  if (!project_3d(p0, &x0, &y0, &d0))
    return;
  if (!project_3d(p1, &x1, &y1, &d1))
    return;

  int32_t dx = x1 - x0;
  int32_t dy = y1 - y0;
  int32_t adx = fx_abs(dx);
  int32_t ady = fx_abs(dy);
  int32_t major = (adx > ady) ? adx : ady;
  int steps = (major >> FX_SHIFT) + 1;
  if (steps < 1)
    steps = 1;
  if (steps > 360)
    steps = 360;

  int32_t inv_s = fx_rcp(steps << FX_SHIFT);
  int32_t sx = fx_mul(dx, inv_s);
  int32_t sy = fx_mul(dy, inv_s);
  int32_t dd = ((int32_t)d1 - (int32_t)d0) * (inv_s >> 8);

  int32_t cx = x0, cy = y0;
  int32_t cd = ((int32_t)d0) << 8;

  for (int i = 0; i <= steps; i++) {
    int ix = cx >> FX_SHIFT;
    int iy = cy >> FX_SHIFT;
    uint8_t dq = (cd <= 0) ? 0 : (cd >= (255 << 8) ? 255 : (uint8_t)(cd >> 8));
    if (adx >= ady) {
      uint16_t f = (uint16_t)((uint32_t)(cy & 0xFFFF) >> 13);
      uint16_t w0 = 8U - f;
      splat_acc(ix, iy, dq, (uint16_t)((energy * w0) >> 3));
      if (f)
        splat_acc(ix, iy + 1, dq, (uint16_t)((energy * f) >> 3));
    } else {
      uint16_t f = (uint16_t)((uint32_t)(cx & 0xFFFF) >> 13);
      uint16_t w0 = 8U - f;
      splat_acc(ix, iy, dq, (uint16_t)((energy * w0) >> 3));
      if (f)
        splat_acc(ix + 1, iy, dq, (uint16_t)((energy * f) >> 3));
    }
    cx += sx;
    cy += sy;
    cd += dd;
  }
}

static void splat_wall_caustic(Vec3 P, uint16_t energy) {
  int32_t sx, sy;
  uint8_t dq;
  if (!project_3d(P, &sx, &sy, &dq))
    return;
  int cx = sx >> FX_SHIFT;
  int cy = sy >> FX_SHIFT;
  uint8_t d_tol = (dq > 4U) ? (uint8_t)(dq - 4U) : 0U;
  for (int dy = -1; dy <= 1; dy++) {
    for (int dx = -1; dx <= 1; dx++) {
      uint16_t e = (dx == 0 && dy == 0)
                       ? energy
                       : ((dx == 0 || dy == 0) ? (energy >> 1) : (energy >> 2));
      splat_acc(cx + dx, cy + dy, d_tol, e);
    }
  }
}

static void trace_volumetric_photon(void) {
  Vec3 d0 = sc3d.light_dir;
  if (light_aim != 0) {
    int32_t ca = fx_cos((uint8_t)light_aim);
    int32_t sa = fx_sin((uint8_t)light_aim);
    d0 = v3(fx_mul(d0.x, ca) - fx_mul(d0.y, sa),
            fx_mul(d0.x, sa) + fx_mul(d0.y, ca), d0.z);
  }
  Vec3 u_ax = v3_norm(v3_cross(d0, v3(0, 0, FX_ONE)));
  Vec3 v_ax = v3_cross(d0, u_ax);

  /* 2D R2 Weyl low-discrepancy sequence for smooth cone sampling */
  rng_u += 0xC13FA9A9U;
  rng_v += 0x91E10DA5U;
  int32_t r1 = (int32_t)(rng_u >> 15) - FX_ONE;
  int32_t r2 = (int32_t)(rng_v >> 15) - FX_ONE;
  if (fx_mul(r1, r1) + fx_mul(r2, r2) > FX_ONE) {
    r1 >>= 1;
    r2 >>= 1;
  }

  Vec3 O = sc3d.light_pos;
  Vec3 D = v3_norm(v3_add(
      d0, v3_add(v3_scale(u_ax, fx_mul(r1, sc3d.light_spread)),
                 v3_scale(v_ax, fx_mul(r2, sc3d.light_spread)))));

  uint16_t energy = 10U;
  int inside_glass = 0;

  for (int b = 0; b < MAX_BOUNCES; b++) {
    int32_t best_t = 0x7FFFFFFF;
    int hit_type = 0; /* 0=wall, 1=sphere, 2=slab */
    int hit_idx = 0;
    int wall_id = -1;
    Vec3 wall_n = v3(0, 0, FX_ONE);

    int32_t tw = intersect_box_walls(O, D, &wall_n, &wall_id);
    if (tw > 0) {
      best_t = tw;
      hit_type = 0;
    }
    for (int i = 0; i < sc3d.n_spheres; i++) {
      int32_t ts = intersect_sphere_3d(O, D, &sc3d.spheres[i]);
      if (ts > 0 && ts < best_t) {
        best_t = ts;
        hit_type = 1;
        hit_idx = i;
      }
    }
    for (int i = 0; i < sc3d.n_slabs; i++) {
      int32_t tl = intersect_slab_3d(O, D, &sc3d.slabs[i]);
      if (tl > 0 && tl < best_t) {
        best_t = tl;
        hit_type = 2;
        hit_idx = i;
      }
    }

    uint16_t seg_e = inside_glass ? (energy >> 2) : energy;
    if (wall_id < 0 && hit_type == 0) {
      if (seg_e)
        splat_beam_3d(O, v3_add(O, v3_scale(D, FX(2.5))), seg_e);
      break;
    }

    Vec3 P = v3_add(O, v3_scale(D, best_t));
    if (seg_e)
      splat_beam_3d(O, P, seg_e);

    if (hit_type == 0) {
      splat_wall_caustic(P, energy);
      break;
    }

    if (hit_type == 2) {
      const Slab3D *sl = &sc3d.slabs[hit_idx];
      Vec3 N = sl->n;
      if (v3_dot(D, N) > 0)
        N = v3(-N.x, -N.y, -N.z);
      D = v3_reflect(D, N);
      O = v3_add(P, v3_scale(N, FX(0.004)));
      energy = (uint16_t)((energy * 235U) >> 8);
    } else {
      const Sphere3D *sp = &sc3d.spheres[hit_idx];
      Vec3 N = v3_norm(v3_sub(P, sp->c));
      int entering = (v3_dot(D, N) < 0);
      Vec3 Nf = entering ? N : v3(-N.x, -N.y, -N.z);
      int32_t eta = entering ? fx_rcp(ior_q16) : ior_q16;

      /* Schlick Fresnel reflection vs refraction */
      int32_t fres = fresnel_schlick(-v3_dot(D, Nf), FX(0.04));
      uint32_t x = rng_fres;
      x ^= x << 13;
      x ^= x >> 17;
      x ^= x << 5;
      rng_fres = x;

      Vec3 T;
      if ((x & 0xFFFFU) < (uint32_t)(fres & 0xFFFF) ||
          !v3_refract(D, Nf, eta, &T)) {
        D = v3_reflect(D, Nf);
        O = v3_add(P, v3_scale(Nf, FX(0.004)));
      } else {
        D = T;
        O = v3_sub(P, v3_scale(Nf, FX(0.004)));
        inside_glass = entering ? 1 : 0;
      }
      energy = (uint16_t)((energy * 245U) >> 8);
    }

    if (energy < 1U)
      break;
  }
}

/* ============================================================================
 * REINHARD HDR COMPOSITE (VRAM PAGE 1 -> VRAM PAGE 0) & ZERO-FLICKER HELP
 * ============================================================================ */
static void composite_to_front(void) {
  volatile uint16_t *front = bsp_vram_page(0);
  volatile uint16_t *clean = bsp_vram_page(1);

  if (total_photons == 0U)
    return;

  uint32_t gain_q20 = (uint32_t)(((uint64_t)exposure_lvl * 40000000ULL) /
                                 (uint64_t)(total_photons + 128U));
  if (gain_q20 < 1U)
    gain_q20 = 1U;

  for (int y = 0; y < VIEW_H; y++) {
    int row_off = y * VIEW_W;
    for (int x = 0; x < VIEW_W; x++) {
      int p = row_off + x;
      uint32_t c = acc[p];
      uint32_t l = (x > 0) ? acc[p - 1] : 0U;
      uint32_t r = (x < VIEW_W - 1) ? acc[p + 1] : 0U;
      uint32_t u = (y > 0) ? acc[p - VIEW_W] : 0U;
      uint32_t d = (y < VIEW_H - 1) ? acc[p + VIEW_W] : 0U;
      if ((c | l | r | u | d) == 0U)
        continue;

      /* Depth-aware 5-tap volumetric cross filter */
      int zc = (int)zbuf[p];
      uint32_t sum = c * 4U;
      uint32_t w = 4U;
      if (x > 0 && iabs((int)zbuf[p - 1] - zc) <= 4) {
        sum += l;
        w++;
      }
      if (x < VIEW_W - 1 && iabs((int)zbuf[p + 1] - zc) <= 4) {
        sum += r;
        w++;
      }
      if (y > 0 && iabs((int)zbuf[p - VIEW_W] - zc) <= 4) {
        sum += u;
        w++;
      }
      if (y < VIEW_H - 1 && iabs((int)zbuf[p + VIEW_W] - zc) <= 4) {
        sum += d;
        w++;
      }
      uint32_t a = (w == 8U) ? (sum >> 3) : (sum / w);

      uint32_t v = (uint32_t)(((uint64_t)a * (uint64_t)gain_q20) >> 18);
      int idx = (int)((v * 255U) / (v + 160U));

      uint16_t base = clean[p];
      int32_t br = (int32_t)((base >> 11) & 0x1F) << 3;
      int32_t bg = (int32_t)((base >> 5) & 0x3F) << 2;
      int32_t bb = (int32_t)(base & 0x1F) << 3;

      front[p] =
          pack_rgb565_dither(br + (int32_t)lut_r[idx], bg + (int32_t)lut_g[idx],
                             bb + (int32_t)lut_b[idx], x, y);
    }
  }
}

static void draw_hud(int page) {
  if (!show_hud) {
    gfx_fill_rect(page, 0, HUD_Y, SCREEN_WIDTH, HUD_H, GFX_BLACK);
    return;
  }
  gfx_fill_rect(page, 0, HUD_Y, SCREEN_WIDTH, HUD_H, COLOR_HUD_BG);

  char line[64];
  char *p = line;
  p = fmt_append_str(p, sc3d.name);
  p = fmt_append_str(p, " Rays:");
  if (total_photons >= 1000U) {
    p = fmt_append_u32(p, total_photons / 1000U);
    p = fmt_append_str(p, "k");
  } else {
    p = fmt_append_u32(p, total_photons);
  }
  p = fmt_append_str(p, " IOR:");
  uint32_t ior_100 = (uint32_t)((ior_q16 * 100 + 32768) >> 16);
  p = fmt_append_u32(p, ior_100 / 100U);
  p = fmt_append_str(p, ".");
  uint32_t frac = ior_100 % 100U;
  if (frac < 10U)
    p = fmt_append_str(p, "0");
  p = fmt_append_u32(p, frac);
  p = fmt_append_str(p, " ");
  p = fmt_append_str(p, theme_names[cur_theme]);
  p = fmt_append_str(p, paused ? " [PAUSE]" : " [H:Help]");

  gfx_draw_str_5x7(page, 4, HUD_Y + 2, line, GFX_WHITE, 1);
}

static void draw_help_overlay(void) {
  int x = 22, y = 24, w = 276, h = 138;
  gfx_fill_rect(0, x, y, w, h, RGB565(2, 4, 7));
  gfx_draw_rect(0, x, y, w, h, GFX_CYAN);
  gfx_draw_str_5x7(0, x + 8, y + 8, "3D VOLUMETRIC CAUSTICS CONTROLS",
                   GFX_YELLOW, 1);
  gfx_draw_str_5x7(0, x + 8, y + 24,
                   "1-3 / Tab : Scene (DualOrb/TwoSph/Loop)", GFX_WHITE, 1);
  gfx_draw_str_5x7(0, x + 8, y + 36, "W/A/S/D   : Orbit 3D Camera (New Render)",
                   GFX_WHITE, 1);
  gfx_draw_str_5x7(0, x + 8, y + 48, "J / L     : Aim Spotlight Angle",
                   GFX_WHITE, 1);
  gfx_draw_str_5x7(0, x + 8, y + 60, "N / M     : Decrease / Increase IOR",
                   GFX_WHITE, 1);
  gfx_draw_str_5x7(0, x + 8, y + 72, "C         : Color Theme (Warm/Cyan/Gold)",
                   GFX_WHITE, 1);
  gfx_draw_str_5x7(0, x + 8, y + 84, "+ / -     : Adjust Exposure (Live)",
                   GFX_WHITE, 1);
  gfx_draw_str_5x7(0, x + 8, y + 96, "Space / P : Pause / Resume Sampling",
                   GFX_WHITE, 1);
  gfx_draw_str_5x7(0, x + 8, y + 108, "R / X / H : Reset / HUD / Help",
                   GFX_WHITE, 1);
  gfx_draw_str_5x7(0, x + 8, y + 122, "Q / Esc   : Exit to Bootloader",
                   COLOR_GRAY, 1);
}

static void restore_front_from_clean(void) {
  volatile uint16_t *front = bsp_vram_page(0);
  volatile uint16_t *clean = bsp_vram_page(1);
  for (int i = 0; i < VIEW_PIXELS; i++)
    front[i] = clean[i];
  composite_to_front();
  draw_hud(0);
}

static void print_uart_banner(void) {
  bsp_puts("\n=== Risk-V 3D Volumetric Caustics (320x190) ===\n");
  bsp_puts("Scenes: [1]DualOrb [2]TwoSpheres [3]MirrorLoop\n");
  bsp_puts("Orbit: WASD | Aim: JL | IOR: N/M | Theme: C | Exp: +/-\n");
  bsp_puts("Pause: Space/P | Reset: R | HUD: X | Help: H | Quit: Q\n");
}

/* ============================================================================
 * MAIN LOOP
 * ============================================================================ */
int main(void) {
  bsp_set_vsync(0);
  gfx_clear(0, GFX_BLACK);
  gfx_clear(1, GFX_BLACK);
  bsp_present_page(0);

  build_theme_lut(cur_theme);
  load_scene(SCENE_DUALORB);
  print_uart_banner();

  int need_base = 1;
  int need_recomp = 0;

  while (1) {
    if (need_base) {
      if (render_base_3d()) {
        need_base = 0;
        need_recomp = 0;
      }
    }

    if (!need_base && !show_help && !paused) {
      uint32_t batch = (total_photons < 512U) ? 128U : 512U;
      for (uint32_t i = 0; i < batch; i++)
        trace_volumetric_photon();
      total_photons += batch;
      composite_to_front();
      draw_hud(0);
      need_recomp = 0;
    } else if (!need_base && !show_help && need_recomp) {
      restore_front_from_clean();
      need_recomp = 0;
    }

    if (bsp_key_avail()) {
      uint8_t k = (uint8_t)bsp_getc();

      if (show_help) {
        if (k == 'q' || k == 'Q' || k == 27)
          break;
        show_help = 0;
        need_recomp = 1;
        continue;
      }

      if (k >= '1' && k <= '3') {
        load_scene((int)(k - '1'));
        need_base = 1;
      } else if (k == '\t') {
        load_scene((cur_scene + 1) % NUM_SCENES);
        need_base = 1;
      } else if (k == 'a' || k == 'A') {
        if (cam_yaw > -36)
          cam_yaw -= 4;
        need_base = 1;
      } else if (k == 'd' || k == 'D') {
        if (cam_yaw < 36)
          cam_yaw += 4;
        need_base = 1;
      } else if (k == 'w' || k == 'W') {
        if (cam_pitch < 24)
          cam_pitch += 4;
        need_base = 1;
      } else if (k == 's' || k == 'S') {
        if (cam_pitch > -24)
          cam_pitch -= 4;
        need_base = 1;
      } else if (k == 'j' || k == 'J') {
        light_aim += 3;
        need_base = 1;
      } else if (k == 'l' || k == 'L') {
        light_aim -= 3;
        need_base = 1;
      } else if (k == 'n' || k == 'N') {
        if (ior_q16 > FX(1.20))
          ior_q16 -= FX(0.05);
        need_base = 1;
      } else if (k == 'm' || k == 'M') {
        if (ior_q16 < FX(2.20))
          ior_q16 += FX(0.05);
        need_base = 1;
      } else if (k == 'c' || k == 'C') {
        cur_theme = (cur_theme + 1) % NUM_THEMES;
        build_theme_lut(cur_theme);
        need_recomp = 1;
      } else if (k == '+' || k == '=') {
        if (exposure_lvl < 12) {
          exposure_lvl++;
          need_recomp = 1;
        }
      } else if (k == '-' || k == '_') {
        if (exposure_lvl > 1) {
          exposure_lvl--;
          need_recomp = 1;
        }
      } else if (k == 'p' || k == 'P' || k == ' ') {
        paused = !paused;
        draw_hud(0);
      } else if (k == 'r' || k == 'R') {
        load_scene(cur_scene);
        need_base = 1;
      } else if (k == 'x' || k == 'X') {
        show_hud = !show_hud;
        draw_hud(0);
      } else if (k == 'h' || k == 'H') {
        show_help = 1;
        draw_help_overlay();
      } else if (k == 'q' || k == 'Q' || k == 27) {
        break;
      }
    }
  }

  bsp_exit();
  return 0;
}
