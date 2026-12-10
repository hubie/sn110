---
title: "Node freezes with \"1,4:OUI\" on the LCD: an ARMv5 instruction in libgcc's divide code"
category: runtime-errors
date: 2026-12-10
tags:
  - sn110
  - arm7tdmi
  - libgcc
  - toolchain
  - lcd
component: firmware/build-toolchain, minilib
severity: high
symptoms:
  - "The node stops answering on the network. The LCD shows \"1,4:OU\" (the start of \"1,4:OUI\")"
  - "With a DMX hold time of 60 s or more, it happens when the source stops, at the first redraw of the hold countdown"
  - "A power cycle brings it back"
root_cause: "The toolchain's libgcc is built for ARMv5T. Its divide helpers (__udivsi3, __divsi3) use CLZ, which the ARM7TDMI (ARMv4T) does not have. A division that reaches that code raises an undefined-instruction exception."
related:
  - src/oabi/udivmod.h
  - src/oabi/minilib.c
  - Makefile
  - tests/test_basics.c
---

# Node freezes with "1,4:OUI": an ARMv5 instruction in libgcc's divide code

## Problem

The node stops answering, and the LCD shows `1,4:OU`. Only a power cycle
brings it back.

One way to cause it with firmware built before this fix: set the DMX hold time to 60
seconds or more, send sACN to an output, then stop the source. About 10
seconds later (the 2.5 s source timeout, then the first redraw of the hold
countdown), the node freezes.

## What the LCD message means

Strand's kernel writes a short code to the LCD when the CPU takes an
exception: `%d,%d:%s` (see `die_if_kernel` in the kernel, near the string
`die_if_kernel re-entered`). `1,4:OUI` is:

- `4`: signal 4, SIGILL;
- `OUI`: "Oops: undefined instruction".

The LCD has room for only `1,4:OU`. Strand's handler then waits forever
with interrupts off, so the node does not reboot.

## Root cause

The ARM7TDMI has no divide instruction. For a division that gcc cannot turn
into a multiply, it calls a libgcc helper. With `-Os` this includes some
divisions by constants, such as `secs / 60` in the LCD's hold countdown.

The libgcc in our toolchain (`arm-linux-gnueabi`) is built for ARMv5T. Its
`__udivsi3` and `__divsi3` use `clz`, an ARMv5 instruction. `-march=armv4t`
changes only the code that we compile, not the libgcc that is linked.

The helpers return early when the divisor is 1 or a power of two, or when
the dividend is smaller than the divisor. Only other divisions reach `clz`.
That is why the bug stayed hidden:

| Division | Reaches `clz`? |
|---|---|
| `printf("%d")` | no: `_utoa` uses subtraction for base 10 |
| `%x` | no: 16 is a power of two |
| `fread(buf, 1, n, f)` | no: divisor 1 |
| hold countdown `secs / 60` | only when 60 s or more remain |
| output rate setting `1000 / fps` | always |

## Fix

- `src/oabi/udivmod.h`: a shift-and-subtract divide that uses only ARMv4
  instructions.
- `src/oabi/minilib.c` defines the libgcc helpers with it: `__udivsi3`,
  `__divsi3`, `__umodsi3`, `__modsi3`, `__aeabi_uidiv`, `__aeabi_idiv`,
  `__aeabi_uidivmod`, `__aeabi_idivmod`. Every device binary links
  `minilib.c`, so the linker no longer takes these helpers from libgcc.
- The `Makefile` checks each device binary after it is linked. The build
  fails if the binary contains an ARMv5 or later instruction (`clz`, `blx`,
  `ldrd`, `strd`, `pld`, the DSP multiplies, ...).
- `tests/test_basics.c` (`udivmod`) compares the divide with C's `/` and
  `%` for edge cases and 200,000 random pairs.

## Verification

On unit A, 2026-12-10, hold time 90 s, sACN to port 0 for 5 s, then stopped:

| Daemon | Result |
|---|---|
| built before this fix (libgcc divide) | froze about 10 s after the source stopped |
| with this fix | still running 40 s after the source stopped |

## Notes

- Strand's `die_if_kernel` writes the LCD code before it checks whether the
  exception came from the kernel or from a program. So the same `1,4:OUI`
  can appear for a fault in a user program.
- If a new libgcc helper appears in a build (for example 64-bit division,
  `__aeabi_uldivmod`), the instruction check catches it if it uses ARMv5
  instructions.
