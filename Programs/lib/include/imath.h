#ifndef IMATH_H
#define IMATH_H

#include <stdint.h>

static inline int iabs(int v) { return (v < 0) ? -v : v; }

/* Q8.8 fixed-point sine: angle 0..255 -> -256..+256 */
int16_t isin(uint8_t angle);

static inline int16_t icos(uint8_t angle) {
  return isin((uint8_t)(angle + 64U));
}

/* 32-bit integer square root */
uint32_t isqrt_u32(uint32_t n);

#endif /* IMATH_H */
