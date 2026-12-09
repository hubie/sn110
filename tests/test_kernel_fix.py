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

    def test_v2_6_11(self):
        self.check('sn110-2_6_11.chk')


if __name__ == '__main__':
    unittest.main()
