#include "kernel.h"
#include <stdarg.h>

extern const uint8_t initrd_data[];
extern const uint32_t initrd_size;

void *k_memcpy(void *dst, const void *src, size_t n) {
  uint8_t *d = (uint8_t *)dst;
  const uint8_t *s = (const uint8_t *)src;
  for (size_t i = 0; i < n; i++) d[i] = s[i];
  return dst;
}

void *k_memset(void *dst, int c, size_t n) {
  uint8_t *d = (uint8_t *)dst;
  for (size_t i = 0; i < n; i++) d[i] = (uint8_t)c;
  return dst;
}

void *memcpy(void *dst, const void *src, size_t n) { return k_memcpy(dst, src, n); }
void *memset(void *dst, int c, size_t n) { return k_memset(dst, c, n); }

size_t k_strlen(const char *s) {
  size_t n = 0;
  while (s[n]) n++;
  return n;
}

int k_strcmp(const char *a, const char *b) {
  while (*a && (*a == *b)) { a++; b++; }
  return (int)(uint8_t)*a - (int)(uint8_t)*b;
}

int k_strncmp(const char *a, const char *b, size_t n) {
  for (size_t i = 0; i < n; i++) {
    if (a[i] != b[i] || a[i] == '\0') return (int)(uint8_t)a[i] - (int)(uint8_t)b[i];
  }
  return 0;
}

char *k_strcpy(char *dst, const char *src) {
  char *d = dst;
  while ((*d++ = *src++) != '\0') {}
  return dst;
}

char *k_strncpy(char *dst, const char *src, size_t n) {
  size_t i = 0;
  for (; i < n && src[i]; i++) dst[i] = src[i];
  for (; i < n; i++) dst[i] = '\0';
  return dst;
}

static void fmt_uint(uint32_t val, uint32_t base, int width, char pad) {
  char tmp[16];
  int i = 0;
  const char *digits = "0123456789abcdef";
  if (val == 0) tmp[i++] = '0';
  while (val > 0) {
    tmp[i++] = digits[val % base];
    val /= base;
  }
  while (i < width) tmp[i++] = pad;
  while (i > 0) {
    char ch = tmp[--i];
    console_write_out(&ch, 1);
  }
}

void k_printf(const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  while (*fmt) {
    if (*fmt != '%') {
      console_write_out(fmt, 1);
      fmt++;
      continue;
    }
    fmt++;
    char pad = ' ';
    int width = 0;
    if (*fmt == '0') { pad = '0'; fmt++; }
    while (*fmt >= '0' && *fmt <= '9') {
      width = width * 10 + (*fmt - '0');
      fmt++;
    }
    if (*fmt == 's') {
      const char *s = va_arg(ap, const char *);
      if (!s) s = "(null)";
      console_write_out(s, k_strlen(s));
    } else if (*fmt == 'c') {
      char c = (char)va_arg(ap, int);
      console_write_out(&c, 1);
    } else if (*fmt == 'd') {
      int32_t v = va_arg(ap, int32_t);
      if (v < 0) {
        console_write_out("-", 1);
        v = -v;
      }
      fmt_uint((uint32_t)v, 10, width, pad);
    } else if (*fmt == 'u') {
      fmt_uint(va_arg(ap, uint32_t), 10, width, pad);
    } else if (*fmt == 'x') {
      fmt_uint(va_arg(ap, uint32_t), 16, width, pad);
    } else if (*fmt == '%') {
      console_write_out("%", 1);
    }
    if (*fmt) fmt++;
  }
  va_end(ap);
}

void kernel_main(void) {
  ramfs_init();
  ramfs_unpack_initrd(initrd_data, initrd_size);

  console_init();

  /* Enable UART RX MEI + CLINT 100 Hz MTI */
  bsp_irq_enable(BSP_IRQ_UART_RX);
  bsp_timer_set_relative_us(10000ULL);
  uint32_t mie_bits = (1U << 11) | (1U << 7); /* MEIE | MTIE */
  __asm__ volatile("csrs mie, %0" :: "r"(mie_bits));
  __asm__ volatile("csrsi mstatus, 8"); /* MIE = 1 */

  console_set_color(COL_CYAN, COL_BLACK);
  k_printf("RiskOS v0.1 (RV32IM Multi-Cycle SoC)\n");
  console_set_color(COL_GRAY, COL_BLACK);
  k_printf("53x25 VGA Console | ramfs | ECALL ABI\n");
  console_set_color(COL_WHITE, COL_BLACK);
  k_printf("Type 'help' for commands.\n\n");

  shell_run();
}
