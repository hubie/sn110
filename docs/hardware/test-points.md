# JTAG & Test Points

Where to connect a JTAG adapter, a meter or a bench supply on the SN110 main
board (Strand p/n 220-604-0). For what to do once connected, see
[JTAG Recovery](../recovery/jtag-recovery.md).

!!! note "Photos wanted"
    This page has no photos yet. If you have the board out, a labelled photo
    of the JTAG pads and the power-supply corner would help a lot.

## JTAG pads

The NS7520's JTAG pins (208-QFP pins 170–174) are brought out to **five
pads in a row along the left edge of the board, next to the NS7520**. There
is no header; solder wires (or a cut ribbon cable) straight to the pads.

| Pad | NS7520 pin | Signal |
|-----|-----------|--------|
| 1 | 170 | TDO |
| 2 | 171 | TDI |
| 3 | 172 | TMS |
| 4 | 173 | TCK |
| 5 | 174 | TRST\* |

Before soldering, confirm each pad against its QFP pin with a continuity
tester. The chip's pin 1 marker is visible, and pins 157 and 208 are marked
on the silkscreen.

The JTAG ID is `0x1f0f0f0f` (ARM7TDMI, EmbeddedICE version 1).

### RESET\*

The CPU reset, **RESET\* (pin 158)**, has no pad. It sits right next to GND
(pin 157), so a solder bridge between them holds the chip in reset: check
with a continuity tester after working near them. RESET\* reads about 3.3 V
when the board runs normally. Wiring it to the adapter's reset line would
allow `reset halt` without power cycling; this has not been tried.

### Wiring a SEGGER J-Link (10-pin Cortex Debug)

Tested with a J-Link EDU Mini V2. On an IDC ribbon, wire *N* is connector
pin *N*; wire 1 has the stripe.

| Ribbon wire | J-Link signal | SN110 |
|---|---|---|
| 1 | VTref | 3.3 V (see [Power](#33-v-and-gnd)) |
| 2 | SWDIO / TMS | Pad 3 |
| 3 | GND | Board GND |
| 4 | SWCLK / TCK | Pad 4 |
| 5 | GND | Board GND (optional second ground) |
| 6 | SWO / TDO | Pad 1 |
| 7 | Key | — |
| 8 | NC / TDI | Pad 2 (labelled "NC" on breakouts because SWD does not use it; JTAG needs it) |
| 9 | GND detect | — |
| 10 | nRESET | Pad 5 (TRST\*) |

!!! warning "Keep the wires short"
    With long jumper wires through a 10-pin-to-0.1" breakout, the chip ID read
    fine but **every debug memory read returned a register value**, which
    looked like a broken chip. A short ribbon soldered straight to the pads
    fixed it: reads are exact from 50 kHz to 1 MHz.

!!! warning "Unplug the laptop's charger and external monitors"
    With the laptop grounded through its charger or a monitor, plugging or
    unplugging the SN110's PoE knocks the J-Link off USB. On battery with no
    monitors, it stays connected.

## 3.3 V and GND

The whole board runs from one 3.3 V rail.

| What | Where |
|---|---|
| **3.3 V** | The **+** leg of the 2200 µF output capacitor (C2), or any NS7520 VCC pin: 26, 36, 52, 64, 78, 86, 104, 118, 130, 143, 156, 182, 186, 208 |
| **GND** | The **−** leg of C2, or any NS7520 GND pin: 1, 27, 37, 53, 65, 79, 87, 105, 119, 131, 144, 157, 183, 188 |

!!! danger "Board GND is not chassis ground"
    The electronics ground is isolated from the chassis (PoE isolation). Take
    GND from the board, never from the case or a connector shell.

The capacitor legs are the easiest points to clip a meter to or solder a
wire to. A healthy board reads a steady 3.3 V there (a J-Link reports about
3.4–3.6 V as VTarget). A reading near 1 V that wanders means the supply is
failing: see [Capacitor Replacement](capacitor-replacement.md).

## Power supply

| Part | Role |
|---|---|
| Two 4-pin diode bridges (marked "2DC") | Rectify the PoE input |
| C1, 100 µF / 100 V electrolytic | Input capacitor (~48 V) |
| LM2576-HVS-3.3 | Switching regulator, PoE ~48 V straight to 3.3 V |
| Wound inductor next to the LM2576 | Output inductor |
| C2, 2200 µF / 25 V electrolytic | Output capacitor (3.3 V) |

The two electrolytics age badly; on 2004 boards they can fail without any
visible sign. See [Capacitor Replacement](capacitor-replacement.md).

## Flash and SDRAM

| Part | Details |
|---|---|
| Intel TE28F320C3-B | 4 MB, 16-bit, bottom-boot CFI flash. For the partition map, see [Flash Filesystem](../reference/flash-filesystem.md). |
| 4 × Samsung SDRAM | 16 MB total |
