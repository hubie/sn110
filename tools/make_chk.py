#!/usr/bin/env python3
"""Build a Strand SN110 .chk firmware image with a custom lxnetdmx binary.

Takes the official .chk firmware image as a base, replaces /usr/bin/lxnetdmx
with a custom binary, and produces a new .chk image that can be flashed via
the device's standard flashsw.sh update mechanism.

Usage:
    python3 tools/make_chk.py [--base BASE_CHK] [--firmware FW_BFLT] [--output OUT_CHK]

Defaults:
    --base      dump/official-firmware/sn110-2_6_11.chk
    --firmware  build/sn110dmx.bflt
    --output    build/sn110-custom.chk

The .chk format:
    Offset 0x0000:  4 bytes     Checksum (LE uint32)
    Offset 0x0004:  4092 bytes  Zero padding
    Offset 0x1000:  ~528 KB     Uncompressed ARM kernel
    Offset 0x85000: ~1.2 MB     Gzip-compressed Minix v1 filesystem

The checksum is the sum of all LE uint32 words from byte 4 to EOF,
    skipping any word equal to 0xFFFFFFFF. The device's nodecfg validator
    pre-fills its read buffer with 0xFF and excludes unmodified words,
    which has the side effect of also excluding legitimate 0xFFFFFFFF data.

Copyright (c) 2026 SN110 Open Firmware Contributors
SPDX-License-Identifier: MIT
"""

import argparse
import gzip
import io
import struct
import sys
import zlib

BLOCK_SIZE = 1024
INODE_SIZE = 32
KERNEL_OFFSET = 0x1000     # Offset within .chk file (after 4KB header)
FS_OFFSET = 0x84000        # Offset within payload (kernel end / fs start)
MINIX_MAGIC = 0x138F

SKIP_WORD = 0xFFFFFFFF  # nodecfg skips this value during checksum


def chk_checksum(body):
    """Compute the .chk checksum: sum of LE uint32 words, skipping 0xFFFFFFFF."""
    words = struct.unpack('<' + 'I' * (len(body) // 4), body[:len(body) // 4 * 4])
    return sum(w for w in words if w != SKIP_WORD) & 0xFFFFFFFF


def read_chk(path):
    """Read and parse a .chk firmware image."""
    with open(path, 'rb') as f:
        data = f.read()

    stored_checksum = struct.unpack('<I', data[:4])[0]
    payload = data[KERNEL_OFFSET:]

    # Verify checksum (sum of LE uint32 words, skipping 0xFFFFFFFF)
    computed = chk_checksum(data[4:])
    if computed != stored_checksum:
        print(f"⚠️  Base .chk checksum mismatch: stored=0x{stored_checksum:08X} "
              f"computed=0x{computed:08X}", file=sys.stderr)

    kernel = payload[:FS_OFFSET]
    gz_data = payload[FS_OFFSET:]
    payload_len = len(payload)

    # Decompress filesystem
    dec = zlib.decompressobj(31)  # 31 = gzip format
    fs_bytes = bytearray(dec.decompress(gz_data))

    # Verify Minix magic
    magic = struct.unpack('<H', fs_bytes[0x410:0x412])[0]
    if magic != MINIX_MAGIC:
        print(f"❌ Not a Minix v1 filesystem (magic=0x{magic:04X})", file=sys.stderr)
        sys.exit(1)

    return kernel, fs_bytes, payload_len


def parse_superblock(fs):
    """Parse the Minix v1 superblock."""
    sb = fs[0x400:0x420]
    return {
        'ninodes': struct.unpack('<H', sb[0:2])[0],
        'nzones': struct.unpack('<H', sb[2:4])[0],
        'imap_blocks': struct.unpack('<H', sb[4:6])[0],
        'zmap_blocks': struct.unpack('<H', sb[6:8])[0],
        'firstdatazone': struct.unpack('<H', sb[8:10])[0],
        'log_zone_size': struct.unpack('<H', sb[10:12])[0],
    }


def inode_offset(sb, inum):
    """Calculate byte offset for an inode number (1-based)."""
    inode_table = (2 + sb['imap_blocks'] + sb['zmap_blocks']) * BLOCK_SIZE
    return inode_table + (inum - 1) * INODE_SIZE


def read_inode(fs, sb, inum):
    """Read an inode from the filesystem."""
    off = inode_offset(sb, inum)
    ino = fs[off:off + INODE_SIZE]
    return {
        'mode': struct.unpack('<H', ino[0:2])[0],
        'size': struct.unpack('<I', ino[4:8])[0],
        'zones': [struct.unpack('<H', ino[14 + i * 2:16 + i * 2])[0] for i in range(9)],
        'offset': off,
    }


def read_file_data(fs, inode):
    """Read file contents following zone pointers."""
    data = b''
    remaining = inode['size']

    # Direct zones (0-6)
    for i in range(7):
        if remaining <= 0 or inode['zones'][i] == 0:
            break
        zdata = fs[inode['zones'][i] * BLOCK_SIZE:(inode['zones'][i] + 1) * BLOCK_SIZE]
        take = min(remaining, BLOCK_SIZE)
        data += zdata[:take]
        remaining -= take

    # Indirect zone (7)
    if remaining > 0 and inode['zones'][7]:
        ind = fs[inode['zones'][7] * BLOCK_SIZE:(inode['zones'][7] + 1) * BLOCK_SIZE]
        for i in range(0, BLOCK_SIZE, 2):
            if remaining <= 0:
                break
            zn = struct.unpack('<H', ind[i:i + 2])[0]
            if zn == 0:
                continue
            zdata = fs[zn * BLOCK_SIZE:(zn + 1) * BLOCK_SIZE]
            take = min(remaining, BLOCK_SIZE)
            data += zdata[:take]
            remaining -= take

    return data


def read_dir(fs, sb, inum):
    """Read directory entries, returning {name: inode_number}."""
    inode = read_inode(fs, sb, inum)
    data = read_file_data(fs, inode)
    entries = {}
    for i in range(0, len(data), 32):
        entry_inum = struct.unpack('<H', data[i:i + 2])[0]
        if entry_inum == 0:
            continue
        name = data[i + 2:i + 32].split(b'\x00')[0].decode('ascii', errors='replace')
        if name not in ('.', '..'):
            entries[name] = entry_inum
    return entries


def find_file_inode(fs, sb, path):
    """Navigate path components to find a file's inode number."""
    parts = [p for p in path.split('/') if p]
    inum = 1  # root
    for i, part in enumerate(parts):
        entries = read_dir(fs, sb, inum)
        if part not in entries:
            print(f"❌ Path component '{part}' not found in /{'/'.join(parts[:i])}/",
                  file=sys.stderr)
            sys.exit(1)
        inum = entries[part]
    return inum


def collect_data_zones(fs, inode):
    """Collect all data zone numbers (not the indirect block itself) used by a file."""
    data_zones = []
    ind_block_zone = None

    for i in range(7):
        if inode['zones'][i]:
            data_zones.append(inode['zones'][i])

    if inode['zones'][7]:
        ind_block_zone = inode['zones'][7]
        ind = fs[ind_block_zone * BLOCK_SIZE:(ind_block_zone + 1) * BLOCK_SIZE]
        for i in range(0, BLOCK_SIZE, 2):
            zn = struct.unpack('<H', ind[i:i + 2])[0]
            if zn:
                data_zones.append(zn)

    return data_zones, ind_block_zone


def replace_file(fs, sb, target_inum, new_data):
    """Replace a file's contents in the Minix filesystem (in-place)."""
    inode = read_inode(fs, sb, target_inum)
    data_zones, ind_block_zone = collect_data_zones(fs, inode)

    new_zones_needed = (len(new_data) + BLOCK_SIZE - 1) // BLOCK_SIZE
    if new_zones_needed > len(data_zones):
        print(f"❌ New file needs {new_zones_needed} zones but original only has "
              f"{len(data_zones)} — cannot grow file in-place", file=sys.stderr)
        sys.exit(1)

    # Zero all old data zones
    for zn in data_zones:
        fs[zn * BLOCK_SIZE:(zn + 1) * BLOCK_SIZE] = b'\x00' * BLOCK_SIZE
    if ind_block_zone:
        fs[ind_block_zone * BLOCK_SIZE:(ind_block_zone + 1) * BLOCK_SIZE] = b'\x00' * BLOCK_SIZE

    # Write new data into reused zones
    zones_to_use = data_zones[:new_zones_needed]
    for i, zn in enumerate(zones_to_use):
        start = i * BLOCK_SIZE
        end = min(start + BLOCK_SIZE, len(new_data))
        chunk = new_data[start:end]
        fs[zn * BLOCK_SIZE:zn * BLOCK_SIZE + len(chunk)] = chunk

    # Update inode zone pointers
    ino_off = inode['offset']
    for i in range(7):
        val = zones_to_use[i] if i < len(zones_to_use) else 0
        struct.pack_into('<H', fs, ino_off + 14 + i * 2, val)

    # Indirect zone pointer
    if new_zones_needed > 7:
        struct.pack_into('<H', fs, ino_off + 14 + 7 * 2, ind_block_zone)
        for i in range(BLOCK_SIZE // 2):
            idx = 7 + i
            val = zones_to_use[idx] if idx < len(zones_to_use) else 0
            struct.pack_into('<H', fs, ind_block_zone * BLOCK_SIZE + i * 2, val)
    else:
        struct.pack_into('<H', fs, ino_off + 14 + 7 * 2, 0)

    # Double indirect — clear
    struct.pack_into('<H', fs, ino_off + 14 + 8 * 2, 0)

    # Update file size
    struct.pack_into('<I', fs, ino_off + 4, len(new_data))

    # Update zone bitmap — free unused zones
    zmap_start = (2 + sb['imap_blocks']) * BLOCK_SIZE
    freed = set(data_zones) - set(zones_to_use)
    if new_zones_needed <= 7 and ind_block_zone:
        freed.add(ind_block_zone)
    for zn in freed:
        byte_idx = zn // 8
        bit_pos = zn % 8
        fs[zmap_start + byte_idx] &= ~(1 << bit_pos)

    return len(freed)


def build_chk(kernel, fs_bytes, orig_payload_len):
    """Compress the filesystem and build a .chk image."""
    buf = io.BytesIO()
    with gzip.GzipFile(fileobj=buf, mode='wb', compresslevel=9, mtime=0) as gz:
        gz.write(bytes(fs_bytes))
    compressed_fs = buf.getvalue()

    new_payload = kernel + compressed_fs
    if len(new_payload) < orig_payload_len:
        new_payload += b'\x00' * (orig_payload_len - len(new_payload))
    elif len(new_payload) > orig_payload_len:
        print(f"❌ Payload too large: {len(new_payload)} bytes vs original "
              f"{orig_payload_len} — would overflow flash partition", file=sys.stderr)
        sys.exit(1)

    chk_body = b'\x00' * 4092 + new_payload
    checksum = chk_checksum(chk_body)

    return struct.pack('<I', checksum) + chk_body, checksum


def verify_chk(data):
    """Verify a .chk file's checksum."""
    stored = struct.unpack('<I', data[:4])[0]
    computed = chk_checksum(data[4:])
    return computed == stored, stored, computed


def main():
    parser = argparse.ArgumentParser(
        description='Build a custom SN110 .chk firmware image')
    parser.add_argument('--base', default='dump/official-firmware/sn110-2_6_11.chk',
                        help='Base .chk firmware image (default: dump/official-firmware/sn110-2_6_11.chk)')
    parser.add_argument('--firmware', default='build/sn110dmx.bflt',
                        help='Custom firmware binary (default: build/sn110dmx.bflt)')
    parser.add_argument('--output', default='build/sn110-custom.chk',
                        help='Output .chk file (default: build/sn110-custom.chk)')
    parser.add_argument('--verify-only', action='store_true',
                        help='Only verify the base .chk checksum, then exit')
    args = parser.parse_args()

    if args.verify_only:
        with open(args.base, 'rb') as f:
            data = f.read()
        ok, stored, computed = verify_chk(data)
        status = "✅ PASS" if ok else "❌ FAIL"
        print(f"{status}  stored=0x{stored:08X}  computed=0x{computed:08X}  {args.base}")
        sys.exit(0 if ok else 1)

    # Read base image
    print(f"Reading base image: {args.base}")
    kernel, fs_bytes, payload_len = read_chk(args.base)
    sb = parse_superblock(fs_bytes)
    print(f"  Kernel: {len(kernel)} bytes")
    print(f"  Filesystem: {len(fs_bytes)} bytes ({sb['ninodes']} inodes, {sb['nzones']} zones)")

    # Read new firmware
    with open(args.firmware, 'rb') as f:
        new_fw = f.read()
    print(f"  New firmware: {len(new_fw)} bytes ({args.firmware})")

    # Find and replace lxnetdmx
    target_path = 'usr/bin/lxnetdmx'
    inum = find_file_inode(fs_bytes, sb, target_path)
    orig_inode = read_inode(fs_bytes, sb, inum)
    print(f"  Original /{target_path}: {orig_inode['size']} bytes (inode {inum})")

    freed = replace_file(fs_bytes, sb, inum, new_fw)

    # Verify the replacement
    modified_inode = read_inode(fs_bytes, sb, inum)
    readback = read_file_data(fs_bytes, modified_inode)
    if readback != new_fw:
        print("❌ Filesystem modification verification failed!", file=sys.stderr)
        sys.exit(1)
    print(f"  Replaced: {orig_inode['size']} → {len(new_fw)} bytes (freed {freed} zones)")

    # Build .chk
    chk_data, checksum = build_chk(kernel, fs_bytes, payload_len)

    # Verify our own output
    ok, stored, computed = verify_chk(chk_data)
    if not ok:
        print("❌ Output checksum verification failed!", file=sys.stderr)
        sys.exit(1)

    with open(args.output, 'wb') as f:
        f.write(chk_data)

    print(f"\n✅ {args.output} ({len(chk_data)} bytes, checksum 0x{checksum:08X})")


if __name__ == '__main__':
    main()
