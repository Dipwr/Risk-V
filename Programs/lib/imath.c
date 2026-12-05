#include "imath.h"

int16_t isin(uint8_t angle) {
  static const int16_t sin_quad[65] = {
      0,   6,   12,  18,  25,  31,  37,  43,  49,  56,  62,  68,  74,
      80,  86,  92,  97,  103, 109, 115, 120, 126, 131, 136, 142, 147,
      152, 157, 162, 167, 171, 176, 180, 185, 189, 193, 197, 201, 205,
      208, 212, 215, 219, 222, 225, 228, 231, 233, 236, 238, 240, 242,
      244, 246, 247, 249, 250, 251, 252, 253, 254, 255, 255, 256, 256};
  if (angle <= 64) {
    return sin_quad[angle];
  }
  if (angle <= 128) {
    return sin_quad[128 - angle];
  }
  if (angle <= 192) {
    return -sin_quad[angle - 128];
  }
  return -sin_quad[256 - angle];
}

uint32_t isqrt_u32(uint32_t n) {
  uint32_t res = 0;
  uint32_t bit = 1U << 30;
  while (bit > n) {
    bit >>= 2;
  }
  while (bit != 0U) {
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
