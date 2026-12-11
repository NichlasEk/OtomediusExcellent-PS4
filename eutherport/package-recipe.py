#!/usr/bin/env python3
"""Create a zero-copyright game.recipe by stripping eboot.bin out of a reference PS4 PKG."""
import argparse
import hashlib
import hmac
import mmap
from pathlib import Path
import struct
import tempfile

from cryptography.hazmat.primitives.ciphers import Cipher, algorithms, modes


def prepare(pkg: Path, eboot: Path, output: Path):
    with pkg.open("rb") as source, mmap.mmap(source.fileno(), 0, access=mmap.ACCESS_READ) as data:
        pfs = struct.unpack_from(">Q", data, 0x410)[0]
        if not 0 < pfs < len(data) or (len(data) - pfs) % 4096:
            raise ValueError("Invalid PFS geometry")
        sha = lambda value: hashlib.sha256(value).digest()
        entry_key = sha(sha(struct.pack(">I", 1)) + sha(data[64:112]) + b"0" * 32)
        aes = hmac.digest(entry_key, struct.pack("<I", 1) + data[pfs + 0x370 : pfs + 0x380], "sha256")
        key = aes[16:] + aes[:16]
        size = eboot.stat().st_size
        with tempfile.TemporaryFile(dir=output.parent) as plain, eboot.open("rb") as executable:
            for pos in range(pfs, len(data), 4096):
                sector = ((pos - pfs) // 4096).to_bytes(16, "little")
                decrypt = Cipher(algorithms.AES(key), modes.XTS(sector)).decryptor()
                plain.write(decrypt.update(data[pos : pos + 4096]) + decrypt.finalize())
            plain.flush()
            with mmap.mmap(plain.fileno(), 0, access=mmap.ACCESS_READ) as image:
                first = executable.read(65536)
                start = image.find(first)
                if len(first) != 65536 or start < 0 or start % 4096 or image.find(first, start + 1) >= 0:
                    raise ValueError("Cannot isolate eboot.bin in package")
                executable.seek(0)
                for offset in range(0, size, 1 << 20):
                    block = executable.read(1 << 20)
                    if block != image[start + offset : start + offset + len(block)]:
                        raise ValueError("Fragmented eboot.bin in package")
                end = (start + size + 4095) & ~4095
                if any(image[start + size : end]):
                    raise ValueError("Nonzero sector padding after eboot.bin")
        prefix = pfs + start
        output.parent.mkdir(parents=True, exist_ok=True)
        with output.open("wb") as out:
            out.write(b"OTOMPKG1" + struct.pack("<QQQQ", len(data), pfs, prefix, size))
            out.write(sha(data) + key)
            out.write(data[:prefix])
            out.write(data[pfs + end :])
        print(f"Wrote {output} ({output.stat().st_size:,} bytes; stripped {size:,} byte eboot.bin)")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("pkg", "eboot", "output"):
        parser.add_argument(name, type=Path)
    args = parser.parse_args()
    prepare(args.pkg, args.eboot, args.output)
