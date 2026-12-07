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

| Item | Value |
|------|-------|
| **Manufacturer** | Strand Lighting |
| **Part number** | 220-604-0 |
| **Firmware label** | "V2.6.11" sticker on the flash chip (U5): the factory firmware version, not a board revision. This unit was running v2.10.5. |
| **Date code** | 16/08/2004 |
| **MAC prefix** | 00:E0:01 (Strand Lighting OUI) |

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

## I/O Board

A second PCB, marked **RB/REF2110/A** and dated 13/10/2004, carries the
connectors. (The processor board is marked REF2108/A.)

![The I/O board (RB/REF2110/A), connector side](img/io-board.jpg)

What the photo shows:

- the two 5-pin XLR DMX connectors along the top edge
- **SK5**, a large connector block on the right
- **SK1**, an RJ45 jack on the bottom edge
- a ribbon-cable connector on the left edge, probably the link to the
  processor board
- its own crystal (XTAL2) and a DIP-style part (U11)
- three 10 µF / 25 V tantalum capacitors (C47, C48, C49) and two
  electrolytic capacitors

Which jack carries Ethernet and which carry DMX is not confirmed yet.

## Ports and Connectors

| Port | Type | Purpose |
|------|------|---------|
| **DMX 1** | 5-pin XLR | DMX512 I/O (configurable TX/RX) |
| **DMX 2** | 5-pin XLR | DMX512 I/O (configurable TX/RX) |
| **Ethernet** | RJ45 | 10/100 Ethernet |
| **LCD** | 96x32 pixel panel | Status display (16x4 characters, CP437 font) |

## Datasheets

- [NS7520 Data Sheet (DigiKey)](https://media.digikey.com/pdf/Data%20Sheets/Digi%20International%20PDFs/NS7520.pdf)
- [NS7520 Data Sheet v3 (Digi)](https://ftp1.digi.com/support/documentation/prd_nap_ns7520_ds.pdf)
- [NS7520 Hardware Reference Manual](https://docs.digi.com/resources/documentation/digidocs/pdfs/90000353.pdf)
