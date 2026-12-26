# Windows ARM64 guest

The `windows-arm64` branch is based on the `work` integration commit
`ce4f10c` plus the Windows ARM64 guest path. It keeps the `work` feature set
(split guest layout, read-only system disk, native batch transport, structured
authentication events, playback-only `/m3u8`, cached `/status` startup and the
other offline-checked changes) for the shared Lite and launcher source.

On Windows on Arm the launcher uses a native ARM64 guest by default. The
original x86_64 guest is still available with `--guest-arch x86_64`; it runs
under TCG on an Arm64 host. Other hosts keep the x86_64 default.

## Requirements

- Windows 11 ARM64. QEMU's WHPX support for the ARM64 `virt` machine needs
  Windows 11 24H2 with the April 2025 optional updates (or May 2025 security
  updates) and the Windows Hypervisor Platform feature. Enable that optional
  feature with `DISM /online /Enable-Feature /FeatureName:HypervisorPlatform /All`
  and restart Windows before using WHPX.
- A native ARM64 `qemu-system-aarch64.exe` (QEMU 11.0 or newer; the bundled
  ARM64 package uses a pinned build). The launcher accepts it through
  `--qemu-bin`, the bundled `qemu-arm64/bin/`, or `PATH`.
- If WHPX is absent or fails, the launcher retries TCG automatically. Pass
  `--accel tcg` to skip the WHPX attempt.

`--guest-arch aarch64` (or its `arm64` alias) can also select this guest on
other hosts when a matching QEMU is installed. On Windows x64 it is a software
emulation path.

## Package layout and run

Keep the ARM64 guest files beside `wrapper-lite-qemu.exe`:

```text
wrapper-lite-qemu.exe
qemu-arm64/
├── vmlinuz-lite-qemu
├── lite-initramfs.cpio.gz
├── split/                    # optional; deploy both files together
│   ├── initramfs.cpio.gz
│   └── system.qcow2
├── data.img
└── bin/qemu-system-aarch64.exe   # optional bundled QEMU and its DLLs
```

The ARM64 directory has the same `legacy` and `split` selection, argument file
transport, writable data disk and read-only system disk contract as
`qemu/` on x86_64. `--layout auto` is the default; use `--layout legacy` for a
QEMU without QCOW2 Zstd support. The guest uses the QEMU `virt` machine, the
`ttyAMA0` console and VirtIO MMIO devices (`virtio-net-device`,
`virtio-blk-device`). The x86_64 guest keeps its existing PCI/E1000 path.

```powershell
.\wrapper-lite-qemu.exe --offline-status --accel tcg
.\wrapper-lite-qemu.exe --login user:pass --code-from-file
.\wrapper-lite-qemu.exe
```

`--offline-status` initializes the SDK request context, serves only `/status`
and skips token-cache reads, lease acquisition and background refresh. It is
an offline probe mode, not a service mode. Login, playback and downloads are
not exercised by it.

The ARM64 guest keeps the `work` endpoints and arguments. One architecture
limit remains: `/key` returns HTTP 501 on ARM64 because the legacy template
capture hook relies on x86_64 registers and code offsets. Live sign-in,
playback, decryption and downloads on ARM64 have not been validated on a
physical Windows on Arm machine.

## Build the ARM64 guest on Linux

The ARM64 runtime is prepared from the upstream release
`wrapper.arm64.latest` (asset `Wrapper.arm64.latest.zip`, SHA-256
`8de5da67e375038ff5a08761c71ccaf90ac5ec711a6d0924ba7328b5e116e0a6`). This is the
ARM64 branch of the upstream `SyngUp/wrapper` fork at
`c0a456f578212ef77d53aa2b5ad8cfdfe25a63c2`. Only its AArch64 linker and system
libraries are used. Lite itself is rebuilt from this branch's current sources
against those libraries, so the work feature set is not taken from an old
binary.

`qemu/prepare-arm64-rootfs.sh` extracts the runtime and adds the pinned CA
bundle, timezone data and cert link. The workflow also uses pinned Android NDK
r23b, a Debian arm64 kernel with matching modules and a static arm64 BusyBox;
see [the workflow](../.github/workflows/windows-arm64.yml) for URLs and SHA-256
values. From the repository root, with those inputs under `build-arm64/inputs`
and extracted as in the workflow:

```sh
bash qemu/prepare-arm64-rootfs.sh build-arm64/inputs/Wrapper.arm64.latest.zip build-arm64/rootfs
cmake -S . -B build-arm64/lite -DCMAKE_BUILD_TYPE=Release -DBUILD_HOST_LAUNCHERS=OFF \
  -DLITE_ANDROID_ARCH=aarch64 -DLITE_ROOTFS="$PWD/build-arm64/rootfs" \
  -DANDROID_NDK_PATH="$PWD/build-arm64/inputs/android-ndk-r23b"
cmake --build build-arm64/lite --target lite -j2
QEMU_BUILD_LAYOUT=both bash qemu/build-arm64.sh --rootfs build-arm64/rootfs \
  --output build-arm64/qemu-arm64 \
  --kernel build-arm64/inputs/kernel/boot/vmlinuz-6.12.118+deb13-arm64 \
  --modules build-arm64/inputs/kernel/usr/lib/modules/6.12.118+deb13-arm64 \
  --busybox build-arm64/inputs/busybox/usr/bin/busybox
```

`qemu/build-arm64.sh` mirrors `qemu/build.sh`: `QEMU_BUILD_LAYOUT` accepts
`auto`, `both` and `legacy`; both layouts share the short-initramfs and
read-only system image design; initramfs compression uses
`qemu/compress-initramfs.sh` with the kernel's config. Required ARM64 modules
are staged in dependency order from the same kernel's `modules.dep`; the
guest init refuses to start if one is missing. It creates a fresh data disk
from the repository's checked seed directory and never copies an account
database.

Build the Windows ARM64 launcher natively with MSVC, for example from an
Arm64 developer command prompt:

```bat
cl /nologo /std:c++14 /EHsc /O2 /D_CRT_SECURE_NO_WARNINGS wrapper-lite-qemu.cpp
```

The `windows-arm64` workflow builds the guest on Linux, boots it with
`qemu-system-aarch64` under TCG with the network restricted to loopback
forwarding, and verifies `/status` for both layouts. A Windows 11 ARM64 job
builds the launcher for ARM64, checks its PE machine field, and runs the
packaged launcher against the guest.

## ARM64 ABI and validation scope

The shared source calls the closed ARM64 Android SDK with x86_64-style
explicit output pointers. On AArch64, C++ results with indirect returns are
passed in `x8`; `lite/arm64_sret.S` supplies thunks that translate the
explicit output argument to that register while preserving the SDK's normal
calling convention. This extends the approach from the upstream ARM64 wrapper
branch (which used inline assembly for two calls) to every indirectly returned
result. `tests/arm64_sret_abi.cpp` checks register-only and stacked arguments.

Offline checks cover the ABI fixtures, SDK ownership cycles without a network
device, both guest layouts, and the restricted-network `/status` probe.
They do not establish that live sign-in, playback, key retrieval or downloads
work on ARM64. WHPX on a physical Windows on Arm machine is also separate
validation: hosted CI can check the build and TCG path but does not provide
hardware virtualization.

The separate [offline host diagnostics](windows-arm64-host-diagnostics.md)
helper remains available for inspecting PE machine fields and host-reported
exit statuses.

## References

- [Upstream ARM64 branch](https://github.com/SyngUp/wrapper/tree/arm64)
- [Upstream ARM64 runtime release](https://github.com/SyngUp/wrapper/releases/tag/wrapper.arm64.latest)
- [QEMU Windows Hypervisor Platform](https://qemu-project.gitlab.io/qemu/system/whpx.html)
- [QEMU 11.0 release notes](https://qemu-project.gitlab.io/qemu-web/2026/04/22/qemu-11-0-0/)
- [Windows 11 Arm64 GitHub runner image](https://github.com/actions/runner-images/blob/main/images/windows/Windows11-Arm64-Readme.md)
