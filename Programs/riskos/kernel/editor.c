#include "kernel.h"

#define EDIT_BUF_MAX 16384
#define EDIT_TEXT_ROWS 23 /* Rows 1..23 */

static char s_ebuf[EDIT_BUF_MAX];
static int s_elen = 0;
static int s_ecur = 0;
static int s_top_line = 0;
static int s_left_col = 0;
static int s_dirty = 0;

static void buf_insert(int pos, char ch) {
  if (s_elen >= EDIT_BUF_MAX - 1) return;
  for (int i = s_elen; i > pos; i--) s_ebuf[i] = s_ebuf[i - 1];
  s_ebuf[pos] = ch;
  s_elen++;
  s_ebuf[s_elen] = '\0';
  s_dirty = 1;
}

static void buf_delete(int pos) {
  if (pos < 0 || pos >= s_elen) return;
  for (int i = pos; i < s_elen - 1; i++) s_ebuf[i] = s_ebuf[i + 1];
  s_elen--;
  s_ebuf[s_elen] = '\0';
  s_dirty = 1;
}

static void get_cursor_lc(int pos, int *line_out, int *col_out) {
  int line = 0, col = 0;
  for (int i = 0; i < pos && i < s_elen; i++) {
    if (s_ebuf[i] == '\n') {
      line++;
      col = 0;
    } else {
      col++;
    }
  }
  *line_out = line;
  *col_out = col;
}

static int line_start_offset(int target_line) {
  if (target_line <= 0) return 0;
  int line = 0;
  for (int i = 0; i < s_elen; i++) {
    if (s_ebuf[i] == '\n') {
      line++;
      if (line == target_line) return i + 1;
    }
  }
  return s_elen;
}

static int line_length(int start) {
  int len = 0;
  while (start + len < s_elen && s_ebuf[start + len] != '\n') len++;
  return len;
}

static void draw_bar_text(int row, const char *text, uint16_t fg, uint16_t bg) {
  int len = (int)k_strlen(text);
  for (int c = 0; c < CON_COLS; c++) {
    char ch = (c < len) ? text[c] : ' ';
    console_draw_cell(row, c, ch, fg, bg, 0);
  }
}

static void editor_render(const char *path, const char *status_msg) {
  int cur_line, cur_col;
  get_cursor_lc(s_ecur, &cur_line, &cur_col);

  if (cur_line < s_top_line) s_top_line = cur_line;
  if (cur_line >= s_top_line + EDIT_TEXT_ROWS) s_top_line = cur_line - EDIT_TEXT_ROWS + 1;
  if (cur_col < s_left_col) s_left_col = cur_col;
  if (cur_col >= s_left_col + CON_COLS) s_left_col = cur_col - CON_COLS + 1;

  char top[CON_COLS + 1];
  k_memset(top, ' ', CON_COLS);
  top[CON_COLS] = '\0';
  int p = 0;
  const char *hdr = " EDIT: ";
  while (*hdr && p < CON_COLS) top[p++] = *hdr++;
  for (int i = 0; path[i] && p < 34; i++) top[p++] = path[i];
  if (s_dirty && p < 36) top[p++] = '*';
  draw_bar_text(0, top, COL_BAR_FG, COL_BAR_BG);

  /* Draw text rows 1..23 */
  int off = line_start_offset(s_top_line);
  for (int r = 0; r < EDIT_TEXT_ROWS; r++) {
    int line_no = s_top_line + r;
    int screen_r = 1 + r;
    int line_len = 0;
    if (off <= s_elen && (line_no == 0 || off > 0)) {
      line_len = line_length(off);
    }

    for (int c = 0; c < CON_COLS; c++) {
      int text_col = s_left_col + c;
      char ch = ' ';
      if (text_col < line_len) ch = s_ebuf[off + text_col];
      int is_cur = (line_no == cur_line && text_col == cur_col);
      console_draw_cell(screen_r, c, ch, COL_WHITE, COL_BLACK, is_cur);
    }
    off += line_len;
    if (off < s_elen && s_ebuf[off] == '\n') off++;
    else off = s_elen + 1;
  }

  if (status_msg && status_msg[0]) {
    draw_bar_text(CON_ROWS - 1, status_msg, COL_YELLOW, COL_BAR_BG);
  } else {
    draw_bar_text(CON_ROWS - 1, " ^S Save   ^Q Quit   ^K DelLine", COL_CYAN, COL_BAR_BG);
  }
}

static int editor_save(const char *path) {
  int fd = ramfs_open(path, O_WRONLY | O_CREAT | O_TRUNC);
  if (fd < 0) return -1;
  if (s_elen > 0) {
    if (ramfs_write(fd, s_ebuf, (uint32_t)s_elen) != s_elen) {
      ramfs_close(fd);
      return -1;
    }
  }
  ramfs_close(fd);
  s_dirty = 0;
  return 0;
}

void editor_run(const char *path) {
  s_elen = 0;
  s_ecur = 0;
  s_top_line = 0;
  s_left_col = 0;
  s_dirty = 0;
  s_ebuf[0] = '\0';

  int fd = ramfs_open(path, O_RDONLY);
  if (fd >= 0) {
    int n = ramfs_read(fd, s_ebuf, EDIT_BUF_MAX - 1);
    if (n > 0) {
      s_elen = n;
      s_ebuf[s_elen] = '\0';
    }
    ramfs_close(fd);
  }

  const char *msg = "";
  while (1) {
    editor_render(path, msg);
    msg = "";
    int k = console_read_key();

    if (k == 0x13) { /* Ctrl+S */
      msg = (editor_save(path) == 0) ? " Saved!" : " Save failed (disk full?)";
    } else if (k == 0x11) { /* Ctrl+Q */
      if (!s_dirty) break;
      editor_render(path, " Unsaved changes! Save? (y/n/c)");
      int ans = console_read_key();
      if (ans == 'y' || ans == 'Y') {
        editor_save(path);
        break;
      } else if (ans == 'n' || ans == 'N') {
        break;
      }
    } else if (k == 0x0B) { /* Ctrl+K: delete current line */
      int line, col;
      get_cursor_lc(s_ecur, &line, &col);
      int ls = line_start_offset(line);
      int ll = line_length(ls);
      int del = ll + ((ls + ll < s_elen && s_ebuf[ls + ll] == '\n') ? 1 : 0);
      for (int i = 0; i < del; i++) buf_delete(ls);
      s_ecur = ls;
    } else if (k == '\r' || k == '\n') {
      buf_insert(s_ecur++, '\n');
    } else if (k == 0x7F || k == 0x08) {
      if (s_ecur > 0) {
        s_ecur--;
        buf_delete(s_ecur);
      }
    } else if (k == KEY_DEL) {
      if (s_ecur < s_elen) buf_delete(s_ecur);
    } else if (k == KEY_LEFT) {
      if (s_ecur > 0) s_ecur--;
    } else if (k == KEY_RIGHT) {
      if (s_ecur < s_elen) s_ecur++;
    } else if (k == KEY_HOME) {
      int line, col;
      get_cursor_lc(s_ecur, &line, &col);
      s_ecur = line_start_offset(line);
    } else if (k == KEY_END) {
      int line, col;
      get_cursor_lc(s_ecur, &line, &col);
      int ls = line_start_offset(line);
      s_ecur = ls + line_length(ls);
    } else if (k == KEY_UP) {
      int line, col;
      get_cursor_lc(s_ecur, &line, &col);
      if (line > 0) {
        int prev_ls = line_start_offset(line - 1);
        int prev_ll = line_length(prev_ls);
        s_ecur = prev_ls + (col < prev_ll ? col : prev_ll);
      }
    } else if (k == KEY_DOWN) {
      int line, col;
      get_cursor_lc(s_ecur, &line, &col);
      int cur_ls = line_start_offset(line);
      int cur_ll = line_length(cur_ls);
      if (cur_ls + cur_ll < s_elen) {
        int next_ls = cur_ls + cur_ll + 1;
        int next_ll = line_length(next_ls);
        s_ecur = next_ls + (col < next_ll ? col : next_ll);
      }
    } else if (k >= 0x20 && k <= 0x7E) {
      buf_insert(s_ecur++, (char)k);
    }
  }

  console_update_statusbar();
  console_repaint_all();
}
