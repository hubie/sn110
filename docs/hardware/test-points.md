# JTAG & Test Points

Where to connect a JTAG adapter, a meter or a bench supply on the SN110 main
board. For what to do once connected, see
[JTAG Recovery](../recovery/jtag-recovery.md).

[![SN110 main board, component side, annotated](img/board-top-annotated.jpg)](img/board-top-annotated.jpg)

*Component side of the main board (click to enlarge; unannotated:
[board-top.jpg](img/board-top.jpg)). The labels are drawn by
`tools/annotate_board.py`; edit its tables to correct or add one.*

!!! note "Boards differ slightly"
    The JTAG work was done on a board that differs slightly from this one
    (see [Board Overview](board-overview.md#board-details)). The two
    electrolytic capacitors are on the back of the board: see the
    [back of the board](board-overview.md#back-of-the-board) photo.

## JTAG pads

The NS7520's JTAG pins (208-QFP pins 170–174) are brought out to **five
pads in a row along the left edge of the board, next to the NS7520**. There
is no header; solder wires (or a cut ribbon cable) straight to the pads.
**Pad 1 is the top pad** (nearest pin 157); pin numbers increase down the
CPU's left side.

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
| 1 | VTref | 3.3 V (see [3.3 V and GND](#33-v-and-gnd)) |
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

!!! warning "Keep the computer's ground away from the J-Link"
    When the computer is grounded through a charger or an external monitor,
    plugging or unplugging the SN110's PoE can knock the J-Link off USB. A
    laptop on battery with no monitors keeps it connected.

## 3.3 V and GND

The whole board runs from one 3.3 V rail.

| What | Where |
|---|---|
| **3.3 V** | **U9 (LM2576) pin 4, FEEDBACK**: on the fixed 3.3 V regulator it is tied to the regulated output. Or the **+** solder point of the 2200 µF output capacitor, or any NS7520 VCC pin: 26, 36, 52, 64, 78, 86, 104, 118, 130, 143, 156, 182, 186, 208 |
| **GND** | **U9 pin 3** (and its tab), the **−** solder point of the output capacitor, or any NS7520 GND pin: 1, 27, 37, 53, 65, 79, 87, 105, 119, 131, 144, 157, 183, 188 |

!!! danger "U9 pin 2 is not 3.3 V"
    LM2576 pin 2 (OUTPUT) is the regulator's **switching** output, which
    drives the inductor L14. It is a square wave swinging up to the ~48 V
    input; a meter may show an average near 3.3 V, but it is not a supply.
    Never connect a JTAG adapter's VTref there. Pin 1 (VIN) carries the
    full PoE input voltage.

!!! danger "Board GND is not chassis ground"
    The electronics ground is isolated from the chassis (PoE isolation). Take
    GND from the board, never from the case or a connector shell.

The output capacitor's solder points (bottom-right corner, see the photo) and
U9's pins are the easiest places to clip a meter to or solder a wire to. A healthy board reads a steady 3.3 V there (a J-Link reports about
3.4–3.6 V as VTarget). A reading near 1 V that wanders means the supply is
failing: see [Capacitor Replacement](capacitor-replacement.md).

## Power supply

| Part | Role |
|---|---|
| D7, D8 (4-pin diode bridges, marked "2DC") | Rectify the PoE input |
| Input capacitor, 100 µF / 100 V electrolytic (back of board) | Input filter (~48 V); solder points just below U9 |
| U9, LM2576HVS-3.3 | Switching regulator, PoE ~48 V straight to 3.3 V |
| L14 | Output inductor |
| Output capacitor, 2200 µF / 25 V electrolytic (back of board) | Output filter (3.3 V); solder points in the bottom-right corner |

LM2576 pinout (TO-263, pins numbered 1–5 left to right on the silkscreen):
1 VIN, 2 OUTPUT (switch node), 3 GND (and tab), 4 FEEDBACK, 5 ON/OFF.

!!! note "Designators"
    The silkscreen labels C1 and C2 on the component side are small tantalum
    capacitors, not the two electrolytics. The electrolytics' own
    designators (on the back) have not been recorded yet.

The two electrolytics age badly; on 2004 boards they can fail without any
visible sign. See [Capacitor Replacement](capacitor-replacement.md).

## Flash and SDRAM

| Part | Details |
|---|---|
| U5: Intel TE28F320C3-B | 4 MB, 16-bit, bottom-boot CFI flash (under the sticker). For the partition map, see [Flash Filesystem](../reference/flash-filesystem.md). |
| U7, U15: Samsung K4S641632H SDRAM | 2 × 64 Mbit = 16 MB |
| "V2.6.11" sticker on U5 | The factory firmware version of this board, not a board revision. The board ran v2.10.7 |
