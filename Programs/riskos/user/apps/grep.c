#include "os.h"

static int contains(const char *hay, const char *needle) {
  size_t nlen = u_strlen(needle);
  if (nlen == 0) return 1;
  for (size_t i = 0; hay[i]; i++) {
    size_t j = 0;
    while (j < nlen && hay[i + j] == needle[j]) j++;
    if (j == nlen) return 1;
  }
  return 0;
}

int main(int argc, char **argv) {
  if (argc < 3) {
    u_puts("usage: grep <pattern> <file>\n");
    return 1;
  }
  int fd = sys_open(argv[2], O_RDONLY);
  if (fd < 0) {
    u_printf("grep: cannot open '%s'\n", argv[2]);
    return 1;
  }

  char line[160];
  int lpos = 0;
  uint32_t lineno = 1;
  char buf[128];
  int n;
  while ((n = sys_read(fd, buf, sizeof(buf))) > 0) {
    for (int i = 0; i < n; i++) {
      char c = buf[i];
      if (c == '\n') {
        line[lpos] = '\0';
        if (contains(line, argv[1])) {
          u_printf("%u: %s\n", lineno, line);
        }
        lpos = 0;
        lineno++;
      } else if (lpos < (int)sizeof(line) - 1) {
        line[lpos++] = c;
      }
    }
  }
  if (lpos > 0) {
    line[lpos] = '\0';
    if (contains(line, argv[1])) u_printf("%u: %s\n", lineno, line);
  }
  sys_close(fd);
  return 0;
}
