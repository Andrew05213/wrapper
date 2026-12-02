"""Boot an extracted package through the system QEMU lookup on a private NIC."""

import argparse
import contextlib
import http.client
import json
import os
from pathlib import Path
import signal
import socket
import subprocess
import tempfile
import time


# The launcher must select this PATH entry. Its actual system QEMU child gets
# only the loopback forwarding rule and no outbound traffic via SLIRP.
SHIM = """#!/usr/bin/env python3
import os
import sys

arguments = sys.argv[1:]
network = os.environ["WRAPPER_TEST_NET_OPTION"]
if sum(arguments.count(flag) for flag in ("-nic", "-net", "-netdev")) != 1 or "-L" in arguments:
    sys.exit("expected one user NIC and system firmware")
if arguments.count("-accel") != 1 or arguments[arguments.index("-accel") + 1] != os.environ["WRAPPER_TEST_ACCEL"]:
    sys.exit("unexpected accelerator configuration")
index = arguments.index(network) + 1
if arguments[index] != os.environ["WRAPPER_TEST_NIC"]:
    sys.exit("expected one loopback TCP forwarding rule")
arguments[index] += ",restrict=on"
qemu = os.environ["WRAPPER_TEST_QEMU"]
os.execv(qemu, [qemu, *arguments])
"""


def stop(process):
    with contextlib.suppress(ProcessLookupError):
        os.killpg(process.pid, signal.SIGTERM)
    try:
        process.wait(timeout=10)
    except subprocess.TimeoutExpired:
        pass
    finally:
        # The launcher can exit before its QEMU child. Stop the rest of the
        # group before deleting the scratch package and its guest disk.
        with contextlib.suppress(ProcessLookupError):
            os.killpg(process.pid, signal.SIGKILL)
        process.wait(timeout=5)


def check_status(process, port, timeout, offline_status):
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


def smoke(package, qemu, timeout, arch, accel):
    launcher = package / "wrapper-lite-qemu"
    arm64 = arch == "aarch64"
    guest = package / ("qemu-arm64" if arm64 else "qemu")
    if {path.name for path in guest.iterdir()} != {
        "vmlinuz-lite-qemu", "lite-initramfs.cpio.gz", "data.img"
    }:
        raise RuntimeError("expected only guest assets in qemu/")
    if not os.access(launcher, os.X_OK):
        raise RuntimeError("the package lost the launcher's execute permission")
    subprocess.run([str(qemu), "--version"], check=True, timeout=15)
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as listener:
        listener.bind(("127.0.0.1", 0))
        port = listener.getsockname()[1]
    with tempfile.TemporaryDirectory(prefix="wrapper-qemu-smoke-") as temporary:
        shim = Path(temporary) / f"qemu-system-{arch}"
        shim.write_text(SHIM, encoding="utf-8")
        shim.chmod(0o700)
        environment = os.environ.copy()
        for key in ("QEMU_BIN", "LITE_QEMU_ACCEL", "LITE_QEMU_TB_SIZE", "LITE_DNS", "LITE_CA_BUNDLE"):
            environment.pop(key, None)
        environment["PATH"] = f"{temporary}{os.pathsep}{environment['PATH']}"
        environment["WRAPPER_TEST_QEMU"] = str(qemu)
        environment["WRAPPER_TEST_NET_OPTION"] = "-netdev" if arm64 else "-nic"
        nic = "id=lite-net" if arm64 else "model=e1000"
        environment["WRAPPER_TEST_NIC"] = f"user,{nic},hostfwd=tcp:127.0.0.1:{port}-:12340"
        environment["WRAPPER_TEST_ACCEL"] = "tcg,tb-size=64" if accel == "tcg" else accel
        args = [str(launcher), "--host", "127.0.0.1", "--host-port", str(port),
                "--guest-port", "12340", "--guest-host", "0.0.0.0", "--dns", "127.0.0.1"]
        if arm64:
            args += ["--guest-arch", arch, "--accel", accel, "--offline-status"]
        log_path = Path(temporary) / "guest.log"
        with log_path.open("w", encoding="utf-8") as log:
            process = subprocess.Popen(
                args, env=environment, stdout=log, stderr=subprocess.STDOUT, start_new_session=True,
            )
            try:
                check_status(process, port, timeout, arm64)
            except Exception:
                print(log_path.read_text(encoding="utf-8", errors="replace")[-8192:], flush=True)
                raise
            finally:
                stop(process)
    print(f"The {arch} guest booted with {accel} through system QEMU and answered /status.")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("package", type=Path)
    parser.add_argument("qemu", type=Path)
    parser.add_argument("--timeout", type=int, default=240)
    parser.add_argument("--guest-arch", choices=["x86_64", "aarch64"], default="x86_64")
    parser.add_argument("--accel", choices=["tcg", "hvf"], default="tcg")
    args = parser.parse_args()
    if args.guest_arch == "x86_64" and args.accel != "tcg":
        parser.error("the x86_64 package smoke uses the default TCG mode")
    smoke(args.package.resolve(strict=True), args.qemu.resolve(strict=True), args.timeout,
          args.guest_arch, args.accel)
