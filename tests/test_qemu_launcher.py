"""Host launcher regression tests. Run: python3 -m unittest discover -s tests."""
import json
import os
from pathlib import Path
import platform
import shutil
import subprocess
import sys
import tempfile
import unittest


@unittest.skipIf(os.name == 'nt', 'fake QEMU executable uses a POSIX shebang')
class LauncherTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.temp.cleanup)
        cls.work = Path(cls.temp.name)
        cls.binary = cls.work / 'wrapper-lite-qemu'
        subprocess.run([os.environ.get('CXX', 'c++'), '-std=c++11', '-O2',
                        str(Path(__file__).resolve().parents[1] / 'wrapper-lite-qemu.cpp'),
                        '-o', str(cls.binary)], check=True)
        (cls.work / 'qemu').mkdir()
        (cls.work / 'qemu-arm64').mkdir()
        for asset in ('vmlinuz-lite-qemu', 'lite-initramfs.cpio.gz', 'data.img'):
            (cls.work / 'qemu-arm64' / asset).touch()
        cls.fake = cls.work / 'fake-qemu'
        cls.fake.write_text('''#!/usr/bin/env python3
import json, os, sys
from pathlib import Path
if os.environ.get('CAPTURE_GUEST_ARGS'):
    argument = next(x for x in sys.argv if x.startswith('name=lite_args,file='))
    Path(os.environ['CAPTURE_GUEST_ARGS']).write_text(Path(argument.split('file=', 1)[1]).read_text())
print(json.dumps(sys.argv[1:]))
if os.environ.get('FAIL_HVF') and sys.argv[sys.argv.index('-accel') + 1] == 'hvf':
    sys.exit(69)
''')
        cls.fake.chmod(0o755)

    def run_launcher(self, *args, qemu_override=True, **env):
        child_env = os.environ.copy()
        for key in ('LITE_QEMU_TB_SIZE', 'LITE_QEMU_ACCEL', 'QEMU_BIN', 'LITE_DNS', 'LITE_CA_BUNDLE', 'FAIL_HVF'):
            child_env.pop(key, None)
        child_env.update(env)
        override = ['--qemu-bin', str(self.fake)] if qemu_override else []
        return subprocess.run([str(self.binary), *override, *args],
                              env=child_env, text=True, capture_output=True, timeout=10)

    def qemu_args(self, *args, **env):
        result = self.run_launcher(*args, **env)
        self.assertEqual(result.returncode, 0, result.stderr)
        return json.loads(result.stdout)

    def test_default_tcg_cache_is_bounded(self):
        args = self.qemu_args('--accel', 'tcg')
        self.assertEqual(args[args.index('-accel') + 1], 'tcg,tb-size=64')
        self.assertEqual(args[args.index('-m') + 1], os.environ.get('MEMORY', '512'))

    def test_environment_and_cli_precedence(self):
        args = self.qemu_args('--accel', 'tcg', LITE_QEMU_TB_SIZE='128')
        self.assertIn('tcg,tb-size=128', args)
        args = self.qemu_args('--accel', 'tcg', '--tb-size', '32', LITE_QEMU_TB_SIZE='128')
        self.assertIn('tcg,tb-size=32', args)
        guest_args = (self.work / 'qemu' / '.lite-qemu-args')
        self.assertFalse(guest_args.exists())  # removed after QEMU exits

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

    def test_explicit_qemu_overrides_environment(self):
        self.qemu_args('--accel', 'tcg', QEMU_BIN='/nonexistent/qemu-system-x86_64')

    def test_x86_64_default_keeps_legacy_devices_and_assets(self):
        args = self.qemu_args('--accel', 'tcg', '--host', '127.0.0.1', '--host-port', '34567',
                              '--guest-port', '23456')
        assets = self.work.resolve() / 'qemu'
        self.assertNotIn('-machine', args)
        self.assertEqual(args[args.index('-kernel') + 1], str(assets / 'vmlinuz-lite-qemu'))
        self.assertTrue(args[args.index('-append') + 1].startswith('console=ttyS0 '))
        self.assertIn('user,model=e1000,hostfwd=tcp:127.0.0.1:34567-:23456', args)
        self.assertIn(f'file={assets / "data.img"},format=raw,if=virtio', args)

    def test_arm64_virt_machine_keeps_separate_assets_and_guest_arguments(self):
        with tempfile.TemporaryDirectory(dir=self.work) as directory:
            capture = Path(directory) / 'guest-args'
            args = self.qemu_args('--guest-arch', 'aarch64', '--accel', 'tcg',
                                  '--host', '127.0.0.1', '--host-port', '34567', '--guest-port', '23456',
                                  '--dns', '127.0.0.1', CAPTURE_GUEST_ARGS=str(capture))
            self.assertEqual(args[args.index('-machine') + 1], 'virt')
            self.assertTrue(args[args.index('-append') + 1].startswith('console=ttyAMA0 '))
            self.assertEqual(args[args.index('-accel') + 1], 'tcg,tb-size=64')
            self.assertEqual(args[args.index('-cpu') + 1], 'max')
            self.assertEqual(args[args.index('-netdev') + 1],
                             'user,id=lite-net,hostfwd=tcp:127.0.0.1:34567-:23456')
            self.assertIn('virtio-net-device,netdev=lite-net', args)
            self.assertIn('virtio-blk-device,drive=lite-data', args)
            assets = self.work.resolve() / 'qemu-arm64'
            self.assertEqual(args[args.index('-kernel') + 1], str(assets / 'vmlinuz-lite-qemu'))
            self.assertEqual(args[args.index('-initrd') + 1], str(assets / 'lite-initramfs.cpio.gz'))
            self.assertIn(f'file={assets / "data.img"},format=raw,if=none,id=lite-data', args)
            self.assertEqual(capture.read_text().splitlines(),
                             ['--dns', '127.0.0.1', '--base-dir', '/data', '--host', '0.0.0.0',
                              '--port', '23456'])

    def test_arm64_finds_aarch64_system_qemu(self):
        with tempfile.TemporaryDirectory(dir=self.work) as directory:
            path = Path(directory)
            (path / 'qemu-system-x86_64').write_text('#!/bin/sh\nexit 42\n')
            (path / 'qemu-system-x86_64').chmod(0o755)
            (path / 'qemu-system-aarch64').symlink_to(self.fake)
            result = self.run_launcher('--guest-arch', 'arm64', '--accel', 'tcg',
                                       qemu_override=False, PATH=f"{path}{os.pathsep}{os.environ['PATH']}")
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertIn(f'qemu={path / "qemu-system-aarch64"}', result.stderr)
            self.assertNotIn('-L', json.loads(result.stdout))

    def test_arm64_accelerators_use_host_cpu(self):
        for accel in ('hvf', 'kvm'):
            with self.subTest(accel=accel):
                args = self.qemu_args('--guest-arch', 'arm64', '--accel', accel)
                self.assertEqual(args[args.index('-accel') + 1], accel)
                self.assertEqual(args[args.index('-cpu') + 1], 'host')

    def test_arm64_hvf_failure_reports_explicit_tcg_retry(self):
        result = self.run_launcher('--guest-arch', 'arm64', '--accel', 'hvf', FAIL_HVF='1')
        self.assertEqual(result.returncode, 69, result.stderr)
        self.assertIn('retry with --accel tcg', result.stderr)
        self.assertIn('hvf', json.loads(result.stdout))

    def test_invalid_arm64_configuration_is_rejected(self):
        for args, diagnostic in (
            (('--guest-arch',), 'requires a value'),
            (('--guest-arch', 'mips'), '--guest-arch must be'),
            (('--guest-arch', 'arm64', '--accel', 'whpx'), 'supports --accel hvf, kvm, or tcg'),
        ):
            with self.subTest(args=args):
                result = self.run_launcher(*args)
                self.assertEqual(result.returncode, 1)
                self.assertIn(diagnostic, result.stderr)
                self.assertEqual(result.stdout, '')

    def test_missing_arm64_assets_fail_before_starting_qemu(self):
        with tempfile.TemporaryDirectory(dir=self.work) as directory:
            launcher = Path(directory) / 'wrapper-lite-qemu'
            shutil.copy2(self.binary, launcher)
            result = subprocess.run([str(launcher), '--guest-arch', 'aarch64', '--accel', 'tcg',
                                     '--qemu-bin', str(self.fake)],
                                    text=True, capture_output=True, timeout=10)
            self.assertEqual(result.returncode, 1)
            self.assertIn('missing ARM64 guest asset', result.stderr)
            self.assertIn('qemu-arm64/vmlinuz-lite-qemu', result.stderr)
            self.assertEqual(result.stdout, '')

    @unittest.skipUnless(sys.platform == 'darwin' and platform.machine() == 'arm64',
                         'Apple Silicon default acceleration')
    def test_macos_arm64_guest_defaults_to_hvf(self):
        args = self.qemu_args('--guest-arch', 'aarch64')
        self.assertEqual(args[args.index('-accel') + 1], 'hvf')
        self.assertEqual(args[args.index('-cpu') + 1], 'host')
        result = self.run_launcher('--guest-arch', 'aarch64', FAIL_HVF='1')
        self.assertEqual(result.returncode, 69)
        self.assertIn('retry with --accel tcg', result.stderr)

    @unittest.skipUnless(sys.platform == 'darwin', 'macOS launcher lookup')
    def test_macos_prefers_system_qemu_and_resolves_launcher_symlink(self):
        with tempfile.TemporaryDirectory(dir=self.work) as directory:
            fixture = Path(directory)
            package = fixture / 'mac package'
            assets = package / 'qemu'
            (assets / 'bin').mkdir(parents=True)
            bundled = assets / 'bin' / 'qemu-system-x86_64'
            bundled.write_text('#!/bin/sh\nexit 42\n')
            bundled.chmod(0o755)
            launcher = package / 'wrapper-lite-qemu'
            shutil.copy2(self.binary, launcher)
            alias = fixture / 'launch'
            alias.symlink_to(launcher)

            unusable_path = fixture / 'unusable'
            unusable_path.mkdir()
            (unusable_path / bundled.name).touch()
            system_path = fixture / 'system'
            system_path.mkdir()
            system_qemu = system_path / bundled.name
            system_qemu.symlink_to(self.fake)
            env = os.environ.copy()
            for key in ('QEMU_BIN', 'LITE_QEMU_ACCEL', 'LITE_QEMU_TB_SIZE'):
                env.pop(key, None)
            env['PATH'] = os.pathsep.join([str(unusable_path), str(system_path), env['PATH']])
            result = subprocess.run([str(alias)], cwd=fixture, env=env,
                                    text=True, capture_output=True, timeout=10)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertIn(f'qemu={system_qemu}', result.stderr)
            args = json.loads(result.stdout)
            self.assertIn('tcg,tb-size=64', args)
            self.assertNotIn('-L', args)
            self.assertEqual(Path(args[args.index('-kernel') + 1]),
                             assets.resolve() / 'vmlinuz-lite-qemu')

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


if __name__ == '__main__':
    unittest.main()
