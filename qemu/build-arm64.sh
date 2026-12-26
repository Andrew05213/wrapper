#!/usr/bin/env bash
set -euo pipefail

repo_dir="$(cd "$(dirname "$0")/.." && pwd)"
output="$repo_dir/qemu-arm64"
rootfs=
kernel=
kernel_config=
modules=
busybox=

usage() {
    cat <<'USAGE'
Usage: qemu/build-arm64.sh --rootfs DIR --kernel IMAGE --modules DIR --busybox FILE [--output DIR]

Build on Linux using a staged ARM64 Android rootfs and local guest inputs.
IMAGE must be a Linux ARM64 Image (raw, gzip, xz or zstd). The modules directory
must be lib/modules/<kernel-release> from the same kernel package. FILE may be
a static ARM64 BusyBox executable or a busybox-static package (.deb).
--kernel-config FILE optionally points at that kernel's config, used to pick an
initramfs compressor the guest kernel supports (the sibling config-<release> is
used automatically when present).

The output defaults to qemu-arm64/. Choose a new directory to keep existing
guest disks intact. The new data disk contains only the checked seed directory
from this repository (rootfs/data), never a personal account database.

QEMU_BUILD_LAYOUT matches qemu/build.sh: auto builds the legacy and split
layouts when the split tools are available, both requires them, legacy builds
only the standalone image. The split layout is the same read-only system disk
plus small initramfs layout used by the x86_64 guest, with VirtIO MMIO devices
selected for the ARM64 virt machine.
USAGE
}

die() {
    printf '[build-arm64] %s\n' "$*" >&2
    exit 1
}

while [[ $# -gt 0 ]]; do
    case "$1" in
        -h|--help) usage; exit 0 ;;
        --rootfs|--kernel|--kernel-config|--modules|--busybox|--output)
            [[ $# -ge 2 && -n "$2" ]] || die "missing value for $1"
            case "$1" in
                --rootfs) rootfs="$2" ;;
                --kernel) kernel="$2" ;;
                --kernel-config) kernel_config="$2" ;;
                --modules) modules="$2" ;;
                --busybox) busybox="$2" ;;
                --output) output="$2" ;;
            esac
            shift 2
            ;;
        *) die "unknown option $1" ;;
    esac
done

[[ -n "$rootfs" && -n "$kernel" && -n "$modules" && -n "$busybox" ]] || { usage; exit 1; }
[[ -d "$rootfs" ]] || die "rootfs directory is missing: $rootfs"
[[ -r "$kernel" && -f "$kernel" ]] || die "kernel file is missing or unreadable: $kernel"
[[ -d "$modules" ]] || die "modules directory is missing: $modules"
[[ -r "$busybox" && -f "$busybox" ]] || die "BusyBox input is missing or unreadable: $busybox"
rootfs="$(cd "$rootfs" && pwd -P)"
[[ "$rootfs" != / ]] || die "supply a staged rootfs, not the host filesystem"
modules="$(cd "$modules" && pwd -P)"
release="${modules##*/}"
[[ "$release" =~ ^[0-9][0-9A-Za-z._+~-]*$ ]] || die "expected a kernel release directory: $modules"

layout="${QEMU_BUILD_LAYOUT:-auto}"
case "$layout" in
    auto|both|legacy) ;;
    *) die "QEMU_BUILD_LAYOUT must be auto, both or legacy" ;;
esac

for tool in python3 cpio gzip readelf mke2fs truncate; do
    command -v "$tool" >/dev/null 2>&1 || die "required tool is unavailable: $tool"
done

out_parent="$(dirname -- "$output")"
out_name="$(basename -- "$output")"
[[ "$out_name" != . && "$out_name" != .. && "$out_name" != / ]] || die "expected a new output directory"
mkdir -p -- "$out_parent"
out_parent="$(cd "$out_parent" && pwd -P)"
output="$out_parent/$out_name"
case "$output/" in
    "$rootfs/"*) die "the output directory must be outside the input rootfs" ;;
esac
[[ ! -e "$output" && ! -L "$output" ]] || die "output already exists: $output"
scratch="$(mktemp -d "$out_parent/.wrapper-arm64.XXXXXX")"
trap 'rm -rf "$scratch"' EXIT
stage="$scratch/rootfs"
assets="$scratch/assets"
mkdir -- "$stage" "$assets"

if [[ -z "$kernel_config" ]]; then
    candidate="$(dirname -- "$kernel")/config-$release"
    if [[ -r "$candidate" ]]; then
        kernel_config="$candidate"
    fi
fi
if [[ -n "$kernel_config" && ! -r "$kernel_config" ]]; then
    die "kernel config is missing or unreadable: $kernel_config"
fi

split_supported() {
    command -v qemu-img >/dev/null 2>&1 || return 1
    qemu-img create -q -f qcow2 -o compression_type=zstd "$scratch/split-probe" 1M >/dev/null 2>&1 || return 1
    rm -f -- "$scratch/split-probe"
    return 0
}
if [[ "$layout" != legacy ]]; then
    if split_supported; then
        layout=both
    elif [[ "$layout" == both ]]; then
        die "split layout requires qemu-img with QCOW2 Zstd support and mke2fs"
    else
        echo "[build-arm64] split tools unavailable, building legacy only" >&2
        layout=legacy
    fi
fi

require_arm64_elf() {
    if ! LC_ALL=C readelf -h -- "$1" 2>/dev/null | grep -Eq 'Machine:[[:space:]]*AArch64'; then
        die "expected an AArch64 ELF binary: $1"
    fi
}

for runtime in bin/lite bin/linker64 lib64/libc.so lib64/libandroidappmusic.so; do
    require_arm64_elf "$rootfs/system/$runtime"
done

case "$busybox" in
    *.deb)
        command -v dpkg-deb >/dev/null 2>&1 || die "dpkg-deb is required to extract BusyBox"
        dpkg-deb -x "$busybox" "$scratch/busybox"
        busybox="$scratch/busybox/usr/bin/busybox"
        [[ -f "$busybox" ]] || busybox="$scratch/busybox/bin/busybox"
        ;;
esac
require_arm64_elf "$busybox"
if LC_ALL=C readelf -l -- "$busybox" | grep -Eq '^[[:space:]]*INTERP[[:space:]]'; then
    die "BusyBox must be statically linked"
fi

echo "[build-arm64] staging ARM64 runtime for Linux $release"
(cd "$rootfs" && tar --exclude=./data --exclude=./dev --exclude=./proc --exclude=./sys -cf - .) |
    (cd "$stage" && tar -xf -)
[[ ! -L "$stage/bin" ]] || die "the staged rootfs must have a real bin directory"
mkdir -p -- "$stage/bin"
rm -f -- "$stage/bin/busybox"
install -m 0755 -- "$busybox" "$stage/bin/busybox"
rm -f -- "$stage/init"
install -m 0755 -- "$repo_dir/qemu/init" "$stage/init"

# Distro packages normally generate modules.dep on installation. Generate it
# without writing to the local package tree when working with extracted files.
module_index="$modules/modules.dep"
if [[ ! -s "$module_index" ]]; then
    command -v depmod >/dev/null 2>&1 || die "install kmod to index extracted kernel modules"
    mkdir -p "$scratch/module-root/lib/modules"
    ln -s -- "$modules" "$scratch/module-root/lib/modules/$release"
    module_index="$scratch/modules.dep"
    depmod -a -n -b "$scratch/module-root" -C /dev/null "$release" > "$module_index"
fi

python3 - "$kernel" "$modules" "$module_index" "$stage" "$assets/vmlinuz-lite-qemu" <<'PY'
import gzip
import lzma
import mmap
from pathlib import Path, PurePosixPath
import re
import shutil
import subprocess
import sys

kernel, modules, index, stage, image = map(Path, sys.argv[1:])


def unpack(source, destination):
    with source.open("rb") as handle:
        magic = handle.read(6)
    with destination.open("wb") as target:
        if magic.startswith(b"\x28\xb5\x2f\xfd"):
            subprocess.run(["zstd", "-qdc", "--", source], stdout=target, check=True)
        else:
            decoder = {
                b"\x1f\x8b": gzip.open,
                b"\xfd\x37": lzma.open,
            }.get(magic[:2], open)
            with decoder(source, "rb") as handle:
                shutil.copyfileobj(handle, target)


def module_name(path):
    match = re.fullmatch(r"([^/]+)\.ko(?:\.(?:xz|gz|zst))?", PurePosixPath(path).name)
    return match[1].replace("-", "_") if match else None


def checked_module(path):
    # modules.dep paths are relative to this kernel's module directory.
    relative = PurePosixPath(path)
    if relative.is_absolute() or ".." in relative.parts:
        sys.exit(f"[build-arm64] invalid module path: {path}")
    source = (modules / path).resolve(strict=True)
    if not source.is_relative_to(modules) or not source.is_file():
        sys.exit(f"[build-arm64] module is outside the input tree: {path}")
    return source


unpack(kernel, image)
with image.open("rb") as handle:
    header = handle.read(64)
    if header[56:60] != b"ARMd":
        sys.exit("[build-arm64] kernel must be an ARM64 Linux Image")
    with mmap.mmap(handle.fileno(), 0, access=mmap.ACCESS_READ) as data:
        banner = re.search(rb"Linux version ([^ ]+) \(", data)
        kernel_release = banner[1] if banner else None
    if kernel_release != modules.name.encode():
        sys.exit(f"[build-arm64] kernel Image and module release do not match: {modules.name}")

dependencies = {}
by_name = {}
for line in index.read_text().splitlines():
    path, sep, required = line.partition(":")
    name = module_name(path)
    if sep and name:
        dependencies[path] = required.split()
        by_name.setdefault(name, path)

builtin_file = modules / "modules.builtin"
builtins = {module_name(line) for line in builtin_file.read_text().splitlines()} if builtin_file.is_file() else set()
ordered = []
visiting = set()
seen = set()


def require_module(name):
    if name in builtins:
        return
    if name not in by_name:
        sys.exit(f"[build-arm64] missing ARM64 kernel module or built-in driver: {name}")
    visit(by_name[name])


def visit(path):
    if path in seen:
        return
    if path in visiting or path not in dependencies:
        sys.exit(f"[build-arm64] invalid kernel module dependency: {path}")
    visiting.add(path)
    for dep in dependencies[path]:
        visit(dep)
    visiting.remove(path)
    seen.add(path)
    ordered.append(path)


# ext4 and jbd2 can need crypto-crc32c through a soft dependency on Debian.
for crc in ("crc32c_generic", "crc32c_arm64"):
    if crc in by_name:
        require_module(crc)
# The ARM64 guest uses the virt machine's MMIO transports; split and legacy
# both need the same complete dependency-ordered module set.
for name in ("virtio_mmio", "virtio_blk", "virtio_net", "qemu_fw_cfg", "ext4"):
    require_module(name)

directory = stage / "wrapper-arm64-modules"
directory.mkdir()
with (directory / "load-order").open("w") as order:
    for module in ordered:
        source = checked_module(module)
        target = directory / (module_name(module) + ".ko")
        if target.exists():
            sys.exit(f"[build-arm64] duplicate kernel module: {target.name}")
        unpack(source, target)
        with target.open("rb") as handle:
            header = handle.read(20)
        if header[:6] != b"\x7fELF\x02\x01" or header[18:20] != b"\xb7\x00":
            sys.exit(f"[build-arm64] expected an AArch64 kernel module: {module}")
        order.write(f"/{directory.name}/{target.name}\n")
PY

pack_initramfs() {
    (cd "$stage" && find . -print0 | LC_ALL=C sort -z | cpio --null --create --format=newc --owner=0:0 --reproducible --quiet) |
        bash "$repo_dir/qemu/compress-initramfs.sh" "${kernel_config:-}" > "$1"
    chmod 0644 -- "$1"
}

echo "[build-arm64] packaging standalone initramfs"
pack_initramfs "$assets/lite-initramfs.cpio.gz"

if [[ "$layout" == both ]]; then
    echo "[build-arm64] packaging read-only system disk and small initramfs"
    # Only /system belongs in the system disk. The initramfs keeps BusyBox,
    # the modules, /usr and the CA symlink. No account files enter either.
    mv -- "$stage/system" "$scratch/system"
    mkdir -- "$stage/system"
    touch -- "$stage/.lite-split"
    system_mib="$(du -sm --apparent-size "$scratch/system" | cut -f1)"
    truncate -s "$((system_mib + system_mib / 4 + 8))M" "$scratch/system.raw"
    mke2fs -q -t ext4 -m 0 -O ^has_journal -d "$scratch/system" -F "$scratch/system.raw"
    qemu-img convert -f raw -O qcow2 -c -o compression_type=zstd \
        "$scratch/system.raw" "$scratch/system.qcow2"
    qemu-img check -q -f qcow2 "$scratch/system.qcow2"
    chmod 0644 "$scratch/system.qcow2"
    pack_initramfs "$scratch/split-initramfs.cpio.gz"
    mkdir -- "$assets/split"
    mv -- "$scratch/split-initramfs.cpio.gz" "$assets/split/initramfs.cpio.gz"
    mv -- "$scratch/system.qcow2" "$assets/split/system.qcow2"
fi

echo "[build-arm64] creating empty seeded data disk"
truncate -s 64M "$assets/data.img"
if [[ -d "$repo_dir/rootfs/data" ]]; then
    mke2fs -q -t ext4 -d "$repo_dir/rootfs/data" -F "$assets/data.img"
else
    mke2fs -q -t ext4 -F "$assets/data.img"
fi

mkdir -- "$output"
mv -- "$assets/"* "$output/"
printf '[build-arm64] assets ready (%s): %s\n' "$layout" "$output"
