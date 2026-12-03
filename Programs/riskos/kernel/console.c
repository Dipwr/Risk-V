#include "kernel.h"
#include "font6x8.h"

struct con_cell {
  char ch;
  uint16_t fg;
  uint16_t bg;
};

static struct con_cell s_cells[CON_ROWS][CON_COLS];
static int s_cur_row = CON_TOP_ROW;
static int s_cur_col = 0;
static uint16_t s_fg = COL_WHITE;
static uint16_t s_bg = COL_BLACK;

void console_draw_cell(int row, int col, char ch, uint16_t fg, uint16_t bg, int invert) {
  if (g_vga_owned_by_user) return;
  if (row < 0 || row >= CON_ROWS || col < 0 || col >= CON_COLS) return;
  if (ch < 0x20 || ch > 0x7E) ch = ' ';

  uint16_t f = invert ? bg : fg;
  uint16_t b = invert ? fg : bg;
  const uint8_t *glyph = font6x8[(int)(ch - 0x20)];
  volatile uint16_t *fb = bsp_vram_page(0);
  int px = 1 + col * 6;
  int py = row * 8;

  for (int y = 0; y < 8; y++) {
    uint8_t bits = glyph[y];
    volatile uint16_t *dst = &fb[(py + y) * SCREEN_WIDTH + px];
    for (int x = 0; x < 5; x++) {
      dst[x] = (bits & (1U << x)) ? f : b;
    }
    dst[5] = b;
  }
}

static void draw_cursor(int on) {
  if (g_vga_owned_by_user) return;
  struct con_cell *c = &s_cells[s_cur_row][s_cur_col];
  console_draw_cell(s_cur_row, s_cur_col, c->ch, c->fg, c->bg, on);
}

void console_repaint_all(void) {
  if (g_vga_owned_by_user) return;
  volatile uint16_t *fb = bsp_vram_page(0);
  for (int i = 0; i < PAGE_PIXELS; i++) fb[i] = COL_BLACK;
  for (int r = 0; r < CON_ROWS; r++) {
    for (int c = 0; c < CON_COLS; c++) {
      console_draw_cell(r, c, s_cells[r][c].ch, s_cells[r][c].fg, s_cells[r][c].bg, 0);
    }
  }
  draw_cursor(1);
}

void console_update_statusbar(void) {
  g_statusbar_dirty = 0;
  if (g_vga_owned_by_user) return;

  char cwd[24];
  ramfs_getcwd(cwd, sizeof(cwd));

  struct rk_sysinfo si;
  ramfs_sysinfo(&si);
  uint32_t free_kb = (si.ramfs_total_bytes - si.ramfs_used_bytes) / 1024U;
  uint32_t sec = g_ticks_10ms / 100U;
  uint32_t hh = (sec / 3600U) % 24U;
  uint32_t mm = (sec / 60U) % 60U;
  uint32_t ss = sec % 60U;

  char bar[CON_COLS + 1];
  for (int i = 0; i < CON_COLS; i++) bar[i] = ' ';
  bar[CON_COLS] = '\0';

  const char *title = " RiskOS ";
  int pos = 0;
  for (int i = 0; title[i] && pos < CON_COLS; i++) bar[pos++] = title[i];
  for (int i = 0; cwd[i] && pos < 30; i++) bar[pos++] = cwd[i];

  /* Right-aligned: "FS:XXK HH:MM:SS " */
  char right[22];
  right[0] = 'F'; right[1] = 'S'; right[2] = ':';
  right[3] = (char)('0' + (free_kb / 10U) % 10U);
  right[4] = (char)('0' + (free_kb % 10U));
  right[5] = 'K'; right[6] = ' ';
  right[7]  = (char)('0' + (hh / 10U)); right[8]  = (char)('0' + (hh % 10U)); right[9]  = ':';
  right[10] = (char)('0' + (mm / 10U)); right[11] = (char)('0' + (mm % 10U)); right[12] = ':';
  right[13] = (char)('0' + (ss / 10U)); right[14] = (char)('0' + (ss % 10U)); right[15] = ' ';
  right[16] = '\0';

  int rpos = CON_COLS - 16;
  for (int i = 0; i < 16 && rpos + i < CON_COLS; i++) {
    bar[rpos + i] = right[i];
  }

  for (int c = 0; c < CON_COLS; c++) {
    uint16_t fg = (c < 8) ? COL_CYAN : COL_BAR_FG;
    s_cells[0][c].ch = bar[c];
    s_cells[0][c].fg = fg;
    s_cells[0][c].bg = COL_BAR_BG;
    console_draw_cell(0, c, bar[c], fg, COL_BAR_BG, 0);
  }
}

static void scroll_up(void) {
  for (int r = CON_TOP_ROW; r < CON_ROWS - 1; r++) {
    for (int c = 0; c < CON_COLS; c++) {
      s_cells[r][c] = s_cells[r + 1][c];
      console_draw_cell(r, c, s_cells[r][c].ch, s_cells[r][c].fg, s_cells[r][c].bg, 0);
    }
  }
  for (int c = 0; c < CON_COLS; c++) {
    s_cells[CON_ROWS - 1][c].ch = ' ';
    s_cells[CON_ROWS - 1][c].fg = s_fg;
    s_cells[CON_ROWS - 1][c].bg = s_bg;
    console_draw_cell(CON_ROWS - 1, c, ' ', s_fg, s_bg, 0);
  }
}

void console_init(void) {
  bsp_set_vsync(0);
  bsp_set_page(0);
  for (int r = 0; r < CON_ROWS; r++) {
    for (int c = 0; c < CON_COLS; c++) {
      s_cells[r][c].ch = ' ';
      s_cells[r][c].fg = COL_WHITE;
      s_cells[r][c].bg = COL_BLACK;
    }
  }
  s_cur_row = CON_TOP_ROW;
  s_cur_col = 0;
  console_update_statusbar();
  console_repaint_all();
}

void console_clear(void) {
  for (int r = CON_TOP_ROW; r < CON_ROWS; r++) {
    for (int c = 0; c < CON_COLS; c++) {
      s_cells[r][c].ch = ' ';
      s_cells[r][c].fg = s_fg;
      s_cells[r][c].bg = s_bg;
    }
  }
  s_cur_row = CON_TOP_ROW;
  s_cur_col = 0;
  console_repaint_all();
  bsp_puts("\033[2J\033[H");
}

void console_set_color(uint16_t fg, uint16_t bg) {
  s_fg = fg;
  s_bg = bg;
}

void console_putc(char c) {
  bsp_putc(c);
  if (g_vga_owned_by_user) return;

  draw_cursor(0);
  if (c == '\r') {
    s_cur_col = 0;
  } else if (c == '\n') {
    s_cur_col = 0;
    s_cur_row++;
    if (s_cur_row >= CON_ROWS) {
      s_cur_row = CON_ROWS - 1;
      scroll_up();
    }
  } else if (c == '\b') {
    if (s_cur_col > 0) {
      s_cur_col--;
      s_cells[s_cur_row][s_cur_col].ch = ' ';
      s_cells[s_cur_row][s_cur_col].fg = s_fg;
      s_cells[s_cur_row][s_cur_col].bg = s_bg;
      console_draw_cell(s_cur_row, s_cur_col, ' ', s_fg, s_bg, 0);
    }
  } else if (c == '\t') {
    int spaces = 4 - (s_cur_col & 3);
    for (int i = 0; i < spaces; i++) {
      s_cells[s_cur_row][s_cur_col].ch = ' ';
      s_cells[s_cur_row][s_cur_col].fg = s_fg;
      s_cells[s_cur_row][s_cur_col].bg = s_bg;
      console_draw_cell(s_cur_row, s_cur_col, ' ', s_fg, s_bg, 0);
      if (++s_cur_col >= CON_COLS) {
        s_cur_col = 0;
        if (++s_cur_row >= CON_ROWS) {
          s_cur_row = CON_ROWS - 1;
          scroll_up();
        }
      }
    }
  } else if ((uint8_t)c >= 0x20 && (uint8_t)c <= 0x7E) {
    s_cells[s_cur_row][s_cur_col].ch = c;
    s_cells[s_cur_row][s_cur_col].fg = s_fg;
    s_cells[s_cur_row][s_cur_col].bg = s_bg;
    console_draw_cell(s_cur_row, s_cur_col, c, s_fg, s_bg, 0);
    s_cur_col++;
    if (s_cur_col >= CON_COLS) {
      s_cur_col = 0;
      s_cur_row++;
      if (s_cur_row >= CON_ROWS) {
        s_cur_row = CON_ROWS - 1;
        scroll_up();
      }
    }
  }
  draw_cursor(1);
}

void console_puts(const char *s) {
  while (*s) console_putc(*s++);
}

void console_write_out(const char *buf, size_t len) {
  if (g_stdout_fd >= 3) {
    ramfs_write(g_stdout_fd, buf, (uint32_t)len);
    return;
  }
  for (size_t i = 0; i < len; i++) {
    console_putc(buf[i]);
  }
}

static uint8_t read_raw_byte_blocking(void) {
  uint8_t b;
  while (!uart_rx_pop(&b)) {
    if (g_statusbar_dirty) {
      console_update_statusbar();
    }
  }
  return b;
}

static int read_raw_byte_timeout(uint8_t *out, uint32_t timeout_us) {
  uint64_t start = bsp_time_us();
  while (!uart_rx_pop(out)) {
    if ((bsp_time_us() - start) >= timeout_us) return 0;
  }
  return 1;
}

int console_read_key(void) {
  uint8_t b = read_raw_byte_blocking();
  if (b != 0x1B) {
    return (int)b;
  }

  uint8_t seq[4];
  if (!read_raw_byte_timeout(&seq[0], 15000)) return 0x1B;
  if (seq[0] == '[') {
    if (!read_raw_byte_timeout(&seq[1], 15000)) return 0x1B;
    switch (seq[1]) {
      case 'A': return KEY_UP;
      case 'B': return KEY_DOWN;
      case 'C': return KEY_RIGHT;
      case 'D': return KEY_LEFT;
      case 'H': return KEY_HOME;
      case 'F': return KEY_END;
      case '1': case '3': case '4': case '5': case '6':
        if (read_raw_byte_timeout(&seq[2], 15000) && seq[2] == '~') {
          if (seq[1] == '1') return KEY_HOME;
          if (seq[1] == '3') return KEY_DEL;
          if (seq[1] == '4') return KEY_END;
          if (seq[1] == '5') return KEY_PGUP;
          if (seq[1] == '6') return KEY_PGDN;
        }
        break;
      default: break;
    }
    return KEY_NONE;
  } else if (seq[0] == 'O') {
    if (!read_raw_byte_timeout(&seq[1], 15000)) return 0x1B;
    if (seq[1] == 'H') return KEY_HOME;
    if (seq[1] == 'F') return KEY_END;
  }
  return 0x1B;
}

void console_vga_acquire(void) {
  g_vga_owned_by_user = 1;
}

void console_vga_present(int page) {
  if (!g_vga_owned_by_user) return;
  bsp_present_page(page);
}

void console_vga_release(void) {
  if (!g_vga_owned_by_user) return;
  g_vga_owned_by_user = 0;
  bsp_set_vsync(0);
  bsp_set_page(0);
  console_update_statusbar();
  console_repaint_all();
}
