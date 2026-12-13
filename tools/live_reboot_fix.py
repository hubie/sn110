#!/usr/bin/env python3
"""Repair the reboot hang in the node's RUNNING kernel before a flash.

The new firmware's kernel is repaired when the image is built (kernel_fix.py,
fix_reset). But the reboot at the end of the flash is done by the kernel that
runs now. When that is Strand's own kernel (the first install), the reboot
can hang until the node is switched off and on: in testing, 2 of 2 first
installs did (2026-12-10).

This uploads build/rebootfix.bflt (src/rebootfix/rebootfix.c) to the node's
RAM filesystem, runs it over telnet and removes it. It patches
hard_reset_now() in the kernel's code in RAM only; nothing in flash changes,
and the patch is gone after the reboot.

Usage: live_reboot_fix.py IP
Exit status 0 when the running kernel is fixed (now or already), 1 otherwise.
A failure here is not a reason to stop an install: the node may then need a
power cycle after the flash, as before.

Copyright (c) 2026 SN110 Open Firmware Contributors
SPDX-License-Identifier: MIT
"""

import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from fetch_device_base import Telnet, ftp_connect  # noqa: E402

REBOOTFIX_BFLT = 'build/rebootfix.bflt'


def live_reboot_fix(ip):
    """Return the program's result line ('fixed at 0x...', 'already fixed', ...)."""
    ftp = ftp_connect(ip)
    ftp.set_pasv(False)
    with open(REBOOTFIX_BFLT, 'rb') as f:
        ftp.storbinary('STOR /tmp/rebootfix', f)
    ftp.quit()
    tn = Telnet(ip)
    try:
        # Strand's own daemon can keep the node busy: the answer may take a
        # few seconds, so read until it arrives (or give up after 15 s).
        out = tn.run('chmod 755 /tmp/rebootfix', 0.5)
        out += tn.run('/tmp/rebootfix', 1.0)
        for _ in range(14):
            if re.search(r'rebootfix: .*\n', out):
                break
            out += tn.run('', 1.0)
        tn.run('rm /tmp/rebootfix', 0.5)
    finally:
        tn.close()
    m = re.search(r'rebootfix: (.*)', out)
    return m.group(1).strip() if m else f'no answer ({out.strip()[:60]!r})'


def main():
    if len(sys.argv) != 2:
        print(__doc__.split('\n\n')[0])
        sys.exit(2)
    try:
        result = live_reboot_fix(sys.argv[1])
    except (OSError, EOFError, RuntimeError) as e:
        result = f'could not run ({e or type(e).__name__})'
    ok = result.startswith(('fixed', 'already fixed'))
    if result.startswith('fixed'):
        print("  ✅ Reboot hang repaired in the running kernel (RAM only) for the reboot after the flash")
    elif ok:
        print("  ✅ The running kernel already has the reboot fix")
    else:
        print(f"  ⚠️  Could not repair the running kernel's reboot ({result}).\n"
              "     If the node has not come back 3 minutes after the flash, switch it off and on.")
    sys.exit(0 if ok else 1)


if __name__ == '__main__':
    main()
