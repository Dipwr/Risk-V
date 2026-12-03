#include "os.h"

int main(int argc, char **argv) {
  (void)argc; (void)argv;
  struct rk_sysinfo si;
  sys_sysinfo(&si);

  uint32_t cyc, inst;
  __asm__ volatile("csrr %0, cycle" : "=r"(cyc));
  __asm__ volatile("csrr %0, instret" : "=r"(inst));

  u_printf("=== RiskOS System Info ===\n");
  u_printf("Uptime     : %u.%02u s\n", si.uptime_ms / 1000U, (si.uptime_ms % 1000U) / 10U);
  u_printf("ramfs      : %u / %u bytes\n", si.ramfs_used_bytes, si.ramfs_total_bytes);
  u_printf("Inodes     : %u / %u\n", si.ramfs_inodes_used, si.ramfs_inodes_total);
  u_printf("User Arena : %u KB @ 0x%08x\n", si.user_arena_bytes / 1024U, USER_ARENA_BASE);
  u_printf("CSR cycle  : 0x%08x\n", cyc);
  u_printf("CSR instret: 0x%08x\n", inst);
  return 0;
}
