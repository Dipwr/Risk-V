#!/bin/bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PROGRAMS_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"
cd "$PROGRAMS_DIR"

if command -v riscv-none-elf-gcc &> /dev/null; then
	PREFIX="riscv-none-elf-"
elif command -v riscv64-unknown-elf-gcc &> /dev/null; then
	PREFIX="riscv64-unknown-elf-"
elif command -v riscv32-unknown-elf-gcc &> /dev/null; then
	PREFIX="riscv32-unknown-elf-"
else
	echo "Error: No supported RISC-V GCC toolchain found in PATH."
	exit 1
fi

BSP_DIR="$PROGRAMS_DIR/bsp/multi_cycle"
# shellcheck source=/dev/null
source "$BSP_DIR/target.env"
TARGET_MARCH="${TARGET_MARCH:-rv32im_zicsr_zicntr}"

OUT_DIR="$PROGRAMS_DIR/out/multi_cycle/riskos"
STAGING_DIR="$OUT_DIR/staging"
USER_OUT="$OUT_DIR/user"
KERNEL_OUT="$OUT_DIR/kernel"

rm -rf "$OUT_DIR"
mkdir -p "$STAGING_DIR/bin" "$USER_OUT" "$KERNEL_OUT"

COMMON_FLAGS=(
	-march="${TARGET_MARCH}"
	-mabi=ilp32
	-Os
	-ffunction-sections
	-fdata-sections
	-Wall
	-Wextra
	-ffreestanding
	-nostdlib
	-nostartfiles
)

echo "=================================================="
echo " Building RiskOS (Phase 2 Microkernel & Userland)"
echo " Toolchain: ${PREFIX}gcc"
echo " ISA:       ${TARGET_MARCH}"
echo " Output:    ${OUT_DIR}"
echo "=================================================="

# 1. Build Userland /bin/* executables
USER_CFLAGS=(
	"${COMMON_FLAGS[@]}"
	"-I$SCRIPT_DIR/kernel"
	"-I$SCRIPT_DIR/user"
)

"${PREFIX}as" -march="${TARGET_MARCH}" -mabi=ilp32 "$SCRIPT_DIR/user/crt0.s" -o "$USER_OUT/crt0.o"

for src in "$SCRIPT_DIR/user/apps/"*.c; do
	app="$(basename "${src%.c}")"
	echo "[USER] $app"
	"${PREFIX}gcc" -c "${USER_CFLAGS[@]}" "$src" -o "$USER_OUT/${app}.o"
	"${PREFIX}gcc" "${COMMON_FLAGS[@]}" -T "$SCRIPT_DIR/user/user.ld" \
		-Wl,-m,elf32lriscv -Wl,--gc-sections -Wl,--no-warn-rwx-segments \
		"$USER_OUT/crt0.o" "$USER_OUT/${app}.o" -lgcc -o "$USER_OUT/${app}.elf"
	"${PREFIX}objcopy" -O binary "$USER_OUT/${app}.elf" "$STAGING_DIR/bin/${app}"
	"${PREFIX}size" "$USER_OUT/${app}.elf"
done

# 2. Populate staging rootfs & generate initrd_data.c
if [ -d "$SCRIPT_DIR/rootfs" ]; then
	cp -r "$SCRIPT_DIR/rootfs/"* "$STAGING_DIR/"
fi
python3 "$SCRIPT_DIR/tools/mkinitrd.py" "$STAGING_DIR" "$OUT_DIR/initrd_data.c"

# 3. Build Kernel
KERNEL_CFLAGS=(
	"${COMMON_FLAGS[@]}"
	"-D${TARGET_MACRO}"
	"-I$SCRIPT_DIR/kernel"
	"-I$BSP_DIR/../include"
	"-I$PROGRAMS_DIR/lib/include"
)

KERNEL_OBJS=()
for asm in "$SCRIPT_DIR/kernel/start.s" "$SCRIPT_DIR/kernel/trap.s"; do
	obj="$KERNEL_OUT/$(basename "$asm").o"
	echo "[AS] $(basename "$asm")"
	"${PREFIX}as" -march="${TARGET_MARCH}" -mabi=ilp32 "$asm" -o "$obj"
	KERNEL_OBJS+=("$obj")
done

KERNEL_SRCS=(
	"$SCRIPT_DIR/kernel/main.c"
	"$SCRIPT_DIR/kernel/trap.c"
	"$SCRIPT_DIR/kernel/console.c"
	"$SCRIPT_DIR/kernel/ramfs.c"
	"$SCRIPT_DIR/kernel/loader.c"
	"$SCRIPT_DIR/kernel/shell.c"
	"$SCRIPT_DIR/kernel/editor.c"
	"$OUT_DIR/initrd_data.c"
	"$BSP_DIR/hal.c"
	"$PROGRAMS_DIR/lib/gfx.c"
	"$PROGRAMS_DIR/lib/font5x7.c"
)

for src in "${KERNEL_SRCS[@]}"; do
	obj="$KERNEL_OUT/$(basename "${src%.c}").o"
	echo "[CC] $(basename "$src")"
	"${PREFIX}gcc" -c "${KERNEL_CFLAGS[@]}" "$src" -o "$obj"
	KERNEL_OBJS+=("$obj")
done

echo "[LD] $OUT_DIR/program.elf"
"${PREFIX}gcc" "${COMMON_FLAGS[@]}" -T "$SCRIPT_DIR/kernel/linker.ld" \
	-Wl,-m,elf32lriscv -Wl,--gc-sections -Wl,--no-warn-rwx-segments \
	"${KERNEL_OBJS[@]}" -lgcc -o "$OUT_DIR/program.elf"

"${PREFIX}objcopy" -O binary "$OUT_DIR/program.elf" "$OUT_DIR/program.bin"
python3 "$PROGRAMS_DIR/tools/bin2hex.py" --addr "$WOZMON_ADDR" "$OUT_DIR/program.bin" "$OUT_DIR/program.hex"

echo "=================================================="
"${PREFIX}size" "$OUT_DIR/program.elf"
echo "Binary size: $(wc -c < "$OUT_DIR/program.bin") bytes"
echo "Upload: python3 Programs/tools/upload.py Programs/out/multi_cycle/riskos/program.bin --port /dev/ttyUSB1 --monitor"
echo "=================================================="
