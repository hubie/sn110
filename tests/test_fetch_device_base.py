"""Tests for the base-image choice in tools/fetch_device_base.py.

Run: python3 -m unittest discover -s tests -p 'test_*.py'
"""

import datetime
import os
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'tools'))
import fetch_device_base as fdb  # noqa: E402

K_OLD = ('Linux version 2.0.38.1pre7arm (x@y) (gcc version 2.96) '
         '#100 Mon Mar 1 10:00:00 GMT 2004')
K_RUN = ('Linux version 2.0.38.1pre7arm (x@y) (gcc version 2.96) '
         '#257 Wed Nov 24 16:34:37 GMT 2004')
K_NEW = ('Linux version 2.0.38.1pre7arm (x@y) (gcc version 2.96) '
         '#300 Mon Jan 10 09:00:00 GMT 2005')
DATES = {K_OLD: datetime.datetime(2004, 3, 1, 10), K_RUN: datetime.datetime(2004, 11, 24, 16, 34, 37),
         K_NEW: datetime.datetime(2005, 1, 10, 9)}


def img(label, kind, kernel=K_RUN, version='2.10.5', data=None):
    return {'label': label, 'kind': kind, 'ours': kind == 'ours', 'ok': kind in ('strand', 'ours'),
            'kernel': kernel, 'kdate': DATES.get(kernel), 'version': version,
            'image': data if data is not None else f'{label}-{kernel}'.encode()}


class ChooseBase(unittest.TestCase):

    def test_main_bank_strand_is_used(self):
        main = img('main bank', 'strand')
        backup = img('backup bank', 'strand', K_OLD, '2.6.11')
        chosen, _ = fdb.choose_base(main, backup, [], K_RUN)
        self.assertIs(chosen, main)

    def test_reinstall_uses_backup_with_same_kernel(self):
        main = img('main bank', 'ours')
        backup = img('backup bank', 'strand')
        chosen, _ = fdb.choose_base(main, backup, [], K_RUN)
        self.assertIs(chosen, backup)

    def test_reinstall_prefers_saved_copy_over_older_backup(self):
        # Node was updated to 2.10.5 by Strand; factory 2.6.11 is in the backup bank
        main = img('main bank', 'ours')
        backup = img('backup bank', 'strand', K_OLD, '2.6.11')
        saved = img('saved copy a.chk', 'strand')
        chosen, _ = fdb.choose_base(main, backup, [saved], K_RUN)
        self.assertIs(chosen, saved)

    def test_never_picks_an_older_kernel(self):
        main = img('main bank', 'ours')
        backup = img('backup bank', 'strand', K_OLD, '2.6.11')
        chosen, why = fdb.choose_base(main, backup, [], K_RUN)
        self.assertIsNone(chosen)
        self.assertIn('BASE_CHK', why)
        self.assertIn('backup bank', why)

    def test_newer_kernel_is_allowed_when_nothing_matches(self):
        main = img('main bank', 'ours')
        backup = img('backup bank', 'strand', K_NEW, '2.11.0')
        chosen, why = fdb.choose_base(main, backup, [], K_RUN)
        self.assertIs(chosen, backup)
        self.assertIn('NEWER', why)

    def test_same_answer_every_time(self):
        main = img('main bank', 'ours')
        backup = img('backup bank', 'strand')
        saved = [img('saved copy a.chk', 'strand'), img('saved copy b.chk', 'strand', K_OLD)]
        first = fdb.choose_base(main, backup, saved, K_RUN)[0]
        for _ in range(3):
            self.assertIs(fdb.choose_base(main, backup, saved, K_RUN)[0], first)


class Store(unittest.TestCase):

    def test_save_copy_never_overwrites_and_is_idempotent(self):
        with tempfile.TemporaryDirectory() as d:
            a = img('main bank', 'strand', data=b'A' * 100)
            path, created = fdb.save_copy(d, a)
            self.assertTrue(created)
            path2, created2 = fdb.save_copy(d, a)
            self.assertEqual(path, path2)
            self.assertFalse(created2)
            b = img('main bank', 'strand', data=b'B' * 100)
            path3, _ = fdb.save_copy(d, b)
            self.assertNotEqual(path, path3)
            with open(path, 'rb') as f:
                self.assertEqual(f.read(), b'A' * 100)

    def test_store_dir_is_per_node(self):
        old = os.environ.get('SN110_HOME')
        os.environ['SN110_HOME'] = '/x'
        try:
            self.assertEqual(fdb.store_dir('00:e0:01:00:ec:fd'), '/x/bases/00e00100ecfd')
        finally:
            if old is None:
                del os.environ['SN110_HOME']
            else:
                os.environ['SN110_HOME'] = old


class RealImage(unittest.TestCase):
    """Uses the official image when it is present (it is not in the repo)."""

    PATH = os.path.join(os.path.dirname(__file__), '..', 'dump', 'official-firmware',
                        'sn110-2_10_5.chk')

    @unittest.skipUnless(os.path.exists(PATH), 'official image not present')
    def test_analyse_strand_image(self):
        with open(self.PATH, 'rb') as f:
            data = f.read()
        info = fdb.analyse('backup bank', fdb.trim_bank(data + b'\xff' * 1000))
        self.assertEqual(info['kind'], 'strand')
        self.assertEqual(info['version'], '2.10.5')
        self.assertEqual(info['image'], data)


if __name__ == '__main__':
    unittest.main()
