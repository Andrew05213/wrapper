"""Boot the ARM64 guest through wrapper-lite-qemu and check its offline /status.

On POSIX hosts the launcher finds a small PATH shim through the normal QEMU
lookup. The shim validates the ARM64 guest arguments, restricts the slirp
network to loopback forwarding and then runs the real qemu-system-aarch64.
On Windows the installed or bundled QEMU is used directly.
"""

import argparse
import contextlib
import http.client
import json
import os
from pathlib import Path
import signal
import socket
import subprocess
import sys
import tempfile
import time


SHIM = r'''#!/usr/bin/env python3
import os
import sys

args = sys.argv[1:]
layout = os.environ["WRAPPER_TEST_LAYOUT"]
if args.count("-accel") != 1 or args[args.index("-accel") + 1] != os.environ["WRAPPER_TEST_ACCEL"]:
    sys.exit("unexpected accelerator configuration")
if args.count("-machine") != 1 or args[args.index("-machine") + 1] != "virt":
    sys.exit("expected the ARM64 virt machine")
if "-nic" in args or args.count("-netdev") != 1:
    sys.exit("expected exactly one user network backend")
net = args[args.index("-netdev") + 1]
expected_net = ("user,id=lite-net,hostfwd=tcp:127.0.0.1:"
                + os.environ["WRAPPER_TEST_PORT"] + "-:12340")
if net != expected_net:
    sys.exit("unexpected ARM64 user network configuration")
args[args.index("-netdev") + 1] += ",restrict=on"
devices = [args[i + 1] for i, arg in enumerate(args) if arg == "-device"]
if "virtio-net-device,netdev=lite-net" not in devices:
    sys.exit("expected the ARM64 virtio-net MMIO device")
if layout == "split":
    if not any(d.startswith("virtio-blk-device,drive=lite_system,serial=lite-system") for d in devices):
        sys.exit("expected the ARM64 read-only system disk")
    if not any("/split/system.qcow2," in d and "readonly=on" in d for d in args):
        sys.exit("expected the read-only system image")
qemu = os.environ["WRAPPER_TEST_QEMU"]
os.execv(qemu, [qemu, *args])
'''


def stop(process):
    if os.name == "nt":
        with contextlib.suppress(OSError):
            subprocess.run(["taskkill", "/F", "/T", "/PID", str(process.pid)],
                           stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    else:
        with contextlib.suppress(ProcessLookupError):
            os.killpg(process.pid, signal.SIGTERM)
    try:
        process.wait(timeout=10)
    except subprocess.TimeoutExpired:
        if os.name != "nt":
            with contextlib.suppress(ProcessLookupError):
                os.killpg(process.pid, signal.SIGKILL)
        process.kill()
        process.wait(timeout=5)


def check_status(process, port, timeout, offline_status, log_path):
    until = time.monotonic() + timeout
    while time.monotonic() < until:
        if process.poll() is not None:
            raise RuntimeError(f"launcher exited with status {process.returncode}")
        with contextlib.closing(http.client.HTTPConnection("127.0.0.1", port, timeout=2)) as connection:
            try:
                connection.request("GET", "/status")
                response = connection.getresponse()
                payload = response.read()
            except (OSError, http.client.HTTPException):
                time.sleep(1)
                continue
        status = json.loads(payload)
        if response.status != 200 or status.get("code") != 0 or status.get("data", {}).get("regions") != []:
            raise RuntimeError("unexpected /status response from the empty guest")
        if offline_status:
            with contextlib.closing(http.client.HTTPConnection("127.0.0.1", port, timeout=2)) as connection:
                connection.request("GET", "/m3u8?adamId=1")
                if connection.getresponse().status != 404:
                    raise RuntimeError("offline status mode exposed a media route")
        return
    raise RuntimeError("the guest did not answer /status before the timeout")


def smoke(package, qemu, timeout, layout, offline_status=True):
    package = Path(package).resolve(strict=True)
    passed_qemu = qemu is not None
    launcher = package / ("wrapper-lite-qemu.exe" if os.name == "nt" else "wrapper-lite-qemu")
    guest = package / "qemu-arm64"
    if not launcher.is_file():
        raise RuntimeError("missing wrapper-lite-qemu launcher")
    if qemu is None:
        qemu = guest / "bin" / ("qemu-system-aarch64.exe" if os.name == "nt" else "qemu-system-aarch64")
        if not qemu.is_file():
            raise RuntimeError("bundle has no QEMU; pass --qemu or install qemu-system-aarch64")
    qemu = Path(qemu).resolve(strict=True)
    subprocess.run([str(qemu), "--version"], check=True, timeout=30, stdout=subprocess.DEVNULL)
    required = ["vmlinuz-lite-qemu", "lite-initramfs.cpio.gz", "data.img"]
    if layout == "split":
        required += ["split/initramfs.cpio.gz", "split/system.qcow2"]
    for name in required:
        if not (guest / name).is_file():
            raise RuntimeError(f"missing ARM64 guest asset: {name}")
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as listener:
        listener.bind(("127.0.0.1", 0))
        port = listener.getsockname()[1]
    with tempfile.TemporaryDirectory(prefix="wrapper-arm64-smoke-") as temporary:
        environment = os.environ.copy()
        for key in ("QEMU_BIN", "LITE_QEMU_ACCEL", "LITE_QEMU_TB_SIZE", "LITE_DNS",
                    "LITE_CA_BUNDLE", "LITE_QEMU_LAYOUT"):
            environment.pop(key, None)
        if os.name != "nt":
            shim = Path(temporary) / "qemu-system-aarch64"
            shim.write_text(SHIM, encoding="utf-8")
            shim.chmod(0o700)
            environment["PATH"] = f"{temporary}{os.pathsep}{environment['PATH']}"
            environment["WRAPPER_TEST_QEMU"] = str(qemu)
            environment["WRAPPER_TEST_PORT"] = str(port)
            environment["WRAPPER_TEST_LAYOUT"] = layout
            environment["WRAPPER_TEST_ACCEL"] = "tcg,tb-size=64"
        elif passed_qemu:
            environment["QEMU_BIN"] = str(qemu)
        args = [str(launcher), "--accel", "tcg", "--layout", layout,
                "--host", "127.0.0.1", "--host-port", str(port),
                "--guest-port", "12340", "--guest-host", "0.0.0.0", "--dns", "127.0.0.1"]
        if offline_status:
            args.append("--offline-status")
        if os.name != "nt":
            args += ["--guest-arch", "aarch64"]
        log_path = Path(temporary) / "guest.log"
        with log_path.open("w", encoding="utf-8") as log:
            process = subprocess.Popen(args, env=environment, stdout=log, stderr=subprocess.STDOUT,
                                       start_new_session=(os.name != "nt"))
            try:
                check_status(process, port, timeout, offline_status, log_path)
            except Exception:
                print(log_path.read_text(encoding="utf-8", errors="replace")[-8192:], flush=True)
                raise
            finally:
                stop(process)
        output = log_path.read_text(encoding="utf-8", errors="replace")
        if "wrapper-lite listening on" not in output or "[init]" not in output:
            raise RuntimeError("the ARM64 guest did not start Lite")
        if layout == "split" and "split mounts ready" not in output:
            raise RuntimeError("the split guest did not report mounted volumes")
        if layout == "legacy" and "split mounts ready" in output:
            raise RuntimeError("the legacy guest unexpectedly used the split layout")
    print(f"The ARM64 guest ({layout}) booted with tcg and answered /status.")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("package", type=Path)
    parser.add_argument("--qemu", type=Path)
    parser.add_argument("--timeout", type=int, default=300)
    parser.add_argument("--layout", choices=["legacy", "split"], default="split")
    args = parser.parse_args()
    smoke(args.package, args.qemu, args.timeout, args.layout)
