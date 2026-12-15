"""Host tests. No Wine installation or network required."""
from pathlib import Path
import hashlib
import os
import struct
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

import pe_run as pe


def fixture(bits):
    record = pe.RECORD.pack(72, 4096, 1, 8, 0, 1, 0, 8, 0, 0, 0, 0) + bytes(24)
    return pe.HEADER.pack(pe.MAGIC, pe.ABI, bits, 16384, 10, 20, 65536, 4096, 32768,
                          0, 160, 1, 0, 0, 0, 0, 0, 0, 4096) + record


class CacheTests(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name)

    def test_namespace(self):
        modes = [{}, {'WINE_DARWIN_NATIVE_4K':'1'}, {'WINE_DARWIN_NATIVE_4K':'0'}]
        self.assertEqual(len({pe.page_namespace(m) for m in modes}), 3)

    def test_records(self):
        for bits in (32, 64):
            data = fixture(bits)
            self.assertEqual(pe.validate(data, bits)['hits'], 0)
            self.assertRaises(ValueError, pe.validate, data, 96 - bits)
            for bad in (data[:-1], data + b'a', data[:8], bytes(len(data)), data[:88] + bytes(72),
                        data[:92] + struct.pack('<I', 32768) + data[96:]):
                self.assertRaises(ValueError, pe.validate, bad, bits)

    def test_authentication(self):
        key = pe.signing_key(self.root)
        for bits in (32, 64):
            generation = self.root / str(bits)
            dst = self.root / 'in'
            data = fixture(bits)
            self.assertRaises(FileNotFoundError, pe.stage_input, generation, key, bits, dst)
            pe.publish(generation, key, data)
            self.assertEqual(pe.stage_input(generation, key, bits, dst), hashlib.sha1(data).hexdigest())
            self.assertEqual(dst.read_bytes(), data)
            dst.unlink()
            self.assertRaises(ValueError, pe.stage_input, generation, bytes(32), bits, dst)
            dst.unlink()
            blob = generation.read_bytes()
            generation.write_bytes(blob[:-1] + bytes([blob[-1] ^ 1]))
            self.assertRaises(ValueError, pe.stage_input, generation, key, bits, dst)
            dst.unlink()
            generation.unlink()
            generation.symlink_to(self.root/'.auth')
            self.assertRaises(OSError, pe.stage_input, generation, key, bits, dst)

    def test_deadline(self):
        cmd = [sys.executable, '-c', 'import time; time.sleep(20)']
        self.assertRaises(ValueError, pe.launch, cmd, os.environ, None, 0)
        self.assertRaises(subprocess.TimeoutExpired, pe.launch, cmd, os.environ, None, 0.1)

    def test_publication_and_quarantine(self):
        root = self.root
        (root/'dosdevices').mkdir()
        (root/'dosdevices/z:').symlink_to('/')
        wine = root/'bin/wine'
        wine.parent.mkdir()
        wine.touch()
        for folder in ('lib/wine/aarch64-windows', 'drive_c/windows/system32'):
            (root/folder).mkdir(parents=True)
            (root/folder/'wowbox64.dll').write_bytes(b'test')
        exe = root/'stub.exe'
        exe.write_bytes(b'MZ' + bytes(58) + struct.pack('<I', 64) + b'PE\0\0\x4c\x01')
        store = root/'store'

        def trial(mode='1', **kwargs):
            env = dict(WINEPREFIX=str(root), BOX64_DYNACACHE=mode)
            return pe.run(wine, exe, [], store, env, **kwargs)

        def record(cmd, env, stdout, timeout):
            dest = Path(env['BOX64_PE_OUT'][2:].replace('\\', '/'))
            dest.write_bytes(fixture(32))

        with patch.object(pe, 'launch', record):
            self.assertRaises(ValueError, trial, verify=lambda: int('failed'))
            self.assertFalse(list(store.glob('*.bpc')))
            first = trial()
        generation = store/first['cache']
        saved = generation.read_bytes()
        with patch.object(pe, 'launch', side_effect=subprocess.TimeoutExpired('stub', 1)):
            self.assertRaises(subprocess.TimeoutExpired, trial, '2')
            self.assertEqual(generation.read_bytes(), saved)
            self.assertRaises(subprocess.TimeoutExpired, trial)
            self.assertFalse(generation.exists())
            self.assertEqual(generation.with_suffix('.timeout').read_bytes(), saved)
        with patch.object(pe, 'launch', record):
            self.assertEqual(trial()['input'], 'absent')
        self.assertFalse([p for p in store.iterdir() if p.is_dir()])


if __name__ == '__main__':
    unittest.main()
