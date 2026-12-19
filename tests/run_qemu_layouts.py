#!/usr/bin/env python3
"""Boot the built Linux launcher with isolated guest networking and disposable data."""
import argparse
import hashlib
import http.client
import json
import os
from pathlib import Path
import shutil
import signal
import socket
import subprocess
import sys
import tempfile
import time


def require(condition, reason):
    if not condition:
        raise SystemExit(reason)


def qemu_proxy():
    """Called via --qemu-bin. Verify the launcher's devices before allowing QEMU to run."""
    args = sys.argv[1:]
    case = os.environ['TEST_LAYOUT']
    split = case != 'legacy'
    model = 'virtio-net-pci' if split else 'e1000'
    forward = 'hostfwd=tcp:127.0.0.1:' + os.environ['TEST_PORT'] + '-:12340'
    require(args.count('-nic') == 1 and '-net' not in args and '-netdev' not in args,
            'Unexpected network configuration')
    nic = args.index('-nic') + 1
    require(args[nic] == f'user,model={model},{forward}', 'Unexpected NIC or port')
    # No external guest connections, including during SDK initialization.
    args[nic] = f'user,restrict=on,model={model},{forward}'
    drives = [args[i + 1] for i, arg in enumerate(args) if arg == '-drive']
    require(len(drives) == (2 if split else 1) and
            any('/data.img,' in d and 'format=raw' in d and 'readonly' not in d for d in drives),
            'Expected a writable raw data drive')
    if split:
        require(any('/split/system.qcow2,' in d and 'format=qcow2' in d and
                    'readonly=on' in d for d in drives), 'Expected a read-only QCOW2 drive')
        if case == 'reversed':
            # Put both devices after their backends and enumerate the system disk first.
            devices = [args[i + 1] for i, arg in enumerate(args) if arg == '-device']
            require(len(devices) == 2, 'Expected two VirtIO block devices')
            for device in devices:
                pos = args.index(device)
                del args[pos - 1:pos + 1]
            for device in sorted(devices, key=lambda d: 'serial=lite-system' not in d):
                args.extend(['-device', device])
    if os.environ.get('TEST_FIRMWARE'):
        args.extend(['-L', os.environ['TEST_FIRMWARE']])
    Path('qemu.pid').write_text(str(os.getpid()))
    qemu = os.environ['TEST_QEMU']
    os.execvp(qemu, [qemu, *args])


def ready(port):
    client = http.client.HTTPConnection('127.0.0.1', port, timeout=2)
    try:
        client.request('GET', '/status')
        response = client.getresponse()
        expected = {'code': 0, 'msg': 'SUCCESS', 'data': {'regions': ['us']}}
        return response.status == 200 and json.loads(response.read(1024)) == expected
    except (OSError, ValueError, http.client.HTTPException):
        return False
    finally:
        client.close()


def stop_guest(proc, pid_file):
    # Let the launcher reap its child and remove the transient argument file.
    if proc.poll() is None:
        try:
            if pid_file.exists():
                pid = int(pid_file.read_text())
                if os.getpgid(pid) == proc.pid:
                    os.kill(pid, signal.SIGTERM)
            proc.wait(timeout=5)
        except (ProcessLookupError, subprocess.TimeoutExpired, ValueError):
            if proc.poll() is None:
                os.killpg(proc.pid, signal.SIGKILL)
            proc.wait()


def check_output(case, output, elapsed, timed_out):
    # Report only known categories. Never echo raw guest or QEMU diagnostics.
    def check(ok, reason):
        require(ok, f'case={case} failure={reason}')

    check(b'SECRET' not in output, 'private_output')
    check(b'web_token_fetch_ms=' not in output and b'devtoken:' not in output, 'web_fetch')
    check(b'Kernel panic' not in output and b'Initramfs unpacking failed' not in output, 'kernel')
    reasons = ('system', 'data', 'disk', 'network', 'arguments')
    failure = next((r for r in reasons if f'[init] boot failed: {r}'.encode() in output), None)
    if failure:
        check(case == 'broken_' + failure, failure)
        check(b'debug hooks installed' not in output and b'wrapper-lite listening on' not in output,
              'unexpected_service')
        check(not timed_out, 'shutdown_timeout')
        print(f'layout=split invalid_{failure}_rejected=1', flush=True)
        return
    check(b'[init]' in output, 'qemu')
    check(not case.startswith('broken_'), 'missing_disk_rejection')
    check(b'mount failed' not in output and b'boot failed' not in output, 'mount')
    check((b'[init] split mounts ready' in output) == (case != 'legacy'), 'layout')
    check(elapsed is not None, 'timeout' if timed_out else 'status')


def boot(work, options, case, index=0):
    data = work / 'qemu/data.img'
    data.unlink(missing_ok=True)
    if case == 'broken_data':
        with data.open('wb') as disk:
            disk.truncate(64 << 20)
    else:
        subprocess.run(['mke2fs', '-q', '-F', '-t', 'ext4', '-d', work / 'seed', data, '64M'],
                       check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    with socket.socket() as sock:
        sock.bind(('127.0.0.1', 0))
        port = sock.getsockname()[1]
    layout = case if case in ('auto', 'legacy') else 'split'
    command = [work / 'launcher', '--qemu-bin', work / 'offline-qemu', '--layout', layout,
               '--accel', 'tcg', '--smp', '2', '--memory', '512', '--tb-size', '64',
               '--host', '127.0.0.1', '--host-port', str(port), '--guest-port', '12340',
               '--guest-host', '0.0.0.0', '--debug', '--dns', '127.0.0.1']
    env = {k: v for k, v in os.environ.items() if not k.startswith('LITE_')}
    env.update(TEST_LAYOUT=case, TEST_PORT=str(port), TEST_QEMU=options.qemu,
               TEST_FIRMWARE=str(options.firmware_dir.resolve()) if options.firmware_dir else '')
    pid_file = work / 'qemu.pid'
    pid_file.unlink(missing_ok=True)
    log = work / 'guest.log'
    listening = b'wrapper-lite listening on'
    elapsed = None
    with log.open('wb') as stream:
        start = time.monotonic()
        proc = subprocess.Popen(command, cwd=work, env=env, stdin=subprocess.DEVNULL,
                                stdout=stream, stderr=subprocess.STDOUT, start_new_session=True)
        try:
            while proc.poll() is None and time.monotonic() - start < 90:
                if listening in log.read_bytes() and ready(port):
                    elapsed = round((time.monotonic() - start) * 1000)
                    status = Path('/proc', pid_file.read_text(), 'status').read_text()
                    rss = next(int(s.split()[1]) for s in status.splitlines() if s.startswith('VmRSS:'))
                    break
                time.sleep(0.02)
            timed_out = elapsed is None and proc.poll() is None
        finally:
            stop_guest(proc, pid_file)
    check_output(case, log.read_bytes(), elapsed, timed_out)
    if elapsed is not None:
        print(f'round={index} case={case} boot_ms={elapsed} qemu_rss_kib={rss}', flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--assets', type=Path, required=True)
    parser.add_argument('--launcher', type=Path, required=True)
    parser.add_argument('--qemu', default='qemu-system-x86_64')
    parser.add_argument('--firmware-dir', type=Path)
    parser.add_argument('--benchmark-rounds', type=int, default=1)
    options = parser.parse_args()
    require(options.benchmark_rounds > 0, 'Expected positive benchmark rounds')
    options.qemu = shutil.which(options.qemu)
    require(options.qemu, 'QEMU unavailable')
    options.qemu = str(Path(options.qemu).absolute())
    with tempfile.TemporaryDirectory(prefix='lite-layouts-') as directory:
        work = Path(directory).resolve()
        for source, target in ((options.launcher, 'launcher'), (__file__, 'offline-qemu')):
            shutil.copyfile(source, work / target)
            (work / target).chmod(0o700)
        # Only copy these build outputs. Never read an existing data.img or rootfs/data.
        (work / 'qemu/split').mkdir(parents=True)
        for name in ('vmlinuz-lite-qemu', 'lite-initramfs.cpio.gz',
                     'split/initramfs.cpio.gz', 'split/system.qcow2'):
            shutil.copyfile(options.assets / name, work / 'qemu' / name)
        system = work / 'qemu/split/system.qcow2'
        digest = hashlib.sha256(system.read_bytes()).digest()
        (work / 'seed').mkdir()
        (work / 'seed/token_cache.json').write_text(json.dumps({
            'music_token': 'SECRET_fixture', 'storefront_id': '143441-1,29'}))
        for index in range(1, options.benchmark_rounds + 1):
            for case in (('legacy', 'auto') if index % 2 else ('auto', 'legacy')):
                boot(work, options, case, index)
        boot(work, options, 'reversed')
        boot(work, options, 'broken_data')
        require(hashlib.sha256(system.read_bytes()).digest() == digest, 'System image mutated')
        print('system_image_unchanged=1')
        # Replace only our disposable copy with valid QCOW2 containing no filesystem.
        system.unlink()
        subprocess.run(['qemu-img', 'create', '-q', '-f', 'qcow2', system, '64M'], check=True,
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        boot(work, options, 'broken_system')


if __name__ == '__main__':
    if Path(sys.argv[0]).name == 'offline-qemu':
        qemu_proxy()
    else:
        main()
