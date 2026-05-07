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
- Firmware binary built (`make docker-bflt` produces `build/sn110dmx.bflt`)
- Base firmware image downloaded (see below)

### Obtaining the Base Firmware Image

The install process builds a custom flash image using the official Strand
firmware as a base (for the kernel and system utilities). This file is not
distributed with the project — you download your own copy from the Internet
Archive:

```bash
./tools/fetch_base_image.sh
```

This downloads `sn110-2_6_11.chk` (~1.8 MB) from the Wayback Machine and
verifies it against a known SHA-256 hash. You only need to do this once.

## How Flash Install Works

!!! info "Why a full flash image?"
    The SN110's Minix filesystem is decompressed from flash into RAM at boot.
    All file-level operations (`cp`, `rm`, `chmod`) modify the RAM copy only —
    **changes are lost on reboot**. The only way to persist changes is to
    rebuild the entire flash partition image (`.chk` format) and write it using
    the device's `eflash`/`wflash`/`vflash` utilities.

The install process:

1. `tools/make_chk.py` takes the original `.chk` image, decompresses the
   Minix filesystem, replaces `/usr/bin/lxnetdmx` with our firmware binary,
   recompresses, and rebuilds the `.chk` with a valid checksum
2. The resulting image is uploaded to `/tmp/sn110.chk` on the device via FTP
3. A flash script runs the standard Strand update sequence:
   `nodecfg checksum` → `eflash` → `wflash` → `vflash` → `reboot`

This is the same mechanism Strand used for official firmware updates.

## Automated Install (Recommended)

```bash
./tools/install.sh 192.168.2.231
```

The script:

1. Builds a custom `.chk` image with your firmware
2. Downloads the original `lxnetdmx` as a local backup (first time only)
3. Frees space on the device's RAM filesystem (deletes large binaries)
4. Uploads the `.chk` image to the device (~1.8 MB, takes a few seconds)
5. Verifies the upload byte-for-byte
6. Triggers the flash update via the `/etc/rc` install mechanism
7. The device erases, writes, verifies flash, then reboots (~30-60 seconds)

After reboot, the open firmware runs permanently — survives power cycles.

!!! danger "Do not power off during flashing"
    The flash update erases and rewrites the main firmware partition. If
    power is lost mid-write, the device will fall back to BOOTP/TFTP
    recovery mode (recoverable, but inconvenient).

### Verifying

- The LCD display should show the boot splash, then switch to the status display
- Send sACN data from your lighting console or software (e.g., QLC+) and verify
  DMX output on the connected port
- `telnet` to the device — the process list should show `sn110dmx`

### Rollback

To restore the original Strand firmware:

```bash
./tools/restore.sh 192.168.2.231
```

This flashes the original `.chk` image (`dump/official-firmware/sn110-2_6_11.chk`)
using the same erase/write/verify/reboot sequence.

## Manual Deployment (Testing)

For iterative development, you can upload and run from RAM without touching
flash. Files in `/tmp/` are lost on reboot — this is the safe way to test.

### Step 1: Upload via FTP

```bash
curl -s -T build/sn110dmx.bflt ftp://192.168.2.231/tmp/sn110dmx
```

### Step 2: Run via Telnet

```bash
telnet 192.168.2.231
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
    --base dump/official-firmware/sn110-2_6_11.chk \
    --firmware build/sn110dmx.bflt \
    --output build/sn110-custom.chk

# Verify an existing .chk file's checksum
python3 tools/make_chk.py --verify-only --base build/sn110-custom.chk
```

## How the Install Mechanism Works

The device's `/etc/rc` boot script runs a watchdog loop that checks every 10
seconds for a trigger file at `/tmp/install.arm`. When found, it executes
`/tmp/install.sh` (the device-side flash script uploaded by `tools/install.sh`).

This is the same mechanism the factory firmware uses for updates. The open
firmware install scripts piggyback on it rather than inventing a new process.

Key files:

| File | Runs on | Purpose |
|------|---------|---------|
| `tools/install.sh` | Your computer | Builds .chk, uploads to device, triggers flash |
| `tools/restore.sh` | Your computer | Uploads original .chk, triggers flash |
| `tools/make_chk.py` | Your computer | Builds custom .chk image from base + firmware |
| `tools/device/install.sh` | The device | Reference copy of the device-side flash script |

## Web Interface

The firmware includes a web-based configuration interface. After the daemon starts,
navigate to:

```
http://192.168.2.231/
```

The web UI allows configuring:

- Hostname, IP address, netmask, gateway
- DHCP / static / DHCP-with-static-fallback addressing
- Protocol selection (sACN; Art-Net and ShowNet planned)
- Per-port mode (TX/RX/Off) and universe assignment
- DMX hold time (how long to hold last values after source loss)
- LCD contrast and backlight
