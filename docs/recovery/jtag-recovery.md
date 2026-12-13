# JTAG Recovery

JTAG recovery for an SN110 that no longer boots, using a SEGGER J-Link and
OpenOCD. [Network recovery](network-recovery.md) (BOOTP/TFTP) does not work
on this hardware, so JTAG is the only recovery path.

This procedure recovered a bricked unit on 2026-12-06. Nothing is written to
flash over JTAG. You use JTAG to **back up the flash**, **find out why it does
not boot**, and **boot a known-good image from RAM**. Then the device's own
installer rewrites the flash.

!!! success "Case study: the 2026-12-06 \"brick\" was a broken image, not broken flash"
    `make_chk.py` packed custom images wrongly: it replaced about 41 KB of
    kernel data that sits *after* the compressed filesystem with zeros. The
    image still passed its checksum, so the bootloader started it, and the
    kernel crashed at its first instructions on every boot. The flash was
    never corrupted. See [What went wrong](#what-went-wrong-on-2026-12-06).

---

## Hardware

| Component | Details |
|-----------|---------|
| **SoC** | Digi NS7520 (ARM7TDMI), 208-QFP package |
| **Flash** | Intel TE28F320C3-B (4 MB, 16-bit, bottom boot, CFI) |
| **JTAG adapter** | SEGGER J-Link EDU Mini V2 (10-pin 1.27 mm Cortex Debug) |
| **JTAG ID** | `0x1f0f0f0f` (ARM7TDMI, EmbeddedICE version 1) |

### Wiring

The NS7520 JTAG pins 170–174 come out to five pads in a row along the left
edge of the board, next to the chip. Solder the J-Link ribbon cable straight
to the pads. Ribbon wire *N* is connector pin *N*; wire 1 has the stripe.

| Ribbon wire | J-Link signal | SN110 | Notes |
|---|---|---|---|
| 1 | VTref | 3.3 V | **Required.** Sets the J-Link I/O voltage. |
| 2 | SWDIO / **TMS** | Pad 3 → pin 172 | |
| 3 | **GND** | Board GND (pin 157 or the 3.3 V output cap −) | **Required.** Do not use chassis ground. |
| 4 | SWCLK / **TCK** | Pad 4 → pin 173 | |
| 5 | GND | Board GND | Optional second ground |
| 6 | SWO / **TDO** | Pad 1 → pin 170 | |
| 7 | Key | — | Leave unconnected |
| 8 | NC / **TDI** | Pad 2 → pin 171 | Breakout boards label it "NC" because SWD does not use it. JTAG needs it. |
| 9 | GND detect | — | Leave unconnected |
| 10 | nRESET | Pad 5 → pin 174 (TRST*) | Resets the TAP only, not the CPU |

!!! warning "Keep the wires short"
    With long jumper wires (through a 10-pin-to-0.1" breakout), the chip ID
    read fine at 50 kHz but **every debug memory read returned a register
    value**. That made it look as if JTAG reads were broken on this chip.
    With a short ribbon soldered straight to the pads, reads are exact at
    50 kHz–1 MHz and the chip ID reads cleanly up to 4 MHz.

!!! warning "Keep the computer's ground away from the J-Link"
    When the computer is grounded through a charger or an external monitor,
    plugging or unplugging the SN110's PoE can knock the J-Link off USB
    (`LIBUSB_ERROR_IO` / `LIBUSB_ERROR_NO_DEVICE`). It comes back about a
    second later, but by then the CPU has passed its debuggable window. A
    laptop on battery with no monitors keeps the J-Link connected.

RESET* (pin 158) has no breakout pad. If you can wire it to J-Link pin 10
(and pull TRST* high with 10 kΩ), `reset halt` would catch the CPU on its
first instruction without power cycling. This has not been tried. The
power-cycle catch below works without it.

---

## Software

```bash
brew install open-ocd       # macOS
sudo apt install openocd    # Linux
```

Base OpenOCD configuration (tested with OpenOCD 0.12.0):

```tcl
source [find interface/jlink.cfg]
transport select jtag
adapter speed 50
jtag newtap ns7520 cpu -irlen 4 -expected-id 0x1f0f0f0f
target create ns7520.cpu arm7tdmi -chain-position ns7520.cpu
init
```

- Halt at **50 kHz**. Raise the speed after the CPU is halted:
  `adapter speed 1000` gave exact bulk reads and writes (about 31 KiB/s).
- OpenOCD examines the target **once**, at `init`. If `init` runs while the
  board is unpowered, the EmbeddedICE setup is garbage ("version 15") for
  the rest of that session, and every later halt attempt is meaningless.
  Start a new OpenOCD process after the board has power.
- OpenOCD 0.12 does not list the EmbeddedICE registers. To read them, use
  raw scans: `irscan ns7520.cpu 0x2; drscan ns7520.cpu 4 0x2; irscan
  ns7520.cpu 0xC`, then `drscan ns7520.cpu 32 <data> 5 <addr> 1 <rw>`. The
  result shows up on the *next* scan.

---

## Procedure

### 1. Check the JTAG connection

With the board powered, the chip ID read must succeed:

```
Info : VTarget = 3.5 V
Info : JTAG tap: ns7520.cpu tap/device found: 0x1f0f0f0f (mfg: 0x787 ...)
```

### 2. Catch the CPU in a debuggable state

A broken image can lock up the CPU within 1–2 s of power-on. After that it
ignores debug requests, so `halt` times out at every speed. To tell the two
states apart, read the EmbeddedICE debug status register (address 1):

| Debug status | Meaning |
|---|---|
| `0x0C` | Running normally (bit 3 = memory access complete). Halt should work. |
| `0x04` | **Stalled on a memory access that never completes.** It cannot be halted. Power-cycle. |
| `0x0D` / bit 0 set | Halted (DBGACK) |

To catch it, restart OpenOCD every ~1.5 s (`init` + `halt 1500`) while you
power-cycle the board. Accept a halt only if CPSR is sane. A chip that is
losing power returns `0xFFFFFFFF` for everything, and OpenOCD reports that
as "halted". A real early-boot halt looks like `cpsr 0x200000d3` (supervisor
mode, IRQ/FIQ off) with the PC in the bootloader (for example `0x100C`, the
startup delay loop).

`tools/jtag_ramboot.py` runs this loop for you (see step 5).

A halted CPU **stays halted** across OpenOCD restarts while the board has
power.

### 3. Back up the whole flash

Once the CPU is halted, read the flash twice in one OpenOCD session and
compare the two copies:

```
> adapter speed 1000
> dump_image flash_A.bin 0x04000000 0x400000
> dump_image flash_B.bin 0x04000000 0x400000
```

Each pass takes about 150 s. The flash is also mirrored at `0x00000000` and
`0x10000000` (the loader maps it there). Do **not** read the NS7520 register
blocks (`0xFF...`) this early. Reading `0xFFC00000` stalled the bus and
needed a power cycle.

### 4. Find out why it does not boot

```bash
python3 tools/extract_chk.py flash_A.bin --outdir /tmp/banks
```

This tool checks and extracts both firmware banks (blk3 at `0x000000`, blk5
at `0x200000`) and prints each kernel version. Then compare:

- **Both checksums valid, but it still does not boot?** Compare blk5 with
  the base it was built from: outside the gzip filesystem the two must be
  byte-identical, including the ~41 KB after the gzip stream. In the
  2026-12-06 case that region was all zeros. Also check blk5's kernel is
  not older than blk3's.
- **blk5 checksum invalid?** The bootloader should fall back to blk3 by
  itself. If it does not boot, suspect blk3 as well.
- **Blocks returning `0x00DB`?** An interrupted erase or program left Intel
  flash blocks in status-register mode. Clear each block with `0x50` (Clear
  Status) and then `0xFF` (Read Array).

### 5. Boot a known-good image from RAM

```bash
python3 tools/jtag_ramboot.py --image dump/official-firmware/sn110-2_10_5.chk
```

Power-cycle the board when the script asks. It then:

1. Catches the CPU (step 2).
2. Re-runs the bootloader from `0x10001000` with a hardware breakpoint at
   `0x10001150`. That is just after the loader copied an image into RAM and
   checked its checksum. `r1` holds the stored checksum and `r2` the
   computed one.
3. Loads the good image (bytes `4..0x1E0000`) over the RAM copy and reads it
   back to verify. This takes about 2 minutes at 1 MHz. The kernel later
   loads its root filesystem from this RAM copy (`RAMDISK: Compressed image
   found at block 536` of blk0, i.e. RAM offset `0x86000`), so the whole
   image, filesystem included, runs from RAM. That also makes this a safe
   way to test a new image before flashing it.
4. Sets `r5 = 0xBACBAC01` and resumes at `0x10001150`. The loader jumps to
   RAM `0x1160`. With the marker set, the v2.10.5 code there goes straight
   to its kernel start.

Within about 30 s the LCD shows the IP address and the device answers
ping. **This boot lives in RAM only. Do not power off.**

### 6. Reinstall the firmware with the device's own installer

```bash
./tools/restore.sh 192.168.1.50
```

This uses the factory two-phase install (`swinstal.sh` → `flashsw.sh`):
checksum → erase blk5 → verify erase → write → verify → reboot. The device
should reboot from flash by itself. Then power-cycle it once to confirm a
cold boot.

---

## What went wrong on 2026-12-06

| Flash | Contents | Kernel |
|---|---|---|
| blk3 `0x000000` | Factory **v2.10.5** (the backup bank, which also holds the bootloader) | #257, 24 Nov 2004 |
| blk5 `0x200000` | Custom image built by `make_chk.py` on **v2.6.11** (byte-identical to `build/sn110-custom.chk`) | #27, 5 Sep 2003 |

A `.chk` image is laid out as kernel code, then the gzip-compressed
filesystem, then about **41 KB of kernel data** at fixed addresses (the
kernel's startup reads its BSS bounds and stack pointer from `0x1B3D00`).
`make_chk.py` treated everything after the gzip start as filesystem and
rebuilt the image as kernel code + new gzip + zero padding. In the installed
image that whole region was zeros (stock v2.6.11 has 4,548 non-zero bytes
there). The checksum was still valid, so the bootloader started the image,
and the kernel crashed immediately on every boot. Because the image was
valid, the bootloader never fell back to blk3.

At first this looked like a **downgrade** problem, because the image's
kernel (Sep 2003) is older than the board's v2.10.5 (Nov 2004). The same
packing bug then broke a v2.10.5-based image later that day, and fixing the
packing fixed it. Whether stock v2.6.11 runs on this hardware has not been
tested.

Fixes now in place:

- `make_chk.py` only replaces the gzip stream. Everything before and after
  it stays byte-identical to the base, and the build fails otherwise.
- `make_chk.py`, `install.sh` and `restore.sh` default to the **v2.10.5**
  base (`dump/official-firmware/sn110-2_10_5.chk`, extracted from blk3).
- As a precaution, `install.sh` and `restore.sh` read the device's
  `/proc/version` over telnet and refuse an image whose kernel is older
  than the running one (`make_chk.py --check-device <ip>`).
- Test new images with a RAM boot before flashing (step 5). A RAM boot
  occasionally hangs right after the boot splash, with the exception vectors
  at address 0 overwritten. The same image then boots on a retry, so treat
  a single failed RAM boot as inconclusive and try again. The likely cause
  is peripherals (such as Ethernet DMA) left running by the previous kernel,
  since a RAM boot restarts the bootloader without a hardware reset. Cold
  boots from flash have not shown this.

---

## Bootloader reference

The first code that runs is at `0x1000` in blk3. Flash offsets `0x0`–`0xFFF`
hold the `.chk` checksum word and zeros, which execute as no-ops up to
`0x1000`.

| Address | What it does |
|---|---|
| `0x1000` | Supervisor mode, IRQ/FIQ off, short delay loop (`0x100C`) |
| `0x1014`–`0x1058` | GEN module setup (`0xFFB00000`): port C, PLL, system control |
| `0x1200` | Reads port B (`0xFFB00024`) bit 1. Continues in blk3's loader (`0x10001090`) or blk5's (`0x10201090`) |
| `0x123C` | Memory controller (`0xFFC00000`): flash CS0 at `0x10000000`, SDRAM at `0`, SDRAM init |
| `0x10E8`–`0x111C` | Copies 0x1E0000 bytes from blk5 (`0x10200004`) to RAM at 4, summing the .chk checksum (skipping `0xFFFFFFFF`) |
| `0x1120`–`0x1130` | Compares with blk5's stored checksum. On a mismatch, copies blk3 instead (`0x1134`) |
| `0x1150`–`0x115C` | Writes 0 to RAM address 0, then `ldr pc, =0x1160` jumps into the copied image |
| RAM `0x1160` (v2.10.5) | If `r5 = 0xBACBAC01`, starts the kernel. Otherwise it checks port B bit 0 and may jump back into flash at `0x10201134` |

In v2.6.11 the same code sits 4 bytes later. Its `0x1160` is
`ldr pc, =0x1164`, which goes straight to the kernel start.

The kernel's flash partitions (`Blkmem 7 disk images`, from the boot log):

| blk | Range | Use |
|---|---|---|
| 0 | `0x00000000`–`0x00FFFFFF` | All of RAM |
| 1 | `0x10000000`–`0x1000FFFF` | Boot blocks |
| 2 | `0x10000000`–`0x103FFFFF` | All of flash |
| 3 | `0x10000000`–`0x101DFFFF` | Backup image (and bootloader) |
| 4 | `0x101E0000`–`0x101FFFFF` | Factory self-test log |
| 5 | `0x10200000`–`0x103DFFFF` | Main image (`flashsw.sh` target) |
| 6 | `0x103E0000`–`0x103FFFFF` | Configuration |

blk5 and blk6 are cut off in the captured log. Their ranges are inferred
from the blk3/blk4 pattern, from `flashsw.sh` writing blk5 (the custom image
appeared at `0x200000`), and from the configuration text found at
`0x3E0000`.

---

## Troubleshooting

| Symptom | Cause / fix |
|---|---|
| `halt` times out at every speed | The CPU is stalled (debug status `0x04`) or has stopped responding to debug requests. Power-cycle and catch it early (step 2). |
| "Halted" but CPSR/PC/memory are all `0xFFFFFFFF` | The board was powering down. Not a real halt. |
| `Embedded ICE version 15`, `comms ctrl: 0xffffffff` | `init` ran while the board was unpowered. Restart OpenOCD with the board on. |
| `No J-Link device found` / `LIBUSB_ERROR_*` right after a PoE plug or unplug | Ground loop through the computer's charger or monitors. Unplug them (run a laptop on battery) and replug the J-Link. |
| `timeout waiting for SYSCOMP & DBGACK` | A debug access to a peripheral stalled the bus (for example a read of `0xFFC00000`). Power-cycle. |
| Every read returns the same register value (e.g. `0x000000DB`) | Long or noisy JTAG wiring. Shorten it (see [Wiring](#wiring)). |
| VTarget reads about 0.9 V while the board is "off" | The chip is partly powered through the JTAG lines. Boots after that can skip a clean reset. Unplug the PoE for longer. |

---

## References

- [OpenOCD User's Guide](https://openocd.org/doc/html/index.html)
- [NS7520 Hardware Reference Manual](https://hub.digi.com/dp/path=/support/asset/ns7520-hardware-reference-manual/)
- ARM7TDMI Technical Reference Manual: EmbeddedICE debug control/status registers, scan chain 2
