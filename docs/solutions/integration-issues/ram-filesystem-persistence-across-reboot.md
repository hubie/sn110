---
title: "File changes lost on reboot: uClinux RAM-based Minix filesystem requires full flash image rebuild to persist firmware"
category: integration-issues
date: 2026-05-06
tags:
  - uclinux
  - minix-filesystem
  - flash-image
  - ram-disk
  - persistence
  - arm7tdmi
  - ns7520
  - shownet
  - sn110
  - chk-format
  - eflash
  - firmware-install
  - reverse-engineering
component: firmware/build-toolchain, firmware/deploy
severity: critical
symptoms:
  - "Custom firmware copied to /usr/bin/lxnetdmx runs correctly but reverts to factory firmware after power cycle"
  - "sync and clean reboot via reboot.cgi do not persist file changes"
  - "cp, rm, chmod all succeed at runtime but changes are lost on reboot"
  - "No write errors reported — filesystem appears writable but is actually a RAM copy"
root_cause: "Minix v1 filesystem is decompressed from flash into RAM at boot; all file operations modify only the volatile RAM copy, requiring a full .chk flash image rebuild via eflash/wflash/vflash to persist changes"
related:
  - tools/make_chk.py
  - tools/install.sh
  - tools/restore.sh
  - tools/fetch_base_image.sh
  - docs/reference/flash-filesystem.md
  - docs/getting-started/deploying.md
  - notes/solutions/reverse-engineering/strand-chk-firmware-checksum-algorithm.md
  - SAFETY.md
---

# File Changes Lost on Reboot: RAM-Based Filesystem Persistence

## Problem

Custom firmware copied to the SN110's filesystem via `cp` runs correctly but does not survive a power cycle. After reboot, the device reverts to the original Strand factory firmware. Even running `sync` before a clean reboot has no effect. No write errors are reported at any point — the filesystem appears fully writable.

## Investigation

1. **Copied firmware** via FTP + `cp /tmp/lxnetdmx /usr/bin/lxnetdmx` — firmware ran correctly until the next reboot.
2. **Power cycled** — device reverted to factory 449KB binary; our 26KB binary was gone.
3. **Tried `sync` + clean reboot** via `reboot.cgi` — still reverted, confirming file-level ops don't persist.
4. **Discovered RAM filesystem architecture** — `/dev/root` is a ramdisk. The Minix v1 filesystem is decompressed from flash into RAM at boot. All writes go to RAM only.
5. **Reverse-engineered the `.chk` firmware format** — found 4KB header (checksum + padding), uncompressed ARM kernel (540KB), and gzip-compressed Minix filesystem at payload offset 0x84000.
6. **Decompressed the filesystem** — `zlib.decompress(data, 31)` (wbits=31 for gzip format); Python's standard `gzip.decompress()` fails on this data.
7. **Parsed the Minix v1 filesystem** — read superblock, inode table, directory entries; located `/usr/bin/lxnetdmx` at inode 70 (415,200 bytes, 406 data zones + 1 indirect block).
8. **Replaced the binary in-place** — zeroed old data zones, wrote new firmware into reused zone numbers, updated inode metadata, freed 380 unused zones in the zone bitmap.
9. **Rebuilt the `.chk` image** — recompressed filesystem with gzip, prepended kernel, padded to original payload size, recalculated checksum. Verified round-trip integrity.
10. **Built install tooling** — `make_chk.py` builds a custom `.chk`; `install.sh` uploads via FTP and triggers the device's standard flash-write sequence.
11. **Copyright compliance** — moved from distributing the base `.chk` in the repo to `fetch_base_image.sh`, which downloads from the Internet Archive with SHA-256 verification.

## Root Cause

The SN110 (ARM7TDMI NS7520, uClinux, Linux 2.0.38) stores its entire root filesystem as a **gzip-compressed Minix v1 image inside the flash firmware blob** (the `.chk` file). At boot, the bootloader decompresses this image into a RAM disk mounted as `/dev/root`. Every file operation — `cp`, `rm`, `chmod`, even `sync` — modifies **only the volatile RAM copy**. There is no journaling, no write-back, no flash filesystem layer.

The **only persistence mechanism** is rewriting the entire flash partition using the low-level tools `eflash`/`wflash`/`vflash` with a correctly formatted `.chk` image. This is identical to what Strand's own firmware updater (`flashsw.sh`) does.

**Mental model**: Think of the device like a live CD — flash is the ISO image, RAM is the session. You can modify files in the session, but they vanish when you "eject."

## Solution

### `.chk` Image Format (Fully Reverse-Engineered)

```
Offset 0x0000:  4 bytes        LE uint32 checksum
Offset 0x0004:  4092 bytes     Zero padding
Offset 0x1000:  540,672 bytes  Uncompressed ARM kernel
Offset 0x85000: ~1.2 MB        Gzip-compressed Minix v1 filesystem
Trailing:       ~41 KB         Zero padding to original payload length
```

Checksum algorithm: sum of all LE uint32 words from byte 4 to EOF, skipping any word equal to `0xFFFFFFFF`

### Build-Time: Custom `.chk` Generation (`tools/make_chk.py`)

```python
# Extract components from .chk
payload = chk_data[0x1000:]        # Skip 4KB header (checksum + padding)
kernel  = payload[:0x84000]        # ARM kernel (uncompressed, ~540KB)
gz_data = payload[0x84000:]        # Gzip-compressed Minix v1 filesystem
fs_bytes = bytearray(zlib.decompress(gz_data, 31))  # wbits=31 for gzip

# Parse Minix superblock, locate /usr/bin/lxnetdmx inode
# Replace file content in filesystem (reuse zones, update inode, free extras)
# Recompress filesystem, reassemble payload, compute checksum

checksum = sum(w for w in le_uint32_words_from_byte4_to_eof if w != 0xFFFFFFFF) & 0xFFFFFFFF
new_chk = struct.pack('<I', checksum) + b'\x00' * 4092 + kernel + new_gz_data
```

### Install-Time: Flash Write Sequence (`tools/install.sh`)

The install script builds the custom `.chk`, uploads it to the device via FTP, then triggers the standard Strand flash update:

```sh
# Device-side flash sequence (triggered via /etc/rc mechanism)
nodecfg checksum /tmp/sn110.chk    # Validate checksum before flashing
eflash /dev/blk5                    # Erase flash partition
vflash . /dev/blk5                  # Verify erase succeeded
wflash /tmp/sn110.chk /dev/blk5    # Write new image to flash
vflash /tmp/sn110.chk /dev/blk5    # Verify write matches image
reboot.cgi                          # Reboot into new firmware
```

### Copyright-Safe Distribution (`tools/fetch_base_image.sh`)

The official `.chk` is Strand/Philips copyrighted material. Users obtain their own copy:

```bash
# Downloads from the Internet Archive (Wayback Machine, archived 2003-12-14)
# Verifies SHA-256: b1ef9b4cdf6761e5cacb846d2f2d567a35948a30f45611b6c85d52985c3aad15
# Verifies file size: 1,803,888 bytes
./tools/fetch_base_image.sh
```

This follows the ROM patching model: distribute the tool and patch, not the base ROM.

## Caveats & Gotchas

| Issue | Detail |
|-------|--------|
| **`gzip.decompress()` fails** | Use `zlib.decompress(data, 31)` instead — wbits=31 signals gzip format to zlib; Python's gzip module chokes on trailing data after the compressed stream |
| **Filesystem size must match** | Recompressed fs + kernel must fit within original payload size; pad with zeros if smaller |
| **Zone reuse is critical** | Don't append new zones — reuse the original file's zone numbers to avoid fragmenting or overflowing the zone bitmap |
| **No partial updates** | Every change requires rebuilding and reflashing the entire `.chk` image |
| **Checksum is non-standard** | Simple sum of LE uint32 words (bytes 4→EOF) plus magic constant 9, masked to 32 bits |
| **Flash write is destructive** | Interrupted flash writes can brick the device (recoverable via BOOTP/TFTP or JTAG) |
| **Version mismatch possible** | Device may have a different firmware version (449KB) than the Wayback Machine `.chk` (415KB lxnetdmx) — the install replaces the binary either way |

## Recovery

If something goes wrong during or after flash:

| Layer | Recovery Method |
|-------|-----------------|
| **`restore.sh`** | Reflashes the original `.chk` — one-command recovery |
| **telnetd/aftpd** | Started before lxnetdmx in `/etc/rc` — survive binary crashes |
| **Boot watchdog** | Auto-restarts crashed binary; skips if binary missing |
| **BOOTP/TFTP** | Device falls back to network boot on flash corruption |
| **Backup flash slot** | `/dev/blk3` contains secondary firmware image |
| **JTAG pads** | Physical debug pads on board — nuclear option for total recovery |

## Prevention & Best Practices

### Key Lessons

1. **On embedded uClinux with ramdisk root, assume nothing persists**. File operations that succeed silently are the most dangerous trap — they work perfectly in RAM but vanish on reboot.

2. **Always verify persistence with a power cycle**, not just a clean reboot. On some embedded systems, clean reboot may preserve RAM state briefly.

3. **Use the device's own flash tooling** (`eflash`/`wflash`/`vflash`) rather than trying to invent a new persistence mechanism. These tools exist because they're the only way.

4. **Treat flash writes as atomic, whole-image operations**. There is no in-place file update — the entire compressed filesystem is one blob.

### Safety Guardrails in Place

**Build-time** (`make_chk.py`):
- Minix magic number validation (0x138F)
- Input and output checksum verification
- Readback verification after replacement (byte-for-byte)
- Cannot grow file beyond original zone allocation

**Flash-time** (`install.sh`):
- Network connectivity check before proceeding
- Device-side `nodecfg checksum` validation (aborts before erasing if checksum fails)
- Post-write verification via `vflash`
- LCD "DO NOT POWER OFF" warning during flash

**Recovery** (`restore.sh`):
- Original `.chk` checksum verified before upload
- Uses identical flash sequence as install

### Test Recommendations

Key test cases for `make_chk.py`:

- **Round-trip integrity**: decompress → modify → recompress → decompress → verify all files unchanged except target
- **Checksum validation**: verify known-good `.chk`, detect single-bit corruption, detect truncation
- **File replacement**: smaller file frees zones correctly, maximum-size file uses all zones, other files preserved
- **Error handling**: firmware too large for available zones, missing base image, corrupt base image, path not found
- **Minix structural integrity**: zone bitmap consistency, superblock preservation, directory traversal integrity

## Cross-References

- **[Flash Filesystem Architecture](../../reference/flash-filesystem.md)** — Technical reference on flash layout and `.chk` format
- **[Deployment Guide](../../getting-started/deploying.md)** — Step-by-step install/restore workflow
- **[Safety & Recovery](https://github.com/hubie/sn110/blob/main/SAFETY.md)** — Risk model, what can brick the device, recovery procedures
- **[Checksum Algorithm Notes](https://github.com/hubie/sn110/blob/main/notes/solutions/reverse-engineering/strand-chk-firmware-checksum-algorithm.md)** — Detailed reverse-engineering of the `.chk` checksum
