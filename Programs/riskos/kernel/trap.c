#include "kernel.h"

#define UART_DATA ((volatile uint32_t *)0x20000000)
#define UART_STAT ((volatile uint32_t *)0x20000004)
#define UART_RX_READY (1U << 0)

#define RX_RING_SIZE 256U

static volatile uint8_t s_rx_ring[RX_RING_SIZE];
static volatile uint32_t s_rx_head = 0;
static volatile uint32_t s_rx_tail = 0;

volatile uint32_t g_in_user_mode = 0;
volatile uint32_t g_ticks_10ms = 0;
volatile uint32_t g_statusbar_dirty = 0;
volatile uint32_t g_vga_owned_by_user = 0;

void uart_rx_push(uint8_t b) {
  uint32_t next = (s_rx_head + 1U) & (RX_RING_SIZE - 1U);
  if (next != s_rx_tail) {
    s_rx_ring[s_rx_head] = b;
    s_rx_head = next;
  }
}

int uart_rx_pop(uint8_t *out) {
  uint32_t mie_prev;
  __asm__ volatile("csrrci %0, mstatus, 8" : "=r"(mie_prev) :: "memory");
  int ok = 0;
  if (s_rx_tail != s_rx_head) {
    *out = s_rx_ring[s_rx_tail];
    s_rx_tail = (s_rx_tail + 1U) & (RX_RING_SIZE - 1U);
    ok = 1;
  }
  if (mie_prev & 8U) {
    __asm__ volatile("csrsi mstatus, 8" ::: "memory");
  }
  return ok;
}

void uart_rx_clear(void) {
  uint32_t mie_prev;
  __asm__ volatile("csrrci %0, mstatus, 8" : "=r"(mie_prev) :: "memory");
  s_rx_head = 0;
  s_rx_tail = 0;
  if (mie_prev & 8U) {
    __asm__ volatile("csrsi mstatus, 8" ::: "memory");
  }
}

static const char *cause_name(uint32_t cause) {
  switch (cause) {
    case 0:  return "Instruction Address Misaligned";
    case 2:  return "Illegal Instruction";
    case 3:  return "Breakpoint (EBREAK)";
    case 4:  return "Load Address Misaligned";
    case 6:  return "Store Address Misaligned";
    case 11: return "Environment Call";
    default: return "Unknown Exception";
  }
}

static int32_t handle_syscall(TrapFrame *tf) {
  uint32_t num = tf->regs[17]; /* a7 */
  uint32_t a0  = tf->regs[10];
  uint32_t a1  = tf->regs[11];
  uint32_t a2  = tf->regs[12];

  switch (num) {
    case SYS_EXIT:
      if (g_vga_owned_by_user) console_vga_release();
      ramfs_close_user_fds();
      user_abort_to_kernel((int)a0);
      return 0;

    case SYS_WRITE: {
      int fd = (int)a0;
      const char *buf = (const char *)a1;
      uint32_t len = a2;
      if (fd == 1 || fd == 2) {
        if (fd == 1 && g_stdout_fd >= 3) {
          return ramfs_write(g_stdout_fd, buf, len);
        }
        for (uint32_t i = 0; i < len; i++) console_putc(buf[i]);
        return (int32_t)len;
      }
      return ramfs_write(fd, buf, len);
    }

    case SYS_READ: {
      int fd = (int)a0;
      char *buf = (char *)a1;
      uint32_t len = a2;
      if (fd == 0) {
        if (len == 0) return 0;
        int k = console_read_key();
        buf[0] = (char)k;
        return 1;
      }
      return ramfs_read(fd, buf, len);
    }

    case SYS_OPEN:
      return ramfs_open((const char *)a0, (int)a1);

    case SYS_CLOSE:
      return ramfs_close((int)a0);

    case SYS_STAT:
      return ramfs_stat((const char *)a0, (struct rk_stat *)a1);

    case SYS_READDIR:
      return ramfs_readdir((int)a0, (struct rk_dirent *)a1);

    case SYS_MKDIR:
      return ramfs_mkdir((const char *)a0);

    case SYS_UNLINK:
      return ramfs_unlink((const char *)a0);

    case SYS_TIME_US: {
      uint64_t us = bsp_time_us();
      tf->regs[11] = (uint32_t)(us >> 32); /* a1 = hi */
      return (int32_t)(uint32_t)us;        /* a0 = lo */
    }

    case SYS_GETC_NB: {
      uint8_t ch;
      if (uart_rx_pop(&ch)) return (int32_t)ch;
      return -1;
    }

    case SYS_VGA_ACQUIRE:
      console_vga_acquire();
      return (int32_t)(uintptr_t)BSP_VRAM_BASE;

    case SYS_VGA_PRESENT:
      console_vga_present((int)a0);
      return 0;

    case SYS_VGA_RELEASE:
      console_vga_release();
      return 0;

    case SYS_SYSINFO:
      ramfs_sysinfo((struct rk_sysinfo *)a0);
      return 0;

    case SYS_GETCWD:
      ramfs_getcwd((char *)a0, (size_t)a1);
      return 0;

    case SYS_SETCOLOR:
      console_set_color((uint16_t)a0, (uint16_t)a1);
      return 0;

    default:
      return -1;
  }
}

void trap_dispatch(TrapFrame *tf) {
  uint32_t mcause = tf->mcause;

  if (mcause == 0x8000000BU) {
    /* Machine External Interrupt: UART RX */
    while (*UART_STAT & UART_RX_READY) {
      uint8_t ch = (uint8_t)(*UART_DATA & 0xFFU);
      if (g_in_user_mode && ch == 0x03) {
        if (g_vga_owned_by_user) console_vga_release();
        ramfs_close_user_fds();
        uart_rx_clear();
        console_set_color(COL_YELLOW, COL_BLACK);
        console_puts("^C\n");
        console_set_color(COL_WHITE, COL_BLACK);
        user_abort_to_kernel(-2);
      }
      uart_rx_push(ch);
    }
    return;
  }

  if (mcause == 0x80000007U) {
    /* Machine Timer Interrupt: 100 Hz (10,000 us) */
    bsp_timer_set_relative_us(10000ULL);
    g_ticks_10ms++;
    if ((g_ticks_10ms % 100U) == 0U) {
      g_statusbar_dirty = 1;
    }
    return;
  }

  if (mcause == 11U) {
    /* ECALL */
    tf->mepc += 4U;
    tf->regs[10] = (uint32_t)handle_syscall(tf);
    return;
  }

  /* Synchronous exception / fault */
  if (g_in_user_mode) {
    if (g_vga_owned_by_user) console_vga_release();
    ramfs_close_user_fds();
    console_set_color(COL_RED, COL_BLACK);
    k_printf("\n[CRASH] %s\n  mcause=0x%08x mepc=0x%08x mtval=0x%08x\n",
             cause_name(mcause), mcause, tf->mepc, tf->mtval);
    console_set_color(COL_WHITE, COL_BLACK);
    user_abort_to_kernel(-1);
  }

  /* Kernel panic */
  console_set_color(COL_RED, COL_BLACK);
  k_printf("\n[KERNEL PANIC] %s\n  mcause=0x%08x mepc=0x%08x mtval=0x%08x\n",
           cause_name(mcause), mcause, tf->mepc, tf->mtval);
  console_set_color(COL_WHITE, COL_BLACK);
  while (1) {
    /* Halt */
  }
}
