#include "os.h"

int main(int argc, char **argv) {
  if (argc < 2) {
    u_puts("usage: crash <ill|align|loop>\n");
    return 1;
  }
  if (u_strcmp(argv[1], "ill") == 0) {
    u_puts("Triggering illegal instruction...\n");
    __asm__ volatile(".word 0x00000000");
  } else if (u_strcmp(argv[1], "align") == 0) {
    u_puts("Triggering misaligned load...\n");
    uint32_t v;
    __asm__ volatile("lw %0, 1(%1)" : "=r"(v) : "r"(0x00030000U));
    (void)v;
  } else if (u_strcmp(argv[1], "loop") == 0) {
    u_puts("Looping forever (press Ctrl+C)...\n");
    while (1) {}
  } else {
    u_puts("usage: crash <ill|align|loop>\n");
    return 1;
  }
  return 0;
}
