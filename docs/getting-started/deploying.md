# Deploying to the Device

The SN110 runs a minimal Linux environment with FTP and Telnet servers always
available. There are two deployment methods: permanent flash install
(recommended) and temporary RAM-based testing.

!!! warning "Read the recovery guide first"
    Before deploying custom firmware, make sure you understand the
    [recovery options](../recovery/network-recovery.md) in case something goes wrong.
    The device has multiple safety nets, but knowing them in advance saves stress.

## Prerequisites

- SN110 powered on and connected to your network
- Device IP address known (check the LCD display, or scan with `nmap`)
- Python 3 and `curl` installed on your workstation
- Firmware built: `make docker-bflt docker-cgi-bflt docker-flashread-bflt`
  (produces `build/sn110dmx.bflt`, `build/cgi_config.bflt` and
  `build/flashread.bflt`)

### The Base Firmware Image

The install process builds a custom flash image using the official Strand
firmware as a base (for the kernel and system utilities). This file is not
distributed with the project. **`install.sh` reads it from the node itself**,
so you do not need a JTAG dump:

1. `tools/fetch_device_base.py` uploads `flashread` (a 7 KB read-only CGI)
   into the node's RAM filesystem.
2. It downloads both firmware banks over HTTP
   (`/cgi-bin/flashread.cgi?bank=5` and `?bank=3`, about 3 s each).
3. It removes `flashread` again. Nothing on the node's flash changes.
4. It checks each bank (`.chk` checksum, kernel, firmware version, and
   whether it is a Strand image or ours) and writes the Strand image to
   `build/device-base.chk`. It prefers blk5, the bank the node boots, and
   uses blk3, the backup bank that normally holds the factory image, when
   blk5 already holds our firmware.

You can run it on its own to keep a copy:

```bash
python3 tools/fetch_device_base.py <node-ip> --output my-sn110-base.chk
```

Why a CGI: the node's FTP server refuses device files ("not a plain
file"), and the RAM filesystem has only about 430 KB free, too little for
a copy of a 1.9 MB bank.

To use an image you already have, set `BASE_CHK` (`ORIGINAL_CHK` for
`restore.sh`):

```bash
BASE_CHK=dump/official-firmware/sn110-2_10_5.chk ./tools/install.sh <node-ip>
```

!!! danger "The base must match the firmware your board runs"
    The base image's kernel must be **at least as new as the kernel on the
    device**. An older kernel may not support the board, and the bootloader
    starts any image with a valid checksum. `install.sh` and `restore.sh`
    check this before flashing and refuse an older kernel. With the
    default (read from the device), the base comes from the unit itself.

A JTAG flash dump still works as a source (`python3 tools/extract_chk.py
<flash_dump.bin>`), and is the way in when a node does not boot at all;
see [JTAG Recovery](../recovery/jtag-recovery.md).

To check an image without flashing anything:

```bash
DRY_RUN=1 ./tools/install.sh <node-ip>
```

## How Flash Install Works

!!! info "Why a full flash image?"
    The SN110's Minix filesystem is decompressed from flash into RAM at boot.
    All file-level operations (`cp`, `rm`, `chmod`) modify the RAM copy only —
    **changes are lost on reboot**. The only way to persist changes is to
    rebuild the entire flash partition image (`.chk` format) and write it using
    the device's `eflash`/`wflash`/`vflash` utilities.

The install process:

1. `tools/make_chk.py --with-web` takes the base `.chk` image, decompresses
   the Minix filesystem, puts our files in (see below), recompresses it, and
   rebuilds the `.chk` with a valid checksum. It then re-reads the finished
   image and checks every file, zone and inode before writing it out.
2. `install.sh` checks the image's kernel against the device's, then
   uploads it to `/tmp/sn110.chk` via FTP
3. The device's own `swinstal.sh` / `flashsw.sh` run the standard Strand
   update sequence: `nodecfg checksum` → `eflash` → `wflash` → `vflash` →
   reboot

### What the image contains

The kernel and everything else come unchanged from the base image. On top:

| Path | Change |
|------|--------|
| `/usr/bin/lxnetdmx` | Replaced by `sn110dmx` (the boot script starts and supervises it under this name) |
| `/cgi-bin/cgi_config` | Added: web UI CGI binary |
| `/cgi-bin/cfgget.cgi`, `cfgpost.cgi` | Replaced: config page and save handler |
| `/cgi-bin/fwget.cgi` | Added: firmware information page |
| `/etc/ifupdly.sh` | Added: re-applies network settings after a save |
| `/index.html` | Replaced: redirects to the config page |
| `/etc/rc` | Patched in two ways. (1) Strand's `sn110lcd` no longer runs as a background display daemon: our daemon drives the LCD, and with both running the display flickers between two layouts. `sn110lcd` itself stays, because the installer and boot script use it for one-shot messages; `--keep-sn110lcd` skips this part. (2) The watchdog loop's restart lines are rewritten. Strand's shell runs `if ... cmd &` in the *foreground*, so after any restart the loop blocked on that program and stopped checking for the install trigger. The restarts now use `if exists ... goto` and a plain `cmd &`. |

This is the same mechanism Strand used for official firmware updates.

## Automated Install (Recommended)

```bash
./tools/install.sh 192.168.1.50
```

The script:

1. Reads the Strand base image from the node (see above) and builds a
   custom `.chk` image with your firmware
2. Downloads the original `lxnetdmx` as a local backup (first time only)
3. Frees space on the device's RAM filesystem (deletes large binaries)
4. Uploads the `.chk` image to the device (~1.8 MB, takes a few seconds)
5. Verifies the upload byte-for-byte
6. Triggers the flash update via the `/etc/rc` install mechanism
7. The device erases, writes, verifies flash, then reboots (~30-60 seconds)

After reboot, the open firmware runs permanently — survives power cycles.

!!! danger "Do not power off during flashing"
    The flash update erases and rewrites the main firmware partition (blk5).
    If power is lost mid-write, blk5's checksum fails and the bootloader
    falls back to the backup partition (blk3). If that does not boot either,
    see [JTAG Recovery](../recovery/jtag-recovery.md).

### Verifying

- The LCD display should show the boot splash, then switch to the status display
- Send sACN data from your lighting console or software (e.g., QLC+) and verify
  DMX output on the connected port
- `telnet` to the device: `ps` should list `/usr/bin/lxnetdmx` at about
  136 KB (Strand's is about 3 MB), and no `/usr/bin/sn110lcd`
- The web UI's Firmware page shows the version, build date and kernel

### Rollback

To restore the original Strand firmware:

```bash
./tools/restore.sh 192.168.1.50
```

This flashes the original `.chk` image (`dump/official-firmware/sn110-2_10_5.chk`,
override with `ORIGINAL_CHK=...`) using the same erase/write/verify/reboot
sequence, after the same kernel-version check as `install.sh`.

## Manual Deployment (Testing)

For iterative development, you can upload and run from RAM without touching
flash. Files in `/tmp/` are lost on reboot — this is the safe way to test.

Two shortcuts do this for you:

```bash
make deploy-ram IP=<node-ip>             # daemon → /tmp/ on the node
python3 tools/deploy_web.py <node-ip>    # web UI (CGI) → RAM filesystem
```

The steps below do the same by hand.

### Step 1: Upload via FTP

```bash
curl -s -T build/sn110dmx.bflt ftp://192.168.1.50/tmp/sn110dmx
```

### Step 2: Run via Telnet

```bash
telnet 192.168.1.50
```

Once connected:

```bash
# Stop the factory daemon and watchdog
kill $(cat /var/run/lxnetdmx.pid)
kill 7 32 33    # watchdog (7) and helper processes (32, 33)

# Make the binary executable and run it
chmod +x /tmp/sn110dmx
/tmp/sn110dmx &
```

!!! note "Why kill PIDs 7, 32, 33?"
    PID 7 is the hardware watchdog process. If left running, it will reboot the
    device when the factory daemon stops responding to it. PIDs 32 and 33 are
    factory helper processes that should also be stopped to free the DMX and LCD
    device files.

The daemon logs to stderr, which you'll see in the Telnet session:

```
[sn110dmx] sn110dmx v0.3.0 -- Open-source DMX gateway
[sn110dmx] Strand SN110 firmware
[sn110dmx] Protocol: sACN
[sn110dmx] Port 0: universe 1, mode TX
[sn110dmx] Port 1: universe 2, mode RX
[sn110dmx] Running. Send SIGTERM to stop.
```

### Stopping the Daemon

```bash
kill $(cat /var/run/lxnetdmx.pid)
```

The daemon writes a PID file at the standard path that the factory boot scripts
monitor.

## Build Tools

### make_chk.py

Builds a custom `.chk` firmware image by replacing `lxnetdmx` in the official
Strand image with your firmware binary:

```bash
# Default usage (uses standard paths)
python3 tools/make_chk.py

# Custom paths
python3 tools/make_chk.py \
    --base dump/official-firmware/sn110-2_10_5.chk \
    --firmware build/sn110dmx.bflt \
    --output build/sn110-custom.chk

# Verify an existing .chk file's checksum
python3 tools/make_chk.py --verify-only --base build/sn110-custom.chk

# Show an image's kernel version, filesystem offset and checksum
python3 tools/make_chk.py --info --base build/sn110-custom.chk

# Refuse (exit 1) if the image's kernel is older than the device's
python3 tools/make_chk.py --check-device 192.168.1.50 --base build/sn110-custom.chk
```

## How the Install Mechanism Works

The device's `/etc/rc` boot script runs a watchdog loop that checks every 10
seconds for a trigger file at `/tmp/install.arm`. When found, it executes
`/tmp/install.sh`. `tools/install.sh` uploads a one-line `install.sh` that
runs Strand's `/usr/bin/swinstal.sh`, in two phases: the first frees RAM
space, and the second (gated by `/tmp/swflash.sh`) runs `flashsw.sh` to
flash the uploaded `/tmp/sn110.chk`.

This is the same mechanism the factory firmware uses for updates. The open
firmware install scripts piggyback on it rather than inventing a new process.

Key files:

| File | Runs on | Purpose |
|------|---------|---------|
| `tools/install.sh` | Your computer | Builds .chk, uploads to device, triggers flash |
| `tools/restore.sh` | Your computer | Uploads original .chk, triggers flash |
| `tools/make_chk.py` | Your computer | Builds custom .chk image from base + firmware |
| `/usr/bin/swinstal.sh`, `flashsw.sh` | The device | Strand's own installer (part of the firmware) |

## Web Interface

The firmware includes a web-based configuration interface. After the daemon starts,
navigate to:

```
http://192.168.1.50/
```

The web UI allows configuring:

- Hostname, IP address, netmask, gateway
- DHCP / static / DHCP-with-static-fallback addressing
- Protocol selection (sACN; Art-Net and ShowNet planned)
- Per-port mode (TX/RX/Off) and universe assignment
- DMX hold time (how long to hold last values after source loss)
- LCD contrast and backlight
