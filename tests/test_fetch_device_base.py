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


class PreferTested(unittest.TestCase):
    """Install: a tested Strand image wins wherever it is. Restore: the original wins."""

    K_2107 = ('Linux version 2.0.38.1pre7arm (x@y) (gcc version 2.96) '
              '#28 Mon Dec 20 11:11:29 GMT 2004')

    def setUp(self):
        self._real = fdb.tested_base
        fdb.tested_base = lambda data: 'tested' if data.startswith(b'TESTED') else None
        DATES[self.K_2107] = datetime.datetime(2004, 12, 20, 11, 11, 29)

    def tearDown(self):
        fdb.tested_base = self._real

    def test_v2107_node_uses_tested_backup(self):
        main = img('main bank', 'strand', self.K_2107, '2.10.7')
        backup = img('backup bank', 'strand', K_RUN, '2.10.5', data=b'TESTED-2.10.5')
        chosen, why = fdb.choose_base(main, backup, [], self.K_2107)
        self.assertIs(chosen, backup)
        self.assertIn('not a tested base', why)

    def test_tested_main_bank_is_used(self):
        main = img('main bank', 'strand', data=b'TESTED-main')
        backup = img('backup bank', 'strand', data=b'TESTED-backup')
        self.assertIs(fdb.choose_base(main, backup, [], K_RUN)[0], main)

    def test_reinstall_uses_tested_saved_copy(self):
        main = img('main bank', 'ours', self.K_2107)
        backup = img('backup bank', 'strand', K_OLD, '2.6.11')
        saved = img('saved copy a.chk', 'strand', K_RUN, '2.10.5', data=b'TESTED-saved')
        self.assertIs(fdb.choose_base(main, backup, [saved], K_RUN)[0], saved)

    def test_no_tested_image_falls_back_to_main_bank(self):
        main = img('main bank', 'strand', self.K_2107, '2.10.7')
        backup = img('backup bank', 'strand', K_OLD, '2.6.11')
        self.assertIs(fdb.choose_base(main, backup, [], self.K_2107)[0], main)

    def test_restore_prefers_the_original(self):
        main = img('main bank', 'ours')
        backup = img('backup bank', 'strand', data=b'TESTED-2.10.5')
        original = img('original firmware', 'strand', self.K_2107, '2.10.7')
        chosen, why = fdb.choose_base(main, backup, [], K_RUN, purpose='restore',
                                      original=original)
        self.assertIs(chosen, original)
        self.assertIn('before SN110 Open Firmware', why)

    def test_restore_without_original_uses_running_kernel(self):
        main = img('main bank', 'ours')
        backup = img('backup bank', 'strand')
        self.assertIs(fdb.choose_base(main, backup, [], K_RUN, purpose='restore')[0], backup)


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

    def test_original_is_recorded_once(self):
        with tempfile.TemporaryDirectory() as d:
            first = img('main bank', 'strand', data=b'\x00' * 0x3000)
            first['saved_as'], _ = fdb.save_copy(d, first)
            self.assertTrue(fdb.record_original(d, first))
            second = img('main bank', 'strand', data=b'\x01' * 0x3000)
            second['saved_as'], _ = fdb.save_copy(d, second)
            self.assertFalse(fdb.record_original(d, second))
            with open(os.path.join(d, fdb.ORIGINAL_NOTE)) as f:
                self.assertEqual(f.read().strip(), os.path.basename(first['saved_as']))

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

    def test_store_dir_defaults_to_the_project_folder(self):
        old = os.environ.pop('SN110_HOME', None)
        try:
            project = os.path.dirname(os.path.dirname(os.path.abspath(fdb.__file__)))
            self.assertEqual(fdb.store_dir('00:e0:01:00:ec:fd'),
                             os.path.join(project, 'dump', 'bases', '00e00100ecfd'))
        finally:
            if old is not None:
                os.environ['SN110_HOME'] = old

    def test_copies_from_the_old_home_store_are_adopted(self):
        mac = '00:e0:01:00:ec:fd'
        with tempfile.TemporaryDirectory() as legacy, tempfile.TemporaryDirectory() as new:
            old = os.path.join(legacy, 'bases', '00e00100ecfd')
            os.makedirs(old)
            for name, body in (('strand-v2.10.7-aaa.chk', b'A'), ('strand-v2.10.5-bbb.chk', b'B'),
                               (fdb.ORIGINAL_NOTE, b'strand-v2.10.7-aaa.chk\n'), ('notes.txt', b'x')):
                with open(os.path.join(old, name), 'wb') as f:
                    f.write(body)
            folder = os.path.join(new, 'bases', '00e00100ecfd')
            os.makedirs(folder)
            with open(os.path.join(folder, 'strand-v2.10.5-bbb.chk'), 'wb') as f:
                f.write(b'kept')

            copied = fdb.adopt_legacy_copies(folder, mac, legacy_home=legacy)

            self.assertEqual(copied, [fdb.ORIGINAL_NOTE, 'strand-v2.10.7-aaa.chk'])
            with open(os.path.join(folder, 'strand-v2.10.5-bbb.chk'), 'rb') as f:
                self.assertEqual(f.read(), b'kept')            # never overwritten
            self.assertFalse(os.path.exists(os.path.join(folder, 'notes.txt')))
            self.assertEqual(sorted(os.listdir(old)), sorted([   # old store left as it is
                'strand-v2.10.7-aaa.chk', 'strand-v2.10.5-bbb.chk', fdb.ORIGINAL_NOTE, 'notes.txt']))
            self.assertEqual(fdb.adopt_legacy_copies(folder, mac, legacy_home=legacy), [])

    def test_no_old_home_store(self):
        with tempfile.TemporaryDirectory() as legacy, tempfile.TemporaryDirectory() as new:
            self.assertEqual(fdb.adopt_legacy_copies(new, '00:e0:01:00:ec:fd', legacy_home=legacy), [])


class FlashreadRetry(unittest.TestCase):
    """The node's httpd sometimes closes a connection without an answer."""

    class Resp:
        def __init__(self, body): self.body = body
        def read(self): return self.body
        def __enter__(self): return self
        def __exit__(self, *a): return False

    def run_with(self, outcomes, **kw):
        import http.client
        from unittest import mock
        calls = []

        def fake(url, timeout):
            calls.append(url)
            o = outcomes[len(calls) - 1]
            if o == 'drop':
                raise http.client.RemoteDisconnected('Remote end closed connection without response')
            return self.Resp(o)
        with mock.patch.object(fdb.urllib.request, 'urlopen', fake), mock.patch.object(fdb.time, 'sleep'):
            return fdb.flashread('10.0.0.1', 'bank=5', **kw), len(calls)

    def test_retries_a_dropped_connection(self):
        body = b'Content-Type: application/octet-stream\r\n\r\nDATA'
        self.assertEqual(self.run_with(['drop', 'drop', body]), (b'DATA', 3))

    def test_gives_up_after_the_attempts(self):
        import http.client
        with self.assertRaises(http.client.RemoteDisconnected):
            self.run_with(['drop'] * 4)


class TelnetOutput(unittest.TestCase):

    def test_drops_iac_iac_pairs_from_shell_text(self):
        from unittest import mock
        import socket as so
        t = fdb.Telnet.__new__(fdb.Telnet)
        chunks = [b'rebootfix: already f\xff\xffixed\r\n> ']
        t.s = mock.Mock()
        t.s.recv.side_effect = lambda n: chunks.pop(0) if chunks else (_ for _ in ()).throw(so.timeout())
        self.assertEqual(t._pump(0.3), 'rebootfix: already fixed\n> ')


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
