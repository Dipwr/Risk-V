#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "bsp.h"
#include "gfx.h"
#include "story_data.h"

/* ============================================================================
 * 53x25 VGA Text Console (Row 0 = Z-Machine Status Bar, Rows 1..24 = Log)
 * ============================================================================ */
#define TERM_COLS      53
#define TERM_TOTAL_ROW 25
#define TERM_LOG_ROWS  24
#define VGA_PAGE       0

#define C_TERM_BG      RGB565(1, 3, 2)
#define C_TERM_FG      RGB565(10, 62, 22)
#define C_STAT_BG      RGB565(4, 24, 28)
#define C_STAT_FG      RGB565(31, 63, 31)

static char g_vga_buf[TERM_LOG_ROWS][TERM_COLS];
static int g_cur_col = 0;
static int g_cur_row = 0;
static char g_status_bar[TERM_COLS + 1];
static uint8_t g_status_hl[TERM_COLS + 1];

static void vga_draw_status_bar(void) {
	for (int c = 0; c < TERM_COLS; c++) {
		char ch = g_status_bar[c];
		if (ch < 32 || ch > 126) {
			ch = ' ';
		}
		gfx_draw_cell_6x8(VGA_PAGE, c * 6, 0, ch, C_STAT_FG, C_STAT_BG);
	}
}

static void vga_redraw_log(void) {
	for (int r = 0; r < TERM_LOG_ROWS; r++) {
		int py = (r + 1) * 8;
		for (int c = 0; c < TERM_COLS; c++) {
			gfx_draw_cell_6x8(VGA_PAGE, c * 6, py, g_vga_buf[r][c], C_TERM_FG, C_TERM_BG);
		}
	}
}

static void vga_scroll_up(void) {
	memmove(&g_vga_buf[0][0], &g_vga_buf[1][0], (size_t)((TERM_LOG_ROWS - 1) * TERM_COLS));
	memset(&g_vga_buf[TERM_LOG_ROWS - 1][0], ' ', TERM_COLS);
	g_cur_row = TERM_LOG_ROWS - 1;
	vga_redraw_log();
}

static void vga_newline(void) {
	g_cur_col = 0;
	if (g_cur_row + 1 < TERM_LOG_ROWS) {
		g_cur_row++;
	} else {
		vga_scroll_up();
	}
}

void term_putc(char c) {
	if (c == '\r') {
		return;
	}
	if (c == '\n') {
		vga_newline();
		return;
	}
	if (c == '\b') {
		if (g_cur_col > 0) {
			g_cur_col--;
			g_vga_buf[g_cur_row][g_cur_col] = ' ';
			gfx_draw_cell_6x8(VGA_PAGE, g_cur_col * 6, (g_cur_row + 1) * 8, ' ', C_TERM_FG, C_TERM_BG);
		}
		return;
	}
	if ((unsigned char)c < 32 || (unsigned char)c > 126) {
		return;
	}
	if (g_cur_col >= TERM_COLS) {
		vga_newline();
	}
	g_vga_buf[g_cur_row][g_cur_col] = c;
	gfx_draw_cell_6x8(VGA_PAGE, g_cur_col * 6, (g_cur_row + 1) * 8, c, C_TERM_FG, C_TERM_BG);
	g_cur_col++;
}

static void vga_console_init(void) {
	bsp_set_vsync(0);
	bsp_set_page(VGA_PAGE);
	gfx_clear(VGA_PAGE, C_TERM_BG);
	memset(g_vga_buf, ' ', sizeof(g_vga_buf));
	memset(g_status_bar, ' ', TERM_COLS);
	g_status_bar[TERM_COLS] = '\0';
	memset(g_status_hl, 0, sizeof(g_status_hl));
	snprintf(g_status_bar, sizeof(g_status_bar), " MojoZork - %-39s", STORY_NAME);
	vga_draw_status_bar();
}

/* ============================================================================
 * Bare-Metal Virtual File, Memory, RNG, and UART Line-Input Shims
 * ============================================================================ */
#define MZ_SAVE_CAP 16384U

static uint8_t g_save_buf[MZ_SAVE_CAP];
static size_t g_save_len = 0;
static int g_has_save = 0;
static int g_story_booted = 0;

typedef struct {
	int kind; /* 1 = story, 2 = save */
	size_t pos;
	int writable;
} mz_FILE;

static mz_FILE g_vfiles[2];

static mz_FILE *mz_fopen(const char *path, const char *mode) {
	if (!path || !mode) {
		return NULL;
	}
	if (strcmp(path, STORY_NAME) == 0 && mode[0] == 'r') {
		if (g_story_booted) {
			/* Restore initial dynamic memory on Z-machine restart */
			memcpy(g_story_buf, g_story_dyn_init, STORY_DYN_LEN);
		}
		g_vfiles[0].kind = 1;
		g_vfiles[0].pos = 0;
		g_vfiles[0].writable = 0;
		return &g_vfiles[0];
	}
	if (strcmp(path, "save.dat") == 0) {
		if (mode[0] == 'w') {
			g_save_len = 0;
			g_has_save = 0;
			g_vfiles[1].kind = 2;
			g_vfiles[1].pos = 0;
			g_vfiles[1].writable = 1;
			return &g_vfiles[1];
		}
		if (mode[0] == 'r' && g_has_save) {
			g_vfiles[1].kind = 2;
			g_vfiles[1].pos = 0;
			g_vfiles[1].writable = 0;
			return &g_vfiles[1];
		}
	}
	return NULL;
}

static int mz_fclose(mz_FILE *fp) {
	if (!fp) {
		return -1;
	}
	if (fp->kind == 2 && fp->writable) {
		g_has_save = (g_save_len > 0);
	}
	fp->kind = 0;
	return 0;
}

static size_t mz_fread(void *ptr, size_t size, size_t nmemb, mz_FILE *fp) {
	if (!fp || size == 0 || nmemb == 0) {
		return 0;
	}
	size_t total = size * nmemb;
	const uint8_t *src = (fp->kind == 1) ? g_story_buf : g_save_buf;
	size_t avail = (fp->kind == 1) ? STORY_LEN : g_save_len;
	if (fp->pos >= avail) {
		return 0;
	}
	if (total > avail - fp->pos) {
		total = avail - fp->pos;
	}
	size_t items = total / size;
	size_t bytes = items * size;
	if (bytes > 0 && ptr != (const void *)(src + fp->pos)) {
		memcpy(ptr, src + fp->pos, bytes);
	}
	fp->pos += bytes;
	return items;
}

static size_t mz_fwrite(const void *ptr, size_t size, size_t nmemb, mz_FILE *fp) {
	if (!fp || !fp->writable || fp->kind != 2 || size == 0 || nmemb == 0) {
		return 0;
	}
	size_t total = size * nmemb;
	if (fp->pos + total > MZ_SAVE_CAP) {
		return 0;
	}
	memcpy(g_save_buf + fp->pos, ptr, total);
	fp->pos += total;
	if (fp->pos > g_save_len) {
		g_save_len = fp->pos;
	}
	return nmemb;
}

static int mz_fseek(mz_FILE *fp, long offset, int whence) {
	if (!fp) {
		return -1;
	}
	size_t len = (fp->kind == 1) ? STORY_LEN : g_save_len;
	long base = 0;
	if (whence == SEEK_CUR) {
		base = (long)fp->pos;
	} else if (whence == SEEK_END) {
		base = (long)len;
	} else if (whence != SEEK_SET) {
		return -1;
	}
	long target = base + offset;
	if (target < 0 || (size_t)target > len) {
		return -1;
	}
	fp->pos = (size_t)target;
	return 0;
}

static long mz_ftell(mz_FILE *fp) {
	return fp ? (long)fp->pos : -1L;
}

static void mz_rewind(mz_FILE *fp) {
	if (fp) {
		fp->pos = 0;
	}
}

static void *mz_malloc(size_t sz) {
	if (sz == STORY_LEN) {
		return g_story_buf;
	}
	return malloc(sz);
}

static void mz_free(void *ptr) {
	if (ptr == g_story_buf || ptr == NULL) {
		return;
	}
	free(ptr);
}

static char *mz_strdup(const char *s) {
	if (!s) {
		return NULL;
	}
	size_t len = strlen(s) + 1;
	char *copy = (char *)malloc(len);
	if (copy) {
		memcpy(copy, s, len);
	}
	return copy;
}

static time_t mz_time(time_t *tloc) {
	time_t val = (time_t)(bsp_time_us() ^ bsp_read_cycle());
	if (tloc) {
		*tloc = val;
	}
	return val;
}

static char *mz_fgets(char *buf, int size, void *stream) {
	(void)stream;
	if (!buf || size <= 1) {
		return NULL;
	}

	/* Refresh VGA status bar right before blocking for user input */
	vga_draw_status_bar();

	int idx = 0;
	int esc_state = 0;
	for (;;) {
		char c = bsp_getc();
		if (esc_state == 1) {
			esc_state = (c == '[') ? 2 : 0;
			continue;
		}
		if (esc_state == 2) {
			if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '~') {
				esc_state = 0;
			}
			continue;
		}
		if ((unsigned char)c == 0x1B) {
			esc_state = 1;
			continue;
		}
		if (c == '\r' || c == '\n') {
			bsp_putc('\n');
			term_putc('\n');
			if (idx < size - 1) {
				buf[idx++] = '\n';
			}
			buf[idx] = '\0';
			return buf;
		}
		if (c == '\b' || (unsigned char)c == 0x7F) {
			if (idx > 0) {
				idx--;
				bsp_putc('\b');
				bsp_putc(' ');
				bsp_putc('\b');
				term_putc('\b');
			}
			continue;
		}
		if ((unsigned char)c >= 32 && (unsigned char)c <= 126) {
			if (idx < size - 2) {
				buf[idx++] = c;
				bsp_putc(c);
				term_putc(c);
			}
		}
	}
}

/* Redirect mojozork.c OS/stdio calls to bare-metal shims */
#define MOJOZORK_LIBRETRO 1
#define FILE              mz_FILE
#define fopen             mz_fopen
#define fclose            mz_fclose
#define fread             mz_fread
#define fwrite            mz_fwrite
#define fseek             mz_fseek
#define ftell             mz_ftell
#define rewind            mz_rewind
#define fgets             mz_fgets
#define malloc            mz_malloc
#define free              mz_free
#define strdup            mz_strdup
#define time              mz_time

#include "mojozork.c"

#undef FILE
#undef fopen
#undef fclose
#undef fread
#undef fwrite
#undef fseek
#undef ftell
#undef rewind
#undef fgets
#undef malloc
#undef free
#undef strdup
#undef time

static void mz_die(const char *fmt, ...) __attribute__((noreturn));
static void mz_die(const char *fmt, ...) {
	va_list ap;
	printf("\nERROR: ");
	va_start(ap, fmt);
	vprintf(fmt, ap);
	va_end(ap);
	printf(" (pc=%X, %u insns)\n", (unsigned int)GState->logical_pc,
	       (unsigned int)GState->instructions_run);
	bsp_exit();
}

static void mz_writestr(const char *str, const uintptr slen) {
	for (uintptr i = 0; i < slen; i++) {
		char c = str[i];
		bsp_putc(c);
		term_putc(c);
	}
}

extern void mz_trap_entry(void);

void mz_trap_handler(uint32_t *regs) {
	uint32_t mcause, mepc, mtval;
	__asm__ volatile("csrr %0, mcause" : "=r"(mcause));
	__asm__ volatile("csrr %0, mepc" : "=r"(mepc));
	__asm__ volatile("csrr %0, mtval" : "=r"(mtval));

	if (mcause == 4U) {
		/* Emulate misaligned LH / LHU / LW */
		uint32_t insn = *(const uint32_t *)mepc;
		uint32_t funct3 = (insn >> 12) & 7U;
		uint32_t rd = (insn >> 7) & 31U;
		const volatile uint8_t *p = (const volatile uint8_t *)mtval;
		uint32_t val = 0;

		if (funct3 == 1U) {
			uint16_t raw = (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
			val = (uint32_t)(int32_t)(int16_t)raw;
		} else if (funct3 == 5U) {
			val = (uint32_t)p[0] | ((uint32_t)p[1] << 8);
		} else if (funct3 == 2U) {
			val = (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
			      ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
		} else {
			printf("\n[TRAP] Unknown load mcause=%u mepc=0x%08X mtval=0x%08X\n",
			       (unsigned int)mcause, (unsigned int)mepc, (unsigned int)mtval);
			bsp_exit();
		}
		if (rd != 0U) {
			regs[rd] = val;
		}
		mepc += 4U;
		__asm__ volatile("csrw mepc, %0" :: "r"(mepc));
		return;
	}

	if (mcause == 6U) {
		/* Emulate misaligned SH / SW */
		uint32_t insn = *(const uint32_t *)mepc;
		uint32_t funct3 = (insn >> 12) & 7U;
		uint32_t rs2 = (insn >> 20) & 31U;
		uint32_t val = regs[rs2];
		volatile uint8_t *p = (volatile uint8_t *)mtval;

		if (funct3 == 1U) {
			p[0] = (uint8_t)(val & 0xFFU);
			p[1] = (uint8_t)((val >> 8) & 0xFFU);
		} else if (funct3 == 2U) {
			p[0] = (uint8_t)(val & 0xFFU);
			p[1] = (uint8_t)((val >> 8) & 0xFFU);
			p[2] = (uint8_t)((val >> 16) & 0xFFU);
			p[3] = (uint8_t)((val >> 24) & 0xFFU);
		} else {
			printf("\n[TRAP] Unknown store mcause=%u mepc=0x%08X mtval=0x%08X\n",
			       (unsigned int)mcause, (unsigned int)mepc, (unsigned int)mtval);
			bsp_exit();
		}
		mepc += 4U;
		__asm__ volatile("csrw mepc, %0" :: "r"(mepc));
		return;
	}

	printf("\n[TRAP] mcause=0x%08X mepc=0x%08X mtval=0x%08X\n",
	       (unsigned int)mcause, (unsigned int)mepc, (unsigned int)mtval);
	bsp_exit();
}

int main(void) {
	static ZMachineState zmachine_state;

	__asm__ volatile("csrw mtvec, %0" :: "r"(&mz_trap_entry));

	vga_console_init();

	printf("\n============================================\n");
	printf(" MojoZork on Risk-V (RV32IM) - %s\n", STORY_NAME);
	printf(" Commands: look, n/s/e/w, save, restore, quit\n");
	printf("============================================\n\n");

	GState = &zmachine_state;
	memset(GState, 0, sizeof(*GState));
	GState->die = mz_die;
	GState->writestr = mz_writestr;

	GState->status_bar = g_status_bar;
	GState->status_bar_char_highlight = g_status_hl;
	GState->status_bar_len = TERM_COLS + 1;
	GState->status_bar_enabled = 1;

	random_seed = (int)mz_time(NULL);
	loadStory(STORY_NAME);
	g_story_booted = 1;

	/* Tell Z-machine v3 that a status bar is available (clear bit 4 of flags1) */
	GState->story[1] &= (uint8_t)~(1U << 4);
	GState->header.flags1 = GState->story[1];

	while (!GState->quit) {
		if (GState->instructions_run == 0) {
			GState->story[1] &= (uint8_t)~(1U << 4);
		}
		runInstruction();
	}

	vga_draw_status_bar();
	printf("\n[MojoZork exited after %u Z-instructions]\n",
	       (unsigned int)GState->instructions_run);
	bsp_exit();
	return 0;
}
