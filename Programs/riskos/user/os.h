#ifndef RISKOS_USER_OS_H
#define RISKOS_USER_OS_H

#include <stdarg.h>
#include <stddef.h>
#include "syscall_abi.h"

static inline int32_t _ecall3(uint32_t num, uint32_t a0, uint32_t a1, uint32_t a2) {
  register uint32_t r_a0 __asm__("a0") = a0;
  register uint32_t r_a1 __asm__("a1") = a1;
  register uint32_t r_a2 __asm__("a2") = a2;
  register uint32_t r_a7 __asm__("a7") = num;
  __asm__ volatile("ecall"
                   : "+r"(r_a0), "+r"(r_a1)
                   : "r"(r_a2), "r"(r_a7)
                   : "memory");
  return (int32_t)r_a0;
}

static inline void sys_exit(int code) {
  _ecall3(SYS_EXIT, (uint32_t)code, 0, 0);
  while (1) {}
}
static inline int sys_write(int fd, const void *buf, uint32_t len) {
  return _ecall3(SYS_WRITE, (uint32_t)fd, (uint32_t)(uintptr_t)buf, len);
}
static inline int sys_read(int fd, void *buf, uint32_t len) {
  return _ecall3(SYS_READ, (uint32_t)fd, (uint32_t)(uintptr_t)buf, len);
}
static inline int sys_open(const char *path, int flags) {
  return _ecall3(SYS_OPEN, (uint32_t)(uintptr_t)path, (uint32_t)flags, 0);
}
static inline int sys_close(int fd) {
  return _ecall3(SYS_CLOSE, (uint32_t)fd, 0, 0);
}
static inline int sys_stat(const char *path, struct rk_stat *st) {
  return _ecall3(SYS_STAT, (uint32_t)(uintptr_t)path, (uint32_t)(uintptr_t)st, 0);
}
static inline int sys_readdir(int fd, struct rk_dirent *ent) {
  return _ecall3(SYS_READDIR, (uint32_t)fd, (uint32_t)(uintptr_t)ent, 0);
}
static inline int sys_mkdir(const char *path) {
  return _ecall3(SYS_MKDIR, (uint32_t)(uintptr_t)path, 0, 0);
}
static inline int sys_unlink(const char *path) {
  return _ecall3(SYS_UNLINK, (uint32_t)(uintptr_t)path, 0, 0);
}
static inline uint64_t sys_time_us(void) {
  register uint32_t r_a0 __asm__("a0");
  register uint32_t r_a1 __asm__("a1");
  register uint32_t r_a7 __asm__("a7") = SYS_TIME_US;
  __asm__ volatile("ecall" : "=r"(r_a0), "=r"(r_a1) : "r"(r_a7) : "memory");
  return ((uint64_t)r_a1 << 32) | r_a0;
}
static inline int sys_getc_nb(void) {
  return _ecall3(SYS_GETC_NB, 0, 0, 0);
}
static inline volatile uint16_t *sys_vga_acquire(void) {
  return (volatile uint16_t *)(uintptr_t)_ecall3(SYS_VGA_ACQUIRE, 0, 0, 0);
}
static inline void sys_vga_present(int page) {
  _ecall3(SYS_VGA_PRESENT, (uint32_t)page, 0, 0);
}
static inline void sys_vga_release(void) {
  _ecall3(SYS_VGA_RELEASE, 0, 0, 0);
}
static inline int sys_sysinfo(struct rk_sysinfo *info) {
  return _ecall3(SYS_SYSINFO, (uint32_t)(uintptr_t)info, 0, 0);
}
static inline void sys_getcwd(char *buf, uint32_t sz) {
  _ecall3(SYS_GETCWD, (uint32_t)(uintptr_t)buf, sz, 0);
}
static inline void sys_setcolor(uint16_t fg, uint16_t bg) {
  _ecall3(SYS_SETCOLOR, fg, bg, 0);
}

static inline size_t u_strlen(const char *s) {
  size_t n = 0;
  while (s[n]) n++;
  return n;
}

static inline int u_strcmp(const char *a, const char *b) {
  while (*a && (*a == *b)) { a++; b++; }
  return (int)(uint8_t)*a - (int)(uint8_t)*b;
}

static inline void u_puts(const char *s) {
  sys_write(1, s, (uint32_t)u_strlen(s));
}

static inline void u_putc(char c) {
  sys_write(1, &c, 1);
}

static inline void _u_fmt_uint(uint32_t val, uint32_t base, int width, char pad) {
  char tmp[16];
  int i = 0;
  const char *d = "0123456789abcdef";
  if (val == 0) tmp[i++] = '0';
  while (val > 0) { tmp[i++] = d[val % base]; val /= base; }
  while (i < width) tmp[i++] = pad;
  while (i > 0) u_putc(tmp[--i]);
}

static inline void u_printf(const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  while (*fmt) {
    if (*fmt != '%') { u_putc(*fmt++); continue; }
    fmt++;
    char pad = ' ';
    int width = 0;
    if (*fmt == '0') { pad = '0'; fmt++; }
    while (*fmt >= '0' && *fmt <= '9') { width = width * 10 + (*fmt - '0'); fmt++; }
    if (*fmt == 's') {
      const char *s = va_arg(ap, const char *);
      u_puts(s ? s : "(null)");
    } else if (*fmt == 'c') {
      u_putc((char)va_arg(ap, int));
    } else if (*fmt == 'd') {
      int32_t v = va_arg(ap, int32_t);
      if (v < 0) { u_putc('-'); v = -v; }
      _u_fmt_uint((uint32_t)v, 10, width, pad);
    } else if (*fmt == 'u') {
      _u_fmt_uint(va_arg(ap, uint32_t), 10, width, pad);
    } else if (*fmt == 'x') {
      _u_fmt_uint(va_arg(ap, uint32_t), 16, width, pad);
    } else if (*fmt == '%') {
      u_putc('%');
    }
    if (*fmt) fmt++;
  }
  va_end(ap);
}

#endif /* RISKOS_USER_OS_H */
