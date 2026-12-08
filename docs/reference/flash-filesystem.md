# Flash Filesystem

The SN110's persistent storage is a Minix v1 filesystem on ~3 MB of Intel flash
memory. Understanding the flash layout is important for recovery, firmware
updates, and avoiding bricking the device.

## Flash Chip

| Parameter | Value |
|-----------|-------|
| **Chip** | Intel TE28F320C3-B (bottom boot) |
| **Size** | 4 MB (0x400000) |
| **Bus width** | 16-bit |
| **Interface** | CFI (Common Flash Interface) |
| **Geometry** | 8 x 8KB boot blocks (0x00000-0x0FFFF) + 63 x 64KB main blocks (0x10000-0x3FFFFF) |
| **Base address** | 0x00000000 at power-on; 0x04000000 after bootloader remap |

## Flash Layout

From the kernel boot log (`Blkmem 7 disk images`) and a full JTAG dump
(2026-12-06). Addresses are the kernel's view: flash at `0x10000000`, RAM at
`0`.

| Block | Range | Flash offset | Purpose | Notes |
|-------|-------|--------------|---------|-------|
| blk0 | `0x00000000`–`0x00FFFFFF` | — | All 16 MB of RAM | |
| blk1 | `0x10000000`–`0x1000FFFF` | `0x000000` | Boot blocks (64 KB) | Erased first by `eflash` |
| blk2 | `0x10000000`–`0x103FFFFF` | `0x000000` | All of flash | Default target for `wflash` |
| blk3 | `0x10000000`–`0x101DFFFF` | `0x000000` | **Backup** firmware image. Also holds the bootloader (`0x1000`) | Written by `flashsw.sh` only for `/tmp/sn110bk.chk` |
| blk4 | `0x101E0000`–`0x101FFFFF` | `0x1E0000` | Factory self-test log ("Strand Lighting SN110 test results log") | |
| blk5 | `0x10200000`–`0x103DFFFF` | `0x200000` | **Main** firmware image | Written by `flashsw.sh` for `/tmp/sn110.chk` |
| blk6 | `0x103E0000`–`0x103FFFFF` | `0x3E0000` | Configuration text (`nodeaddr = ...`, etc.) | |

blk5 and blk6 are cut off in the captured boot log. Their ranges are
inferred from the pattern and confirmed by what the dump holds at those
offsets. The `.chk` file is written in its entirety to the block device:
checksum header and all. Each image partition is `0x1E0000` bytes, so a
`.chk` must not be larger than that.

The installation guide calls blk5 the **main bank** and blk3 the **backup
bank**. This project's tools only ever write blk5. They never write blk3,
because blk3 also holds the bootloader: a failed write there leaves a node
that only JTAG can recover.

The Minix root filesystem is a RAM disk. The kernel decompresses it from the
image at boot (`RAMDISK: Compressed image found at block 536`).

## Boot Process

The bootloader is the code at offset `0x1000` of blk3. For an annotated
walk-through, see
[JTAG Recovery → Bootloader reference](../recovery/jtag-recovery.md#bootloader-reference).

1. Sets up the NS7520 (PLL, GPIO, memory controller). Flash moves to
   `0x10000000` and SDRAM to `0x00000000`.
2. Copies `0x1E0000` bytes of **blk5** into RAM, summing the `.chk` checksum
   as it goes (the same algorithm as `nodecfg checksum`).
3. If the sum matches blk5's stored checksum, the blk5 copy is kept.
   Otherwise **blk3** (the backup) is copied into RAM instead.
4. Jumps to RAM `0x1160`, inside the copied image. The kernel starts, and
   the gzip-compressed Minix filesystem is loaded as the root RAM disk.

!!! danger "A valid checksum does not mean the image will run"
    The bootloader only checks the checksum. An image that is valid but does
    not run is started anyway, and the bootloader never falls back to blk3.
    On 2026-12-06 a `make_chk.py` image whose kernel data had been zeroed
    did exactly that. See
    [JTAG Recovery](../recovery/jtag-recovery.md#what-went-wrong-on-2026-12-06).
    `make_chk.py` now keeps everything outside the gzip stream unchanged, and
    `install.sh` / `restore.sh` also refuse an image with an older kernel
    than the device's.

!!! warning "The checksum covers the image, not the filesystem"
    A corrupted Minix filesystem inside a correctly checksummed image still
    boots the kernel, which then panics on mount.

## Firmware Versions

| Version | Kernel | Source | Safe base for |
|---------|--------|--------|---------------|
| v2.6.11 | #27, 5 Sep 2003 (rtl@k2.pyewack.net) | Public (Wayback Machine, `tools/fetch_base_image.sh`) | Only boards that run v2.6.11 |
| v2.10.5 | #257, 24 Nov 2004 (mainr@charon.stranduk.com) | Extracted from blk3 of a JTAG flash dump (`tools/extract_chk.py`) | Boards shipped with v2.10.x (board dated 16/08/2004) |
| v2.10.7 | #28, 20 Dec 2004 (rtl@charon.stranduk.com) | Read from blk5 of a second unit with `tools/dump_node.py`. The development unit also ran it before its first custom install. Its backup bank (blk3) holds the same v2.10.5 image. | Does not work yet: the node hangs (changed DMX driver) |

To check what a device runs: `telnet <ip>` then `cat /proc/version`, or run
`python3 tools/make_chk.py --check-device <ip>`.

## Minix Filesystem

| Parameter | Value |
|-----------|-------|
| **Type** | Minix v1 |
| **Magic** | 0x138F (little-endian) |
| **Max filename** | 14 characters (v1) or 30 (v2) |
| **Journaling** | None |

### Key Directories

```
/
  bin/          System utilities (sh, cat, ls, etc.)
  usr/bin/      User binaries (lxnetdmx, sn110lcd, dmxtst, nodecfg, etc.)
  etc/          Configuration files
    220node.cfg   Node configuration
    ifup-eth0     Network initialization script
  tmp/          RAM disk (lost on reboot -- safe for testing)
  dev/          Device files (dmx0, dmx1, lcd0, blk0-6, etc.)
  var/run/      PID files
```

### Important Files

| File | Purpose |
|------|---------|
| `/etc/220node.cfg` | Node configuration (IP, hostname, protocol, ports) |
| `/etc/ifup-eth0` | Network setup script (generated by config system) |
| `/usr/bin/lxnetdmx` | Factory DMX daemon (replaced by sn110dmx) |
| `/usr/bin/sn110lcd` | Factory LCD utility |
| `/usr/bin/nodecfg` | Strand config tool (reads/writes 220node.cfg to flash) |
| `/usr/bin/flashsw.sh` | Firmware update script (validates .chk, erases, writes) |
| `/var/run/lxnetdmx.pid` | PID file for the DMX daemon |

## Firmware Update (.chk Format)

Strand firmware updates use `.chk` files with this format:

```
Offset    Size     Content
0x0000    4        Checksum (32-bit little-endian)
0x0004    4092     Zero padding
0x1000    ~530 KB  Uncompressed kernel (starts with the bootloader code)
varies    ~1.2 MB  Gzip-compressed Minix filesystem
                   (0x85000 in v2.6.11, 0x86000 in v2.10.5)
after it  ~41 KB   More kernel data, at fixed addresses
                   (v2.10.5: gzip ends 0x1B3CA2, image ends 0x1BDE70)
```

The filesystem offset is fixed for a given kernel, because the kernel loads
the RAM disk from that block. The kernel data after the gzip stream is read
at fixed addresses by the kernel's startup code (for example its BSS bounds
and stack pointer at `0x1B3D00`). `make_chk.py` therefore replaces only the
gzip stream, zero-padding it to the original length, and checks that every
other byte matches the base image.

The checksum algorithm: sum of all little-endian uint32 words from byte 4 to
EOF, **skipping any word equal to `0xFFFFFFFF`**. The device's `nodecfg`
pre-fills its read buffer with `0xFF` and excludes unmodified positions, which
also skips legitimate `0xFFFFFFFF` data values in the file.

The factory update process (`flashsw.sh`):

1. `nodecfg checksum` validates the .chk file
2. `eflash /dev/blk5` erases the firmware partition (also erases blk1 and blk2 first to free RAM)
3. `vflash . /dev/blk5` verifies erasure
4. `wflash <file> /dev/blk5` writes the **entire .chk** (including checksum header) to the block device
5. `vflash <file> /dev/blk5` verifies the write byte-for-byte
6. Reboot

## Safe Flash Write Practices

!!! danger "Writing to flash can brick the device"
    Always keep a backup of the original firmware. Test new binaries from
    `/tmp/` (RAM disk) before writing to flash.

### Safe Testing (RAM disk)

```bash
# Upload to /tmp/ -- lost on reboot, no risk to flash
curl -s -T build/sn110dmx.bflt ftp://192.168.1.50/tmp/sn110dmx
```

### Persistent Installation (Flash Image)

File-level operations (`cp`, `rm`, `chmod`, even `sync`) only modify the
RAM copy of the filesystem — **changes are lost on reboot**. The only way
to persist changes is to rebuild the entire flash partition image:

```bash
# Build a custom .chk image with our firmware
python3 tools/make_chk.py

# Upload to device and trigger flash update
./tools/install.sh 192.168.1.50
```

See [Deploying to the Device](../getting-started/deploying.md) for the full
procedure.

### Config Persistence

Device configuration (`nodecfg`) uses a **separate flash area** that persists
independently of the filesystem image. The `nodecfg` utility writes directly
to its own flash region, so config changes survive reboots without reflashing.

## Analysis Tool

The project includes `tools/analyze_flash.py` for analyzing flash dumps:

```bash
python3 tools/analyze_flash.py scan dump/sn110_full_flash.bin
python3 tools/analyze_flash.py diagnose dump/sn110_full_flash.bin
python3 tools/analyze_flash.py extract dump/sn110_full_flash.bin output_dir/
```

To pull both firmware banks out of a full 4 MB dump as checked `.chk` files
(for example, to get the right install base for a board):

```bash
python3 tools/extract_chk.py dump/sn110_flash_2026-12-06_jtag.bin
python3 tools/make_chk.py --info --base dump/official-firmware/sn110-2_10_5-blk3.chk
```
