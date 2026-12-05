#include "os.h"

#define W 320
#define H 200

int main(void) {
  volatile uint16_t *vram = vga_acquire();
  int page = 0;
  int offset = 0;

  while (1) {
    int k = getc_nb();
    if (k == 'q' || k == 'Q') break;

    volatile uint16_t *fb = vram + page * 65536;
    for (int y = 0; y < H; y++) {
      uint16_t r = ((y + offset) >> 2) & 31;
      for (int x = 0; x < W; x++) {
        uint16_t g = ((x + offset) >> 2) & 63;
        uint16_t b = ((x ^ y) >> 3) & 31;
        fb[y * W + x] = (r << 11) | (g << 5) | b;
      }
    }

    vga_present(page);
    page ^= 1;
    offset += 2;
  }

  vga_release();
  return 0;
}
