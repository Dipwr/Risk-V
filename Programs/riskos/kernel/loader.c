#include "kernel.h"

int g_stdout_fd = -1;

int loader_exec(const char *cmd_or_path, int argc, char **argv, int stdout_fd) {
  char path[128];
  int has_slash = 0;
  for (int i = 0; cmd_or_path[i]; i++) {
    if (cmd_or_path[i] == '/') {
      has_slash = 1;
      break;
    }
  }

  if (has_slash) {
    k_strncpy(path, cmd_or_path, sizeof(path) - 1);
    path[sizeof(path) - 1] = '\0';
  } else {
    k_strcpy(path, "/bin/");
    k_strncpy(path + 5, cmd_or_path, sizeof(path) - 6);
    path[sizeof(path) - 1] = '\0';
  }

  int fd = ramfs_open(path, O_RDONLY);
  if (fd < 0) return -127; /* Not found */

  struct rkex_header hdr;
  if (ramfs_read(fd, &hdr, sizeof(hdr)) != (int)sizeof(hdr) || hdr.magic != RKEX_MAGIC) {
    ramfs_close(fd);
    console_set_color(COL_RED, COL_BLACK);
    k_printf("exec: '%s' is not a valid RKEX executable\n", path);
    console_set_color(COL_WHITE, COL_BLACK);
    return -1;
  }

  if (hdr.entry < USER_ARENA_BASE ||
      hdr.image_size < sizeof(hdr) ||
      (hdr.image_size + hdr.bss_size) > (USER_ARENA_SIZE - 4096U)) {
    ramfs_close(fd);
    console_set_color(COL_RED, COL_BLACK);
    k_printf("exec: '%s' exceeds user arena\n", path);
    console_set_color(COL_WHITE, COL_BLACK);
    return -1;
  }

  uint8_t *arena = (uint8_t *)(uintptr_t)USER_ARENA_BASE;
  k_memcpy(arena, &hdr, sizeof(hdr));
  uint32_t remain = hdr.image_size - sizeof(hdr);
  uint32_t pos = sizeof(hdr);
  while (remain > 0) {
    int n = ramfs_read(fd, arena + pos, remain);
    if (n <= 0) break;
    pos += (uint32_t)n;
    remain -= (uint32_t)n;
  }
  ramfs_close(fd);

  if (hdr.bss_size > 0) {
    k_memset(arena + hdr.image_size, 0, hdr.bss_size);
  }

  /* Copy argv strings & pointer table onto top of user stack */
  uint32_t sp = USER_STACK_TOP;
  uint32_t user_ptrs[16];
  int max_args = argc > 15 ? 15 : argc;
  for (int i = max_args - 1; i >= 0; i--) {
    size_t len = k_strlen(argv[i]) + 1U;
    sp -= (uint32_t)len;
    k_memcpy((void *)(uintptr_t)sp, argv[i], len);
    user_ptrs[i] = sp;
  }
  sp &= ~15U;
  sp -= (uint32_t)((max_args + 1) * 4);
  uint32_t *uargv = (uint32_t *)(uintptr_t)sp;
  for (int i = 0; i < max_args; i++) uargv[i] = user_ptrs[i];
  uargv[max_args] = 0;
  sp &= ~15U;

  g_stdout_fd = stdout_fd;
  int rc = user_enter(hdr.entry, sp, max_args, (char **)(uintptr_t)uargv);
  g_stdout_fd = -1;

  if (g_vga_owned_by_user) console_vga_release();
  ramfs_close_user_fds();
  return rc;
}
