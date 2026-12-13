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
- Python 3 and `curl` installed on your workstation (macOS or Linux)
- The device programs `build/sn110dmx.bflt`, `build/cgi_config.bflt` and
  `build/flashread.bflt`. Get them in one of two ways:
    - **Download a release** (no compiler needed): get
      `sn110-open-firmware-<version>.tar.gz` from
      [GitHub Releases](https://github.com/hubie/sn110/releases), unpack it,
      and run the commands on this page in the unpacked folder. To check the
      download: `shasum -a 256 -c SHA256SUMS` in that folder.
    - **Build from source**: `make docker-bflt docker-cgi-bflt docker-flashread-bflt docker-rebootfix-bflt`
      (see [Building](building.md))

### Backing Up a Node First

To keep a complete copy of a node before you change anything, make a
read-only backup of its whole 4 MB flash (bootloader, both firmware banks,
the factory self-test log and the settings) and its system information:

```bash
python3 tools/dump_node.py <node-ip>
```

It writes to `dump/units/<mac>-<date>/` (with `SHA256SUMS` and a
`SUMMARY.txt`). Nothing on the node's flash is written and the settings are
not saved; the only change is a small helper program in the node's RAM,
which is removed at the end. Before reading, it checks that the board's
flash is laid out as expected (`flash-mapping-check.txt`) and stops if not.
It reads the flash twice and keeps the result only if both reads match.
Clean Strand images are also saved to `dump/bases/<mac>/`.

### The Two Firmware Banks

The node keeps two copies of its firmware in flash. These docs call them:

| Name | What it holds | Written by |
|------|---------------|------------|
| **Main bank** | The firmware the node boots | `install.sh` and `restore.sh` (and Strand's own updates) |
| **Backup bank** | A spare copy, normally the firmware the unit left the factory with | Nothing in this project. The tools only read it. |

The reference pages use the device names: the main bank is `/dev/blk5` and
the backup bank is `/dev/blk3` (see [Flash Filesystem](../reference/flash-filesystem.md)).

### The Base Firmware Image

The new firmware is built on Strand's own kernel and system files. This
project does not distribute them, so **`install.sh` reads them from your
node** first. No JTAG dump and no soldering are needed. This step only
reads; nothing on the node changes:

1. The installer reads the node's MAC address and running kernel.
2. It copies `flashread`, a small read-only helper, into the node's RAM,
   downloads both banks over HTTP (about 3 s each), and removes the helper.
3. It saves a copy of every clean Strand image it finds on your computer,
   in `dump/bases/<mac>/` in the project folder (one folder per node; set
   `SN110_HOME` to use another place). Copies are named by their content
   and never overwritten.
4. It chooses the Strand image to build on:
    - If the main bank holds Strand firmware, it uses that. It is what the
      node runs now.
    - If the main bank already holds SN110 Open Firmware (a reinstall or an
      upgrade), it uses a saved copy or the backup bank, but only one with
      the **same kernel the node runs now**. That is the Strand firmware the
      current install was built on.
    - If nothing matches, it stops and tells you why. It never builds on an
      older kernel than the node runs.

Every image is checked (checksum, kernel, version) before it is used. A
damaged read is never used.

!!! tip "Keep `dump/bases`"
    The saved copies are what make a reinstall reliable. Suppose a unit got a
    Strand update after it left the factory: then the backup bank holds an
    older version than the main bank did. After the first install, only the
    saved copy still has the newer Strand firmware.

    **When you upgrade to a newer release, copy the `dump` folder from the
    old release folder into the new one** before you delete the old one.
    Or set `SN110_HOME` to a folder outside the release folders, so that
    every release uses the same copies.

    Earlier versions of the tools kept the copies in `~/.sn110/bases/`. The
    tools copy any they find there into `dump/bases/` and leave the old
    folder as it is.

To use a Strand image file you already have, set `BASE_CHK` (`ORIGINAL_CHK`
for `restore.sh`). The node is then not read:

```bash
BASE_CHK=dump/official-firmware/sn110-2_10_5.chk ./tools/install.sh <node-ip>
```

You can also read the node on its own, for example to keep a copy:

```bash
python3 tools/fetch_device_base.py <node-ip> --output my-sn110-base.chk
```

Why a helper program: the node's FTP server refuses device files ("not a
plain file"), and its RAM filesystem has only about 430 KB free, too little
for a copy of a 1.9 MB bank. The helper reads the memory-mapped flash
directly, not through `/dev/blk3` and `/dev/blk5`: on this kernel, reading
the block devices keeps both banks (about 3.9 MB) in the node's 14 MB of
RAM, and the node then runs short of memory.

### Tested Strand Versions

The open firmware uses Strand's kernel drivers (DMX, LCD) and boot scripts,
so it only runs on Strand versions it has been tested on:

| Strand version | Status |
|----------------|--------|
| v2.10.5 (kernel #257, 24 Nov 2004) | ✅ Tested |
| v2.10.7 (kernel #28, 20 Dec 2004) | ⚠️ Not tested yet with the kernel stack fix. Without it, the node hung within seconds of DMX output (see [the write-up](../solutions/runtime-errors/kernel-stack-bug-hang.md)). Units that run v2.10.7 usually have v2.10.5 in the backup bank, and the installer uses that. |
| v2.6.11 (kernel #27, 5 Sep 2003) | ⚠️ Not tested. The image builds and the boot-script changes apply, but it has not run on hardware. |

The installer looks for a tested Strand image in the main bank, the backup
bank and the copies it saved earlier, and builds on the first one it finds.
So a node that runs an untested version still gets a tested base when one of
its banks holds one. The plan screen shows which image it uses, and why.

`install.sh` refuses a base that is not on the tested list (the list is
`TESTED_BASES` in `tools/make_chk.py`, by SHA-256 of the image). To try an
untested version anyway, run it with `ALLOW_UNTESTED_BASE=1`. The plan then
shows a warning before you confirm. If it works, please report it so it can
be added to the list. `restore.sh` is not limited by this list: it only puts
Strand's own firmware back. It puts back the node's **original** Strand
firmware: the first Strand image the tools saw in its main bank (recorded in
`dump/bases/<mac>/original.txt`).

Every build also fixes a bug in Strand's compiled kernel code that can hang
a node while DMX output runs. See
[Node hangs with DMX output](../solutions/runtime-errors/kernel-stack-bug-hang.md).

!!! danger "The base must match the firmware your board runs"
    The base image's kernel must be **at least as new as the kernel on the
    node**, or be the kernel of a tested Strand version (that kernel has run
    on this hardware). An unknown older kernel may not support the board,
    and the bootloader starts any image with a valid checksum. `install.sh`
    and `restore.sh` check this before flashing.

A JTAG flash dump still works as a source (`python3 tools/extract_chk.py
<flash_dump.bin>`), and is the way in when a node does not boot at all;
see [JTAG Recovery](../recovery/jtag-recovery.md).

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

1. Reads the Strand base image from the node (see above). This only reads.
2. Builds the new image and checks it: its kernel against the node's, and
   the Strand version against the [tested list](#tested-strand-versions).
3. If the main bank already holds exactly this image, it says so and stops.
   Running the script again is safe.
4. Shows what it will do and asks you to type `yes`:

    ```text
      This will:
        • write SN110 Open Firmware v0.3.0 to the node's
          MAIN bank (the firmware it boots)
          replacing: Strand firmware v2.10.5
          built on:  Strand v2.10.5 from the main bank
        • leave the BACKUP bank unchanged (Strand firmware v2.10.5)
        • leave the node's settings unchanged
        • reboot the node (about a minute; do not switch it off)
      Type "yes" to continue:
    ```

5. Repairs the reboot hang in the kernel the node runs now, in RAM only
   (`rebootfix`, see below), so the reboot at the end of the update finishes.
6. Uploads the image (about 1.8 MB), checks the upload byte for byte, and
   starts Strand's own update procedure. The node erases, writes and checks
   the main bank, then reboots. This takes about 1 to 2 minutes.

After the reboot, the open firmware runs permanently.

!!! warning "If the node does not come back, power-cycle it"
    The reboot at the end of an update can stop before the node comes back:
    the LCD freezes and the node does not answer on the network. This is a
    fault in Strand's kernel: about 2 software reboots in 5 hang
    ([details](../solutions/runtime-errors/reboot-hang-sdram-burst.md)). The
    reboot at the end of an update runs the kernel the node had *before* the
    update, so the installer first repairs that kernel in RAM (nothing in
    flash changes). With this, 5 of 5 first installs from Strand's firmware
    rebooted by themselves (2026-12-10); without it, 2 of 2 hung. If the
    installer says it "Could not repair the running kernel's reboot", or the
    node still does not come back, **wait 3 minutes after the installer says
    "Flash update triggered"**, then switch the node off and on again (unplug
    the PoE cable for about 10 seconds). By then the update is written, so
    this is safe.

    To check: run `./tools/install.sh <node-ip>` again. If it says the main
    bank "already holds exactly this image", the install is complete.

!!! note "Installing on a node that still runs Strand's original kernel"
    Strand's kernels have a bug that can hang the node under heavy network
    or DMX load ([details](../solutions/runtime-errors/kernel-stack-bug-hang.md)).
    The open firmware fixes it, but the first install still runs on Strand's
    unfixed kernel, and the 1.8 MB upload can trigger the hang. If the
    installer stops making progress during the upload, power-cycle the node
    and run the installer again. The main bank is not written until the
    upload is complete and checked. If an update is interrupted while it
    writes, the bootloader finds a bad checksum and starts the backup bank
    instead, so the node still boots.

| Option | Effect |
|--------|--------|
| `DRY_RUN=1` | Do steps 1 to 4 and show the plan, but do not flash |
| `YES=1` | Do not ask before flashing (for scripts). Without a terminal and without `YES=1`, nothing is flashed. |
| `BASE_CHK=<file>` | Build on this Strand image instead of reading the node |
| `ALLOW_UNTESTED_BASE=1` | Allow a Strand version that is not on the [tested list](#tested-strand-versions) |

!!! danger "Do not switch off the node while it flashes"
    The update erases and rewrites the main bank. If power is lost
    mid-write, the main bank's checksum fails and the bootloader falls back
    to the backup bank. If that does not boot either, see
    [JTAG Recovery](../recovery/jtag-recovery.md).

### Verifying

- The LCD display should show the boot splash, then switch to the status display
- Send sACN data from your lighting console or software (e.g., QLC+) and verify
  DMX output on the connected port
- `telnet` to the device: `ps` should list `/usr/bin/lxnetdmx` at about
  264 KB (Strand's is about 3 MB), and no `/usr/bin/sn110lcd`
- `cat /proc/dmx` on the device: each output port shows `Int  :00025` and
  its `TxPkt` count goes up by about 40 each second (Strand labels
  `/dev/dmx0` as "DMX512: 1" and `/dev/dmx1` as "DMX512: 0")
- The web UI's Firmware page shows the version, build date and kernel

### Going Back to Strand's Firmware

```bash
./tools/restore.sh 192.168.1.50
```

This writes the node's **original** Strand firmware back to the main bank:
the first Strand image the tools read from its main bank, kept in
`dump/bases/<mac>/`. If there is no record of it (for example, a node
first installed with an older version of these tools), it uses the Strand
firmware the current install was built on, from a saved copy or the backup
bank. It shows the plan and
asks before flashing, like `install.sh`, and does the same kernel check. If
the main bank already holds Strand firmware, it says so and changes nothing.
`ORIGINAL_CHK=<file>` uses a Strand image file you have instead.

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
