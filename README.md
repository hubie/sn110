# sn110-firmware — Open-Source Firmware for Strand ShowNet SN110 Nodes

**Bringing obsolete theatre DMX gateways back to life with modern protocol support.**

The Strand ShowNet SN110 is a professional DMX-over-Ethernet node from the early 2000s.
Despite being marketed as "ACN Ready," Strand never shipped ACN support. This project
provides open-source replacement firmware that adds modern protocol support, turning
e-waste into functional equipment for theatres, churches, schools, and hobbyists.

📖 **Documentation:** the [`docs/`](docs/) folder, also built as a site with MkDocs
(hardware, firmware internals, recovery, reverse-engineering notes).

## Status

The firmware installs to flash, survives reboots and power cycles, and runs as a
two-port sACN-to-DMX gateway with a web configuration page and a status display.

| Protocol | Status | Description |
|----------|--------|-------------|
| **sACN (E1.31)** | ✅ Working | Primary protocol — ETC Eos, QLC+, most modern systems |
| **Art-Net** | 🚧 Planned | Widely used alternative, especially for smaller setups |
| **ShowNet** | 🚧 Planned | Backward compatibility with legacy Strand consoles |

Tested on one unit: board 220-604-0 dated 16/08/2004, factory firmware v2.10.5.

## Hardware

| | |
|---|---|
| **CPU** | Digi NS7520 (ARM7TDMI, no MMU), 208-QFP |
| **RAM** | 16 MB SDRAM |
| **Flash** | 4 MB Intel TE28F320C3-B: two firmware banks + config sector |
| **OS** | uClinux (Linux 2.0.38), bFLT v2 binaries, Minix root filesystem in RAM |
| **Network** | 10/100 Ethernet, powered by PoE (~48 V) |
| **DMX** | 2 × DMX512 (5-pin XLR), each In or Out |
| **Display** | 96×32 pixel LCD (16×4 characters) |
| **Debug** | JTAG on five unpopulated pads next to the CPU |

Units from 2004 often fail because the two electrolytic capacitors in the power
supply age out: see [Capacitor Replacement](docs/hardware/capacitor-replacement.md).
For JTAG pads and 3.3 V / GND test points, see
[JTAG & Test Points](docs/hardware/test-points.md).

## Building

Builds run in Docker (an ARM cross-compiler plus a bFLT converter):

```bash
make docker-bflt docker-cgi-bflt   # daemon + web UI → build/*.bflt
make test                          # host unit tests
```

## Installing

> ⚠️ Read [SAFETY.md](SAFETY.md) first.

The installer builds a flash image from a **base firmware image of your own
unit** and installs it with the device's own Strand installer.

1. **Base image.** Extract it from a JTAG flash dump of a working unit:
   `python3 tools/extract_chk.py <dump.bin>`, then save it as
   `dump/official-firmware/sn110-2_10_5.chk`. Strand's firmware is not
   distributed with this project.
2. **Install:**

   ```bash
   ./tools/install.sh <node-ip>
   ```

   The installer refuses an image whose kernel is older than the one the
   node is running. The node writes the image to flash, checks it, and
   reboots by itself in about two minutes. Do not power it off meanwhile.
3. **Configure** at `http://<node-ip>/`. Settings are saved to flash and
   take effect within about 10 seconds.

To go back to the Strand firmware: `./tools/restore.sh <node-ip>`.

For quick experiments without touching flash, `make deploy-ram` and
`python3 tools/deploy_web.py <node-ip>` copy files into the node's RAM
filesystem (lost on reboot).

## Recovery

- **Telnet and FTP run independently** of the DMX daemon, so a broken daemon
  can always be replaced.
- **The bootloader falls back** to the backup firmware bank (blk3) if the main
  bank's checksum is wrong.
- **JTAG:** if an image with a valid checksum does not boot, a J-Link can boot
  a known-good image from RAM (`tools/jtag_ramboot.py`), and the device then
  reinstalls it itself. See [JTAG Recovery](docs/recovery/jtag-recovery.md).
- BOOTP/TFTP recovery does **not** work on this hardware.

## Project Structure

```
├── src/            Firmware: daemon (sACN, DMX, LCD, config) and web CGI
├── tests/          Host unit tests and fuzzers
├── tools/          Build, install, restore, flash-image and JTAG tools
├── docs/           Documentation site (MkDocs)
├── notes/          Plans, brainstorms and solution notes
└── dump/           Your own firmware dumps (git-ignored, never committed)
```

## Contributing

Contributions are welcome, especially:

- Testing on other SN110 hardware revisions and firmware versions
- Art-Net and ShowNet support
- Photos of the board for the hardware docs

## License

This project's original source code is released under the MIT License.
Strand firmware and binaries remain the property of Strand Lighting Ltd. and
are not included in this repository.

## Acknowledgments

- The [Open Lighting Project](https://wiki.openlighting.org/) for protocol documentation
- [PyShowNet](https://github.com/nickvsnetworking/PyShowNet) for ShowNet reverse engineering
- [nickvsnetworking](https://nickvsnetworking.com/reverse-engineering-dead-protocols-strand-shownet/) for the definitive ShowNet protocol analysis
- The uClinux project for keeping no-MMU Linux alive
