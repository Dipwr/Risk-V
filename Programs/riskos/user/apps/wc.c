#include "os.h"

int main(int argc, char **argv) {
  if (argc < 2) {
    u_puts("usage: wc <file>\n");
    return 1;
  }
  int fd = sys_open(argv[1], O_RDONLY);
  if (fd < 0) {
    u_printf("wc: cannot open '%s'\n", argv[1]);
    return 1;
  }

  uint32_t lines = 0, words = 0, bytes = 0;
  int in_word = 0;
  char buf[128];
  int n;
  while ((n = sys_read(fd, buf, sizeof(buf))) > 0) {
    for (int i = 0; i < n; i++) {
      char c = buf[i];
      bytes++;
      if (c == '\n') lines++;
      if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
        in_word = 0;
      } else if (!in_word) {
        in_word = 1;
        words++;
      }
    }
  }
  sys_close(fd);
  u_printf("%u %u %u %s\n", lines, words, bytes, argv[1]);
  return 0;
}
