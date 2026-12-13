# SN110 Open Firmware

**Give a Strand ShowNet SN110 a second life as a modern sACN DMX node.**

![The SN110 processor board](docs/hardware/img/board-top.jpg)

The Strand ShowNet SN110 is a solid, PoE-powered, two-port DMX-over-Ethernet
node from the early 2000s. Strand marketed it as "ACN Ready" but never shipped
ACN, and its factory firmware only speaks ShowNet, which modern consoles do
not use. So working units end up in boxes, or in the bin.

This project is open-source replacement firmware that runs on the original
hardware. Install it and the SN110 becomes an **sACN (E1.31) node** that
works with today's lighting software, with a web setup page and a live status
display.

## What you get

- 🎛️ **sACN (E1.31) in and out.** Each of the two XLR ports can be a DMX
  output (network → fixtures) or a DMX input (desk → network), on any
  universe from 1 to 63999.
- 🐢 **Adjustable output rate.** Each output sends at the maximum (about 39
  frames per second) or slower, down to 1 frame per second, for older
  dimmers and fixtures that need slow DMX.
- 🌐 **A web setup page.** Set the IP address (DHCP, static, or DHCP with a
  static fallback), the protocol, each port's universe and the display. No
  special software is needed.
- 📟 **A status display that tells you something.** The front LCD shows the
  node's address, each port's direction and universe, and whether data is
  flowing.
- 💾 **Settings that stick.** The configuration is saved to flash and comes
  back after a power cut.
- 🛟 **Safe behaviour when the network drops.** Each output holds its last
  look for a time that you set, then goes to zero.
- ↩️ **A way back.** You can reinstall Strand's own firmware at any time.

![The web setup page](docs/img/web-config.png)

## Better than the original

Compared with Strand's own firmware, the open firmware also:

- ⚡ **Faster DMX output.** Each port sends about 39 frames per second,
  near the maximum for a full 512-slot frame. Strand's firmware sends
  about 33.
- 🧊 **No more random freezes.** Strand's kernel has a compiler bug in 49
  functions: an interrupt at the wrong moment corrupts memory. With DMX
  output running, a node could freeze after seconds or minutes until it was
  switched off and on. The installer repairs the kernel.
  ([Details](docs/solutions/runtime-errors/kernel-stack-bug-hang.md))
- 🔁 **Reboots that finish.** On Strand's kernel, about 2 in 5 reboots
  (after an update, a settings change or a reboot from the web page) never
  finish, and the node waits for a power cycle. Strand's own reboot page
  tells you to power-cycle if nothing happens. With the open firmware: no
  hangs in 41 test reboots.
  ([Details](docs/solutions/runtime-errors/reboot-hang-sdram-burst.md))
- 🎚️ **DMX input from fast desks.** A desk set to its fastest DMX speed
  (ETC "Maximum") sends frames back to back, and Strand's firmware then
  receives nothing. The open firmware still gets about every other frame,
  and shows a warning on its display and web page while this happens.
  For every frame, use the desk's "Fast" setting, as ETC advises.
  ([Details](docs/solutions/runtime-errors/dmx-input-fast-desk.md))
- 🕸️ **A web server that keeps running.** Strand's web server leaves two
  files open each time a settings page is loaded. After about 125 loads it
  runs out, and the whole node stops answering until it is switched off and
  on. The installer repairs the web server.
  ([Details](docs/solutions/runtime-errors/httpd-cgi-fd-leak.md))
- 🌐 **DHCP with a static fallback.** The node asks for an address, and
  uses the static address if no DHCP server answers.
- 📟 **A display you can read at a glance.** Strand's LCD shows the name,
  the IP address and "DMX Out" or "DMX In" for each port. The open firmware
  also shows each port's universe, whether data is live, a countdown when
  an output holds its last look, and when the network link is down.

## Works with

Any console or software that sends or receives sACN (E1.31), such as ETC Eos
or QLC+. If you use it with something else, please tell us how it went.

## Coming next

- **Art-Net 4** — written and tested on hardware. It is waiting for an OEM
  code from Artistic Licence.
- **ShowNet** — so that the node can also talk to legacy Strand consoles.

## Getting started

> ⚠️ This is hobby firmware for a 20-year-old device. Read
> [SAFETY.md](SAFETY.md) before you install it.

1. **Check the power supply.** Units from 2004 often fail because two
   capacitors in the power supply have aged. The
   [capacitor guide](docs/hardware/capacitor-replacement.md) shows which
   ones to replace.
2. **Download** the latest `sn110-open-firmware-*.tar.gz` from
   [Releases](https://github.com/hubie/sn110/releases) and unpack it.
   You need a Mac or Linux computer with Python 3 and `curl`. Nothing to
   compile. (To build from source instead, see the
   [build guide](docs/getting-started/building.md).)
3. **Install over the network**, then open `http://<node-ip>/` to set it up.
   In the unpacked folder:

   ```bash
   ./tools/install.sh <node-ip>
   ```

   No soldering and no special cables. The firmware is built on Strand's
   own kernel, which this project does not distribute, so the installer
   reads it from your unit over the network first.

The [installation guide](docs/getting-started/deploying.md) has the details.

## Documentation

The full documentation is at **[hubie.github.io/sn110](https://hubie.github.io/sn110/)**
(also in [`docs/`](docs/)):

- **[Hardware](docs/hardware/board-overview.md)**: the boards, the JTAG pads,
  test points, the DMX ports, the LCD
- **[Building and installing](docs/getting-started/building.md)**: Docker
  builds, tests, installing, going back to the Strand firmware
- **[Firmware internals](docs/firmware/architecture.md)**: the daemon,
  protocols, configuration, display
- **[Recovery](docs/recovery/jtag-recovery.md)**: what to do if a unit does
  not boot
- **[Reverse-engineering notes](docs/reference/reverse-engineering-log.md)**:
  what we found out about the hardware and Strand's software, and how

## Help wanted

- **Have an SN110?** Tests on other units, board revisions and firmware
  versions are the most useful contribution.
- **Photos** of the unit, the front panel and the boards.
- **ShowNet** support, and tests with real consoles.

Issues and pull requests are welcome.

## License

This project's original source code is released under the MIT License.
Strand firmware and binaries remain the property of Strand Lighting Ltd. and
are not included in this repository.

## Acknowledgments

- The [Open Lighting Project](https://wiki.openlighting.org/) for protocol documentation
- [PyShowNet](https://github.com/nickvsnetworking/PyShowNet) for ShowNet reverse engineering
- [nickvsnetworking](https://nickvsnetworking.com/reverse-engineering-dead-protocols-strand-shownet/) for the definitive ShowNet protocol analysis
- The uClinux project for keeping no-MMU Linux alive
