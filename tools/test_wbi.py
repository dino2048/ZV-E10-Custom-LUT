"""Offline unit tests for tools/wbi.py (no camera or Sony binaries required)."""
import json
from pathlib import Path
import struct
import tempfile
import unittest
from unittest.mock import Mock, patch

import wbi


class WbiOfflineTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.folder = Path(self.temp.name)
        self.size_patch = patch.object(wbi, 'SIZE', 1024)
        self.size_patch.start()
        self.addCleanup(self.size_patch.stop)
        self.before = b'WBI1' + b'x' * 1020
        self.after = bytes(512) + self.before[512:]
        self.camera = Mock()
        self.tool = self.folder / 'sony.elf'
        self.tool.write_bytes(b'synthetic test tool')

        self.tool_patch = patch.object(wbi, 'validate_tool')
        self.tool_patch.start()
        self.addCleanup(self.tool_patch.stop)

        self.id_patch = patch.object(
            wbi,
            'identity',
            return_value={'device': wbi.DEVICE, 'dev': '252:5', 'start': 0x05800000, 'bytes': 1024, 'displayed_firmware': '2.02'},
        )
        self.id_mock = self.id_patch.start()
        self.addCleanup(self.id_patch.stop)

        self.boot_patch = patch.object(
            wbi,
            'boot_check',
            return_value={'warm_resume': True, 'warm_resume_markers': ['[0.016] WARMBOOT'], 'assessment': 'warm'},
        )
        self.boot_patch.start()
        self.addCleanup(self.boot_patch.stop)

        self.run_patch = patch.object(wbi, 'run', return_value='[UD_WBI_DROP] /dev/nflasha5 wbi_drop\n')
        self.run_mock = self.run_patch.start()
        self.addCleanup(self.run_patch.stop)

        self.upload_patch = patch.object(wbi, 'upload_verified')
        self.upload_mock = self.upload_patch.start()
        self.addCleanup(self.upload_patch.stop)

    def _prepare(self, reads=None, fw='2.02'):
        it = iter(reads or [self.before, self.before])

        def fake_read(camera, folder, name):
            data = next(it)
            (folder / name).write_bytes(data)
            return data

        with patch.object(wbi, 'read_partition', side_effect=fake_read):
            return wbi.dispatch(
                self.camera,
                {'action': 'wbi-prepare', 'model': 'ZV-E10', 'displayed_firmware': fw, 'sony_tool': str(self.tool)},
                self.folder,
                False,
            )

    def _drop(self, prepared, reads=None, allow_write=True, **overrides):
        req = {
            'action': 'wbi-drop',
            'prepared': prepared['token'],
            'sony_tool': str(self.tool),
            'confirm_emmc_write': prepared['confirmation'],
            'recovery_ready': True,
            **overrides,
        }
        it = iter(reads or [self.before, self.after])

        def fake_read(camera, folder, name):
            data = next(it)
            (folder / name).write_bytes(data)
            return data

        with patch.object(wbi, 'read_partition', side_effect=fake_read):
            return wbi.dispatch(self.camera, req, self.folder, allow_write)

    def test_status_read_only_valid_and_invalid(self):
        for data, expected in ((self.before, 'valid'), (self.after, 'already-invalid')):
            def fake_read(camera, folder, name, data=data):
                (folder / name).write_bytes(data)
                return data

            with patch.object(wbi, 'read_partition', side_effect=fake_read):
                report = wbi.dispatch(self.camera, {'action': 'wbi-status'}, self.folder, False)
            self.assertTrue(report['read_only'])
            self.assertFalse(report['write_attempted'])
            self.assertEqual(report['status'], expected)
            self.assertTrue(report['boot']['warm_resume'])
        self.upload_mock.assert_not_called()
        self.run_mock.assert_not_called()

    def test_prepare_and_drop_success_and_one_time_token(self):
        prepared = self._prepare()
        result = self._drop(prepared)
        self.assertTrue(result['write_attempted'])
        self.assertIn('only first 512', result['status'])
        self.upload_mock.assert_any_call(self.camera, unittest.mock.ANY, wbi.CONFIG)
        with self.assertRaises(FileExistsError):
            self._drop(prepared)
        execs = [c for c in self.run_mock.call_args_list if './ud_wbi_drop.elf' in c.args[1]]
        self.assertEqual(len(execs), 1)

    def test_double_backup_mismatch_aborts(self):
        with self.assertRaisesRegex(ValueError, 'differ'):
            self._prepare([self.before, self.before[:-1] + b'y'])
        self.upload_mock.assert_not_called()

    def test_already_invalid_blocks_drop(self):
        prepared = self._prepare([self.after, self.after])
        self.assertEqual(prepared['status'], 'already-invalid')
        with self.assertRaisesRegex(ValueError, 'already invalid'):
            self._drop(prepared)

    def test_drop_requires_write_flag_and_confirmation(self):
        prepared = self._prepare()
        with self.assertRaisesRegex(ValueError, 'owner-authorized-write'):
            self._drop(prepared, allow_write=False)
        with self.assertRaisesRegex(ValueError, 'confirmation|recovery'):
            self._drop(prepared, recovery_ready=False)
        with self.assertRaisesRegex(ValueError, 'confirmation|recovery'):
            self._drop(prepared, confirm_emmc_write='wrong')
        self.upload_mock.assert_not_called()

    def test_unexpected_post_write_diff_aborts(self):
        prepared = self._prepare()
        corrupted = bytes(512) + b'Z' + self.before[513:]
        with self.assertRaisesRegex(RuntimeError, 'outside expected first 512'):
            self._drop(prepared, reads=[self.before, corrupted])


class WbiHelperTests(unittest.TestCase):
    def test_upload_verified_checks_path_and_readback(self):
        cam = Mock()
        cam._sendAdjustControlPacket.return_value = bytes(4)
        reader = Mock(return_value=b'abc')
        wbi.upload_verified(cam, '/tmp/jiritsu/zve10-wbi-test/partinf.conf', b'abc', readback=reader)
        self.assertEqual(cam._sendAdjustControlPacket.call_count, 2)
        with self.assertRaisesRegex(ValueError, 'restricted'):
            wbi.upload_verified(cam, '/tmp/evil', b'abc', readback=reader)
        with self.assertRaisesRegex(RuntimeError, 'mismatch'):
            wbi.upload_verified(cam, '/tmp/jiritsu/zve10-wbi-test/partinf.conf', b'abc', readback=Mock(return_value=b'abd'))
        cam._sendAdjustControlPacket.return_value = struct.pack('<I', 1)
        with self.assertRaisesRegex(RuntimeError, 'failed'):
            wbi.upload_verified(cam, '/tmp/jiritsu/zve10-wbi-test/partinf.conf', b'abc', readback=reader)

    def test_validate_partition_and_tool(self):
        parts = ' 252        5      61440 nflasha5\n'
        geom = '252:5\n180224\n122880\n'
        node = 'brw-rw----    1 root     root      252,   5 Jan  1 00:00 /dev/nflasha5\n'
        info = wbi.validate_partition(parts, geom, node)
        self.assertEqual(info['dev'], '252:5')
        with self.assertRaises(ValueError):
            wbi.validate_partition(parts, '252:5\n180224\n99999\n', node)
        with self.assertRaises(ValueError):
            wbi.validate_tool(bytes(6200))


if __name__ == '__main__':
    unittest.main(verbosity=2)
