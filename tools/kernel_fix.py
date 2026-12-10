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
