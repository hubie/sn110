#!/usr/bin/env python3
"""Extract the firmware images from a full SN110 flash dump as .chk files.

The 4 MB flash holds two firmware partitions, each a complete .chk image:

    0x000000-0x1DFFFF  blk3  backup image (also holds the bootloader at 0x1000)
    0x1E0000-0x1FFFFF  blk4  factory self-test log
    0x200000-0x3DFFFF  blk5  main image (what flashsw.sh installs)
    0x3E0000-0x3FFFFF  blk6  configuration text

Each extracted image is checked (checksum, kernel version) and written as
sn110-<fs version>-<bank>.chk. Use one as the --base for make_chk.py, so the
custom image keeps the kernel the board actually needs.

Usage:
    python3 tools/extract_chk.py DUMP.bin [--outdir dump/official-firmware]

Copyright (c) 2026 SN110 Open Firmware Contributors
SPDX-License-Identifier: MIT
"""

import argparse
import os
import re
import sys
import zlib

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from make_chk import (MAX_CHK_SIZE, find_fs_offset, kernel_version,  # noqa: E402
                      verify_chk)

FLASH_SIZE = 0x400000
BANKS = (('blk3', 0x000000), ('blk5', 0x200000))


def fs_version(image):
    """Return the firmware version string (e.g. '2.10.5') from the filesystem, if found."""
    try:
        fs = zlib.decompressobj(31).decompress(image[find_fs_offset(image):])
    except (zlib.error, SystemExit):
        return None
    m = re.search(rb'\bv(\d+\.\d+\.\d+)\b', fs)
    return m.group(1).decode() if m else None


def main():
    parser = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    parser.add_argument('dump', help='Full 4 MB flash dump (e.g. from a JTAG dump_image)')
    parser.add_argument('--outdir', default='dump/official-firmware',
                        help='Where to write the .chk files (default: dump/official-firmware)')
    args = parser.parse_args()

    with open(args.dump, 'rb') as f:
        flash = f.read()
    if len(flash) != FLASH_SIZE:
        print(f"❌ Expected a {FLASH_SIZE}-byte dump, got {len(flash)} bytes", file=sys.stderr)
        sys.exit(1)

    os.makedirs(args.outdir, exist_ok=True)
    failures = 0
    for name, base in BANKS:
        # Trailing 0xFF is erased flash, not image data (and the checksum
        # skips 0xFFFFFFFF words), so trimming it does not change the image.
        part = flash[base:base + MAX_CHK_SIZE]
        length = (len(part.rstrip(b'\xff')) + 3) & ~3
        image = part[:length]

        print(f"{name} @ 0x{base:06X}: {length} bytes")
        if length < 0x2000:
            print("  ❌ Empty or erased partition — skipped")
            failures += 1
            continue

        ok, stored, computed = verify_chk(image)
        text, _ = kernel_version(image)
        version = fs_version(image)
        print(f"  Kernel:   {text}")
        print(f"  Firmware: v{version}" if version else "  Firmware: (version string not found)")
        print(f"  Checksum: {'✅ valid' if ok else '❌ INVALID'} "
              f"(stored 0x{stored:08X}, computed 0x{computed:08X})")
        if not ok:
            failures += 1
            continue

        out = os.path.join(args.outdir, f"sn110-{(version or 'unknown').replace('.', '_')}-{name}.chk")
        with open(out, 'wb') as f:
            f.write(image)
        print(f"  ✅ Wrote {out}")

    sys.exit(1 if failures else 0)


if __name__ == '__main__':
    main()
