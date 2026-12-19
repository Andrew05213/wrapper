"""Check the Linux initramfs wire format without booting a VM."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

SCRIPT = Path(__file__).resolve().parents[1] / 'qemu/compress-initramfs.sh'
PAYLOAD = b'070701' + bytes(range(256)) * 8192


class InitramfsCompression(unittest.TestCase):
    def compress(self, config, codec='auto'):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / 'config'
            if config is not None:
                path.write_text(''.join('CONFIG_RD_' + name + '=y\n' for name in config))
            return subprocess.run(['bash', SCRIPT, path], input=PAYLOAD, capture_output=True,
                                  env=dict(os.environ, INITRAMFS_COMPRESSOR=codec), timeout=15)

    def check_codec(self, config, codec, expected, magic):
        result = self.compress(config, codec)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertTrue(result.stdout.startswith(magic))
        restored = subprocess.run([expected, '-dc'], input=result.stdout,
                                  capture_output=True, check=True, timeout=15)
        self.assertEqual(restored.stdout, PAYLOAD)

    def test_selection_and_legacy_lz4(self):
        all_codecs = ['LZ4', 'ZSTD', 'GZIP']
        self.check_codec(all_codecs, 'auto', 'lz4', b'\x02\x21\x4c\x18')
        self.check_codec(['ZSTD', 'GZIP'], 'auto', 'zstd', b'\x28\xb5\x2f\xfd')
        self.check_codec(all_codecs, 'gzip', 'gzip', b'\x1f\x8b')
        self.check_codec(None, 'auto', 'gzip', b'\x1f\x8b')

    def test_reject_unsupported(self):
        for codec in ('lz4', 'zstd', 'unknown'):
            result = self.compress(['GZIP'], codec)
            self.assertNotEqual(result.returncode, 0)
            self.assertEqual(result.stdout, b'')
