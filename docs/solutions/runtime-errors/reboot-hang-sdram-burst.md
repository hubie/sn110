---
title: "Node hangs on a software reboot: the watchdog resets the chip during an SDRAM burst"
category: runtime-errors
date: 2026-12-10
tags:
  - sn110
  - ns7520
  - sdram
  - watchdog
  - reboot
  - kernel
  - make_chk
  - jtag
component: firmware/build-toolchain, kernel
severity: high
symptoms:
  - "After a reboot from the web page, a settings change or a firmware update, the node does not come back"
  - "The LCD keeps its last text; the node does not answer on the network"
  - "A power cycle brings it back. Strand's own reboot page says to power-cycle if the node has not rebooted after 30 seconds"
root_cause: "Strand's kernel waits for the watchdog reset in a loop that runs from SDRAM. The SDRAM uses full-page read bursts, which only stop on a burst-terminate command. The watchdog resets the NS7520 but not the SDRAM chip. If the reset comes during a burst, the SDRAM goes on driving the data bus, and the CPU cannot read its boot code from flash."
related:
  - tools/kernel_fix.py
  - tools/make_chk.py
  - tests/test_kernel_fix.py
  - docs/solutions/runtime-errors/kernel-stack-bug-hang.md
  - docs/getting-started/deploying.md
---

# Node hangs on a software reboot: watchdog reset during an SDRAM burst

## Problem

A software reboot sometimes does not finish. The node stops answering, and
the LCD keeps its last text, until it is switched off and on. This happened
on Strand's firmware and on ours. It is not related to flash writes: plain
reboots with nothing written before them hung too.

| Kernel | Software reboots | Hung |
|---|---|---|
| Strand v2.10.5, not fixed | 5 | 2 |
| Strand v2.10.5, fixed (this page) | 41 | 0 |

## How a software reboot works

1. `reboot.cgi` runs `nodecfg reboot now`.
2. `nodecfg` arms the NS7520 watchdog: in the System Control register
   (`0xFFB00000`) it sets SWE=1, SWRI=reset and SWT=11 (about 1.8 s). Then
   it calls `reboot()`.
3. The kernel's `hard_reset_now()` is only `b .`. The CPU spins there,
   with interrupts on, until the watchdog resets the chip.
4. After the reset the CPU starts at address 0, in the flash. The
   bootloader sets up the memory controller, copies the kernel to SDRAM and
   starts it.

## Root cause

The bootloader sets the SDRAM to **full-page bursts** (BSIZE=11 in its chip
select option register; the NS7520 manual says that JEDEC SDRAMs need this
for the burst-terminate command). A full-page read burst goes on until the
memory controller sends burst terminate or precharge. The SDRAM's chip
select only gates new commands. It does not stop a burst that is already
running.

The watchdog reset resets the NS7520, but the SDRAM is a separate chip and
is not reset. If the reset comes while a burst is running, the memory
controller never ends it. The SDRAM goes on putting data on the bus on every
clock, wrapping around its page. The CPU now tries to read its first
instructions from the flash, on the same bus. It gets a mix of flash and
SDRAM data, and runs into garbage.

The CPU in `b .` fetches instructions from SDRAM all the time. Interrupts
and DMA also read SDRAM. So the chance that a burst is running at the
moment of the reset is high.

## How it was found

1. **Repeated reboots.** Unit A rebooted itself in a loop with
   `nodecfg reboot now`. To recover from a hang, a smart outlet power-cycled
   the PoE switch. With an unfixed kernel, 2 of 5 reboots hung, with no
   flash write before them.
2. **JTAG on a hung node** (OpenOCD, `halt` by debug request):
   - Every memory controller register was at its reset value
     (MMCR `0x00020000`, CS0 base `0x00000001`, CS0 options `0x00000F04`).
     So the reset itself had worked.
   - Reads of *any* address (flash, 0, unmapped space) returned words that
     looked like kernel code, and a different value on every read of the
     same address. The flash cannot do that.
   - With the CS0 port size set to 32 bits, the reads were whole kernel
     instructions. With 16 bits, they were high halves of instructions.
     Something other than the flash was driving the data bus, with data
     from the kernel in SDRAM.
   - Commands to the flash (Read Array, Clear Status) changed nothing.

## Fix

`tools/kernel_fix.py` (`fix_reset`) replaces the 4 instructions of
`hard_reset_now()`:

```
before                          after
mov  ip, sp                     msr  cpsr_c, #0xD3       @ SVC mode, IRQ and FIQ off
push {fp, ip, lr, pc}           mvn  r1, #0x80000000     @ r1 = 0x7FFFFFFF
sub  fp, ip, #4                 ldr  pc, [pc, #-4]       @ jump to the next word
b    .                          .word 0x1000100C         @ flash: subs r1,r1,#1 / bge .-4
```

The CPU now waits for the watchdog in a loop **in the flash**. That loop is
the bootloader's start-up delay loop, at the start of the backup bank. With
interrupts off, nothing reads SDRAM any more, and the last burst ends. When
the watchdog fires, the only bus activity is a flash read, and the reset is
clean. The loop runs for minutes with r1 = 0x7FFFFFFF, and the watchdog
fires after about 1.8 s.

- The bootloader is part of every Strand image, at the same offset. Its code
  is the same in v2.6.11, v2.10.5 and v2.10.7. `fix_reset` checks the two
  loop instructions in the image before it patches. If they are not there,
  it does not patch.
- `hard_reset_now()` is at `0x38AC` in v2.10.x and `0x3780` in v2.6.11.
  `fix_reset` finds it by its 4 instructions, and patches only if there is
  exactly one match.
- `make_chk.py` applies the fix on every build, after the stack bug fix.
  `--no-kernel-fix` skips both. `make_chk.py --base <file> --info` shows
  whether an image has the fault.
- The patch changes word values, so the `.chk` checksum changes. The image
  is built with a new checksum anyway.

If the watchdog was not armed (a reboot that does not come from `nodecfg`),
the loop runs for a long time and the node does not reset. The original
`b .` had the same behaviour, so this is not worse.

## Verification

On unit A, built on v2.10.5 with the fix, 2026-12-10. Each reboot was
confirmed by the node's uptime going back to zero:

- 14 plain `nodecfg reboot now` reboots: none hung.
- 27 settings saves through the web form (each writes the settings to
  flash), each followed by a reboot: none hung.

With a 2-in-5 hang rate, 41 reboots without a hang by chance has a
probability of about 1 in 10^9.

## Notes

- The reboot at the end of an install runs the kernel that the node had
  before the install. For the first install from Strand's firmware, that is
  Strand's unrepaired kernel: 2 of 2 such reboots hung (v2.10.7 and v2.10.5,
  2026-12-10, same JTAG signature). So `install.sh` and `restore.sh` first run
  `rebootfix` (`src/rebootfix/rebootfix.c`, via `tools/live_reboot_fix.py`)
  on the node. It makes the same 4-word change in the running kernel's code
  in RAM (the node has no MMU), with the same checks as `fix_reset`; nothing
  in flash changes. After that, 5 of 5 first installs rebooted by themselves.
  If it cannot run, power-cycle the node 3 minutes after the flash started;
  the new image is already written.
- Strand's `reboot.cgi` says "Power cycle if not rebooted after 30
  seconds". Strand probably saw this fault too.
- To power-cycle a test node without a person there, a Matter outlet on the
  PoE switch can be switched from a macOS Shortcut
  (`shortcuts run "<name>"`).
