---
title: "No DMX input from a desk at its fastest DMX speed (frames back to back)"
category: runtime-errors
date: 2026-12-10
tags:
  - sn110
  - ns7520
  - dmx
  - dma
  - serial
  - kernel
  - make_chk
  - etc
component: kernel (Strand DMX driver), firmware/build-toolchain
severity: medium
symptoms:
  - "A DMX input port receives nothing from an ETC desk set to DMX speed \"Maximum\""
  - "The same desk at \"Slow\" or \"Fast\" works"
  - "/proc/dmx shows RxPkt not counting and RxDrp counting up about 2.4 per second"
  - "Strand's own firmware behaves the same (ETC's FAQ advises a slower DMX speed for SN110 nodes)"
root_cause: "Strand's DMX driver receives each frame into an 8191-byte DMA buffer and relies on the serial port's receive character gap timer (about 1.7 ms of idle line, measured) to close it. A desk that sends frames back to back never leaves the line idle that long, so frames run together until the buffer is full, and the driver drops each 8191-byte result."
related:
  - tools/kernel_fix.py
  - tools/make_chk.py
  - tests/test_kernel_fix.py
  - docs/getting-started/field-testing.md
---

# No DMX input from a desk at its fastest DMX speed

## Problem

ETC [advises](https://support.etcconnect.com/ETC/Getting_Started_with_ETC_and_FAQ/Problems_with_Strand_SN110_node_receiving_DMX)
a slower DMX speed for desks that feed an SN110. On 2026-12-09 we tested
this with an ETC Element on both input ports:

| Element DMX speed | Frames per second at the node | Result |
|---|---|---|
| Slow | 18.7 | every frame, all 512 slots correct |
| Fast | 33.3 | every frame, all 512 slots correct |
| Maximum | 0 | nothing; RxDrp counts up about 2.4 per second |

Strand's v2.10.5 firmware and ours behaved the same, on both ports.

## Root cause

The DMX driver in Strand's kernel receives a frame like this:

1. A break interrupt starts a DMA transfer into a buffer of 8191 bytes.
2. The serial port's **receive character gap timer** closes the buffer when
   no character has arrived for a while: about 1.7 ms with the driver's
   setting (measured, see below; the NS7520 manual's formula gives 0.33 ms).
3. The DMA interrupt handler checks the start code and the length, and
   delivers the frame. A length above 512, or one that differs from the
   previous frame, is dropped.

At "Maximum" the desk sends the next frame less than about 1.7 ms after the
last slot. The gap timer never closes the buffer, so
frames run together until the 8191 bytes are full (about 16 frames). Each
of those buffers is dropped: 39 frames per second / 16 = about 2.4 drops
per second, which is what `/proc/dmx` showed in the test.

### What the input needs

**At least about 1.7 ms between the end of one frame's last slot and the
start of the next frame** (the break, mark after break and start code count
as part of that time). We state **2 ms** to leave a margin. With all 512
channels that allows up to about 40 frames per second.

Measured on 2026-12-11, with a DMX cable from port 1's output to port 2's
input. The output leaves 3.0 ms between frames (39.1 frames per second); the input's gap timer setting (CT, register
0xFFD00018) was raised step by step until frames ran together:

| CT | Manual's formula | Frames received (of 39.1/s) |
|---|---|---|
| 2 (the driver's) | 0.33 ms | 39.1 |
| 3 to 8 | 0.36 to 0.50 ms | 39.0 to 39.2 |
| 10 | 0.56 ms | 38.8 |
| 12 | 0.61 ms | 32.8 |
| 15 to 180 | 0.69 to 5.3 ms | 19.5 (every other frame, with the fix) |

The edge (3.0 ms) is at CT 11, so one step is about 143 us, not the 27.8 us
of the formula `512 × (CT + 10) / 18.432 MHz`. At the driver's CT 2 that is
12 × 143 us ≈ 1.7 ms. This fits the desk results: the open firmware's own output (2.9 ms gaps) and the
Element's "Fast" (33 frames per second) work, "Maximum" does not. The
buffer gap timer is slow by a similar factor (see below).

### Reproducing it without a desk

Connect port 1's output to port 2's input with a DMX cable. The output
leaves 2.9 ms between frames, so the input works on both firmwares. Setting the input's gap timer much longer than a
frame gives the same failure as the desk:

```
dmxbench wr 0xffd00018 800003ff      # SER1 receive character gap timer: 28.7 ms
```

RX drops to 0 frames per second and RxDrp counts about 2.5 per second.

## Fix

`tools/kernel_fix.py` (`fix_dmx_rx`), applied by `make_chk.py` to the
user's own Strand image when the firmware image is built, changes one
instruction: the receive DMA count goes from 8191 to 513 bytes (start code
and 512 slots). A buffer can then never hold more than one frame.

| Input timing | Before | After |
|---|---|---|
| Gap between frames (all desks at a normal speed, the node's own output) | every frame | every frame, unchanged |
| Frames back to back (the node's own output, gap timer stretched) | 0 frames/s | 19.5 of 39 frames/s, all 512 slots correct, no drops |

Why only every other frame: the DMA moves 4-byte words, and 513 = 128 × 4 +
1. The last byte waits in the serial FIFO until the gap timer closes the
buffer or more bytes arrive. With frames back to back, the next frame's
first bytes complete the buffer. That frame is lost; the one after it is
received whole.

With frames back to back, the frame that is skipped arrives while the
driver waits for the next break, and the driver reads it from the FIFO by
interrupt (its own idle behaviour). That is about 8800 receive interrupts
per second at 39 frames per second, against about 40 without the fix. The
node kept DMX output at 39 frames per second and sACN correct during the
test. At normal timing the count is one interrupt per frame, as before.

**The node tells you.** While an input gets frames back to back, its status
on the LCD shows `LIVE ‼`, the LCD carousel adds the rate it gets
(`‼P2 in 19.5fps`), and the settings web page explains the warning (see
[LCD module](../../firmware/lcd-module.md)).

**Advice for ETC desks is unchanged: use "Fast" (33 frames per second, every
frame).** With the fix, a desk left on "Maximum" gives a working input at
about half its rate instead of none.

## What would give every frame, and why we stopped

Every frame needs the buffer closed at the break, with the last byte
flushed from the FIFO. We tried these as RAM patches (2026-12-10):

- **Break interrupt while receiving.** RBRK is set again for as long as
  the line is in a break. With the break interrupt left on, the break that
  started the frame gives an interrupt storm (90 to over 1000 interrupts per
  frame) and the node stops answering. Turning the break interrupt on only
  after the start code has arrived works (prototyped from user space).
- **DMA abort at the break.** Closes the buffer, but leaves the last byte in
  the FIFO: the next buffer then starts with slot 512 of the frame before.
  An earlier attempt also aborted on the storm described above, which
  locked the node.
- **Receive buffer gap timer.** Closes the buffer and flushes the FIFO, but
  it counts in steps of about 212 us on this chip (not the 27.8 us that the
  NS7520 manual's formula gives), as long as a whole break. Started at the
  break, it closed buffers at unpredictable points, and it keeps an expiry
  latched into the next buffer.
- **Character gap timer at a lower setting.** The driver's CT 2 is already
  near the bottom: CT 1 would gain about 0.14 ms, and CT 0 closed buffers in
  the middle of frames (RxLen 4).
- **Receive data match.** Closes the buffer on a chosen byte value, but any
  slot can hold that value.

## Prevention and testing

- `tests/test_kernel_fix.py` checks the patch on a synthetic image and, when
  `dump/official-firmware/` has them, on Strand v2.10.5 (patched at
  0x6AD90) and v2.6.11 (driver not recognised, image unchanged).
- `make_chk.py --info --base IMAGE` reports whether an image will get the fix.
- v2.10.7 and v2.6.11 have a different DMX driver: the fix reports "driver
  not recognised" and changes nothing.
