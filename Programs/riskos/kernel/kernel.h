#ifndef RISKOS_KERNEL_H
#define RISKOS_KERNEL_H

#include <stdint.h>
#include <stddef.h>
#include "bsp.h"
#include "gfx.h"
#include "syscall_abi.h"

/* Console geometry: 53 cols x 25 rows with 6x8 font on 320x200 RGB565 */
#define CON_COLS 53
#define CON_ROWS 25
#define CON_TOP_ROW 1 /* Row 0 is the status bar */

/* RGB565 Palette */
#define COL_BLACK   GFX_BLACK
#define COL_WHITE   GFX_WHITE
#define COL_GRAY    0xBDF7U
#define COL_DGRAY   0x4208U
#define COL_RED     GFX_RED
#define COL_GREEN   GFX_GREEN
#define COL_BLUE    GFX_BLUE
#define COL_CYAN    GFX_CYAN
#define COL_YELLOW  GFX_YELLOW
#define COL_MAGENTA GFX_MAGENTA
#define COL_ORANGE  0xFD20U
#define COL_BAR_BG  0x10A4U /* Deep navy */
#define COL_BAR_FG  0xFFFFU

/* Special decoded key codes */
enum {
  KEY_NONE = 0,
  KEY_UP = 0x100,
  KEY_DOWN,
  KEY_LEFT,
  KEY_RIGHT,
  KEY_HOME,
  KEY_END,
  KEY_DEL,
  KEY_PGUP,
  KEY_PGDN
};

typedef struct {
  uint32_t regs[32];
  uint32_t mepc;
  uint32_t mcause;
  uint32_t mtval;
  uint32_t mstatus;
  uint32_t from_user;
} TrapFrame;

extern volatile uint32_t g_in_user_mode;
extern volatile uint32_t g_ticks_10ms;
extern volatile uint32_t g_statusbar_dirty;
extern volatile uint32_t g_vga_owned_by_user;
extern int g_stdout_fd;

/* Assembly entry points (trap.s) */
int user_enter(uint32_t entry, uint32_t user_sp, int argc, char **argv);
void user_abort_to_kernel(int exit_code) __attribute__((noreturn));

/* UART RX IRQ ring buffer (trap.c) */
void uart_rx_push(uint8_t b);
int uart_rx_pop(uint8_t *out);
void uart_rx_clear(void);

/* Tiny freestanding string/mem/printf helpers (main.c) */
void *k_memcpy(void *dst, const void *src, size_t n);
void *k_memset(void *dst, int c, size_t n);
size_t k_strlen(const char *s);
int k_strcmp(const char *a, const char *b);
int k_strncmp(const char *a, const char *b, size_t n);
char *k_strcpy(char *dst, const char *src);
char *k_strncpy(char *dst, const char *src, size_t n);
void k_printf(const char *fmt, ...);

/* Console (console.c) */
void console_init(void);
void console_putc(char c);
void console_puts(const char *s);
void console_write_out(const char *buf, size_t len);
void console_clear(void);
void console_set_color(uint16_t fg, uint16_t bg);
void console_draw_cell(int row, int col, char ch, uint16_t fg, uint16_t bg, int invert);
void console_update_statusbar(void);
void console_repaint_all(void);
int console_read_key(void);
void console_vga_acquire(void);
void console_vga_present(int page);
void console_vga_release(void);

/* ramfs (ramfs.c) */
void ramfs_init(void);
int ramfs_unpack_initrd(const uint8_t *data, uint32_t size);
int ramfs_open(const char *path, int flags);
int ramfs_close(int fd);
int ramfs_read(int fd, void *buf, uint32_t len);
int ramfs_write(int fd, const void *buf, uint32_t len);
int ramfs_stat(const char *path, struct rk_stat *st);
int ramfs_readdir(int fd, struct rk_dirent *ent);
int ramfs_mkdir(const char *path);
int ramfs_unlink(const char *path);
int ramfs_chdir(const char *path);
void ramfs_getcwd(char *buf, size_t bufsz);
void ramfs_close_user_fds(void);
void ramfs_sysinfo(struct rk_sysinfo *info);
int ramfs_resolve_path(const char *in_path, char *out_path, size_t out_sz);

/* Loader (loader.c) */
int loader_exec(const char *cmd_or_path, int argc, char **argv, int stdout_fd);

/* Editor (editor.c) */
void editor_run(const char *path);

/* Shell (shell.c) */
void shell_run(void);

#endif /* RISKOS_KERNEL_H */
