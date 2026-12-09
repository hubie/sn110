---
title: "Node hangs with DMX output: compiled kernel code stores locals below the stack pointer"
category: runtime-errors
date: 2026-12-08
tags:
  - sn110
  - ns7520
  - arm7tdmi
  - kernel
  - interrupts
  - memory-corruption
  - make_chk
  - jtag
  - openocd
component: firmware/build-toolchain, kernel
severity: critical
symptoms:
  - "With DMX output running, the node stops answering (no ping, no telnet). LED2 keeps flashing; the LCD freezes"
  - "On Strand v2.10.7 it happens within seconds of a ps or a /proc read; on v2.10.5 within minutes"
  - "A power cycle is needed. The node then boots normally"
  - "In a RAM dump of a hung node, the exception vectors at address 0 hold text from /proc (\\nPPid:\\t0\\nUid:...)"
root_cause: "In 49 functions of Strand's kernels, the compiled code stores a local variable before `sub sp, sp, #N` makes room for it. An interrupt in that window saves its registers on top of the local. In number() (used by sprintf) the local is the number base; the output pointer then becomes 0 and text is written over the exception vectors."
related:
  - tools/kernel_fix.py
  - tools/make_chk.py
  - tests/test_kernel_fix.py
  - docs/getting-started/deploying.md
  - docs/recovery/jtag-recovery.md
---

# Node hangs with DMX output: kernel stores locals below the stack pointer

## Problem

With DMX output running, a node can stop working at random. It stops
answering on the network, and the LCD freezes. Only a power cycle brings it
back.

Reading a `/proc` file makes it much more likely: `ps`, `cat /proc/...`, and
also our own settings page, which reads `/proc/version`.

| Strand base | DMX output and `ps` every few seconds | Time to the hang |
|---|---|---|
| v2.10.7 | yes | seconds, often on the first `ps` |
| v2.10.5 | yes | 90 seconds to 6 minutes |
| either | no DMX output | not seen |

At first the LCD backlight looked like the cause, then the v2.10.7 DMX
driver. Neither was the cause.

## Root cause

Every Strand kernel we have says in its build banner (`/proc/version`) that
it was compiled with `gcc version 2.96 20000110 (experimental)`:

| Strand version | Kernel |
|---|---|
| 2.6d | #541, 23 Apr 2003 |
| v2.6.11 | #27, 5 Sep 2003 |
| v2.10.5 | #257, 24 Nov 2004 |
| v2.10.7 | #28, 20 Dec 2004 |

In 49 functions of each of these kernels, the compiled code stores a local
variable before it makes room for it on the stack. This is `number()`, the
function that `sprintf` uses to print numbers, in v2.10.5:

```
71820:  mov   ip, sp
71824:  push  {r4-r10, fp, ip, lr, pc}     @ 11 registers = 44 bytes
71828:  sub   fp, ip, #4
7182c:  mov   r8, r0
71830:  mov   r6, r1
71834:  mov   r5, r3
71838:  str   r2, [fp, #-112]              @ the base (10): BELOW sp
7183c:  sub   sp, sp, #92                  @ room for the locals: too late
```

When an interrupt comes, the kernel saves the interrupted registers on the
stack, just below sp (`__irq_svc` in `arch/armnommu/kernel/entry-armv.S`).
If the interrupt comes between `0x71838` and `0x7183c`, that frame is written
on top of the base. `number()` then formats with a base of about 12 million,
and returns a bad output pointer. `vsprintf` goes on writing through that
pointer, which is now 0. The rest of the text goes to address 0, over the
CPU's exception vectors. The next interrupt jumps into that text, and the
node hangs.

The window is one or a few instructions, so the chance of a hit grows with
the number of interrupts. v2.10.7 sends DMX from an interrupt, many
thousands of times a second, so it hangs in seconds. v2.10.5 sends DMX by
DMA, with far fewer interrupts, so it hangs in minutes. A large FTP transfer
(many Ethernet interrupts) can also cause it, which explains some failed
installs. `/proc` reads make it visible because they call `sprintf` many
times.

We have not established whether this is a bug in that compiler or the effect
of a build option. Either way, the compiled code is unsafe in a kernel that
saves interrupt frames on the same stack.

## How it was found

1. **RAM dump of a hung node** (JTAG, OpenOCD `dump_image`). The vectors at
   address 0 held a `/proc/1/status` record that started 39 bytes in. The
   real record was intact in the kernel's page buffer. Nothing else in the
   kernel code had changed.
2. **Simple detector.** A user program on the node can read address 0 (there
   is no MMU). A change of the first word shows the start of the corruption,
   before the node hangs.
3. **JTAG data watchpoint on address 0.** With the load running, the
   watchpoint stopped the CPU on the bad write: PC in `vsprintf`, writing
   through `r8 = 0`, while its buffer register (`r10`) still held the right
   page. The caller was `get_stat()` (`/proc/<pid>/stat`).
4. **The stack page at the hit.** Just below sp there was a stale interrupt
   frame. Its saved PC was `0x7183c` in `number()`, and its address was
   `fp - 112`: exactly the local that holds the base.

The OpenOCD commands for the watchpoint:

```tcl
halt
mww 0x0 0xef9f0000     ;# put back a word the kernel does not use
wp 0x0 4 w             ;# halt on any write to 0x0-0x3
resume
# ... run the load, wait for the halt, then read registers and the stack ...
rwp 0x0                ;# ALWAYS remove it before a power cycle
```

!!! warning "Remove the watchpoint before a power cycle"
    The kernel writes its vectors to address 0 while it boots. A watchpoint
    left armed stops the CPU at boot, and the node looks dead. Remove it
    (`rwp 0x0`) or stop OpenOCD first.

## Fix

`tools/kernel_fix.py` finds these function starts in the raw ARM code and
moves each late `sub sp, sp, #N` up to just after `sub fp, ip, #4`:

```
71828:  sub   fp, ip, #4
7182c:  sub   sp, sp, #92                  @ room for the locals first
71830:  mov   r8, r0
71834:  mov   r6, r1
71838:  mov   r5, r3
7183c:  str   r2, [fp, #-112]              @ now above sp: safe
```

- It changes a function only if a store in the gap lands below the saved
  registers.
- It moves only simple instructions that do not use sp or pc. Anything else
  is reported, and the function is left unchanged. (In the four kernels
  above, all 49 functions are fixable.)
- `make_chk.py` applies it to the user's own Strand image on every build.
  Nothing from Strand is stored in this repository.
- The `.chk` checksum is a sum of words, so moving words does not change it.

To compare with an unfixed build: `make_chk.py --no-kernel-fix`. To count
the affected functions in an image: `make_chk.py --base <file> --info`.

## Verification

On unit A, built on v2.10.5 with the fix: 25 minutes of DMX output on both
ports (from sACN), with `ps` and `/proc` reads every few seconds and the
watchpoint armed. The watchpoint never fired. Without the fix, the same
load hit it after 90 s, 117 s, 346 s and about 6 minutes.

## Notes

- Installing onto a node that still runs an unfixed kernel can hang during
  the upload (it is a large FTP transfer). The bootloader then finds a bad
  checksum in the main bank and boots the backup bank, so the node is not
  bricked. Power-cycle it and run the installer again. After the first
  successful install, the node runs a fixed kernel.
- Strand's own v2.10.7 boot script stopped the web server's debug pages from
  refreshing by themselves ("don't automatically refresh debug pages").
  Those pages read `/proc`. This may have been Strand's workaround for the
  same hang.
- User programs are not affected: an interrupt in user mode saves its frame
  on the kernel stack, not on the program's stack.
