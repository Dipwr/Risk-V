# Multi-Cycle RV32IM Core & SoC — Phase 2 Status

Target: **Digilent Arty A7-100T (`XC7A100T`)**  
Directory: `cpu/multi-cycle/core/`

---

## Phase 2 Complete

Phase 2 is feature-complete and verified on Arty A7-100T silicon (`clk_cpu = 100 MHz`, `clk_vga = 83.46 MHz`), including CLINT MMIO timer (`mtime`/`mtimecmp` + `MTI`), UART RX & VBlank `MEI` interrupts, MMIO soft reset (`SYS_RESET`), and compressed `SPIx4` QSPI flash boot.
