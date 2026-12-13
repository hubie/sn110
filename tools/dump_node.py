#!/usr/bin/env python3
"""
Make a complete, read-only backup of an SN110: the whole 4 MB flash plus the
node's system information.

Usage:
    python3 tools/dump_node.py <node-ip> [--out DIR]

Meant for a unit you want to keep untouched. Nothing on the node's flash is
written, and the settings are never saved. What it does on the node:

  - runs read-only shell commands over telnet (cat, ls, ps)
  - copies flashread (an 8 KB read-only helper) into the RAM filesystem and
    removes it again at the end (also after an error). RAM changes are gone
    after the next reboot anyway.

Steps:
  1. Saves /proc/version, /proc/meminfo, /proc/cpuinfo, ps, the settings file
     (/etc/220node.cfg) and directory listings.
  2. Checks that the flash is where flashread expects it (flashread.cgi?check
     compares samples read through the kernel's block devices with the mapped
     flash). If the board's flash layout is different, it stops here.
  3. Reads the whole flash twice and stops if the two reads differ.
  4. Writes flash.bin, the two firmware banks, the settings sector and
     SHA256SUMS, and describes each firmware bank. Clean Strand images are
     also saved to dump/bases/<mac>/ (or $SN110_HOME/bases/<mac>/) for later
     installs.

Output goes to dump/units/<mac>-<date>/ by default. dump/ is not tracked by
git: the images contain Strand's software.

Copyright (c) 2026 SN110 Open Firmware Contributors
SPDX-License-Identifier: MIT
"""

import argparse
import datetime
import ftplib
import hashlib
import os
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import fetch_device_base as fdb  # noqa: E402

FLASH_SIZE = 0x400000
REGIONS = [  # name, offset, size (see docs/reference/flash-filesystem.md)
    ('boot-blocks', 0x000000, 0x010000),
    ('backup-bank-blk3', 0x000000, 0x1E0000),
    ('selftest-log-blk4', 0x1E0000, 0x020000),
    ('main-bank-blk5', 0x200000, 0x1E0000),
    ('settings-blk6', 0x3E0000, 0x020000),
]
COMMANDS = [
    ('proc-version.txt', 'cat /proc/version'),
    ('proc-meminfo.txt', 'cat /proc/meminfo'),
    ('proc-cpuinfo.txt', 'cat /proc/cpuinfo'),
    ('ps.txt', 'ps'),
    ('220node.cfg', 'cat /etc/220node.cfg'),
    ('ls.txt', 'ls -l / /bin /sbin /usr/bin /etc /cgi-bin /dev'),
]


def sha(data):
    return hashlib.sha256(data).hexdigest()


def main():
    p = argparse.ArgumentParser(description='Read-only full backup of an SN110')
    p.add_argument('ip')
    p.add_argument('--out', help='output folder (default: dump/units/<mac>-<date>)')
    a = p.parse_args()

    if not os.path.exists(fdb.FLASHREAD_BFLT):
        print(f'❌ {fdb.FLASHREAD_BFLT} not found. Build it first:  make docker-flashread-bflt')
        return 1

    print(f'Backing up {a.ip} (read-only: the flash and the settings are not changed)')
    try:
        mac, kernel = fdb.read_identity(a.ip)
    except (OSError, RuntimeError) as e:
        print(f'❌ Could not read the node: {e}')
        return 1
    print(f'  MAC:    {mac}')
    print(f'  Kernel: {kernel}')
    out = a.out or os.path.join('dump', 'units',
                                f"{mac.replace(':', '')}-{datetime.date.today():%Y-%m-%d}")
    os.makedirs(out, exist_ok=True)

    tn = fdb.Telnet(a.ip)
    try:
        for name, cmd in COMMANDS:
            text = tn.run(cmd, 2.0)
            with open(os.path.join(out, name), 'w') as f:
                f.write(text)
    finally:
        tn.close()
    print(f'  Saved system information ({len(COMMANDS)} files)')

    reads = []
    try:
        fdb.install_flashread(a.ip)
        try:
            report = fdb.flashread(a.ip, 'check').decode('latin1')
            with open(os.path.join(out, 'flash-mapping-check.txt'), 'w') as f:
                f.write(report)
            if 'MAPPING OK' not in report:
                print('❌ The flash is not where flashread expects it on this board.')
                print('   Nothing large was read. The check said:')
                print('   ' + report.strip().replace('\n', '\n   '))
                return 1
            print('  Flash mapping check: OK')
            for i in (1, 2):
                t = time.time()
                reads.append(fdb.flashread(a.ip, 'all', FLASH_SIZE, timeout=300))
                print(f'  Read the whole flash ({i}/2) in {time.time() - t:.1f} s')
        finally:
            fdb.remove_flashread(a.ip)
    except (OSError, RuntimeError, EOFError, ftplib.Error) as e:
        print(f'❌ {e or type(e).__name__}')
        return 1

    if reads[0] != reads[1]:
        bad = sum(1 for x, y in zip(*reads) if x != y)
        print(f'❌ The two reads differ in {bad} bytes. Not saving a dump; try again '
              'after a reboot.')
        return 1
    flash = reads[0]

    files = {'flash.bin': flash}
    for name, off, size in REGIONS:
        files[f'{name}.bin'] = flash[off:off + size]
    for name, data in files.items():
        with open(os.path.join(out, name), 'wb') as f:
            f.write(data)
    with open(os.path.join(out, 'SHA256SUMS'), 'w') as f:
        for name in sorted(os.listdir(out)):
            if name != 'SHA256SUMS':
                with open(os.path.join(out, name), 'rb') as g:
                    f.write(f'{sha(g.read())}  {name}\n')

    print('Firmware banks:')
    summary = [f'Node {mac}, dumped {datetime.datetime.now():%Y-%m-%d %H:%M}',
               f'Kernel running: {kernel}', '']
    for label, off in (('main bank', 0x200000), ('backup bank', 0x000000)):
        info = fdb.analyse(label, fdb.trim_bank(flash[off:off + fdb.BANK_SIZE]))
        line = f"  {label}: {fdb.describe(info)}"
        if info['kind'] in ('strand', 'ours'):
            line += f" — kernel {info['kdate']:%Y-%m-%d}" if info['kdate'] else ''
            line += f", sha256 {sha(info['image'])[:12]}"
        if fdb.is_strand(info):
            fdb.adopt_legacy_copies(fdb.store_dir(mac), mac)
            path, created = fdb.save_copy(fdb.store_dir(mac), info)
            line += f"\n    {'saved' if created else 'already saved'}: {fdb.show_path(path)}"
        print(line)
        summary.append(line)
    with open(os.path.join(out, 'SUMMARY.txt'), 'w') as f:
        f.write('\n'.join(summary) + '\n')
    print(f'✅ Backup written to {out}/')
    return 0


if __name__ == '__main__':
    sys.exit(main())
