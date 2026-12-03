#include "os.h"

#define GW 160
#define GH 100
#define PAGE_STRIDE 65536U

static uint8_t s_grid[2][GH][GW];
static uint32_t s_rng = 0x12345678U;

static uint32_t xorshift32(void) {
  uint32_t x = s_rng;
  x ^= x << 13;
  x ^= x >> 17;
  x ^= x << 5;
  s_rng = x;
  return x;
}

static void randomize(int cur) {
  for (int y = 0; y < GH; y++) {
    for (int x = 0; x < GW; x++) {
      s_grid[cur][y][x] = (uint8_t)((xorshift32() & 7U) == 0U);
    }
  }
}

int main(int argc, char **argv) {
  (void)argc; (void)argv;
  s_rng ^= (uint32_t)sys_time_us();
  if (s_rng == 0) s_rng = 0xCAFEBABEU;

  int cur = 0;
  randomize(cur);

  volatile uint16_t *vram = sys_vga_acquire();
  int page = 0;

  while (1) {
    int k = sys_getc_nb();
    if (k == 'q' || k == 'Q') break;
    if (k == 'r' || k == 'R') randomize(cur);

    int nxt = cur ^ 1;
    volatile uint16_t *fb = &vram[(uint32_t)page * PAGE_STRIDE];

    for (int y = 0; y < GH; y++) {
      int ym = (y == 0) ? (GH - 1) : (y - 1);
      int yp = (y == GH - 1) ? 0 : (y + 1);
      volatile uint16_t *row0 = &fb[(y * 2) * 320];
      volatile uint16_t *row1 = &fb[(y * 2 + 1) * 320];

      for (int x = 0; x < GW; x++) {
        int xm = (x == 0) ? (GW - 1) : (x - 1);
        int xp = (x == GW - 1) ? 0 : (x + 1);

        int n = s_grid[cur][ym][xm] + s_grid[cur][ym][x] + s_grid[cur][ym][xp] +
                s_grid[cur][y][xm]  +                      s_grid[cur][y][xp]  +
                s_grid[cur][yp][xm] + s_grid[cur][yp][x] + s_grid[cur][yp][xp];

        uint8_t alive = s_grid[cur][y][x];
        uint8_t next_alive = (n == 3 || (alive && n == 2)) ? 1 : 0;
        s_grid[nxt][y][x] = next_alive;

        uint16_t col = next_alive ? (alive ? 0x07E0U : 0x07FFU) : 0x0000U;
        row0[x * 2] = col; row0[x * 2 + 1] = col;
        row1[x * 2] = col; row1[x * 2 + 1] = col;
      }
    }

    sys_vga_present(page);
    page ^= 1;
    cur = nxt;
  }

  sys_vga_release();
  return 0;
}
