/* ============================================================================
 * RV32IM CHRONOMETER / STOPWATCH & TIMER VERIFICATION APP
 * Tests 1 MHz CLINT mtime/mtimecmp, 100 Hz MTI interrupts, and time/timeh CSRs
 * VGA: 320x200 RGB565 double-buffered display
 * UART controls: Space/s = Start/Pause, l = Lap, r = Reset, q/Esc = Exit
 * ============================================================================
 */

#include "bsp.h"
#include "fmt.h"
#include "gfx.h"
#include <stdint.h>

#define C_BG     RGB565(1, 3, 6)
#define C_HDR    RGB565(3, 8, 16)
#define C_PANEL  RGB565(2, 5, 10)
#define C_BORDER RGB565(8, 18, 12)
#define C_WHITE  GFX_WHITE
#define C_GRAY   RGB565(20, 42, 20)
#define C_CYAN   GFX_CYAN
#define C_GREEN  RGB565(4, 63, 10)
#define C_AMBER  RGB565(31, 46, 0)
#define C_RED    RGB565(31, 10, 6)

#define IRQ_PERIOD_US 10000ULL /* 10 ms -> 100 Hz Machine Timer Interrupt */
#define MAX_LAPS      4

static volatile uint32_t g_irq_ticks = 0;
static volatile uint32_t g_chrono_cs = 0; /* Elapsed centiseconds (10 ms) */
static volatile uint32_t g_running = 1;
static volatile uint64_t g_next_cmp = 0;

#ifdef TARGET_MULTI_CYCLE
__attribute__((interrupt("machine"), aligned(4))) static void
chrono_trap_handler(void) {
  uint32_t mcause;
  __asm__ volatile("csrr %0, mcause" : "=r"(mcause));

  if (mcause == 0x80000007UL) {
    uint64_t now;
    uint32_t hi0, lo, hi1;
    do {
      hi0 = *BSP_MTIME_HI;
      lo = *BSP_MTIME_LO;
      hi1 = *BSP_MTIME_HI;
    } while (hi0 != hi1);
    now = ((uint64_t)hi0 << 32) | (uint64_t)lo;

    g_irq_ticks++;
    if (g_running) {
      g_chrono_cs++;
    }

    g_next_cmp += IRQ_PERIOD_US;
    if (g_next_cmp <= now) {
      g_next_cmp = now + IRQ_PERIOD_US;
    }

    *BSP_MTIMECMP_LO = 0xFFFFFFFFU;
    *BSP_MTIMECMP_HI = (uint32_t)(g_next_cmp >> 32);
    *BSP_MTIMECMP_LO = (uint32_t)(g_next_cmp & 0xFFFFFFFFU);
  }
}

static void timer_irq_init(void) {
  __asm__ volatile("csrci mstatus, 8" ::: "memory");
  g_next_cmp = bsp_time_us() + IRQ_PERIOD_US;
  bsp_timer_set_cmp(g_next_cmp);
  __asm__ volatile("csrw mtvec, %0" :: "r"(chrono_trap_handler));
  __asm__ volatile("csrw mie, %0" :: "r"(1U << 7)); /* MTIE */
  __asm__ volatile("csrsi mstatus, 8" ::: "memory"); /* MIE */
}
#endif

static void format_cs(uint32_t cs, char *out) {
  uint32_t cc = cs % 100U;
  uint32_t total_s = cs / 100U;
  uint32_t ss = total_s % 60U;
  uint32_t mm = (total_s / 60U) % 100U;
  out[0] = (char)('0' + (mm / 10U));
  out[1] = (char)('0' + (mm % 10U));
  out[2] = ':';
  out[3] = (char)('0' + (ss / 10U));
  out[4] = (char)('0' + (ss % 10U));
  out[5] = '.';
  out[6] = (char)('0' + (cc / 10U));
  out[7] = (char)('0' + (cc % 10U));
  out[8] = '\0';
}

static void render_frame(int page, uint32_t cs, uint32_t irqs, uint64_t elapsed_us,
                         uint32_t running, const uint32_t *laps,
                         int lap_count) {
  char tbuf[12];
  char nbuf[16];

  gfx_fill_rect(page, 0, 0, SCREEN_WIDTH, SCREEN_HEIGHT, C_BG);

  /* Header */
  gfx_fill_rect(page, 0, 0, SCREEN_WIDTH, 18, C_HDR);
  gfx_draw_str_5x7(page, 8, 5, "CHRONOMETER  CLINT 1MHZ + MTI 100HZ", C_WHITE,
                   1);

  /* Main clock panel */
  gfx_fill_rect(page, 16, 24, 288, 66, C_PANEL);
  gfx_draw_rect(page, 16, 24, 288, 66, running ? C_CYAN : C_AMBER);

  format_cs(cs, tbuf);
  /* 8 chars * 24 px = 192 px -> centered at x = (320 - 192) / 2 = 64 */
  gfx_draw_str_5x7(page, 64, 34, tbuf, running ? C_GREEN : C_AMBER, 4);

  gfx_draw_str_5x7(page, 26, 74, running ? "[RUNNING]" : "[PAUSED] ",
                   running ? C_GREEN : C_AMBER, 1);

  gfx_draw_str_5x7(page, 108, 74, "MTI:", C_GRAY, 1);
  fmt_append_u32(nbuf, irqs);
  gfx_draw_str_5x7(page, 136, 74, nbuf, C_CYAN, 1);

  /* Elapsed hardware mtime panel */
  gfx_fill_rect(page, 16, 96, 288, 22, C_PANEL);
  gfx_draw_rect(page, 16, 96, 288, 22, C_BORDER);
  gfx_draw_str_5x7(page, 24, 103, "MTIME MS:", C_GRAY, 1);
  fmt_append_u32(nbuf, (uint32_t)(elapsed_us / 1000ULL));
  gfx_draw_str_5x7(page, 84, 103, nbuf, C_WHITE, 1);
  gfx_draw_str_5x7(page, 166, 103, "MM:SS.CC", C_GRAY, 1);

  /* Laps panel */
  gfx_fill_rect(page, 16, 124, 288, 52, C_PANEL);
  gfx_draw_rect(page, 16, 124, 288, 52, C_BORDER);
  gfx_draw_str_5x7(page, 24, 129, "LAPS", C_CYAN, 1);
  if (lap_count == 0) {
    gfx_draw_str_5x7(page, 24, 144, "PRESS [L] TO RECORD A LAP", C_GRAY, 1);
  } else {
    uint32_t prev = 0;
    for (int i = 0; i < lap_count; i++) {
      char lstr[12];
      char sstr[12];
      int y = 139 + i * 9;
      gfx_draw_str_5x7(page, 24, y, "L", C_GRAY, 1);
      nbuf[0] = (char)('1' + i);
      nbuf[1] = ':';
      nbuf[2] = '\0';
      gfx_draw_str_5x7(page, 30, y, nbuf, C_GRAY, 1);
      format_cs(laps[i], lstr);
      gfx_draw_str_5x7(page, 48, y, lstr, C_WHITE, 1);
      format_cs(laps[i] - prev, sstr);
      gfx_draw_str_5x7(page, 120, y, "+", C_CYAN, 1);
      gfx_draw_str_5x7(page, 126, y, sstr, C_CYAN, 1);
      prev = laps[i];
    }
  }

  /* Footer controls */
  gfx_draw_str_5x7(page, 16, 184, "[SPC/S] RUN  [L] LAP  [R] RST  [Q] EXIT",
                   C_GRAY, 1);
}

int main(void) {
  uint32_t laps[MAX_LAPS];
  int lap_count = 0;
  uint32_t last_printed_sec = 0xFFFFFFFFU;
  uint32_t last_drawn_cs = 0xFFFFFFFFU;
  uint32_t last_drawn_run = 0xFFFFFFFFU;
  int last_drawn_laps = -1;
  int page = 0;
  char tbuf[12];

  bsp_puts("\n====================================================\n");
  bsp_puts(" Chronometer (CLINT 1 MHz mtime + 100 Hz MTI Test)\n");
  bsp_puts(" Controls: [Space/s] Start/Pause  [l] Lap  [r] Reset  [q] Exit\n");
  bsp_puts("====================================================\n");

#ifdef TARGET_MULTI_CYCLE
  uint64_t mmio_t = bsp_time_us();
  uint64_t csr_t = bsp_read_time_csr();
  uint32_t csr_delta = (uint32_t)((csr_t >= mmio_t) ? (csr_t - mmio_t)
                                                    : (mmio_t - csr_t));
  bsp_puts("[CHECK] mtime MMIO vs rdtime CSR delta=");
  fmt_put_u32(csr_delta);
  bsp_puts(" us\n");

  timer_irq_init();
#else
  bsp_puts("[NOTE] Running without multi_cycle CLINT/MTI hardware.\n");
#endif

  uint64_t start_us = bsp_time_us();
  render_frame(0, 0, 0, 0ULL, g_running, laps, lap_count);
  bsp_present_page(0);

  while (1) {
    char key = bsp_try_getc();
    if (key == 'q' || key == 'Q' || key == 27) {
      bsp_puts("[CHRONO] Exiting to bootloader...\n");
      break;
    } else if (key == ' ' || key == 's' || key == 'S') {
      g_running = !g_running;
      format_cs(g_chrono_cs, tbuf);
      bsp_puts(g_running ? "[CHRONO] RESUMED at " : "[CHRONO] PAUSED at ");
      bsp_puts(tbuf);
      bsp_puts("\n");
      last_drawn_run = 0xFFFFFFFFU;
    } else if (key == 'r' || key == 'R') {
      g_chrono_cs = 0;
      g_irq_ticks = 0;
      start_us = bsp_time_us();
      lap_count = 0;
      last_printed_sec = 0xFFFFFFFFU;
      last_drawn_cs = 0xFFFFFFFFU;
      bsp_puts("[CHRONO] RESET to 00:00.00\n");
    } else if (key == 'l' || key == 'L') {
      uint32_t snap = g_chrono_cs;
      if (lap_count < MAX_LAPS) {
        laps[lap_count++] = snap;
      } else {
        for (int i = 1; i < MAX_LAPS; i++)
          laps[i - 1] = laps[i];
        laps[MAX_LAPS - 1] = snap;
      }
      format_cs(snap, tbuf);
      bsp_puts("[CHRONO] LAP: ");
      bsp_puts(tbuf);
      bsp_puts(" | mti_irqs=");
      fmt_put_u32(g_irq_ticks);
      bsp_puts("\n");
      last_drawn_laps = -1;
    }

    uint32_t cur_cs = g_chrono_cs;
    uint32_t cur_run = g_running;
    uint32_t cur_irqs = g_irq_ticks;
    uint64_t now_us = bsp_time_us();
    uint64_t elapsed_us = now_us - start_us;
    uint32_t cur_sec = cur_cs / 100U;

    if (cur_sec != last_printed_sec && (cur_run || last_printed_sec == 0xFFFFFFFFU)) {
      last_printed_sec = cur_sec;
      format_cs(cur_cs, tbuf);
      bsp_puts("[CHRONO] ");
      bsp_puts(tbuf);
      bsp_puts(" | dt_us=");
      fmt_put_u32((uint32_t)elapsed_us);
      bsp_puts(" | mti_irqs=");
      fmt_put_u32(cur_irqs);
      bsp_puts(cur_run ? " | RUN\n" : " | PAUSE\n");
    }

    if (cur_cs != last_drawn_cs || cur_run != last_drawn_run ||
        lap_count != last_drawn_laps) {
      int back = 1 - page;
      render_frame(back, cur_cs, cur_irqs, elapsed_us, cur_run, laps,
                   lap_count);
      bsp_present_page(back);
      page = back;
      last_drawn_cs = cur_cs;
      last_drawn_run = cur_run;
      last_drawn_laps = lap_count;
    }
  }

  bsp_exit();
  return 0;
}
