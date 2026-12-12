"""Tests for tools/httpd_fix.py (the file leak in Strand's httpd CGI code)."""

import os
import struct
import sys
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'tools'))
import httpd_fix as hf  # noqa: E402
import make_chk  # noqa: E402

OFFICIAL = os.path.join(os.path.dirname(__file__), '..', 'dump', 'official-firmware')


def fake_httpd(block, env_call=hf.ENV_CALL_ORIGINAL, env_cave=hf.ENV_CAVE_ORIGINAL):
    """A file the size of Strand's httpd with the given words at the patch sites."""
    d = bytearray(hf.HTTPD_SIZE)
    d[:4] = b'bFLT'
    struct.pack_into(f'<{len(block)}I', d, hf.BLOCK, *block)
    struct.pack_into(f'<{len(env_call)}I', d, hf.ENV_CALL, *env_call)
    struct.pack_into(f'<{len(env_cave)}I', d, hf.ENV_CAVE, *env_cave)
    return bytes(d)


def bl_target(addr, word):
    off = word & 0xFFFFFF
    if off & 0x800000:
        off -= 1 << 24
    return addr + 8 + 4 * off


class HttpdFix(unittest.TestCase):

    def test_fixes_original(self):
        new, status = hf.fix_httpd_cgi_leak(fake_httpd(hf.ORIGINAL))
        self.assertEqual(status, 'fixed')
        got = list(struct.unpack_from(f'<{len(hf.FIXED)}I', new, hf.BLOCK))
        self.assertEqual(got, hf.FIXED)
        # Only the three patch sites changed
        old = fake_httpd(hf.ORIGINAL)
        sites = [(hf.BLOCK, 4 * len(hf.ORIGINAL)), (hf.ENV_CALL, 4), (hf.ENV_CAVE, 12)]
        for i in range(len(new)):
            if new[i] != old[i]:
                self.assertTrue(any(o <= i < o + n for o, n in sites), hex(i))
        self.assertEqual(struct.unpack_from('<I', new, hf.ENV_CALL)[0], hf.ENV_CALL_FIXED[0])
        self.assertEqual(list(struct.unpack_from('<3I', new, hf.ENV_CAVE)), hf.ENV_CAVE_FIXED)

    def test_upgrades_partly_fixed(self):
        """An httpd with only the file-leak fix gets the setenv fix too."""
        full, _ = hf.fix_httpd_cgi_leak(fake_httpd(hf.ORIGINAL))
        partly = bytearray(full)
        struct.pack_into('<I', partly, hf.ENV_CALL, *hf.ENV_CALL_ORIGINAL)
        struct.pack_into('<3I', partly, hf.ENV_CAVE, *hf.ENV_CAVE_ORIGINAL)
        new, status = hf.fix_httpd_cgi_leak(bytes(partly))
        self.assertEqual(status, 'fixed')
        self.assertEqual(new, full)

    def test_idempotent(self):
        once, _ = hf.fix_httpd_cgi_leak(fake_httpd(hf.ORIGINAL))
        twice, status = hf.fix_httpd_cgi_leak(once)
        self.assertEqual(status, 'already fixed')
        self.assertEqual(once, twice)

    def test_refuses_unknown(self):
        other = list(hf.ORIGINAL)
        other[5] ^= 1
        data = fake_httpd(other)
        new, status = hf.fix_httpd_cgi_leak(data)
        self.assertNotIn(status, ('fixed', 'already fixed'))
        self.assertEqual(new, data)
        # The setenv site holds something unexpected: nothing is changed
        data = fake_httpd(hf.ORIGINAL, env_cave=[1, 2, 3])
        new, status = hf.fix_httpd_cgi_leak(data)
        self.assertNotIn(status, ('fixed', 'already fixed'))
        self.assertEqual(new, data)
        _, status = hf.fix_httpd_cgi_leak(b'bFLT' + bytes(100))
        self.assertNotIn(status, ('fixed', 'already fixed'))

    def test_calls_keep_their_targets(self):
        """The new code calls the same functions the old code did."""
        def targets(words):
            return {bl_target(hf.BLOCK + 4 * i, w) for i, w in enumerate(words)
                    if (w & 0x0F000000) == 0x0B000000}
        dup2, fork, strcpy, execl, exit_, fclose = 0x2CC0, 0x2B40, 0x289C, 0x1638, 0x1370, 0x1EE4
        self.assertEqual(targets(hf.FIXED), {dup2, fork, strcpy, execl, exit_, fclose})
        self.assertLessEqual(targets(hf.FIXED), targets(hf.ORIGINAL))
        # The parent no longer calls dup (0x2cb0) or close (0x2c20)
        self.assertNotIn(0x2CB0, targets(hf.FIXED))
        self.assertNotIn(0x2C20, targets(hf.FIXED))
        # The last instruction branches to the function's epilogue
        self.assertEqual(bl_target(hf.BLOCK + 4 * (len(hf.FIXED) - 1), hf.FIXED[-1]), 0x870)

    def test_setenv_branches(self):
        """setenv calls the helper, and the helper tail-calls free()."""
        self.assertEqual(bl_target(hf.ENV_CALL, hf.ENV_CALL_FIXED[0]), hf.ENV_CAVE)
        self.assertEqual(bl_target(hf.ENV_CALL, hf.ENV_CALL_ORIGINAL[0]), 0x1518)
        self.assertEqual(bl_target(hf.ENV_CAVE + 8, hf.ENV_CAVE_FIXED[2]), 0x312C)
        self.assertEqual(hf.ENV_CAVE_FIXED[2] >> 24, 0xEA)     # b, not bl: free returns to 0x1514

    def test_official_images(self):
        """Strand's own httpd matches the known code (skipped without the images)."""
        found = False
        for name in ('sn110-2_10_5.chk', 'sn110-2_6_11.chk'):
            path = os.path.join(OFFICIAL, name)
            if not os.path.exists(path):
                continue
            found = True
            _, _, _, fs = make_chk.read_chk(path)
            sb = make_chk.parse_superblock(fs)
            inum = make_chk.lookup(fs, sb, '/sbin/httpd')
            data = make_chk.read_file_data(fs, make_chk.read_inode(fs, sb, inum))
            _, status = hf.fix_httpd_cgi_leak(data)
            self.assertEqual(status, 'fixed', name)
        if not found:
            self.skipTest('official images not present')


if __name__ == '__main__':
    unittest.main()
