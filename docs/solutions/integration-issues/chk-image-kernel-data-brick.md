---
title: "SN110 won't boot after a flash install: make_chk.py zeroed the kernel data stored after the compressed filesystem"
category: integration-issues
date: 2026-12-06
tags:
  - sn110
  - ns7520
  - arm7tdmi
  - bootloader
  - chk-format
  - firmware-install
  - make_chk
  - jtag
  - openocd
  - j-link
  - recovery
component: firmware/build-toolchain, firmware/deploy, recovery
severity: critical
symptoms:
  - "Device never comes back after tools/install.sh: LCD blank, no ping, no BOOTP"
  - "JTAG chip ID reads fine; the CPU loops through the bootloader and resets"
  - "Both flash banks have valid .chk checksums, so the flash is NOT corrupted"
  - "The kernel starts at RAM 0x1194 and dies before printing anything"
root_cause: "A .chk image is kernel code, then the gzip filesystem, then ~41 KB of kernel data at fixed addresses. make_chk.py treated everything after the gzip start as filesystem and rebuilt the image as kernel + new gzip + zeros, wiping that data. The checksum was still valid, so the bootloader started the image, and the kernel crashed immediately on every boot."
related:
  - tools/make_chk.py
  - tools/install.sh
  - tools/restore.sh
  - tools/extract_chk.py
  - tools/jtag_ramboot.py
  - docs/recovery/jtag-recovery.md
  - docs/reference/flash-filesystem.md
  - docs/solutions/integration-issues/ram-filesystem-persistence-across-reboot.md
---

# Broken .chk images: kernel data after the filesystem was zeroed

## Problem

After `tools/install.sh` flashed a custom image, the SN110 never booted
again. At first this looked like corrupted flash, and earlier JTAG attempts
seemed to show that debug reads were broken on this chip. Neither was true.

## Investigation

1. **Wiring.** With long jumper wires, every JTAG memory read returned a
   register value. A short ribbon soldered straight to the JTAG pads fixed
   it: reads were exact at 50 kHz–1 MHz.
2. **USB drops.** Plugging or unplugging the PoE knocked the J-Link off USB
   while the computer was grounded through its charger or external monitors.
3. **Flash dump.** A full 4 MB dump, read twice with identical results,
   showed both banks with **valid** checksums: blk3 = factory v2.10.5, and
   blk5 = byte-identical to `build/sn110-custom.chk` (built on v2.6.11).
4. **First, wrong conclusion.** blk5's kernel (Sep 2003) is older than the
   board's v2.10.5 (Nov 2004), so this looked like a downgrade. Booting
   v2.10.5 from RAM and reinstalling it worked, which seemed to confirm it.
5. **Same failure on v2.10.5.** The first custom image built on the v2.10.5
   base bricked the board the same way. Breakpoints showed the bootloader
   accepting blk5 (checksum `0xAAA597F2`), handing off, and the kernel
   starting at `0x1194` and dying with an empty log.
6. **Root cause.** The kernel's startup loads its BSS bounds and stack
   pointer from `0x1B3D00`, which is *after* the gzip filesystem. Stock
   images carry about 41 KB of kernel data there (v2.10.5: from `0x1B3CA2`
   to `0x1BDE70`). `make_chk.py` had rebuilt images as kernel code + gzip +
   zeros. In the installed v2.6.11-based image that region held 0 non-zero
   bytes against 4,548 in stock v2.6.11.
7. **A false lead.** With the packing fixed, the full image still hung
   after the boot splash in two RAM boots (abort loop, exception vectors at
   address 0 overwritten). Bisecting pointed at a 12th entry in `/usr/bin`,
   but stock v2.10.5 with 12 entries booted, and the "failing" image booted
   on a later retry. The hang is intermittent and specific to RAM boots,
   which restart the bootloader without a hardware reset.

## Solution

1. `make_chk.py` replaces only the gzip stream, zero-padded to the original
   length, and fails the build if any other byte differs from the base.
2. Recovery: `tools/jtag_ramboot.py` boots a good image from RAM (kernel
   *and* filesystem). Then `tools/install.sh` or `tools/restore.sh`
   reflashes blk5 with the device's own installer.

## Prevention

- Test every new image with `jtag_ramboot.py --skip-catch --image <chk>`
  before flashing it. Nothing is written to flash, and a power cycle undoes
  it. If a RAM boot hangs after the splash, retry before blaming the image.
- `make_chk.py` re-reads each finished image and checks every file, zone
  and inode, and that nothing outside the gzip slot changed.
- As a precaution, `install.sh` / `restore.sh` refuse an image whose kernel
  is older than the device's (`make_chk.py --check-device`). The default
  base is v2.10.5 (`tools/extract_chk.py` pulls it from a flash dump).
  Whether stock v2.6.11 runs on 2004 boards is untested.
