#include "kernel.h"

#define LINE_MAX 128
#define HIST_MAX 12
#define MAX_ARGS 16

static char s_hist[HIST_MAX][LINE_MAX];
static int s_hist_count = 0;

static const char *const s_builtins[] = {
  "help", "ls", "cd", "pwd", "cat", "echo", "touch", "mkdir",
  "rm", "cp", "mv", "hexdump", "stat", "df", "free", "uptime",
  "clear", "edit", "rx", "reboot", NULL
};

static uint32_t crc32_step(uint32_t crc, uint8_t b) {
  crc ^= b;
  for (int i = 0; i < 8; i++) {
    crc = (crc & 1U) ? ((crc >> 1) ^ 0xEDB88320U) : (crc >> 1);
  }
  return crc;
}

static int rx_read_byte(uint8_t *out, uint32_t timeout_us) {
  uint64_t t0 = bsp_time_us();
  while (!uart_rx_pop(out)) {
    if ((bsp_time_us() - t0) >= timeout_us) return 0;
  }
  return 1;
}

static void cmd_rx(const char *path) {
  k_printf("Waiting for RVFX transfer -> %s ...\n", path);
  uint8_t hdr[12];
  for (int i = 0; i < 12; i++) {
    if (!rx_read_byte(&hdr[i], 30000000ULL)) {
      k_printf("rx: timed out waiting for header\n");
      return;
    }
  }
  if (hdr[0] != 'R' || hdr[1] != 'V' || hdr[2] != 'F' || hdr[3] != 'X') {
    bsp_putc(0x15); bsp_putc('B');
    k_printf("rx: bad magic\n");
    return;
  }
  uint32_t size = (uint32_t)hdr[4] | ((uint32_t)hdr[5] << 8) | ((uint32_t)hdr[6] << 16) | ((uint32_t)hdr[7] << 24);
  uint32_t expected_crc = (uint32_t)hdr[8] | ((uint32_t)hdr[9] << 8) | ((uint32_t)hdr[10] << 16) | ((uint32_t)hdr[11] << 24);

  int fd = ramfs_open(path, O_WRONLY | O_CREAT | O_TRUNC);
  if (fd < 0) {
    bsp_putc(0x15); bsp_putc('O');
    k_printf("rx: cannot open %s\n", path);
    return;
  }

  bsp_putc(0x06); /* ACK header */

  uint32_t crc = 0xFFFFFFFFU;
  uint8_t chunk[64];
  uint32_t got = 0;
  while (got < size) {
    uint32_t n = 0;
    while (n < sizeof(chunk) && got + n < size) {
      uint8_t b;
      if (!rx_read_byte(&b, 3000000ULL)) {
        ramfs_close(fd);
        bsp_putc(0x15); bsp_putc('T');
        k_printf("rx: timeout\n");
        return;
      }
      crc = crc32_step(crc, b);
      chunk[n++] = b;
    }
    if (ramfs_write(fd, chunk, n) != (int)n) {
      ramfs_close(fd);
      bsp_putc(0x15); bsp_putc('W');
      k_printf("rx: write error (ramfs full)\n");
      return;
    }
    got += n;
  }
  ramfs_close(fd);

  crc ^= 0xFFFFFFFFU;
  if (crc != expected_crc) {
    bsp_putc(0x15); bsp_putc('C');
    k_printf("rx: CRC mismatch (got 0x%08x, exp 0x%08x)\n", crc, expected_crc);
    return;
  }
  bsp_putc(0x06); /* ACK payload */
  k_printf("rx: saved %u bytes to %s\n", size, path);
}

static void cmd_ls(const char *path) {
  const char *target = (path && path[0]) ? path : ".";
  struct rk_stat st;
  if (ramfs_stat(target, &st) < 0) {
    k_printf("ls: cannot access '%s'\n", target);
    return;
  }
  if (st.type == RK_TYPE_FILE) {
    k_printf("  %6u  %s\n", st.size, target);
    return;
  }
  int fd = ramfs_open(target, O_RDONLY);
  if (fd < 0) return;
  struct rk_dirent ent;
  while (ramfs_readdir(fd, &ent) > 0) {
    if (ent.type == RK_TYPE_DIR) {
      if (g_stdout_fd < 0) console_set_color(COL_CYAN, COL_BLACK);
      k_printf("  <DIR>   %s/\n", ent.name);
    } else {
      if (g_stdout_fd < 0) console_set_color(COL_WHITE, COL_BLACK);
      k_printf("  %6u  %s\n", ent.size, ent.name);
    }
  }
  if (g_stdout_fd < 0) console_set_color(COL_WHITE, COL_BLACK);
  ramfs_close(fd);
}

static void cmd_cat(const char *path) {
  int fd = ramfs_open(path, O_RDONLY);
  if (fd < 0) {
    k_printf("cat: cannot open '%s'\n", path);
    return;
  }
  char buf[128];
  int n;
  while ((n = ramfs_read(fd, buf, sizeof(buf))) > 0) {
    console_write_out(buf, (size_t)n);
  }
  ramfs_close(fd);
}

static void cmd_cp(const char *src, const char *dst) {
  int sfd = ramfs_open(src, O_RDONLY);
  if (sfd < 0) { k_printf("cp: cannot open '%s'\n", src); return; }
  int dfd = ramfs_open(dst, O_WRONLY | O_CREAT | O_TRUNC);
  if (dfd < 0) { ramfs_close(sfd); k_printf("cp: cannot create '%s'\n", dst); return; }
  char buf[128];
  int n;
  while ((n = ramfs_read(sfd, buf, sizeof(buf))) > 0) {
    if (ramfs_write(dfd, buf, (uint32_t)n) != n) {
      k_printf("cp: write failed\n");
      break;
    }
  }
  ramfs_close(sfd);
  ramfs_close(dfd);
}

static void cmd_hexdump(const char *path) {
  int fd = ramfs_open(path, O_RDONLY);
  if (fd < 0) { k_printf("hexdump: cannot open '%s'\n", path); return; }
  uint8_t buf[8];
  uint32_t off = 0;
  int n;
  while ((n = ramfs_read(fd, buf, sizeof(buf))) > 0) {
    k_printf("%04x: ", off);
    for (int i = 0; i < 8; i++) {
      if (i < n) k_printf("%02x ", buf[i]);
      else k_printf("   ");
    }
    k_printf(" ");
    for (int i = 0; i < n; i++) {
      char c = (buf[i] >= 0x20 && buf[i] <= 0x7E) ? (char)buf[i] : '.';
      k_printf("%c", c);
    }
    k_printf("\n");
    off += (uint32_t)n;
  }
  ramfs_close(fd);
}

static void redraw_line(const char *buf, int len, int cur, int prev_len) {
  k_printf("\r");
  char cwd[32];
  ramfs_getcwd(cwd, sizeof(cwd));
  console_set_color(COL_GREEN, COL_BLACK);
  console_puts("riskos:");
  console_set_color(COL_CYAN, COL_BLACK);
  console_puts(cwd);
  console_set_color(COL_WHITE, COL_BLACK);
  console_puts("$ ");
  for (int i = 0; i < len; i++) console_putc(buf[i]);
  for (int i = len; i < prev_len; i++) console_putc(' ');
  for (int i = 0; i < (prev_len > len ? prev_len : len) - cur; i++) console_putc('\b');
}

static int read_command_line(char *line) {
  char cwd[32];
  ramfs_getcwd(cwd, sizeof(cwd));
  console_set_color(COL_GREEN, COL_BLACK);
  console_puts("riskos:");
  console_set_color(COL_CYAN, COL_BLACK);
  console_puts(cwd);
  console_set_color(COL_WHITE, COL_BLACK);
  console_puts("$ ");

  int len = 0;
  int cur = 0;
  int hist_idx = s_hist_count;
  line[0] = '\0';

  while (1) {
    int k = console_read_key();
    int prev_len = len;

    if (k == '\r' || k == '\n') {
      console_putc('\n');
      line[len] = '\0';
      return len;
    } else if (k == 0x03) { /* Ctrl+C */
      console_puts("^C\n");
      line[0] = '\0';
      return 0;
    } else if (k == 0x7F || k == 0x08) {
      if (cur > 0) {
        for (int i = cur - 1; i < len - 1; i++) line[i] = line[i + 1];
        len--;
        cur--;
        line[len] = '\0';
        redraw_line(line, len, cur, prev_len);
      }
    } else if (k == KEY_DEL) {
      if (cur < len) {
        for (int i = cur; i < len - 1; i++) line[i] = line[i + 1];
        len--;
        line[len] = '\0';
        redraw_line(line, len, cur, prev_len);
      }
    } else if (k == KEY_LEFT) {
      if (cur > 0) { cur--; redraw_line(line, len, cur, prev_len); }
    } else if (k == KEY_RIGHT) {
      if (cur < len) { cur++; redraw_line(line, len, cur, prev_len); }
    } else if (k == KEY_HOME) {
      cur = 0; redraw_line(line, len, cur, prev_len);
    } else if (k == KEY_END) {
      cur = len; redraw_line(line, len, cur, prev_len);
    } else if (k == KEY_UP) {
      if (hist_idx > 0) {
        hist_idx--;
        k_strcpy(line, s_hist[hist_idx]);
        len = (int)k_strlen(line);
        cur = len;
        redraw_line(line, len, cur, prev_len);
      }
    } else if (k == KEY_DOWN) {
      if (hist_idx < s_hist_count - 1) {
        hist_idx++;
        k_strcpy(line, s_hist[hist_idx]);
        len = (int)k_strlen(line);
        cur = len;
        redraw_line(line, len, cur, prev_len);
      } else if (hist_idx == s_hist_count - 1) {
        hist_idx = s_hist_count;
        line[0] = '\0';
        len = cur = 0;
        redraw_line(line, len, cur, prev_len);
      }
    } else if (k == '\t') {
      /* Simple prefix completion on last token */
      int start = cur;
      while (start > 0 && line[start - 1] != ' ') start--;
      int plen = cur - start;
      if (plen > 0) {
        const char *match = NULL;
        if (start == 0) {
          for (int i = 0; s_builtins[i]; i++) {
            if (k_strncmp(s_builtins[i], line, (size_t)plen) == 0) {
              match = s_builtins[i];
              break;
            }
          }
        }
        char buf[32];
        if (!match) {
          const char *dir = (start == 0) ? "/bin" : ".";
          int fd = ramfs_open(dir, O_RDONLY);
          if (fd >= 0) {
            struct rk_dirent ent;
            while (ramfs_readdir(fd, &ent) > 0) {
              if (k_strncmp(ent.name, line + start, (size_t)plen) == 0) {
                k_strcpy(buf, ent.name);
                match = buf;
                break;
              }
            }
            ramfs_close(fd);
          }
        }
        if (match) {
          int mlen = (int)k_strlen(match);
          if (start + mlen < LINE_MAX - 1) {
            k_strcpy(line + start, match);
            len = cur = start + mlen;
            redraw_line(line, len, cur, prev_len);
          }
        }
      }
    } else if (k >= 0x20 && k <= 0x7E) {
      if (len < LINE_MAX - 1) {
        for (int i = len; i > cur; i--) line[i] = line[i - 1];
        line[cur++] = (char)k;
        len++;
        line[len] = '\0';
        redraw_line(line, len, cur, prev_len);
      }
    }
  }
}

static void execute_line(char *line) {
  char *argv[MAX_ARGS];
  int argc = 0;
  char *redir_file = NULL;
  int redir_append = 0;

  char *p = line;
  while (*p && argc < MAX_ARGS) {
    while (*p == ' ' || *p == '\t') p++;
    if (!*p) break;

    if (*p == '>') {
      p++;
      if (*p == '>') { redir_append = 1; p++; }
      while (*p == ' ' || *p == '\t') p++;
      if (*p) {
        redir_file = p;
        while (*p && *p != ' ' && *p != '\t') p++;
        if (*p) *p++ = '\0';
      }
      continue;
    }

    if (*p == '"') {
      p++;
      argv[argc++] = p;
      while (*p && *p != '"') p++;
      if (*p) *p++ = '\0';
    } else {
      argv[argc++] = p;
      while (*p && *p != ' ' && *p != '\t') p++;
      if (*p) *p++ = '\0';
    }
  }

  if (argc == 0) return;

  int out_fd = -1;
  if (redir_file) {
    int flags = O_WRONLY | O_CREAT | (redir_append ? O_APPEND : O_TRUNC);
    out_fd = ramfs_open(redir_file, flags);
    if (out_fd < 0) {
      k_printf("sh: cannot open '%s' for write\n", redir_file);
      return;
    }
  }

  g_stdout_fd = out_fd;
  const char *cmd = argv[0];

  if (k_strcmp(cmd, "help") == 0) {
    k_printf("Built-ins: ls cd pwd cat echo touch mkdir rm cp mv\n");
    k_printf("  hexdump stat df free uptime clear edit rx reboot\n");
    k_printf("Apps (/bin): hello wc grep sysinfo crash gol cc\n");
    k_printf("Redirection: cmd > file | cmd >> file\n");
  } else if (k_strcmp(cmd, "ls") == 0) {
    cmd_ls(argc > 1 ? argv[1] : ".");
  } else if (k_strcmp(cmd, "cd") == 0) {
    if (ramfs_chdir(argc > 1 ? argv[1] : "/") < 0) k_printf("cd: no such directory\n");
    console_update_statusbar();
  } else if (k_strcmp(cmd, "pwd") == 0) {
    char cwd[128];
    ramfs_getcwd(cwd, sizeof(cwd));
    k_printf("%s\n", cwd);
  } else if (k_strcmp(cmd, "cat") == 0) {
    if (argc < 2) k_printf("usage: cat <file>\n");
    else cmd_cat(argv[1]);
  } else if (k_strcmp(cmd, "echo") == 0) {
    for (int i = 1; i < argc; i++) {
      if (i > 1) console_write_out(" ", 1);
      console_write_out(argv[i], k_strlen(argv[i]));
    }
    console_write_out("\n", 1);
  } else if (k_strcmp(cmd, "touch") == 0) {
    if (argc < 2) k_printf("usage: touch <file>\n");
    else {
      int fd = ramfs_open(argv[1], O_WRONLY | O_CREAT);
      if (fd >= 0) ramfs_close(fd);
      else k_printf("touch: failed\n");
    }
  } else if (k_strcmp(cmd, "mkdir") == 0) {
    if (argc < 2 || ramfs_mkdir(argv[1]) < 0) k_printf("mkdir: failed\n");
  } else if (k_strcmp(cmd, "rm") == 0) {
    if (argc < 2 || ramfs_unlink(argv[1]) < 0) k_printf("rm: failed\n");
  } else if (k_strcmp(cmd, "cp") == 0) {
    if (argc < 3) k_printf("usage: cp <src> <dst>\n");
    else cmd_cp(argv[1], argv[2]);
  } else if (k_strcmp(cmd, "mv") == 0) {
    if (argc < 3) k_printf("usage: mv <src> <dst>\n");
    else { cmd_cp(argv[1], argv[2]); ramfs_unlink(argv[1]); }
  } else if (k_strcmp(cmd, "hexdump") == 0) {
    if (argc < 2) k_printf("usage: hexdump <file>\n");
    else cmd_hexdump(argv[1]);
  } else if (k_strcmp(cmd, "stat") == 0) {
    struct rk_stat st;
    if (argc < 2 || ramfs_stat(argv[1], &st) < 0) k_printf("stat: not found\n");
    else k_printf("inode=%u type=%s size=%u blocks=%u\n",
                  st.inode, st.type == RK_TYPE_DIR ? "dir" : "file", st.size, st.blocks);
  } else if (k_strcmp(cmd, "df") == 0 || k_strcmp(cmd, "free") == 0) {
    struct rk_sysinfo si;
    ramfs_sysinfo(&si);
    k_printf("ramfs: %u/%u bytes used (%u/%u inodes)\n",
             si.ramfs_used_bytes, si.ramfs_total_bytes,
             si.ramfs_inodes_used, si.ramfs_inodes_total);
    k_printf("user arena: %u KB @ 0x%08x\n", si.user_arena_bytes / 1024U, USER_ARENA_BASE);
  } else if (k_strcmp(cmd, "uptime") == 0) {
    uint32_t ms = g_ticks_10ms * 10U;
    k_printf("up %u.%02u s\n", ms / 1000U, (ms % 1000U) / 10U);
  } else if (k_strcmp(cmd, "clear") == 0) {
    console_clear();
  } else if (k_strcmp(cmd, "edit") == 0) {
    if (argc < 2) k_printf("usage: edit <file>\n");
    else {
      g_stdout_fd = -1;
      editor_run(argv[1]);
    }
  } else if (k_strcmp(cmd, "rx") == 0) {
    if (argc < 2) k_printf("usage: rx <path>\n");
    else {
      g_stdout_fd = -1;
      cmd_rx(argv[1]);
    }
  } else if (k_strcmp(cmd, "reboot") == 0) {
    k_printf("Rebooting...\n");
    bsp_exit();
  } else {
    g_stdout_fd = -1;
    int rc = loader_exec(cmd, argc, argv, out_fd);
    if (rc == -127) {
      k_printf("sh: %s: command not found\n", cmd);
    }
  }

  g_stdout_fd = -1;
  if (out_fd >= 3) ramfs_close(out_fd);
  console_update_statusbar();
}

void shell_run(void) {
  char line[LINE_MAX];
  while (1) {
    int len = read_command_line(line);
    if (len > 0) {
      if (s_hist_count == HIST_MAX) {
        for (int i = 0; i < HIST_MAX - 1; i++) k_strcpy(s_hist[i], s_hist[i + 1]);
        s_hist_count--;
      }
      k_strcpy(s_hist[s_hist_count++], line);
      execute_line(line);
    }
  }
}
