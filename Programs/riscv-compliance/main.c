#include "bsp.h"
#include "fmt.h"
#include "gfx.h"
#include <stdint.h>

/* 16-word callee-saved register save area used by riscv_test.h */
uint32_t rvtest_saved_regs[16];

typedef enum {
	SUITE_UI = 0,
	SUITE_UM = 1,
	SUITE_MI = 2
} suite_id_t;

typedef struct {
	suite_id_t suite;
	const char *suite_name;
	const char *name;
	const char *short_name;
	uint32_t (*fn)(void);
} compliance_test_t;

#include "test_table.h"

/* RGB565 colors */
#define C_BG      ((uint16_t)0x0842)
#define C_HEADER  ((uint16_t)0x10A6)
#define C_BORDER  ((uint16_t)0x4228)
#define C_PENDING ((uint16_t)0x2104)
#define C_RUNNING ((uint16_t)0xFD20)
#define C_PASS    ((uint16_t)0x05E0)
#define C_FAIL    ((uint16_t)0xD800)
#define C_WHITE   ((uint16_t)0xFFFF)
#define C_CYAN    ((uint16_t)0x5FFF)
#define C_GRAY    ((uint16_t)0xBDF7)
#define C_BLACK   ((uint16_t)0x0000)

static inline uint32_t read_cycle32(void) {
	uint32_t c;
	__asm__ volatile("csrr %0, cycle" : "=r"(c));
	return c;
}

static void draw_tile(int x, int y, int w, int h, uint16_t bg, const char *label) {
	gfx_fill_rect(0, x, y, w, h, C_BORDER);
	gfx_fill_rect(0, x + 1, y + 1, w - 2, h - 2, bg);
	int len = 0;
	while (label[len]) len++;
	int tx = x + (w - len * 6) / 2;
	int ty = y + (h - 7) / 2;
	gfx_draw_str_5x7(0, tx, ty, label, (bg == C_PENDING) ? C_GRAY : C_WHITE, 1);
}

static void get_tile_rect(suite_id_t suite, int idx_in_suite,
                          int *x, int *y, int *w, int *h) {
	if (suite == SUITE_UI) {
		int col = idx_in_suite % 10;
		int row = idx_in_suite / 10;
		*w = 28;
		*h = 14;
		*x = 10 + col * 30;
		*y = 32 + row * 17;
	} else if (suite == SUITE_UM) {
		*w = 36;
		*h = 14;
		*x = 10 + idx_in_suite * 38;
		*y = 114;
	} else {
		*w = 28;
		*h = 14;
		*x = 10 + idx_in_suite * 30;
		*y = 144;
	}
}

static void update_status_bar(uint32_t pass_cnt, uint32_t fail_cnt,
                              uint32_t total, uint32_t cycles, int done) {
	uint16_t bar_bg = C_HEADER;
	if (done) {
		bar_bg = (fail_cnt == 0) ? C_PASS : C_FAIL;
	}
	gfx_fill_rect(0, 0, 172, SCREEN_WIDTH, 28, bar_bg);

	char line[64];
	char *p = line;
	p = fmt_append_str(p, done ? "DONE  PASS:" : "RUN   PASS:");
	p = fmt_append_u32(p, pass_cnt);
	p = fmt_append_str(p, "/");
	p = fmt_append_u32(p, total);
	p = fmt_append_str(p, "  FAIL:");
	p = fmt_append_u32(p, fail_cnt);
	p = fmt_append_str(p, "  CYC:");
	p = fmt_append_u32(p, cycles);

	gfx_draw_str_5x7(0, 10, 176, line, C_WHITE, 1);
	if (done) {
		gfx_draw_str_5x7(0, 10, 188, "PRESS Q OR ESC TO RETURN TO WOZMON", C_WHITE, 1);
	}
}

int main(void) {
	bsp_set_vsync(0);
	bsp_set_page(0);

	gfx_fill_rect(0, 0, 0, SCREEN_WIDTH, SCREEN_HEIGHT, C_BG);
	gfx_fill_rect(0, 0, 0, SCREEN_WIDTH, 18, C_HEADER);
	gfx_draw_str_5x7(0, 10, 6, "RISC-V OFFICIAL COMPLIANCE (RISCV-TESTS)", C_WHITE, 1);

	gfx_draw_str_5x7(0, 10, 22, "RV32UI BASE INTEGER", C_CYAN, 1);
	gfx_draw_str_5x7(0, 10, 104, "RV32UM MULTIPLY / DIVIDE", C_CYAN, 1);
	gfx_draw_str_5x7(0, 10, 134, "RV32MI MACHINE-MODE TRAPS & CSR", C_CYAN, 1);

	int suite_idx[3] = {0, 0, 0};
	for (int i = 0; i < COMPLIANCE_TEST_COUNT; ++i) {
		suite_id_t s = compliance_tests[i].suite;
		int x, y, w, h;
		get_tile_rect(s, suite_idx[s]++, &x, &y, &w, &h);
		draw_tile(x, y, w, h, C_PENDING, compliance_tests[i].short_name);
	}

	bsp_puts("\n====================================================\n");
	bsp_puts(" RISC-V Official Compliance Suite (riscv-tests)\n");
	bsp_puts(" Target: RV32IM_Zicsr_Zicntr (M-Mode)\n");
	bsp_puts("====================================================\n");

	uint32_t pass_cnt = 0;
	uint32_t fail_cnt = 0;
	uint32_t total_cycles = 0;
	suite_idx[0] = suite_idx[1] = suite_idx[2] = 0;

	for (int i = 0; i < COMPLIANCE_TEST_COUNT; ++i) {
		const compliance_test_t *t = &compliance_tests[i];
		int x, y, w, h;
		get_tile_rect(t->suite, suite_idx[t->suite]++, &x, &y, &w, &h);
		draw_tile(x, y, w, h, C_RUNNING, t->short_name);

		bsp_puts("  [");
		bsp_puts(t->suite_name);
		bsp_puts("] ");
		bsp_puts(t->name);
		bsp_puts(" ... ");

		uint32_t c0 = read_cycle32();
		uint32_t rc = t->fn();
		uint32_t c1 = read_cycle32();
		uint32_t dt = c1 - c0;
		total_cycles += dt;

		if (rc == 0) {
			pass_cnt++;
			draw_tile(x, y, w, h, C_PASS, t->short_name);
			bsp_puts("PASS (");
			fmt_put_u32(dt);
			bsp_puts(" cyc)\n");
		} else {
			fail_cnt++;
			draw_tile(x, y, w, h, C_FAIL, t->short_name);
			bsp_puts("FAIL (case #");
			fmt_put_u32(rc);
			bsp_puts(")\n");
		}

		update_status_bar(pass_cnt, fail_cnt, COMPLIANCE_TEST_COUNT, total_cycles, 0);
	}

	update_status_bar(pass_cnt, fail_cnt, COMPLIANCE_TEST_COUNT, total_cycles, 1);

	bsp_puts("----------------------------------------------------\n");
	bsp_puts("=== COMPLIANCE DONE: ");
	fmt_put_u32(pass_cnt);
	bsp_putc('/');
	fmt_put_u32(COMPLIANCE_TEST_COUNT);
	bsp_puts(" PASSED ===\n");
	bsp_puts("Press Q or Esc to return to Bootloader...\n");

	/* Drain any stale bytes left in UART RX FIFO (e.g., trailing CR/LF from bootloader/terminal) */
	while (bsp_key_avail()) {
		(void)bsp_getc();
	}

	/* Keep visual dashboard visible until user explicitly presses Q or Esc
	 * (ignore Enter/CR/LF so typing "10000r<Enter>" never immediately exits) */
	for (;;) {
		char c = bsp_getc();
		if (c == 27 || c == 'q' || c == 'Q') {
			break;
		}
	}
	bsp_exit();
	return 0;
}
