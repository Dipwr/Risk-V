/* ============================================================================
 * RV32IM CLOCK FREQUENCY & INSTRUCTIONS-PER-SECOND (IPS) METER
 * Measures exact CPU clock frequency (Hz / MHz) and instructions retired rate
 * (IPS / MIPS, IPC, CPI) using CLINT 1 MHz time/mtime and cycle/instret CSRs.
 * Also supports an on-demand 60-frame VGA VBlank cross-clock check (clk_vga).
 *
 * Controls (UART):
 *   [m] Toggle workload mode: BENCH (ALU+MUL mix) / POLL (CSR poll loop)
 *   [w] Cycle gate window: 10 ms / 100 ms / 1.0 s / 5.0 s
 *   [v] Run 60-frame (~1.0 s) independent VGA VBlank cross-clock measurement
 *   [r] Reset statistics (samples, min/max)
 *   [q] Exit to bootloader
 * ============================================================================
 */

#include "bsp.h"
#include "fmt.h"
#include "gfx.h"
#include <stdint.h>

#define C_BG      RGB565(1, 3, 6)
#define C_HDR     RGB565(3, 8, 16)
#define C_PANEL   RGB565(2, 5, 10)
#define C_BORDER  RGB565(8, 18, 12)
#define C_WHITE   GFX_WHITE
#define C_GRAY    RGB565(20, 42, 20)
#define C_CYAN    GFX_CYAN
#define C_GREEN   RGB565(4, 63, 10)
#define C_AMBER   RGB565(31, 46, 0)
#define C_MAGENTA RGB565(28, 18, 31)

#define BOOT_PROBE_US 10000U /* Fast 10 ms warmup sample on startup */

enum {
  MODE_BENCH = 0,
  MODE_POLL = 1,
};

static const uint32_t k_gate_windows_us[] = {10000U, 100000U, 1000000U,
                                             5000000U};
static const char *const k_gate_labels[] = {"10 MS", "100 MS", "1.0 S",
                                            "5.0 S"};
#define NUM_WINDOWS 4
#define DEFAULT_WIN_IDX 2 /* 1.0 s */

typedef struct {
  uint64_t dt_us;
  uint64_t d_cycles;
  uint64_t d_instret;
  uint64_t clk_hz;
  uint64_t ips;
  uint32_t cpi_x1000;
  uint32_t ipc_x1000;
} freq_sample_t;

typedef struct {
  uint32_t samples;
  uint64_t min_hz;
  uint64_t max_hz;
  uint64_t min_ips;
  uint64_t max_ips;
  uint64_t vga_hz;
  uint64_t vga_dt_us;
  int has_vga_ref;
} freq_stats_t;

static volatile uint32_t g_bench_sink = 0;

#ifdef TARGET_MULTI_CYCLE
/* Measure over an edge-aligned CLINT time CSR window for sub-10-cycle accuracy */
static void measure_window(uint32_t window_us, int mode, freq_sample_t *out) {
  uint32_t start_lo;
  uint64_t t0, t1, target, coarse_target;
  uint64_t c0, c1, i0, i1;
  uint32_t acc = g_bench_sink ^ 0x13579BDFU;

  /* Align start immediately after a 1 MHz time tick transition */
  __asm__ volatile("rdtime %0" : "=r"(start_lo));
  do {
    t0 = bsp_read_time_csr();
  } while ((uint32_t)t0 == start_lo);

  c0 = bsp_read_cycle();
  i0 = bsp_read_instret();

  target = t0 + (uint64_t)window_us;

  if (mode == MODE_BENCH && window_us > 200U) {
    /* Run computational workload for ~99.9%+ of window, then finish on tight
     * edge poll so start/stop timing jitter cancels out identically. */
    coarse_target = target - 100ULL;
    do {
      for (int k = 0; k < 16; k++) {
        acc = acc * 1664525U + 1013904223U;
        acc ^= (acc >> 13);
        acc += (acc << 5);
        if (acc & 1U) {
          acc ^= 0xA5A55A5AU;
        }
      }
      t1 = bsp_read_time_csr();
    } while (t1 < coarse_target);
  }

  do {
    t1 = bsp_read_time_csr();
  } while (t1 < target);

  c1 = bsp_read_cycle();
  i1 = bsp_read_instret();

  g_bench_sink = acc;

  uint64_t dt = (t1 > t0) ? (t1 - t0) : 1ULL;
  uint64_t dc = c1 - c0;
  uint64_t di = i1 - i0;

  out->dt_us = dt;
  out->d_cycles = dc;
  out->d_instret = di;
  out->clk_hz = (dc * 1000000ULL + (dt >> 1)) / dt;
  out->ips = (di * 1000000ULL + (dt >> 1)) / dt;
  out->cpi_x1000 =
      (di > 0ULL) ? (uint32_t)((dc * 1000ULL + (di >> 1)) / di) : 0U;
  out->ipc_x1000 =
      (dc > 0ULL) ? (uint32_t)((di * 1000ULL + (dc >> 1)) / dc) : 0U;
}

/* Cross-check CPU clock against the independent 60 Hz clk_vga VBlank signal.
 * VESA 1280x800@60 nominal pixel clock = 83.46 MHz / (1680 * 828) = 59.99827 Hz
 * -> 60 frames = 1,000,029 us nominal. */
static void measure_vga_vblank_ref(uint32_t frames, uint64_t *out_hz,
                                   uint64_t *out_dt_us, uint64_t *out_cycles) {
  /* Wait for a clean rising edge of vblank */
  while (bsp_vblank())
    ;
  while (!bsp_vblank())
    ;

  uint64_t t0 = bsp_read_time_csr();
  uint64_t c0 = bsp_read_cycle();

  for (uint32_t f = 0; f < frames; f++) {
    while (bsp_vblank())
      ;
    while (!bsp_vblank())
      ;
  }

  uint64_t c1 = bsp_read_cycle();
  uint64_t t1 = bsp_read_time_csr();

  uint64_t dc = c1 - c0;
  uint64_t dt = t1 - t0;
  /* Scale dc by (83,460,000 / (1680 * 828 * frames)) = dc * 59.99827 / frames */
  uint64_t hz_est = (dc * 83460000ULL) / (1391040ULL * (uint64_t)frames);

  *out_hz = hz_est;
  *out_dt_us = dt;
  *out_cycles = dc;
}
#endif

/* Number formatting helpers */
static void format_milli(uint64_t milli, char *out) {
  uint32_t whole = (uint32_t)(milli / 1000ULL);
  uint32_t frac = (uint32_t)(milli % 1000ULL);
  char *p = fmt_append_u32(out, whole);
  *p++ = '.';
  *p++ = (char)('0' + (frac / 100U));
  *p++ = (char)('0' + ((frac / 10U) % 10U));
  *p++ = (char)('0' + (frac % 10U));
  *p = '\0';
}

static void format_mega(uint64_t hz_or_ips, char *out) {
  /* Convert Hz -> MHz or IPS -> MIPS rounded to 3 decimals */
  uint64_t milli = (hz_or_ips + 500ULL) / 1000ULL;
  format_milli(milli, out);
}

static void render_frame(int page, const freq_sample_t *s,
                         const freq_stats_t *st, int mode, int win_idx) {
  char buf[32];

  gfx_fill_rect(page, 0, 0, SCREEN_WIDTH, SCREEN_HEIGHT, C_BG);

  /* Header */
  gfx_fill_rect(page, 0, 0, SCREEN_WIDTH, 18, C_HDR);
  gfx_draw_str_5x7(page, 8, 5, "RV32IM CLOCK + IPS FREQUENCY METER", C_WHITE,
                   1);

  /* Panel 1: CPU Clock Frequency */
  gfx_fill_rect(page, 10, 22, 300, 48, C_PANEL);
  gfx_draw_rect(page, 10, 22, 300, 48, C_CYAN);
  gfx_draw_str_5x7(page, 18, 27, "CPU CLOCK FREQUENCY (MCYCLE / TIME)", C_CYAN,
                   1);

  format_mega(s->clk_hz, buf);
  gfx_draw_str_5x7(page, 18, 38, buf, C_GREEN, 2);
  gfx_draw_str_5x7(page, 134, 44, "MHZ", C_GRAY, 1);

  fmt_append_u64_commas(buf, s->clk_hz);
  gfx_draw_str_5x7(page, 174, 44, buf, C_WHITE, 1);
  gfx_draw_str_5x7(page, 274, 44, "HZ", C_GRAY, 1);

  /* Panel 2: Instructions Retired Frequency */
  gfx_fill_rect(page, 10, 75, 300, 48, C_PANEL);
  gfx_draw_rect(page, 10, 75, 300, 48, C_AMBER);
  gfx_draw_str_5x7(page, 18, 80, "INSTRUCTIONS RETIRED (INSTRET / TIME)",
                   C_AMBER, 1);

  format_mega(s->ips, buf);
  gfx_draw_str_5x7(page, 18, 91, buf, C_AMBER, 2);
  gfx_draw_str_5x7(page, 134, 97, "MIPS", C_GRAY, 1);

  fmt_append_u64_commas(buf, s->ips);
  gfx_draw_str_5x7(page, 174, 97, buf, C_WHITE, 1);
  gfx_draw_str_5x7(page, 274, 97, "IPS", C_GRAY, 1);

  /* Panel 3: IPC, CPI, Gate, Mode, Min/Max */
  gfx_fill_rect(page, 10, 128, 300, 52, C_PANEL);
  gfx_draw_rect(page, 10, 128, 300, 52, C_BORDER);

  gfx_draw_str_5x7(page, 18, 134, "IPC:", C_GRAY, 1);
  format_milli(s->ipc_x1000, buf);
  gfx_draw_str_5x7(page, 46, 134, buf, C_CYAN, 1);

  gfx_draw_str_5x7(page, 94, 134, "CPI:", C_GRAY, 1);
  format_milli(s->cpi_x1000, buf);
  gfx_draw_str_5x7(page, 122, 134, buf, C_WHITE, 1);

  gfx_draw_str_5x7(page, 170, 134, "MODE:", C_GRAY, 1);
  gfx_draw_str_5x7(page, 204, 134, (mode == MODE_BENCH) ? "BENCH" : "POLL",
                   C_GREEN, 1);

  gfx_draw_str_5x7(page, 250, 134, "WIN:", C_GRAY, 1);
  gfx_draw_str_5x7(page, 274, 134, k_gate_labels[win_idx], C_WHITE, 1);

  gfx_draw_str_5x7(page, 18, 146, "CLK MIN/MAX:", C_GRAY, 1);
  format_mega(st->min_hz, buf);
  gfx_draw_str_5x7(page, 96, 146, buf, C_WHITE, 1);
  gfx_draw_str_5x7(page, 152, 146, "/", C_GRAY, 1);
  format_mega(st->max_hz, buf);
  gfx_draw_str_5x7(page, 162, 146, buf, C_WHITE, 1);
  gfx_draw_str_5x7(page, 220, 146, "N=", C_GRAY, 1);
  fmt_append_u32(buf, st->samples);
  gfx_draw_str_5x7(page, 234, 146, buf, C_CYAN, 1);

  if (st->has_vga_ref) {
    gfx_draw_str_5x7(page, 18, 160, "VGA-REF(60F):", C_MAGENTA, 1);
    fmt_append_u64_commas(buf, st->vga_hz);
    gfx_draw_str_5x7(page, 102, 160, buf, C_WHITE, 1);
    gfx_draw_str_5x7(page, 204, 160, "HZ", C_GRAY, 1);
  } else {
    gfx_draw_str_5x7(page, 18, 160, "GATE US:", C_GRAY, 1);
    fmt_append_u64_commas(buf, s->dt_us);
    gfx_draw_str_5x7(page, 72, 160, buf, C_WHITE, 1);
    gfx_draw_str_5x7(page, 154, 160, "CYC:", C_GRAY, 1);
    fmt_append_u64_commas(buf, s->d_cycles);
    gfx_draw_str_5x7(page, 182, 160, buf, C_WHITE, 1);
  }

  /* Footer */
  gfx_draw_str_5x7(page, 8, 186,
                   "[M] MODE [W] GATE [V] VGA-REF [R] RST [Q] EXIT", C_GRAY,
                   1);
}

static void print_sample_uart(uint32_t seq, const freq_sample_t *s, int mode,
                              int is_probe) {
  char buf[32];

  bsp_puts(is_probe ? "[PROBE] #" : "[FREQ]  #");
  fmt_append_u32(buf, seq);
  bsp_puts(buf);
  bsp_puts((mode == MODE_BENCH) ? " [BENCH] dt=" : " [POLL]  dt=");
  fmt_append_u64(buf, s->dt_us);
  bsp_puts(buf);
  bsp_puts(" us | CLK=");
  fmt_append_u64_commas(buf, s->clk_hz);
  bsp_puts(buf);
  bsp_puts(" Hz (");
  format_mega(s->clk_hz, buf);
  bsp_puts(buf);
  bsp_puts(" MHz) | RET=");
  fmt_append_u64_commas(buf, s->ips);
  bsp_puts(buf);
  bsp_puts(" IPS (");
  format_mega(s->ips, buf);
  bsp_puts(buf);
  bsp_puts(" MIPS) | IPC=");
  format_milli(s->ipc_x1000, buf);
  bsp_puts(buf);
  bsp_puts(" | CPI=");
  format_milli(s->cpi_x1000, buf);
  bsp_puts(buf);
  bsp_puts("\n");
}

static void update_stats(freq_stats_t *st, const freq_sample_t *s) {
  st->samples++;
  if (st->samples == 1U) {
    st->min_hz = s->clk_hz;
    st->max_hz = s->clk_hz;
    st->min_ips = s->ips;
    st->max_ips = s->ips;
  } else {
    if (s->clk_hz < st->min_hz)
      st->min_hz = s->clk_hz;
    if (s->clk_hz > st->max_hz)
      st->max_hz = s->clk_hz;
    if (s->ips < st->min_ips)
      st->min_ips = s->ips;
    if (s->ips > st->max_ips)
      st->max_ips = s->ips;
  }
}

int main(void) {
  bsp_puts("\n====================================================\n");
  bsp_puts(" RV32IM Clock Frequency & Instruction Rate Meter\n");
  bsp_puts(" Controls: [m] Mode  [w] Window  [v] VGA-Ref  [r] Reset  [q] Exit\n");
  bsp_puts("====================================================\n");

#ifndef TARGET_MULTI_CYCLE
  bsp_puts("[ERROR] CLINT timer and cycle/instret CSRs require multi_cycle.\n");
  bsp_exit();
  return 0;
#else
  int mode = MODE_BENCH;
  int win_idx = DEFAULT_WIN_IDX;
  int page = 0;
  freq_sample_t sample;
  freq_stats_t stats = {0};

  /* Verify MMIO mtime vs rdtime CSR coherence */
  uint64_t mmio_t = bsp_time_us();
  uint64_t csr_t = bsp_read_time_csr();
  uint64_t delta = (csr_t >= mmio_t) ? (csr_t - mmio_t) : (mmio_t - csr_t);
  char dbuf[24];
  bsp_puts("[CHECK] mtime MMIO vs rdtime CSR delta=");
  fmt_append_u64(dbuf, delta);
  bsp_puts(dbuf);
  bsp_puts(" us\n");

  /* Quick 10 ms startup probe so both simulators and humans see immediate data */
  measure_window(BOOT_PROBE_US, MODE_POLL, &sample);
  print_sample_uart(0U, &sample, MODE_POLL, 1);
  stats.min_hz = sample.clk_hz;
  stats.max_hz = sample.clk_hz;
  stats.min_ips = sample.ips;
  stats.max_ips = sample.ips;
  render_frame(page, &sample, &stats, MODE_POLL, 0);
  bsp_present_page(page);

  while (1) {
    char key;
    while ((key = bsp_try_getc()) != 0) {
      if (key == 'q' || key == 'Q' || key == 27) {
        bsp_puts("[FREQ] Exiting to bootloader...\n");
        bsp_exit();
      } else if (key == 'm' || key == 'M') {
        mode = (mode == MODE_BENCH) ? MODE_POLL : MODE_BENCH;
        bsp_puts(mode == MODE_BENCH ? "[CTRL] Mode = BENCH (ALU+MUL mix)\n"
                                    : "[CTRL] Mode = POLL (tight CSR poll)\n");
      } else if (key == 'w' || key == 'W') {
        win_idx = (win_idx + 1) % NUM_WINDOWS;
        bsp_puts("[CTRL] Gate window = ");
        bsp_puts(k_gate_labels[win_idx]);
        bsp_puts("\n");
      } else if (key == 'r' || key == 'R') {
        stats.samples = 0;
        stats.has_vga_ref = 0;
        bsp_puts("[CTRL] Statistics reset.\n");
      } else if (key == 'v' || key == 'V') {
        uint64_t vga_hz, vga_dt, vga_cyc;
        char b1[32], b2[32], b3[32];
        bsp_puts("[VGA-REF] Measuring 60 VBlank frames (clk_vga=83.46 MHz)...\n");
        measure_vga_vblank_ref(60U, &vga_hz, &vga_dt, &vga_cyc);
        stats.vga_hz = vga_hz;
        stats.vga_dt_us = vga_dt;
        stats.has_vga_ref = 1;
        fmt_append_u64_commas(b1, vga_cyc);
        fmt_append_u64(b2, vga_dt);
        fmt_append_u64_commas(b3, vga_hz);
        bsp_puts("[VGA-REF] 60 frames: cycles=");
        bsp_puts(b1);
        bsp_puts(" | clint_dt=");
        bsp_puts(b2);
        bsp_puts(" us | est_clk=");
        bsp_puts(b3);
        bsp_puts(" Hz (");
        format_mega(vga_hz, b1);
        bsp_puts(b1);
        bsp_puts(" MHz)\n");
      }
    }

    measure_window(k_gate_windows_us[win_idx], mode, &sample);
    update_stats(&stats, &sample);
    print_sample_uart(stats.samples, &sample, mode, 0);

    int back = 1 - page;
    render_frame(back, &sample, &stats, mode, win_idx);
    bsp_present_page(back);
    page = back;
  }
#endif
}
