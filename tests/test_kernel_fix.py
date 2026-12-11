"""Tests for tools/kernel_fix.py (the gcc 2.96 late stack allocation fix)."""

import os
import struct
import sys
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'tools'))
import kernel_fix as kf  # noqa: E402
import make_chk  # noqa: E402

OFFICIAL = os.path.join(os.path.dirname(__file__), '..', 'dump', 'official-firmware')

# number() in Strand v2.10.5, as compiled (the function that hung the node)
NUMBER_BUGGY = [
    0xE1A0C00D,  # mov   ip, sp
    0xE92DDFF0,  # push  {r4-r10, fp, ip, lr, pc}   (11 registers = 44 bytes)
    0xE24CB004,  # sub   fp, ip, #4
    0xE1A08000,  # mov   r8, r0
    0xE1A06001,  # mov   r6, r1
    0xE1A05003,  # mov   r5, r3
    0xE50B2070,  # str   r2, [fp, #-112]   <- below the saved registers, below sp
    0xE24DD05C,  # sub   sp, sp, #92       <- too late
    0xE59F2258,  # ldr   r2, [pc, #600]
]
NUMBER_FIXED = NUMBER_BUGGY[:3] + [0xE24DD05C] + NUMBER_BUGGY[3:7] + NUMBER_BUGGY[8:]


def code(words):
    return struct.pack(f'<{len(words)}I', *words)


class KernelFix(unittest.TestCase):

    def test_finds_number(self):
        sites = kf.find_late_allocs(code(NUMBER_BUGGY), 0x71820)
        self.assertEqual(len(sites), 1)
        push, sub, gap, fixable, _ = sites[0]
        self.assertEqual((push, sub, gap, fixable), (0x71824, 0x7183C, 4, True))

    def test_fix_moves_sub_sp_up(self):
        fixed, _ = kf.fix_late_allocs(code(NUMBER_BUGGY), 0x71820)
        self.assertEqual(fixed, code(NUMBER_FIXED))
        self.assertEqual(kf.find_late_allocs(fixed, 0x71820), [])

    def test_fix_is_idempotent(self):
        once, _ = kf.fix_late_allocs(code(NUMBER_BUGGY))
        twice, sites = kf.fix_late_allocs(once)
        self.assertEqual(once, twice)
        self.assertEqual(sites, [])

    def test_store_inside_saved_area_is_left_alone(self):
        words = list(NUMBER_BUGGY)
        words[6] = 0xE50B2020  # str r2, [fp, #-32]: inside the 44 saved bytes
        self.assertEqual(kf.find_late_allocs(code(words)), [])

    def test_gap_using_sp_is_not_moved(self):
        words = list(NUMBER_BUGGY)
        words[5] = 0xE1A0500D  # mov r5, sp: moving sub sp past it would change r5
        sites = kf.find_late_allocs(code(words))
        self.assertEqual(len(sites), 1)
        self.assertFalse(sites[0][3])
        fixed, _ = kf.fix_late_allocs(code(words))
        self.assertEqual(fixed, code(words))

    def test_gap_using_pc_is_not_moved(self):
        words = list(NUMBER_BUGGY)
        words[5] = 0xE59F5010  # ldr r5, [pc, #16]: offset would change if moved
        self.assertFalse(kf.find_late_allocs(code(words))[0][3])

    def test_strb_below_counts(self):
        words = [0xE1A0C00D, 0xE92DD800, 0xE24CB004,   # push {fp, ip, lr, pc}
                 0xE3A03000,                           # mov r3, #0
                 0xE54B3010,                           # strb r3, [fp, #-16]
                 0xE24DD00C]                           # sub sp, sp, #12
        self.assertEqual(len(kf.find_late_allocs(code(words))), 1)

    def test_checksum_is_unchanged_by_reordering(self):
        # The .chk checksum is a sum of words, so the fix keeps it
        buggy = b'\x00' * 4 + code(NUMBER_BUGGY)
        fixed = b'\x00' * 4 + code(NUMBER_FIXED)
        self.assertEqual(make_chk.chk_checksum(buggy[4:]), make_chk.chk_checksum(fixed[4:]))


def reset_image(hard_reset=kf.HARD_RESET_NOW, loop=kf.FLASH_LOOP_CODE, copies=1):
    """A fake image: the bootloader loop at 0x100C, hard_reset_now at 0x38AC."""
    img = bytearray(0x4000)
    img[kf.FLASH_LOOP_OFFSET:kf.FLASH_LOOP_OFFSET + 8] = code(loop)
    for k in range(copies):
        img[0x38AC + 0x100 * k:0x38BC + 0x100 * k] = code(hard_reset)
    return bytes(img)


class ResetFix(unittest.TestCase):

    def test_patches_hard_reset_now(self):
        fixed, status = kf.fix_reset(reset_image())
        self.assertEqual(status, 'fixed')
        self.assertEqual(fixed[0x38AC:0x38BC], code(kf.HARD_RESET_FIXED))
        # the jump goes to the loop's flash address in the backup bank
        self.assertEqual(kf.HARD_RESET_FIXED[3] - 0x10000000, kf.FLASH_LOOP_OFFSET)

    def test_idempotent(self):
        once, _ = kf.fix_reset(reset_image())
        twice, status = kf.fix_reset(once)
        self.assertEqual((twice, status), (once, 'already fixed'))

    def test_needs_the_flash_loop(self):
        img = reset_image(loop=(0, 0))
        self.assertEqual(kf.fix_reset(img), (img, 'no flash loop'))

    def test_ambiguous_is_left_alone(self):
        img = reset_image(copies=2)
        self.assertEqual(kf.fix_reset(img), (img, 'not found'))

    def test_missing_is_left_alone(self):
        img = reset_image(hard_reset=(0, 0, 0, 0))
        self.assertEqual(kf.fix_reset(img), (img, 'not found'))


def dmx_image(rearm=kf.DMX_RX_REARM, copies=1):
    """A fake kernel: the DMX driver's re-arm code at 0x6AD74 (as in v2.10.5)."""
    img = bytearray(0x8000)
    for k in range(copies):
        at = 0x6D74 + 0x100 * k
        img[at:at + 4 * len(rearm)] = code(rearm)
    return bytes(img)


class DmxRxFix(unittest.TestCase):

    def test_sets_dma_count_513(self):
        fixed, status = kf.fix_dmx_rx(dmx_image())
        self.assertEqual(status, 'fixed')
        self.assertEqual(fixed[0x6D90:0x6D94], code([kf.DMX_RX_COUNT_513]))
        self.assertEqual(fixed[:0x6D90] + fixed[0x6D94:], dmx_image()[:0x6D90] + dmx_image()[0x6D94:])

    def test_new_instruction_gives_513(self):
        # sub r0, ip, #imm8 with ip = 0x254 from the pattern's first word (mov ip, #0x254)
        w = kf.DMX_RX_COUNT_513
        self.assertEqual(w & 0xFFFFFF00, 0xE24C0000)  # sub r0, ip, #imm (no rotation)
        self.assertEqual(kf.DMX_RX_REARM[0], 0xE3A0CF95)  # mov ip, #0x254
        self.assertEqual(0x254 - (w & 0xFF), 513)

    def test_idempotent(self):
        once, _ = kf.fix_dmx_rx(dmx_image())
        twice, status = kf.fix_dmx_rx(once)
        self.assertEqual((twice, status), (once, 'already fixed'))

    def test_ambiguous_is_left_alone(self):
        img = dmx_image(copies=2)
        self.assertEqual(kf.fix_dmx_rx(img), (img, 'not found'))

    def test_missing_is_left_alone(self):
        img = bytes(0x8000)
        self.assertEqual(kf.fix_dmx_rx(img), (img, 'not found'))

    def test_only_searches_the_kernel(self):
        img = dmx_image()
        self.assertEqual(kf.fix_dmx_rx(img, 0x6000), (img, 'not found'))


class RealKernels(unittest.TestCase):
    """Uses Strand images when present (they are not in the repo)."""

    def check(self, name):
        path = os.path.join(OFFICIAL, name)
        if not os.path.exists(path):
            self.skipTest(f'{name} not present')
        with open(path, 'rb') as f:
            data = f.read()
        off = make_chk.find_fs_offset(data)
        text = data[make_chk.KERNEL_OFFSET:off]
        fixed, sites = kf.fix_late_allocs(text, make_chk.KERNEL_OFFSET)
        self.assertEqual(len(sites), 49)
        self.assertTrue(all(s[3] for s in sites))
        self.assertEqual(kf.find_late_allocs(fixed, make_chk.KERNEL_OFFSET), [])
        self.assertEqual(sorted(text), sorted(fixed))  # same bytes, only moved
        self.assertIn(0x71824, [s[0] for s in sites] if name == 'sn110-2_10_5.chk' else [0x71824])

    def test_v2_10_5(self):
        self.check('sn110-2_10_5.chk')
        self.check_reset('sn110-2_10_5.chk')

    def test_v2_6_11(self):
        self.check('sn110-2_6_11.chk')
        self.check_reset('sn110-2_6_11.chk')

    def test_dmx_rx_v2_10_5(self):
        path = os.path.join(OFFICIAL, 'sn110-2_10_5.chk')
        if not os.path.exists(path):
            self.skipTest('sn110-2_10_5.chk not present')
        with open(path, 'rb') as f:
            data = f.read()
        fixed, status = kf.fix_dmx_rx(data, make_chk.find_fs_offset(data))
        self.assertEqual(status, 'fixed')
        self.assertEqual(struct.unpack_from('<I', data, 0x6AD90)[0], 0xE3E00A0E)
        self.assertEqual(struct.unpack_from('<I', fixed, 0x6AD90)[0], kf.DMX_RX_COUNT_513)
        self.assertEqual(fixed[:0x6AD90] + fixed[0x6AD94:], data[:0x6AD90] + data[0x6AD94:])

    def test_dmx_rx_other_drivers_unchanged(self):
        path = os.path.join(OFFICIAL, 'sn110-2_6_11.chk')
        if not os.path.exists(path):
            self.skipTest('sn110-2_6_11.chk not present')
        with open(path, 'rb') as f:
            data = f.read()
        self.assertEqual(kf.fix_dmx_rx(data, make_chk.find_fs_offset(data)), (data, 'not found'))

    def check_reset(self, name):
        with open(os.path.join(OFFICIAL, name), 'rb') as f:
            data = f.read()
        fixed, status = kf.fix_reset(data, make_chk.find_fs_offset(data))
        self.assertEqual(status, 'fixed')
        at = data.find(code(kf.HARD_RESET_NOW))      # 0x38AC in v2.10.x, 0x3780 in v2.6.11
        self.assertEqual(fixed[at:at + 16], code(kf.HARD_RESET_FIXED))
        self.assertEqual(fixed[:at] + fixed[at + 16:], data[:at] + data[at + 16:])


if __name__ == '__main__':
    unittest.main()
