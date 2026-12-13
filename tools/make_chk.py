#!/usr/bin/env python3
"""Build a Strand SN110 .chk firmware image with a custom lxnetdmx binary.

Takes the official .chk firmware image as a base, replaces /usr/bin/lxnetdmx
with a custom binary, and produces a new .chk image that can be flashed via
the device's standard flashsw.sh update mechanism.

Usage:
    python3 tools/make_chk.py [--base BASE_CHK] [--firmware FW_BFLT] [--output OUT_CHK]
    python3 tools/make_chk.py --info [--base BASE_CHK]
    python3 tools/make_chk.py --verify-only [--base BASE_CHK]
    python3 tools/make_chk.py --check-device IP [--base BASE_CHK]

Defaults:
    --base      dump/official-firmware/sn110-2_10_5.chk
    --firmware  build/sn110dmx.bflt
    --output    build/sn110-custom.chk

The bootloader only checks the .chk checksum, so an image that is valid but
does not run bricks the board until it is recovered over JTAG. Two rules:
  - Only the gzip filesystem may change. The ~41 KB of kernel data after it
    must stay byte-identical (losing it bricked a board on 2026-12-06).
  - As a precaution, the base kernel should not be older than the device's.
    --check-device enforces this; install.sh / restore.sh run it before
    flashing.

The .chk format:
    Offset 0x0000:  4 bytes     Checksum (LE uint32)
    Offset 0x0004:  4092 bytes  Zero padding
    Offset 0x1000:  ~530 KB     Uncompressed ARM kernel code
    Offset varies:  ~1.2 MB     Gzip-compressed Minix v1 filesystem
                                (0x85000 in v2.6.11, 0x86000 in v2.10.5;
                                the kernel loads the ramdisk from a fixed
                                offset, so it must not move)
    After the gzip: ~41 KB      More kernel data, at fixed addresses. It
                                must stay exactly where it is; only the
                                gzip stream may change.

The whole .chk must fit in 0x1E0000 bytes: that is the size of the blk3/blk5
partitions and the amount the bootloader copies into RAM.

The checksum is the sum of all LE uint32 words from byte 4 to EOF,
    skipping any word equal to 0xFFFFFFFF. The device's nodecfg validator
    pre-fills its read buffer with 0xFF and excludes unmodified words,
    which has the side effect of also excluding legitimate 0xFFFFFFFF data.

Copyright (c) 2026 SN110 Open Firmware Contributors
SPDX-License-Identifier: MIT
"""

import argparse
import datetime
import gzip
import io
import os
import re
import socket
import struct
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from kernel_fix import fix_dmx_rx, fix_late_allocs, fix_reset  # noqa: E402
from httpd_fix import fix_httpd_cgi_leak  # noqa: E402
import zlib

DEFAULT_BASE = 'dump/official-firmware/sn110-2_10_5.chk'

# Web UI files installed by --with-web: (destination, source, mode)
WEB_FILES = [
    ('/cgi-bin/cgi_config', 'build/cgi_config.bflt', 0o755),
    ('/etc/ifupdly.sh', 'tools/web/ifupdly.sh', 0o755),
    ('/cgi-bin/cfgget.cgi', 'tools/web/cfgget.cgi', 0o755),
    ('/cgi-bin/cfgpost.cgi', 'tools/web/cfgpost.cgi', 0o755),
    ('/cgi-bin/fwget.cgi', 'tools/web/fwget.cgi', 0o755),
    ('/index.html', 'tools/web/index.html', 0o644),
]

BLOCK_SIZE = 1024
INODE_SIZE = 32
KERNEL_OFFSET = 0x1000     # Offset within .chk file (after 4KB header)
GZIP_MAGIC = b'\x1f\x8b\x08'
MINIX_MAGIC = 0x138F
MAX_CHK_SIZE = 0x1E0000    # blk3/blk5 partition size = bootloader copy length

SKIP_WORD = 0xFFFFFFFF  # nodecfg skips this value during checksum

_VERSION_RE = re.compile(rb'Linux version [^\n\x00]{1,200}')
_BUILD_DATE_RE = re.compile(
    r'#(\d+) \w{3} (\w{3}) +(\d{1,2}) (\d{2}:\d{2}:\d{2}) \w+ (\d{4})')


def chk_checksum(body):
    """Compute the .chk checksum: sum of LE uint32 words, skipping 0xFFFFFFFF."""
    words = struct.unpack('<' + 'I' * (len(body) // 4), body[:len(body) // 4 * 4])
    return sum(w for w in words if w != SKIP_WORD) & 0xFFFFFFFF


def find_fs_offset(data):
    """Return the .chk offset of the gzip-compressed filesystem.

    The kernel ends on a 4 KB boundary and the filesystem starts right after
    it, so only page-aligned offsets are considered (the uncompressed kernel
    could contain the gzip magic bytes by chance).
    """
    for off in range(KERNEL_OFFSET + 0x1000, len(data), 0x1000):
        if data[off:off + 3] == GZIP_MAGIC:
            return off
    print("❌ No gzip-compressed filesystem found in image", file=sys.stderr)
    sys.exit(1)


def kernel_version(data):
    """Return (version_string, build_datetime_or_None) for a .chk image or /proc/version text."""
    if isinstance(data, str):
        data = data.encode('latin1')
    m = _VERSION_RE.search(data)
    if not m:
        return None, None
    text = m.group(0).decode('latin1').strip()
    d = _BUILD_DATE_RE.search(text)
    if not d:
        return text, None
    _, mon, day, hms, year = d.groups()
    built = datetime.datetime.strptime(f"{year} {mon} {day} {hms}", "%Y %b %d %H:%M:%S")
    return text, built


def read_device_version(ip, timeout=10):
    """Read /proc/version from a running SN110 over telnet (no login required)."""
    s = socket.create_connection((ip, 23), timeout=timeout)
    s.settimeout(0.3)

    def pump(seconds):
        out = b''
        end = time.time() + seconds
        while time.time() < end:
            try:
                b = s.recv(4096)
            except socket.timeout:
                continue
            if not b:
                break
            i = 0
            while i < len(b):
                # Refuse every telnet option the server offers
                if b[i] == 255 and i + 2 < len(b) and b[i + 1] in (251, 252, 253, 254):
                    reply = 254 if b[i + 1] in (251, 252) else 252
                    s.sendall(bytes([255, reply, b[i + 2]]))
                    i += 3
                else:
                    out += bytes([b[i]])
                    i += 1
        return out

    try:
        pump(2)
        s.sendall(b'cat /proc/version\r\n')
        return pump(3).decode('latin1')
    finally:
        s.close()


def check_device(ip, base_path):
    """Fail unless the image's kernel is at least as new as the device's.

    The one exception is a kernel from a tested base image (TESTED_BASES):
    that kernel has run on this hardware, so it may replace a newer one.
    This is how a node that runs Strand v2.10.7 gets the open firmware
    built on v2.10.5, the image in its backup bank.
    """
    with open(base_path, 'rb') as f:
        img_text, img_date = kernel_version(f.read())
    print(f"  Image kernel:  {img_text}")
    try:
        dev_text, dev_date = kernel_version(read_device_version(ip))
    except OSError as e:
        print(f"❌ Could not read /proc/version from {ip} over telnet: {e}", file=sys.stderr)
        return False
    print(f"  Device kernel: {dev_text}")
    if img_date is None or dev_date is None:
        print("❌ Could not determine kernel build dates — refusing to flash", file=sys.stderr)
        return False
    if img_date < dev_date and tested_kernel(img_text):
        print(f"  ✅ Image kernel ({img_date:%Y-%m-%d}) is older than the device's "
              f"({dev_date:%Y-%m-%d}),\n"
              "     but it is the kernel of a tested Strand version, so it is safe here")
        return True
    if img_date < dev_date:
        print(f"❌ Image kernel ({img_date:%Y-%m-%d}) is OLDER than the device's "
              f"({dev_date:%Y-%m-%d}).\n"
              "   An older kernel may not support this board's hardware, and the\n"
              "   bootloader would start it anyway. Use a base image at least as\n"
              "   new as the device's firmware.", file=sys.stderr)
        return False
    print(f"  ✅ Image kernel is not older than the device's")
    return True


def read_chk(path):
    """Read a .chk image. Returns (data, fs_offset, gz_end, fs_bytes).

    Layout: [0, 0x1000) checksum + padding, [0x1000, fs_offset) kernel code,
    [fs_offset, gz_end) gzip-compressed Minix filesystem, [gz_end, EOF)
    MORE KERNEL DATA (about 41 KB in v2.6.11 and v2.10.5: the kernel's
    initialised data, read by its startup code at fixed addresses such as
    0x1B3D00). Everything outside the gzip stream must stay byte-identical.
    """
    with open(path, 'rb') as f:
        data = f.read()

    stored_checksum = struct.unpack('<I', data[:4])[0]
    computed = chk_checksum(data[4:])
    if computed != stored_checksum:
        print(f"⚠️  Base .chk checksum mismatch: stored=0x{stored_checksum:08X} "
              f"computed=0x{computed:08X}", file=sys.stderr)

    fs_offset = find_fs_offset(data)
    dec = zlib.decompressobj(31)  # 31 = gzip format
    fs_bytes = bytearray(dec.decompress(data[fs_offset:]))
    if not dec.eof:
        print("❌ Filesystem gzip stream is truncated", file=sys.stderr)
        sys.exit(1)
    gz_end = len(data) - len(dec.unused_data)

    magic = struct.unpack('<H', fs_bytes[0x410:0x412])[0]
    if magic != MINIX_MAGIC:
        print(f"❌ Not a Minix v1 filesystem (magic=0x{magic:04X})", file=sys.stderr)
        sys.exit(1)

    return data, fs_offset, gz_end, fs_bytes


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
        'mtime': struct.unpack('<I', ino[8:12])[0],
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


def lookup(fs, sb, path):
    """Return the inode number for an absolute path, or None if it does not exist."""
    inum = 1  # root
    for part in [p for p in path.split('/') if p]:
        entries = read_dir(fs, sb, inum)
        if part not in entries:
            return None
        inum = entries[part]
    return inum


# ── Minix v1 bitmaps ────────────────────────────────────────────────
#
# Inode bitmap: bit i <-> inode i (bit 0 is reserved and always set).
# Zone bitmap:  bit i <-> zone (firstdatazone + i - 1) (bit 0 reserved).
# An earlier version of this tool used bit = zone number, which marked
# the wrong zones free (34 zones below the real ones on this filesystem).

def _imap_off(sb):
    return 2 * BLOCK_SIZE


def _zmap_off(sb):
    return (2 + sb['imap_blocks']) * BLOCK_SIZE


def _get_bit(fs, base, bit):
    return (fs[base + bit // 8] >> (bit % 8)) & 1


def _set_bit(fs, base, bit, value):
    if value:
        fs[base + bit // 8] |= 1 << (bit % 8)
    else:
        fs[base + bit // 8] &= ~(1 << (bit % 8)) & 0xFF


def zone_bit(sb, zone):
    return zone - sb['firstdatazone'] + 1


def zone_in_use(fs, sb, zone):
    return _get_bit(fs, _zmap_off(sb), zone_bit(sb, zone))


def alloc_zone(fs, sb):
    """Allocate and zero a free data zone; return its number."""
    for zone in range(sb['firstdatazone'], sb['nzones']):
        if not zone_in_use(fs, sb, zone):
            _set_bit(fs, _zmap_off(sb), zone_bit(sb, zone), 1)
            fs[zone * BLOCK_SIZE:(zone + 1) * BLOCK_SIZE] = b'\x00' * BLOCK_SIZE
            return zone
    print("❌ Filesystem is full (no free zones)", file=sys.stderr)
    sys.exit(1)


def free_zone(fs, sb, zone):
    fs[zone * BLOCK_SIZE:(zone + 1) * BLOCK_SIZE] = b'\x00' * BLOCK_SIZE
    _set_bit(fs, _zmap_off(sb), zone_bit(sb, zone), 0)


def alloc_inode(fs, sb):
    for inum in range(1, sb['ninodes'] + 1):
        if not _get_bit(fs, _imap_off(sb), inum):
            _set_bit(fs, _imap_off(sb), inum, 1)
            return inum
    print("❌ Filesystem is full (no free inodes)", file=sys.stderr)
    sys.exit(1)


def file_zones(fs, inode):
    """Return (data_zones, indirect_zone) for an inode. Double indirect is unsupported."""
    data_zones = [z for z in inode['zones'][:7] if z]
    ind = inode['zones'][7] or None
    if ind:
        block = fs[ind * BLOCK_SIZE:(ind + 1) * BLOCK_SIZE]
        data_zones += [z for z in struct.unpack('<512H', block) if z]
    if inode['zones'][8]:
        print("❌ Double-indirect zones are not supported", file=sys.stderr)
        sys.exit(1)
    return data_zones, ind


def write_inode_data(fs, sb, inum, data):
    """Free an inode's current zones and store `data` in freshly allocated ones."""
    inode = read_inode(fs, sb, inum)
    old_zones, old_ind = file_zones(fs, inode)
    for z in old_zones + ([old_ind] if old_ind else []):
        free_zone(fs, sb, z)

    nzones = (len(data) + BLOCK_SIZE - 1) // BLOCK_SIZE
    if nzones > 7 + BLOCK_SIZE // 2:
        print(f"❌ File of {len(data)} bytes needs double-indirect zones", file=sys.stderr)
        sys.exit(1)
    zones = []
    for i in range(nzones):
        z = alloc_zone(fs, sb)
        chunk = data[i * BLOCK_SIZE:(i + 1) * BLOCK_SIZE]
        fs[z * BLOCK_SIZE:z * BLOCK_SIZE + len(chunk)] = chunk
        zones.append(z)

    off = inode['offset']
    ptrs = zones[:7] + [0] * (7 - len(zones[:7]))
    for i, z in enumerate(ptrs):
        struct.pack_into('<H', fs, off + 14 + i * 2, z)
    ind = 0
    if len(zones) > 7:
        ind = alloc_zone(fs, sb)
        rest = zones[7:]
        struct.pack_into(f'<{len(rest)}H', fs, ind * BLOCK_SIZE, *rest)
    struct.pack_into('<H', fs, off + 14 + 7 * 2, ind)
    struct.pack_into('<H', fs, off + 14 + 8 * 2, 0)
    struct.pack_into('<I', fs, off + 4, len(data))


def add_dirent(fs, sb, dir_inum, name, inum):
    """Append a directory entry (30-character names, 32-byte entries)."""
    if len(name.encode()) > 30:
        print(f"❌ Name too long for Minix v1: {name}", file=sys.stderr)
        sys.exit(1)
    d = read_inode(fs, sb, dir_inum)
    size = d['size']
    slot = size // BLOCK_SIZE
    if slot >= 7:
        print("❌ Directory too large", file=sys.stderr)
        sys.exit(1)
    zone = d['zones'][slot]
    if size % BLOCK_SIZE == 0 or not zone:
        zone = alloc_zone(fs, sb)
        struct.pack_into('<H', fs, d['offset'] + 14 + slot * 2, zone)
    entry = struct.pack('<H', inum) + name.encode().ljust(30, b'\x00')
    pos = zone * BLOCK_SIZE + size % BLOCK_SIZE
    fs[pos:pos + 32] = entry
    struct.pack_into('<I', fs, d['offset'] + 4, size + 32)


def put_file(fs, sb, path, data, mode=0o755, mtime=None):
    """Create or replace a regular file at an absolute path. Returns 'replaced' or 'created'.

    mtime=None keeps the replaced file's time, or for a new file uses its
    directory's time. The image then depends only on the base and the file
    contents, so the same inputs always build a byte-identical image.
    """
    parent_path, name = path.rstrip('/').rsplit('/', 1)
    parent = lookup(fs, sb, parent_path or '/')
    if parent is None:
        print(f"❌ Directory does not exist in image: {parent_path}", file=sys.stderr)
        sys.exit(1)
    inum = lookup(fs, sb, path)
    action = 'replaced'
    if mtime is None:
        mtime = read_inode(fs, sb, inum if inum is not None else parent)['mtime']
    if inum is None:
        action = 'created'
        inum = alloc_inode(fs, sb)
        off = inode_offset(sb, inum)
        fs[off:off + INODE_SIZE] = b'\x00' * INODE_SIZE
        add_dirent(fs, sb, parent, name, inum)
        struct.pack_into('<B', fs, off + 13, 1)          # nlinks
    elif (read_inode(fs, sb, inum)['mode'] & 0o170000) != 0o100000:
        print(f"❌ Not a regular file in image: {path}", file=sys.stderr)
        sys.exit(1)
    off = inode_offset(sb, inum)
    struct.pack_into('<H', fs, off, 0o100000 | mode)     # mode
    struct.pack_into('<H', fs, off + 2, 0)               # uid
    struct.pack_into('<I', fs, off + 8, mtime)           # mtime
    struct.pack_into('<B', fs, off + 12, 0)              # gid
    write_inode_data(fs, sb, inum, data)
    return action


# /etc/rc lines that run Strand's sn110lcd as a background display daemon.
# Our daemon drives the LCD itself; with both running the display flickers
# between two layouts. One-shot uses ("sn110lcd /dev/lcd0 usermsg ...", as
# used by the boot progress dots and the factory installer) are kept.
_RC_LCD_DAEMON = re.compile(
    r'^(if not exists /var/run/sn110lcd\.pid\s+)?/usr/bin/sn110lcd /dev/lcd0 &\s*$')

# The watchdog loop's restart lines. Strand's shell runs "if ... cmd &" in
# the FOREGROUND, so after any restart the loop blocks until that program
# exits: it stops checking for the install trigger (/tmp/install.arm) and
# stops restarting other programs. (Confirmed on a device 2026-12-06: the
# loop stayed blocked on a restarted httpd until it was killed.) Plain
# "cmd &" does run in the background, so the lines are rewritten with goto.
_RC_WATCHDOG = {
    re.compile(r'^if not exists /var/run/lxnetdmx\.pid\s+/usr/bin/lxnetdmx &\s*$'): [
        '# sn110dmx: "if ... cmd &" runs cmd in the foreground in this shell,',
        '# which blocks the loop; use goto so restarts run in the background',
        'if exists /var/run/lxnetdmx.pid goto ChkHttpd',
        '/usr/bin/lxnetdmx &',
        'ChkHttpd:',
    ],
    re.compile(r'^if not exists /var/run/httpd\.pid\s+/sbin/httpd 5 &\s*$'): [
        'if exists /var/run/httpd.pid goto InstallCheck',
        '/sbin/httpd 5 &',
    ],
}


def patch_rc(fs, sb, disable_lcd_daemon=True):
    """Patch /etc/rc: fix the watchdog restarts and (optionally) stop sn110lcd
    running as a background display daemon. Returns a list of change notes."""
    inum = lookup(fs, sb, '/etc/rc')
    if inum is None:
        print("❌ /etc/rc not found in image", file=sys.stderr)
        sys.exit(1)
    ino = read_inode(fs, sb, inum)
    lines = read_file_data(fs, ino).decode('latin1').split('\n')
    notes = []

    if disable_lcd_daemon:
        hits = [i for i, line in enumerate(lines) if _RC_LCD_DAEMON.match(line)]
        if len(hits) != 2:
            print(f"❌ Expected 2 sn110lcd daemon lines in /etc/rc, found {len(hits)} "
                  "(unknown base image?). Use --keep-sn110lcd to skip this step.",
                  file=sys.stderr)
            sys.exit(1)
        for i in hits:
            lines[i] = '# sn110dmx drives the LCD: ' + lines[i]
            notes.append('commented out: ' + lines[i].split(': ', 1)[1].strip())

    out = []
    for pattern, replacement in _RC_WATCHDOG.items():
        hits = [i for i, line in enumerate(lines) if pattern.match(line)]
        if len(hits) != 1:
            print(f"❌ Expected 1 line matching {pattern.pattern} in /etc/rc, found "
                  f"{len(hits)} (unknown base image?)", file=sys.stderr)
            sys.exit(1)
    for line in lines:
        for pattern, replacement in _RC_WATCHDOG.items():
            if pattern.match(line):
                out += replacement
                notes.append('watchdog: ' + line.strip().replace('\t', ' ') + ' → goto form')
                break
        else:
            out.append(line)

    put_file(fs, sb, '/etc/rc', '\n'.join(out).encode('latin1'),
             ino['mode'] & 0o7777, struct.unpack('<I', fs[ino['offset'] + 8:ino['offset'] + 12])[0])
    return notes


def check_fs(fs, sb):
    """Walk the whole tree and check it against the bitmaps. Returns a list of problems."""
    problems = []
    seen_zones = {}
    seen_inodes = set()

    def visit(inum, path):
        if inum in seen_inodes:
            return
        seen_inodes.add(inum)
        if not _get_bit(fs, _imap_off(sb), inum):
            problems.append(f"{path}: inode {inum} not marked used")
        ino = read_inode(fs, sb, inum)
        kind = ino['mode'] & 0o170000
        if kind in (0o020000, 0o060000):   # device nodes: zone[0] is the device number
            return
        zones, ind = file_zones(fs, ino)
        if kind in (0o100000, 0o040000, 0o120000):
            need = (ino['size'] + BLOCK_SIZE - 1) // BLOCK_SIZE
            if len(zones) < need:
                problems.append(f"{path}: {len(zones)} zones for {ino['size']} bytes")
        for z in zones + ([ind] if ind else []):
            if not sb['firstdatazone'] <= z < sb['nzones']:
                problems.append(f"{path}: zone {z} out of range")
                continue
            if z in seen_zones:
                problems.append(f"{path}: zone {z} also used by {seen_zones[z]}")
            seen_zones[z] = path
            if not zone_in_use(fs, sb, z):
                problems.append(f"{path}: zone {z} not marked used")
        if kind == 0o040000:
            for name, child in read_dir(fs, sb, inum).items():
                visit(child, path.rstrip('/') + '/' + name)

    visit(1, '/')
    return problems


def build_chk(base, fs_offset, gz_end, fs_bytes):
    """Recompress the filesystem into the base image's gzip slot.

    Only [fs_offset, gz_end) changes: the new gzip stream goes there,
    zero-padded to the old length. The kernel code before it and the kernel
    data after it are kept byte-for-byte. (An earlier version rebuilt the
    image as kernel + gzip + zeros, which wiped the kernel data after the
    gzip stream; the kernel then crashed at its first instructions.)
    """
    buf = io.BytesIO()
    with gzip.GzipFile(fileobj=buf, mode='wb', compresslevel=9, mtime=0) as gz:
        gz.write(bytes(fs_bytes))
    compressed_fs = buf.getvalue()

    slot = gz_end - fs_offset
    if len(compressed_fs) > slot:
        print(f"❌ Compressed filesystem is {len(compressed_fs)} bytes; the base "
              f"image has room for {slot}", file=sys.stderr)
        sys.exit(1)

    image = bytearray(base)
    image[fs_offset:gz_end] = compressed_fs + b'\x00' * (slot - len(compressed_fs))
    if len(image) > MAX_CHK_SIZE:
        print(f"❌ Image is {len(image)} bytes; the flash partition holds "
              f"{MAX_CHK_SIZE}", file=sys.stderr)
        sys.exit(1)
    checksum = chk_checksum(bytes(image[4:]))
    struct.pack_into('<I', image, 0, checksum)

    # Everything outside the gzip slot must match the base exactly
    if image[4:fs_offset] != base[4:fs_offset] or image[gz_end:] != base[gz_end:]:
        print("❌ Image differs from the base outside the filesystem", file=sys.stderr)
        sys.exit(1)
    return bytes(image), checksum


# Strand images the open firmware has been tested on, by SHA-256 of the
# whole .chk file, with the kernel each one carries. install.sh refuses any
# other base unless ALLOW_UNTESTED_BASE=1, and fetch_device_base.py prefers a
# tested image wherever it finds one (main bank, backup bank, saved copy).
# Add an entry only after a full install on real hardware works (boot, LCD,
# web page, DMX in and out, and a soak with /proc reads while DMX is sent).
#
# Not listed yet: Strand v2.10.7 (kernel #28, 20 Dec 2004). Before the
# kernel stack fix (tools/kernel_fix.py) it hung within seconds of DMX output
# plus /proc reads; it has not been tested with the fix yet.
TESTED_BASES = {
    '1913fb021332c8d11ba54ab277d12ace401853f08f9d42a5337d74485fab2065': {
        'desc': 'Strand v2.10.5 (kernel #257, 24 Nov 2004), tested 2026-12-07',
        'kernel': 'Linux version 2.0.38.1pre7arm (mainr@charon.stranduk.com) '
                  '(gcc version 2.96 20000110 (experimental)) '
                  '#257 Wed Nov 24 16:34:37 GMT 2004',
    },
}


def tested_base(data):
    """Return the TESTED_BASES description for this image, or None."""
    import hashlib
    entry = TESTED_BASES.get(hashlib.sha256(data).hexdigest())
    return entry['desc'] if entry else None


def tested_kernel(kernel_text):
    """True if this kernel is the one in a tested base image."""
    return any(e['kernel'] == kernel_text for e in TESTED_BASES.values())


def verify_chk(data):
    """Verify a .chk file's checksum."""
    stored = struct.unpack('<I', data[:4])[0]
    computed = chk_checksum(data[4:])
    return computed == stored, stored, computed


def main():
    parser = argparse.ArgumentParser(
        description='Build a custom SN110 .chk firmware image')
    parser.add_argument('--base', default=DEFAULT_BASE,
                        help=f'Base .chk firmware image (default: {DEFAULT_BASE})')
    parser.add_argument('--firmware', default='build/sn110dmx.bflt',
                        help='Custom firmware binary (default: build/sn110dmx.bflt)')
    parser.add_argument('--output', default='build/sn110-custom.chk',
                        help='Output .chk file (default: build/sn110-custom.chk)')
    parser.add_argument('--with-web', action='store_true',
                        help='Also install the web UI (cgi_config, CGI scripts, index.html)')
    parser.add_argument('--keep-sn110lcd', action='store_true',
                        help="Leave Strand's sn110lcd display daemon running "
                             "(by default /etc/rc is patched so only our daemon drives the LCD)")
    parser.add_argument('--file', action='append', default=[], metavar='/DEST=SRC[:MODE]',
                        help='Create or replace a file in the image (repeatable)')
    parser.add_argument('--no-kernel-fix', action='store_true',
                        help='Do not fix the kernel stack bug, the reboot hang or DMX input from fast desks '
                             '(see tools/kernel_fix.py); '
                             'for testing only')
    parser.add_argument('--verify-only', action='store_true',
                        help='Only verify the base .chk checksum, then exit')
    parser.add_argument('--info', action='store_true',
                        help='Print the base image kernel version, layout and checksum, then exit')
    parser.add_argument('--check-tested', action='store_true',
                        help='Exit 0 if the base is a Strand image the firmware has been '
                             'tested on, 1 if not')
    parser.add_argument('--check-device', metavar='IP',
                        help='Exit non-zero if the base image kernel is older than the '
                             'kernel running on the device at IP')
    args = parser.parse_args()

    if args.check_tested:
        with open(args.base, 'rb') as f:
            data = f.read()
        desc = tested_base(data)
        if desc:
            print(f"  ✅ Tested base: {desc}")
            sys.exit(0)
        print(f"  ⚠️  Untested base: {kernel_version(data)[0] or 'unknown kernel'}")
        print("     SN110 Open Firmware has not been tested on this Strand version.")
        sys.exit(1)

    if args.check_device:
        sys.exit(0 if check_device(args.check_device, args.base) else 1)

    if args.info:
        with open(args.base, 'rb') as f:
            data = f.read()
        ok, stored, computed = verify_chk(data)
        text, built = kernel_version(data)
        print(f"Image:      {args.base} ({len(data)} bytes, limit {MAX_CHK_SIZE})")
        print(f"Kernel:     {text}")
        print(f"FS offset:  0x{find_fs_offset(data):X}")
        print(f"Checksum:   {'✅ valid' if ok else '❌ INVALID'} "
              f"(stored 0x{stored:08X}, computed 0x{computed:08X})")
        _, sites = fix_late_allocs(data[KERNEL_OFFSET:find_fs_offset(data)], KERNEL_OFFSET)
        print(f"Stack bug:  {len(sites)} kernel functions store locals before "
              f"allocating them (fixed when an image is built)")
        status = fix_reset(data, find_fs_offset(data))[1]
        print("Reboot:     " + {'fixed': 'can hang after a software reboot (fixed when an image is built)',
                                'already fixed': 'reboot hang already fixed'}.get(
                                    status, f'reboot hang cannot be fixed in this image ({status})'))
        status = fix_dmx_rx(data, find_fs_offset(data))[1]
        print("DMX input:  " + {'fixed': 'no input from desks that send frames back to back (fixed when an image is built)',
                                'already fixed': 'input from desks that send frames back to back already fixed'}.get(
                                    status, 'driver not recognised; input from fast desks is not changed'))
        sys.exit(0 if ok and len(data) <= MAX_CHK_SIZE else 1)

    if args.verify_only:
        with open(args.base, 'rb') as f:
            data = f.read()
        ok, stored, computed = verify_chk(data)
        status = "✅ PASS" if ok else "❌ FAIL"
        print(f"{status}  stored=0x{stored:08X}  computed=0x{computed:08X}  {args.base}")
        sys.exit(0 if ok else 1)

    # Read base image
    print(f"Reading base image: {args.base}")
    base, fs_offset, gz_end, fs_bytes = read_chk(args.base)
    sb = parse_superblock(fs_bytes)
    print(f"  Kernel: {fs_offset - KERNEL_OFFSET} bytes code + {len(base) - gz_end} bytes "
          f"data after the filesystem — {kernel_version(base)[0]}")
    print(f"  Filesystem: {len(fs_bytes)} bytes ({sb['ninodes']} inodes, {sb['nzones']} zones)")

    # Fix the kernel stack bug (tools/kernel_fix.py). Without this, an
    # interrupt at the wrong moment corrupts a local variable, and with DMX
    # output running the node can hang within minutes.
    if not args.no_kernel_fix:
        code, sites = fix_late_allocs(bytes(base[KERNEL_OFFSET:fs_offset]), KERNEL_OFFSET)
        base = bytearray(base)
        base[KERNEL_OFFSET:fs_offset] = code
        base = bytes(base)
        fixed = sum(1 for s in sites if s[3])
        print(f"  Kernel stack bug: fixed {fixed} functions")
        for push, _, _, ok, why in sites:
            if not ok:
                print(f"  ⚠️  Could not fix the function at 0x{push:X}: {why}")
        # Reboot hang (tools/kernel_fix.py, fix_reset): reset from a loop in
        # flash, so the watchdog never resets the chip during an SDRAM burst.
        base, status = fix_reset(base, fs_offset)
        if status in ('fixed', 'already fixed'):
            print(f"  Kernel reboot hang: {status}")
        else:
            print(f"  ⚠️  Kernel reboot hang not fixed ({status}): software reboots can "
                  f"hang until the node is switched off and on")
        # DMX input from desks that send frames back to back (ETC "Maximum"):
        # receive at most 513 bytes per DMA buffer (tools/kernel_fix.py, fix_dmx_rx).
        base, status = fix_dmx_rx(base, fs_offset)
        if status in ('fixed', 'already fixed'):
            print(f"  DMX input from fast desks: {status}")
        else:
            print("  DMX input from fast desks: driver not recognised, not changed")

    # Files to put into the image: (destination path, source file, mode)
    files = [('/usr/bin/lxnetdmx', args.firmware, 0o755)]
    if args.with_web:
        files += WEB_FILES
    for spec in args.file:
        dest, _, src = spec.partition('=')
        mode = 0o755 if dest.startswith(('/usr/bin/', '/cgi-bin/', '/sbin/', '/bin/')) else 0o644
        if ':' in src:
            src, _, m = src.rpartition(':')
            mode = int(m, 8)
        if not dest.startswith('/') or not src:
            parser.error(f"--file expects /DEST=SRC[:MODE], got {spec!r}")
        files.append((dest, src, mode))

    base_problems = set(check_fs(fs_bytes, sb))
    for dest, src, mode in files:
        with open(src, 'rb') as f:
            data = f.read()
        old = lookup(fs_bytes, sb, dest)
        old_size = read_inode(fs_bytes, sb, old)['size'] if old else None
        action = put_file(fs_bytes, sb, dest, data, mode)
        change = f"{old_size} → {len(data)}" if old_size is not None else f"{len(data)}"
        print(f"  {action:8s} {dest} ({change} bytes, {mode:o}) ← {src}")

    # Fix two leaks in Strand's web server (tools/httpd_fix.py). Without
    # this, httpd keeps two files open after every settings-page load, and
    # the node stops answering after about 125 loads; it also loses about
    # 400 bytes of memory per load.
    if not any(dest == '/sbin/httpd' for dest, _, _ in files):
        inum = lookup(fs_bytes, sb, '/sbin/httpd')
        if inum is None:
            print("  ⚠️  /sbin/httpd not found: web server leaks not fixed")
        else:
            httpd, status = fix_httpd_cgi_leak(read_file_data(fs_bytes, read_inode(fs_bytes, sb, inum)))
            if status == 'fixed':
                put_file(fs_bytes, sb, '/sbin/httpd', httpd, 0o755)
                files.append(('/sbin/httpd', None, httpd))
            if status in ('fixed', 'already fixed'):
                print(f"  Web server leaks (files, memory): {status}")
            else:
                print(f"  ⚠️  Web server leaks not fixed ({status}): the node can stop "
                      f"answering after about 125 settings-page loads")

    for note in patch_rc(fs_bytes, sb, disable_lcd_daemon=not args.keep_sn110lcd):
        print(f"  patched  /etc/rc: {note}")

    # Build .chk
    chk_data, checksum = build_chk(base, fs_offset, gz_end, fs_bytes)

    # Verify our own output
    ok, stored, computed = verify_chk(chk_data)
    if not ok:
        print("❌ Output checksum verification failed!", file=sys.stderr)
        sys.exit(1)

    # Re-read the finished image from scratch and check every file and zone
    fs_out = bytearray(zlib.decompressobj(31).decompress(chk_data[find_fs_offset(chk_data):]))
    sb_out = parse_superblock(fs_out)
    new_problems = [p for p in check_fs(fs_out, sb_out) if p not in base_problems]
    for dest, src, extra in files:
        if src is None:                  # patched in place: extra holds the contents
            want = extra
        else:
            with open(src, 'rb') as f:
                want = f.read()
        inum = lookup(fs_out, sb_out, dest)
        if inum is None or read_file_data(fs_out, read_inode(fs_out, sb_out, inum)) != want:
            new_problems.append(f"{dest}: contents do not match {src or "the patched file"}")
    if new_problems:
        print("❌ Filesystem check failed:\n   " + "\n   ".join(new_problems), file=sys.stderr)
        sys.exit(1)
    print(f"  ✅ Filesystem check passed ({len(files)} files verified)")

    with open(args.output, 'wb') as f:
        f.write(chk_data)

    print(f"\n✅ {args.output} ({len(chk_data)} bytes, checksum 0x{checksum:08X})")


if __name__ == '__main__':
    main()
