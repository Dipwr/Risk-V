#include "bsp.h"
#include "gfx.h"

#include "FreeRTOS.h"
#include "queue.h"
#include "task.h"

#include <stdint.h>
#include <stdio.h>

extern void freertos_risc_v_trap_handler(void);

void freertos_unhandled_irq(void) {
	bsp_puts("[RTOS] Unexpected interrupt/exception!\n");
	bsp_exit();
}

typedef struct {
	uint64_t cycles;
	uint64_t instret;
	uint32_t anim_frames;
	uint32_t ticks;
} telemetry_msg_t;

static QueueHandle_t g_telemetry_q = NULL;
static volatile uint32_t g_anim_frames = 0;
static volatile uint32_t g_msg_rx_count = 0;

static void vAnimTask(void *pvParameters) {
	(void)pvParameters;
	int bx[4] = {20, 90, 170, 240};
	int vx[4] = {2, -3, 3, -2};
	int prev_bx[2][4] = {{-1, -1, -1, -1}, {-1, -1, -1, -1}};
	const uint16_t colors[4] = {0xF800, 0x07E0, 0x001F, 0xFFE0};
	int active_page = 0;

	for (;;) {
		int back_page = active_page ^ 1;

		for (int i = 0; i < 4; ++i) {
			int y = 96 + i * 24;
			if (prev_bx[back_page][i] >= 0) {
				gfx_fill_rect(back_page, prev_bx[back_page][i], y, 36, 16, 0x0842);
			}
		}

		for (int i = 0; i < 4; ++i) {
			int y = 96 + i * 24;
			gfx_fill_rect(back_page, bx[i], y, 36, 16, colors[i]);
			prev_bx[back_page][i] = bx[i];
			bx[i] += vx[i];
			if (bx[i] <= 12) {
				bx[i] = 12;
				vx[i] = -vx[i];
			} else if (bx[i] >= 272) {
				bx[i] = 272;
				vx[i] = -vx[i];
			}
		}

		g_anim_frames++;
		bsp_set_page(back_page);
		while (bsp_active_page() != back_page) {
			taskYIELD();
		}
		active_page = back_page;
	}
}

static void vTelemetryTask(void *pvParameters) {
	(void)pvParameters;
	for (;;) {
		telemetry_msg_t msg;
		msg.cycles = bsp_read_cycle();
		msg.instret = bsp_read_instret();
		msg.anim_frames = g_anim_frames;
		msg.ticks = (uint32_t)xTaskGetTickCount();

		(void)xQueueSend(g_telemetry_q, &msg, 0);
		vTaskDelay(pdMS_TO_TICKS(50));
	}
}

static void vConsoleTask(void *pvParameters) {
	(void)pvParameters;
	telemetry_msg_t msg;
	char line[64];
	uint32_t last_vga_frame = 0xFFFFFFFFU;
	uint32_t last_uart_frame = 0xFFFFFFFFU;

	for (;;) {
		if (xQueueReceive(g_telemetry_q, &msg, pdMS_TO_TICKS(20)) == pdPASS) {
			g_msg_rx_count++;
			if (msg.anim_frames != last_vga_frame) {
				last_vga_frame = msg.anim_frames;
				snprintf(line, sizeof(line),
				         "FRAMES:%-6lu TICKS:%-7lu Q_RX:%-6lu",
				         (unsigned long)msg.anim_frames,
				         (unsigned long)msg.ticks,
				         (unsigned long)g_msg_rx_count);
				gfx_draw_str_5x7_bg(0, 12, 32, line, 0xFFFF, 0x0842);
				gfx_draw_str_5x7_bg(1, 12, 32, line, 0xFFFF, 0x0842);

				snprintf(line, sizeof(line),
				         "CYC:%-10lu INST:%-10lu",
				         (unsigned long)(msg.cycles & 0xFFFFFFFFULL),
				         (unsigned long)(msg.instret & 0xFFFFFFFFULL));
				gfx_draw_str_5x7_bg(0, 12, 46, line, 0x5FFF, 0x0842);
				gfx_draw_str_5x7_bg(1, 12, 46, line, 0x5FFF, 0x0842);
			}

			if (msg.anim_frames != last_uart_frame &&
			    (msg.anim_frames == 1U || (msg.anim_frames % 5U) == 0U)) {
				last_uart_frame = msg.anim_frames;
				printf("[RTOS] frame=%lu ticks=%lu q_rx=%lu cyc=%lu inst=%lu\n",
				       (unsigned long)msg.anim_frames,
				       (unsigned long)msg.ticks,
				       (unsigned long)g_msg_rx_count,
				       (unsigned long)(msg.cycles & 0xFFFFFFFFULL),
				       (unsigned long)(msg.instret & 0xFFFFFFFFULL));
			}
		}

		char ch = bsp_try_getc();
		if (ch == 'q' || ch == 'Q' || ch == 27) {
			printf("[RTOS] Exiting to bootloader...\n");
			bsp_exit();
		}
	}
}

int main(void) {
	bsp_set_vsync(1);
	bsp_present_page(0);

	for (int p = 0; p < 2; ++p) {
		gfx_fill_rect(p, 0, 0, SCREEN_WIDTH, SCREEN_HEIGHT, 0x0842);
		gfx_fill_rect(p, 0, 0, SCREEN_WIDTH, 20, 0x10A6);
		gfx_draw_str_5x7_bg(p, 12, 6, "FREERTOS V11.1.0 PREEMPTIVE (CLINT MTI)", 0xFFFF, 0x10A6);
		gfx_draw_str_5x7_bg(p, 12, 62, "PRESS Q OR ESC TO EXIT TO BOOTLOADER", 0xFFE0, 0x0842);
		gfx_fill_rect(p, 8, 86, 304, 110, 0x4228);
		gfx_fill_rect(p, 10, 88, 300, 106, 0x0842);
	}

	printf("\n====================================================\n");
	printf(" FreeRTOS Kernel V11.1.0 Preemptive Demo (RV32IM)\n");
	printf(" Press 'q' or ESC to return to bootloader\n");
	printf("====================================================\n");

	/* Install FreeRTOS trap handler into mtvec for ECALL/MRET yields */
	__asm__ volatile("csrw mtvec, %0" :: "r"(freertos_risc_v_trap_handler));

	g_telemetry_q = xQueueCreate(8, sizeof(telemetry_msg_t));
	configASSERT(g_telemetry_q != NULL);

	BaseType_t r1 = xTaskCreate(vAnimTask, "anim", 384, NULL, tskIDLE_PRIORITY + 1, NULL);
	BaseType_t r2 = xTaskCreate(vTelemetryTask, "telem", 384, NULL, tskIDLE_PRIORITY + 1, NULL);
	BaseType_t r3 = xTaskCreate(vConsoleTask, "console", 512, NULL, tskIDLE_PRIORITY + 1, NULL);
	configASSERT(r1 == pdPASS && r2 == pdPASS && r3 == pdPASS);

	vTaskStartScheduler();

	for (;;) {
	}
}
