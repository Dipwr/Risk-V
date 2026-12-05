#include "fmt.h"
#include "bsp.h"

char *fmt_append_str(char *dst, const char *src) {
  while (*src) {
    *dst++ = *src++;
  }
  *dst = '\0';
  return dst;
}

char *fmt_append_u32(char *dst, uint32_t val) {
  char tmp[12];
  int n = 0;
  if (val == 0U) {
    *dst++ = '0';
    *dst = '\0';
    return dst;
  }
  while (val > 0U) {
    tmp[n++] = (char)('0' + (val % 10U));
    val /= 10U;
  }
  while (n > 0) {
    *dst++ = tmp[--n];
  }
  *dst = '\0';
  return dst;
}

char *fmt_append_u64(char *dst, uint64_t val) {
  char tmp[24];
  int n = 0;
  if (val == 0ULL) {
    *dst++ = '0';
    *dst = '\0';
    return dst;
  }
  while (val > 0ULL) {
    tmp[n++] = (char)('0' + (val % 10ULL));
    val /= 10ULL;
  }
  while (n > 0) {
    *dst++ = tmp[--n];
  }
  *dst = '\0';
  return dst;
}

char *fmt_append_u64_commas(char *dst, uint64_t val) {
  char tmp[32];
  int n = 0;
  int digits = 0;
  if (val == 0ULL) {
    *dst++ = '0';
    *dst = '\0';
    return dst;
  }
  while (val > 0ULL) {
    if (digits > 0 && (digits % 3) == 0) {
      tmp[n++] = ',';
    }
    tmp[n++] = (char)('0' + (val % 10ULL));
    val /= 10ULL;
    digits++;
  }
  while (n > 0) {
    *dst++ = tmp[--n];
  }
  *dst = '\0';
  return dst;
}

char *fmt_append_hex32(char *dst, uint32_t val) {
  static const char hex_digits[] = "0123456789ABCDEF";
  *dst++ = '0';
  *dst++ = 'x';
  for (int i = 7; i >= 0; i--) {
    *dst++ = hex_digits[(val >> (i * 4)) & 0xFU];
  }
  *dst = '\0';
  return dst;
}

void fmt_put_u32(uint32_t val) {
  char buf[12];
  fmt_append_u32(buf, val);
  bsp_puts(buf);
}

void fmt_put_hex32(uint32_t val) {
  char buf[12];
  fmt_append_hex32(buf, val);
  bsp_puts(buf);
}
