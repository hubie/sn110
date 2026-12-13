"""Fix a stack bug in the compiled code of Strand's SN110 kernels.

Every Strand kernel we have looked at (v2.6d, v2.6.11, v2.10.5, v2.10.7)
says in its build banner that it was compiled with "gcc version 2.96
20000110 (experimental)". In 49 functions of each, the compiled code stores
a local variable before the instruction that makes room for it on the stack.
Whether that is a bug in that compiler or the effect of a build option, we
have not established; the code itself is what matters here:

    mov   ip, sp
    push  {r4-r10, fp, ip, lr, pc}
    sub   fp, ip, #4
    ...
    str   r2, [fp, #-112]      <- the local is below sp here
    sub   sp, sp, #92          <- room for the locals is made only now

If an interrupt arrives between the two, the kernel saves the interrupted
registers on the stack, on top of that local. When the function goes on, it
uses a corrupted value. In number() (used by sprintf) the corrupted value is
the number base. The output pointer then goes wrong, and text from /proc
is written to address 0, over the CPU's exception vectors: the node hangs.
More interrupts make it more likely, so DMX output (above all in Strand
v2.10.7, which sends DMX from an interrupt) brings it on. Found 2026-12-08
with a JTAG watchpoint; see docs/reference/kernel-stack-bug.md.

The fix moves each late `sub sp, sp, #N` up to just after `sub fp, ip, #4`.
The instructions in between are moved down one slot; this is safe because
they do not use sp or pc (checked here), and `sub` does not change the flags.

Only the user's own Strand image is changed, while the firmware image is
built. Nothing from Strand is stored in this repository.

Copyright (c) 2026 SN110 Open Firmware Contributors
SPDX-License-Identifier: MIT
"""

import struct

MOV_IP_SP = 0xE1A0C00D          # mov ip, sp
SUB_FP_IP_4 = 0xE24CB004        # sub fp, ip, #4
SP, FP, PC = 13, 11, 15
MAX_GAP = 32                    # prologue instructions to look at


def _is_push_with_pc(w):
    """stmdb sp!, {..., pc} (push)."""
    return (w & 0xFFFF0000) == 0xE92D0000 and (w & 0x8000)


def _is_sub_sp_sp_imm(w):
    return (w & 0xFFFFF000) == 0xE24DD000


def _regs(w):
    """Registers named by a movable instruction, or None if it is not movable.

    Movable: data processing, single data transfer and halfword transfer,
    with no condition 0xF. Anything else (branches, block transfers, MSR,
    multiplies, coprocessor ...) returns None.
    """
    if (w >> 28) == 0xF:
        return None
    rn, rd, rm = (w >> 16) & 15, (w >> 12) & 15, w & 15
    top = (w >> 26) & 3
    if top == 1:                                   # LDR/STR
        regs = [rn, rd]
        if w & (1 << 25):                          # register offset
            regs.append(rm)
        return regs
    if top != 0:
        return None
    if (w & 0x0E000090) == 0x00000090:             # multiply / halfword space
        if (w >> 5) & 3 == 0:                      # multiply or swap
            return None
        regs = [rn, rd]
        if not (w & (1 << 22)):                    # register offset
            regs.append(rm)
        return regs
    opcode, s = (w >> 21) & 15, (w >> 20) & 1
    if 8 <= opcode <= 11 and not s:                # MRS/MSR/BX space
        return None
    regs = [rd]
    if opcode not in (13, 15):                     # MOV/MVN have no Rn
        regs.append(rn)
    if not (w & (1 << 25)):                        # register operand
        regs.append(rm)
        if w & (1 << 4):
            regs.append((w >> 8) & 15)             # register shift
    return regs


def _leaves(w):
    """True for a branch, or an instruction that writes pc."""
    if (w >> 25) & 7 == 5:                                    # B / BL
        return True
    if (w & 0x0E108000) == 0x08108000:                        # LDM with pc
        return True
    if (w & 0x0FFFFFF0) == 0x012FFF10:                        # BX
        return True
    top = (w >> 26) & 3
    if top in (0, 1) and (w >> 12) & 15 == PC and _regs(w) is not None:
        return True                                           # writes pc
    return False


def _store_below(w, saved_bytes):
    """True if w stores to [fp, #-off] below the registers the push saved."""
    if (w >> 26) & 3 == 1 and not (w & (1 << 20)):           # STR/STRB
        if (w >> 16) & 15 == FP and not (w & (1 << 25)) and (w & (1 << 24)) \
                and not (w & (1 << 23)):
            return (w & 0xFFF) >= saved_bytes
    if (w & 0x0E000090) == 0x00000090 and (w >> 5) & 3 and not (w & (1 << 20)):  # STRH
        if (w >> 16) & 15 == FP and (w & (1 << 22)) and (w & (1 << 24)) \
                and not (w & (1 << 23)):
            return (((w >> 4) & 0xF0) | (w & 0xF)) >= saved_bytes
    return False


def find_late_allocs(code, base=0):
    """Return a list of (push_addr, sub_sp_addr, gap, fixable, why).

    code is the kernel's code as bytes, base the address of code[0].
    Only prologues that store a local below the saved registers count.
    """
    n = len(code) // 4
    words = struct.unpack(f'<{n}I', code[:n * 4])
    found = []
    for i in range(1, n - 2):
        if words[i - 1] != MOV_IP_SP or not _is_push_with_pc(words[i]) \
                or words[i + 1] != SUB_FP_IP_4:
            continue
        saved = 4 * bin(words[i] & 0xFFFF).count('1')
        bad = False
        fixable, why = True, ''
        for k in range(i + 2, min(i + 2 + MAX_GAP, n)):
            w = words[k]
            if _is_sub_sp_sp_imm(w):
                if bad:
                    found.append((base + 4 * i, base + 4 * k, k - i - 2, fixable, why))
                break
            if _leaves(w):
                break               # control flow leaves the prologue
            if _store_below(w, saved):
                bad = True
            regs = _regs(w)
            if fixable and (regs is None or SP in regs or PC in regs):
                fixable, why = False, f'instruction 0x{w:08X} at 0x{base + 4 * k:X} cannot be moved'
    return found


def fix_late_allocs(code, base=0):
    """Return (fixed_code, sites). sites as in find_late_allocs."""
    out = bytearray(code)
    sites = find_late_allocs(code, base)
    for push, sub, gap, fixable, _ in sites:
        if not fixable:
            continue
        first = push - base + 8                    # just after sub fp, ip, #4
        last = sub - base                          # the sub sp, sp, #N
        sub_word = out[last:last + 4]
        out[first + 4:last + 4] = out[first:last]  # move the gap down one slot
        out[first:first + 4] = sub_word
    return bytes(out), sites


# ---------------------------------------------------------------------------
# Reboot hang: the watchdog reset can leave the SDRAM driving the data bus.
#
# Strand's reboot (`nodecfg reboot now`) arms the NS7520 watchdog and calls
# reboot(). The kernel's hard_reset_now() is just `b .`: the CPU spins in
# SDRAM until the watchdog resets the chip. The bootloader sets the SDRAM to
# full-page bursts, and a full-page burst only ends with a burst-terminate
# command. The watchdog resets the NS7520 but not the SDRAM chip. If the
# reset comes in the middle of a burst, the SDRAM goes on putting data on the
# bus. The CPU then cannot read the boot code from flash, and the node hangs
# until it is switched off. On a test node this happened in 2 of 5 reboots
# (2026-12-10). On the hung node, JTAG reads of any address returned kernel
# code that changed on every read, with every chip select at its reset value.
#
# The fix: hard_reset_now() turns interrupts off and spins in a loop in the
# flash instead. The watchdog then resets the chip while the CPU only reads
# flash, so no SDRAM burst can be in progress.
#
# The loop is the bootloader's delay loop at the start of the backup bank
# (flash 0x1000100C: `subs r1, r1, #1; bge 0x1000100C`). The bootloader is
# part of every Strand image, at the same place, and is the same in every
# version we have. With r1 = 0x7FFFFFFF the loop runs for minutes; the
# watchdog (armed by nodecfg, timeout about 2 s) fires long before.
# ---------------------------------------------------------------------------

HARD_RESET_NOW = (0xE1A0C00D,   # mov ip, sp
                  0xE92DD800,   # push {fp, ip, lr, pc}
                  0xE24CB004,   # sub fp, ip, #4
                  0xEAFFFFFE)   # b .
FLASH_LOOP = 0x1000100C         # flash address of the bootloader delay loop
FLASH_LOOP_OFFSET = 0x100C      # the same loop in an image (.chk offset)
FLASH_LOOP_CODE = (0xE2511001,  # subs r1, r1, #1
                   0xAAFFFFFD)  # bge  .-4
HARD_RESET_FIXED = (0xE321F0D3,  # msr cpsr_c, #0xD3   (SVC mode, IRQ and FIQ off)
                    0xE3E01102,  # mvn r1, #0x80000000 (r1 = 0x7FFFFFFF)
                    0xE51FF004,  # ldr pc, [pc, #-4]   (jump to the next word)
                    FLASH_LOOP)


def _words(seq):
    return struct.pack(f'<{len(seq)}I', *seq)


def fix_reset(image, kernel_end=None):
    """Return (image, status) with hard_reset_now() patched as described above.

    image is a whole .chk image (RAM address = offset in the image).
    status is 'fixed', 'already fixed', 'not found' (no single
    hard_reset_now() in the kernel) or 'no flash loop' (the bootloader in the
    image does not have the loop, so the jump target cannot be trusted).
    """
    end = kernel_end or len(image)
    loop = image[FLASH_LOOP_OFFSET:FLASH_LOOP_OFFSET + 8]
    if loop != _words(FLASH_LOOP_CODE):
        return image, 'no flash loop'
    old, new = _words(HARD_RESET_NOW), _words(HARD_RESET_FIXED)
    hits = [i for i in _find_all(image[:end], old) if i % 4 == 0]
    if not hits:
        done = [i for i in _find_all(image[:end], new) if i % 4 == 0]
        return image, 'already fixed' if len(done) == 1 else 'not found'
    if len(hits) != 1:
        return image, 'not found'
    out = bytearray(image)
    out[hits[0]:hits[0] + 16] = new
    return bytes(out), 'fixed'


def _find_all(data, needle):
    i = data.find(needle)
    while i >= 0:
        yield i
        i = data.find(needle, i + 1)


# ---------------------------------------------------------------------------
# DMX input from a desk that sends frames back to back (ETC "Maximum").
#
# Strand's v2.10.5 DMX driver receives each frame by DMA. When a break
# arrives, it starts the DMA into an 8191-byte buffer (DMA count 0x1FFF). The
# serial port's receive character gap timer closes the buffer when the line
# has been idle for about 1.7 ms (measured; the NS7520 manual's formula gives
# 0.33 ms); the driver then checks the frame and delivers it. A desk that
# sends frames back to back leaves less time than that after the last slot,
# so the buffer stays open: frame after frame goes into it
# until it is full. The driver drops each of those 8191-byte "frames" (wrong
# length), and the input delivers nothing. ETC's own advice is to set their
# desks to a slower DMX speed for these nodes. Measured with an ETC Element
# on 2026-12-09: "Slow" and "Fast" work, "Maximum" gives no input, on Strand's
# firmware and ours alike.
#
# The fix sets the DMA count to 513 (start code + 512 slots), so one buffer
# can never hold more than one frame. The DMA moves 4-byte words, so the last
# of the 513 bytes waits in the serial FIFO until the gap timer closes the
# buffer, or until more bytes arrive. With an idle gap (every other desk
# setting) nothing changes. With frames back to back, the next frame's first
# bytes complete the buffer; that frame is lost, but the one after it is
# received. So the input gets every other frame (about 20 of about 40 per
# second), all of them complete, instead of none.
#
# The new instruction does not need any new code: `ip` holds 0x254 here (set
# by the first instruction of the pattern and not changed before the patched
# one), and 0x254 - 0x53 = 513.
#
# Getting every frame would need the buffer closed at the break, with the
# last byte flushed from the FIFO. The NS7520 has no way to do that without
# the gap timers: see docs/solutions/runtime-errors/dmx-input-fast-desk.md.
# ---------------------------------------------------------------------------

DMX_RX_REARM = (0xE3A0CF95,     # mov ip, #0x254
                0xE5963248,     # ldr r3, [r6, #0x248]
                0xE2861FAD,     # add r1, r6, #0x2B4
                0xE5834000,     # str r4, [r3]
                0xE381120E,     # orr r1, r1, #0xE0000000
                0xE596524C,     # ldr r5, [r6, #0x24C]
                0xE28C3002,     # add r3, ip, #2
                0xE3E00A0E)     # mvn r0, #0xE000      (DMA count 0x1FFF)
DMX_RX_COUNT_513 = 0xE24C0053   # sub r0, ip, #0x53    (DMA count 513)


def fix_dmx_rx(image, kernel_end=None):
    """Return (image, status) with the DMX driver's receive DMA count set to 513.

    image is a whole .chk image (or the kernel part of one). status is
    'fixed', 'already fixed' or 'not found' (no single copy of the driver code
    above: a different driver, such as v2.10.7 or v2.6.11, is left alone).
    """
    end = kernel_end or len(image)
    old = _words(DMX_RX_REARM)
    new = _words(DMX_RX_REARM[:-1] + (DMX_RX_COUNT_513,))
    hits = [i for i in _find_all(image[:end], old) if i % 4 == 0]
    if not hits:
        done = [i for i in _find_all(image[:end], new) if i % 4 == 0]
        return image, 'already fixed' if len(done) == 1 else 'not found'
    if len(hits) != 1:
        return image, 'not found'
    at = hits[0] + len(old) - 4
    out = bytearray(image)
    out[at:at + 4] = struct.pack('<I', DMX_RX_COUNT_513)
    return bytes(out), 'fixed'
