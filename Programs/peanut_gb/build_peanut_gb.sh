#!/bin/bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PROGRAMS_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"
cd "$PROGRAMS_DIR"

OPT_LEVEL="-O3"
ROM_FILE=""
GAME_CHOICE="skeleton_crew"

while [[ $# -gt 0 ]]; do
	case "$1" in
		--opt)  OPT_LEVEL="$2"; shift 2 ;;
		--rom)  ROM_FILE="$2"; shift 2 ;;
		--game) GAME_CHOICE="$2"; shift 2 ;;
		-h|--help)
			echo "Usage: $0 [--game skeleton_crew|2048] [--rom path/to/game.gb] [--opt -O2|-O3|-Os]"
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

PGB_DIR="$PROGRAMS_DIR/third_party/peanut_gb"
if [ ! -f "$PGB_DIR/peanut_gb.h" ]; then
	echo "Cloning deltabeard/Peanut-GB into $PGB_DIR ..."
	mkdir -p "$PROGRAMS_DIR/third_party"
	git clone --depth 1 https://github.com/deltabeard/Peanut-GB.git "$PGB_DIR"
fi

if [ -z "$ROM_FILE" ]; then
	case "$GAME_CHOICE" in
		skeleton_crew)
			ROM_DIR="$PROGRAMS_DIR/third_party/gb_roms"
			ROM_FILE="$ROM_DIR/skeletoncrew_jam.gb"
			if [ ! -f "$ROM_FILE" ]; then
				echo "Downloading Skeleton Crew RPG ROM into $ROM_FILE ..."
				mkdir -p "$ROM_DIR"
				curl -fsSL "https://raw.githubusercontent.com/gbdev/database/master/entries/staticlinkage__skeleton-crew/skeletoncrew_jam.gb" -o "$ROM_FILE"
			fi
			;;
		2048)
			GB2048_DIR="$PROGRAMS_DIR/third_party/2048-gb"
			if [ ! -f "$GB2048_DIR/2048.gb" ]; then
				echo "Cloning wyattferguson/2048-gb into $GB2048_DIR ..."
				mkdir -p "$PROGRAMS_DIR/third_party"
				git clone --depth 1 https://github.com/wyattferguson/2048-gb.git "$GB2048_DIR"
			fi
			ROM_FILE="$GB2048_DIR/2048.gb"
			;;
		*)
			echo "Error: Unknown --game '$GAME_CHOICE' (expected skeleton_crew or 2048)."
			exit 1
			;;
	esac
fi

if [ ! -f "$ROM_FILE" ]; then
	echo "Error: ROM file '$ROM_FILE' not found."
	exit 1
fi

OUT_DIR="$PROGRAMS_DIR/out/multi_cycle/peanut_gb"
rm -rf "$OUT_DIR"
mkdir -p "$OUT_DIR"

ROM_HDR="$OUT_DIR/gb_rom.h"
ROM_BASENAME="$(basename "$ROM_FILE")"
echo "[GEN] $ROM_HDR <- $ROM_FILE"
"$PYTHON_BIN" - "$ROM_FILE" "$ROM_HDR" "$ROM_BASENAME" <<'PYEOF'
import sys

rom_path, out_path, rom_name = sys.argv[1], sys.argv[2], sys.argv[3]
data = open(rom_path, "rb").read()
if len(data) < 0x150:
    raise SystemExit(f"ROM file {rom_path} is too small ({len(data)} bytes)")
if len(data) > 163840:
    raise SystemExit(
        f"ROM file {rom_path} is {len(data)} bytes, too large for 248 KB BRAM alongside Peanut-GB"
    )

with open(out_path, "w") as f:
    f.write("#ifndef GB_ROM_H\n#define GB_ROM_H\n\n#include <stdint.h>\n\n")
    f.write(f'#define GB_ROM_NAME "{rom_name}"\n')
    f.write(f"#define GB_ROM_LEN {len(data)}U\n\n")
    f.write(f"static const uint8_t g_gb_rom[{len(data)}] = {{\n")
    for i in range(0, len(data), 16):
        chunk = ", ".join(f"0x{b:02X}" for b in data[i:i+16])
        f.write(f"    {chunk},\n")
    f.write("};\n\n#endif /* GB_ROM_H */\n")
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
	"-I$PGB_DIR"
	"-I$BSP_DIR/../include"
	"-I$PROGRAMS_DIR/lib/include"
)

SRCS=(
	"$SCRIPT_DIR/main.c"
	"$BSP_DIR/hal.c"
	"$PROGRAMS_DIR/lib/syscalls.c"
	"$PROGRAMS_DIR/lib/gfx.c"
	"$PROGRAMS_DIR/lib/font5x7.c"
	"$PROGRAMS_DIR/lib/fmt.c"
)

OBJS=()
echo "=================================================="
echo " Building Peanut-GB Game Boy Emulator"
echo " ROM:    $ROM_BASENAME"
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
echo "Upload: python3 tools/upload.py out/multi_cycle/peanut_gb/program.bin --port /dev/ttyUSB1 --monitor"
