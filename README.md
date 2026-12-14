# Risk-V: RV32IM Processor & SoC Architecture

A custom **RISC-V (RV32IM)** processor implementation developed from fundamental digital logic schematics to a synthesizable multi-cycle SystemVerilog SoC targeted for FPGA silicon.

---

## 📌 Project Overview & Goals

The primary goal of **Risk-V** is to build a complete, self-contained RISC-V computing system from scratch:
1. **Instruction Set Architecture**: Full compliance with the unprivileged **RV32I** Base Integer ISA, the **RV32M** Standard Extension for Integer Multiplication and Division, and **`Zicsr` / `Zicntr`** CSRs plus synchronous **M-mode trap/exception handling** (`ECALL`/`EBREAK`/`MRET`, `mstatus`/`mtvec`/`mepc`/`mcause`/`mtval`) in Phase 2.
2. **Four-Phase Evolutionary Roadmap**:
   - **Phase 1 (Single-Cycle & Simulation Platform)**: Educational schematic capture in [Digital](https://github.com/hneemann/Digital), Verilog export, and high-performance cycle-accurate simulation in **Verilator + SDL2** with a rich bare-metal software ecosystem.
   - **Phase 2 (Multi-Cycle Synthesizable Core & FPGA SoC)**: Modular **SystemVerilog** rewrite optimized for physical FPGA hardware (**Digilent Arty A7-100T**), featuring hardware BRAM, dual-port VRAM, tear-free hardware VGA pixel generation (1280x800 @ 60 Hz with 4x hardware upscaling and selectable VSync), pipelined DSP48E1 multiply / sequential divide units, a FIFO-buffered UART controller, and a cross-platform Verilator + SDL2 + PTY simulator (`cpu/multi-cycle/sim/`).
   - **Phase 3 (RV32IM 5-Stage Pipelined Core)**: Pipelined SystemVerilog microarchitecture (`IF/ID`, `ID/EX`, `EX/MEM`, `MEM/WB`) with RAW/load-use hazard detection, EX/MEM & MEM/WB forwarding paths, and branch control-hazard resolution.
   - **Phase 4 (RV64 Core, Virtual Memory & Linux Boot)**: `XLEN=64` datapath scaling (`ADDW`/`SUBW`/`SLLW`/`LD`/`SD`), M-Mode/S-Mode CSRs and trap delegation, Sv39 3-level hardware Page Table Walker & TLB MMU, and OpenSBI + Device Tree + Linux kernel boot.
3. **Full-Stack Bare-Metal Software**:
   - Adapted **Wozmon-style** interactive monitor and hex program loader in RISC-V assembly.
   - Multi-target bare-metal BSP/HAL, Newlib-nano C runtime, and shared helper libraries (`Programs/bsp/`, `Programs/lib/`).
   - Hardware-agnostic test & demo suite (`Programs/apps/`): RV32IM architectural test suite, 3D textured/lit Utah Teapot (`renderer3d`) & wireframe engine, 3D Verlet mass-spring-damper soft-body simulation (`softbody`), 2D Eulerian fluid dynamics solver (`fluid_sim`), Mandelbrot/Julia explorer, Conway's Game of Life, CLINT `chronometer` & `freq_meter`, physics benchmarks, plus Phase 2 **RiskOS** and **FreeRTOS**.

---

## 🏛️ System Architecture

### 1. Phase 1: Single-Cycle Simulator Architecture
- **Design Tool**: HNeemann's *Digital* logic simulator (`.dig` files) exported to Verilog (`main_cpu.v`).
- **Execution Model**: Single-cycle datapath with sequential multi-cycle math submodules (hardware multiplier and sequential restoring divider).
- **Simulation**: Verilator C++ testbench (`sim_main.cpp`) linked against **SDL2**.
- **Display**: 320x200 16-bit RGB565 double-buffered display scaled 3x in windowed SDL2, with a real-time status banner reporting execution frequency (MHz) and cycle count.
- **I/O**: Keyboard FIFO buffer, mouse coordinates/buttons, and terminal stdout MMIO.

```
+-------------------------------------------------------------------------+
|                              Phase 1 Memory Map                         |
+-------------------------------------------------------------------------+
| Region              | Base Address | End Address  | Size   | Notes      |
+---------------------+--------------+--------------+--------+------------+
| Boot ROM            | 0x0000_0000  | 0x0003_FFFF  | 256 KB | Wozmon     |
| Unified RAM         | 0x0004_0000  | 0x0007_FFFF  | 256 KB | Code/Stack |
| Standard MMIO       | 0x0008_0000  | 0x0008_1FFF  | 8 KB   | I/O Regs   |
|   PAGE_REG          | 0x0008_0000  |              | 4 B    | Page Flip  |
|   TERM_OUT          | 0x0008_0004  |              | 4 B    | UART Out   |
|   KEY_DATA          | 0x0008_0020  |              | 4 B    | Key FIFO   |
|   KEY_STAT          | 0x0008_0024  |              | 4 B    | Key Ready  |
|   MOUSE_X / Y / BTN | 0x0008_0028  | 0x0008_0030  | 12 B   | Mouse MMIO |
| Graphics Page 0     | 0x0008_2000  | 0x000A_13FF  | 128 KB | RGB565 FB  |
| Graphics Page 1     | 0x000A_1400  | 0x000C_07FF  | 128 KB | RGB565 FB  |
+---------------------+--------------+--------------+--------+------------+
```

---

### 2. Phase 2: Multi-Cycle FPGA SoC Architecture
- **Target Hardware**: Digilent Arty A7-100T (Xilinx Artix-7 `XC7A100T`, 135 BRAMs — required for 512 KB total on-chip RAM + VRAM).
- **Core RTL**: Written in modular SystemVerilog (`cpu/multi-cycle/core/`) using synchronous resets across all sequential logic for Xilinx 7-series primitive packing (`DSP48E1`, `RAMB36E1`, `RAM32M`/`RAM64M`).
- **Clock Domains & Reset Architecture**:
  - `clk_cpu` (parameterized `CPU_CLK_FREQ`, default `100 MHz` in `arty_a7_top.sv`): Core logic, BRAM, UART, MMIO, generated via Xilinx Clocking Wizard (`clk_wiz_0`, MMCM).
  - `clk_vga` (`83.46 MHz`): VESA 1280x800 @ 60 Hz CVT pixel clock, generated via a separate Xilinx Clocking Wizard (`clk_wiz_1`, MMCM) so CPU frequency scaling does not alter VGA timing.
  - Both clock wizards are fed from the onboard 100 MHz oscillator (`CLK100MHZ`) and kept continuously running (`.reset(1'b0)`) so `BTN0` never stops or glitches clocks; `clk_locked` combines `clk_cpu_locked && clk_vga_locked`.
  - Per-domain async-assert / sync-deassert reset synchronizers (`rst_cpu`, `rst_vga`) in `arty_a7_top.sv` driven by `btn_rst || !clk_locked`.
- **Memory & Video Subsystem**:
  - **Main RAM** (`bram_ram.sv`): 256 KB Block RAM initialized with boot payload (`BOOT_HEX`, default `"boot.mem"`).
  - **Dual-Port VRAM** (`vram.sv`): 256 KB true dual-port RAM holding two 128 KB 320x200 RGB565 framebuffers (Port A: CPU R/W, Port B: VGA Rasterizer).
  - **Hardware VGA Controller** (`vga_controller.sv`): Multiplier-free address generator (`(y << 8) + (y << 6) + x`) with zero-LUT page concatenation (`{active_page, pixel_index[15:1]}`), VBlank page latching with software-selectable VSync bypass (`no_vsync` bit for immediate uncapped flips), synchronized `vblank` and `active_page` status outputs back to `clk_cpu`, 4x hardware pixel upscaling (320x200 -> 1280x800), and 2-stage registered 16-bit RGB565 `vga_r[4:0]/vga_g[5:0]/vga_b[4:0]` + `vga_hs/vs` outputs for IOB packing.
  - **UART Controller** (`uart.sv`): Parameterized `CLK_FREQ`/`BAUD` (default 115200 8N1), 64-byte LUTRAM-inferred RX and TX circular FIFOs, isolated RX shift register, stop-bit framing check and line-break recovery (`RX_WAIT_IDLE`), `ASYNC_REG` 2-FF RX synchronizer, sticky W1C error flags (`rx_overrun`, `rx_framing_err`), RX FIFO flush, and `tx_idle` status.

```
+------------------------------------------------------------------------------+
|                              Phase 2 Memory Map                              |
+------------------------------------------------------------------------------+
| Region               | Base Address | End Address  | Size   | Notes          |
+----------------------+--------------+--------------+--------+----------------+
| System RAM (BRAM)    | 0x0000_0000  | 0x0003_FFFF  | 256 KB | Boot/Code      |
|   UART Bootloader    | 0x0000_0000  | 0x0000_1FFF  | 8 KB   | Binary RVBL    |
|   User Program Area  | 0x0000_2000  | 0x0003_FFFF  | 248 KB | Apps/Stack     |
| Internal IO (CLINT)  | 0x0200_0000  | 0x0200_00FF  | 256 B  | Core-Local IO  |
|   MTIME_LO / HI      | 0x0200_0000  | 0x0200_0004  | 8 B    | 64-bit 1 MHz us counter (RW) |
|   MTIMECMP_LO / HI   | 0x0200_0008  | 0x0200_000C  | 8 B    | 64-bit MTI compare reg (RW) |
|   IRQ_EN             | 0x0200_0010  |              | 4 B    | MEI enable: [0]uart_rx [1]vblank (RW) |
|   IRQ_PEND           | 0x0200_0014  |              | 4 B    | MEI pending: [0]uart_rx(RO) [1]vblank(W1C) |
|   SYS_RESET          | 0x0200_001C  |              | 4 B    | Write `0x52535401` for sync soft reset (WO) |
| Video RAM (VRAM)     | 0x1000_0000  | 0x1003_FFFF  | 256 KB | Dual-Port      |
|   Framebuffer Page 0 | 0x1000_0000  | 0x1001_FFFF  | 128 KB | 320x200 RGB565 |
|   Framebuffer Page 1 | 0x1002_0000  | 0x1003_FFFF  | 128 KB | 320x200 RGB565 |
| External IO (Periphs)| 0x2000_0000  | 0x2000_00FF  | 256 B  | Strict Decode  |
|   UART Data (TX/RX)  | 0x2000_0000  |              | 4 B    | R: RX pop / W: TX push |
|   UART Status / Ctrl | 0x2000_0004  |              | 4 B    | R:[0]rx_rdy [1]tx_rdy [2]ovr [3]frm [4]tx_idle |
|                      |              |              |        | W:[2]clr_ovr [3]clr_frm [4]rx_flush |
|   VGA Page / VSync   | 0x2000_0008  |              | 4 B    | W:[0]page [1]no_vsync; R:[0]page [1]vblank [2]active_page [3]no_vsync |
+----------------------+--------------+--------------+--------+----------------+
```

---

## ⚙️ Microarchitecture & FSM

The multi-cycle core (`rv32_core.sv`) decouples control (`control_fsm.sv`) from the datapath (`datapath.sv`), with `RESET_PC` propagated as a top-level synthesis parameter and registered `ir` severed from live `mem_rdata` to eliminate static timing false paths:

```
                              +-------------------+
                              |    STATE_RESET    |
                              +-------------------+
                                        |
                                        v
                              +-------------------+
        +-------------------->|    STATE_FETCH    |
        |                     +-------------------+
        |                               |
        |                               v
        |                     +-------------------+
        |                     |   STATE_DECODE    |
        |                     +-------------------+
        |       /      /     /     |       \      \       \        \       \      \
        |      v      v     v      v        v      v       v        v       v      v
        | +--------+ +---+ +---+ +-----+ +-----+ +----+ +-----+ +------+ +----+ +----+
        | |STATE_  | |EX | |CSR| |STATE| |STATE| |JALR| |STORE| |LOAD_ | |TRAP| |MRET|
        | |IMM_PC  | |   | |   | |_MUL | |_DIV | |    | |     | |REQ   | |    | |    |
        | +--------+ +---+ +---+ +-----+ +-----+ +----+ +-----+ +------+ +----+ +----+
        |     |        |     |   (5 cyc) (2/34c)   |       |       |        |      |
        |     |        |     |     |       |       |       |       v        |      |
        |     |        |     |     |       |       |       |    +------+    |      |
        |     |        |     |     |       |       |       |    |LOAD_ |    |      |
        |     |        |     |     |       |       |       |    |WB    |    |      |
        |     |        |     |     |       |       |       |    +------+    |      |
        |     \________|_____|_____|_______|_______|_______|_______|________|______/
        +--------------------------------+
```

- **Instruction Fetch (`STATE_FETCH`)**: Asserts `mem_req` with `mem_addr = pc`, and samples `irq_take` (`mstatus.MIE && ((mie.MEIE && ext_irq) || (mie.MTIE && timer_irq))`) to enter `STATE_TRAP` with `mcause = 32'h8000_0007` (MTI) or `32'h8000_000B` (MEI) before latching the next instruction.
- **Instruction Decode & Register Fetch (`STATE_DECODE`)**: Latches `ir <= mem_rdata`, reads `regfile` (`RAM32M`, no runtime reset) into `reg_a`/`reg_b`, computes `pc_4 = pc + 4` via `u_alu`, and selects the next FSM state from live `dec_opcode`/`dec_funct3`/`dec_funct7`/`dec_funct12`/`dec_rs1_zero`/`dec_rd_zero` (routing `ECALL`, `EBREAK`, and illegal encodings to `STATE_TRAP` and `MRET` to `STATE_MRET`).
- **PC-Relative / Upper-Immediate / Branch (`STATE_IMM_PC`)**: Completes `BRANCH` (using 3 shared base comparators for `BEQ`/`BNE`/`BLT`/`BGE`/`BLTU`/`BGEU`), `JAL` (with misaligned target detection), `LUI`, `AUIPC`, and `FENCE`/`PAUSE` NOPs.
- **Execute (`STATE_EXECUTE`)**: Single-cycle RV32I ALU operations (`alu.sv`, 10 ops).
- **CSR Access (`STATE_CSR`)**: Dedicated `csr_unit.sv` — single-cycle atomic RMW execution (`CSRRW`/`CSRRS`/`CSRRC`/`CSRRWI`/`CSRRSI`/`CSRRCI`, 3 cycles total) with `rd == x0` / `rs1 == x0` / `zimm == 0` side-effect suppression, 64-bit `cycle`/`instret` counters (`0xC00`/`0xC02` + `0xC80`/`0xC82`), `time`/`timeh` (`0xC01`/`0xC81`) mirroring CLINT `mtime`, writable `mcycle`/`minstret` aliases (`0xB00`–`0xB82`), M-mode trap & interrupt CSRs (`mstatus`, `mie`, `mtvec`, `mscratch`, `mepc`, `mcause`, `mtval`, `mip`), and hardwired `misa`/`mvendorid`/`marchid`/`mimpid`/`mhartid`, with illegal/read-only CSR trap detection.
- **Trap & Return (`STATE_TRAP`, `STATE_MRET`)**: Synchronous M-mode exception handling for `ECALL`, `EBREAK`, illegal instructions/CSRs, and misaligned instruction/load/store addresses (suppressing side effects and `instret`), plus `MRET` state restoration (`MIE <= MPIE`, `pc <= mepc`).
- **Multiply (`STATE_MUL`)**: Dedicated `mul_unit.sv` — 4-stage `en`-gated `DSP48E1` pipeline (`a_ext_q`/`b_ext_q` + `s1..s3_prod`), completing `MUL`/`MULH`/`MULHSU`/`MULHU` in 5 cycles in `STATE_MUL` (7 cycles total).
- **Divide (`STATE_DIV`)**: Dedicated `div_unit.sv` — 32-step restoring binary divider with a shared post-negator and 2-cycle fast-paths for divide-by-zero and signed `-2^31 / -1` overflow (34 cycles normal in `STATE_DIV`).
- **Memory Access (`STATE_STORE`, `STATE_LOAD_REQ` -> `STATE_LOAD_WB`)**: Single-cycle request for stores, two-cycle request/writeback for loads to match synchronous BRAM read latency, using a dedicated 0-cycle effective-address adder (`reg_a + mem_imm`) that bypasses `imm_gen` and the main ALU muxes for `mem_addr`, byte enables, and misaligned halfword/word trap detection (`mem_req`/`mem_we` suppression).

---

## 💻 Software & Ecosystem

### 1. Bootloaders (`uart_boot` & Wozmon)
- **Phase 2 Binary UART Bootloader (`Programs/bootloaders/multi_cycle/uart_boot/`)**: Compact (< 4 KB) bare-metal binary loader occupying the lower 8 KB of BRAM (`0x0000_0000`–`0x0000_1FFF`), leaving **248 KB** (`0x0000_2000`–`0x0003_FFFF`) for user programs. Supports framed binary transfers (`RVBL` + `addr` + `size` + IEEE 802.3 CRC32 + `ACK`/`NAK`), CLINT `mtime`-based RX transfer timeout recovery (`NAK 'T'`), defensive CSR/IRQ cleanup at entry, fast preloaded jump (`RVGO` + `addr`), and a 320×200 VGA status/progress bar. Driven from the host via `Programs/tools/upload.py`.
- **Phase 1 Wozmon Monitor (`Programs/bootloaders/single_cycle/`)**: Interactive hex monitor/loader in RV32I assembly for the Phase 1 single-cycle simulator.

### 2. Multi-Target BSP & Bare-Metal C Toolchain
- **Compiler**: Standard RISC-V GCC toolchain (`riscv-none-elf-gcc`, `riscv64-unknown-elf-gcc`, etc.) with `-mabi=ilp32 -O2` and per-target `-march` configured via `TARGET_MARCH` in `Programs/bsp/<target>/target.env` (`rv32im_zicsr_zicntr` for `multi_cycle`, `rv32im` for `single_cycle`).
- **Target BSPs (`Programs/bsp/`)**:
  - `bsp/include/bsp.h`: Unified HAL API (`bsp_vram_page`, `bsp_set_page`, `bsp_set_vsync`, `bsp_vblank`, `bsp_active_page`, `bsp_wait_vblank`, `bsp_present_page`, `bsp_putc`, `bsp_puts`, `bsp_key_avail`, `bsp_getc`, `bsp_try_getc`, `bsp_time_us`, `bsp_time_ms`, `bsp_delay_us`, `bsp_delay_ms`, `bsp_timer_set_cmp`, `bsp_timer_set_relative_us`, `bsp_timer_disable`, `bsp_irq_enable`, `bsp_irq_disable`, `bsp_irq_pending`, `bsp_irq_clear`, `bsp_read_cycle`, `bsp_read_instret`, `bsp_read_time_csr`, `bsp_soft_reset`, `bsp_exit`) abstracting memory maps, VRAM page strides (`64000` vs `65536` pixels), VSync/active-page handoff, CLINT timer & MEI helpers, 64-bit counter CSRs, and console/UART I/O.
  - `bsp/single_cycle/`: Phase 1 target (`0x0004_0000` RAM, `0x0008_2000` VRAM, `TERM_OUT`/`KEY_*` MMIO, Wozmon load `40000`).
  - `bsp/multi_cycle/`: Phase 2 target (`0x0000_2000` RAM, 248 KB, `0x1000_0000` VRAM, polling UART + VBlank `PAGE_REG`, `upload.py` load `0x00002000`).
- **Shared Runtime & Helper Libraries (`Programs/lib/`)**:
  - `syscalls.c`: Target-agnostic Newlib-nano bridge delegating `_write`, `_read`, `_sbrk`, and `_exit` to the active BSP HAL and linker symbols (`_end`, `_heap_limit`).
  - `gfx.c` / `include/gfx.h`: Shared RGB565 graphics primitives (`RGB565`, `GFX_*` colors, `gfx_put_pixel`, 32-bit word-aligned `gfx_clear`, clipped `gfx_fill_rect`, `gfx_draw_rect`, Bresenham `gfx_draw_line`).
  - `font5x7.c` & `font8x8.c`: Shared printable ASCII (32–126) bitmap fonts (`gfx_draw_char_5x7`, `gfx_draw_str_5x7`, `gfx_draw_char_5x7_bg`, `gfx_draw_str_5x7_bg`, `gfx_draw_cell_6x8`, `gfx_draw_char_8x8`, `gfx_draw_str_8x8`).
  - `imath.c` / `include/imath.h`: Shared integer math helpers (`iabs`, Q8.8 `isin`/`icos`, `isqrt_u32`).
  - `fmt.c` / `include/fmt.h`: Lightweight non-`printf` formatting & UART output (`fmt_append_str`, `fmt_append_u32`, `fmt_append_u64`, `fmt_append_u64_commas`, `fmt_append_hex32`, `fmt_put_u32`, `fmt_put_hex32`).
- **Automation**: `Programs/build.sh` compiles for either `multi_cycle` (default) or `single_cycle` with `-ffunction-sections -fdata-sections -Wl,--gc-sections` (stripping unused library helpers/fonts per app), emits `program.{elf,bin,hex}` under `Programs/out/<target>/<app>/`, and prints `upload.py` instructions for `multi_cycle` (or copies Wozmon hex to clipboard for `single_cycle`).

### 3. Applications, RTOS & Benchmarks (`Programs/`)
All applications under `Programs/apps/` build against both `single_cycle` and `multi_cycle` targets via `bsp.h`:
- `test_suite`: RV32IM architectural verification suite (102 base + multiply tests; optional divider tests).
- `wireframe`: 3D matrix rotation & Bresenham wireframe renderer with live VSync ON/OFF toggle (`v`) (models in `Programs/assets/3d/`).
- `renderer3d`: Textured & Blinn-Phong lit 3D Utah Teapot renderer with 16-bit Z-buffer, backface culling, 4 procedural 64x64 RGB565 textures (`Delft`, `Mahogany`, `Jade`, `Copper`), and 5 render modes (`Tex+Lit`, `Gouraud`, `Flat`, `TexUnlit`, `Wire`).
- `softbody`: Real-time 3D soft-body physics simulation using a 4-substep fixed-point Q12.12 Verlet mass-spring-damper solver (Hooke springs + axis velocity damping + anti-inversion guard), 4 deformable shapes (`Cube`, `Tower`, `Ball`, `Cloth`), 4 material presets (`Jello`, `Rubber`, `Slime`, `Wobbly`), Painter's-sorted Blinn-Phong Flat/Gouraud/Wireframe rendering, drop shadow, and 3D perspective floor grid.
- `fluid_sim`: Optimized 2D Eulerian wind tunnel CFD solver (division-free SOR + zero-copy buffer swaps) with 5 RGB565 views (`Inferno`, `Vorticity`, `Pressure`, `Speed`, `Ink`), 4 obstacle shapes (`Cylinder`, `Airfoil`, `Square`, `Twin`), and bilinear 160x100 upscaling.
- `mandelbrot`: Q10.22 fixed-point Mandelbrot & Julia set explorer with smooth log2 RGB565 coloring, 6 2048-step palettes, instant recoloring, live palette cycling, 6 Julia presets + `c` nudging, and 2x2 SSAA.
- `caustics`: Progressive native `320x190` 3D volumetric fog & caustics Cornell-box renderer in Q16.16 fixed-point with 2x2 SSAA, soft-penumbra shadows, Fresnel/double-refracting glass spheres, mirror slabs, depth-tested 3D volumetric photon beams & 3x3 wall caustics, Reinhard HDR tone mapping with depth-aware 5-tap denoising and live color themes (`Warm`, `Cyan`, `Gold`), zero-flicker Help menu, and 3 scenes (`DualOrb`, `TwoSpheres`, `MirrorLoop`).
- `GoL`: Conway's Game of Life.
- `bounce_sim`: Multi-ball Q16.16 physics simulation.
- `dvd_bounce`: Double-buffered bouncing box test.
- `vga_color_test`: RGB565 VGA & 16-bit DAC verification test (per-channel `R[4:0]`/`G[5:0]`/`B[4:0]` ramps, 16 walking-1 bit bars, 2D spectrum, and 65,536-color 1:1 grid).
- `chronometer`: Interactive VGA & UART stopwatch exercising the 1 MHz CLINT timer (`mtime`/`mtimecmp`), 100 Hz Machine Timer Interrupts (`MTI`), lap timing, and `time`/`timeh` CSRs.
- `freq_meter`: Precision CPU clock frequency (`Hz`/`MHz`) and instruction retirement rate (`IPS`/`MIPS`, `IPC`/`CPI`) meter using edge-aligned `time`, `cycle`, and `instret` CSRs plus on-demand 60-frame VGA VBlank cross-clock verification.
- `profiler_workload`: PGO and simulator benchmark combining 3D rotation and procedural rendering.

Additional Phase 2 (`multi_cycle`) suites & OS:
- **RiskOS (`Programs/riskos/`)**: Self-contained `ECALL` microkernel shell OS (`build_riskos.sh`) featuring a 53×25 RGB565 VGA text console mirrored to UART, hierarchical `ramfs` (96 KB block pool + boot `initrd`), full-screen `edit` text editor, `rx` live UART file transfer (`tools/send_file.py`), `Ctrl+C`/exception crash recovery, native `RKEX` userland apps in `/bin/` (`hello`, `wc`, `grep`, `sysinfo`, `crash`, `gol`, `cc`), and an on-device single-pass direct-to-RV32IM Tiny C compiler (`/bin/cc`, with `/home/hello.c` and `/home/vga_demo.c` examples) supporting syscalls, `printf`, pointers/arrays, and direct MMIO access (VGA VRAM, UART, CLINT).
- **RISC-V Official Compliance (`Programs/riscv-compliance/`)**: Bare-metal visual runner (`build_compliance.sh`) for 58 official `riscv-tests` ISA compliance tests (`rv32ui` 40, `rv32um` 8, `rv32mi` 10) with live VGA tile grid and `cycle`-CSR timing.
- **Preemptive FreeRTOS (`Programs/freertos_demo/`)**: Upstream `FreeRTOS-Kernel` V11.1.0 (`portable/GCC/RISC-V`) running 3 concurrent tasks (`vAnimTask`, `vTelemetryTask`, `vConsoleTask`) with preemptive CLINT Machine Timer Interrupts (`1000 Hz` tick, `vTaskDelay()`, blocking `xQueueReceive()`), VGA animation + HUD, and UART telemetry.
- **MojoZork (`Programs/mojozork/`)**: Bare-metal Z-Machine v3 port (`build_mojozork.sh` clones `icculus/mojozork` into gitignored `third_party/`) bundling `zork1.dat` (or a custom `--story <file.z3>`), featuring a 53×25 VGA terminal + Z-machine status bar mirrored to UART, in-RAM `save`/`restore`/`restart`, and an M-mode misaligned load/store trap handler (`trap.S`).
- **Peanut-GB (`Programs/peanut_gb/`)**: Bare-metal Game Boy (DMG) emulator (`build_peanut_gb.sh` clones `deltabeard/Peanut-GB` and fetches `skeletoncrew_jam.gb` — or `--game 2048` / `--rom <file.gb>` — into gitignored `third_party/`), rendering 160×144 RGB565 double-buffered frames onto VGA (`21 fps` full / `43 fps` frameskip on Arty A7 @ 94 MHz) with 4 selectable palettes (`P`), frameskip (`F`), VSync toggle (`V`), reset (`R`), info (`I`), quit to bootloader (`Q`), and UART controls (`WASD`/Arrows, `Z`/`X`, `Enter`, `Tab`/`Backspace`).
- **CPU Benchmarks (`Programs/benchmarks/`)** (measured at `-O2`, 84 MHz target clock):
  - **EEMBC CoreMark (`coremark/`)**: `0.9681 CoreMark/MHz` (`81.32 CoreMark @ 84 MHz`, Avg CPI `3.293`, verified with 50 iterations; pass `--iterations 2000` for an official ≥10 s FPGA run).
  - **Dhrystone 2.2 (`dhrystone/`)**: `0.4391 DMIPS/MHz` (`36.88 DMIPS @ 84 MHz`, Avg CPI `3.357` over 500 runs).

---

## 📁 Repository Layout

```
Risk-V/
├── README.md                      # Project documentation (this file)
├── AGENTS.md                      # Workspace rules & RTL/verification guidelines
├── cpu/
│   ├── riscv-unprivileged.pdf     # RISC-V specification reference
│   ├── riscv-opcodes.pdf          # Instruction encoding reference
│   ├── single-cycle/              # Phase 1: Single-Cycle Core
│   │   ├── cpu_guide.txt          # Bare-metal programmer's reference guide
│   │   ├── digital/               # Digital logic schematics (.dig files)
│   │   └── verilog/               # Verilog export & Verilator SDL2 testbench
│   └── multi-cycle/               # Phase 2: Multi-Cycle FPGA Core
│       ├── TODO.md                # Phase 2 completion status (100 MHz timing closed)
│       ├── core/                  # SystemVerilog RTL implementation
│       │   ├── rv32_pkg.sv        # Package with opcodes, funct3/7/12, CSRs, causes, ALU & FSM types
│       │   ├── rv32_core.sv       # CPU core top (links FSM & Datapath)
│       │   ├── control_fsm.sv     # Multi-cycle control state machine
│       │   ├── csr_unit.sv        # Zicsr unit, 64-bit counters, M-mode info/trap CSRs & illegal_csr
│       │   ├── datapath.sv        # Register file, ALU/MUL/DIV/CSR, alignment/trap_val, imm gen, PC logic
│       │   ├── regfile.sv         # 32 x 32-bit LUTRAM-inferred register file
│       │   ├── alu.sv             # RV32I 10-op combinational ALU
│       │   ├── mul_unit.sv        # 4-stage en-gated DSP48E1 RV32M multiplier
│       │   ├── div_unit.sv        # 32-step restoring RV32M divider
│       │   ├── imm_gen.sv         # Immediate decoder (I, S, B, U, J types)
│       │   ├── soc_top.sv         # SoC interconnect, BRAM, VRAM, Internal/External MMIO & CDC
│       │   ├── clint_timer.sv     # Core-local 64-bit 1 MHz mtime/mtimecmp timer & MTI comparator
│       │   ├── bram_ram.sv        # 256 KB internal program Block RAM
│       │   ├── vram.sv            # 256 KB dual-port video RAM
│       │   ├── vga_controller.sv  # 1280x800 @ 60Hz tear-free 4x upscaled VGA
│       │   ├── uart.sv            # Hardware UART (64B RX/TX FIFOs, error flags)
│       │   └── arty_a7_top.sv     # Top-level wrapper & reset sync for Arty A7-100T
│       └── sim/                   # Verilator + SDL2 + PTY simulator for arty_a7_top
│           ├── clk_wiz_0.sv       # Behavioral CPU Clocking Wizard stub for Verilator
│           ├── clk_wiz_1.sv       # Behavioral VGA Clocking Wizard stub for Verilator
│           ├── sim.vlt            # Verilator config exposing clock/RAM/VRAM hooks
│           ├── gen_boot_mem.py    # Converts uart_boot .bin to 65536-word boot.mem
│           ├── sim_main.cpp       # SDL2 + bit-accurate UART PTY + dual-mode VGA harness
│           └── Makefile           # Build, lint, PGO, and run targets
└── Programs/
    ├── build.sh                   # Multi-target build script (./build.sh <target> <app>)
    ├── bsp/
    │   ├── include/bsp.h          # Unified Hardware Abstraction Layer header
    │   ├── single_cycle/          # Phase 1 target (linker.ld, boot.s, hal.c, target.env)
    │   └── multi_cycle/           # Phase 2 target (linker.ld, boot.s, hal.c, target.env)
    ├── lib/
    │   ├── include/               # Shared helper headers (gfx.h, imath.h, fmt.h)
    │   ├── syscalls.c             # Target-agnostic Newlib-nano syscall bridge
    │   ├── gfx.c                  # RGB565 graphics primitives (clear, rect, line)
    │   ├── font5x7.c              # Shared 5x7 ASCII bitmap font renderer
    │   ├── font8x8.c              # Shared 8x8 ASCII bitmap font renderer
    │   ├── imath.c                # Shared integer math (isin/icos, isqrt_u32)
    │   └── fmt.c                  # Lightweight string/number formatting helpers
    ├── apps/                      # Hardware-agnostic bare-metal tests & demos
    ├── benchmarks/                # CoreMark & Dhrystone 2.2 benchmark wrappers
    ├── bootloaders/               # uart_boot (multi_cycle), Wozmon (single_cycle) & asm demos
    ├── freertos_demo/             # Preemptive FreeRTOS V11.1.0 (CLINT MTI) VGA + UART demo
    ├── mojozork/                  # Bare-metal Z-Machine v3 port (Zork I over UART + VGA)
    ├── peanut_gb/                 # Bare-metal Game Boy DMG emulator (Skeleton Crew RPG / custom ROMs)
    ├── riskos/                    # Phase 2 microkernel shell OS (ramfs, VGA console, editor, /bin apps)
    ├── riscv-compliance/          # Official riscv-tests visual runner (rv32ui/rv32um/rv32mi)
    ├── assets/3d/                 # 3D models (OBJ) and C array converter
    └── tools/                     # upload.py, bin2hex.py, paste.py, serialpaste.py, rv32i_to_intel_hex.py
```

---

## 🚀 Quick Start Guide

### 1. Running the Phase 1 Verilator Simulation
Ensure prerequisites are installed: `verilator`, `libsdl2-dev`, and `make`.

```bash
cd cpu/single-cycle/verilog
make -j$(nproc)
make run
```
To run with Profile-Guided Optimization (PGO) for maximum simulation speed:
```bash
make pgo-gen
make run        # Run simulation for ~15 seconds to collect profile data, then close window
make pgo-use
make run
```

### 2. Building Bare-Metal C Programs
Ensure a RISC-V GCC toolchain (e.g. `riscv-none-elf-gcc`) and Python 3 are in your `PATH`.

```bash
cd Programs
./build.sh multi_cycle dvd_bounce     # Build for Phase 2 Multi-Cycle FPGA SoC (default target)
./build.sh single_cycle dvd_bounce    # Build for Phase 1 Single-Cycle Verilator Sim

# Phase 2 standalone OS, RTOS, Emulator, and Compliance builds
bash riskos/build_riskos.sh
bash freertos_demo/build_freertos.sh
bash mojozork/build_mojozork.sh
bash peanut_gb/build_peanut_gb.sh
bash riscv-compliance/build_compliance.sh
```
For `multi_cycle`, `build.sh` emits `out/multi_cycle/<app>/program.bin` (loaded at `0x00002000` via `python3 tools/upload.py out/multi_cycle/<app>/program.bin --port /dev/ttyUSB1`). For `single_cycle`, it emits `out/single_cycle/<app>/program.hex` and copies the payload to your clipboard ready to paste into Wozmon (`40000:` / `40000r`; pass `--no-clip` for headless builds).

### 3. Running the Phase 2 Verilator Simulator (`arty_a7_top`)
Supports both **Linux** (`verilator`, `libsdl2-dev`, `make`) and **macOS** (`brew install verilator sdl2`, plus a RISC-V GCC toolchain to build `boot.mem`). You can develop, run `uart_boot`, upload programs over UART, and view VGA output identically to the Arty A7-100T without physical FPGA hardware:

```bash
cd cpu/multi-cycle/sim
make -j$(nproc)      # Compiles uart_boot -> boot.mem & builds Varty_a7_top (macOS: -j$(sysctl -n hw.ncpu))
make run             # Fast VGA mode (VRAM + 60 Hz VBlank cadence)
make run-pin         # Pin-accurate VGA mode (83.46 MHz vga_hs/vga_vs/vga_r/g/b sampling)
make strict          # Rebuild with --x-assign/initial unique to catch uninitialized FF/RAM bugs
make lint            # Strict verilator --lint-only (zero -Wno-* suppressions)
```

For maximum simulation speed, run `make pgo` (which automates `make pgo-gen`, headless Fast+Pin training runs, and `make pgo-use`), or run `make pgo-gen`, `make run`, and `make pgo-use` manually on both Linux GCC and macOS Apple Clang.

Key simulator features:
- **Exact FPGA Top (`arty_a7_top`)**: Simulates `arty_a7_top.sv` directly (with behavioral `clk_wiz_0.sv` and `clk_wiz_1.sv` stubs), exercising `BTN0` reset synchronizers, BRAM boot initialization (`boot.mem`), 115200 8N1 UART pins, and VGA pins.
- **Virtual Serial Port (PTY)**: Works on Linux and macOS. On startup, the simulator prints a PTY path (e.g. `/dev/pts/4` or `/dev/ttys004`, or pass `--uart-link /tmp/arty_uart`). Connect with `picocom -b 115200 <pty>` or upload apps identically to hardware using `python3 Programs/tools/upload.py Programs/out/multi_cycle/<app>/program.bin --port <pty> --monitor`.
- **SDL2 Controls & Direct Preloading**: Toggle `BTN0 RESET` (`F1` / `Ctrl+R`), switch `VGA: FAST` / `VGA: PIN` live (`F2`), or skip UART transfer during rapid C development with `--load ../../../Programs/out/multi_cycle/<app>/program.bin` (default `0x2000`) and jump via `python3 Programs/tools/upload.py --go-only --port <pty>` (plus `--headless` for CI/scripted runs).

### 4. Synthesizing Phase 2 for Digilent Arty A7-100T
1. Open Xilinx Vivado (2020.2 or newer recommended).
2. Create an RTL project targeting `xc7a100tcsg324-1`.
3. Add all SystemVerilog files from `cpu/multi-cycle/core/` (including `mul_unit.sv`, `div_unit.sv`, and `csr_unit.sv`).
4. Configure two **Clocking Wizard** IP instances from the 100 MHz oscillator (`CLK100MHZ`, pin E3), both with `Primary → Source = No buffer` (so Vivado inserts a single shared `IBUF` on `CLK100MHZ`):
   - `clk_wiz_0` (Primitive: `MMCM`): `clk_out1` = CPU clock (e.g., `100.0 MHz` verified closure — update `CPU_CLK_FREQ` parameter on `arty_a7_top` to match).
   - `clk_wiz_1` (Primitive: `MMCM`): `clk_out1` = `83.46 MHz` (pixel clock for 1280x800 @ 60 Hz).
5. Add the Arty A7 constraint file (`.xdc`) mapping `CLK100MHZ` (E3, with `create_clock -period 10.000` uncommented), ChipKit Arduino-style shield VGA headers (`ck_io26`–`ck_io41` for 16-bit RGB565 `vga_r[4:0]`/`vga_g[5:0]`/`vga_b[4:0]` and `ck_io12`/`ck_io13` for `vga_hs`/`vga_vs`, keeping all PMOD headers free), USB-UART (A9, D10), Reset Button (D9), `set_max_delay -datapath_only` CDC constraints between `clk_out1_clk_wiz_0` and `clk_out1_clk_wiz_1` on `u_soc_top/u_vga_controller/*_sync_1_reg*` and `u_soc_top/*_sync_1_reg*`, and optionally the QSPI boot properties (`CFGBVS VCCO`, `CONFIG_VOLTAGE 3.3`, `BITSTREAM.GENERAL.COMPRESS TRUE`, `CONFIG_MODE SPIx4`, `BITSTREAM.CONFIG.SPI_BUSWIDTH 4`, `BITSTREAM.CONFIG.CONFIGRATE 33`, `BITSTREAM.CONFIG.SPI_FALL_EDGE YES`).
6. Run Synthesis, Implementation, and Generate Bitstream (enable `-bin_file` in Bitstream Settings if flashing onboard QSPI `s25fl128sxxxxxx0-spi-x1_x2_x4` with `JP1` populated).

---

## 📊 Current State & Roadmap

- [x] **Phase 1: Single-Cycle RV32IM Architecture**
  - [x] Graphical schematic design in *Digital*.
  - [x] Verilog export & Verilator SDL2 simulation harness.
  - [x] Full RV32I instruction set verification.
  - [x] Hardware M-extension (multiplier & sequential divider).
  - [x] Wozmon interactive bootloader.
  - [x] Bare-metal C toolchain with Newlib-nano syscalls.
  - [x] Bare-metal application & test suite (`test_suite`, `wireframe`, `fluid_sim`, `mandelbrot`, `GoL`, `bounce_sim`, `dvd_bounce`, `profiler_workload`).
- [x] **Phase 2: Multi-Cycle FPGA SoC Architecture**
  - [x] Modular SystemVerilog rewrite.
  - [x] Multi-cycle FSM control logic (`control_fsm.sv`) & STA false-path decoupling (`ir` vs `mem_rdata`).
  - [x] Complete RV32IM datapath (`datapath.sv`) with dedicated 4-stage `DSP48E1` `mul_unit.sv` and 32-step `div_unit.sv`.
  - [x] SoC integration (`soc_top.sv`) with strict MMIO decode & parameterized `CPU_CLK_FREQ` / `RESET_PC`.
  - [x] Dual-port VRAM with tear-free 1280x800 VGA rasterizer (`vga_controller.sv`), software-selectable VSync (`no_vsync`), and synchronized `vblank` / `active_page` status.
  - [x] Hardware UART (`uart.sv`) with 64-byte RX/TX FIFOs, framing/break recovery, and W1C error flags.
  - [x] Top-level Arty A7-100T wrapper (`arty_a7_top.sv`) with per-domain reset synchronizers and synchronous resets across all RTL.
  - [x] Cross-platform (Linux & macOS) Verilator + SDL2 + PTY simulator (`cpu/multi-cycle/sim/`) targeting `arty_a7_top.sv` with Fast & Pin-Accurate VGA modes and PGO support.
  - [x] Target BSP/HAL refactoring (`Programs/bsp/`) and shared `Programs/lib/` helper libraries (`gfx`, `font5x7`, `font8x8`, `imath`, `fmt`) unifying `single_cycle` and `multi_cycle` across all C apps, RiskOS, FreeRTOS, and compliance.
  - [x] `Zicsr` CSR instructions & `Zicntr`/M-mode counter & info CSRs (`csr_unit.sv`, `STATE_CSR`).
  - [x] Trap/exception & M-mode privilege support (illegal-instruction/CSR & misaligned-address decode, `mstatus`/`mtvec`/`mepc`/`mcause`/`mtval`, `ECALL`/`EBREAK`/`MRET`, `STATE_TRAP`/`STATE_MRET`).
  - [x] Official `riscv-tests` compliance runner (`Programs/riscv-compliance/`: 58/58 tests verified across `rv32ui`, `rv32um`, and `rv32mi`).
  - [x] Vivado bitstream synthesis & timing closure (closed at 100.0 MHz CPU / 83.46 MHz VGA with 0-cycle `eff_addr` bypass and tuned Vivado synthesis/implementation strategies; `ALUOut`/`MDR` staging evaluated and skipped to preserve CPI).
  - [x] Physical hardware bring-up and verification on Arty A7-100T silicon (all 12 `Programs/apps/`, `freertos_demo`, `riskos`, and `riscv_compliance` verified over UART + VGA at 94 MHz; 100.000 MHz silicon & QSPI flash boot verified via `freq_meter`) — Phase 2 base hardware RTL complete.
  - [x] VGA color depth & DAC hardware upgrade (16-bit RGB565 output in `vga_controller.sv` on ChipKit shield headers `ck_io26`–`ck_io41` + `ck_io12`/`ck_io13`, wired to a physical 16-pin binary-weighted resistor DAC and verified on hardware with `vga_color_test`).
  - [x] Fast binary UART bootloader (`uart_boot`, CRC32 + VGA progress bar + `upload.py`, expanding user RAM to 248 KB), Preemptive FreeRTOS demo, and CoreMark/Dhrystone benchmarks.
  - [x] M-mode RTOS & interrupt upgrades: CLINT MMIO timer (`mtime`/`mtimecmp` + `MTI` + `mie`/`mip` + `time`/`timeh`), UART RX & VBlank `MEI` interrupts, and MMIO soft-reset (`SYS_RESET`).
  - [x] Persistent QSPI flash boot on Arty A7-100T (`s25fl128s`, compressed `SPIx4` @ 33 MHz with `SPI_FALL_EDGE YES`).
- [ ] **Phase 3: RV32IM 5-Stage Pipelined Core**
  - [ ] Pipeline stage registers (`IF/ID`, `ID/EX`, `EX/MEM`, `MEM/WB` register slices).
  - [ ] Hazard detection unit (load-use hazard detection, PC and `IF/ID` stall generation).
  - [ ] Bypass / forwarding unit (`EX/MEM` to EX and `MEM/WB` to EX forwarding).
  - [ ] Control hazard resolution (EX-stage branch target computation and `IF/ID` / `ID/EX` pipeline flush on mispredicts).
  - [ ] `WFI` low-power / interrupt-wait instruction (`FUNCT12_WFI`).
  - [ ] Peripheral & storage expansion (MMIO SPI Master for SD Card PMOD persistent storage, QSPI flash, and expanded I/O).
- [ ] **Phase 4: RV64 Core, Virtual Memory & Linux Boot**
  - [ ] 64-bit datapath scaling (`XLEN=64` PC, 32 × 64-bit register file, 64-bit ALU + `ADDW`/`SUBW`/`SLLW`, double-word `LD`/`SD`).
  - [ ] Privileged architecture (S-Mode/U-Mode CSRs `stvec`/`sepc`/`scause`/`sstatus`/`stval`, `SRET`, trap delegation `mideleg`/`medeleg`, and `CLINT`/`PLIC` interrupts).
  - [ ] Virtual memory (Sv39 MMU: `SATP` & 3-level page tables, hardware Page Table Walker FSM, TLB cache).
  - [ ] Linux kernel boot (Device Tree FDT setup, OpenSBI bootloader bring-up, and serial console Linux boot confirmation).
