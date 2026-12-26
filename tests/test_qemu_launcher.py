"""Host launcher regression tests. Run: python3 -m unittest discover -s tests."""
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


@unittest.skipIf(os.name == 'nt', 'fake QEMU executable uses a POSIX shebang')
class LauncherTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temp = tempfile.TemporaryDirectory(prefix='launcher, assets-')
        cls.addClassCleanup(cls.temp.cleanup)
        cls.work = Path(cls.temp.name)
        cls.binary = cls.work / 'wrapper-lite-qemu'
        subprocess.run([os.environ.get('CXX', 'c++'), '-std=c++11', '-O2',
                        str(Path(__file__).resolve().parents[1] / 'wrapper-lite-qemu.cpp'),
                        '-o', str(cls.binary)], check=True)
        (cls.work / 'qemu').mkdir()
        cls.fake = cls.work / 'fake-qemu'
        cls.fake.write_text('''#!/usr/bin/env python3
import json, os, sys
from pathlib import Path
if os.environ.get('CAPTURE_GUEST_ARGS'):
    argument = sys.argv[sys.argv.index('-fw_cfg') + 1]
    path = argument.split(',file=', 1)[1].replace(',,', ',')
    assert Path(path).stat().st_mode & 0o077 == 0
    Path(os.environ['CAPTURE_GUEST_ARGS']).write_text(Path(path).read_text())
print(json.dumps(sys.argv[1:]))
sys.exit(int(os.environ.get('FAKE_QEMU_EXIT', '0')))
''')
        cls.fake.chmod(0o755)

    def setUp(self):
        self.assets = self.work / 'qemu'
        split = self.assets / 'split'
        split.mkdir()
        self.addCleanup(shutil.rmtree, split)
        self.initrd = split / 'initramfs.cpio.gz'
        self.system = split / 'system.qcow2'
        self.option_dir = str(self.assets).replace(',', ',,')
        self.arm_assets = self.work / 'qemu-arm64'
        self.arm_assets.mkdir()
        self.arm_split = self.arm_assets / 'split'
        self.arm_split.mkdir()
        self.addCleanup(shutil.rmtree, self.arm_assets)
        self.arm_initrd = self.arm_split / 'initramfs.cpio.gz'
        self.arm_system = self.arm_split / 'system.qcow2'
        self.option_arm64_dir = str(self.arm_assets).replace(',', ',,')

    def run_launcher(self, *args, **env):
        child_env = os.environ.copy()
        for key in ('LITE_QEMU_TB_SIZE', 'LITE_QEMU_ACCEL', 'LITE_QEMU_LAYOUT', 'QEMU_BIN',
                    'LITE_DNS', 'LITE_CA_BUNDLE', 'CAPTURE_GUEST_ARGS', 'FAKE_QEMU_EXIT'):
            child_env.pop(key, None)
        child_env.update(env)
        return subprocess.run([str(self.binary), '--qemu-bin', str(self.fake), *args],
                              env=child_env, text=True, capture_output=True)

    def qemu_args(self, *args, **env):
        result = self.run_launcher(*args, **env)
        self.assertEqual(result.returncode, 0, result.stderr)
        return json.loads(result.stdout)

    def assert_legacy(self, args):
        self.assertEqual(args[args.index('-initrd') + 1], str(self.assets / 'lite-initramfs.cpio.gz'))
        self.assertTrue(args[args.index('-nic') + 1].startswith('user,model=e1000,hostfwd=tcp:'))
        self.assertEqual(args.count('-drive'), 1)
        self.assertIn(f'file={self.option_dir}/data.img,format=raw,if=virtio', args)
        self.assertTrue(args[args.index('-fw_cfg') + 1].startswith(
            f'name=lite_args,file={self.option_dir}/.lite-qemu-args.'))
        self.assertIn('lite_args_b64=', args[args.index('-append') + 1])

    def assert_arm64_legacy(self, args):
        self.assertEqual(args[args.index('-initrd') + 1],
                         str(self.arm_assets / 'lite-initramfs.cpio.gz'))
        self.assertEqual(args[args.index('-machine') + 1], 'virt')
        self.assertNotIn('-nic', args)
        self.assertIn('user,id=lite-net,hostfwd=tcp:', args[args.index('-netdev') + 1])
        self.assertIn('virtio-net-device,netdev=lite-net', args[args.index('-device') + 1])
        self.assertEqual([args[i+1] for i, arg in enumerate(args) if arg == '-drive'], [
            f'file={self.option_arm64_dir}/data.img,format=raw,if=none,id=lite_data'])
        self.assertEqual([args[i+1] for i, arg in enumerate(args) if arg == '-device'], [
            'virtio-net-device,netdev=lite-net',
            'virtio-blk-device,drive=lite_data'])
        self.assertTrue(args[args.index('-fw_cfg') + 1].startswith(
            f'name=lite_args,file={self.option_arm64_dir}/.lite-qemu-args.'))
        self.assertIn('lite_args_b64=', args[args.index('-append') + 1])
        self.assertIn('console=ttyAMA0', args[args.index('-append') + 1])

    def test_split_layout_and_guest_transport(self):
        self.initrd.write_bytes(b'archive')
        self.system.write_bytes(b'volume')
        capture = self.work / 'guest-args'
        result = self.run_launcher('--accel', 'tcg', '--host', '127.0.0.1',
                                   '--host-port', '61234', '--guest-port', '4321',
                                   '--login', 'SENTINEL:secret', CAPTURE_GUEST_ARGS=str(capture))
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn('layout=split', result.stderr)
        self.assertNotIn('SENTINEL', result.stdout + result.stderr)
        args = json.loads(result.stdout)
        self.assertEqual(args[args.index('-initrd') + 1], str(self.initrd))
        self.assertIn('user,model=virtio-net-pci,hostfwd=tcp:127.0.0.1:61234-:4321', args)
        self.assertEqual([args[i+1] for i, arg in enumerate(args) if arg == '-drive'], [
            f'file={self.option_dir}/data.img,format=raw,if=none,id=lite_data',
            f'file={self.option_dir}/split/system.qcow2,format=qcow2,if=none,id=lite_system,readonly=on'])
        self.assertEqual([args[i+1] for i, arg in enumerate(args) if arg == '-device'], [
            'virtio-blk-pci,drive=lite_data,serial=lite-data',
            'virtio-blk-pci,drive=lite_system,serial=lite-system'])
        self.assertNotIn('lite_args_b64=', args[args.index('-append') + 1])
        self.assertTrue(args[args.index('-fw_cfg') + 1].startswith(
            f'name=opt/lite_args,file={self.option_dir}/.lite-qemu-args.'))
        self.assertIn('SENTINEL:secret', capture.read_text().splitlines())
        self.assertFalse(list(self.assets.glob('.lite-qemu-args*')))

    def test_legacy_and_incomplete_assets(self):
        def check_incomplete():
            self.assert_legacy(self.qemu_args('--accel', 'tcg'))
            result = self.run_launcher('--layout', 'split')
            self.assertNotEqual(result.returncode, 0)
            self.assertEqual(result.stdout, '')
            self.assertIn('split requires', result.stderr)
        check_incomplete()
        self.initrd.write_bytes(b'archive')
        check_incomplete()
        self.system.touch()
        check_incomplete()
        self.system.unlink()
        self.system.mkdir()
        check_incomplete()
        self.system.rmdir()
        self.system.write_bytes(b'volume')
        self.initrd.unlink()
        check_incomplete()

    def test_layout_precedence_and_no_replay(self):
        self.initrd.write_bytes(b'archive')
        self.system.write_bytes(b'volume')
        self.assert_legacy(self.qemu_args(LITE_QEMU_LAYOUT='legacy'))
        self.assert_legacy(self.qemu_args('--layout', 'legacy', LITE_QEMU_LAYOUT='split'))
        for mode in ('split', 'auto'):
            capture = self.work / 'guest-args'
            result = self.run_launcher('--layout', mode, '--accel', 'tcg', LITE_QEMU_LAYOUT='legacy',
                                       CAPTURE_GUEST_ARGS=str(capture), FAKE_QEMU_EXIT='7')
            self.assertEqual(result.returncode, 7)
            self.assertIn(str(self.initrd), json.loads(result.stdout))  # exactly one invocation
            self.assertNotIn('--layout', capture.read_text().splitlines())
            self.assertFalse(list(self.assets.glob('.lite-qemu-args*')))

    def test_bad_layout_fails_before_launch(self):
        for args in (('--layout',), ('--layout', 'SENTINEL')):
            result = self.run_launcher(*args)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn('--layout', result.stderr)
            self.assertNotIn('SENTINEL', result.stderr)
            self.assertEqual(result.stdout, '')

    def test_default_tcg_cache_is_bounded(self):
        args = self.qemu_args('--accel', 'tcg')
        self.assertEqual(args[args.index('-accel') + 1], 'tcg,tb-size=64')
        self.assertEqual(args[args.index('-m') + 1], os.environ.get('MEMORY', '512'))

    def test_environment_and_cli_precedence(self):
        args = self.qemu_args('--accel', 'tcg', LITE_QEMU_TB_SIZE='128')
        self.assertIn('tcg,tb-size=128', args)
        args = self.qemu_args('--accel', 'tcg', '--tb-size', '32', LITE_QEMU_TB_SIZE='128')
        self.assertIn('tcg,tb-size=32', args)
        self.assertFalse(list(self.assets.glob('.lite-qemu-args*')))

    def test_hardware_accelerators_keep_their_arguments(self):
        for accel, expected in [('kvm', 'kvm'), ('hvf', 'hvf'),
                                ('whpx', 'whpx,kernel-irqchip=off')]:
            with self.subTest(accel=accel):
                args = self.qemu_args('--accel', accel, '--tb-size', '32')
                self.assertEqual(args[args.index('-accel') + 1], expected)
                self.assertNotIn('tcg,tb-size=32', args)

    def test_invalid_sizes_are_rejected_before_starting_qemu(self):
        for size in ('0', '-1', '4097', '1,thread=single', 'abc'):
            with self.subTest(size=size):
                result = self.run_launcher('--tb-size', size)
                self.assertNotEqual(result.returncode, 0)
                self.assertIn('1..4096', result.stderr)
                self.assertEqual(result.stdout, '')

    def test_missing_option_value(self):
        result = self.run_launcher('--tb-size')
        self.assertNotEqual(result.returncode, 0)
        self.assertIn('requires a value', result.stderr)

    def test_network_environment_reaches_guest_and_cli_wins(self):
        capture = self.work / 'guest-args'
        for cli in (False, True):
            with self.subTest(cli=cli):
                flags = ['--dns', '9.9.9.9', '--ca-bundle', '/data/custom.pem'] if cli else []
                self.qemu_args('--accel', 'tcg', *flags,
                               LITE_DNS='1.1.1.1', LITE_CA_BUNDLE='/data/environment.pem',
                               CAPTURE_GUEST_ARGS=str(capture))
                args = capture.read_text().splitlines()
                self.assertEqual(args.count('--dns'), 1)
                self.assertEqual(args.count('--ca-bundle'), 1)
                self.assertEqual(args[args.index('--dns') + 1], '9.9.9.9' if cli else '1.1.1.1')
                self.assertEqual(args[args.index('--ca-bundle') + 1],
                                 '/data/custom.pem' if cli else '/data/environment.pem')

    def test_arm64_legacy_defaults_and_guest_transport(self):
        capture = self.work / 'guest-args'
        result = self.run_launcher('--guest-arch', 'aarch64', '--accel', 'tcg',
                                   '--host-port', '61234', '--guest-port', '4321',
                                   '--login', 'SENTINEL:secret', CAPTURE_GUEST_ARGS=str(capture))
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn('aarch64 guest, layout=legacy', result.stderr)
        self.assertNotIn('SENTINEL', result.stdout + result.stderr)
        args = json.loads(result.stdout)
        self.assert_arm64_legacy(args)
        self.assertEqual(args[args.index('-accel') + 1], 'tcg,tb-size=64')
        self.assertEqual(args[args.index('-cpu') + 1], 'max')
        self.assertIn('user,id=lite-net,hostfwd=tcp:127.0.0.1:61234-:4321',
                      args[args.index('-netdev') + 1])
        self.assertIn('SENTINEL:secret', capture.read_text().splitlines())
        self.assertFalse(list(self.arm_assets.glob('.lite-qemu-args*')))

    def test_arm64_split_layout_keeps_work_guest_transport(self):
        self.arm_initrd.write_bytes(b'archive')
        self.arm_system.write_bytes(b'volume')
        capture = self.work / 'guest-args'
        result = self.run_launcher('--guest-arch', 'arm64', '--accel', 'tcg',
                                   CAPTURE_GUEST_ARGS=str(capture))
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn('aarch64 guest, layout=split', result.stderr)
        args = json.loads(result.stdout)
        self.assertEqual(args[args.index('-initrd') + 1], str(self.arm_initrd))
        self.assertNotIn('-nic', args)
        self.assertIn('user,id=lite-net,hostfwd=tcp:', args[args.index('-netdev') + 1])
        self.assertEqual([args[i+1] for i, arg in enumerate(args) if arg == '-drive'], [
            f'file={self.option_arm64_dir}/data.img,format=raw,if=none,id=lite_data',
            f'file={self.option_arm64_dir}/split/system.qcow2,format=qcow2,if=none,id=lite_system,readonly=on'])
        self.assertEqual([args[i+1] for i, arg in enumerate(args) if arg == '-device'], [
            'virtio-net-device,netdev=lite-net',
            'virtio-blk-device,drive=lite_data,serial=lite-data',
            'virtio-blk-device,drive=lite_system,serial=lite-system'])
        self.assertNotIn('lite_args_b64=', args[args.index('-append') + 1])
        self.assertTrue(args[args.index('-fw_cfg') + 1].startswith(
            f'name=opt/lite_args,file={self.option_arm64_dir}/.lite-qemu-args.'))
        self.assertIn('--base-dir', capture.read_text().splitlines())
        self.assertFalse(list(self.arm_assets.glob('.lite-qemu-args*')))

    def test_arm64_explicit_accelerators_and_cpu(self):
        for accel, expected in [('whpx', 'whpx'), ('hvf', 'hvf'), ('kvm', 'kvm')]:
            with self.subTest(accel=accel):
                args = self.qemu_args('--guest-arch', 'aarch64', '--accel', accel)
                self.assertEqual(args[args.index('-accel') + 1], expected)
                self.assertEqual(args[args.index('-cpu') + 1], 'host')
                self.assertNotIn('tcg,tb-size=64', args)

    def test_arm64_rejects_unknown_accelerator_before_launch(self):
        result = self.run_launcher('--guest-arch', 'aarch64', '--accel', 'SENTINEL')
        self.assertNotEqual(result.returncode, 0)
        self.assertEqual(result.stdout, '')
        self.assertIn('ARM64 guest supports', result.stderr)
        self.assertNotIn('SENTINEL', result.stderr)

    def test_bad_guest_arch_fails_before_launch(self):
        for args in (('--guest-arch',), ('--guest-arch', 'SENTINEL')):
            result = self.run_launcher(*args)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn('--guest-arch', result.stderr)
            self.assertNotIn('SENTINEL', result.stderr)
            self.assertEqual(result.stdout, '')

    def test_non_arm_windows_host_keeps_x86_64_guest_default(self):
        args = self.qemu_args('--accel', 'tcg')
        self.assertNotIn('-machine', args)
        self.assertIn('console=ttyS0', args[args.index('-append') + 1])

    def test_arm64_split_requires_both_assets(self):
        result = self.run_launcher('--guest-arch', 'aarch64', '--layout', 'split')
        self.assertNotEqual(result.returncode, 0)
        self.assertEqual(result.stdout, '')
        self.assertIn('split requires', result.stderr)
        self.arm_initrd.write_bytes(b'archive')
        result = self.run_launcher('--guest-arch', 'aarch64', '--layout', 'split')
        self.assertNotEqual(result.returncode, 0)
        self.assertEqual(result.stdout, '')
        self.arm_system.write_bytes(b'volume')
        args = self.qemu_args('--guest-arch', 'aarch64', '--layout', 'split', '--accel', 'tcg')
        self.assertEqual(args[args.index('-initrd') + 1], str(self.arm_initrd))


if __name__ == '__main__':
    unittest.main()
