#!/usr/bin/env python3
"""
Get the Strand base firmware for a running SN110 over the network.

Usage:
    python3 tools/fetch_device_base.py <node-ip> [--output build/device-base.chk]
                                       [--main-bank-out FILE] [--status FILE]
                                       [--save-banks DIR]

The custom firmware is built on top of Strand's own kernel and system files,
which this project does not distribute. This tool gets them from the node
itself, so no JTAG dump is needed. It never writes to the node's flash.

The node has two firmware banks (the docs use these names):

    main bank    (/dev/blk5)  the firmware the node boots. Installs and
                              updates write here.
    backup bank  (/dev/blk3)  a spare copy. Normally the firmware the unit
                              left the factory with. Never written by these
                              tools.

Steps:

  1. Reads the node's MAC address (from its settings file) and running
     kernel over telnet.
  2. Uploads build/flashread.bflt (a 7 KB read-only CGI) into the node's RAM
     filesystem, downloads both banks over HTTP, and removes flashread again
     (always, also after an error).
  3. Saves every clean Strand image it finds in a local store, one folder per
     node: dump/bases/<mac>/ in the project folder, or $SN110_HOME/bases/<mac>/.
     Files are named by their content and never overwritten. Copies saved by
     earlier versions in ~/.sn110/bases/<mac>/ are copied in first.
  4. Chooses the base:
       a. The main bank, if it holds Strand firmware: that is what the node
          runs now.
       b. Otherwise (the main bank holds SN110 Open Firmware): a saved copy or
          the backup bank, but only one whose kernel is the kernel the node
          runs now. This is the Strand firmware the current install was built
          on, so reinstalling gives the same result every time.
       c. If neither matches, it stops and explains. It never picks an image
          with an older kernel than the node runs.

The result is the same every time it runs against the same node, and it
changes nothing on the node.

Copyright (c) 2026 SN110 Open Firmware Contributors
SPDX-License-Identifier: MIT
"""

import argparse
import ftplib
import hashlib
import os
import re
import shlex
import shutil
import socket
import sys
import time
import urllib.error
import urllib.request
import zlib

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from make_chk import (MAX_CHK_SIZE, find_fs_offset, kernel_version,  # noqa: E402
                      lookup, parse_superblock, tested_base, verify_chk)

BANK_SIZE = 0x1E0000
BANKS = (('main', 5), ('backup', 3))     # plain name, /dev/blk number
FLASHREAD_BFLT = 'build/flashread.bflt'
FLASHREAD_CGI = 'tools/web/flashread.cgi'
OUR_MARKER = '/cgi-bin/cgi_config'      # present only in our images
MAC_RE = re.compile(r'([0-9A-Fa-f]{2}(?::[0-9A-Fa-f]{2}){5})')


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
                if b[i] == 255 and i + 1 < len(b) and b[i + 1] == 255:
                    # IAC IAC: the node's telnetd now and then puts this pair into
                    # plain shell output ("already f\xff\xffixed"); shell text
                    # never holds a 0xFF byte, so drop it.
                    i += 2
                elif b[i] == 255 and i + 2 < len(b) and b[i + 1] in (251, 252, 253, 254):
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


# ── The node ────────────────────────────────────────────────────────────────

def read_identity(ip):
    """Return (mac 'aa:bb:..', /proc/version text) from the node.

    The MAC comes from Strand's settings file (key "macaddr"), read with the
    shell's built-in cat. /sbin/ifconfig is only the fallback: under Strand's
    own firmware the node is so short of memory that ifconfig cannot start
    ("out of virtual memory", seen 2026-12-07).
    """
    tn = Telnet(ip)
    try:
        cfg = tn.run('cat /etc/220node.cfg', 1.5)
        version = tn.run('cat /proc/version', 1.5)
        m = re.search(r'^\s*macaddr\s*=\s*' + MAC_RE.pattern, cfg, re.M)
        if not m:
            ifc = tn.run('/sbin/ifconfig eth0', 1.5)
            m = MAC_RE.search(ifc)
            if not m:
                raise RuntimeError('could not read the MAC address (no "macaddr" in '
                                   f'/etc/220node.cfg, and /sbin/ifconfig eth0 said):\n{ifc}')
    finally:
        tn.close()
    kernel, _ = kernel_version(version)
    if not kernel:
        raise RuntimeError(f'could not read the kernel version:\n{version}')
    return m.group(1).lower(), kernel


def ftp_connect(ip, attempts=4):
    """Open an FTP session. The node's inetd sometimes refuses a connection
    that comes soon after others (it closes it at once), so try again."""
    for i in range(attempts):
        try:
            ftp = ftplib.FTP(ip, timeout=30)
            ftp.login('anonymous', 'anonymous')
            return ftp
        except (EOFError, ftplib.Error, OSError):
            if i == attempts - 1:
                raise
            time.sleep(3 * (i + 1))


def install_flashread(ip):
    ftp = ftp_connect(ip)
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


def flashread(ip, query, size=None, timeout=180, attempts=4):
    """GET /cgi-bin/flashread.cgi?<query>. Returns the body after the CGI's
    own header lines (the node's httpd passes them through as body text).

    The node's httpd now and then closes a connection without any answer
    ("Remote end closed connection without response"; seen on Strand's
    firmware and ours, 2026-12-10). The request only reads, so try again."""
    url = f'http://{ip}/cgi-bin/flashread.cgi?{query}'
    for i in range(attempts):
        try:
            with urllib.request.urlopen(url, timeout=timeout) as r:
                body = r.read()
            break
        except (ConnectionError, urllib.error.URLError) as e:
            # RemoteDisconnected is a ConnectionError; urllib may wrap a reset
            if isinstance(e, urllib.error.URLError) and not isinstance(e.reason, ConnectionError):
                raise
            if i == attempts - 1:
                raise
            print(f'  (the node closed the connection without an answer; trying again: {e})')
            time.sleep(2 * (i + 1))
    sep = body.find(b'\r\n\r\n')
    if not body.startswith(b'Content-Type: ') or sep < 0:
        raise RuntimeError(f'unexpected answer for ?{query}: {body[:80]!r}')
    data = body[sep + 4:]
    if size is not None and len(data) != size:
        raise RuntimeError(f'?{query}: got {len(data)} bytes, expected {size}')
    return data


def read_bank(ip, bank):
    return flashread(ip, f'bank={bank}', BANK_SIZE)


# ── Images ──────────────────────────────────────────────────────────────────

def fs_info(image):
    """Return (firmware_version or None, is_ours) from the image's filesystem."""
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


def trim_bank(bank):
    """The .chk image in a raw bank: everything up to the 0xFF erase padding."""
    part = bank[:MAX_CHK_SIZE]
    return part[:(len(part.rstrip(b'\xff')) + 3) & ~3]


def analyse(label, image):
    """Describe one image. label is shown to the user (e.g. 'main bank')."""
    info = {'label': label, 'image': image, 'ok': False, 'ours': False,
            'version': None, 'kernel': None, 'kdate': None, 'kind': 'empty'}
    if len(image) < 0x2000:
        return info
    info['ok'], _, _ = verify_chk(image)
    info['kernel'], info['kdate'] = kernel_version(image)
    info['version'], info['ours'] = fs_info(image)
    if not info['ok']:
        info['kind'] = 'invalid'
    else:
        info['kind'] = 'ours' if info['ours'] else 'strand'
    return info


def describe(info):
    if info['kind'] == 'empty':
        return 'empty'
    if info['kind'] == 'invalid':
        return 'not a valid firmware image (checksum fails)'
    name = 'SN110 Open Firmware' if info['ours'] else 'Strand firmware'
    v = f" v{info['version']}" if info['version'] and not info['ours'] else ''
    return f'{name}{v}'


def is_strand(info):
    return info['kind'] == 'strand'


# ── Local store of Strand images, one folder per node ───────────────────────

# The store lives in the project folder (dump/bases/<mac>/), next to the tools,
# unless SN110_HOME names another place. Earlier versions used ~/.sn110; copies
# found there are copied in (never moved or deleted), so no saved original is
# lost.
PROJECT_DIR = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
LEGACY_HOME = os.path.join(os.path.expanduser('~'), '.sn110')


def store_dir(mac):
    home = os.environ.get('SN110_HOME') or os.path.join(PROJECT_DIR, 'dump')
    return os.path.join(home, 'bases', mac.replace(':', ''))


def adopt_legacy_copies(folder, mac, legacy_home=LEGACY_HOME):
    """Copy this node's saved images (and original.txt) from the old ~/.sn110
    store into folder. Files already in folder are kept. Returns the names copied."""
    old = os.path.join(legacy_home, 'bases', mac.replace(':', ''))
    if not os.path.isdir(old) or os.path.abspath(old) == os.path.abspath(folder):
        return []
    copied = []
    for name in sorted(os.listdir(old)):
        if not (name.endswith('.chk') or name == ORIGINAL_NOTE):
            continue
        dst = os.path.join(folder, name)
        if os.path.exists(dst):
            continue
        os.makedirs(folder, exist_ok=True)
        shutil.copyfile(os.path.join(old, name), dst + '.part')
        os.replace(dst + '.part', dst)
        copied.append(name)
    return copied


def show_path(path):
    """A path relative to the current folder when it is inside it (shorter to read)."""
    rel = os.path.relpath(path)
    return path if rel.startswith('..') else rel


def save_copy(folder, info):
    """Save a Strand image under a name made from its content. Never overwrites."""
    digest = hashlib.sha256(info['image']).hexdigest()[:12]
    path = os.path.join(folder, f"strand-v{info['version'] or 'unknown'}-{digest}.chk")
    if os.path.exists(path):
        return path, False
    os.makedirs(folder, exist_ok=True)
    tmp = path + '.part'
    with open(tmp, 'wb') as f:
        f.write(info['image'])
    os.replace(tmp, path)
    return path, True


ORIGINAL_NOTE = 'original.txt'


def record_original(folder, info):
    """Remember the first Strand image seen in the main bank (written once)."""
    note = os.path.join(folder, ORIGINAL_NOTE)
    if os.path.exists(note) or not info.get('saved_as'):
        return False
    with open(note, 'w') as f:
        f.write(os.path.basename(info['saved_as']) + '\n')
    return True


def load_original(folder):
    """The recorded original Strand image, or None."""
    note = os.path.join(folder, ORIGINAL_NOTE)
    if not os.path.exists(note):
        return None
    with open(note) as f:
        name = f.read().strip()
    path = os.path.join(folder, name)
    if not name or not os.path.exists(path):
        return None
    with open(path, 'rb') as f:
        info = analyse(f'original firmware, saved copy {name}', f.read())
    info['saved_as'] = path
    return info if is_strand(info) else None


def load_saved(folder):
    found = []
    if os.path.isdir(folder):
        for name in sorted(os.listdir(folder)):
            if name.endswith('.chk'):
                with open(os.path.join(folder, name), 'rb') as f:
                    info = analyse(f'saved copy {name}', f.read())
                if is_strand(info):
                    found.append(info)
    return found


def choose_base(main, backup, saved, device_kernel, purpose='install', original=None):
    """Return (chosen_info, reason) or (None, explanation). Pure function.

    purpose='install': a Strand image on the tested list (make_chk
    TESTED_BASES) wins, wherever it is: main bank, backup bank or a saved
    copy. A node that runs Strand v2.10.7, which the firmware must not be
    built on, usually has v2.10.5 in its backup bank.

    purpose='restore': the node's original Strand firmware wins (the first
    Strand image seen in its main bank, recorded in the local store), so a
    restore puts back what the node had before the open firmware.

    Otherwise, both fall back to the same rule: the Strand image in the main
    bank, else one with the kernel the node runs, else one with a newer kernel.
    """
    if purpose == 'install':
        strand = ([main] if is_strand(main) else []) + \
                 ([backup] if is_strand(backup) else []) + saved
        tested = [c for c in strand if tested_base(c['image'])]
        if tested:
            c = tested[0]
            if c is main:
                return c, 'the main bank holds a tested Strand version: this is what the node runs now'
            if is_strand(main):
                why = f"the main bank holds {describe(main)}, which is not a tested base"
            else:
                why = f"the main bank holds {describe(main)}"
            return c, f'{why}; this is a tested Strand version'
    elif purpose == 'restore' and original is not None and is_strand(original):
        if is_strand(main):
            return main, 'the main bank already holds Strand firmware'
        return original, ('this is the Strand firmware the node had before SN110 Open '
                          'Firmware was first installed')

    if is_strand(main):
        return main, 'the main bank holds Strand firmware: this is what the node runs now'

    candidates = saved + ([backup] if is_strand(backup) else [])
    same = [c for c in candidates if c['kernel'] == device_kernel]
    if same:
        return same[0], ('the main bank holds SN110 Open Firmware; this is the Strand '
                         'firmware with the kernel the node runs now')

    _, dev_date = kernel_version(device_kernel)
    newer = [c for c in candidates if c['kdate'] and dev_date and c['kdate'] > dev_date]
    if newer:
        best = max(newer, key=lambda c: c['kdate'])
        return best, ('no copy with the running kernel was found; this one has a NEWER '
                      'kernel than the node runs')

    lines = [f"The main bank holds {describe(main)}, built on this Strand kernel:",
             f"    {device_kernel}",
             'No Strand image with that kernel (or a newer one) was found:']
    if not saved:
        lines.append('  - there are no saved copies for this node yet')
    for c in saved:
        lines.append(f"  - {c['label']}: kernel {c['kdate']:%Y-%m-%d}" if c['kdate'] else
                     f"  - {c['label']}: kernel unknown")
    if is_strand(backup):
        built = f"{backup['kdate']:%Y-%m-%d}" if backup['kdate'] else 'unknown date'
        lines.append(f"  - backup bank: Strand v{backup['version'] or '?'}, kernel built {built}")
        lines.append('    That kernel is not the one the node runs and not newer, so it is not used.')
    else:
        lines.append(f"  - backup bank: {describe(backup)}")
    lines.append('If you have the Strand .chk file the node was installed from, pass it '
                 'with BASE_CHK=<file> (install) or ORIGINAL_CHK=<file> (restore).')
    return None, '\n'.join(lines)


# ── Main ────────────────────────────────────────────────────────────────────

def write_status(path, values):
    with open(path, 'w') as f:
        for k, v in values.items():
            f.write(f'{k}={shlex.quote(str(v))}\n')


def main():
    p = argparse.ArgumentParser(description='Get the Strand base firmware from a running SN110')
    p.add_argument('ip')
    p.add_argument('--output', default='build/device-base.chk',
                   help='where to write the chosen base image')
    p.add_argument('--main-bank-out', metavar='FILE',
                   help='also write the raw main bank (to check if an image is installed)')
    p.add_argument('--status', metavar='FILE',
                   help='write KEY=value lines for the shell scripts')
    p.add_argument('--save-banks', metavar='DIR', help='also save both raw banks here')
    p.add_argument('--purpose', choices=('install', 'restore'), default='install',
                   help='install: prefer a tested Strand version; restore: prefer the '
                        "node's original Strand firmware (default: install)")
    a = p.parse_args()

    if not os.path.exists(FLASHREAD_BFLT):
        print(f'❌ {FLASHREAD_BFLT} not found. Build it first:  make docker-flashread-bflt')
        return 1

    print(f'Reading the firmware from {a.ip} (read-only: nothing on the node changes)...')
    raw = {}
    try:
        mac, device_kernel = read_identity(a.ip)
        print(f'  Node MAC:       {mac}')
        print(f'  Running kernel: {device_kernel}')
        install_flashread(a.ip)
        try:
            for name, blk in BANKS:
                t = time.time()
                raw[name] = read_bank(a.ip, blk)
                print(f'  Read the {name} bank in {time.time() - t:.1f} s')
        finally:
            remove_flashread(a.ip)
    except (OSError, RuntimeError, EOFError, ftplib.Error) as e:
        print(f'❌ Could not read the node: {e or type(e).__name__}')
        return 1

    if a.save_banks:
        os.makedirs(a.save_banks, exist_ok=True)
        for name, blk in BANKS:
            with open(os.path.join(a.save_banks, f'blk{blk}-{name}.bin'), 'wb') as f:
                f.write(raw[name])
    if a.main_bank_out:
        os.makedirs(os.path.dirname(a.main_bank_out) or '.', exist_ok=True)
        with open(a.main_bank_out, 'wb') as f:
            f.write(raw['main'])

    main_info = analyse('main bank', trim_bank(raw['main']))
    backup_info = analyse('backup bank', trim_bank(raw['backup']))
    print(f"  Main bank:   {describe(main_info)}")
    print(f"  Backup bank: {describe(backup_info)}")

    folder = store_dir(mac)
    copied = adopt_legacy_copies(folder, mac)
    if copied:
        print(f"  Copied {len(copied)} saved file(s) for this node from "
              f"{os.path.join(LEGACY_HOME, 'bases', mac.replace(':', ''))} "
              f"to {show_path(folder)} (the old folder is left as it is)")
    for info in (main_info, backup_info):
        if is_strand(info):
            path, created = save_copy(folder, info)
            info['saved_as'] = path
            if created:
                print(f"  Saved a copy of the {info['label']}'s Strand firmware: {show_path(path)}")
    if is_strand(main_info) and record_original(folder, main_info):
        print(f"  Recorded it as this node's original firmware (for restore.sh)")
    original = load_original(folder)
    saved = [s for s in load_saved(folder)
             if all(s['image'] != i['image'] for i in (main_info, backup_info))]

    chosen, reason = choose_base(main_info, backup_info, saved, device_kernel,
                                 purpose=a.purpose, original=original)
    if chosen is None:
        print('❌ No safe base image for this node.')
        print(reason)
        return 1

    os.makedirs(os.path.dirname(a.output) or '.', exist_ok=True)
    with open(a.output, 'wb') as f:
        f.write(chosen['image'])
    source = chosen['label']
    if chosen.get('saved_as'):
        source += f" (copy saved in {show_path(chosen['saved_as'])})"
    print(f"✅ Base: Strand v{chosen['version'] or '?'} from the {source}")
    print(f"   Why: {reason}")
    if os.path.isdir(folder):
        print(f"   Saved copies of this node's Strand firmware are in {show_path(folder)}/")
        print("   Keep them. When you upgrade to a new release folder, copy the dump"
              " folder into it.")

    if a.status:
        write_status(a.status, {
            'NODE_MAC': mac,
            'NODE_MAIN_KIND': main_info['kind'],
            'NODE_MAIN_DESC': describe(main_info),
            'NODE_BACKUP_DESC': describe(backup_info),
            'NODE_BASE_DESC': f"Strand v{chosen['version'] or '?'} from the {chosen['label']}",
            'NODE_BASE_WHY': reason,
        })
    return 0


if __name__ == '__main__':
    sys.exit(main())
