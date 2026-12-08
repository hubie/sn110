# Board Overview

The Strand ShowNet SN110 is built around the NETsilicon NS7520 system-on-chip,
a specialized ARM-based network processor from the early 2000s.

## NS7520 SoC (NET+ARM)

| Feature | Details |
|---------|---------|
| **Core** | ARM7TDMI (ARMv4T), ~55 MHz |
| **Performance** | 14.6 BogoMIPS |
| **MMU** | None -- runs uClinux (Linux 2.0.38) |
| **UARTs** | 2 x serial -- drive the DMX ports |
| **Ethernet** | Built-in 10/100 MAC |
| **DMA** | Available for UART transfers |
| **GPIO** | Control signals (link LEDs, etc.) |
| **Package** | 208-pin QFP |

## Board Details

!!! note "Two units"
    These pages draw on two SN110s with slightly different boards. Unit A is
    the development unit; it has `BHK-C-V-0 0439` silk-screened next to the
    Strand Lighting logo. Unit B is kept on its factory firmware. The
    component-side photos (`board-top.jpg`, and the annotated one in
    [JTAG & Test Points](test-points.md)) show unit B; the
    [back of the board](#back-of-the-board) photo shows unit A.


| Item | Unit A (development) | Unit B (factory firmware) |
|------|------|------|
| **Manufacturer** | Strand Lighting | Strand Lighting |
| **Part number** | 220-604-0 | Not recorded yet |
| **Date code** | 16/08/2004 | Not recorded yet |
| **Silkscreen** | `BHK-C-V-0 0439` next to the logo | Not recorded yet |
| **Firmware label** | Not recorded yet | "V2.6.11" sticker on the flash chip (U5) |
| **Strand firmware** | v2.10.7 when found; v2.10.5 in the backup bank | v2.10.7 in the main bank, v2.10.5 in the backup bank (read with a [read-only dump](../getting-started/deploying.md#backing-up-a-node-first)). The sticker version is not what the unit runs. |
| **MAC prefix** | 00:E0:01 (Strand Lighting OUI) | 00:E0:01 |

The sticker on the flash chip is not a board revision, and it is not a
reliable guide to the firmware either: unit B's says V2.6.11, but it runs
v2.10.7. Read `/proc/version` or make a dump to find out.

## Memory

| Type | Size | Notes |
|------|------|-------|
| **SDRAM** | 16 MB (U7, U15: 2 × Samsung K4S641632H, 64 Mbit) | About 14 MB is free for the kernel and programs |
| **Flash** | 4 MB Intel TE28F320C3-B | Two firmware banks, a self-test log and the config sector |

The root filesystem (Minix v1) is a **RAM disk**: at boot the kernel
decompresses it from the firmware image in flash. Files written at runtime
(even outside `/tmp`) are lost on reboot. Only a new firmware image, or the
config saved with `nodecfg put`, persists. See
[Flash Filesystem](../reference/flash-filesystem.md) for the partition map
and the `.chk` image format.

## Power and Test Points

The board runs from PoE (~48 V) through an LM2576-HVS-3.3 switching
regulator. Its two electrolytic capacitors are the usual cause of a "dead"
unit: see [Capacitor Replacement](capacitor-replacement.md).

For the JTAG pads, the J-Link wiring, and where to take 3.3 V and GND, see
[JTAG & Test Points](test-points.md), which has an annotated photo of the
board.

## Back of the Board

The back of the board carries the connectors and the two electrolytic
capacitors of the power supply.

![The back of the board](img/board-back.jpg)

- The two 5-pin XLR DMX connectors are along the top edge.
- **SK1**, the single RJ45 jack on the bottom edge (it faces up in the
  unit), is the Ethernet jack. Power comes in on it too (PoE).
- **SK5**, the block on the right, is the double-stacked RJ45 jack:
    - The **top** jack is wired to **both** DMX ports. The wiring is not
      standard, so do not assume a standard DMX-over-Cat5 pinout (such as
      ANSI E1.27-2) when you plug something in.
    - What the **bottom** jack connects to is not known yet.
- The two electrolytic capacitors are the ones to replace on an old unit:
  see [Capacitor Replacement](capacitor-replacement.md).
- The ribbon-cable connector on the left edge is for the LCD. The cable was
  unplugged for this photo.
- The sticker reads `RB/REF2110/A`, `MSC/0097-01/0505`, `13/10/2004` and
  `M/30090 4E`. The silkscreen on the component side reads
  `MARINER PROCESSOR PCB1144/5 REF2108/A`.

## Ports and Connectors

| Port | Type | Purpose |
|------|------|---------|
| **DMX 1** | 5-pin XLR | DMX512 I/O (configurable TX/RX) |
| **DMX 2** | 5-pin XLR | DMX512 I/O (configurable TX/RX) |
| **Ethernet** | RJ45 (SK1, single jack) | 10/100 Ethernet and PoE power input |
| **DMX 1 + 2** | RJ45 (SK5, top of the stacked jack) | Both DMX ports on one jack, non-standard pinout |
| **Unknown** | RJ45 (SK5, bottom of the stacked jack) | Not identified yet |
| **LCD** | 96x32 pixel panel | Status display (16x4 characters, CP437 font) |

## Status LEDs

LED1 to LED3 are on the component side, next to the Ethernet PHY (U10).
What is known from watching them:

| LED | Behaviour | Meaning |
|-----|-----------|---------|
| **LED1** | Flickers while the node boots, then stays solid green | Booted and running |
| **LED2** | Flickers with network traffic | Network activity (not fully confirmed) |
| **LED3** | Not observed yet | Unknown |

A solid green LED1 is a quick check that the node has finished booting.
If it never goes solid, see [Capacitor Replacement](capacitor-replacement.md)
and [JTAG Recovery](../recovery/jtag-recovery.md).

## Datasheets

- [NS7520 Data Sheet (DigiKey)](https://media.digikey.com/pdf/Data%20Sheets/Digi%20International%20PDFs/NS7520.pdf)
- [NS7520 Data Sheet v3 (Digi)](https://ftp1.digi.com/support/documentation/prd_nap_ns7520_ds.pdf)
- [NS7520 Hardware Reference Manual](https://docs.digi.com/resources/documentation/digidocs/pdfs/90000353.pdf)
