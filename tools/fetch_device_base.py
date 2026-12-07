#!/usr/bin/env python3
"""
Fetch the base firmware image from a running SN110 over the network.

Usage:
    python3 tools/fetch_device_base.py <node-ip> [--output build/device-base.chk]
                                       [--save-banks DIR]

The custom firmware is built on top of Strand's own kernel and system files,
which this project does not distribute. This tool reads them from the node
itself, so no JTAG dump is needed:

  1. Uploads build/flashread.bflt (a 7 KB read-only CGI, built with
     `make docker-flashread-bflt`) into the node's RAM filesystem.
  2. Downloads both firmware banks over HTTP
     (/cgi-bin/flashread.cgi?bank=5 and ?bank=3).
  3. Removes flashread from the node again (always, also after an error).
     Nothing on the node's flash is changed. The RAM copy is gone after a
     reboot anyway.
  4. Checks each bank (.chk checksum, kernel, firmware version, and whether
     it is a Strand image or one of ours), and writes the best Strand image:
     blk5 (the bank the node boots) if it holds Strand firmware, otherwise
     blk3 (the backup bank, normally the factory image).

The node's FTP server refuses to serve device files, and its RAM filesystem
has too little free space for a copy of a bank, hence the CGI.

Copyright (c) 2026 SN110 Open Firmware Contributors
SPDX-License-Identifier: MIT
"""

import argparse
import ftplib
import io
import os
import socket
import sys
import time
import urllib.request
import zlib

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from make_chk import (MAX_CHK_SIZE, find_fs_offset, kernel_version,  # noqa: E402
                      lookup, parse_superblock, verify_chk)

BANK_SIZE = 0x1E0000
FLASHREAD_BFLT = 'build/flashread.bflt'
FLASHREAD_CGI = 'tools/web/flashread.cgi'
OUR_MARKER = '/cgi-bin/cgi_config'      # present only in our images


class Telnet:
    """Minimal client for the node's telnet shell (no login)."""

    def __init__(self, ip):
        self.s = socket.create_connection((ip, 23), timeout=10)
        self.s.settimeout(0.3)
        self._pump(1.5)

    def _pump(self, seconds):
        out = b''
        end = time.time() + seconds
        while time.time() < end:
            try:
                b = self.s.recv(4096)
            except socket.timeout:
                continue
            if not b:
                break
            i = 0
            while i < len(b):
                if b[i] == 255 and i + 2 < len(b) and b[i + 1] in (251, 252, 253, 254):
                    reply = 254 if b[i + 1] in (251, 252) else 252
                    self.s.sendall(bytes([255, reply, b[i + 2]]))
                    i += 3
                else:
                    out += bytes([b[i]])
                    i += 1
        return out.decode('latin1').replace('\r', '')

    def run(self, cmd, wait=0.8):
        self.s.sendall(cmd.encode() + b'\r\n')
        return self._pump(wait)

    def close(self):
        self.s.close()


def install_flashread(ip):
    ftp = ftplib.FTP(ip, timeout=30)
    ftp.login('anonymous', 'anonymous')
    ftp.set_pasv(False)
    with open(FLASHREAD_BFLT, 'rb') as f:
        ftp.storbinary('STOR /tmp/flashread', f)
    with open(FLASHREAD_CGI, 'rb') as f:
        ftp.storbinary('STOR /tmp/flashread.cgi', f)
    ftp.quit()

    tn = Telnet(ip)
    try:
        for name in ('flashread', 'flashread.cgi'):
            tn.run(f'cp /tmp/{name} /cgi-bin/{name}')
            tn.run(f'chmod 755 /cgi-bin/{name}', 0.4)
            tn.run(f'rm /tmp/{name}', 0.4)
        listing = tn.run('ls -l /cgi-bin/flashread', 1.0)
    finally:
        tn.close()
    size = os.path.getsize(FLASHREAD_BFLT)
    if str(size) not in listing:
        raise RuntimeError(f'flashread did not install on the node:\n{listing}')


def remove_flashread(ip):
    try:
        tn = Telnet(ip)
        try:
            tn.run('rm /cgi-bin/flashread', 0.4)
            tn.run('rm /cgi-bin/flashread.cgi', 0.4)
        finally:
            tn.close()
    except OSError as e:
        print(f'  ⚠️  Could not remove flashread from the node ({e}). It is only in RAM '
              'and goes away at the next reboot.')


def read_bank(ip, bank):
    url = f'http://{ip}/cgi-bin/flashread.cgi?bank={bank}'
    with urllib.request.urlopen(url, timeout=120) as r:
        body = r.read()
    # The node's httpd passes the CGI's own header lines through as body text
    sep = body.find(b'\r\n\r\n')
    if not body.startswith(b'Content-Type: application/octet-stream') or sep < 0:
        raise RuntimeError(f'unexpected answer for bank {bank}: {body[:80]!r}')
    data = body[sep + 4:]
    if len(data) != BANK_SIZE:
        raise RuntimeError(f'bank {bank}: got {len(data)} bytes, expected {BANK_SIZE}')
    return data


def fs_info(image):
    """Return (firmware_version or None, is_ours) from the image's filesystem."""
    import re
    try:
        fs = zlib.decompressobj(31).decompress(image[find_fs_offset(image):])
    except (zlib.error, SystemExit):
        return None, False
    m = re.search(rb'\bv(\d+\.\d+\.\d+)\b', fs)
    version = m.group(1).decode() if m else None
    try:
        ours = lookup(fs, parse_superblock(fs), OUR_MARKER) is not None
    except Exception:
        ours = False
    return version, ours


def analyse(name, bank):
    part = bank[:MAX_CHK_SIZE]
    length = (len(part.rstrip(b'\xff')) + 3) & ~3
    image = part[:length]
    info = {'name': name, 'image': image, 'ok': False, 'ours': False,
            'version': None, 'kernel': None}
    print(f'  {name}: {length} bytes')
    if length < 0x2000:
        print('    empty or erased')
        return info
    ok, _, _ = verify_chk(image)
    info['ok'] = ok
    info['kernel'], _ = kernel_version(image)
    info['version'], info['ours'] = fs_info(image)
    kind = 'SN110 Open Firmware' if info['ours'] else 'Strand firmware'
    print(f"    {kind}, v{info['version'] or '?'}, checksum {'valid' if ok else 'INVALID'}")
    print(f"    kernel: {info['kernel']}")
    return info


def main():
    p = argparse.ArgumentParser(description='Fetch the base firmware image from a running SN110')
    p.add_argument('ip')
    p.add_argument('--output', default='build/device-base.chk')
    p.add_argument('--save-banks', metavar='DIR', help='also save the raw banks here')
    a = p.parse_args()

    if not os.path.exists(FLASHREAD_BFLT):
        print(f'❌ {FLASHREAD_BFLT} not found. Build it first:  make docker-flashread-bflt')
        return 1

    print(f'Reading the firmware banks from {a.ip} (read-only)...')
    banks = {}
    try:
        install_flashread(a.ip)
        for bank in (5, 3):
            t = time.time()
            banks[bank] = read_bank(a.ip, bank)
            print(f'  blk{bank}: {len(banks[bank])} bytes in {time.time() - t:.1f} s')
    except (OSError, RuntimeError, ftplib.Error) as e:
        print(f'❌ {e}')
        return 1
    finally:
        remove_flashread(a.ip)

    if a.save_banks:
        os.makedirs(a.save_banks, exist_ok=True)
        for bank, data in banks.items():
            with open(os.path.join(a.save_banks, f'blk{bank}.bin'), 'wb') as f:
                f.write(data)

    print('Checking the images...')
    infos = [analyse('blk5', banks[5]), analyse('blk3', banks[3])]
    chosen = next((i for i in infos if i['ok'] and not i['ours']), None)
    if chosen is None:
        print('❌ Neither bank holds a valid Strand image, so there is no base to build on.')
        return 1

    os.makedirs(os.path.dirname(a.output) or '.', exist_ok=True)
    with open(a.output, 'wb') as f:
        f.write(chosen['image'])
    print(f"✅ Base image: {chosen['name']} (Strand v{chosen['version'] or '?'}) → {a.output}")
    return 0


if __name__ == '__main__':
    sys.exit(main())
