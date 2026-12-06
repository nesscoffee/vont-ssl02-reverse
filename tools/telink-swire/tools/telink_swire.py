#!/usr/bin/env python3
"""Host helper for the ESP32 Telink SWire adapter."""

from __future__ import annotations

import argparse
import sys
import time
from pathlib import Path

try:
    import serial
except ImportError as exc:  # pragma: no cover - user environment check
    raise SystemExit("Install pyserial first: python -m pip install pyserial") from exc


PROMPT = b"> "


class Adapter:
    def __init__(self, port: str, baud: int, timeout: float) -> None:
        self.serial = serial.Serial(port, baudrate=baud, timeout=timeout)
        time.sleep(0.2)
        self.serial.reset_input_buffer()

    def close(self) -> None:
        self.serial.close()

    def command(self, command: str, timeout: float | None = None) -> list[str]:
        self.serial.write(command.encode("ascii") + b"\n")
        self.serial.flush()

        lines: list[str] = []
        deadline = time.monotonic() + (timeout if timeout is not None else self.serial.timeout)
        while time.monotonic() < deadline:
            raw = self.serial.readline()
            if not raw:
                continue
            line = raw.decode("ascii", errors="replace").strip()
            while line.startswith(">"):
                line = line[1:].strip()
            if not line:
                continue
            if line == command:
                continue
            if line:
                lines.append(line)
            if line.startswith(("OK", "ERR", "DATA")):
                break
        return lines

    def expect_ok(self, command: str, timeout: float | None = None) -> None:
        lines = self.command(command, timeout=timeout)
        if not lines or not lines[-1].startswith("OK"):
            raise RuntimeError(f"{command!r} failed: {lines}")

    def read_data(self, command: str, timeout: float | None = None) -> bytes:
        lines = self.command(command, timeout=timeout)
        for line in reversed(lines):
            if line.startswith("DATA"):
                parts = line.split()[1:]
                return bytes(int(part, 16) for part in parts)
        raise RuntimeError(f"{command!r} did not return DATA: {lines}")


def hex_bytes(data: bytes) -> str:
    return " ".join(f"{byte:02X}" for byte in data)


def command_bytes(data: bytes) -> str:
    return " ".join(f"0x{byte:02X}" for byte in data)


def flash_size_from_jedec_id(jedec_id: bytes) -> int:
    if len(jedec_id) < 3:
        raise RuntimeError(f"Short JEDEC ID: {hex_bytes(jedec_id)}")

    capacity = jedec_id[2]
    if capacity < 16 or capacity > 31:
        raise RuntimeError(f"Unsupported flash capacity byte 0x{capacity:02X} in JEDEC ID {hex_bytes(jedec_id)}")

    return 1 << capacity


def run_raw(args: argparse.Namespace) -> None:
    adapter = Adapter(args.port, args.baud, args.timeout)
    try:
        for command in args.command:
            for line in adapter.command(command):
                print(line)
    finally:
        adapter.close()


def run_write(args: argparse.Namespace) -> None:
    data = Path(args.input).read_bytes()
    adapter = Adapter(args.port, args.baud, args.timeout)
    try:
        if args.reset:
            adapter.expect_ok(f"reset {args.reset}")
        if args.break_us:
            adapter.expect_ok(f"break {args.break_us}")

        for offset in range(0, len(data), args.chunk):
            chunk = data[offset : offset + args.chunk]
            adapter.expect_ok(f"write {command_bytes(chunk)}")
            print(f"wrote {offset + len(chunk)}/{len(data)} bytes")
    finally:
        adapter.close()


def run_read(args: argparse.Namespace) -> None:
    adapter = Adapter(args.port, args.baud, args.timeout)
    try:
        output = bytearray()
        remaining = args.length
        while remaining:
            count = min(args.chunk, remaining)
            output.extend(adapter.read_data(f"read {count}"))
            remaining -= count
        Path(args.output).write_bytes(output)
        print(f"read {len(output)} bytes to {args.output}")
    finally:
        adapter.close()


def prepare_target(adapter: Adapter, args: argparse.Namespace) -> None:
    adapter.expect_ok(f"chip {args.chip}")
    if args.reset and args.cpu_stop:
        adapter.expect_ok(f"activate {args.reset} {args.activate_ms}")
    elif args.reset:
        adapter.expect_ok(f"reset {args.reset}")
    elif args.cpu_stop:
        adapter.expect_ok("cpu stop")


def run_flash_id(args: argparse.Namespace) -> None:
    adapter = Adapter(args.port, args.baud, args.timeout)
    try:
        prepare_target(adapter, args)
        print(hex_bytes(adapter.read_data("flash id")))
    finally:
        adapter.close()


def run_flash_read(args: argparse.Namespace) -> None:
    adapter = Adapter(args.port, args.baud, args.timeout)
    try:
        prepare_target(adapter, args)
        read_flash_range(adapter, args.address, args.length, args.output, args.chunk)
    finally:
        adapter.close()


def read_flash_range(adapter: Adapter, address: int, length: int, output: str, chunk: int) -> None:
    data = bytearray()
    remaining = length
    addr = address
    while remaining:
        count = min(chunk, remaining)
        data.extend(adapter.read_data(f"flash read 0x{addr:06X} {count}"))
        addr += count
        remaining -= count
        print(f"read {len(data)}/{length} bytes")
    Path(output).write_bytes(data)


def run_flash_dump(args: argparse.Namespace) -> None:
    adapter = Adapter(args.port, args.baud, args.timeout)
    try:
        prepare_target(adapter, args)
        jedec_id = adapter.read_data("flash id")
        size = flash_size_from_jedec_id(jedec_id)
        print(f"JEDEC ID {hex_bytes(jedec_id)} -> {size} bytes")
        read_flash_range(adapter, 0, size, args.output, args.chunk)
    finally:
        adapter.close()


def erase_covered_sectors(adapter: Adapter, start: int, length: int) -> None:
    sector_size = 4096
    first = start & ~(sector_size - 1)
    last = (start + length + sector_size - 1) & ~(sector_size - 1)
    for addr in range(first, last, sector_size):
        adapter.expect_ok(f"flash erase-sector 0x{addr:06X}", timeout=15.0)
        print(f"erased sector 0x{addr:06X}")


def run_flash_write(args: argparse.Namespace) -> None:
    data = Path(args.input).read_bytes()
    adapter = Adapter(args.port, args.baud, args.timeout)
    try:
        prepare_target(adapter, args)
        if not args.verify:
            print("warning: write verification disabled")
        if args.chip_erase:
            adapter.expect_ok("flash erase-chip", timeout=180.0)
            print("erased chip")
        elif args.erase:
            erase_covered_sectors(adapter, args.address, len(data))

        addr = args.address
        for offset in range(0, len(data), args.chunk):
            chunk = data[offset : offset + args.chunk]
            adapter.expect_ok(f"flash write 0x{addr:06X} {command_bytes(chunk)}")
            if args.verify:
                readback = adapter.read_data(f"flash read 0x{addr:06X} {len(chunk)}")
                if readback != chunk:
                    for index, (expected, actual) in enumerate(zip(chunk, readback)):
                        if expected != actual:
                            mismatch = addr + index
                            window_start = max(0, index - 8)
                            window_end = min(len(chunk), index + 8)
                            raise RuntimeError(
                                f"verify failed at 0x{mismatch:06X}: expected 0x{expected:02X}, got 0x{actual:02X}; "
                                f"expected[{window_start}:{window_end}]={hex_bytes(chunk[window_start:window_end])}; "
                                f"actual[{window_start}:{window_end}]={hex_bytes(readback[window_start:window_end])}"
                            )
                    raise RuntimeError(f"verify failed at 0x{addr:06X}: short readback")
            addr += len(chunk)
            print(f"wrote {offset + len(chunk)}/{len(data)} bytes" + (" verified" if args.verify else ""))
    finally:
        adapter.expect_ok("reset 10")
        adapter.close()


def run_flash_erase(args: argparse.Namespace) -> None:
    adapter = Adapter(args.port, args.baud, args.timeout)
    try:
        prepare_target(adapter, args)
        if args.chip_erase:
            adapter.expect_ok("flash erase-chip", timeout=180.0)
            print("erased chip")
        else:
            erase_covered_sectors(adapter, args.address, args.length)
    finally:
        adapter.close()


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", required=True, help="Serial port, for example COM6 or /dev/ttyUSB0")
    parser.add_argument("--baud", type=int, default=115200)
    parser.add_argument("--timeout", type=float, default=5.0)

    sub = parser.add_subparsers(dest="command_name", required=True)

    raw = sub.add_parser("raw", help="Send raw adapter commands")
    raw.add_argument("command", nargs="+")
    raw.set_defaults(func=run_raw)

    write = sub.add_parser("write", help="Stream a file as SWire bytes")
    write.add_argument("input")
    write.add_argument("--chunk", type=int, default=64)
    write.add_argument("--reset", type=int, default=10, help="Reset low time in ms, 0 disables")
    write.add_argument("--break-us", type=int, default=200)
    write.set_defaults(func=run_write)

    read = sub.add_parser("read", help="Read SWire bytes to a file")
    read.add_argument("length", type=int)
    read.add_argument("output")
    read.add_argument("--chunk", type=int, default=64)
    read.set_defaults(func=run_read)

    flash_parent = argparse.ArgumentParser(add_help=False)
    flash_parent.add_argument("--chip", choices=("tlsr825x", "tlsr826x", "825x", "826x"), default="tlsr825x")
    flash_parent.add_argument("--reset", type=int, default=20, help="Reset low time in ms, 0 disables")
    flash_parent.add_argument("--activate-ms", type=int, default=2000, help="CPU stop activation window after reset")
    flash_parent.add_argument("--cpu-stop", action=argparse.BooleanOptionalAction, default=True)

    flash_id = sub.add_parser("flash-id", parents=[flash_parent], help="Read SPI flash JEDEC ID")
    flash_id.set_defaults(func=run_flash_id)

    flash_read = sub.add_parser("flash-read", parents=[flash_parent], help="Read SPI flash to a file")
    flash_read.add_argument("address", type=lambda value: int(value, 0))
    flash_read.add_argument("length", type=lambda value: int(value, 0))
    flash_read.add_argument("output")
    flash_read.add_argument("--chunk", type=int, default=128)
    flash_read.set_defaults(func=run_flash_read)

    flash_dump = sub.add_parser("flash-dump", parents=[flash_parent], help="Read the whole SPI flash to a file")
    flash_dump.add_argument("output")
    flash_dump.add_argument("--chunk", type=int, default=128)
    flash_dump.set_defaults(func=run_flash_dump)

    flash_write = sub.add_parser("flash-write", parents=[flash_parent], help="Write a file to SPI flash")
    flash_write.add_argument("address", type=lambda value: int(value, 0))
    flash_write.add_argument("input")
    flash_write.add_argument("--chunk", type=int, default=128)
    flash_write.add_argument("--erase", action=argparse.BooleanOptionalAction, default=True)
    flash_write.add_argument("--chip-erase", action="store_true", help="Erase the whole flash before writing")
    flash_write.add_argument("--verify", action=argparse.BooleanOptionalAction, default=True)
    flash_write.set_defaults(func=run_flash_write)

    flash_erase = sub.add_parser("flash-erase", parents=[flash_parent], help="Erase SPI flash sectors or chip")
    flash_erase.add_argument("address", type=lambda value: int(value, 0), nargs="?", default=0)
    flash_erase.add_argument("length", type=lambda value: int(value, 0), nargs="?", default=4096)
    flash_erase.add_argument("--chip-erase", action="store_true")
    flash_erase.set_defaults(func=run_flash_erase)

    return parser


def main(argv: list[str]) -> int:
    parser = build_parser()
    args = parser.parse_args(argv)
    try:
        args.func(args)
    except Exception as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
