#include "os.h"

int main(int argc, char **argv) {
  uint32_t ms = (uint32_t)(sys_time_us() / 1000ULL);
  u_printf("Hello from RiskOS userland! (uptime=%u ms)\n", ms);
  u_printf("argc=%d:", argc);
  for (int i = 0; i < argc; i++) {
    u_printf(" [%d]=\"%s\"", i, argv[i]);
  }
  u_printf("\n");
  return 0;
}
