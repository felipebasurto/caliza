#!/usr/bin/env python3
"""Restore the PT_GNU_RELRO memory-size padding that OpenOrbis create-fself expects.

Newer lld does not add that padding when a linker script has SECTIONS commands. The padding is
zero-filled memory, not file content; without it PacBrew's create-fself can duplicate the RW PT_LOAD,
which the PS4 rejects with CE-41839-5.
"""
from __future__ import annotations

import argparse
import pathlib
import struct
import sys

PT_GNU_RELRO = 0x6474E552


def fail(message: str) -> None:
    raise SystemExit(f"pad_relro: {message}")


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("elf", type=pathlib.Path)
    parser.add_argument("--page-size", type=lambda value: int(value, 0), default=0x1000)
    args = parser.parse_args()

    path = args.elf
    data = bytearray(path.read_bytes())
    if len(data) < 64 or data[:4] != b"\x7fELF":
        fail(f"not an ELF file: {path}")
    if data[4] != 2 or data[5] != 1:
        fail("only 64-bit little-endian ELF files are supported")

    phoff = struct.unpack_from("<Q", data, 0x20)[0]
    phentsize = struct.unpack_from("<H", data, 0x36)[0]
    phnum = struct.unpack_from("<H", data, 0x38)[0]
    if phentsize < 56:
        fail(f"unexpected program-header entry size: {phentsize}")
    if phoff + phentsize * phnum > len(data):
        fail("program-header table extends past the end of the file")

    page = args.page_size
    if page <= 0 or page & (page - 1):
        fail(f"page size must be a power of two: {page:#x}")

    relro_count = 0
    changed = 0
    for index in range(phnum):
        entry = phoff + index * phentsize
        ptype = struct.unpack_from("<I", data, entry)[0]
        if ptype != PT_GNU_RELRO:
            continue
        relro_count += 1
        offset = struct.unpack_from("<Q", data, entry + 8)[0]
        filesz = struct.unpack_from("<Q", data, entry + 32)[0]
        memsz = struct.unpack_from("<Q", data, entry + 40)[0]
        if memsz < filesz:
            fail(f"PT_GNU_RELRO memory size is smaller than its file size ({memsz:#x} < {filesz:#x})")
        rounded_memsz = ((offset + memsz + page - 1) // page * page) - offset
        if rounded_memsz < memsz:
            fail("PT_GNU_RELRO memory-size calculation overflowed")
        if rounded_memsz != memsz:
            struct.pack_into("<Q", data, entry + 40, rounded_memsz)
            changed += 1

    if relro_count != 1:
        fail(f"expected exactly one PT_GNU_RELRO segment, found {relro_count}")
    if changed:
        path.write_bytes(data)
    print(f"pad_relro: {path}: RELRO end padded to {page:#x}" if changed else f"pad_relro: {path}: already padded")
    return 0


if __name__ == "__main__":
    sys.exit(main())
