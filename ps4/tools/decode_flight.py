#!/usr/bin/env python3
"""Decode RADV/GNM flight-recorder binary dumps (IBRC records from /data/caliza/gpu/flight/)."""

from __future__ import annotations

import argparse
import struct
import sys

MAGIC_IBRC = 0x43524249  # 'IBRC'

PM4_OPS = {
    0x10: "NOP",
    0x12: "CLEAR_STATE",
    0x13: "INDEX_BUFFER_SIZE",
    0x15: "DISPATCH_DIRECT",
    0x16: "DISPATCH_INDIRECT",
    0x22: "COND_EXEC",
    0x24: "DRAW_INDIRECT",
    0x25: "DRAW_INDEX_INDIRECT",
    0x26: "INDEX_BASE",
    0x27: "DRAW_INDEX_2",
    0x28: "CONTEXT_CONTROL",
    0x2A: "INDEX_TYPE",
    0x2C: "DRAW_INDIRECT_MULTI",
    0x2D: "DRAW_INDEX_AUTO",
    0x2E: "DRAW_INDEX_MULTI_AUTO",
    0x2F: "NUM_INSTANCES",
    0x33: "INDIRECT_BUFFER_CONST",
    0x35: "DRAW_INDEX_OFFSET_2",
    0x37: "WRITE_DATA",
    0x38: "DRAW_INDEX_INDIRECT_MULTI",
    0x3B: "PFP_SYNC_ME",
    0x3C: "WAIT_REG_MEM",
    0x3F: "INDIRECT_BUFFER",
    0x40: "COPY_DATA",
    0x41: "CP_DMA",
    0x43: "SURFACE_SYNC",
    0x46: "EVENT_WRITE",
    0x47: "EVENT_WRITE_EOP",
    0x49: "RELEASE_MEM",
    0x50: "DMA_DATA",
    0x5F: "LOAD_CONFIG_REG",
    0x61: "LOAD_CONTEXT_REG",
    0x68: "SET_CONFIG_REG",
    0x69: "SET_CONTEXT_REG",
    0x6A: "SET_CONTEXT_REG_INDIRECT",
    0x76: "SET_SH_REG",
    0x79: "SET_UCONFIG_REG",
    0x80: "LOAD_SH_REG",
}

DRAW_OPS = {0x15, 0x16, 0x24, 0x25, 0x27, 0x2C, 0x2D, 0x2E, 0x35, 0x38}

GFX7_REGS = {
    0x28040: "DB_Z_INFO",
    0x28048: "DB_Z_READ_BASE",
    0x28810: "PA_CL_CLIP_CNTL",
    0x28814: "PA_SU_SC_MODE_CNTL",
    0x28A00: "PA_SU_POINT_SIZE",
    0x28A40: "VGT_GS_MODE",
    0x28A4C: "PA_SC_MODE_CNTL_1",
    0x28A54: "VGT_GS_PER_ES",
    0x28A58: "VGT_ES_PER_GS",
    0x28A5C: "VGT_GS_PER_VS",
    0x28A60: "VGT_GSVS_RING_OFFSET_3",
    0x28A64: "VGT_GSVS_RING_OFFSET_1",
    0x28A68: "VGT_GSVS_RING_OFFSET_2",
    0x28A6C: "VGT_GS_OUT_PRIM_TYPE",
    0x28A84: "VGT_PRIMITIVEID_EN",
    0x28A94: "VGT_MULTI_PRIM_IB_RESET_EN",
    0x28AA8: "IA_MULTI_VGT_PARAM",
    0x28AAC: "VGT_ESGS_RING_ITEMSIZE",
    0x28AB0: "VGT_GSVS_RING_ITEMSIZE",
    0x28B38: "VGT_GS_MAX_VERT_OUT",
    0x28B48: "VGT_STRMOUT_CONFIG",
    0x28B54: "VGT_SHADER_STAGES_EN",
    0x28B5C: "VGT_GS_VERT_ITEMSIZE",
    0x28B90: "VGT_GS_INSTANCE_CNT",
    0x28C60: "CB_COLOR0_BASE",
    0x28C70: "CB_COLOR0_INFO",
    0x30908: "VGT_PRIMITIVE_TYPE",
    0xB020: "SPI_SHADER_PGM_LO_PS",
    0xB120: "SPI_SHADER_PGM_LO_VS",
    0xB220: "SPI_SHADER_PGM_LO_GS",
    0xB224: "SPI_SHADER_PGM_HI_GS",
    0xB320: "SPI_SHADER_PGM_LO_ES",
}


def iter_records(data: bytes):
    at = 0
    while at + 32 <= len(data):
        magic, depth, seq, va, num_dw, top = struct.unpack_from("<IIQQII", data, at)
        if magic != MAGIC_IBRC:
            break
        if at + 32 + 4 * num_dw > len(data):
            break
        dws = struct.unpack_from(f"<{num_dw}I", data, at + 32)
        yield depth, seq, va, dws, top
        at += 32 + 4 * num_dw


def iter_packets(dws: tuple[int, ...]):
    i = 0
    while i < len(dws):
        hdr = dws[i]
        pkt_type = hdr >> 30
        if pkt_type == 2:
            i += 1
            continue
        if pkt_type != 3:
            yield i, None, [hdr]
            i += 1
            continue
        op = (hdr >> 8) & 0xFF
        body_len = ((hdr >> 16) & 0x3FFF) + 1
        yield i, op, list(dws[i + 1 : i + 1 + body_len])
        i += 1 + body_len


def describe_packet(op: int | None, body: list[int]) -> str:
    if op is None:
        return f"raw {body[0]:#x}"
    name = PM4_OPS.get(op, f"OP_{op:#x}")
    base = {0x68: 0x8000, 0x69: 0x28000, 0x76: 0xB000, 0x79: 0x30000}.get(op)
    if base is not None and body:
        start = base + (body[0] & 0xFFFF) * 4
        regs = [f"{GFX7_REGS.get(start + 4 * k, hex(start + 4 * k))}={v:#x}" for k, v in enumerate(body[1:])]
        return f"{name} {' '.join(regs)}"
    preview = " ".join(f"{v:#x}" for v in body[:8])
    suffix = " ..." if len(body) > 8 else ""
    return f"{name} {preview}{suffix}".strip()


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(description="Decode Caliza RADV PS4 flight recorder dumps.")
    parser.add_argument("path", help="Path to hang-N.bin / ib-N.bin")
    parser.add_argument("--trace", type=int, default=None, help="Optional RADV trace id to center around")
    parser.add_argument("--before", type=int, default=40, help="Packets before trace marker")
    parser.add_argument("--after", type=int, default=15, help="Packets after trace marker")
    args = parser.parse_args(argv)

    with open(args.path, "rb") as fh:
        data = fh.read()

    flat = []
    rec_count = 0
    for r, (depth, seq, va, dws, _top) in enumerate(iter_records(data)):
        rec_count += 1
        for i, op, body in iter_packets(dws):
            flat.append((r, depth, seq, va, i, op, body))

    draws = sum(1 for item in flat if item[5] in DRAW_OPS)
    print(f"records={rec_count} packets={len(flat)} draws={draws}")
    if args.trace is None:
        return 0

    hits = [n for n, item in enumerate(flat) if item[5] == 0x37 and len(item[6]) >= 4 and item[6][3] == args.trace]
    print(f"trace={args.trace} hits={hits}")
    if not hits:
        return 1

    center = hits[-1]
    lo = max(0, center - args.before)
    hi = min(len(flat), center + args.after)
    for n in range(lo, hi):
        r, depth, seq, _va, i, op, body = flat[n]
        mark = ">>" if n == center else (" D" if op in DRAW_OPS else "  ")
        print(f"{mark} rec={r} d{depth} seq={seq} +{i:04x} {describe_packet(op, body)}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
