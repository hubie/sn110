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
root_cause: "Strand's DMX driver receives each frame into an 8191-byte DMA buffer and relies on the serial port's receive character gap timer (333 us of idle line) to close it. A desk that sends frames back to back never leaves the line idle that long, so frames run together until the buffer is full, and the driver drops each 8191-byte result."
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
   no character has arrived for 333 us (the driver sets the timer to its
   smallest useful value; the minimum the chip allows is 278 us).
3. The DMA interrupt handler checks the start code and the length, and
   delivers the frame. A length above 512, or one that differs from the
   previous frame, is dropped.

At "Maximum" the desk sends the next break soon after the last slot, with
less than 333 us of idle line. The gap timer never closes the buffer, so
frames run together until the 8191 bytes are full (about 16 frames). Each
of those buffers is dropped: 39 frames per second / 16 = about 2.4 drops
per second, which is what `/proc/dmx` showed at the theatre.

### Reproducing it without a desk

The loopback (port 1 output → port 2 input) leaves 2.9 ms between frames, so
it works on both firmwares. Setting the input's gap timer much longer than a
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
| Gap between frames (all desks at a normal speed, the loopback) | every frame | every frame, unchanged |
| Frames back to back (gap timer stretched, loopback) | 0 frames/s | 19.5 of 39 frames/s, all 512 slots correct, no drops |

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

**Advice for ETC desks is unchanged: use "Fast" (33 frames per second, every
frame).** With the fix, a desk left on "Maximum" gives a working input at
about half its rate instead of none.

## What would give every frame, and why we stopped

Every frame needs the buffer closed at the break, with the last byte
flushed from the FIFO. We tried these on unit A (RAM patches, 2026-12-10):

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
- **Character gap timer at its minimum (278 us).** Longer than the shortest
  break plus mark-after-break plus start code (about 140 us).
- **Receive data match.** Closes the buffer on a chosen byte value, but any
  slot can hold that value.

## Prevention and testing

- `tests/test_kernel_fix.py` checks the patch on a synthetic image and, when
  `dump/official-firmware/` has them, on Strand v2.10.5 (patched at
  0x6AD90) and v2.6.11 (driver not recognised, image unchanged).
- `make_chk.py --info --base IMAGE` reports whether an image will get the fix.
- v2.10.7 and v2.6.11 have a different DMX driver: the fix reports "driver
  not recognised" and changes nothing.
