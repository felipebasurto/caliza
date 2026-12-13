"""Generate small ISO9660 media, never using a real game or BIOS."""

from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import zlib


def record(lba, length, name, directory=False):
    entry = bytearray((34 + len(name)) & ~1)
    entry[0] = len(entry)
    struct.pack_into("<I", entry, 2, lba)
    struct.pack_into(">I", entry, 6, lba)
    struct.pack_into("<I", entry, 10, length)
    struct.pack_into(">I", entry, 14, length)
    entry[25] = 2 if directory else 0
    entry[28] = entry[31] = 1
    entry[32] = len(name)
    entry[33:33 + len(name)] = name
    return entry


def image(stride, payload, prefix, pvd=16, count=192, layer=0):
    data = bytearray(prefix + stride * count)
    for index in range(count):
        start = prefix + index * stride
        sector = memoryview(data)[start:start + stride]
        if stride >= 2352:
            sector[1:11] = b"\xff" * 10
            sector[15] = 1 if payload == 16 else 2
        if stride == 2448:
            sector[2352:] = bytes(range(96))
        body = sector[payload:payload + 2048]
        if index == pvd or (layer and index == layer):
            body[:7] = b"\x01CD001\x01"
            struct.pack_into("<I", body, 80, layer or count)
            struct.pack_into(">I", body, 84, layer or count)
            body[156:190] = record(18, 4096 if layer else 2048, b"\0", True)
        elif index == 16:
            body[:7] = b"\x00CD001\x01"
        elif index == 18:
            entry = record(20, len(cnf), b"SYSTEM.CNF;1") + record(55, 20017, b"SCES_542.06;1")
            body[:len(entry)] = entry
        elif index == 20:
            body[:len(cnf)] = cnf
        else:
            body[:] = bytes((index + i * 17) % 256 for i in range(256)) * 8
            if index == 55:
                # Generated little-endian MIPS ELF32. Exercise the production
                # loader and CRC selection, without needing to execute the image.
                struct.pack_into("<16sHHIIIIIHHHHHH", body, 0, b"\x7fELF\x01\x01\x01", 2, 8, 1,
                                 0x100000, 52, 0, 0x20924001, 52, 32, 1, 0, 0, 0)
                struct.pack_into("<8I", body, 52, 1, 128, 0x100000, 0x100000, 19889, 19889, 5, 128)
    return data


cnf = b"BOOT2 = cdrom0:\\SCES_542.06;1\r\nVER = 1.01\r\nVMODE = PAL\r\n"


def compress(data, lz4=False, damage=False):
    """CSOv1 with four sectors per frame, stored blocks and an unpadded final frame."""
    size = 8192
    frames = (len(data) + size - 1) // size
    result = bytearray(struct.pack("<4sIQIB3x", b"ZISO" if lz4 else b"CISO", 24, len(data), size, 1))
    result.extend(bytes(4 * (frames + 1)))
    for i in range(frames):
        chunk = data[i * size:(i + 1) * size]
        stored = i % 7 == 0
        struct.pack_into("<I", result, 24 + 4 * i, len(result) | (0x80000000 if stored else 0))
        if stored:
            result.extend(chunk)
        elif lz4:
            # One LZ4 literal sequence. A short, but syntactically valid, decode
            # must not expose the preceding frame's data in the rest of the block.
            if damage and i == frames - 1:
                chunk = chunk[:128]
            full, rest = divmod(len(chunk) - 15, 255)
            result.extend(b"\xf0" + b"\xff" * full + bytes([rest]) + chunk)
        else:
            coder = zlib.compressobj(wbits=-15)
            result.extend(coder.compress(chunk) + coder.flush())
    struct.pack_into("<I", result, 24 + 4 * frames, len(result))
    return result


def main():
    failed = []
    binary = Path(sys.argv[1]).resolve()
    with tempfile.TemporaryDirectory(prefix="caliza-disc-") as temp:
        folder = Path(temp)

        def check(path, original, stride, payload, prefix, layer=0, damage=False):
            result = subprocess.run([binary, path, original, str(stride), str(payload), str(prefix),
                                     str(layer), str(int(damage))],
                                    cwd=folder, capture_output=True, text=True, timeout=15)
            print(result.stdout.rstrip())
            if result.returncode:
                failed.append(path.name)
                print("\n".join(dict.fromkeys(result.stderr.splitlines())), file=sys.stderr)

        for stride, payload, prefix, pvd in [
            (2048, 0, 0, 16), (2336, 8, 0, 16), (2352, 24, 0, 16),
            (2352, 16, 0, 16), (2448, 16, 0, 16), (2448, 24, 0, 16),
            (2048, 0, 150 * 2048, 16), (2352, 24, 150 * 2048, 16),
            (2352, 16, 150 * 2352, 16), (2048, 0, 0, 17),
        ]:
            name = f"disc-{stride}-{payload}-{prefix}-{pvd}"
            ext = "iso" if stride == 2048 else "mdf" if stride == 2448 else "bin"
            path = folder / f"{name}.{ext}"
            path.write_bytes(image(stride, payload, prefix, pvd))
            check(path, path, stride, payload, prefix)
            if stride in (2048, 2352) and prefix in (0, 150 * stride) and shutil.which("chdman"):
                cue = folder / f"{name}.cue"
                pregap = "    INDEX 00 00:00:00\n    INDEX 01 00:02:00" if prefix else "    INDEX 01 00:00:00"
                cue.write_text(f'FILE "{path.name}" BINARY\n  TRACK 01 MODE{2 if payload == 24 else 1}/{stride}\n{pregap}\n')
                chd = folder / f"{name}.chd"
                subprocess.run(["chdman", "createcd", "-i", cue, "-o", chd, "-c", "cdzl"],
                               cwd=folder, check=True, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
                check(chd, path, stride, payload, prefix)

        if shutil.which("chdman"):
            for stored in (True, False):
                prefix = 75 * 2352 if stored else 0
                track = folder / ("stored.bin" if stored else "virtual.bin")
                track.write_bytes(image(2352, 16, prefix))
                cue = track.with_suffix(".cue")
                gap = "INDEX 00 00:00:00\n    INDEX 01 00:01:00" if stored else "PREGAP 00:01:00\n    INDEX 01 00:00:00"
                cue.write_text(f'FILE "{track.name}" BINARY\n  TRACK 01 MODE1/2352\n    {gap}\n')
                chd = track.with_suffix(".chd")
                subprocess.run(["chdman", "createcd", "-i", cue, "-o", chd, "-c", "cdzl"],
                               cwd=folder, check=True, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
                check(chd, track, 2352, 16, prefix)

        dvd = folder / "dual.iso"
        dvd.write_bytes(image(2048, 0, 0, pvd=17, layer=96))
        check(dvd, dvd, 2048, 0, 0, layer=96)
        if shutil.which("chdman"):
            chd = folder / "dual.chd"
            subprocess.run(["chdman", "createdvd", "-i", dvd, "-o", chd, "-c", "zlib"],
                           cwd=folder, check=True, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
            check(chd, dvd, 2048, 0, 0, layer=96)
            child = folder / "child.iso"
            child_data = bytearray(dvd.read_bytes())
            child_data[60 * 2048 + 50] ^= 0xff
            child.write_bytes(child_data)
            delta = folder / "child.chd"
            subprocess.run(["chdman", "createdvd", "-i", child, "-op", chd, "-o", delta, "-c", "zlib"],
                           cwd=folder, check=True, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
            check(delta, child, 2048, 0, 0, layer=96)

        for stride, payload in [(2048, 0), (2352, 16)]:
            raw = folder / f"source-{stride}.bin"
            raw.write_bytes(image(stride, payload, 0, count=191))
            for ext in ["cso", "zso"]:
                path = raw.with_suffix("." + ext)
                path.write_bytes(compress(raw.read_bytes(), ext == "zso"))
                check(path, raw, stride, payload, 0)
        damaged = folder / "short.zso"
        damaged.write_bytes(compress(raw.read_bytes(), lz4=True, damage=True))
        check(damaged, raw, stride, payload, 0, damage=True)

        first, second = folder / "first.cso", folder / "second.iso"
        first.write_bytes(compress(image(2352, 16, 0).replace(b"SCES_542.06", b"SLUS_213.89")))
        second.write_bytes(dvd.read_bytes().replace(b"SCES_542.06", b"SLUS_214.17"))
        subprocess.run([binary, "--swap", first, second, folder / "absent.iso"],
                       cwd=folder, check=True, timeout=15)
    if failed:
        sys.exit(f"Disc I/O failed: {', '.join(failed)}")


if __name__ == "__main__":
    main()
