# ARM64 guest on Apple Silicon

The Apple Silicon launcher can run an AArch64 Linux guest with the ARM64
Android runtime and an ARM64 Lite build. Use `--guest-arch aarch64` to select
it. The launcher selects HVF on Apple Silicon and requests the host CPU.
An explicit `--accel tcg` enables software emulation for offline tests.

The original x86_64 guest remains the default. Each architecture has its own
kernel, initramfs and data disk. Keep the ARM64 files in `qemu-arm64/` beside
the launcher.

## Build the guest on x86_64 Linux

Install a C++ compiler, CMake 3.25 or later, Git, unzip, Python 3.9 or later,
GNU binutils and coreutils, cpio, gzip, kmod, e2fsprogs, dpkg-deb and zstd.
The workflow lists the tested downloads and their hashes. It uses Android
NDK r23b, an ARM64 Debian Linux kernel with matching modules and an ARM64
static BusyBox. [ARM64 guest workflow](../.github/workflows/arm64-guest.yml)

Use a local copy of the upstream ARM64 runtime archive that you have
permission to use. The preparation script checks the archive's SHA-256 and
extracts only the Android loader and libraries. It adds the CA bundle and
timezone data from this repository. The guest builder creates an empty data
disk and refuses to overwrite an existing output directory. The built guest
files are generated locally. [Upstream ARM64 archive](https://github.com/SyngUp/wrapper/releases/tag/wrapper.arm64.latest)

From the repository root, with the downloads under `build-arm64/inputs/`
and the kernel and BusyBox packages extracted as in CI, run the following.

```sh
inputs="$PWD/build-arm64/inputs"
bash qemu/prepare-arm64-rootfs.sh "$inputs/Wrapper.arm64.latest.zip" build-arm64/rootfs
cmake -S . -B build-arm64/lite -DCMAKE_BUILD_TYPE=Release -DBUILD_HOST_LAUNCHERS=OFF \
  -DLITE_ANDROID_ARCH=aarch64 -DLITE_ROOTFS="$PWD/build-arm64/rootfs" \
  -DANDROID_NDK_PATH="$inputs/android-ndk-r23b"
cmake --build build-arm64/lite --target lite -j2
bash qemu/build-arm64.sh --rootfs build-arm64/rootfs --output build-arm64/qemu-arm64 \
  --kernel "$inputs/kernel/boot/vmlinuz-6.12.118+deb13-arm64" \
  --modules "$inputs/kernel/usr/lib/modules/6.12.118+deb13-arm64" \
  --busybox "$inputs/busybox/usr/bin/busybox"
```

The guest loads virtio MMIO networking and storage, reads launcher arguments
over firmware configuration and uses the PL011 serial console.

## Verify HVF on an Apple Silicon Mac

Copy a freshly built `build-arm64/qemu-arm64/` to the same layout on the Mac.
The probe explicitly selects HVF, blocks guest egress via QEMU's restricted
user network and checks that loopback `/status` reports success. Lite's
`--offline-status` initializes the SDK request context and exposes `/status`
only. It skips token-cache reads, lease acquisition and token refresh.

```sh
brew install qemu
c++ -std=c++11 -O2 -mmacosx-version-min=14.0 -o build-arm64/wrapper-lite-qemu wrapper-lite-qemu.cpp
python3 tests/smoke_macos_qemu_package.py build-arm64 \
  "$(brew --prefix qemu)/bin/qemu-system-aarch64" --guest-arch aarch64 --accel hvf
```

The expected line is `The aarch64 guest booted with hvf through system QEMU and answered /status.`
Use a fresh guest directory for each probe because it has a writable test
disk. GitHub's hosted arm64 Mac runners can verify the launcher build and
arguments. HVF requires a Mac with hardware virtualization available. The
Linux job verifies the actual guest with AArch64 TCG. [Hosted runner limitations](https://docs.github.com/en/actions/reference/runners/github-hosted-runners#limitations-for-arm64-macos-runners)

## Validation scope

The ARM64 C++ bridge maps explicit output pointers to the AArch64 indirect
result register. One fixture verifies register-only and stacked arguments.
The real Android runtime also passes 10,000 ownership cycles in a guest
without a NIC. ARM64 Lite uses the current Wrapper sources and the pinned
ARM64 runtime. SDK initialization and `/status` run in the restricted guest.
Live sign-in, playback and downloads require separate
validation. ARM64 returns HTTP 501 for the legacy `/key` template operation
because the current capture hook requires x86_64 registers and code offsets.

The ABI work builds on the Android ARM64 port. [Android port revision](https://github.com/Andrew05213/applemusic-downloader-android/tree/91136e1ca6b0a78101e120a4bfa814ddfda629bb)
