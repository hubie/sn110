"""Tests for the tested-base list in tools/make_chk.py."""

import os
import sys
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'tools'))
import make_chk  # noqa: E402

OFFICIAL = os.path.join(os.path.dirname(__file__), '..', 'dump', 'official-firmware')


class TestedBases(unittest.TestCase):

    def test_unknown_image_is_untested(self):
        self.assertIsNone(make_chk.tested_base(b'not a firmware image'))

    def test_entries_are_sha256_hex(self):
        for digest, entry in make_chk.TESTED_BASES.items():
            self.assertEqual(len(digest), 64)
            int(digest, 16)
            self.assertTrue(entry['desc'])
            self.assertTrue(entry['kernel'].startswith('Linux version '))

    def test_unknown_kernel_is_not_tested(self):
        self.assertFalse(make_chk.tested_kernel('Linux version 9.9 #1 Mon Jan 1 00:00:00 GMT 2004'))

    @unittest.skipUnless(os.path.exists(os.path.join(OFFICIAL, 'sn110-2_10_5.chk')),
                         'official 2.10.5 image not present')
    def test_2_10_5_is_tested(self):
        with open(os.path.join(OFFICIAL, 'sn110-2_10_5.chk'), 'rb') as f:
            data = f.read()
        self.assertIn('2.10.5', make_chk.tested_base(data))
        # The recorded kernel string is exactly the one in the image
        self.assertTrue(make_chk.tested_kernel(make_chk.kernel_version(data)[0]))

    @unittest.skipUnless(os.path.exists(os.path.join(OFFICIAL, 'sn110-2_6_11.chk')),
                         'official 2.6.11 image not present')
    def test_2_6_11_is_not_tested(self):
        with open(os.path.join(OFFICIAL, 'sn110-2_6_11.chk'), 'rb') as f:
            self.assertIsNone(make_chk.tested_base(f.read()))


if __name__ == '__main__':
    unittest.main()
