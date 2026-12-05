#!/bin/bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PROGRAMS_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"
cd "$PROGRAMS_DIR"

OPT_LEVEL="-O2"
STORY_FILE=""

while [[ $# -gt 0 ]]; do
	case "$1" in
		--opt)   OPT_LEVEL="$2"; shift 2 ;;
		--story) STORY_FILE="$2"; shift 2 ;;
		-h|--help)
			echo "Usage: $0 [--story path/to/game.z3] [--opt -O2|-Os]"
			exit 0
			;;
		*) echo "Unknown option: $1"; exit 1 ;;
	esac
done

if command -v riscv-none-elf-gcc &> /dev/null; then
	PREFIX="riscv-none-elf-"
elif command -v riscv64-unknown-elf-gcc &> /dev/null; then
	PREFIX="riscv64-unknown-elf-"
elif command -v riscv64-elf-gcc &> /dev/null; then
	PREFIX="riscv64-elf-"
elif command -v riscv32-unknown-elf-gcc &> /dev/null; then
	PREFIX="riscv32-unknown-elf-"
else
	echo "Error: No supported RISC-V GCC toolchain found in PATH."
	exit 1
fi

if [ -x "$PROGRAMS_DIR/../.venv/bin/python3" ]; then
	PYTHON_BIN="$PROGRAMS_DIR/../.venv/bin/python3"
else
	PYTHON_BIN="python3"
fi

BSP_DIR="$PROGRAMS_DIR/bsp/multi_cycle"
# shellcheck source=/dev/null
source "$BSP_DIR/target.env"
TARGET_MARCH="${TARGET_MARCH:-rv32im_zicsr_zicntr}"

MZ_DIR="$PROGRAMS_DIR/third_party/mojozork"
if [ ! -f "$MZ_DIR/mojozork.c" ]; then
	echo "Cloning icculus/mojozork into $MZ_DIR ..."
	mkdir -p "$PROGRAMS_DIR/third_party"
	git clone --depth 1 https://github.com/icculus/mojozork.git "$MZ_DIR"
fi

if [ -z "$STORY_FILE" ]; then
	STORY_FILE="$MZ_DIR/zork1.dat"
fi

if [ ! -f "$STORY_FILE" ]; then
	echo "Error: Story file '$STORY_FILE' not found."
	exit 1
fi

OUT_DIR="$PROGRAMS_DIR/out/multi_cycle/mojozork"
rm -rf "$OUT_DIR"
mkdir -p "$OUT_DIR"

STORY_HDR="$OUT_DIR/story_data.h"
STORY_BASENAME="$(basename "$STORY_FILE")"
echo "[GEN] $STORY_HDR <- $STORY_FILE"
"$PYTHON_BIN" - "$STORY_FILE" "$STORY_HDR" "$STORY_BASENAME" <<'PYEOF'
import struct
import sys

story_path, out_path, story_name = sys.argv[1], sys.argv[2], sys.argv[3]
data = open(story_path, "rb").read()
if len(data) < 64:
    raise SystemExit(f"Story file {story_path} is too small ({len(data)} bytes)")

ver = data[0]
if ver != 3:
    raise SystemExit(f"MojoZork only supports Z-machine version 3 stories (got v{ver})")

staticmem_addr = struct.unpack(">H", data[14:16])[0]
if staticmem_addr > len(data):
    staticmem_addr = len(data)

def emit_array(f, ctype, name, buf):
    f.write(f"{ctype} {name}[{len(buf)}] = {{\n")
    for i in range(0, len(buf), 16):
        chunk = ", ".join(f"0x{b:02X}" for b in buf[i:i+16])
        f.write(f"    {chunk},\n")
    f.write("};\n\n")

with open(out_path, "w") as f:
    f.write("#ifndef STORY_DATA_H\n#define STORY_DATA_H\n\n#include <stdint.h>\n\n")
    f.write(f'#define STORY_NAME "{story_name}"\n')
    f.write(f"#define STORY_LEN {len(data)}U\n")
    f.write(f"#define STORY_DYN_LEN {staticmem_addr}U\n\n")
    emit_array(f, "static uint8_t", "g_story_buf", data)
    emit_array(f, "static const uint8_t", "g_story_dyn_init", data[:staticmem_addr])
    f.write("#endif /* STORY_DATA_H */\n")
PYEOF

CFLAGS=(
	-march="${TARGET_MARCH}"
	-mabi=ilp32
	"${OPT_LEVEL}"
	-ffunction-sections
	-fdata-sections
	"-D${TARGET_MACRO}"
	"-I$SCRIPT_DIR"
	"-I$OUT_DIR"
	"-I$MZ_DIR"
	"-I$BSP_DIR/../include"
	"-I$PROGRAMS_DIR/lib/include"
)

SRCS=(
	"$SCRIPT_DIR/main.c"
	"$BSP_DIR/hal.c"
	"$PROGRAMS_DIR/lib/syscalls.c"
	"$PROGRAMS_DIR/lib/gfx.c"
	"$PROGRAMS_DIR/lib/font5x7.c"
)

OBJS=()
echo "=================================================="
echo " Building MojoZork (Z-Machine v3)"
echo " Story:  $STORY_BASENAME"
echo " ISA:    ${TARGET_MARCH}"
echo " Opt:    ${OPT_LEVEL}"
echo " Output: ${OUT_DIR}"
echo "=================================================="

for src in "${SRCS[@]}"; do
	obj="$OUT_DIR/$(basename "${src%.c}").o"
	echo "[CC] $src"
	"${PREFIX}gcc" -c "${CFLAGS[@]}" "$src" -o "$obj"
	OBJS+=("$obj")
done

echo "[AS] $SCRIPT_DIR/trap.S"
"${PREFIX}as" -march="${TARGET_MARCH}" -mabi=ilp32 "$SCRIPT_DIR/trap.S" -o "$OUT_DIR/trap.o"
OBJS+=("$OUT_DIR/trap.o")

echo "[AS] $BSP_DIR/boot.s"
"${PREFIX}as" -march="${TARGET_MARCH}" -mabi=ilp32 "$BSP_DIR/boot.s" -o "$OUT_DIR/boot.o"
OBJS+=("$OUT_DIR/boot.o")

echo "[LD] $OUT_DIR/program.elf"
"${PREFIX}gcc" -march="${TARGET_MARCH}" -mabi=ilp32 -T "$BSP_DIR/linker.ld" \
	--specs=nano.specs -nostartfiles -Wl,-m,elf32lriscv -Wl,--gc-sections \
	"${OBJS[@]}" -lc -lm -lgcc -o "$OUT_DIR/program.elf"

"${PREFIX}objcopy" -O binary "$OUT_DIR/program.elf" "$OUT_DIR/program.bin"
"$PYTHON_BIN" "$PROGRAMS_DIR/tools/bin2hex.py" --addr "$WOZMON_ADDR" "$OUT_DIR/program.bin" "$OUT_DIR/program.hex"
"${PREFIX}size" "$OUT_DIR/program.elf"
echo "Upload: python3 tools/upload.py out/multi_cycle/mojozork/program.bin --port /dev/ttyUSB1 --monitor"
