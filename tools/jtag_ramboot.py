#!/usr/bin/env python3
"""Boot a bricked SN110 from a known-good .chk image in RAM, over JTAG.

Nothing is written to flash. Once the good image is running, reinstall it
with the device's own installer (tools/restore.sh), which rewrites blk5.

The whole image runs from RAM: the kernel loads its root filesystem from
the RAM copy (gzip ramdisk at block 536 of blk0 = RAM offset 0x86000). So
this also tests a new image without flashing it.

How it works (verified on 2026-12-06 against a board whose blk5 held a
make_chk.py image with its kernel data zeroed):

  1. Catch the CPU in a debuggable state. A broken image can lock the CPU
     up within ~1-2 s of power-on, after which it ignores debug requests.
     The script restarts OpenOCD every ~1.5 s and tries to halt; you
     power-cycle the board while it runs. A halt only counts if CPSR is
     sane (not 0xFFFFFFFF, which is what a powering-down chip returns).
  2. Re-run the bootloader from its start (flash alias 0x10001000) with a
     hardware breakpoint at 0x10001150, i.e. just after it has copied
     blk5 (or blk3 on a bad checksum) into RAM at address 0.
  3. Overwrite that RAM copy with the good image (bytes 4..0x1E0000).
  4. Set r5 = 0xBACBAC01 and resume at 0x10001150. The loader jumps to
     RAM 0x1160; with the r5 marker set, the v2.10.5 code there goes
     straight to its kernel start.

Hardware notes:
  - JTAG: SEGGER J-Link (10-pin Cortex Debug) wired straight to the board
    pads with a short ribbon. Long wires broke debug reads.
  - Keep the computer off its charger AND external monitors while the
    J-Link is connected (a laptop on battery): their ground path knocks the
    J-Link off USB whenever the PoE is plugged or unplugged.

Usage:
    python3 tools/jtag_ramboot.py [--image CHK] [--speed KHZ] [--no-verify]

Copyright (c) 2026 SN110 Open Firmware Contributors
SPDX-License-Identifier: MIT
"""

import argparse
import os
import re
import socket
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from make_chk import MAX_CHK_SIZE, kernel_version, verify_chk  # noqa: E402

DEFAULT_IMAGE = 'dump/official-firmware/sn110-2_10_5.chk'
LOADER_START = 0x10001000      # bootloader entry, via the flash alias
LOADER_FIRST_WORD = 0xE3A000D3  # mov r0, #0xd3
BP_AFTER_COPY = 0x10001150     # after copy + checksum, before jump to RAM
RAM_IMAGE_BASE = 0x4           # the loader copies image bytes 4.. to RAM 4..
BOOT_MARKER = 0xBACBAC01       # r5 value that skips the cross-bank detour
TCL_PORT = 6666

OPENOCD_HEAD = """\
source [find interface/jlink.cfg]
transport select jtag
adapter speed 50
jtag newtap ns7520 cpu -irlen 4 -expected-id 0x1f0f0f0f
target create ns7520.cpu arm7tdmi -chain-position ns7520.cpu
"""

CATCH_CFG = OPENOCD_HEAD + """\
init
arm7_9 dbgrq enable
if {[catch {halt 1500}]} { echo "RESULT: NOHALT"; shutdown error }
set cs [capture {reg cpsr force}]
if {[regexp {0xffffffff|0x00000000} $cs]} { echo "RESULT: BADCPSR"; shutdown error }
echo "RESULT: HALTED $cs"
shutdown
"""

SERVER_CFG = OPENOCD_HEAD + """\
init
poll off
"""


class Tcl:
    """Minimal client for the OpenOCD TCL server (commands end with 0x1a)."""

    def __init__(self, port=TCL_PORT, timeout=600):
        deadline = time.time() + 10
        while True:
            try:
                self.sock = socket.create_connection(('127.0.0.1', port), timeout=timeout)
                return
            except OSError:
                if time.time() > deadline:
                    raise
                time.sleep(0.5)

    def __call__(self, cmd):
        self.sock.sendall(cmd.encode() + b'\x1a')
        buf = b''
        while not buf.endswith(b'\x1a'):
            chunk = self.sock.recv(65536)
            if not chunk:
                raise RuntimeError('OpenOCD closed the connection')
            buf += chunk
        return buf[:-1].decode('latin1').strip()

    def reg(self, name):
        m = re.search(r'0x([0-9a-f]{8})', self(f'capture {{reg {name} force}}'))
        return int(m.group(1), 16) if m else None

    def word(self, addr):
        m = re.search(r':\s*([0-9a-f]{8})', self(f'capture {{mdw 0x{addr:x} 1}}'))
        return int(m.group(1), 16) if m else None


def fail(msg):
    print(f"❌ {msg}", file=sys.stderr)
    sys.exit(1)


def catch_halt(cfg_path, seconds):
    print("Step 1: catching the CPU")
    print("  ➜ Power-cycle the SN110 now (unplug PoE, wait ~5 s, plug back in).")
    print(f"    Trying for up to {seconds} s...\n")
    end = time.time() + seconds
    n = 0
    while time.time() < end:
        n += 1
        try:
            # OpenOCD writes its log and echo output to stderr
            out = subprocess.run(['openocd', '-f', cfg_path], stdout=subprocess.PIPE,
                                 stderr=subprocess.STDOUT, text=True, timeout=30).stdout
        except subprocess.TimeoutExpired:
            out = ''
        v = re.search(r'VTarget = ([0-9.]+) V', out)
        r = re.search(r'RESULT: (\w+)(.*)', out)
        status = r.group(1) if r else ('no J-Link' if 'No J-Link' in out else 'no target')
        print(f"  #{n:3d} VTarget={v.group(1) if v else '?':>6} {status}")
        if r and r.group(1) == 'HALTED':
            print(f"  ✅ Halted ({r.group(2).strip()})\n")
            return
    fail("CPU was never caught. Check the J-Link stays on USB during the power cycle.")


def main():
    parser = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    parser.add_argument('--image', default=DEFAULT_IMAGE,
                        help=f'Known-good .chk to boot (default: {DEFAULT_IMAGE})')
    parser.add_argument('--speed', type=int, default=1000,
                        help='JTAG kHz for the bulk RAM load (default: 1000; halting uses 50)')
    parser.add_argument('--no-verify', action='store_true',
                        help='Skip reading the RAM image back after loading')
    parser.add_argument('--catch-seconds', type=int, default=300)
    parser.add_argument('--skip-catch', action='store_true',
                        help='Skip the power-cycle catch: the CPU is already halted, or the board is healthy and can be halted directly')
    args = parser.parse_args()

    with open(args.image, 'rb') as f:
        image = f.read()
    ok, _, _ = verify_chk(image)
    if not ok or len(image) > MAX_CHK_SIZE:
        fail(f"{args.image} is not a valid .chk image")
    print(f"Image: {args.image}\n  {kernel_version(image)[0]}\n")

    tmp = tempfile.mkdtemp(prefix='sn110-ramboot-')
    catch_cfg = os.path.join(tmp, 'catch.cfg')
    server_cfg = os.path.join(tmp, 'server.cfg')
    body_path = os.path.join(tmp, 'body.bin')
    readback_path = os.path.join(tmp, 'readback.bin')
    with open(catch_cfg, 'w') as f:
        f.write(CATCH_CFG)
    with open(server_cfg, 'w') as f:
        f.write(SERVER_CFG)
    # Pad to the full copy length with 0xFF, like erased flash
    body = image[RAM_IMAGE_BASE:] + b'\xff' * (MAX_CHK_SIZE - len(image))
    with open(body_path, 'wb') as f:
        f.write(body)

    if not args.skip_catch:
        catch_halt(catch_cfg, args.catch_seconds)

    print("Step 2: re-running the bootloader up to its RAM handoff")
    server = subprocess.Popen(['openocd', '-f', server_cfg],
                              stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    try:
        tcl = Tcl()
        tcl('capture {poll}')
        if tcl('ns7520.cpu curstate') != 'halted':
            # A healthy, running board can simply be halted
            tcl('arm7_9 dbgrq enable')
            tcl('capture {catch {halt 2000}}')
            if tcl('ns7520.cpu curstate') != 'halted':
                fail("CPU is not halted and does not respond to halt. "
                     "Run again without --skip-catch.")
        if tcl.word(LOADER_START) != LOADER_FIRST_WORD:
            fail(f"Bootloader not found at 0x{LOADER_START:08X}")

        tcl('reg cpsr 0xd3')
        tcl(f'reg pc 0x{LOADER_START:x}')
        tcl(f'bp 0x{BP_AFTER_COPY:x} 4 hw')
        tcl('resume')
        halt_msg = tcl('capture {catch {wait_halt 8000} e; set e}')
        if 'breakpoint' not in halt_msg:
            fail(f"Bootloader did not reach 0x{BP_AFTER_COPY:08X}: {halt_msg}")
        tcl(f'rbp 0x{BP_AFTER_COPY:x}')
        stored, computed = tcl.reg('r1'), tcl.reg('r2')
        picked = 'blk5' if stored == computed else 'blk3 (blk5 checksum failed)'
        print(f"  ✅ Loader copied {picked} into RAM "
              f"(stored 0x{stored:08X}, computed 0x{computed:08X})\n")

        print(f"Step 3: loading {len(body)} bytes into RAM at {args.speed} kHz")
        tcl(f'adapter speed {args.speed}')
        print('  ' + tcl(f'capture {{load_image {body_path} 0x{RAM_IMAGE_BASE:x} bin}}')
              .splitlines()[-1])
        if not args.no_verify:
            tcl(f'capture {{dump_image {readback_path} 0x{RAM_IMAGE_BASE:x} {len(body)}}}')
            with open(readback_path, 'rb') as f:
                if f.read() != body:
                    fail("RAM readback does not match the image. Not booting it.")
            print("  ✅ RAM readback matches")
        tcl('adapter speed 50')

        print("\nStep 4: starting the image")
        tcl(f'reg r5 0x{BOOT_MARKER:x}')
        tcl(f'reg pc 0x{BP_AFTER_COPY:x}')
        tcl('resume')
        print("  ✅ Running. The LCD should show the IP address within ~30 s.")
        print("     This boot lives in RAM only: do not power off. Reinstall the")
        print("     image to flash with:  ./tools/restore.sh <device-ip>")
    finally:
        server.terminate()  # leaves the CPU running


if __name__ == '__main__':
    main()
