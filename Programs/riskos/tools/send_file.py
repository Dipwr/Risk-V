#!/usr/bin/env python3
"""Send a local file to a running RiskOS instance waiting in `rx <path>`."""
import argparse
import struct
import sys
import zlib
import serial

PROTO_ACK = 0x06
PROTO_NAK = 0x15


def read_ack(ser: serial.Serial, stage: str) -> None:
    resp = ser.read(1)
    if len(resp) != 1:
        raise RuntimeError(f"{stage}: timed out waiting for RiskOS ACK/NAK")
    if resp[0] == PROTO_ACK:
        return
    if resp[0] == PROTO_NAK:
        err = ser.read(1)
        ch = chr(err[0]) if len(err) == 1 else "?"
        raise RuntimeError(f"{stage}: RiskOS returned NAK ('{ch}')")
    raise RuntimeError(f"{stage}: unexpected byte 0x{resp[0]:02X}")


def main() -> int:
    parser = argparse.ArgumentParser(description="Send a file to RiskOS `rx <path>` over UART.")
    parser.add_argument("file", help="Local file to send")
    parser.add_argument("--port", default="/dev/ttyUSB1", help="Serial port (default: /dev/ttyUSB1)")
    parser.add_argument("--baud", type=int, default=115200, help="Baud rate (default: 115200)")
    parser.add_argument("--timeout", type=float, default=5.0, help="Serial timeout in seconds")
    args = parser.parse_args()

    with open(args.file, "rb") as f:
        data = f.read()

    crc = zlib.crc32(data) & 0xFFFFFFFF
    header = b"RVFX" + struct.pack("<II", len(data), crc)

    with serial.Serial(args.port, args.baud, timeout=args.timeout) as ser:
        ser.reset_input_buffer()
        ser.write(header)
        ser.flush()
        read_ack(ser, "Header")

        chunk_size = 128
        for i in range(0, len(data), chunk_size):
            ser.write(data[i : i + chunk_size])
            ser.flush()
            pct = (min(i + chunk_size, len(data)) * 100) // max(1, len(data))
            sys.stdout.write(f"\r[SEND] {min(i + chunk_size, len(data))}/{len(data)} bytes ({pct}%)")
            sys.stdout.flush()
        print()
        read_ack(ser, "Payload")
        print(f"[SEND] Transfer complete (CRC32=0x{crc:08X})")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
