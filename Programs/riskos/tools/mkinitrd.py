#!/usr/bin/env python3
"""Pack a staging directory into a RiskOS initrd C source file."""
import argparse
import os
import struct


RKRD_MAGIC = b"RKRD"
TYPE_FILE = 1
TYPE_DIR = 2


def main() -> int:
    parser = argparse.ArgumentParser(description="Generate initrd_data.c from a directory tree.")
    parser.add_argument("src_dir", help="Staging rootfs directory")
    parser.add_argument("out_c", help="Output C file path")
    args = parser.parse_args()

    src_root = os.path.abspath(args.src_dir)
    entries = []

    for dirpath, dirnames, filenames in os.walk(src_root):
        dirnames.sort()
        filenames.sort()
        rel_dir = os.path.relpath(dirpath, src_root)
        if rel_dir != ".":
            unix_dir = "/" + rel_dir.replace(os.sep, "/")
            entries.append((TYPE_DIR, unix_dir, b""))
        for fname in filenames:
            full_path = os.path.join(dirpath, fname)
            rel_file = os.path.relpath(full_path, src_root)
            unix_file = "/" + rel_file.replace(os.sep, "/")
            with open(full_path, "rb") as f:
                data = f.read()
            entries.append((TYPE_FILE, unix_file, data))

    blob = bytearray()
    blob.extend(RKRD_MAGIC)
    blob.extend(struct.pack("<I", len(entries)))

    for etype, path, data in entries:
        path_bytes = path.encode("utf-8")
        if len(path_bytes) > 250:
            raise ValueError(f"Path too long for initrd: {path}")
        blob.extend(struct.pack("<BBHI", etype, len(path_bytes), 0, len(data)))
        blob.extend(path_bytes)
        blob.extend(data)
        while len(blob) % 4 != 0:
            blob.append(0)

    with open(args.out_c, "w", encoding="utf-8") as f:
        f.write("#include <stdint.h>\n\n")
        f.write(f"const uint32_t initrd_size = {len(blob)}U;\n")
        f.write("const uint8_t initrd_data[] = {\n")
        for i in range(0, len(blob), 16):
            chunk = blob[i : i + 16]
            hex_bytes = ", ".join(f"0x{b:02x}" for b in chunk)
            f.write(f"    {hex_bytes},\n")
        f.write("};\n")

    print(f"[INITRD] Packed {len(entries)} entries ({len(blob)} bytes) -> {args.out_c}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
